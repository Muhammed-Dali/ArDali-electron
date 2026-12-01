#include "gecko_wayland_shm_presenter.h"
#include <QGuiApplication>
#include <QPainter>
#include <QPlatformSurfaceEvent>
#include <QThread>
#include <QWindow>
#include <QtMath>
#include <qpa/qplatformwindow_p.h>
#include <qpa/qplatformwindow.h>
#include <wayland-client.h>
#include "presentation-time-client-protocol.h"
#include <atomic>
#include <algorithm>
#include <limits>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace dalinira::engine::wayland {
namespace {
std::atomic<quint64> nextInstance{1};
quint64 instance() { return nextInstance.fetch_add(1); }
}
struct GeckoWaylandShmPresenter::Impl {
  struct Slot {
    Impl *owner = nullptr;
    wl_buffer *buffer = nullptr;
    wl_shm_pool *pool = nullptr;
    void *data = MAP_FAILED;
    int fd = -1;
    qint64 bytes = 0;
    QSize pixels;
    bool busy = false;
    quint64 cookie = instance();
    ~Slot() {
      if (buffer) wl_buffer_destroy(buffer);
      if (pool) wl_shm_pool_destroy(pool);
      if (data != MAP_FAILED) munmap(data, size_t(bytes));
      if (fd >= 0) close(fd);
    }
  };
  GeckoWaylandShmPresenter *q;
  QPointer<QWindow> window;
  wl_display *display = nullptr;
  wl_surface *surface = nullptr;
  wl_registry *registry = nullptr;
  wl_shm *shm = nullptr;
  wp_presentation *presentation = nullptr;
  wl_callback *sync = nullptr;
  struct wp_presentation_feedback *pending = nullptr;
  trusted::QtCommit pendingCommit;
  std::vector<std::unique_ptr<Slot>> buffers;
  qint64 limit;
  quint64 connectionCookie = instance(), surfaceCookie = instance(), serial = 0;
  bool initialized = false, active = true, deliveryPending = false;
  Impl(GeckoWaylandShmPresenter *owner, QWindow *w, qint64 bytes) : q(owner), window(w), limit(bytes) {}
  bool sameSurface() const {
    auto *native = window ? window->nativeInterface<QNativeInterface::Private::QWaylandWindow>() : nullptr;
    return native && native->surface() == surface;
  }
  void fail(const QString &why) {
    q->cancel();
    QMetaObject::invokeMethod(q, [self=QPointer<GeckoWaylandShmPresenter>(q), why] {
      if (self) emit self->failed(why);
    }, Qt::QueuedConnection);
  }
  static void global(void *data, wl_registry *registry, uint32_t name, const char *iface, uint32_t) {
    auto *s = static_cast<Impl *>(data);
    if (!s->shm && !std::strcmp(iface, "wl_shm"))
      s->shm = static_cast<wl_shm *>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    if (!s->presentation && !std::strcmp(iface, "wp_presentation")) {
      s->presentation = static_cast<wp_presentation *>(wl_registry_bind(registry, name, &wp_presentation_interface, 1));
      static const wp_presentation_listener listener = {[](void *, wp_presentation *, uint32_t) {}};
      wp_presentation_add_listener(s->presentation, &listener, s);
    }
  }
  static void syncDone(void *data, wl_callback *callback, uint32_t) {
    auto *s = static_cast<Impl *>(data);
    wl_callback_destroy(callback); s->sync = nullptr;
    if (!s->active) return;
    if (!s->shm || !s->presentation || !s->sameSurface()) {
      s->fail(QStringLiteral("missing SHM/presentation feedback or native surface changed"));
      return;
    }
    s->initialized = true;
    QMetaObject::invokeMethod(s->q, [self=QPointer<GeckoWaylandShmPresenter>(s->q)] {
      if (self && self->isReady()) emit self->ready();
    }, Qt::QueuedConnection);
  }
  static void released(void *data, wl_buffer *) { static_cast<Slot *>(data)->busy = false; }
  void finishFeedback(struct wp_presentation_feedback *feedback, bool discarded) {
    if (feedback != pending) return;
    wp_presentation_feedback_destroy(feedback); pending = nullptr;
    const trusted::PresentationReceipt receipt{pendingCommit, discarded};
    deliveryPending = true;
    QMetaObject::invokeMethod(q, [self=QPointer<GeckoWaylandShmPresenter>(q), receipt] {
      if (!self) return;
      self->d->deliveryPending = false;
      if (self->d->active && self->d->sameSurface()) emit self->feedback(receipt);
    }, Qt::QueuedConnection);
  }
  static void presented(void *data, struct wp_presentation_feedback *f, uint32_t, uint32_t, uint32_t,
                        uint32_t, uint32_t, uint32_t, uint32_t) {
    static_cast<Impl *>(data)->finishFeedback(f, false);
  }
  static void discarded(void *data, struct wp_presentation_feedback *f) { static_cast<Impl *>(data)->finishFeedback(f, true); }
};

GeckoWaylandShmPresenter::GeckoWaylandShmPresenter(QWindow *window, qint64 limit, QObject *parent)
    : QObject(parent), d(new Impl(this, window, limit)) {}
GeckoWaylandShmPresenter::~GeckoWaylandShmPresenter() { cancel(); }
bool GeckoWaylandShmPresenter::initialize(QString *why) {
  auto refuse = [why](const QString &s) { if (why) *why = s; return false; };
  if (QThread::currentThread() != thread() || !d->active || d->registry)
    return refuse(QStringLiteral("invalid presenter thread/lifecycle"));
  if (QString::fromLatin1(qVersion()) != QLatin1String("6.12.0"))
    return refuse(QStringLiteral("unverified Qt native interface version"));
  auto *app = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() : nullptr;
  auto *native = d->window ? d->window->nativeInterface<QNativeInterface::Private::QWaylandWindow>() : nullptr;
  if (!app || !native || !native->surface() || !app->display() || d->limit <= 0 ||
      d->window->surfaceType() != QSurface::RasterSurface ||
      !(d->window->flags() & Qt::FramelessWindowHint) ||
      wl_proxy_get_version(reinterpret_cast<wl_proxy *>(native->surface())) < 4)
    return refuse(QStringLiteral("a live native Qt Wayland window is required"));
  d->display = app->display(); d->surface = native->surface();
  // Inherit Qt's surface event queue. Qt remains the sole reader/dispatcher
  // of its connection; no second read loop or roundtrip is introduced.
  void *wrapper = wl_proxy_create_wrapper(d->display);
  if (!wrapper) return refuse(QStringLiteral("Wayland proxy wrapper allocation failed"));
  wl_proxy_set_queue(static_cast<wl_proxy *>(wrapper), wl_proxy_get_queue(reinterpret_cast<wl_proxy *>(d->surface)));
  d->registry = wl_display_get_registry(static_cast<wl_display *>(wrapper));
  d->sync = wl_display_sync(static_cast<wl_display *>(wrapper));
  wl_proxy_wrapper_destroy(wrapper);
  if (!d->registry || !d->sync) { cancel(); return refuse(QStringLiteral("Wayland discovery allocation failed")); }
  static const wl_registry_listener globals{&Impl::global, [](void *, wl_registry *, uint32_t) {}};
  static const wl_callback_listener synced{&Impl::syncDone};
  wl_registry_add_listener(d->registry, &globals, d.get());
  wl_callback_add_listener(d->sync, &synced, d.get());
  d->window->installEventFilter(this);
  wl_display_flush(d->display);
  return true;
}
bool GeckoWaylandShmPresenter::isReady() const { return d->active && d->initialized && d->sameSurface(); }
trusted::QtCommit GeckoWaylandShmPresenter::target() const { return {0, d->connectionCookie, d->surfaceCookie, 0, 0}; }
qint64 GeckoWaylandShmPresenter::allocatedBytes() const {
  qint64 bytes = 0; for (const auto &slot : d->buffers) bytes += slot->bytes; return bytes;
}
bool GeckoWaylandShmPresenter::submit(quint64 candidate, const QImage &frame, QString *why) {
  auto refuse = [why](const QString &s) { if (why) *why = s; return false; };
  if (QThread::currentThread() != thread() || !isReady() || !d->window->isExposed() || !candidate ||
      d->pending || d->deliveryPending || frame.isNull()) return refuse(QStringLiteral("presenter is not ready or a receipt is outstanding"));
  const QSize logical = d->window->size();
  const QSize nativeLogical = d->window->handle() ? d->window->handle()->geometry().size() : QSize();
  if (logical.isEmpty() || nativeLogical.isEmpty()) return refuse(QStringLiteral("missing native viewport"));
  // Qt scale factors can change DIP-to-protocol geometry independently of
  // wl_output scale. Use the actual QPA viewport, never assume DIP == wl units.
  const qreal nativeScale = qMax(qreal(frame.width()) / nativeLogical.width(),
                                 qreal(frame.height()) / nativeLogical.height());
  const int scale = qMax(1, qCeil(nativeScale));
  const qint64 w = qint64(nativeLogical.width()) * scale, h = qint64(nativeLogical.height()) * scale;
  if (w > 16384 || h > 16384 || w * h > 8192LL * 8192 ||
      (QSizeF(frame.size()) / frame.devicePixelRatio()).toSize() != logical)
    return refuse(QStringLiteral("invalid presentation size or source viewport"));
  const QSize pixels{int(w), int(h)};
  const qint64 bytes = w * h * 4;
  Impl::Slot *slot = nullptr;
  for (auto &item : d->buffers) if (!item->busy && item->pixels == pixels) { slot = item.get(); break; }
  if (!slot) {
    // Free idle buffers before a resize allocation; no client-visible pool
    // is truncated, and live buffers are never overwritten.
    d->buffers.erase(std::remove_if(d->buffers.begin(), d->buffers.end(), [](const auto &s) { return !s->busy; }), d->buffers.end());
    if (d->buffers.size() >= 2 || bytes > d->limit - allocatedBytes())
      return refuse(QStringLiteral("presentation SHM budget/slot limit"));
    auto fresh = std::make_unique<Impl::Slot>(); fresh->owner = d.get(); fresh->bytes = bytes; fresh->pixels = pixels;
    fresh->fd = memfd_create("dng-owned-presentation", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fresh->fd < 0 || ftruncate(fresh->fd, bytes) ||
        fcntl(fresh->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL))
      return refuse(QStringLiteral("presentation memfd allocation failed"));
    fresh->data = mmap(nullptr, size_t(bytes), PROT_READ | PROT_WRITE, MAP_SHARED, fresh->fd, 0);
    if (fresh->data == MAP_FAILED) return refuse(QStringLiteral("presentation mapping failed"));
    fresh->pool = wl_shm_create_pool(d->shm, fresh->fd, int(bytes));
    if (!fresh->pool) return refuse(QStringLiteral("presentation pool allocation failed"));
    fresh->buffer = wl_shm_pool_create_buffer(fresh->pool, 0, int(w), int(h), int(w * 4), WL_SHM_FORMAT_ARGB8888);
    if (!fresh->buffer) return refuse(QStringLiteral("presentation buffer allocation failed"));
    static const wl_buffer_listener release{&Impl::released};
    wl_buffer_add_listener(fresh->buffer, &release, fresh.get());
    slot = fresh.get(); d->buffers.push_back(std::move(fresh));
  }
  QImage output(static_cast<uchar *>(slot->data), int(w), int(h), int(w * 4), QImage::Format_ARGB32_Premultiplied);
  { QPainter painter(&output); painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.drawImage(QRect(QPoint(), pixels), frame); }
  if (d->serial == std::numeric_limits<quint64>::max()) {
    cancel(); return refuse(QStringLiteral("presentation commit counter exhausted"));
  }
  d->pendingCommit = {candidate, d->connectionCookie, d->surfaceCookie, slot->cookie, ++d->serial};
  d->pending = wp_presentation_feedback(d->presentation, d->surface);
  if (!d->pending) return refuse(QStringLiteral("presentation feedback allocation failed"));
  static const wp_presentation_feedback_listener feedback{
      [](void *, struct wp_presentation_feedback *, wl_output *) {}, &Impl::presented, &Impl::discarded};
  wp_presentation_feedback_add_listener(d->pending, &feedback, d.get());
  // The presenter owns this exact sequence. No Qt call or event dispatch
  // occurs between requesting feedback and committing its known buffer.
  wl_surface_set_buffer_scale(d->surface, scale);
  wl_surface_attach(d->surface, slot->buffer, 0, 0);
  wl_surface_damage_buffer(d->surface, 0, 0, int(w), int(h));
  wl_surface_commit(d->surface);
  slot->busy = true;
  const auto observed = d->pendingCommit;
  QPointer<GeckoWaylandShmPresenter> self(this);
  emit committed(observed);
  if (!self) return true;
  wl_display_flush(d->display);
  return true;
}
void GeckoWaylandShmPresenter::cancel() {
  if (!d || !d->active) return;
  d->active = false; d->initialized = false;
  if (d->window) d->window->removeEventFilter(this);
  if (d->pending) wp_presentation_feedback_destroy(d->pending);
  d->pending = nullptr;
  if (d->sync) wl_callback_destroy(d->sync);
  d->sync = nullptr;
  d->buffers.clear();
  if (d->presentation) wp_presentation_destroy(d->presentation);
  if (d->shm) wl_shm_destroy(d->shm);
  if (d->registry) wl_registry_destroy(d->registry);
  d->presentation = nullptr; d->shm = nullptr; d->registry = nullptr;
}
bool GeckoWaylandShmPresenter::eventFilter(QObject *object, QEvent *event) {
  if (object == d->window && event->type() == QEvent::Hide)
    d->fail(QStringLiteral("native presentation hidden"));
  if (object == d->window && event->type() == QEvent::PlatformSurface &&
      static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
    d->fail(QStringLiteral("native surface destroyed"));
  return QObject::eventFilter(object, event);
}
}
