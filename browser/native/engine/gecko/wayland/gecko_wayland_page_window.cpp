#include "gecko_wayland_page_window.h"

#include <QBackingStore>
#include <QDebug>
#include <QLoggingCategory>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QCursor>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QTimer>
#include <QWaylandClient>
#include <QWaylandBufferRef>
#include <QWaylandCompositor>
#include <QWaylandOutput>
#include <QWaylandSeat>
#include <QWaylandSurface>
#include <QWaylandView>
#include <QWaylandXdgShell>
#include <QtWaylandCompositor/private/qwaylandsurface_p.h>  // applied opaque region (no public API)
#include <QWheelEvent>
#include <QWidget>
#include <QtMath>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <atomic>
#include <cstring>

#include "gecko_wayland_dmabuf_readback.h"
#include "gecko_wayland_fractional_scale.h"
#include "gecko_wayland_gpu_device.h"  // GpuSourceLease
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
#include "gecko_wayland_gl_presenter.h"
#endif
#include "gecko_wayland_linux_dmabuf.h"
#include "gecko_wayland_text_input.h"
#include "gecko_wayland_clipboard.h"
#include <QDateTime>
#include <QDrag>
#include <QMimeData>
#include <QDropEvent>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QInputMethodQueryEvent>
#include "gecko_wayland_frame.h"

// wl_shm formats are little-endian words; QImage's ARGB32/RGB32 are native
// words. They are the same bytes only on a little-endian host.
#if Q_BYTE_ORDER != Q_LITTLE_ENDIAN
#error                                                                         \
    "the shm copy maps ARGB8888/XRGB8888 to QImage ARGB32/RGB32: little-endian hosts only"
#endif

namespace dalinira::engine::wayland {

// The page's wl_output. Its global is identified for the compositor's global
// filter (visible only to clients of the page's host); see
// GeckoWaylandCompositor::beginOutputInit.
class PageOutput : public QWaylandOutput {
public:
  PageOutput(GeckoWaylandCompositor *owner, QWindow *window, qint64 hostPid)
      : QWaylandOutput(owner->waylandCompositor(), window), owner_(owner),
        hostPid_(hostPid) {}

protected:
  void initialize() override {
    const bool first = !initialized_;
    initialized_ = true;
    if (first && owner_)
      owner_->beginOutputInit(this, hostPid_);
    QWaylandOutput::initialize();
    if (first && owner_)
      owner_->endOutputInit(this);
  }

private:
  QPointer<GeckoWaylandCompositor> owner_;
  qint64 hostPid_ = 0;
  bool initialized_ = false;
};

namespace {

quint64 keyId(const QKeyEvent *event) {
  return event->nativeScanCode() ? (quint64(1) << 32) | event->nativeScanCode()
                                 : quint64(uint(event->key()));
}

} // namespace

GeckoWaylandPageWindow::GeckoWaylandPageWindow(
    GeckoWaylandCompositor *compositor, const SurfaceBinding &binding)
    : QWindow(static_cast<QWindow *>(nullptr)), compositor_(compositor),
      binding_(binding) {
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
  // Intel GPU transport (a dma-buf import device is set): GL presentation
  // when Qt's EGL display can import dma-bufs; otherwise raster, reported.
  if (compositor && compositor->dmabufImportDevice()) {
    glMode_ = GeckoWaylandGlPresenter::supported(&glWhy_);
    if (!glMode_) qWarning().noquote() << "gecko-wayland:" << glWhy_ << "- using raster presentation";
  } else {
    glWhy_ = QStringLiteral("not the GPU transport");
  }
#else
  glWhy_ = QStringLiteral("built without DALINIRA_NATIVE_WAYLAND_GPU");
#endif
  setSurfaceType(glMode_ ? QSurface::OpenGLSurface : QSurface::RasterSurface);
  setFlag(Qt::FramelessWindowHint);
  if (!glMode_) backingStore_ = new QBackingStore(this);
  output_ = new PageOutput(compositor, this, binding.hostPid);
  output_->setManufacturer(QStringLiteral("DaliNira"));
  output_->setModel(QStringLiteral(
      "DaliNira page")); // constant: no window id or other identity
  output_->setSizeFollowsWindow(true);
  if (QWaylandSeat *pointerSeat = seat()) {
    connect(pointerSeat, &QWaylandSeat::cursorSurfaceRequested, this,
            &GeckoWaylandPageWindow::handleCursorRequest);
  }
  if (SeatKeyboard *keyboard =
          compositor ? compositor->seatKeyboard() : nullptr) {
    // Another page (or nothing) taking the keyboard: this page's next
    // configure must drop `activated`.
    connect(keyboard, &SeatKeyboard::focusChanged, this,
            [this](QWaylandSurface *now, QWaylandSurface *before) {
              QWaylandSurface *mine = rootSurface();
              // Another page took the keyboard: a pending request of this one
              // is dropped (focus intent changed).
              if (now && now != mine && !ownsKeyboardFocus() && wantKeyboard_ && !gateOpen_)
                wantKeyboard_ = false;
              const bool wasPopup = before && before != mine &&
                  std::any_of(popups_.begin(), popups_.end(), [before](const PopupEntry &e) {
                    return e.node && e.node->surface == before;
                  });
              if (!mine || (now != mine && before != mine && !wasPopup))
                return;
              if ((before == mine || wasPopup) && !ownsKeyboardFocus()) {
                wantKeyboard_ = false;
                forgetKeys(); // the client got wl_keyboard.leave
              }
              sendConfigure();
            });
  }
  // A pending keyboard request (gate closed) belongs to the focus situation
  // it was made in: when Qt's focus moves on (to anything but this page),
  // the user is elsewhere and the request is dropped.
  auto dropPendingOnMove = [this] {
    if (!hasPendingFocus())
      return;
    QWindow *window = QGuiApplication::focusWindow();
    if (window == this)
      return;
    if (QGuiApplication::focusObject() != pendingFocusObject_ ||
        window != pendingFocusWindow_)
      wantKeyboard_ = false;
  };
  connect(qGuiApp, &QGuiApplication::focusObjectChanged, this,
          dropPendingOnMove);
  connect(qGuiApp, &QGuiApplication::focusWindowChanged, this,
          dropPendingOnMove);
  connect(&ackTimer_, &QTimer::timeout, this, [this] {
    if (!gateOpen_ && toplevel_ && isExposed())
      failPresentation(QStringLiteral("the host window did not acknowledge the "
                                      "page configure within %1 ms")
                           .arg(ackWaitMs_));
  });
  connect(&fenceTimeoutTimer_, &QTimer::timeout, this, [this] {
    qWarning().noquote()
        << "gecko-wayland: content readiness fence deadline expired:"
        << "window=" << binding_.windowId
        << "expectedDocument=" << fenceDocumentId_
        << "requiresDocument=" << fenceRequiresDocument_
        << "documentSettled=" << documentSettled_
        << "targetSize=" << fenceTargetSize_
        << "pageSize=" << size()
        << "commits=" << commits_
        << "armedAtCommit=" << fenceArmedAtCommit_
        << "sealsAccepted=" << (compositor_ && compositor_->appliedIndex_ ? compositor_->appliedIndex_->sealsAccepted() : 0)
        << "lastFenceCheck=" << QJsonDocument(lastFenceCheck_).toJson(QJsonDocument::Compact);
    // Not certified in time: fail closed without killing the window. Every
    // retained picture is dropped (nothing uncertified is shown), input stays
    // stopped, and the fence keeps waiting: the document's first sealed paint
    // still lifts it. Quarantining here blacked out the window for good (its
    // single-use tag cannot attach again).
    if (!awaitingContentReady_ || stale_) return;
    ++fenceDeadlinesExpired_;
    for (const auto &n : nodes_) setContent(n.get(), QImage());
    frame_ = QImage();
    scheduleRender();
  });
  dmabufPollTimer_.setInterval(4);
  connect(&dmabufPollTimer_, &QTimer::timeout, this, &GeckoWaylandPageWindow::pollDmabufImport);
  applyScale();
}

GeckoWaylandPageWindow::~GeckoWaylandPageWindow() {
  if (watchedTop_)
    watchedTop_->removeEventFilter(this);
  detachFromCompositor();
  gl_.reset();  // its context and held frames go before the surface
  delete backingStore_;
}

void GeckoWaylandPageWindow::post(std::function<void()> fn) {
  QMetaObject::invokeMethod(this, std::move(fn), Qt::QueuedConnection);
}

QWaylandSeat *GeckoWaylandPageWindow::seat() const {
  return compositor_ && compositor_->waylandCompositor()
             ? compositor_->waylandCompositor()->defaultSeat()
             : nullptr;
}

QWaylandSurface *GeckoWaylandPageWindow::rootSurface() const {
  Node *node = root();
  return node ? node->surface.data() : nullptr;
}

std::optional<AppliedCommit> GeckoWaylandPageWindow::appliedCommit(QWaylandSurface *surface) const {
  const Node *n = surface ? nodeFor(surface) : root();
  return n ? n->applied : std::nullopt;
}

// --- surface tree -----------------------------------------------------------

GeckoWaylandPageWindow::Node *
GeckoWaylandPageWindow::nodeFor(QWaylandSurface *surface) const {
  for (const auto &node : nodes_)
    if (node->surface == surface)
      return node.get();
  return nullptr;
}

GeckoWaylandPageWindow::Node *
GeckoWaylandPageWindow::addNode(QWaylandSurface *surface, Node *parent) {
  auto node = std::make_unique<Node>();
  node->surface = surface;
  node->parent = parent;
  node->client = surface->waylandClient();
  node->clientSerial =
      compositor_ ? compositor_->clientSerial(node->client) : 0;
  node->view = std::make_unique<QWaylandView>(this);
  node->view->setSurface(surface);
  node->view->setOutput(output_);
  node->view->setPrimary();
  Node *raw = node.get();
  if (!parent) {
    nodes_.insert(nodes_.begin(), std::move(node));
  } else {
    // wl_subcompositor.get_subsurface: the new sub-surface goes on top of
    // its parent's children, i.e. right after the parent's subtree (which
    // is contiguous after the parent), not above the rest of the tree.
    auto isWithin = [parent](const Node *n) {
      for (const Node *p = n->parent; p; p = p->parent)
        if (p == parent)
          return true;
      return false;
    };
    auto at =
        std::find_if(nodes_.begin(), nodes_.end(),
                     [parent](const auto &n) { return n.get() == parent; });
    if (at != nodes_.end())
      ++at;
    while (at != nodes_.end() && isWithin(at->get()))
      ++at;
    nodes_.insert(at, std::move(node));
  }
  // redraw: emitted for every commit of this surface (the new state applied).
  connect(surface, &QWaylandSurface::redraw, this, [this, surface] {
    ++commits_;
    captureCommit(nodeFor(surface));
    captureAppliedFromCache();
    if (!gateOpen_ && toplevel_ && surface == rootSurface())
      noteCommitWhileClosed();
    checkGate();
    scheduleRender();
  });
  connect(surface, &QWaylandSurface::surfaceDestroyed, this, [this, surface] {
    Node *n = nodeFor(surface);
    if (!n)
      return;
    if (n == root())
      detachSurface(QStringLiteral("surface destroyed"));
    else
      removeNode(n);
  });
  if (parent) {
    connect(surface, &QWaylandSurface::subsurfacePositionChanged, this,
            [this, surface](const QPoint &pos) {
              if (Node *n = nodeFor(surface)) {
                n->position = pos;
                scheduleRender();
              }
            });
    auto restack = [this, surface](QWaylandSurface *sibling, bool above) {
      // The node moves with its whole subtree (kept contiguous).
      Node *moving = nodeFor(surface);
      Node *target = nodeFor(sibling);
      if (!moving || !target || moving == target || moving == root())
        return;
      auto within = [](const Node *n, const Node *top) {
        for (const Node *p = n; p; p = p->parent)
          if (p == top)
            return true;
        return false;
      };
      if (within(target, moving))
        return; // a descendant is no valid reference
      std::vector<std::unique_ptr<Node>> block;
      for (auto it = nodes_.begin(); it != nodes_.end();) {
        if (within(it->get(), moving)) {
          block.push_back(std::move(*it));
          it = nodes_.erase(it);
        } else {
          ++it;
        }
      }
      auto to =
          std::find_if(nodes_.begin(), nodes_.end(),
                       [target](const auto &n) { return n.get() == target; });
      if (to != nodes_.end() && above) {
        ++to;
        // Above a sibling: above its subtree too. Above the parent: right
        // above the parent itself, under the parent's other children.
        if (target != moving->parent)
          while (to != nodes_.end() && within(to->get(), target))
            ++to;
      }
      if (to == nodes_.begin() && !nodes_.empty())
        ++to; // never below the root's slot
      nodes_.insert(to, std::make_move_iterator(block.begin()),
                    std::make_move_iterator(block.end()));
      scheduleRender();
    };
    connect(surface, &QWaylandSurface::subsurfacePlaceAbove, this,
            [restack](QWaylandSurface *sibling) { restack(sibling, true); });
    connect(surface, &QWaylandSurface::subsurfacePlaceBelow, this,
            [restack](QWaylandSurface *sibling) { restack(sibling, false); });
  }
  if (compositor_ && compositor_->fractionalScale())
    compositor_->fractionalScale()->setPreferredScale(surface, scale120_);
  captureCommit(raw); // whatever the surface already committed
  return raw;
}

void GeckoWaylandPageWindow::removeNode(Node *node) {
  // Before any node goes: a popup that had the keyboard may be among them.
  const bool hadKeyboard = ownsKeyboardFocus();
  QList<Node *> doomed{node};
  for (int i = 0; i < doomed.size(); ++i)
    for (const auto &n : nodes_)
      if (n->parent == doomed[i])
        doomed.append(n.get());
  if (grab_ && doomed.contains(grab_))
    grab_ = nullptr;
  // The GPU node is going: its import stream (leases, held frame) goes with
  // it before the node is freed (gpuNode_ must never dangle).
  if (gpuNode_ && doomed.contains(gpuNode_))
    dropDmabufImport();
  QWaylandSeat *s = seat();
  for (Node *d : doomed) {
    if (s && s->mouseFocus() == d->view.get())
      s->setMouseFocus(nullptr);
    if (d->surface)
      disconnect(d->surface, nullptr, this, nullptr);
    releaseContent(d);
  }
  nodes_.erase(
      std::remove_if(nodes_.begin(), nodes_.end(),
                     [&](const auto &n) { return doomed.contains(n.get()); }),
      nodes_.end());
  prunePopups(hadKeyboard);
  scheduleRender();
}

// --- popups ---------------------------------------------------------------

bool GeckoWaylandPageWindow::adoptPopup(QWaylandXdgPopup *popup, QWaylandXdgSurface *xdgSurface, quint32 objectId) {
  Node *r = root();
  if (!popup || !xdgSurface || !xdgSurface->surface() || !r || !compositor_ || stale_ || !xdgSurface_)
    return false;
  QWaylandXdgSurface *parentXdg = popup->parentXdgSurface();
  Node *parent = nullptr;
  if (parentXdg == xdgSurface_)
    parent = r;
  for (const PopupEntry &e : popups_)
    if (e.xdgSurface == parentXdg) parent = e.node;
  if (!parent) return false;  // not this page's
  QWaylandSurface *surface = xdgSurface->surface();
  // Only the page's own client, never a surface already in the tree, and
  // bounded nesting: anything else is refused (dismissed by the compositor).
  if (surface->waylandClient() != r->client || nodeFor(surface) || int(popups_.size()) >= kMaxPopups ||
      !gateOpen_) {
    ++popupsRefused_;
    return false;
  }
  Node *node = addNode(surface, parent);
  node->popup = true;
  // Top layer: above every sub-surface of the page.
  auto it = std::find_if(nodes_.begin(), nodes_.end(), [node](const auto &n) { return n.get() == node; });
  if (it != nodes_.end()) {
    auto owned = std::move(*it);
    nodes_.erase(it);
    nodes_.push_back(std::move(owned));
  }
  popups_.push_back(PopupEntry{popup, xdgSurface, node, parent, QRect(), objectId, false});
  ++popupsShown_;
  const int index = int(popups_.size()) - 1;
  QPointer<QWaylandXdgSurface> guard(xdgSurface);
  connect(xdgSurface, &QWaylandXdgSurface::windowGeometryChanged, this, [this, guard] {
    for (int i = 0; i < int(popups_.size()); ++i)
      if (guard && popups_[size_t(i)].xdgSurface == guard) positionPopup(i);
  });
  // The xdg_popup object can die before its wl_surface: stop drawing it.
  connect(popup, &QObject::destroyed, this, [this, surface = QPointer<QWaylandSurface>(surface)] {
    const bool hadKeyboard = ownsKeyboardFocus();
    if (Node *n = surface ? nodeFor(surface) : nullptr) removeNode(n);
    prunePopups(hadKeyboard);
  });
  positionPopup(index);
  return true;
}

// --- drag and drop ----------------------------------------------------------

bool GeckoWaylandPageWindow::dragAllowedFrom(const wl_client *client, wl_resource *origin) {
  Node *r = root();
  if (!r || r->client != client || !buttons_ || !grab_ || !grab_->surface || grab_->client != client ||
      !gateOpen_ || stale_ || presentationFailed_ || awaitingContentReady_)
    return false;
  bool ours = false;
  for (const auto &n : nodes_)
    if (n->surface && n->surface->resource() == origin) ours = true;
  if (!ours) return false;
  // The drag owns the pointer now: the client's surface gets wl_pointer.leave.
  QPointer<GeckoWaylandPageWindow> self(this);
  QTimer::singleShot(0, this, [self] {
    if (!self || !self->seat()) return;
    for (const auto &n : self->nodes_)
      if (self->seat()->mouseFocus() == n->view.get()) self->seat()->setMouseFocus(nullptr);
    self->flush();
  });
  return true;
}

bool GeckoWaylandPageWindow::dragActive() const {
  ClipboardBroker *b = compositor_ ? compositor_->clipboard() : nullptr;
  const Node *r = root();
  return b && r && b->dragClient() && b->dragClient() == r->client;
}

void GeckoWaylandPageWindow::driveDrag(const QPointF &pagePos, quint32 time) {
  QPointF local;
  Node *target = hitTest(pagePos, &local);
  compositor_->clipboard()->dragMotion(target && target->surface ? target->surface->resource() : nullptr, local.x(),
                                       local.y(), time);
}

void GeckoWaylandPageWindow::startDesktopExport() {
  ClipboardBroker *b = compositor_ ? compositor_->clipboard() : nullptr;
  if (!b) return;
  QPointer<GeckoWaylandPageWindow> self(this);
  b->dragExport([self](QMimeData *data) {
    // Never inside the reader's notifier: QDrag::exec runs its own loop.
    QTimer::singleShot(0, qApp, [self, data] {
      if (self)
        self->runDesktopDrag(data);
      else
        delete data;
    });
  });
}

void GeckoWaylandPageWindow::runDesktopDrag(QMimeData *data) {
  ClipboardBroker *b = compositor_ ? compositor_->clipboard() : nullptr;
  // Released (or cancelled) before the desktop drag could start.
  if (!b || !b->dragExporting() || !dragActive()) {
    delete data;
    return;
  }
  if (!data) {  // nothing allow-listed to export
    b->finishDesktopExport(false);
    return;
  }
  ++desktopExportsRun_;
  Qt::DropAction action = Qt::IgnoreAction;
  if (const auto &sink = compositor_->desktopDragSink()) {
    action = sink(this, data);
  } else {
    QDrag drag(this);
    drag.setMimeData(data);  // owned by the drag
    action = drag.exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
  }
  // The desktop drag consumed the button release.
  if (compositor_ && compositor_->clipboard()) compositor_->clipboard()->finishDesktopExport(action != Qt::IgnoreAction);
  buttons_ = QGuiApplication::mouseButtons();
  if (!buttons_) grab_ = nullptr;
}

void GeckoWaylandPageWindow::desktopDragEvent(QEvent *event) {
  ClipboardBroker *b = compositor_ ? compositor_->clipboard() : nullptr;
  if (!b) {
    event->ignore();
    return;
  }
  if (event->type() == QEvent::DragLeave) {
    b->desktopDragLeave();
    event->accept();
    return;
  }
  auto *drop = static_cast<QDropEvent *>(event);
  // Over presented content only (the hit test is empty otherwise).
  QPointF local;
  Node *target = hitTest(drop->position(), &local);
  wl_resource *surface = target && target->surface ? target->surface->resource() : nullptr;
  const quint32 time = quint32(QDateTime::currentMSecsSinceEpoch());
  switch (event->type()) {
    case QEvent::DragEnter:
      b->desktopDragEnter(surface, local.x(), local.y(), drop->mimeData());
      // Entered: further moves come; the cursor shows acceptance only once
      // the page client accepted a type (DragMove).
      drop->acceptProposedAction();
      break;
    case QEvent::DragMove:
      b->desktopDragMotion(surface, local.x(), local.y(), time);
      if (b->desktopDragAccepted())
        drop->acceptProposedAction();
      else
        drop->ignore();
      break;
    case QEvent::Drop:
      b->desktopDragMotion(surface, local.x(), local.y(), time);
      if (b->desktopDragDrop()) {
        ++desktopDropsAccepted_;
        drop->acceptProposedAction();
      } else {
        drop->ignore();
      }
      break;
    default:
      break;
  }
  flush();
}

// --- input method ---------------------------------------------------------

bool GeckoWaylandPageWindow::textInputActive() const {
  TextInputServer *ti = compositor_ ? compositor_->textInput() : nullptr;
  return ti && ti->active() && ownsKeyboardFocus() && gateOpen_ && !awaitingContentReady_ && !stale_ &&
         !presentationFailed_;
}

namespace {
int charsBefore(const QString &text, int utf8Bytes) {
  return QString::fromUtf8(text.toUtf8().left(qMax(0, utf8Bytes))).size();
}
Qt::InputMethodHints hintsFor(quint32 hint, quint32 purpose) {
  Qt::InputMethodHints h;
  if (hint & 0x40) h |= Qt::ImhHiddenText;
  if (hint & 0x80) h |= Qt::ImhSensitiveData;
  if (hint & 0x8) h |= Qt::ImhPreferLowercase;
  if (hint & 0x10) h |= Qt::ImhPreferUppercase;
  if (hint & 0x100) h |= Qt::ImhLatinOnly;
  if (hint & 0x200) h |= Qt::ImhMultiLine;
  if (!(hint & 0x1) && !(hint & 0x2)) h |= Qt::ImhNoPredictiveText;
  if (!(hint & 0x4)) h |= Qt::ImhNoAutoUppercase;
  switch (purpose) {
    case 2: h |= Qt::ImhDigitsOnly; break;                      // digits
    case 3: h |= Qt::ImhFormattedNumbersOnly; break;            // number
    case 4: h |= Qt::ImhDialableCharactersOnly; break;          // phone
    case 5: h |= Qt::ImhUrlCharactersOnly; break;               // url
    case 6: h |= Qt::ImhEmailCharactersOnly; break;             // email
    case 8:                                                     // password
      h |= Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase;
      break;
    case 9:                                                     // pin
      h |= Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText | Qt::ImhDigitsOnly;
      break;
    case 10: h |= Qt::ImhDate; break;
    case 11: h |= Qt::ImhTime; break;
    case 12: h |= Qt::ImhDate | Qt::ImhTime; break;
    default: break;
  }
  return h;
}
}  // namespace

QVariant GeckoWaylandPageWindow::textInputQuery(Qt::InputMethodQuery query) const {
  if (!textInputActive()) return query == Qt::ImEnabled ? QVariant(false) : QVariant();
  const TextInputServer::State &st = *compositor_->textInput()->active();
  switch (query) {
    case Qt::ImEnabled: return true;
    case Qt::ImHints: return int(hintsFor(st.hint, st.purpose));
    case Qt::ImSurroundingText: return st.surrounding;
    case Qt::ImCursorPosition: return charsBefore(st.surrounding, st.cursorByte);
    case Qt::ImAnchorPosition: return charsBefore(st.surrounding, st.anchorByte);
    case Qt::ImCurrentSelection: {
      const int a = charsBefore(st.surrounding, st.cursorByte), b = charsBefore(st.surrounding, st.anchorByte);
      return st.surrounding.mid(qMin(a, b), qAbs(a - b));
    }
    case Qt::ImCursorRectangle:
    case Qt::ImInputItemClipRectangle: {
      // Surface-local rectangle of the focused surface, in page coordinates
      // through that surface's presentation mapping.
      SeatKeyboard *k = compositor_->seatKeyboard();
      const Node *n = k ? nodeFor(k->focus()) : nullptr;
      if (!n || !st.hasCursorRectangle || n->destination.isEmpty()) return QRectF();
      const QRectF target = presentationRect(n);
      const qreal sx = target.width() / n->destination.width(), sy = target.height() / n->destination.height();
      const QRectF r(target.x() + st.cursorRectangle.x() * sx, target.y() + st.cursorRectangle.y() * sy,
                     st.cursorRectangle.width() * sx, st.cursorRectangle.height() * sy);
      return query == Qt::ImCursorRectangle ? QVariant(r) : QVariant(QRectF(QPointF(), QSizeF(size())));
    }
    default: return QVariant();
  }
}

void GeckoWaylandPageWindow::textInputEvent(QInputMethodEvent *event) {
  if (!textInputActive()) return;
  TextInputServer *ti = compositor_->textInput();
  const TextInputServer::State &st = *ti->active();
  // Qt: replacement relative to the cursor in characters; the protocol:
  // bytes before/after the cursor. Only a range around the cursor maps.
  quint32 before = 0, after = 0;
  if (event->replacementLength() > 0 && event->replacementStart() <= 0 &&
      event->replacementStart() + event->replacementLength() >= 0) {
    const int cursorChar = charsBefore(st.surrounding, st.cursorByte);
    const int from = qMax(0, cursorChar + event->replacementStart());
    const int to = qMin(int(st.surrounding.size()), cursorChar + event->replacementStart() + event->replacementLength());
    before = quint32(st.surrounding.mid(from, cursorChar - from).toUtf8().size());
    after = quint32(st.surrounding.mid(cursorChar, qMax(0, to - cursorChar)).toUtf8().size());
  }
  const QString preedit = event->preeditString();
  int cursor = -1;
  for (const QInputMethodEvent::Attribute &a : event->attributes())
    if (a.type == QInputMethodEvent::Cursor && a.length > 0)
      cursor = int(preedit.left(qBound(0, a.start, int(preedit.size()))).toUtf8().size());
  if (ti->sendInputMethod(preedit, cursor, cursor, event->commitString(), before, after)) ++imeEventsSent_;
  flush();
}

bool GeckoWaylandPageWindow::popupGrabRequested(const wl_client *client, quint32 objectId) {
  if (!objectId) return false;
  for (PopupEntry &e : popups_) {
    if (!e.node || e.node->client != client || e.objectId != objectId) continue;
    e.grabbed = true;
    retargetKeyboard();
    return true;
  }
  return false;
}

QWaylandSurface *GeckoWaylandPageWindow::keyboardTarget() const {
  for (auto it = popups_.rbegin(); it != popups_.rend(); ++it)
    if (it->grabbed && it->popup && it->node && it->node->surface) return it->node->surface;
  return rootSurface();
}

void GeckoWaylandPageWindow::retargetKeyboard(bool hadKeyboard) {
  SeatKeyboard *keyboard = compositor_ ? compositor_->seatKeyboard() : nullptr;
  QWaylandSurface *target = keyboardTarget();
  if (!keyboard || !target || stale_ || presentationFailed_ || awaitingContentReady_ || !gateOpen_) return;
  // Only a page that has the keyboard moves it: ours now, or ours until the
  // popup that had it went away (focus is then nobody's).
  const bool ours = hadKeyboard || ownsKeyboardFocus() || (wantKeyboard_ && !keyboard->focus());
  if (!ours || keyboard->focus() == target) return;
  compositor_->setSeatKeyboardFocus(target, compositor_->keyboardHint(hintKey()));
  flush();
}

void GeckoWaylandPageWindow::positionPopup(int index) {
  if (index < 0 || index >= int(popups_.size())) return;
  PopupEntry &e = popups_[size_t(index)];
  if (!e.popup || !e.node || !e.parent) return;
  // The parent's window geometry origin in page coordinates.
  const auto geometryTopLeft = [](QWaylandXdgSurface *xdg) {
    const QRect g = xdg ? xdg->windowGeometry() : QRect();
    return g.isValid() ? g.topLeft() : QPoint();
  };
  QWaylandXdgSurface *parentXdg = e.popup->parentXdgSurface();
  const QPoint parentAbs = rootOffset(e.parent) - geometryOrigin() + geometryTopLeft(parentXdg);
  // The page area in the parent's coordinates: a popup never leaves it
  // (the frame is the page's size, so nothing could be drawn outside it
  // anyway); flip and slide as the positioner allows, then clamp.
  const QRect area(-parentAbs, size());
  QRect g(e.popup->unconstrainedPosition(), e.popup->positionerSize());
  if (g.isEmpty()) g.setSize(QSize(1, 1));
  const QRect anchor = e.popup->anchorRect();
  if (e.popup->flipConstraints() & Qt::Vertical) {
    if (g.bottom() > area.bottom() && anchor.top() - g.height() >= area.top())
      g.moveBottom(anchor.top() - 1);
    else if (g.top() < area.top() && anchor.bottom() + g.height() <= area.bottom())
      g.moveTop(anchor.bottom() + 1);
  }
  if (e.popup->flipConstraints() & Qt::Horizontal) {
    if (g.right() > area.right() && anchor.left() - g.width() >= area.left())
      g.moveRight(anchor.left() - 1);
    else if (g.left() < area.left() && anchor.right() + g.width() <= area.right())
      g.moveLeft(anchor.right() + 1);
  }
  // Slide (and, failing that, clamp) into the page.
  if (g.right() > area.right()) g.moveRight(area.right());
  if (g.left() < area.left()) g.moveLeft(area.left());
  if (g.bottom() > area.bottom()) g.moveBottom(area.bottom());
  if (g.top() < area.top()) g.moveTop(area.top());
  if (g != e.geometry) {
    e.geometry = g;
    e.popup->sendConfigure(g);
    compositor_->scheduleFlush();
  }
  // The popup's window geometry origin sits at the configured position.
  e.node->position = geometryTopLeft(parentXdg) + g.topLeft() - geometryTopLeft(e.xdgSurface);
  scheduleRender();
}

void GeckoWaylandPageWindow::dismissPopups(int from) {
  if (from < 0) from = 0;
  const bool dismissed = int(popups_.size()) > from;
  const bool hadKeyboard = ownsKeyboardFocus();
  // removeNode() prunes nested popups too: always take the topmost left.
  while (int(popups_.size()) > from) {
    PopupEntry e = popups_.back();
    popups_.pop_back();
    if (e.popup) e.popup->sendPopupDone();
    if (e.node) {
      Node *n = nullptr;
      for (const auto &candidate : nodes_)
        if (candidate.get() == e.node) n = e.node;
      if (n) removeNode(n);
    }
  }
  if (compositor_) compositor_->scheduleFlush();
  retargetKeyboard(hadKeyboard);
  scheduleRender();
  if (dismissed) post([this] { emit popupsDismissed(); });
}

void GeckoWaylandPageWindow::prunePopups(bool hadKeyboard) {
  const size_t before = popups_.size();
  popups_.erase(std::remove_if(popups_.begin(), popups_.end(),
                               [this](const PopupEntry &e) {
                                 if (!e.popup) return true;
                                 for (const auto &n : nodes_)
                                   if (n.get() == e.node) return false;
                                 return true;
                               }),
                popups_.end());
  if (popups_.size() != before && hadKeyboard) retargetKeyboard(true);
}

bool GeckoWaylandPageWindow::adoptSubsurface(QWaylandSurface *child,
                                             QWaylandSurface *parent) {
  Node *p = nodeFor(parent);
  if (!p || nodeFor(child))
    return false;
  addNode(child, p);
  return true;
}

void GeckoWaylandPageWindow::releaseSubsurface(QWaylandSurface *child) {
  // The child's wl_subsurface is gone (or it got a new parent): unmapped at
  // once, with every sub-surface of its own.
  Node *n = nodeFor(child);
  if (n && n != root())
    removeNode(n);
}

void GeckoWaylandPageWindow::captureAppliedFromCache() {
  // A parent commit applied the cached state of synchronized sub-surfaces
  // (decided by the applied-commit index from the request order): copy them
  // now, never earlier.
  if (!compositor_ || !compositor_->appliedIndex_)
    return;
  QList<Node *> applied;
  for (const auto &node : nodes_)
    if (node->surface &&
        compositor_->appliedIndex_->takeAppliedFromCache(node->surface->resource()))
      applied.append(node.get());
  for (Node *n : applied) {
    n->forceFullCopy = true;
    captureCommit(n);
  }
}

void GeckoWaylandPageWindow::captureCommit(Node *n) {
  if (!n || !n->surface || !n->view || !compositor_)
    return;
  // QtWaylandCompositor applied this commit at once, but the protocol caches
  // a synchronized sub-surface's commit until its parent is applied: keep
  // the owned copy and applied record of the previous state until then.
  if (n != root() && compositor_->appliedIndex_->commitCached(n->surface->resource())) {
    n->forceFullCopy = true;
    return;
  }
  const auto previousApplied = n->applied;
  n->applied.reset();
  if (rendering_) {
    // Never reached: render() calls nothing that commits. Counted so a test
    // can prove that rendering never touched a client buffer.
    ++bufferAccessesDuringRender_;
    return;
  }
  QWaylandSurface *surface = n->surface;
  const bool advanced = n->view->advance();
  const QWaylandBufferRef ref = n->view->currentBuffer();
  if (!ref.hasBuffer()) {
    setContent(n, QImage()); // a null attach unmaps the surface
    return;
  }
  // Committed again without a new attach after the client destroyed the
  // buffer: its contents are undefined; keep the copy we already own.
  if (ref.isDestroyed() || !ref.wl_buffer())
    return;
  wl_shm_buffer *shm =
      ref.isSharedMemory() ? wl_shm_buffer_get(ref.wl_buffer()) : nullptr;
  if (!shm) {
    if (const auto dma = LinuxDmabufServer::buffer(ref.wl_buffer());
        dma && compositor_->dmabufImportDevice()) {
      // A commit that attached nothing and damaged nothing (Gecko's frame
      // callback / region commits) did not change the pixels: no new GPU copy
      // of the same dma-buf (r5: ~250 needless imports). The applied record and
      // seal stay with the shown frame; the frame callback still gets a render.
      wl_resource *surfaceResource = n->surface->resource();
      if (n == gpuNode_ && dmabufImporter_ && !compositor_->appliedIndex_->lastApplyAttached(surfaceResource) &&
          !compositor_->appliedIndex_->lastApplyDamaged(surfaceResource)) {
        ++unchangedDmabufCommits_;
        n->applied = previousApplied;  // the shown frame's record is unchanged
        scheduleRender();
        return;
      }
      compositor_->noteFrameCommit(GeckoWaylandCompositor::FrameKind::Dmabuf);
      captureDmabufCommit(n, ref, dma);
      return;
    }
    ++unsupportedBuffers_; // dmabuf/EGL: Stage 2 (GL page window); no such
                           // global is offered
    compositor_->noteFrameCommit(GeckoWaylandCompositor::FrameKind::Unsupported);
    setContent(n, QImage());
    return;
  }
  compositor_->noteFrameCommit(GeckoWaylandCompositor::FrameKind::Shm);
  const uint32_t format = wl_shm_buffer_get_format(shm);
  const int32_t width = wl_shm_buffer_get_width(shm);
  const int32_t height = wl_shm_buffer_get_height(shm);
  const int32_t stride = wl_shm_buffer_get_stride(shm);
  QImage::Format imageFormat = QImage::Format_Invalid;
  if (format == WL_SHM_FORMAT_ARGB8888)
    imageFormat = QImage::Format_ARGB32_Premultiplied;
  else if (format == WL_SHM_FORMAT_XRGB8888)
    imageFormat = QImage::Format_RGB32;
  // Limits before any byte is read or allocated. libwayland checked
  // offset + stride x height against the pool size at
  // wl_shm_pool.create_buffer, but it checks stride only against width (it
  // does not know the format's 4 bytes per pixel): stride >= width x 4 keeps
  // every row inside the buffer.
  const QSize size(width, height);
  const qint64 bytes = qint64(width) * height * 4;
  QString why;
  if (imageFormat == QImage::Format_Invalid)
    why = QStringLiteral(
              "unsupported wl_shm format 0x%1 (ARGB8888/XRGB8888 only)")
              .arg(format, 0, 16);
  else if (!compositor_->withinBufferLimits(size))
    why =
        QStringLiteral("buffer %1x%2 exceeds the limit").arg(width).arg(height);
  else if (qint64(stride) < qint64(width) * 4)
    why = QStringLiteral("buffer stride %1 is below width %2 x 4")
              .arg(stride)
              .arg(width);
  else
    compositor_->reserveCopyBytes(n->client, n->clientSerial, 0,
                                  bytes, &why); // sets why when over budget
  if (!why.isEmpty()) {
    ++rejectedBuffers_;
    setContent(n, QImage());
    scheduleRender();
    compositor_->rejectBuffer(surface, why); // disconnects the client
    return;
  }
  // QWaylandView accumulates committed damage until advance(), in surface
  // coordinates. Map it through this commit's viewport/scale into buffer
  // pixels; treating it as buffer pixels loses high-DPI updates. A new
  // size/format needs a full initialized snapshot. Moving the owned image
  // avoids QImage's implicit-sharing detach copying the whole buffer again.
  const bool reusable =
      n->content.size() == size && n->content.format() == imageFormat;
  const int bufferScale = qMax(1, surface->bufferScale());
  const QRectF bounds(0, 0, size.width(), size.height());
  QRectF source = surface->sourceGeometry();
  source = source.isValid() ? QRectF(source.topLeft() * bufferScale,
                                     source.size() * bufferScale)
                            : bounds;
  source = source.intersected(bounds);
  QSizeF destination = surface->destinationSize();
  const QSize limit = compositor_->options().maxBufferSize;
  if (!destination.isValid() || destination.isEmpty())
    destination = QSizeF();
  destination = QSizeF(qMin(destination.width(), qreal(limit.width())),
                       qMin(destination.height(), qreal(limit.height())));
  QRegion dirty;
  // Damage is supplied through the view in visible surface coordinates.
  // Updates outside a source crop may have been clipped from that damage.
  // Expanding/changing the mapping exposes bytes for which the old owned
  // snapshot is no longer a valid baseline, even at unchanged buffer size.
  const bool mappingChanged =
      n->source != source || n->destination != destination;
  if (!reusable || mappingChanged || n->forceFullCopy)
    dirty = QRegion(QRect(QPoint(), size));
  else if (advanced && !destination.isEmpty()) {
    const qreal sx = source.width() / destination.width(),
                sy = source.height() / destination.height();
    for (const QRect &rect : n->view->currentDamage()) {
      const QRectF mapped(source.x() + rect.x() * sx,
                          source.y() + rect.y() * sy, rect.width() * sx,
                          rect.height() * sy);
      // Intersect in floating point before converting hostile coordinates to
      // integers. Qt may round buffer damage outwards into logical pixels;
      // this is a conservative small region, never a whole-buffer copy.
      dirty += mapped.intersected(bounds).toAlignedRect();
    }
  }
  // Outside a fence the coherent alias is unnecessary and would force an
  // unaccounted QImage detach on every damage update. While fenced, the
  // reservation above covers both old pixels and any newly detached copy.
  if (!awaitingContentReady_)
    n->coherentContent = QImage();
  QImage copy = reusable ? std::move(n->content) : QImage(size, imageFormat);
  if (copy.isNull()) {
    ++rejectedBuffers_;
    compositor_->releaseCopyBytes(n->client, n->clientSerial,
                                  bytes); // undo the new allocation reservation
    setContent(n, QImage());
    return;
  }
  // libwayland's protected access: the client may truncate the pool's file
  // at any time; a SIGBUS inside the bracket is caught by libwayland (the
  // pool is replaced by zero pages and the client is sent an error when
  // end_access() runs, which disconnects it at the end of this dispatch, so
  // the zero copy is never presented: the surface is destroyed first). See
  // the Stage 2 invariants in the header.
  bool audit = false;
#ifdef DNG_WL_TEST_HOOKS
  audit = compositor_->snapshotAuditForTesting();
#endif
  n->snapshotDifferences = 0;
  n->snapshotAudited = audit;
  if (!dirty.isEmpty() || audit) {
    wl_shm_buffer_begin_access(shm);
    const auto *data = static_cast<const uchar *>(wl_shm_buffer_get_data(shm));
    for (const QRect &rect : dirty) {
      const size_t rowBytes = size_t(rect.width()) * 4;
      for (int y = rect.top(); y <= rect.bottom(); ++y)
        std::memcpy(copy.scanLine(y) + qsizetype(rect.left()) * 4,
                    data + qsizetype(y) * stride + qsizetype(rect.left()) * 4,
                    rowBytes);
      copiedBytes_ += qint64(rect.width()) * rect.height() * 4;
    }
#ifdef DNG_WL_TEST_HOOKS
    if (audit) {
      // Diagnostic reference only, no copy or pixel export. Compare inside
      // the same protected access bracket and the validated stride bounds.
      // Ordinary product builds do not compile this additional SHM read.
      for (int y = 0; y < height; ++y) {
        const uchar *actual = data + qsizetype(y) * stride,
                    *owned = copy.constScanLine(y);
        if (!std::memcmp(actual, owned, size_t(width) * 4))
          continue;
        for (int x = 0; x < width; ++x)
          if (std::memcmp(actual + qsizetype(x) * 4, owned + qsizetype(x) * 4,
                          format == WL_SHM_FORMAT_XRGB8888 ? 3 : 4))
            ++n->snapshotDifferences;
      }
    }
#endif
    wl_shm_buffer_end_access(shm);
    if (!dirty.isEmpty()) {
      ++shmCopies_;
      n->lastCopyFull = dirty == QRegion(QRect(QPoint(), size));
      n->lastCopiedBounds = dirty.boundingRect();
    }
  }

  // Snapshot of the viewport state of this commit, clamped to the copy and
  // to the compositor's size limits (a destination is any positive size by
  // protocol; anything larger than the buffer limit is clamped).
  n->forceFullCopy = false;
  compositor_->releaseCopyBytes(n->client, n->clientSerial, n->contentBytes);
  n->contentBytes = bytes; // reserved above, after releasing the old copy
  n->content = copy;
  if (n == gpuNode_) dropRootGpuFrame();
  n->source = source;
  n->destination = destination;
  n->capturedAtCommit = commits_;
  n->applied = compositor_->appliedIndex_->copiedApplied(surface->resource(), ref.wl_buffer(),
      reusable && !mappingChanged && dirty.isEmpty() ? previousApplied : std::nullopt);
  quint32 sealW = 0, sealH = 0;
  quint64 sealDocument = 0, sealFrame = 0;
  if (compositor_->appliedIndex_->currentSeal(surface->resource(), &sealW, &sealH, &sealDocument, &sealFrame) &&
      sealFrame != n->sealFrameSeen) {
    n->sealFrameSeen = sealFrame;
    n->sealSeenAtCommit = commits_;
  }
  // A commit's dimensions do not prove which document was painted; only a
  // renderer seal for this exact applied buffer can.
  if (awaitingContentReady_ && certifyFenceFrom(n))
    liftFence();
}

namespace {
// The client's wl_buffer stays referenced (QtWayland sends wl_buffer.release
// only after the last QWaylandBufferRef is gone) until the device's GPU copy
// no longer reads it. Revocation (the copy cannot be observed) disconnects
// the producer synchronously, so it can never reuse the buffer under a read.
class QtBufferLease final : public GpuSourceLease {
 public:
  QtBufferLease(const QWaylandBufferRef &ref, std::shared_ptr<const DmaBufBuffer> descriptors,
                std::function<void()> disconnectProducer)
      : ref_(ref), descriptors_(std::move(descriptors)), disconnect_(std::move(disconnectProducer)) {}
  bool revokeProducer() noexcept override {
    if (disconnect_) disconnect_();
    disconnect_ = nullptr;
    ref_ = QWaylandBufferRef();
    return true;
  }

 private:
  QWaylandBufferRef ref_;
  // The Qt reference controls buffer.release. The server's descriptors must
  // also survive wl_buffer.destroy while the importer waits for acquire.
  std::shared_ptr<const DmaBufBuffer> descriptors_;
  std::function<void()> disconnect_;
};
}  // namespace

void GeckoWaylandPageWindow::captureDmabufCommit(Node *n, const QWaylandBufferRef &ref,
                                                const std::shared_ptr<const DmaBufBuffer> &buffer) {
  // The page's GPU node only: the root, or Gecko's content sub-surface (a
  // direct, non-popup child of the root). Gecko on Wayland always draws web
  // content into such a sub-surface, so a root-only rule dropped every
  // content frame (r3: 85 unsupported buffers, the page never shown). One
  // importer keeps one commit order, so a second dma-buf surface stays
  // unsupported. Deeper sub-surfaces (Gecko's native layer compositor) and
  // popups are not presented as dma-buf.
  if (!gpuNodeEligible(n) || (gpuNode_ && gpuNode_ != n)) {
    if (gpuNode_ && gpuNode_ != n && gpuNodeEligible(n)) ++secondDmabufSurfaceRefused_;
    ++unsupportedBuffers_;
    setContent(n, QImage());
    return;
  }
  gpuNode_ = n;
  const auto &layout = buffer->descriptors.layout();
  if (!compositor_->withinBufferLimits(layout.pixels)) {
    ++rejectedBuffers_;
    setContent(n, QImage());
    scheduleRender();
    compositor_->rejectBuffer(n->surface, QStringLiteral("dmabuf %1x%2 exceeds the limit")
                                              .arg(layout.pixels.width()).arg(layout.pixels.height()));
    return;
  }
  if (!dmabufImporter_)
    dmabufImporter_ = std::make_unique<DmabufCommitImporter>(compositor_->dmabufImportDevice());
  QPointer<GeckoWaylandCompositor> compositor(compositor_);
  wl_client *producer = n->surface->waylandClient();
  // The serial guards against a later client at the same address.
  const quint64 producerSerial = compositor_->clientSerial(producer);
  auto lease = std::make_shared<QtBufferLease>(ref, buffer, [compositor, producer, producerSerial] {
    if (compositor && producerSerial && compositor->clientSerial(producer) == producerSerial)
      compositor->destroyClient(producer, QStringLiteral("GPU copy could not be observed"));
  });
  const quint64 serial = ++dmabufSerial_;
  QString why;
  const int noFenceBefore = dmabufImporter_->counters().refusedNoFence;
  if (!dmabufImporter_->submit(serial, layout, std::move(lease), &why)) {
    ++dmabufRefused_;
    // Not a dma-buf (no implicit-sync fence): never read unsynchronized,
    // and the buffer lied about its kind: disconnect.
    if (dmabufImporter_->counters().refusedNoFence > noFenceBefore)
      compositor_->rejectBuffer(n->surface, why);
    // Busy or device lost: this frame is dropped; the previous one stays.
    return;
  }
  ++dmabufSubmitted_;
  DmabufFrame frame;
  frame.destination = n->surface->destinationSize();
  if (!frame.destination.isValid() || frame.destination.isEmpty()) frame.destination = QSizeF();
  // The applied record and renderer seal belong to THIS commit's buffer; they
  // describe the page only once this serial's copy is presented. Until then
  // nothing in flight is certified (the shown frame is the older one).
  frame.applied = compositor_->appliedIndex_->copiedApplied(n->surface->resource(), ref.wl_buffer());
  quint32 sealW = 0, sealH = 0;
  quint64 sealDocument = 0, sealFrame = 0;
  if (frame.applied && compositor_->appliedIndex_->currentSeal(n->surface->resource(), &sealW, &sealH,
                                                               &sealDocument, &sealFrame))
    frame.sealFrame = sealFrame;
  frame.commit = commits_;
  dmabufFrames_.insert(serial, frame);
  n->applied.reset();
  n->capturedAtCommit = commits_;
  if (!dmabufPollTimer_.isActive()) dmabufPollTimer_.start();
}

void GeckoWaylandPageWindow::pollDmabufImport() {
  if (!dmabufImporter_ || !compositor_) {
    dmabufPollTimer_.stop();
    return;
  }
  const bool changed = dmabufImporter_->poll();
  if (!dmabufImporter_->busy()) dmabufPollTimer_.stop();
  if (dmabufImporter_->isLost()) {
    if (Node *r = gpuNode_) setContent(r, QImage());
    scheduleRender();
    return;
  }
  if (!changed) return;
  const auto current = dmabufImporter_->current();
  Node *r = gpuNode_;  // the node whose commits this importer holds (root or content sub-surface)
  if (!current || !r) return;
  const DmabufFrame frame = dmabufFrames_.value(current->serial);
  for (auto it = dmabufFrames_.begin(); it != dmabufFrames_.end();) {
    if (it.key() <= current->serial)
      it = dmabufFrames_.erase(it);
    else
      ++it;
  }
  auto descriptors = dmabufImporter_->exportCurrent();
  QString why;
  QImage image;
  if (glMode_ && descriptors) {
    // GL presentation: no CPU readback now. A placeholder of the frame's size
    // keeps the content bookkeeping (budget, gate, fence); it is filled only
    // if a CPU composition needs it (readbackRootGpuFrame).
    image = QImage(descriptors->layout().pixels, QImage::Format_ARGB32_Premultiplied);
  } else {
    image = descriptors ? readLinearDmaBuf(descriptors->layout(), &why) : QImage();
  }
  const qint64 bytes = qint64(image.width()) * image.height() * 4;
  if (image.isNull() || !compositor_->reserveCopyBytes(r->client, r->clientSerial, 0, bytes, &why)) {
    ++dmabufReadbackFailures_;
    if (glMode_) compositor_->noteGlComposeReason(QStringLiteral("poll-refused: ") + why.left(60));
    qWarning().noquote() << "gecko-wayland: dmabuf frame not presented:" << why;
    return;
  }
  compositor_->releaseCopyBytes(r->client, r->clientSerial, r->contentBytes + r->coherentBytes);
  r->coherentContent = QImage();
  r->coherentBytes = 0;
  r->contentBytes = bytes;
  r->content = std::move(image);
  if (glMode_) {
    rootGpuFrame_ = std::make_shared<OwnedDmaBufDescriptors>(std::move(*descriptors));
    rootGpuOnly_ = true;
    rootGpuKey_ = r->content.cacheKey();
    compositor_->noteGlComposeReason(QStringLiteral("poll-placeholder"));
  } else {
    rootGpuFrame_.reset();
    rootGpuOnly_ = false;
  }
  r->source = QRectF(QPointF(), QSizeF(r->content.size()));
  r->destination = frame.destination;
  r->forceFullCopy = true;  // a later shm commit must not reuse this as a baseline
  r->applied = frame.applied;
  r->capturedAtCommit = frame.commit;
  if (frame.sealFrame && frame.sealFrame != r->sealFrameSeen) {
    r->sealFrameSeen = frame.sealFrame;
    r->sealSeenAtCommit = frame.commit;
  }
  ++dmabufFramesPresented_;
  // Exactly the shm rule: only a renderer seal for the buffer the surface
  // shows now, matching the presented frame, lifts the fence. A newer commit
  // already applied (its own seal or none) keeps it armed until that one is
  // presented.
  if (awaitingContentReady_ && certifyFenceFrom(r)) liftFence();
  scheduleRender();
}

bool GeckoWaylandPageWindow::ensureGlPresenter() {
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
  if (gl_) return gl_->isValid();
  if (!handle()) return false;  // not created yet: nothing to draw on
  gl_ = std::make_shared<GeckoWaylandGlPresenter>();
  if (!gl_->initialize(this, &glWhy_)) {
    ++glFailures_;
    qWarning().noquote() << "gecko-wayland:" << glWhy_;
    return false;
  }
  glWhy_.clear();
  return true;
#else
  return false;
#endif
}

// A CPU composition needs the root's pixels: read the held dma-buf copy now
// (once per frame). Only while the root still shows that frame's placeholder.
bool GeckoWaylandPageWindow::readbackRootGpuFrame(Node *r) {
  if (!r || !rootGpuOnly_ || !rootGpuFrame_ || r->content.cacheKey() != rootGpuKey_) return false;
  QString why;
  QImage image = readLinearDmaBuf(rootGpuFrame_->layout(), &why);
  if (image.isNull() || image.size() != r->content.size()) {
    ++dmabufReadbackFailures_;
    qWarning().noquote() << "gecko-wayland: dmabuf frame not composed:" << why;
    return false;
  }
  // A resize fence may retain the same placeholder as its coherent frame.
  for (const auto &n : nodes_)
    if (n->coherentContent.cacheKey() == rootGpuKey_) n->coherentContent = image;
  r->content = std::move(image);
  rootGpuOnly_ = false;
  ++glLateReadbacks_;
  compositor_->noteGlComposeReason(QStringLiteral("late-readback"));
  return true;
}

void GeckoWaylandPageWindow::dropDmabufImport() {
  dmabufPollTimer_.stop();
  dmabufFrames_.clear();
  // Images whose GPU copy still runs stay with the device (it retires them);
  // their leases hold the old buffers, never presented.
  if (dmabufImporter_) dmabufImporter_->drain();
  dmabufImporter_.reset();
  dropRootGpuFrame();
  gpuNode_ = nullptr;  // a later eligible dma-buf commit starts a new stream
}

bool GeckoWaylandPageWindow::gpuNodeEligible(const Node *n) const {
  const Node *r = root();
  return n && r && (n == r || (n->parent == r && !n->popup));
}

// The held copy (its descriptors pin device memory) belongs to the root's
// current content only: anything that replaces that content releases it.
void GeckoWaylandPageWindow::dropRootGpuFrame() {
  rootGpuFrame_.reset();
  rootGpuOnly_ = false;
  rootGpuKey_ = 0;
}

void GeckoWaylandPageWindow::setDocumentSettled(bool settled) {
  const bool becameSettled = settled && !documentSettled_;
  documentSettled_ = settled;
  // The newest sealed commit may have arrived before the broker saw the
  // document settle: it still has to be a commit after the fence.
  if (becameSettled && awaitingContentReady_)
    for (const auto &node : nodes_)
      if (certifyFenceFrom(node.get())) {
        liftFence();
        return;
      }
}

void GeckoWaylandPageWindow::armDocumentFence(const QString &documentId) {
  documentSettled_ = false;
  fenceRequiresDocument_ = true;
  const bool alreadyWaiting = awaitingContentReady_;
  armContentReadinessFence(size(), documentId);
  if (awaitingContentReady_ && !alreadyWaiting) {
    fenceTimeoutTimer_.start(15000);
  }
}

Q_LOGGING_CATEGORY(lcWlTabFrames, "dalinira.gecko.tabframes", QtWarningMsg)

namespace {
std::atomic<quint64> &newTabAppearanceGeneration() {
  static std::atomic<quint64> generation{1};
  return generation;
}
}  // namespace

void GeckoWaylandPageWindow::switchRetainedTab(const QString &fromTab, const QString &toTab, bool fromIsNewTab,
                                               bool toIsNewTab) {
  if (!awaitingContentReady_ || fromTab == toTab || stale_ || presentationFailed_) return;
  constexpr size_t kMaxParkedTabs = 4;
  // 0. Leaving a New Tab page: its frame becomes the New Tab template (an
  //    extra reservation for the shared copy; skipped when over budget).
  if (fromIsNewTab && compositor_) {
    ParkedFrame tmpl{QStringLiteral("@newtab"), {}};
    bool ok = true;
    for (const auto &n : nodes_) {
      if (n->coherentContent.isNull() || !n->surface) continue;
      QString why;
      if (!compositor_->reserveCopyBytes(n->client, n->clientSerial, 0, n->coherentBytes, &why)) {
        ok = false;
        break;
      }
      tmpl.layers.push_back(ParkedLayer{n->surface, n->client, n->clientSerial, n->coherentContent,
                                        n->coherentSource, n->coherentDestination, n->coherentBytes});
    }
    if (ok && !tmpl.layers.empty()) {
      releaseParked(newTabTemplate_);
      newTabTemplate_ = std::move(tmpl);
      newTabTemplateGeneration_ = newTabAppearanceGeneration();
    } else {
      releaseParked(tmpl);
    }
  }
  // 1. The retained scene is the frame of the tab being left: park it (its
  //    budget reservation moves with it, nothing new is charged).
  ParkedFrame leaving{fromTab, {}};
  for (const auto &n : nodes_) {
    if (n->coherentContent.isNull()) continue;
    if (!fromTab.isEmpty() && n->surface) {
      leaving.layers.push_back(ParkedLayer{n->surface, n->client, n->clientSerial, n->coherentContent,
                                           n->coherentSource, n->coherentDestination, n->coherentBytes});
    } else if (compositor_ && n->coherentBytes) {
      compositor_->releaseCopyBytes(n->client, n->clientSerial, n->coherentBytes);
    }
    n->coherentBytes = 0;
    n->coherentContent = QImage();
    n->coherentSource = QRectF();
    n->coherentDestination = QSizeF();
  }
  const auto byTab = [](const QString &tab) {
    return [tab](const ParkedFrame &f) { return f.tab == tab; };
  };
  if (!leaving.layers.empty()) {
    auto old = std::find_if(parked_.begin(), parked_.end(), byTab(fromTab));
    if (old != parked_.end()) {
      releaseParked(*old);
      parked_.erase(old);
    }
    parked_.push_back(std::move(leaving));
    while (parked_.size() > kMaxParkedTabs) {
      releaseParked(parked_.front());
      parked_.erase(parked_.begin());
    }
  }
  // 2. Retain the arriving tab's own last certified frame, if it is parked
  //    and its surfaces still exist; otherwise nothing until it is certified.
  auto arriving = std::find_if(parked_.begin(), parked_.end(), byTab(toTab));
  // A New Tab page prefers the newest New Tab frame (same page; its clock is
  // closer to the current time than the tab's own older frame).
  const bool templateFresh = toIsNewTab && !newTabTemplate_.layers.empty() &&
                             newTabTemplateGeneration_ == newTabAppearanceGeneration();
  if (templateFresh && arriving != parked_.end()) {
    releaseParked(*arriving);
    parked_.erase(arriving);
    arriving = parked_.end();
  }
  if (arriving != parked_.end()) {
    for (ParkedLayer &layer : arriving->layers) {
      Node *target = nullptr;
      for (const auto &n : nodes_)
        if (layer.surface && n->surface == layer.surface && n->client == layer.client &&
            n->clientSerial == layer.clientSerial && n->coherentContent.isNull())
          target = n.get();
      if (!target) {
        if (compositor_ && layer.bytes) compositor_->releaseCopyBytes(layer.client, layer.clientSerial, layer.bytes);
        continue;
      }
      target->coherentContent = layer.image;
      target->coherentSource = layer.source;
      target->coherentDestination = layer.destination;
      target->coherentBytes = layer.bytes;
    }
    arriving->layers.clear();
    parked_.erase(arriving);
  }
  qCInfo(lcWlTabFrames) << "compositor switch" << fromTab << "->" << toTab << "fromNewTab" << fromIsNewTab
                        << "arrivingRetained" << std::any_of(nodes_.begin(), nodes_.end(),
                                                    [](const auto &n) { return !n->coherentContent.isNull(); })
                        << "parkedTabs" << parked_.size() << "template" << !newTabTemplate_.layers.empty();
  retainedDropped_ = true;
  if (templateFresh) retainNewTabTemplate();
  scheduleRender();
}

void GeckoWaylandPageWindow::releaseParked(ParkedFrame &frame) {
  for (ParkedLayer &layer : frame.layers)
    if (compositor_ && layer.bytes) compositor_->releaseCopyBytes(layer.client, layer.clientSerial, layer.bytes);
  frame.layers.clear();
}

void GeckoWaylandPageWindow::invalidateNewTabTemplates() { newTabAppearanceGeneration().fetch_add(1); }

void GeckoWaylandPageWindow::retainNewTabTemplate() {
  if (newTabTemplateGeneration_ != newTabAppearanceGeneration()) releaseParked(newTabTemplate_);
  if (!awaitingContentReady_ || !retainedDropped_ || stale_ || presentationFailed_ || !compositor_ ||
      newTabTemplate_.layers.empty())
    return;
  for (const auto &n : nodes_)
    if (!n->coherentContent.isNull()) return;  // the tab's own frame (or the template) is already retained
  bool applied = false;
  for (const ParkedLayer &layer : newTabTemplate_.layers) {
    for (const auto &n : nodes_) {
      if (!layer.surface || n->surface != layer.surface || n->client != layer.client ||
          n->clientSerial != layer.clientSerial || !n->coherentContent.isNull())
        continue;
      QString why;
      if (!compositor_->reserveCopyBytes(n->client, n->clientSerial, 0, layer.bytes, &why)) break;
      n->coherentContent = layer.image;
      n->coherentSource = layer.source;
      n->coherentDestination = layer.destination;
      n->coherentBytes = layer.bytes;
      applied = true;
    }
  }
  qCInfo(lcWlTabFrames) << "compositor newtab template applied" << applied;
  if (applied) scheduleRender();
}

void GeckoWaylandPageWindow::clearParked() {
  for (ParkedFrame &frame : parked_) releaseParked(frame);
  parked_.clear();
  releaseParked(newTabTemplate_);
  retainedDropped_ = false;
}

bool GeckoWaylandPageWindow::certifyFenceFrom(const Node *n) {
  lastFenceCheck_ = {{QStringLiteral("documentSettled"), documentSettled_},
                    {QStringLiteral("seenAtCommit"), n ? n->sealSeenAtCommit : 0},
                    {QStringLiteral("armedAtCommit"), fenceArmedAtCommit_},
                    {QStringLiteral("expectedDocument"), fenceDocumentId_}};
  if (!n || !n->surface || !compositor_ || stale_ || presentationFailed_ || fenceTargetSize_.isEmpty() ||
      !documentSettled_ || n->sealSeenAtCommit <= fenceArmedAtCommit_)
    return false;
  quint32 sealW = 0, sealH = 0;
  quint64 sealDocument = 0, sealFrame = 0;
  const bool hasSeal = compositor_->appliedIndex_->currentSeal(n->surface->resource(), &sealW, &sealH,
                                                              &sealDocument, &sealFrame);
  lastFenceCheck_.insert(QStringLiteral("hasCurrentSeal"), hasSeal);
  if (!hasSeal ||
      sealFrame != n->sealFrameSeen)
    return false;
  // The renderer painted exactly the document this fence waits for: a frame
  // of an older document of the same size cannot lift a navigation fence.
  if (fenceRequiresDocument_ && fenceDocumentId_.isEmpty())
    return false;
  lastFenceCheck_ = {{QStringLiteral("expectedDocument"), fenceDocumentId_},
                    {QStringLiteral("sealedDocument"), QString::number(sealDocument)},
                    {QStringLiteral("sealedWidth"), int(sealW)},
                    {QStringLiteral("sealedHeight"), int(sealH)},
                    {QStringLiteral("bufferWidth"), n->content.width()},
                    {QStringLiteral("bufferHeight"), n->content.height()},
                    {QStringLiteral("targetWidth"), fenceTargetSize_.width()},
                    {QStringLiteral("targetHeight"), fenceTargetSize_.height()},
                    {QStringLiteral("bufferScale"), n->surface->bufferScale()}};
  if (!fenceDocumentId_.isEmpty()) {
    bool numeric = false;
    const quint64 expected = fenceDocumentId_.toULongLong(&numeric);
    if (!numeric || !expected || sealDocument != expected)
      return false;
  }
  const QSize sealed{int(sealW), int(sealH)};
  // The renderer laid the rendered top-level content out for exactly the
  // pixels of this buffer ...
  if (sealed.isEmpty() || sealed != n->content.size())
    return false;
  // ... and this buffer covers the fenced page.
  const int scale = qMax(1, n->surface ? n->surface->bufferScale() : 1);
  const QSizeF logical = n->destination.isValid() && !n->destination.isEmpty()
                             ? n->destination
                             : QSizeF(n->content.size()) / scale;
  return qAbs(logical.width() - fenceTargetSize_.width()) <= 1 &&
         qAbs(logical.height() - fenceTargetSize_.height()) <= 1;
}

void GeckoWaylandPageWindow::liftFence() {
  fenceTimeoutTimer_.stop();
  awaitingContentReady_ = false;
  retainedDropped_ = false;
  fenceRequiresDocument_ = false;
  fenceDocumentId_.clear();
  fenceTargetSize_ = QSize();
  reconfigureOnExpose_ = false;
  for (const auto &node : nodes_) {
    if (compositor_ && node->coherentBytes)
      compositor_->releaseCopyBytes(node->client, node->clientSerial, node->coherentBytes);
    node->coherentBytes = 0;
    node->coherentContent = QImage();
    node->coherentDestination = QSizeF();
    node->coherentSource = QRectF();
  }
  ++fencesCertified_;
  const bool refocus = refocusAfterFence_;
  refocusAfterFence_ = false;
  checkGate();
  scheduleRender();
  if (refocus)
    focusEmbedded();
}

void GeckoWaylandPageWindow::setContent(Node *n, const QImage &image) {
  n->applied.reset();
  // Only used to drop a copy (image null); new copies are reserved in
  // captureCommit before they are allocated.
  if (compositor_)
    compositor_->releaseCopyBytes(n->client, n->clientSerial, n->contentBytes + n->coherentBytes);
  n->contentBytes = 0;
  n->coherentBytes = 0;
  n->content = image;
  n->coherentContent = image;
  if (n == gpuNode_) dropRootGpuFrame();
  if (image.isNull()) {
    n->viewportContent = false;
    n->coherentDestination = QSizeF();
    n->coherentSource = QRectF();
  }
}

void GeckoWaylandPageWindow::releaseContent(const Node *n) {
  if (compositor_)
    compositor_->releaseCopyBytes(n->client, n->clientSerial, n->contentBytes + n->coherentBytes);
}

void GeckoWaylandPageWindow::clearPresentationStorage() {
  if (compositor_ && frameBudgetBytes_)
    compositor_->releaseCopyBytes(frameClient_, frameClientSerial_, frameBudgetBytes_);
  frameBudgetBytes_ = 0;
  frameClient_ = nullptr;
  frameClientSerial_ = 0;
  frame_ = QImage();
  // Release the old platform backing image as well as our composed image.
  delete backingStore_;
  backingStore_ = new QBackingStore(this);
}

void GeckoWaylandPageWindow::attachToplevel(QWaylandXdgToplevel *toplevel,
                                            QWaylandXdgSurface *xdgSurface) {
  toplevel_ = toplevel;
  xdgSurface_ = xdgSurface;
  addNode(xdgSurface->surface(), nullptr);
  // Content committed before this binding (the toplevel mapped at its own
  // size, then got its "DNG-HOST" title): the first frame presented must
  // already have the page size, not merely follow an ack.
  requireSizedFirstFrame_ = root() && !root()->content.isNull();
  connect(toplevel, &QObject::destroyed, this,
          [this] { detachSurface(QStringLiteral("toplevel destroyed")); });
  connect(xdgSurface, &QWaylandXdgSurface::windowGeometryChanged, this, [this] {
    checkGate();
    scheduleRender();
  });
  // The client acking a page configure (see pageConfigureAcked()).
  connect(toplevel, &QWaylandXdgToplevel::statesChanged, this, [this] {
    checkGate();
    scheduleRender();
  });
  gateOpen_ = false;
  presentationFailed_ = false;
  commitsWhileClosed_ = 0;
  applyScale();
  // No keyboard focus here even if one is wanted: it is given when the gate
  // opens (checkGate), never before the client acked a page configure.
  sendConfigure(true);
  startAckWait();
  checkGate();
  scheduleRender();
}

void GeckoWaylandPageWindow::detachSurface(const QString &why) {
  fenceTimeoutTimer_.stop();
  dropDmabufImport();
  dismissPopups(0);
  if (dragActive()) compositor_->clipboard()->dragCancel();
  awaitingContentReady_ = false;
  refocusAfterFence_ = false;
  fenceRequiresDocument_ = false;
  fenceDocumentId_.clear();
  fenceTargetSize_ = QSize();
  reconfigureOnExpose_ = false;
  clearParked();
  clearPresentationStorage();
  if (nodes_.empty() && !toplevel_)
    return;
  QWaylandSeat *s = seat();
  QWaylandSurface *rootSurface = this->rootSurface();
  if (s && rootSurface) {
    if (ownsKeyboardFocus())
      compositor_->setSeatKeyboardFocus(nullptr);
    for (const auto &n : nodes_)
      if (s->mouseFocus() == n->view.get())
        s->setMouseFocus(nullptr);
  }
  for (const auto &n : nodes_) {
    if (n->surface)
      disconnect(n->surface, nullptr, this, nullptr);
    releaseContent(n.get());
  }
  if (toplevel_)
    disconnect(toplevel_, nullptr, this, nullptr);
  if (xdgSurface_)
    disconnect(xdgSurface_, nullptr, this, nullptr);
  nodes_.clear();
  grab_ = nullptr;
  buttons_ = {};
  toplevel_ = nullptr;
  xdgSurface_ = nullptr;
  wantKeyboard_ = false;
  forgetKeys();
  configureSent_ = false;
  contentSeen_ = false;
  gateOpen_ = false;
  ackTimer_.stop();
  qInfo().noquote() << "gecko-wayland: page" << binding_.windowId
                    << "lost its surface:" << why;
  scheduleRender();
  if (compositor_)
    compositor_->notifySurfaceLost(binding_, why);
  post([this, why] { emit surfaceLost(why); });
}

void GeckoWaylandPageWindow::revoke(const QString &why) {
  stale_ = true;
  if (toplevel_)
    toplevel_->sendClose();
  detachSurface(why);
  flush();
}

void GeckoWaylandPageWindow::markOuterDisplayLost(const QString &reason) {
  Q_UNUSED(reason);
  if (outerDisplayLost_) return;
  outerDisplayLost_ = true;
  stale_ = true;
  ackTimer_.stop();
  fenceTimeoutTimer_.stop();
  dmabufPollTimer_.stop();
  if (watchedTop_) {
    watchedTop_->removeEventFilter(this);
    watchedTop_.clear();
  }
  rootGpuFrame_.reset();
  rootGpuOnly_ = false;
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
  if (gl_) {
    gl_->markDisplayLost();
    gl_.reset();
  }
#endif
  detachFromCompositor();
  delete backingStore_;
  backingStore_ = nullptr;
}

void GeckoWaylandPageWindow::detachFromCompositor() {
  if (!compositor_)
    return;
  detachSurface(QStringLiteral("compositor shut down"));
  stale_ = true;
  // Deleted first, forgotten after: the global filter still knows the
  // output while libwayland sends its global_remove.
  const QObject *output = output_;
  delete output_;
  output_ = nullptr;
  compositor_->forgetOutput(output);
  compositor_ = nullptr;
}

QPoint GeckoWaylandPageWindow::rootOffset(const Node *node) const {
  QPoint offset;
  for (const Node *n = node; n && n->parent; n = n->parent)
    offset += n->position;
  return offset;
}

QPoint GeckoWaylandPageWindow::geometryOrigin() const {
  if (!xdgSurface_)
    return {};
  const QRect geometry = xdgSurface_->windowGeometry();
  return geometry.isValid() ? geometry.topLeft() : QPoint();
}

// --- scale and configure ----------------------------------------------------

void GeckoWaylandPageWindow::applyScale() {
  if (outerDisplayLost_) return;
  const qreal dpr = devicePixelRatio();
  outputScale_ = qMax(1, qCeil(dpr - 0.001));
  scale120_ = qMax(120, qRound(dpr * 120));
  if (output_ && output_->scaleFactor() != outputScale_)
    output_->setScaleFactor(outputScale_);
  if (compositor_ && compositor_->fractionalScale())
    for (const auto &n : nodes_)
      if (n->surface)
        compositor_->fractionalScale()->setPreferredScale(n->surface,
                                                          scale120_);
}

void GeckoWaylandPageWindow::sendConfigure(bool force) {
  if (!toplevel_)
    return;
  const QSize logical = size();
  if (logical.isEmpty())
    return;
  const bool activated = ownsKeyboardFocus();
  if (!force && configureSent_ && logical == lastConfigureSize_ &&
      activated == lastConfigureActivated_)
    return;
  QList<QWaylandXdgToplevel::State> states{QWaylandXdgToplevel::MaximizedState};
  if (activated)
    states.append(QWaylandXdgToplevel::ActivatedState);
  toplevel_->sendConfigure(logical, states);
  configureSent_ = true;
  lastConfigureSize_ = logical;
  lastConfigureActivated_ = activated;
  ++configuresSent_;
  // A new configure restarts the lost-ack count: the commits of a long
  // interactive resize are answers in progress, not a client ignoring us.
  commitsWhileClosed_ = 0;
  flush();
  post([this, logical, activated] { emit configured(logical, activated); });
}

// --- rendering --------------------------------------------------------------

void GeckoWaylandPageWindow::scheduleRender() {
  if (outerDisplayLost_) return;
  if (isExposed())
    requestUpdate();
}

void GeckoWaylandPageWindow::render() {
  if (outerDisplayLost_ || !isExposed() || size().isEmpty() || stale_)
    return;
  if (frameSignalPending_) {
    scheduleRender();
    return; // deliver the prior frame's audit notification before another flush
  }
  const qreal dpr = devicePixelRatio();
  const QSize device = (QSizeF(size()) * dpr).toSize();
  if (!compositor_ || !compositor_->withinBufferLimits(device)) {
    invalidateContent(QStringLiteral("presentation dimensions exceed buffer limits"));
    return;
  }
  if (const Node *r = root()) {
    // Peak: previous/replacement composed frames and previous/replacement
    // platform backing images. Keep the high-water reservation through
    // shrink as the previous allocation can still be alive during resize.
    const qint64 bytes = qMax(frameBudgetBytes_, qint64(device.width()) * device.height() * 4 * 4);
    QString why;
    if (!compositor_->reserveCopyBytes(r->client, r->clientSerial, frameBudgetBytes_, bytes, &why)) {
      invalidateContent(why);
      return;
    }
    frameBudgetBytes_ = bytes;
    frameClient_ = r->client;
    frameClientSerial_ = r->clientSerial;
  }
  rendering_ = true;
  for (const auto &n : nodes_)
    if (n->surface)
      n->surface->frameStarted();

  // Only the copies taken at commit time (Node::content) are drawn, and only
  // once the client acked a configure of this page: what it committed before
  // (e.g. a toplevel that mapped at its own default size before its
  // "DNG-HOST" title bound it) is never presented.
  std::vector<FrameLayer> layers;
  QJsonArray layerGeometry;
  const QPoint origin = geometryOrigin();
  bool content = false;
  bool resizeScaled = false;
  checkGate();
  const bool acked = gateOpen_;
  if (!acked && !nodes_.empty())
    ++unackedFramesHidden_;
  for (const auto &n : nodes_) {
    if (!acked)
      break;
    if (!n->surface || n->content.isNull() || n->destination.isEmpty())
      continue;
    if (awaitingContentReady_ && n->coherentContent.isNull())
      continue; // no newly introduced layer may bypass the retained scene
    const bool useCoherent = awaitingContentReady_ &&
                             !n->coherentContent.isNull() &&
                             !n->coherentDestination.isEmpty();
    const QImage &drawContent = useCoherent ? n->coherentContent : n->content;
    const QRectF drawSource = useCoherent ? n->coherentSource : n->source;
    const QSizeF drawDest =
        useCoherent ? n->coherentDestination : n->destination;
    const QRectF nativeRect(QPointF(rootOffset(n.get()) - origin), drawDest);
    if (resizeContentToViewport_ &&
        (nativeRect == QRectF(QPointF(), QSizeF(size())) || n->viewportContent))
      n->viewportContent = true;
    const QRectF target = presentationRect(n.get());
    resizeScaled |= (target != nativeRect || awaitingContentReady_);
    // Buffer transforms (wl_surface.set_buffer_transform) are not applied
    // in Stage 1.
    layers.push_back(FrameLayer{drawContent, drawSource, target});
    const auto rect = [](const QRectF &r) {
      return QJsonArray{r.x(), r.y(), r.width(), r.height()};
    };
    layerGeometry.append(
        QJsonObject{{"root", n.get() == root()},
                    {"viewport", n->viewportContent},
                    {"bufferWidth", drawContent.width()},
                    {"bufferHeight", drawContent.height()},
                    {"source", rect(drawSource)},
                    {"native", rect(nativeRect)},
                    {"target", rect(target)},
                    {"lastCopyFull", n->lastCopyFull},
                    {"lastCopiedBounds", rect(n->lastCopiedBounds)},
                    {"snapshotDifferences",
                     n->snapshotAudited ? QJsonValue(n->snapshotDifferences)
                                        : QJsonValue(QJsonValue::Null)}});
    content = true;
  }
  // GL presentation: the root's dma-buf copy alone is drawn directly (no CPU
  // readback, no composition). Anything else (more layers, a coherent
  // resize frame) is composed on the CPU, reading the copy back only now.
  // GPU node: the root or Gecko's content sub-surface. Its held dma-buf copy
  // is drawn directly when it is the top layer, covers the whole page, every
  // other layer lies under it, and its format has no alpha (so nothing below
  // can show through). Otherwise every layer is composed on the CPU.
  Node *glRoot = gpuNode_;
  const bool glReady = glMode_ && ensureGlPresenter();
  int gpuLayer = -1, gpuLayers = 0;
  for (int i = 0; i < int(layers.size()); ++i)
    if (rootGpuKey_ && layers[i].image.cacheKey() == rootGpuKey_) {
      gpuLayer = i;
      ++gpuLayers;
    }
  const QRectF pageRect{QPointF(), QSizeF(size())};
  const bool gpuOnTop = gpuLayers == 1 && gpuLayer == int(layers.size()) - 1;
  const bool gpuCovers = gpuOnTop && layers[gpuLayer].target.contains(pageRect);
  bool othersHidden = gpuCovers;
  for (int i = 0; othersHidden && i < gpuLayer; ++i)
    othersHidden = layers[gpuLayer].target.contains(layers[i].target);
  const quint32 gpuFormat = rootGpuFrame_ ? rootGpuFrame_->layout().format : 0;
  // DRM_FORMAT_XRGB8888 ('XR24') / DRM_FORMAT_XBGR8888 ('XB24'): no alpha channel.
  const bool gpuFormatOpaque = gpuFormat == 0x34325258u || gpuFormat == 0x34324258u;
  // An ARGB layer is opaque where the client declared it so
  // (wl_surface.set_opaque_region, applied state): Wayland lets the compositor
  // ignore alpha there. Only a region covering the whole surface counts. It is
  // a blending hint about the client's own pixels, never authority: the fence,
  // top-layer, coverage and lower-layer rules above still decide.
  bool gpuRegionOpaque = false;
  if (glRoot && glRoot->surface) {
    const QRegion opaque = QWaylandSurfacePrivate::get(glRoot->surface)->opaqueRegion;
    const QSize surfaceSize = glRoot->surface->destinationSize();
    // Full coverage: nothing of the surface may lie outside the opaque region.
    // (QRegion::contains(QRect) only tests overlap, so it is not used here.)
    gpuRegionOpaque = !surfaceSize.isEmpty() && (QRegion(QRect(QPoint(), surfaceSize)) - opaque).isEmpty();
  }
  gpuRegionOpaque_ = gpuRegionOpaque;
  gpuFormat_ = gpuFormat;
  const bool gpuOpaque = gpuFormatOpaque || gpuRegionOpaque;
  const bool direct = glReady && rootGpuOnly_ && rootGpuFrame_ && glRoot && gpuCovers && othersHidden &&
                      (layers.size() == 1 || gpuOpaque) && !awaitingContentReady_;
  QImage frame;
  if (glReady && !direct) {
    QString reason = !rootGpuOnly_ ? QStringLiteral("root-not-dmabuf")
                   : !glRoot ? QStringLiteral("no-root")
                   : awaitingContentReady_ ? QStringLiteral("resize-fence")
                   : gpuLayers != 1 ? QStringLiteral("root-content-changed")
                   : !gpuOnTop ? QStringLiteral("gpu-layer-not-top")
                   : !gpuCovers ? QStringLiteral("gpu-layer-partial")
                   : !othersHidden ? QStringLiteral("layers-outside-gpu-layer")
                   : QStringLiteral("gpu-layer-translucent-%1").arg(qMin<qsizetype>(layers.size(), 4));
    compositor_->noteGlComposeReason(reason);
  }
  if (!direct) {
    if (rootGpuOnly_ && glRoot) {
      // The placeholder's pixels are uninitialized heap memory: a frame whose
      // copy cannot be read back is never composed from it.
      if (!readbackRootGpuFrame(glRoot) && glRoot->content.cacheKey() == rootGpuKey_) {
        rendering_ = false;
        invalidateContent(QStringLiteral("dmabuf frame could not be read back"));
        return;
      }
      for (FrameLayer &layer : layers)
        if (layer.image.cacheKey() == rootGpuKey_) layer.image = glRoot->content;
    }
    // Areas no certified layer covers (e.g. a new tab before its first sealed
    // paint) show the theme's window colour, not a black flash.
    const QColor placeholder = qGuiApp ? qGuiApp->palette().color(QPalette::Window) : QColor(Qt::black);
    frame = composeFrame(device, dpr, layers, placeholder);
    rendering_ = false;
    if (frame.isNull()) {
      invalidateContent(QStringLiteral("presentation frame invalid or allocation failed"));
      return;
    }
  } else {
    rendering_ = false;
  }
  if (content) {
    // What this frame was composed from, recorded at composition time (read
    // by acceptance checks from the frame itself): the client's window
    // geometry and the root content's logical size against the page size.
    // A mismatch means the frame shows a client buffer of another size,
    // clipped or padded to the page.
    const QSize page = size();
    const QSize geometry =
        xdgSurface_ ? xdgSurface_->windowGeometry().size() : QSize();
    const Node *r = root();
    const QSize rootSize = r ? r->destination.toSize() : QSize();
    const bool sized = geometry == page && rootSize == page && !resizeScaled &&
                       !awaitingContentReady_;
    // A fenced frame is the last coherent picture, deliberately shown with
    // input stopped; it is counted apart from frames composed from a commit
    // of the wrong size.
    if (awaitingContentReady_)
      ++fencedFrames_;
    else if (!sized)
      ++misSizedFrames_;
    frame.setText(
        QStringLiteral("dngWindowGeometry"),
        QStringLiteral("%1x%2").arg(geometry.width()).arg(geometry.height()));
    frame.setText(
        QStringLiteral("dngRootSize"),
        QStringLiteral("%1x%2").arg(rootSize.width()).arg(rootSize.height()));
    frame.setText(QStringLiteral("dngPageSize"),
                  QStringLiteral("%1x%2").arg(page.width()).arg(page.height()));
    frame.setText(QStringLiteral("dngSized"),
                  sized ? QStringLiteral("1") : QStringLiteral("0"));
    frame.setText(QStringLiteral("dngFenced"),
                  awaitingContentReady_ ? QStringLiteral("1") : QStringLiteral("0"));
    frame.setText(QStringLiteral("dngResizeScaled"),
                  resizeScaled ? QStringLiteral("1") : QStringLiteral("0"));
    frame.setText(
        QStringLiteral("dngLayers"),
        QString::fromUtf8(
            QJsonDocument(layerGeometry).toJson(QJsonDocument::Compact)));
    if (resizeScaled)
      ++resizeScaledFrames_;
  }
  if (glMode_) {
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
    QString why = glWhy_;
    bool presented = false;
    if (direct) {
      const DmaBufLayout &layout = rootGpuFrame_->layout();
      const DmaBufPlane &plane = layout.planes.value(0);
      auto copy = OwnedDmaBufDescriptors::duplicate(layout, {DmaBufFormat{layout.format, plane.modifier, false}},
                                                    rootGpuFrame_->spanBytes(), &why);
      presented = copy && gl_->presentDmaBuf(std::move(*copy), layers[gpuLayer].source, layers[gpuLayer].target, &why);
      if (presented) {
        ++glDirectFrames_;
        compositor_->noteGlFrame(GeckoWaylandCompositor::GlFrame::Direct);
      }
    } else if (glReady) {
      presented = gl_->presentImage(frame, &why);
      if (presented) {
        ++glComposedFrames_;
        compositor_->noteGlFrame(GeckoWaylandCompositor::GlFrame::Composed);
      }
    }
    if (!presented) {
      ++glFailures_;
      glWhy_ = why;
      compositor_->noteGlFrame(GeckoWaylandCompositor::GlFrame::Failed, why);
      qWarning().noquote() << "gecko-wayland: GL frame not presented:" << why;
      invalidateContent(QStringLiteral("GL presentation failed: ") + why);
      return;
    }
    // Test hooks (DALINIRA_WAYLAND_GL_READBACK=1): the presented pixels.
    if (!gl_->lastReadback().isNull()) frame = gl_->lastReadback();
#endif
    frame_ = retainedFrame(frame, content);
  } else {
    frame_ = retainedFrame(frame, content);
    const QRect rect(QPoint(), size());
    backingStore_->resize(size());
    backingStore_->beginPaint(rect);
    {
      QPainter painter(backingStore_->paintDevice());
      painter.setCompositionMode(QPainter::CompositionMode_Source);
      painter.drawImage(rect, frame);
    }
    backingStore_->endPaint();
    backingStore_->flush(rect);
  }
  ++framesPresented_;
  // Coalesce notifications; queued deliveries must not retain unbounded
  // historical QImages outside the per-client budget.
  if (!frameSignalPending_) {
    frameSignalPending_ = true;
    post([this] {
      frameSignalPending_ = false;
      if (!frame_.isNull()) emit framePresented(frame_);
    });
  }

  bool sent = false;
  for (const auto &n : nodes_) {
    if (n->surface) {
      n->surface->sendFrameCallbacks();
      sent = true;
    }
  }
  if (sent) {
    ++frameCallbacksSent_;
    flush();
  }
  if (content && !contentSeen_) {
    contentSeen_ = true;
    post([this] { emit contentReady(); });
  }
}

bool GeckoWaylandPageWindow::event(QEvent *event) {
  if (compositor_ && compositor_->textInput() && !textInputConnected_) {
    // The input method re-reads the page's state whenever the client's
    // text input changes (enable, cursor rectangle, surrounding text).
    textInputConnected_ = true;
    connect(compositor_->textInput(), &TextInputServer::stateChanged, this, [this] {
      if (QGuiApplication::focusObject() == this) QGuiApplication::inputMethod()->update(Qt::ImQueryAll);
    });
  }
  switch (event->type()) {
  case QEvent::InputMethodQuery: {
    auto *query = static_cast<QInputMethodQueryEvent *>(event);
    for (int bit = 0; bit < 32; ++bit) {
      const auto q = Qt::InputMethodQuery(1u << bit);
      if (query->queries() & q) query->setValue(q, textInputQuery(q));
    }
    query->accept();
    return true;
  }
  case QEvent::InputMethod:
    textInputEvent(static_cast<QInputMethodEvent *>(event));
    event->accept();
    return true;
  case QEvent::DragEnter:
  case QEvent::DragMove:
  case QEvent::DragLeave:
  case QEvent::Drop:
    desktopDragEvent(event);
    return true;
  case QEvent::UpdateRequest:
    render();
    return true;
  case QEvent::DevicePixelRatioChange:
  case QEvent::ScreenChangeInternal:
    applyScale();
    sendConfigure();
    scheduleRender();
    break;
  case QEvent::Hide:
    // A hidden page (another tab is shown) keeps no keyboard focus (and no
    // pending request); the ack wait restarts when it is shown again.
    dropKeyboard();
    ackTimer_.stop();
    // Hidden while a fence waits: every retained picture is dropped (none of
    // the previous document returns when shown again; only content the same
    // certification accepts is presented), input stays stopped and the
    // surface stays. Container reparenting and tab switches hide the page
    // briefly during navigation; quarantining the window there blacked out
    // every tab for good. The deadline runs only while the page can be
    // presented (a hidden page gets no frame callbacks, so its client may not
    // paint): exposeEvent restarts it.
    if (awaitingContentReady_) {
      fenceTimeoutTimer_.stop();
      for (const auto &n : nodes_) setContent(n.get(), QImage());
      frame_ = QImage();
      reconfigureOnExpose_ = true;
    }
    break;
  case QEvent::Leave:
    if (!buttons_ && seat()) {
      for (const auto &n : nodes_)
        if (seat()->mouseFocus() == n->view.get())
          seat()->setMouseFocus(nullptr);
      flush();
    }
    break;
  default:
    break;
  }
  return QWindow::event(event);
}

void GeckoWaylandPageWindow::exposeEvent(QExposeEvent *) {
  if (outerDisplayLost_) return;
  watchTopLevel();
  if (isExposed() && presentationFailed_ && toplevel_ && !gateOpen_) {
    // Presented again after a failure (the retry): ask the client again.
    presentationFailed_ = false;
    commitsWhileClosed_ = 0;
    sendConfigure(true);
  }
  if (isExposed()) {
    if (awaitingContentReady_) {
      if (!fenceTimeoutTimer_.isActive()) {
        fenceTimeoutTimer_.setSingleShot(true);
        fenceTimeoutTimer_.start(15000);
      }
      if (reconfigureOnExpose_) {
        reconfigureOnExpose_ = false;
        sendConfigure(true);
      }
    } else {
      reconfigureOnExpose_ = false;
    }
    startAckWait();
    render();
  }
}

void GeckoWaylandPageWindow::resizeEvent(QResizeEvent *event) {
  if (outerDisplayLost_) return;
  const QSize current = size();
  if (awaitingContentReady_ && !current.isEmpty() && fenceTargetSize_ != current &&
      (!event || event->oldSize() != current)) {
    fenceTargetSize_ = current;
    for (const auto &node : nodes_) {
      if (certifyFenceFrom(node.get())) {
        liftFence();
        sendConfigure();
        return;
      }
    }
  }
  sendConfigure();
  scheduleRender();
}

// --- input ------------------------------------------------------------------

void GeckoWaylandPageWindow::setResizeContentToViewport(bool enabled) {
  resizeContentToViewport_ = enabled;
  for (const auto &n : nodes_) {
    n->viewportContent = enabled && !n->content.isNull() &&
                         rootOffset(n.get()) == geometryOrigin() &&
                         n->destination == QSizeF(size());
  }
  scheduleRender();
}

void GeckoWaylandPageWindow::armContentReadinessFence(
    const QSize &targetSize, const QString &documentId) {
  if (targetSize.isEmpty() || stale_ || presentationFailed_)
    return;
  // Never extend the original deadline during a resize storm.
  const bool alreadyWaiting = awaitingContentReady_;
  // Updating the expected documentId of an already-armed navigation fence
  // (e.g. presentationChanging armed with empty documentId, or a Fission
  // process swap reported a transient document before the final documentId)
  // must not advance fenceArmedAtCommit_ past a sealed commit of the final
  // document that already arrived after navigation started.
  const bool updatingDocumentFence = alreadyWaiting && fenceRequiresDocument_ &&
                                     !documentId.isEmpty() &&
                                     fenceTargetSize_ == targetSize;
  if (!alreadyWaiting) {
    refocusAfterFence_ = ownsKeyboardFocus();
    retainedDropped_ = false;  // a new fence retains the current scene again
  }
  awaitingContentReady_ = true;
  if (!updatingDocumentFence) {
    fenceArmedAtCommit_ = commits_;
    // For an in-page or startup navigation where Gecko painted and sealed the
    // new unique innerWindowId before the slower IPC state poll delivered
    // documentId (so presentationChanging never pre-armed the fence), do not
    // discard that already-verified seal for the exact new document and size.
    if (!alreadyWaiting && fenceRequiresDocument_ && !documentId.isEmpty() && compositor_ &&
        compositor_->appliedIndex_) {
      bool numeric = false;
      const quint64 expected = documentId.toULongLong(&numeric);
      if (numeric && expected) {
        for (const auto &node : nodes_) {
          if (!node->surface || node->sealSeenAtCommit <= 0)
            continue;
          quint32 sealW = 0, sealH = 0;
          quint64 sealDocument = 0, sealFrame = 0;
          if (!compositor_->appliedIndex_->currentSeal(node->surface->resource(), &sealW, &sealH,
                                                       &sealDocument, &sealFrame) ||
              sealFrame != node->sealFrameSeen || sealDocument != expected)
            continue;
          const QSize sealed{int(sealW), int(sealH)};
          if (sealed.isEmpty() || sealed != node->content.size())
            continue;
          const int scale = qMax(1, node->surface->bufferScale());
          const QSizeF logical = node->destination.isValid() && !node->destination.isEmpty()
                                     ? node->destination
                                     : QSizeF(node->content.size()) / scale;
          if (qAbs(logical.width() - targetSize.width()) <= 1 &&
              qAbs(logical.height() - targetSize.height()) <= 1) {
            fenceArmedAtCommit_ = node->sealSeenAtCommit - 1;
            break;
          }
        }
      }
    }
  }
  dropKeyboard();
  grab_ = nullptr;
  buttons_ = {};
  if (seat()) {
    for (const auto &n : nodes_)
      if (seat()->mouseFocus() == n->view.get()) seat()->setMouseFocus(nullptr);
  }
  flush();
  for (const auto &n : nodes_) {
    if (!retainedDropped_ && n->coherentContent.isNull() && !n->content.isNull()) {
      QString why;
      if (!compositor_ || !compositor_->reserveCopyBytes(n->client, n->clientSerial, 0, n->contentBytes, &why)) {
        invalidateContent(why);
        return;
      }
      n->coherentBytes = n->contentBytes;
      n->coherentContent = n->content;
      n->coherentDestination = n->destination;
      n->coherentSource = n->source;
    }
  }
  fenceDocumentId_ = documentId;
  fenceTargetSize_ = targetSize;
  if (!alreadyWaiting) {
    fenceTimeoutTimer_.setSingleShot(true);
    fenceTimeoutTimer_.start(5000);
  }
}

void GeckoWaylandPageWindow::notifyContentReady(const QSize &targetSize,
                                                const QString &documentId) {
  Q_UNUSED(targetSize);
  Q_UNUSED(documentId);
  // This IPC hint has no Wayland surface commit/presentation identifier.
  // Neither matching dimensions nor a later arbitrary commit can certify
  // it. Keep the fence until a trusted protocol exists; timeout fails closed.
}

void GeckoWaylandPageWindow::disarmContentReadinessFence() {
  if (awaitingContentReady_)
    invalidateContent(QStringLiteral("uncertified content fence cancelled"));
}

void GeckoWaylandPageWindow::invalidateContent(const QString &why) {
  if (stale_) return;
  // Quarantine presentation, not the authenticated IPC session. In
  // particular a bad paint hint must not close the host's last window.
  stale_ = true;
  detachSurface(why);
  flush();
  presentationFailed_ = true;
  post([this, why] { emit presentationFailed(why); });
}

QRectF GeckoWaylandPageWindow::presentationRect(const Node *node) const {
  const QPoint offset = rootOffset(node) - geometryOrigin();
  if (resizeContentToViewport_) {
    // GTK's root and Gecko's document subsurface commit independently. A
    // newly sized root is not evidence that the document buffer caught up.
    // Keep an observed full-viewport layer filling the viewport meanwhile,
    // using owned pixels only. Descendants inherit that layer's transform.
    for (const Node *anchor = node; anchor; anchor = anchor->parent) {
      if (!anchor->viewportContent)
        continue;
      const QSizeF anchorDest =
          (awaitingContentReady_ && !anchor->coherentDestination.isEmpty())
              ? anchor->coherentDestination
              : anchor->destination;
      const QImage &anchorImg =
          (awaitingContentReady_ && !anchor->coherentContent.isNull())
              ? anchor->coherentContent
              : anchor->content;
      if (anchorImg.isNull() || anchorDest.isEmpty() ||
          rootOffset(anchor) != geometryOrigin())
        continue;
      const qreal sx = width() / anchorDest.width(),
                  sy = height() / anchorDest.height();
      const QSizeF nodeDest =
          (awaitingContentReady_ && !node->coherentDestination.isEmpty())
              ? node->coherentDestination
              : node->destination;
      return QRectF(offset.x() * sx, offset.y() * sy, nodeDest.width() * sx,
                    nodeDest.height() * sy);
    }
  }
  return QRectF(QPointF(offset), node->destination);
}

QPointF GeckoWaylandPageWindow::surfaceLocal(const Node *node,
                                             const QPointF &pagePos) const {
  const QRectF target = presentationRect(node);
  if (target.isEmpty())
    return {};
  const QPointF local = pagePos - target.topLeft();
  const QSizeF dest =
      (awaitingContentReady_ && !node->coherentDestination.isEmpty())
          ? node->coherentDestination
          : node->destination;
  return QPointF(local.x() * dest.width() / target.width(),
                 local.y() * dest.height() / target.height());
}

GeckoWaylandPageWindow::Node *
GeckoWaylandPageWindow::hitTest(const QPointF &pagePos, QPointF *local) const {
  // No input for content that is not presented (no page configure acked).
  if (!gateOpen_ || awaitingContentReady_ || stale_ || presentationFailed_ || !isVisible())
    return nullptr;
  for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
    Node *n = it->get();
    if (!n->surface || n->content.isNull() || n->destination.isEmpty())
      continue;
    const QPointF l = surfaceLocal(n, pagePos);
    const QSizeF size =
        (awaitingContentReady_ && !n->coherentDestination.isEmpty())
            ? n->coherentDestination
            : n->destination;
    if (l.x() < 0 || l.y() < 0 || l.x() >= size.width() ||
        l.y() >= size.height())
      continue;
    if (!n->surface->inputRegionContains(l))
      continue;
    if (local)
      *local = l;
    return n;
  }
  return nullptr;
}

void GeckoWaylandPageWindow::routePointer(const QPointF &pagePos) {
  QWaylandSeat *s = seat();
  if (!s)
    return;
  if (awaitingContentReady_ || stale_ || presentationFailed_ || !isVisible()) {
    grab_ = nullptr;
    buttons_ = {};
    for (const auto &n : nodes_)
      if (s->mouseFocus() == n->view.get()) s->setMouseFocus(nullptr);
    flush();
    return;
  }
  QPointF local;
  Node *target = nullptr;
  if (grab_) {
    target = grab_;
    local = surfaceLocal(grab_, pagePos);
  } else {
    target = hitTest(pagePos, &local);
  }
  if (target) {
    s->sendMouseMoveEvent(target->view.get(), local, pagePos);
  } else {
    for (const auto &n : nodes_)
      if (s->mouseFocus() == n->view.get())
        s->setMouseFocus(nullptr);
  }
  flush();
}

void GeckoWaylandPageWindow::handleCursorRequest(QWaylandSurface *surface, int hotspotX, int hotspotY,
                                                 QWaylandClient *client) {
  // Only the client of a page node that holds the pointer focus may set this
  // window's cursor (the seat is shared by every page of the compositor).
  QWaylandSeat *s = seat();
  QWaylandSurface *root = rootSurface();
  if (!s || !root || !client || root->client() != client) return;
  const bool focused = std::any_of(nodes_.begin(), nodes_.end(), [s](const auto &n) {
    return n->view && s->mouseFocus() == n->view.get();
  });
  if (!focused) return;
  if (cursorCommit_) disconnect(cursorCommit_);
  cursorView_.reset();
  cursorSurface_ = surface;
  cursorHotspot_ = QPoint(hotspotX, hotspotY);
  if (!surface) {
    setCursor(Qt::BlankCursor);  // set_cursor with a null surface hides it
    return;
  }
  cursorView_ = std::make_unique<QWaylandView>();
  cursorView_->setSurface(surface);
  cursorCommit_ = connect(surface, &QWaylandSurface::redraw, this, [this] { applyCursorImage(); });
  applyCursorImage();
}

void GeckoWaylandPageWindow::applyCursorImage() {
  if (!cursorSurface_ || !cursorView_) return;
  cursorView_->advance();
  const QWaylandBufferRef ref = cursorView_->currentBuffer();
  if (!ref.hasBuffer() || ref.isDestroyed() || !ref.wl_buffer() || !ref.isSharedMemory()) return;
  wl_shm_buffer *shm = wl_shm_buffer_get(ref.wl_buffer());
  if (!shm) return;
  const uint32_t format = wl_shm_buffer_get_format(shm);
  const int32_t width = wl_shm_buffer_get_width(shm);
  const int32_t height = wl_shm_buffer_get_height(shm);
  const int32_t stride = wl_shm_buffer_get_stride(shm);
  // Cursor images are small; anything else is ignored (never presented).
  constexpr int32_t kMaxCursor = 256;
  if ((format != WL_SHM_FORMAT_ARGB8888 && format != WL_SHM_FORMAT_XRGB8888) || width <= 0 || height <= 0 ||
      width > kMaxCursor || height > kMaxCursor || qint64(stride) < qint64(width) * 4)
    return;
  QImage image(width, height,
               format == WL_SHM_FORMAT_ARGB8888 ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
  if (image.isNull()) return;
  // Same protected access as the page snapshots (the client may truncate its pool).
  wl_shm_buffer_begin_access(shm);
  const auto *data = static_cast<const uchar *>(wl_shm_buffer_get_data(shm));
  for (int y = 0; y < height; ++y)
    std::memcpy(image.scanLine(y), data + qsizetype(y) * stride, size_t(width) * 4);
  wl_shm_buffer_end_access(shm);
  const int scale = qMax(1, cursorSurface_->bufferScale());
  QPixmap pixmap = QPixmap::fromImage(std::move(image));
  pixmap.setDevicePixelRatio(scale);
  setCursor(QCursor(pixmap, cursorHotspot_.x(), cursorHotspot_.y()));
}

void GeckoWaylandPageWindow::flush() {
  if (compositor_)
    compositor_->scheduleFlush();
}

void GeckoWaylandPageWindow::mousePressEvent(QMouseEvent *event) {
  post([this] { emit embeddedClicked(); });
  // A press outside every open popup dismisses them and is consumed
  // (xdg_popup grab semantics): the page under it does not get the click.
  if (!popups_.empty()) {
    QPointF l;
    Node *hit = hitTest(event->position(), &l);
    bool insidePopup = false;
    for (const Node *p = hit; p; p = p->parent) {
      if (p->popup) {
        insidePopup = true;
        break;
      }
    }
    if (!insidePopup) {
      ++popupsDismissedByClick_;
      dismissPopups(0);
      event->accept();
      return;
    }
  }
  // Click-to-focus only for a click on presented content (the hit test is
  // empty until the gate is open).
  QPointF hitLocal;
  if (clickFocus_ && hasSurface() && !ownsKeyboardFocus() &&
      hitTest(event->position(), &hitLocal))
    focusEmbedded();
  routePointer(event->position());
  QPointF local;
  if (!grab_)
    grab_ = hitTest(event->position(), &local);
  buttons_ = event->buttons();
  if (grab_ && seat())
    seat()->sendMousePressEvent(event->button());
  flush();
  event->accept();
}

void GeckoWaylandPageWindow::mouseReleaseEvent(QMouseEvent *event) {
  if (dragActive()) {
    // The drag ends here; the button release is the drop, not a pointer event.
    driveDrag(event->position(), quint32(event->timestamp()));
    compositor_->clipboard()->dragDrop();
    buttons_ = event->buttons();
    if (!buttons_) {
      grab_ = nullptr;
      routePointer(event->position());
    }
    event->accept();
    return;
  }
  routePointer(event->position());
  if (grab_ && seat())
    seat()->sendMouseReleaseEvent(event->button());
  flush();
  buttons_ = event->buttons();
  if (!buttons_) {
    grab_ = nullptr;
    routePointer(event->position());
  }
  event->accept();
}

void GeckoWaylandPageWindow::mouseMoveEvent(QMouseEvent *event) {
  if (dragActive()) {
    ClipboardBroker *b = compositor_->clipboard();
    if (!b->dragExporting()) {
      if (QRectF(QPointF(), QSizeF(size())).contains(event->position()))
        driveDrag(event->position(), quint32(event->timestamp()));
      else
        startDesktopExport();  // left the page while dragging
    }
    event->accept();
    return;
  }
  routePointer(event->position());
  event->accept();
}

void GeckoWaylandPageWindow::wheelEvent(QWheelEvent *event) {
  if (!gateOpen_ || awaitingContentReady_ || stale_ || presentationFailed_ || !isVisible()) {
    event->accept();
    return;
  }
  routePointer(event->position());
  QWaylandSeat *s = seat();
  const bool ownPointer = s && std::any_of(nodes_.begin(), nodes_.end(),
      [s](const auto &n) { return s->mouseFocus() == n->view.get(); });
  if (ownPointer) {
    if (event->angleDelta().y())
      s->sendMouseWheelEvent(Qt::Vertical, event->angleDelta().y());
    if (event->angleDelta().x())
      s->sendMouseWheelEvent(Qt::Horizontal, event->angleDelta().x());
  }
  flush();
  event->accept();
}

bool GeckoWaylandPageWindow::ownsKeyboardFocus() const {
  SeatKeyboard *keyboard = compositor_ ? compositor_->seatKeyboard() : nullptr;
  QWaylandSurface *surface = rootSurface();
  if (!keyboard || !surface || !keyboard->focus()) return false;
  if (keyboard->focus() == surface) return true;
  // One of this page's grabbing popups (a menu, a <select>) has it.
  for (const PopupEntry &e : popups_)
    if (e.grabbed && e.node && e.node->surface == keyboard->focus()) return true;
  return false;
}

bool GeckoWaylandPageWindow::focusEmbedded() {
  QWaylandSeat *s = seat();
  QWaylandSurface *surface = rootSurface();
  if (!s || !surface || !isVisible() || awaitingContentReady_ || stale_ || presentationFailed_)
    return false;
  wantKeyboard_ = true;
  watchTopLevel();
  // Before the client acked a page configure nothing is presented and no
  // key may reach it: the request stays pending (wantKeyboard_) and
  // completes when the gate opens, unless the intent changed meanwhile
  // (focusQt, hide, another page taking the keyboard).
  if (!gateOpen_) {
    ++pendingFocusRequests_;
    // Intent at request time: where Qt's focus is now. Any later move of
    // Qt's focus elsewhere (the address field, another window) drops it.
    pendingFocusObject_ = QGuiApplication::focusObject();
    pendingFocusWindow_ = QGuiApplication::focusWindow();
    return false;
  }
  const bool ok = compositor_->setSeatKeyboardFocus(
      keyboardTarget(), compositor_->keyboardHint(hintKey()));
  // Only when needed: every requestActivate() is a queued platform request,
  // and stale ones arriving after Qt focus moved to the chrome would take
  // the platform focus back from it.
  if (QGuiApplication::focusWindow() != this)
    requestActivate();
  sendConfigure();
  flush();
  return ok && ownsKeyboardFocus();
}

void GeckoWaylandPageWindow::forgetKeys() {
  // The pairing bookkeeping belongs to one keyboard visit: after a leave,
  // a release that went elsewhere (the chrome, another application) must
  // not swallow the next press, nor may a later release be forwarded.
  forwardedKeys_.clear();
  consumedKeys_.clear();
}

void GeckoWaylandPageWindow::dropKeyboard() {
  wantKeyboard_ = false;
  forgetKeys();
  if (compositor_ && ownsKeyboardFocus())
    compositor_->setSeatKeyboardFocus(nullptr);
  sendConfigure();
  flush();
}

void GeckoWaylandPageWindow::focusQt(QWidget *owner) {
  dropKeyboard();
  if (owner) {
    owner->window()->activateWindow();
    owner->setFocus(Qt::OtherFocusReason);
  }
}

void GeckoWaylandPageWindow::focusOutEvent(QFocusEvent *event) {
  // Qt moved its focus elsewhere: the page must not keep receiving keys it
  // can no longer be sent, so the client gets wl_keyboard.leave too.
  // A pending request (gate still closed) is dropped the same way: the user
  // is elsewhere now, the ack must not hand the page the keyboard later.
  // The user went elsewhere: open popups close (as on any desktop).
  if (event->reason() != Qt::PopupFocusReason && !popups_.empty()) dismissPopups(0);
  if (wantKeyboard_ && event->reason() != Qt::PopupFocusReason) {
    if (ownsKeyboardFocus())
      dropKeyboard();
    else
      wantKeyboard_ = false;
  }
  QWindow::focusOutEvent(event);
}

bool GeckoWaylandPageWindow::forwardKey(QKeyEvent *event, bool press) {
  QWaylandSeat *s = seat();
  const quint64 id = keyId(event);
  noteKeyboardState(*event);
  const bool deliverable = s && gateOpen_ && !awaitingContentReady_ && !stale_ &&
                           !presentationFailed_ && ownsKeyboardFocus() && isVisible();
  if (press) {
    if (!deliverable)
      return false;
    if (event->isAutoRepeat())
      return true; // swallowed: the client repeats itself
    if (forwardedKeys_.contains(id) || consumedKeys_.contains(id))
      return true; // already decided
    // The routing decision point: the chrome sees the press first.
    if (keyFilter_ && keyFilter_(*event)) {
      consumedKeys_.insert(id);
      ++keysConsumed_;
      return true;
    }
    forwardedKeys_.insert(id);
  } else {
    if (event->isAutoRepeat())
      return forwardedKeys_.contains(id) || consumedKeys_.contains(id);
    // The release follows its press: never forwarded after a consumed
    // press, never consumed after a forwarded one, never forwarded without
    // a forwarded press (e.g. pressed while Qt had the focus).
    if (consumedKeys_.remove(id))
      return true;
    if (!forwardedKeys_.remove(id)) {
      // Not pressed in the page, but held when the page got the keyboard
      // (Ctrl held across the click into the page): the client was told
      // it is held, so it must learn of the release.
      if (!deliverable || !compositor_->seatKeyboard()->isPressed(*event))
        return false;
    }
    if (!deliverable)
      return true; // the client already got wl_keyboard.leave
  }
  // DaliNira's seat keyboard (every wl_keyboard of the client: GDK's and the
  // Gecko host's own); the evdev code is the event's native scan code - 8.
  compositor_->seatKeyboard()->sendKey(*event, press);
  flush();
  return true;
}

void GeckoWaylandPageWindow::keyPressEvent(QKeyEvent *event) {
  if (!forwardKey(event, true))
    return QWindow::keyPressEvent(event);
  event->accept();
}

void GeckoWaylandPageWindow::keyReleaseEvent(QKeyEvent *event) {
  if (!forwardKey(event, false))
    return QWindow::keyReleaseEvent(event);
  event->accept();
}

void GeckoWaylandPageWindow::checkGate() {
  if (gateOpen_ || stale_ || presentationFailed_ || !toplevel_ || !pageConfigureAcked())
    return;
  if (requireSizedFirstFrame_) {
    if (!xdgSurface_ ||
        xdgSurface_->windowGeometry().size() != lastConfigureSize_)
      return;
    requireSizedFirstFrame_ = false;
  }
  gateOpen_ = true;
  ackTimer_.stop();
  // A keyboard hand-off requested while the gate was closed completes now,
  // if it is still wanted (the same semantics as the X11 pending page focus).
  if (wantKeyboard_ && isVisible() && rootSurface() && compositor_ &&
      !ownsKeyboardFocus() && focusStillWanted()) {
    compositor_->setSeatKeyboardFocus(rootSurface(),
                                      compositor_->keyboardHint(hintKey()));
    sendConfigure();
    flush();
  }
  post([this] { emit presentable(); });
}

bool GeckoWaylandPageWindow::focusStillWanted() const {
  // The intent at completion time, not at request time: Qt's focus is still
  // where it was when the request was made (or on this page), and the
  // embedder's own rules hold (view holds Qt focus, top level active, no
  // popup/modal: the X11 pending page focus rules).
  QWindow *window = QGuiApplication::focusWindow();
  const bool unmoved =
      window == this || (window == pendingFocusWindow_ &&
                         QGuiApplication::focusObject() == pendingFocusObject_);
  return unmoved && (!focusIntent_ || focusIntent_());
}

void GeckoWaylandPageWindow::noteCommitWhileClosed() {
  // Event-driven failure: a client that keeps committing without ever
  // acking a page configure will not show anything; say so instead of
  // staying black.
  if (++commitsWhileClosed_ == kMaxCommitsWhileClosed)
    failPresentation(QStringLiteral("the host window keeps committing without "
                                    "acknowledging the page configure"));
}

void GeckoWaylandPageWindow::startAckWait() {
  // A bounded wait, started only while the page is presented (exposed) and
  // bound but nothing can be shown yet; stopped when the gate opens, the
  // page is hidden or the surface goes away.
  if (gateOpen_ || presentationFailed_ || !toplevel_ || !isExposed() ||
      ackTimer_.isActive() || ackWaitMs_ <= 0)
    return;
  ackTimer_.setSingleShot(true);
  ackTimer_.start(ackWaitMs_);
}

void GeckoWaylandPageWindow::failPresentation(const QString &why) {
  if (gateOpen_ || presentationFailed_)
    return;
  presentationFailed_ = true;
  ackTimer_.stop();
  wantKeyboard_ = false;
  qWarning().noquote() << "gecko-wayland: page" << binding_.windowId
                       << "cannot be presented:" << why;
  post([this, why] { emit presentationFailed(why); });
}

void GeckoWaylandPageWindow::noteKeyboardState(const QKeyEvent &event) {
  // One picture per browser window, shared by all its pages (Ctrl pressed in
  // page A and released in page B of the same window is released).
  if (compositor_)
    compositor_->noteKeyEvent(hintKey(), event);
}

const QObject *GeckoWaylandPageWindow::hintKey() const {
  return watchedTop_ ? static_cast<const QObject *>(watchedTop_.data()) : this;
}

void GeckoWaylandPageWindow::watchTopLevel() {
  // The browser window's own key events (the chrome's typing): only for the
  // lock state they carry (QKeyEvent::nativeModifiers). A filter on that one
  // top-level window, never an application-wide one.
  QWindow *top = this;
  while (top->parent())
    top = top->parent();
  if (top == this)
    top = nullptr;
  if (top == watchedTop_)
    return;
  if (watchedTop_)
    watchedTop_->removeEventFilter(this);
  watchedTop_ = top;
  if (top)
    top->installEventFilter(this);
}

bool GeckoWaylandPageWindow::eventFilter(QObject *watched, QEvent *event) {
  if (watched == watchedTop_ && (event->type() == QEvent::KeyPress ||
                                 event->type() == QEvent::KeyRelease))
    noteKeyboardState(*static_cast<QKeyEvent *>(event));
  return QWindow::eventFilter(watched, event);
}

bool GeckoWaylandPageWindow::pageConfigureAcked() const {
  // Every configure of a page carries the maximized state; Qt's own initial
  // configure of a new toplevel (size 0x0, no state) does not. Qt updates
  // states() when the client acks a configure, and the client commits the
  // buffer for it after the ack.
  return toplevel_ &&
         toplevel_->states().contains(QWaylandXdgToplevel::MaximizedState);
}

QJsonObject GeckoWaylandPageWindow::inspect() const {
  QJsonObject o;
  qint64 retainedBytes = 0;
  for (const auto &n : nodes_) retainedBytes += n->coherentBytes;
  o.insert(QStringLiteral("retainedCopyBytes"), retainedBytes);
  o.insert(QStringLiteral("frameBudgetBytes"), frameBudgetBytes_);
  o.insert(QStringLiteral("awaitingContentReady"), awaitingContentReady_);
  o.insert(QStringLiteral("fencesCertified"), fencesCertified_);
  o.insert(QStringLiteral("fenceDeadlinesExpired"), fenceDeadlinesExpired_);
  o.insert(QStringLiteral("lastFenceCheck"), lastFenceCheck_);
  o.insert(QStringLiteral("unackedFramesHidden"), unackedFramesHidden_);
  o.insert(QStringLiteral("misSizedFrames"), misSizedFrames_);
  o.insert(QStringLiteral("gate"), gateOpen_ ? QStringLiteral("open")
                                   : presentationFailed_
                                       ? QStringLiteral("failed")
                                       : QStringLiteral("closed"));
  o.insert(QStringLiteral("pendingFocusRequests"), pendingFocusRequests_);
  o.insert(QStringLiteral("commitsWhileClosed"), commitsWhileClosed_);
  o.insert(QStringLiteral("windowId"), binding_.windowId);
  o.insert(QStringLiteral("generation"), QString::number(binding_.generation));
  o.insert(QStringLiteral("hasSurface"), hasSurface());
  o.insert(QStringLiteral("stale"), stale_);
  o.insert(QStringLiteral("surfaces"), int(nodes_.size()));
  o.insert(QStringLiteral("dpr"), devicePixelRatio());
  o.insert(QStringLiteral("outputScale"), outputScale_);
  o.insert(QStringLiteral("scale120"), scale120_);
  o.insert(QStringLiteral("configuresSent"), configuresSent_);
  o.insert(QStringLiteral("lastConfigureWidth"), lastConfigureSize_.width());
  o.insert(QStringLiteral("lastConfigureHeight"), lastConfigureSize_.height());
  o.insert(QStringLiteral("lastConfigureActivated"), lastConfigureActivated_);
  o.insert(QStringLiteral("framesPresented"), framesPresented_);
  o.insert(QStringLiteral("resizeScaledFrames"), resizeScaledFrames_);
  o.insert(QStringLiteral("frameCallbackRounds"), frameCallbacksSent_);
  o.insert(QStringLiteral("commits"), commits_);
  o.insert(QStringLiteral("shmCopies"), shmCopies_);
  o.insert(QStringLiteral("bufferAccessesDuringRender"),
           bufferAccessesDuringRender_);
  o.insert(QStringLiteral("unsupportedBuffers"), unsupportedBuffers_);
  o.insert(QStringLiteral("imeEventsSent"), imeEventsSent_);
  o.insert(QStringLiteral("desktopDropsAccepted"), desktopDropsAccepted_);
  o.insert(QStringLiteral("desktopExportsRun"), desktopExportsRun_);
  o.insert(QStringLiteral("textInputActive"), textInputActive());
  o.insert(QStringLiteral("popupsShown"), popupsShown_);
  o.insert(QStringLiteral("popupsOpen"), int(popups_.size()));
  o.insert(QStringLiteral("keyboardOnPopup"), [this] {
    SeatKeyboard *k = compositor_ ? compositor_->seatKeyboard() : nullptr;
    return k && k->focus() && k->focus() != rootSurface() && ownsKeyboardFocus();
  }());
  o.insert(QStringLiteral("popupsDismissedByClick"), popupsDismissedByClick_);
  o.insert(QStringLiteral("popupsRefused"), popupsRefused_);
  if (!popups_.empty()) {
    const QRect g = popups_.back().geometry;
    o.insert(QStringLiteral("topPopupGeometry"), QStringLiteral("%1,%2 %3x%4").arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height()));
  }
  o.insert(QStringLiteral("dmabufSubmitted"), dmabufSubmitted_);
  o.insert(QStringLiteral("dmabufRefused"), dmabufRefused_);
  o.insert(QStringLiteral("dmabufFramesPresented"), dmabufFramesPresented_);
  o.insert(QStringLiteral("dmabufReadbackFailures"), dmabufReadbackFailures_);
  o.insert(QStringLiteral("gpuNode"), !gpuNode_ ? QStringLiteral("none")
                                     : gpuNode_ == root() ? QStringLiteral("root")
                                                          : QStringLiteral("content-subsurface"));
  o.insert(QStringLiteral("secondDmabufSurfaceRefused"), secondDmabufSurfaceRefused_);
  o.insert(QStringLiteral("unchangedDmabufCommits"), unchangedDmabufCommits_);
  o.insert(QStringLiteral("gpuFormat"), QStringLiteral("0x%1").arg(gpuFormat_, 8, 16, QLatin1Char('0')));
  o.insert(QStringLiteral("gpuRegionOpaque"), gpuRegionOpaque_);
  o.insert(QStringLiteral("dmabufCopiesInFlight"), dmabufImporter_ ? dmabufImporter_->copiesInFlight() : 0);
  if (dmabufImporter_) {
    const auto &c = dmabufImporter_->counters();
    o.insert(QStringLiteral("dmabufImporter"),
             QJsonObject{{"refusedNoFence", c.refusedNoFence}, {"refusedBusy", c.refusedBusy},
                         {"refusedLost", c.refusedLost}, {"superseded", c.superseded},
                         {"copyRejected", c.copyRejected}, {"copyFailed", c.copyFailed},
                         {"firstCopyRejection", c.firstCopyRejection},
                         {"releaseFailed", c.releaseFailed}, {"lost", dmabufImporter_->isLost()},
                         {"busy", dmabufImporter_->busy()}});
  }
  o.insert(QStringLiteral("glMode"), glMode_);
  o.insert(QStringLiteral("glDirectFrames"), glDirectFrames_);
  o.insert(QStringLiteral("glComposedFrames"), glComposedFrames_);
  o.insert(QStringLiteral("glLateReadbacks"), glLateReadbacks_);
  o.insert(QStringLiteral("rejectedBuffers"), rejectedBuffers_);
  o.insert(QStringLiteral("keysConsumed"), keysConsumed_);
  o.insert(QStringLiteral("keyboard"), ownsKeyboardFocus());
  if (xdgSurface_) {
    const QRect g = xdgSurface_->windowGeometry();
    o.insert(QStringLiteral("windowGeometry"), QStringLiteral("%1,%2 %3x%4")
                                                   .arg(g.x())
                                                   .arg(g.y())
                                                   .arg(g.width())
                                                   .arg(g.height()));
  }
  return o;
}

} // namespace dalinira::engine::wayland
