#include "gecko_wayland_clipboard.h"

#include <QBuffer>
#include <QClipboard>
#include <QMimeData>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace dalinira::engine::wayland {

namespace {
constexpr int kMaxSources = 16, kMaxDevices = 8, kMaxManagers = 4;
const char kHtml[] = "text/html";
const char kPng[] = "image/png";
}  // namespace

const QStringList &ClipboardBroker::textMimeTypes() {
  static const QStringList types{QStringLiteral("text/plain;charset=utf-8"), QStringLiteral("UTF8_STRING"),
                                 QStringLiteral("text/plain")};
  return types;
}

struct ClipboardBroker::Source {
  ClipboardBroker *broker;
  wl_resource *resource;
  wl_client *client;
  QStringList mimes;
};
struct ClipboardBroker::Device {
  ClipboardBroker *broker;
  wl_resource *resource;
  wl_client *client;
};
struct ClipboardBroker::Offer {
  ClipboardBroker *broker;
  wl_resource *resource;
  wl_client *client;
  QStringList mimes;
  bool live = true;  // false once its client lost the keyboard or a newer offer replaced it
  Source *dragSource = nullptr;  // a drag offer: receive goes to this source
  bool desktop = false;          // a desktop drag offer
  bool dropped = false;          // ... that got the drop: may receive
};
struct ClipboardBroker::Reader {
  Source *source = nullptr;
  QString mime;
  int fd = -1;
  QByteArray data;
  bool done = false, failed = false;
  std::unique_ptr<QSocketNotifier> notifier;
  ~Reader() {
    notifier.reset();
    if (fd >= 0) close(fd);
  }
};
struct ClipboardBroker::Writer {
  int fd = -1;
  QByteArray data;
  qint64 offset = 0;
  std::unique_ptr<QSocketNotifier> notifier;
  std::unique_ptr<QTimer> deadline;
  ~Writer() {
    notifier.reset();
    if (fd >= 0) close(fd);
  }
};

namespace {
using Broker = ClipboardBroker;

int countFor(wl_client *client, const std::vector<Broker::Device *> &devices) {
  return int(std::count_if(devices.begin(), devices.end(), [client](auto *d) { return d->client == client; }));
}

// --- wl_data_source --------------------------------------------------------
void sourceOffer(wl_client *, wl_resource *resource, const char *mime) {
  auto *s = static_cast<Broker::Source *>(wl_resource_get_user_data(resource));
  if (!s || !mime) return;
  const QString m = QString::fromUtf8(mime);
  if (m.size() <= 255 && s->mimes.size() < 32 && !s->mimes.contains(m)) s->mimes.append(m);
}
void sourceDestroyRequest(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
void sourceSetActions(wl_client *, wl_resource *, uint32_t) {}
const struct wl_data_source_interface kSource = {sourceOffer, sourceDestroyRequest, sourceSetActions};
void sourceGone(wl_resource *resource) {
  auto *s = static_cast<Broker::Source *>(wl_resource_get_user_data(resource));
  if (!s) return;
  s->broker->sourceDestroyed(s);
  delete s;
}

// --- wl_data_offer ---------------------------------------------------------
void offerAccept(wl_client *, wl_resource *resource, uint32_t, const char *mime) {
  if (auto *o = static_cast<Broker::Offer *>(wl_resource_get_user_data(resource))) o->broker->dragAccepted(o, mime);
}
void offerReceive(wl_client *, wl_resource *resource, const char *mime, int32_t fd) {
  auto *o = static_cast<Broker::Offer *>(wl_resource_get_user_data(resource));
  if (!o) {
    close(fd);
    return;
  }
  o->broker->receive(o, mime, fd);
}
void offerDestroyRequest(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
void offerFinish(wl_client *, wl_resource *) {}
void offerSetActions(wl_client *, wl_resource *, uint32_t, uint32_t) {}
const struct wl_data_offer_interface kOffer = {offerAccept, offerReceive, offerDestroyRequest, offerFinish,
                                               offerSetActions};
void offerGone(wl_resource *resource) {
  auto *o = static_cast<Broker::Offer *>(wl_resource_get_user_data(resource));
  if (!o) return;
  o->broker->offerDestroyed(o);
  delete o;
}

// --- wl_data_device --------------------------------------------------------
void deviceStartDrag(wl_client *client, wl_resource *resource, wl_resource *source, wl_resource *origin,
                     wl_resource *, uint32_t) {
  auto *d = static_cast<Broker::Device *>(wl_resource_get_user_data(resource));
  if (d) d->broker->startDrag(client, source, origin);
  else if (source) wl_data_source_send_cancelled(source);
}
void deviceSetSelection(wl_client *client, wl_resource *resource, wl_resource *source, uint32_t) {
  auto *d = static_cast<Broker::Device *>(wl_resource_get_user_data(resource));
  if (d) d->broker->setSelection(client, resource, source);
}
void deviceRelease(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct wl_data_device_interface kDevice = {deviceStartDrag, deviceSetSelection, deviceRelease};
void deviceGone(wl_resource *resource) {
  auto *d = static_cast<Broker::Device *>(wl_resource_get_user_data(resource));
  if (!d) return;
  d->broker->deviceDestroyed(d);
  delete d;
}

// --- wl_data_device_manager -----------------------------------------------
void managerCreateSource(wl_client *client, wl_resource *resource, uint32_t id) {
  static_cast<Broker *>(wl_resource_get_user_data(resource))->sourceCreated(client, resource, id);
}
void managerGetDevice(wl_client *client, wl_resource *resource, uint32_t id, wl_resource *) {
  static_cast<Broker *>(wl_resource_get_user_data(resource))->deviceCreated(client, resource, id);
}
void managerRelease(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct wl_data_device_manager_interface kManager = {managerCreateSource, managerGetDevice, managerRelease};

struct Count {
  const void *impl;
  int n = 0;
};
wl_iterator_result countImpl(wl_resource *resource, void *data) {
  auto *c = static_cast<Count *>(data);
  if (wl_resource_instance_of(resource, &wl_data_source_interface, c->impl) ||
      wl_resource_instance_of(resource, &wl_data_device_manager_interface, c->impl))
    ++c->n;
  return WL_ITERATOR_CONTINUE;
}
int instances(wl_client *client, const void *impl) {
  Count c{impl};
  wl_client_for_each_resource(client, countImpl, &c);
  return c.n;
}

void bindManager(wl_client *client, void *data, uint32_t, uint32_t id) {
  if (instances(client, &kManager) >= kMaxManagers) {  // fatal by design
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource *manager = wl_resource_create(client, &wl_data_device_manager_interface, 1, id);
  if (!manager) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(manager, &kManager, data, nullptr);
}

bool setNonBlocking(int fd) {
  const int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
}  // namespace

ClipboardBroker::ClipboardBroker(wl_display *display, std::function<bool(wl_client *)> admitted, QClipboard *host,
                                 Limits limits, QObject *parent)
    : QObject(parent), display_(display), admitted_(std::move(admitted)), host_(host), limits_(limits) {
  // The global's visibility is the compositor's global filter (admitted
  // clients only).
  global_ = wl_global_create(display, &wl_data_device_manager_interface, 1, this, bindManager);
  if (host_) {
    connect(host_, &QClipboard::dataChanged, this, &ClipboardBroker::hostChanged);
    hostChanged();
  }
}

ClipboardBroker::~ClipboardBroker() {
  readers_.clear();
  writers_.clear();
  // Every client is destroyed before (compositor shutdown); anything left
  // forgets us.
  for (Device *d : devices_) wl_resource_set_user_data(d->resource, nullptr), delete d;
  for (Offer *o : offers_) wl_resource_set_user_data(o->resource, nullptr), delete o;
  devices_.clear();
  offers_.clear();
  if (global_) wl_global_destroy(global_);
}

void ClipboardBroker::sourceCreated(wl_client *client, wl_resource *manager, uint32_t id) {
  if (instances(client, &kSource) >= kMaxSources) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *resource = wl_resource_create(client, &wl_data_source_interface, 1, id);
  if (!resource) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource_set_implementation(resource, &kSource, new Source{this, resource, client, {}}, sourceGone);
}

void ClipboardBroker::deviceCreated(wl_client *client, wl_resource *manager, uint32_t id) {
  if (countFor(client, devices_) >= kMaxDevices) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *resource = wl_resource_create(client, &wl_data_device_interface, 1, id);
  if (!resource) {
    wl_resource_post_no_memory(manager);
    return;
  }
  auto *d = new Device{this, resource, client};
  wl_resource_set_implementation(resource, &kDevice, d, deviceGone);
  devices_.push_back(d);
  if (client == focus_) offerTo(client);
}

void ClipboardBroker::setSelection(wl_client *client, wl_resource *, wl_resource *sourceResource) {
  Source *source = sourceResource ? static_cast<Source *>(wl_resource_get_user_data(sourceResource)) : nullptr;
  if (source && source->client != client) return;  // not its own source
  if (source == selection_) return;
  cancelSelection();
  selection_ = source;
  if (!source) return;
  // Only the page the user is in may write the desktop clipboard.
  if (client != focus_ || !admitted_ || !admitted_(client)) {
    ++counters_.refusedUnfocused;
    return;
  }
  publish(source);
}

void ClipboardBroker::cancelSelection() {
  if (readSource_ && readSource_ == selection_) {  // only the selection's own read
    readers_.clear();
    readDone_ = {};
    readSource_ = nullptr;
  }
  if (selection_) wl_data_source_send_cancelled(selection_->resource);
  selection_ = nullptr;
}

void ClipboardBroker::publish(Source *source) {
  readSource(source, false, [this](QMimeData *mime) { publishToHost(mime); });
}

void ClipboardBroker::readSource(Source *source, bool withUris, std::function<void(QMimeData *)> done) {
  // A read still in progress ends with nothing (its caller never waits forever).
  if (auto previous = std::move(readDone_)) {
    readDone_ = {};
    previous(nullptr);
  }
  readers_.clear();
  readDone_ = std::move(done);
  readSource_ = source;
  QStringList wanted;
  if (withUris && source->mimes.contains(QStringLiteral("text/uri-list"))) wanted.append(QStringLiteral("text/uri-list"));
  for (const QString &m : textMimeTypes())
    if (source->mimes.contains(m)) {
      wanted.append(m);
      break;
    }
  for (const char *m : {kHtml, kPng})
    if (source->mimes.contains(QLatin1String(m))) wanted.append(QLatin1String(m));
  for (const QString &mime : std::as_const(wanted)) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) continue;
    wl_data_source_send_send(source->resource, mime.toUtf8().constData(), fds[1]);
    close(fds[1]);
    auto reader = std::make_unique<Reader>();
    reader->source = source;
    reader->mime = mime;
    reader->fd = fds[0];
    reader->notifier = std::make_unique<QSocketNotifier>(fds[0], QSocketNotifier::Read);
    Reader *raw = reader.get();
    connect(reader->notifier.get(), &QSocketNotifier::activated, this, [this, raw] {
      char buf[65536];
      for (;;) {
        const ssize_t n = read(raw->fd, buf, sizeof buf);
        if (n > 0) {
          if (raw->data.size() + n > limits_.maxBytes) {
            raw->failed = raw->done = true;
            break;
          }
          raw->data.append(buf, int(n));
          continue;
        }
        if (n == 0) raw->done = true;
        else if (errno != EAGAIN && errno != EINTR) raw->failed = raw->done = true;
        break;
      }
      if (raw->done) {
        raw->notifier->setEnabled(false);
        finishRead();
      }
    });
    readers_.push_back(std::move(reader));
  }
  wl_display_flush_clients(display_);
  if (readers_.empty()) {
    auto cb = std::move(readDone_);
    readDone_ = {};
    readSource_ = nullptr;
    if (cb) cb(nullptr);
    return;
  }
  // A source that never finishes yields nothing.
  QTimer::singleShot(limits_.transferTimeoutMs, this, [this, source] {
    if (readSource_ != source || readers_.empty()) return;
    bool pending = false;
    for (auto &r : readers_)
      if (!r->done) pending = true, r->failed = r->done = true;
    if (pending) ++counters_.transfersAborted;
    finishRead();
  });
}

void ClipboardBroker::finishRead() {
  for (auto &r : readers_)
    if (!r->done) return;
  // Called from a reader's own notifier: the readers are deleted on the
  // next turn, never inside that signal.
  auto finished = std::make_shared<std::vector<std::unique_ptr<Reader>>>(std::move(readers_));
  readers_.clear();
  QTimer::singleShot(0, this, [finished] {});
  auto *mime = new QMimeData;
  bool any = false;
  for (auto &r : *finished) {
    if (r->failed) {
      ++counters_.transfersAborted;
      continue;
    }
    counters_.bytesRead += r->data.size();
    if (textMimeTypes().contains(r->mime)) {
      mime->setText(QString::fromUtf8(r->data));
      any = true;
    } else if (r->mime == QLatin1String(kHtml)) {
      mime->setHtml(QString::fromUtf8(r->data));
      any = true;
    } else if (r->mime == QLatin1String(kPng)) {
      const QImage image = QImage::fromData(r->data, "PNG");
      if (!image.isNull()) {
        mime->setImageData(image);
        any = true;
      }
    } else if (r->mime == QLatin1String("text/uri-list")) {
      QList<QUrl> urls;
      for (const QByteArray &line : r->data.split('\n')) {
        const QByteArray t = line.trimmed();
        if (t.isEmpty() || t.startsWith('#')) continue;
        const QUrl url = QUrl::fromEncoded(t, QUrl::StrictMode);
        if (url.isValid() && (url.isLocalFile() || url.scheme() == QLatin1String("http") ||
                              url.scheme() == QLatin1String("https")))
          urls.append(url);
      }
      if (!urls.isEmpty()) {
        mime->setUrls(urls);
        any = true;
      }
    }
  }
  auto cb = std::move(readDone_);
  readDone_ = {};
  readSource_ = nullptr;
  if (!any) {
    delete mime;
    mime = nullptr;
  }
  if (cb) cb(mime);
  else delete mime;
}

void ClipboardBroker::publishToHost(QMimeData *mime) {
  if (!mime || !host_) {
    delete mime;
    return;
  }
  ++counters_.published;
  publishing_ = true;
  host_->setMimeData(mime);  // the clipboard owns it
  publishing_ = false;
  // Kept for pages as the desktop's content now.
  hostText_ = mime->hasText() ? mime->text() : QString();
  hostHtml_ = mime->hasHtml() ? mime->html() : QString();
  hostImage_ = mime->hasImage() ? qvariant_cast<QImage>(mime->imageData()) : QImage();
}

void ClipboardBroker::hostChanged() {
  if (publishing_ || !host_) return;
  const QMimeData *mime = host_->mimeData();
  hostText_ = mime && mime->hasText() ? mime->text() : QString();
  hostHtml_ = mime && mime->hasHtml() ? mime->html() : QString();
  hostImage_ = mime && mime->hasImage() ? qvariant_cast<QImage>(mime->imageData()) : QImage();
  // Someone else owns the clipboard now: a page's selection is over.
  if (selection_ && selection_->client == focus_) cancelSelection();
  if (focus_) offerTo(focus_);
}

void ClipboardBroker::setFocusClient(wl_client *client) {
  if (client == focus_) return;
  // The user went to another page or the chrome: a drag in progress ends.
  if (drag_.active && client != drag_.client) endDrag(true);
  if (focus_) killOffers(focus_);
  focus_ = client;
  if (client && admitted_ && admitted_(client)) offerTo(client);
}

void ClipboardBroker::killOffers(wl_client *client) {
  for (Offer *o : offers_)
    if (o->client == client && !o->dragSource) o->live = false;
}

void ClipboardBroker::offerTo(wl_client *client) {
  killOffers(client);
  QStringList mimes;
  if (!hostText_.isNull()) mimes += textMimeTypes();
  if (!hostHtml_.isNull()) mimes.append(QLatin1String(kHtml));
  if (!hostImage_.isNull()) mimes.append(QLatin1String(kPng));
  for (Device *d : devices_) {
    if (d->client != client) continue;
    if (mimes.isEmpty()) {
      wl_data_device_send_selection(d->resource, nullptr);
      continue;
    }
    wl_resource *resource = wl_resource_create(client, &wl_data_offer_interface, wl_resource_get_version(d->resource), 0);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *o = new Offer{this, resource, client, mimes, true};
    wl_resource_set_implementation(resource, &kOffer, o, offerGone);
    offers_.push_back(o);
    wl_data_device_send_data_offer(d->resource, resource);
    for (const QString &m : std::as_const(mimes)) wl_data_offer_send_offer(resource, m.toUtf8().constData());
    wl_data_device_send_selection(d->resource, resource);
    ++counters_.offersSent;
  }
  wl_display_flush_clients(display_);
}

QByteArray ClipboardBroker::bytesFor(const QString &mime) const {
  if (textMimeTypes().contains(mime)) return hostText_.toUtf8();
  if (mime == QLatin1String(kHtml)) return hostHtml_.toUtf8();
  if (mime == QLatin1String(kPng) && !hostImage_.isNull()) {
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    hostImage_.save(&buffer, "PNG");
    return png;
  }
  return {};
}

void ClipboardBroker::receive(Offer *offer, const char *mime, int fd) {
  const QString m = QString::fromUtf8(mime ? mime : "");
  if (offer->desktop) {
    // Only after the drop, only a dragged type: a page the drag merely
    // passed over reads nothing.
    if (!offer->dropped) ++counters_.desktopReceivesBeforeDrop;
    if (!offer->dropped || !offer->mimes.contains(m) || !droppedData_.contains(m) || !setNonBlocking(fd)) {
      ++counters_.receivesRefused;
      close(fd);
      return;
    }
    startWriter(fd, droppedData_.value(m), &counters_.desktopDropsServed);
    return;
  }
  if (offer->dragSource) {
    // A drag inside one client: the source serves its own target directly
    // (libwayland passes a duplicate; ours is closed).
    if (!offer->live || offer->dragSource->client != offer->client || !offer->mimes.contains(m)) {
      ++counters_.receivesRefused;
      close(fd);
      return;
    }
    wl_data_source_send_send(offer->dragSource->resource, m.toUtf8().constData(), fd);
    close(fd);
    ++counters_.dragTransfers;
    wl_display_flush_clients(display_);
    return;
  }
  // A dead offer (the page lost the keyboard), another client's, or a type
  // that was not offered: nothing is written.
  if (!offer->live || offer->client != focus_ || !offer->mimes.contains(m) || !setNonBlocking(fd)) {
    ++counters_.receivesRefused;
    close(fd);
    return;
  }
  QByteArray data = bytesFor(m);
  if (data.size() > limits_.maxBytes) {
    ++counters_.receivesRefused;
    close(fd);
    return;
  }
  startWriter(fd, std::move(data), &counters_.pastesServed);
}

void ClipboardBroker::startWriter(int fd, QByteArray data, int *completedCounter) {
  auto writer = std::make_unique<Writer>();
  writer->fd = fd;
  writer->data = std::move(data);
  writer->notifier = std::make_unique<QSocketNotifier>(fd, QSocketNotifier::Write);
  writer->deadline = std::make_unique<QTimer>();
  writer->deadline->setSingleShot(true);
  Writer *raw = writer.get();
  const auto drop = [this, raw, completedCounter](bool complete) {
    if (complete) {
      ++*completedCounter;
      counters_.bytesWritten += raw->offset;
    } else {
      ++counters_.transfersAborted;
    }
    auto it = std::find_if(writers_.begin(), writers_.end(), [raw](auto &w) { return w.get() == raw; });
    if (it != writers_.end()) {
      raw->notifier->setEnabled(false);
      // Deleted on the next turn: never inside its own signal.
      Writer *released = it->release();
      writers_.erase(it);
      QTimer::singleShot(0, this, [released] { delete released; });
    }
  };
  connect(raw->notifier.get(), &QSocketNotifier::activated, this, [raw, drop] {
    while (raw->offset < raw->data.size()) {
      const ssize_t n = write(raw->fd, raw->data.constData() + raw->offset, size_t(raw->data.size() - raw->offset));
      if (n > 0) {
        raw->offset += n;
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
      drop(false);  // EPIPE: the reader went away
      return;
    }
    drop(true);
  });
  connect(raw->deadline.get(), &QTimer::timeout, this, [drop] { drop(false); });
  raw->deadline->start(limits_.transferTimeoutMs);
  writers_.push_back(std::move(writer));
}

// --- drag and drop (inside one client) -------------------------------------

void ClipboardBroker::startDrag(wl_client *client, wl_resource *sourceResource, wl_resource *origin) {
  Source *source = sourceResource ? static_cast<Source *>(wl_resource_get_user_data(sourceResource)) : nullptr;
  // A drag without a source (client-internal by protocol) or one that is
  // not the focused page's own, held-button drag: nothing happens.
  const bool allowed = source && source->client == client && !drag_.active && origin &&
                       wl_resource_get_client(origin) == client && client == focus_ && admitted_ &&
                       admitted_(client) && dragAllowed_ && dragAllowed_(client, origin);
  if (!allowed) {
    ++counters_.dragsRefused;
    if (source) wl_data_source_send_cancelled(source->resource);
    return;
  }
  drag_ = DragState();
  drag_.active = true;
  drag_.client = client;
  drag_.source = source;
  ++counters_.dragsStarted;
}

void ClipboardBroker::dragMotion(wl_resource *surface, double x, double y, quint32 time) {
  if (!drag_.active || drag_.exporting) return;
  if (surface && wl_resource_get_client(surface) != drag_.client) surface = nullptr;  // never another client
  if (surface != drag_.target) {
    dragLeave();
    if (surface) {
      const quint32 serial = wl_display_next_serial(display_);
      for (Device *d : devices_) {
        if (d->client != drag_.client) continue;
        wl_resource *resource =
            wl_resource_create(d->client, &wl_data_offer_interface, wl_resource_get_version(d->resource), 0);
        if (!resource) {
          wl_client_post_no_memory(d->client);
          return;
        }
        auto *o = new Offer{this, resource, d->client, drag_.source->mimes, true, drag_.source};
        wl_resource_set_implementation(resource, &kOffer, o, offerGone);
        offers_.push_back(o);
        wl_data_device_send_data_offer(d->resource, resource);
        for (const QString &m : std::as_const(o->mimes)) wl_data_offer_send_offer(resource, m.toUtf8().constData());
        wl_data_device_send_enter(d->resource, serial, surface, wl_fixed_from_double(x), wl_fixed_from_double(y),
                                  resource);
      }
      drag_.target = surface;
    }
  } else if (surface) {
    for (Device *d : devices_)
      if (d->client == drag_.client)
        wl_data_device_send_motion(d->resource, time, wl_fixed_from_double(x), wl_fixed_from_double(y));
  }
  wl_display_flush_clients(display_);
}

void ClipboardBroker::dragAccepted(Offer *offer, const char *mime) {
  if (offer->desktop) {
    if (desktop_.active && offer->live && offer->client == desktop_.client)
      desktop_.accepted = mime ? QString::fromUtf8(mime) : QString();
    return;
  }
  if (!drag_.active || offer->dragSource != drag_.source || !offer->live) return;
  drag_.accepted = mime ? QString::fromUtf8(mime) : QString();
  wl_data_source_send_target(drag_.source->resource, mime);
}

void ClipboardBroker::dragLeave() {
  if (!drag_.target) return;
  for (Device *d : devices_)
    if (d->client == drag_.client) wl_data_device_send_leave(d->resource);
  // Offers of a left surface can no longer accept or receive.
  for (Offer *o : offers_)
    if (o->dragSource == drag_.source && o->live) o->live = false;
  drag_.target = nullptr;
  drag_.accepted.clear();
}

bool ClipboardBroker::dragExport(std::function<void(QMimeData *)> ready) {
  if (!drag_.active || drag_.exporting || !drag_.source) return false;
  dragLeave();
  drag_.exporting = true;
  ++counters_.exports;
  readSource(drag_.source, true, std::move(ready));
  return true;
}

void ClipboardBroker::finishDesktopExport(bool dropped) {
  if (!drag_.active || !drag_.exporting) return;
  if (dropped) {
    ++counters_.exportsDropped;
    drag_ = DragState();  // the source's data went to the desktop
    return;
  }
  endDrag(true);
}

void ClipboardBroker::dragDrop() {
  if (!drag_.active) return;
  if (drag_.exporting) {
    // Released before the desktop drag could start: nothing is exported.
    readers_.clear();
    readDone_ = {};
    readSource_ = nullptr;
    endDrag(true);
    return;
  }
  if (!drag_.target || drag_.accepted.isEmpty()) {
    endDrag(true);
    return;
  }
  for (Device *d : devices_)
    if (d->client == drag_.client) wl_data_device_send_drop(d->resource);
  ++counters_.drops;
  // The target's offers stay live for its receive; the drag is over.
  drag_.active = false;
  drag_.target = nullptr;
  wl_display_flush_clients(display_);
}

void ClipboardBroker::dragCancel() { endDrag(true); }

// --- desktop -> page drag ---------------------------------------------------

void ClipboardBroker::desktopDragEnter(wl_resource *surface, double x, double y, const QMimeData *mime) {
  desktopDragLeave();
  desktop_ = DesktopDrag();
  if (!mime) return;
  // Snapshot of the allow-listed types (bounded).
  const auto add = [this](const QString &type, const QByteArray &bytes) {
    if (bytes.size() <= limits_.maxBytes && !desktop_.mimes.contains(type)) {
      desktop_.mimes.append(type);
      desktop_.data.insert(type, bytes);
    }
  };
  if (mime->hasUrls()) {
    QByteArray list;
    for (const QUrl &url : mime->urls())
      if (url.isValid() && (url.isLocalFile() || url.scheme() == QLatin1String("http") ||
                            url.scheme() == QLatin1String("https")))
        list += url.toEncoded() + "\r\n";
    if (!list.isEmpty()) add(QStringLiteral("text/uri-list"), list);
  }
  if (mime->hasText())
    for (const QString &t : textMimeTypes()) add(t, mime->text().toUtf8());
  if (mime->hasHtml()) add(QLatin1String(kHtml), mime->html().toUtf8());
  if (mime->hasImage()) {
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    qvariant_cast<QImage>(mime->imageData()).save(&buffer, "PNG");
    if (!png.isEmpty()) add(QLatin1String(kPng), png);
  }
  if (desktop_.mimes.isEmpty()) return;
  desktop_.active = true;
  desktopEnterSurface(surface, x, y);
}

void ClipboardBroker::desktopEnterSurface(wl_resource *surface, double x, double y) {
  wl_client *client = surface ? wl_resource_get_client(surface) : nullptr;
  if (!surface || !admitted_ || !admitted_(client)) return;
  desktop_.client = client;
  desktop_.target = surface;
  desktop_.accepted.clear();
  const quint32 serial = wl_display_next_serial(display_);
  for (Device *d : devices_) {
    if (d->client != client) continue;
    wl_resource *resource = wl_resource_create(client, &wl_data_offer_interface, wl_resource_get_version(d->resource), 0);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto *o = new Offer{this, resource, client, desktop_.mimes, true, nullptr, true, false};
    wl_resource_set_implementation(resource, &kOffer, o, offerGone);
    offers_.push_back(o);
    wl_data_device_send_data_offer(d->resource, resource);
    for (const QString &m : std::as_const(desktop_.mimes)) wl_data_offer_send_offer(resource, m.toUtf8().constData());
    wl_data_device_send_enter(d->resource, serial, surface, wl_fixed_from_double(x), wl_fixed_from_double(y), resource);
  }
  wl_display_flush_clients(display_);
}

void ClipboardBroker::desktopLeaveSurface() {
  if (!desktop_.target) return;
  for (Device *d : devices_)
    if (d->client == desktop_.client) wl_data_device_send_leave(d->resource);
  for (Offer *o : offers_)
    if (o->desktop && !o->dropped) o->live = false;
  desktop_.target = nullptr;
  desktop_.client = nullptr;
  desktop_.accepted.clear();
  wl_display_flush_clients(display_);
}

void ClipboardBroker::desktopDragMotion(wl_resource *surface, double x, double y, quint32 time) {
  if (!desktop_.active) return;
  if (surface != desktop_.target) {
    desktopLeaveSurface();
    desktopEnterSurface(surface, x, y);
    return;
  }
  if (!surface) return;
  for (Device *d : devices_)
    if (d->client == desktop_.client)
      wl_data_device_send_motion(d->resource, time, wl_fixed_from_double(x), wl_fixed_from_double(y));
  wl_display_flush_clients(display_);
}

void ClipboardBroker::desktopDragLeave() {
  if (!desktop_.active) return;
  desktopLeaveSurface();
  desktop_ = DesktopDrag();
}

bool ClipboardBroker::desktopDragDrop() {
  if (!desktop_.active || !desktop_.target || desktop_.accepted.isEmpty()) {
    desktopDragLeave();
    return false;
  }
  // Earlier drops' offers can no longer read; this drop's can.
  for (Offer *o : offers_)
    if (o->desktop) o->dropped = false;
  for (Offer *o : offers_)
    if (o->desktop && o->live && o->client == desktop_.client) o->dropped = true;
  droppedData_ = desktop_.data;
  for (Device *d : devices_)
    if (d->client == desktop_.client) wl_data_device_send_drop(d->resource);
  ++counters_.desktopDrops;
  desktop_ = DesktopDrag();
  wl_display_flush_clients(display_);
  return true;
}

void ClipboardBroker::endDrag(bool cancelSource) {
  if (!drag_.active) return;
  dragLeave();
  if (cancelSource && drag_.source) wl_data_source_send_cancelled(drag_.source->resource);
  drag_ = DragState();
  wl_display_flush_clients(display_);
}

void ClipboardBroker::sourceDestroyed(Source *source) {
  if (drag_.source == source) {
    if (drag_.active) dragLeave();
    drag_ = DragState();
  }
  for (Offer *o : offers_)
    if (o->dragSource == source) o->dragSource = nullptr, o->live = false;
  if (selection_ == source) {
    readers_.clear();
    selection_ = nullptr;
  }
  readers_.erase(std::remove_if(readers_.begin(), readers_.end(), [source](auto &r) { return r->source == source; }),
                 readers_.end());
  if (readSource_ == source) {
    readDone_ = {};
    readSource_ = nullptr;
  }
}

void ClipboardBroker::deviceDestroyed(Device *device) {
  devices_.erase(std::remove(devices_.begin(), devices_.end(), device), devices_.end());
}

void ClipboardBroker::offerDestroyed(Offer *offer) {
  offers_.erase(std::remove(offers_.begin(), offers_.end(), offer), offers_.end());
}

}  // namespace dalinira::engine::wayland
