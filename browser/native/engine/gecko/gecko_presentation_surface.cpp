#include "engine/gecko/gecko_presentation_surface.h"

#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QScopedValueRollback>
#include <QWidget>

#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_x11_embedder.h"

Q_LOGGING_CATEGORY(lcGeckoSurface, "dalinira.gecko.surface")
// Startup barrier marks (epoch ms). Off unless QT_LOGGING_RULES enables
// dalinira.gecko.startup.info: measurement only, no behaviour.
Q_LOGGING_CATEGORY(lcGeckoStartupSurface, "dalinira.gecko.startup", QtWarningMsg)

namespace dalinira::engine {

namespace {
constexpr int kFindIntervalMs = 100;
constexpr int kFindAttempts = 150;  // the host's window, after its session is ready
// Refusal backend: deliberately no X11 lookup/import on native Wayland.
class UnavailablePresentation final : public GeckoPresentationBackend {
 public:
  using GeckoPresentationBackend::GeckoPresentationBackend;
  bool isUsable(QString *why) const override {
    if (why) *why = QStringLiteral("No native presentation transport for Qt %1; Wayland requires a compositor/surface-sharing implementation.").arg(QGuiApplication::platformName());
    return false;
  }
  QWidget *attach(qint64, const QString &, QWidget *, QString *why) override { isUsable(why); return nullptr; }
  void forget() override {}
  bool hasSurface() const override { return false; }
  bool ownsKeyboardFocus() const override { return false; }
  bool focusEmbedded() override { return false; }
  void focusQt(QWidget *) override {}
  bool keepBelowOverlay(QWidget *) override { return false; }
  QJsonObject inspect(QWidget *, QWidget *) const override { return {}; }
};
GeckoPresentationSurface::BackendFactory &backendFactoryForTesting() {
  static GeckoPresentationSurface::BackendFactory factory;
  return factory;
}
GeckoPresentationBackend *presentationBackend(QObject *owner) {
  if (backendFactoryForTesting()) return backendFactoryForTesting()(owner);
  if (QGuiApplication::platformName() == QLatin1String("xcb")) return new GeckoX11Embedder(owner);
  return new UnavailablePresentation(owner);
}
}  // namespace

void GeckoPresentationSurface::setBackendFactoryForTesting(BackendFactory factory) {
  backendFactoryForTesting() = std::move(factory);
}

GeckoPresentationSurface::GeckoPresentationSurface(GeckoSession *session, QObject *parent,
                                                 GeckoPresentationBackend *nativeBackend)
    : QObject(parent), session_(session), embedder_(nativeBackend ? nativeBackend : presentationBackend(this)) {
  embedder_->setParent(this);
  QString why;
  setStatus(embedder_->isUsable(&why) ? QStringLiteral("Starting Gecko…")
                                      : QStringLiteral("Gecko pages cannot be shown here: %1.").arg(why));
  findTimer_.setInterval(kFindIntervalMs);
  connect(&findTimer_, &QTimer::timeout, this, &GeckoPresentationSurface::tryEmbed);
  connect(session, &GeckoSession::ready, this, [this] {
    findAttempts_ = 0;
    tryEmbed();
  });
  connect(session, &GeckoSession::windowOpened, this, [this](const QString &windowId) {
    if (!bound_ || windowId != windowId_) return;
    findAttempts_ = 0;
    tryEmbed();
  });
  connect(session, &GeckoSession::windowClosed, this, [this](const QString &windowId) {
    if (!bound_ || windowId != windowId_) return;
    windowClosed_ = true;
    findTimer_.stop();
    setStatus(QStringLiteral("This Gecko window was closed."));
  });
  connect(session, &GeckoSession::disconnected, this, [this](const QString &why) {
    findTimer_.stop();
    pendingPageFocus_.clear();
    setStatus(QStringLiteral("Gecko stopped (%1). Restart DaliNira to use Gecko again.").arg(why));
  });
  // A click on the page moved the X11 focus to it: Qt's focus follows, so a
  // later move to Qt's own widgets is seen (onFocusChanged).
  connect(embedder_, &GeckoPresentationBackend::embeddedClicked, this, [this] {
    keyboardRecoveryAvailable_ = true;
    if (current_ && !current_->hasFocus()) current_->setFocus(Qt::MouseFocusReason);
  });
  connect(embedder_, &GeckoPresentationBackend::embeddedFocusReturnedToTopLevel, this,
          &GeckoPresentationSurface::queueKeyboardRecovery);
  connect(qApp, &QApplication::focusChanged, this, &GeckoPresentationSurface::onFocusChanged);
  // Leaving the application (another application took the keyboard) drops a
  // pending page-focus request; coming back is a new focus change.
  connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
    if (state != Qt::ApplicationActive) pendingPageFocus_.clear();
  });
  connect(embedder_, &GeckoPresentationBackend::embeddedGone, this, [this](const QString &why) {
    pendingPageFocus_.clear();
    if (container_) container_->deleteLater();
    container_ = nullptr;
    setStatus(QStringLiteral("The Gecko window is gone (%1).").arg(why));
  });
  connect(embedder_, &GeckoPresentationBackend::embeddedStackingChanged, this,
          &GeckoPresentationSurface::scheduleOverlayStacking);
  connect(embedder_, &GeckoPresentationBackend::embeddedGeometryRefused, this, [this](const QString &why) {
    if (why.isEmpty() || displayShowFailed_) return;
    // The same explicit, recoverable failure as a refused show: the page is
    // not left at a wrong size; the next presentation attempt retries.
    displayShowRequested_ = false;
    displayShowFailed_ = true;
    pendingPageFocus_.clear();
    if (container_) container_->hide();
    setStatus(QStringLiteral("The Gecko page could not keep its size (%1). Switch to another tab and back to try again.")
                  .arg(why));
  });
  connect(embedder_, &GeckoPresentationBackend::embeddedViewable, this, [this] {
    if (!pendingPageFocus_) return;
    const QPointer<GeckoEngineView> view = pendingPageFocus_;
    pendingPageFocus_.clear();
    qCInfo(lcGeckoStartupSurface) << "DNG-T focus-page-viewable" << QDateTime::currentMSecsSinceEpoch();
    focusPage(view);  // every gate is checked again there
  });
  qApp->installEventFilter(this);
}

GeckoPresentationSurface::~GeckoPresentationSurface() {
  if (qApp) qApp->removeEventFilter(this);
  embedder_->forget();
  delete container_.data();
}

void GeckoPresentationSurface::setStatus(const QString &status) {
  if (status_ == status) return;
  status_ = status;
  emit statusChanged(status_);
}

void GeckoPresentationSurface::bind(QWidget *owner, const QString &windowId) {
  if (bound_ || owner_ || !owner || windowId.isEmpty()) return;
  bound_ = true;
  owner_ = owner;
  windowId_ = windowId;
}

bool GeckoPresentationSurface::present(GeckoEngineView *view) {
  if (!view || !session_ || session_->state() != GeckoSession::State::Ready ||
      !view->isEngineActive() || windowClosed_) return false;
  QWidget *window = view->window();
  if (!owner_) {
    // Bound to a window (multi-window-v1), or taken by the first window to
    // show a page of a ready session.
    if (bound_ || session_->state() != GeckoSession::State::Ready || !session_->claimPresentation(window)) return false;
    owner_ = window;
  }
  if (window != owner_) return false;
  // The page surface moves from the previous view to this one: the previous
  // view keeps the frame it showed (painted under the surface in the gap).
  if (current_ && current_ != view && embedder_ && isPresenting(current_) && !displayShowFailed_)
    current_->rememberPresentedFrame(embedder_->lastPresentedFrame());
  current_ = view;
  view->update();  // its own (or the New Tab) picture under the moving surface
  if (displayShowFailed_) {
    // A new presentation attempt (the tab shown or activated again) retries
    // the refused or unanswered show; the error stays until then.
    embedder_->retryGeometry();
    displayShowFailed_ = false;
    displayShowRequested_ = false;
    setStatus({});
  }
  if (!container_) {
    tryEmbed();
    if (!container_) return false;
  }
  if (container_->parentWidget() != view) container_->setParent(view);
  container_->setGeometry(view->rect());
  container_->show();
  container_->raise();
  showAdoptedDisplay();
  restoreOverlayStacking();
  scheduleOverlayStacking();  // Qt may finish native reparent/map after present().
  schedulePresentationSync();
  return true;
}

void GeckoPresentationSurface::showAdoptedDisplay() {
  if (displayShowRequested_ || !session_ || session_->state() != GeckoSession::State::Ready ||
      !session_->supportsEmbeddedDisplay() ||
      !owner_ || !owner_->isVisible() || !container_ || !container_->isVisible()) return;
  // Qt can defer native parenting until show. Ask the presentation transport
  // for the actual ancestry, not just QWidget's logical parent relationship.
  if (!embedder_->inspect(owner_, container_).value(QStringLiteral("insideQtTopLevel")).toBool()) return;
  displayShowRequested_ = true;
  const QString id = bound_ ? windowId_ : session_->primaryWindowId();
  qCInfo(lcGeckoStartupSurface) << "DNG-T present-window-sent" << QDateTime::currentMSecsSinceEpoch();
  QJsonObject fields{{"windowId", id}};
  if (session_->supportsEmbeddedDisplaySize()) {
    // The page area's native size: Gecko shows the display at this size, so
    // its first frame is never laid out at the display's default size.
    const QSize native = embedder_->hostNativeSize(container_);
    fields.insert(QStringLiteral("width"), qBound(1, native.width(), 16384));
    fields.insert(QStringLiteral("height"), qBound(1, native.height(), 16384));
  }
  auto *request = session_->submit(QStringLiteral("present_window"), fields);
  connect(request, &GeckoRequest::finished, this, [this](const QString &status, const QJsonObject &) {
    qCInfo(lcGeckoStartupSurface) << "DNG-T present-window-done" << QDateTime::currentMSecsSinceEpoch() << status;
    if (status != QLatin1String("completed")) {
      // Explicit and recoverable: nothing of the page is shown (the
      // container is hidden so the view paints this status), no keyboard
      // hand-off is kept, and the next presentation attempt asks again.
      displayShowRequested_ = false;
      displayShowFailed_ = true;
      pendingPageFocus_.clear();
      if (container_) container_->hide();
      setStatus(QStringLiteral("The Gecko page could not be shown (%1). Switch to another tab and back to try again.")
                    .arg(status));
      return;
    }
    displayShown_ = true;
    schedulePresentationSync();  // the map/stack reconcile held back until now
    if (const QPointer<GeckoEngineView> view = pendingPageFocus_) {
      pendingPageFocus_.clear();
      focusPage(view);  // every gate is checked again there
    }
  });
}

bool GeckoPresentationSurface::pageFocusAllowed(GeckoEngineView *view) const {
  // The view holds Qt's focus in DaliNira's active window, no menu, popup or
  // other modal window is open, the application is active and the platform's
  // keyboard is still inside this window (never another application's).
  return session_ && session_->state() == GeckoSession::State::Ready && view && view->isEngineActive() &&
         view->isVisible() && isPresenting(view) && !displayShowFailed_ && view->hasFocus() && owner_ &&
         owner_->isActiveWindow() && QApplication::activeWindow() == owner_ &&
         !QApplication::activePopupWidget() &&
         (!QApplication::activeModalWidget() || QApplication::activeModalWidget() == owner_) &&
         QGuiApplication::applicationState() == Qt::ApplicationActive && embedder_->keyboardInTopLevel();
}

bool GeckoPresentationSurface::displayReady() const {
  return displayShown_ || !session_ || !session_->supportsEmbeddedDisplay();
}

void GeckoPresentationSurface::schedulePresentationSync() {
  if (presentationSyncQueued_ || synchronizingPresentation_) return;
  presentationSyncQueued_ = true;
  QTimer::singleShot(0, this, [this] {
    presentationSyncQueued_ = false;
    // A website -> fresh New Tab also docks the auto-hidden sidebar. Qt can
    // finish native hide/reparent/stack operations after the initial present.
    // Reconcile only the selection that still owns the surface now; never
    // reactivate a tab, reload its document, or take keyboard focus.
    if (!current_ || !current_->isEngineActive() || !current_->isVisible() ||
        !owner_ || !owner_->isVisible() || windowClosed_ || !isPresenting(current_) || displayShowFailed_ ||
        !session_ || session_->state() != GeckoSession::State::Ready) return;
    QScopedValueRollback<bool> syncing(synchronizingPresentation_, true);
    container_->setGeometry(current_->rect());
    container_->show();
    container_->raise();
    showAdoptedDisplay();
    if (displayReady()) embedder_->synchronizePresentation(container_);
    restoreOverlayStacking();
  });
}

void GeckoPresentationSurface::restoreOverlayStacking() {
  if (!owner_ || !container_ || !current_ || !current_->isEngineActive() ||
      !current_->isVisible() || !isPresenting(current_)) return;
  QScopedValueRollback<bool> restacking(restackingOverlays_, true);
  for (QWidget *overlay : owner_->findChildren<QWidget *>())
    if (overlay->property("daliniraNativeOverlay").toBool()) embedder_->keepBelowOverlay(overlay);
}

void GeckoPresentationSurface::scheduleOverlayStacking() {
  if (overlayStackingQueued_) return;
  overlayStackingQueued_ = true;
  QTimer::singleShot(0, this, [this] {
    overlayStackingQueued_ = false;
    // Resolve current pointers now, never capture a previously selected tab.
    restoreOverlayStacking();
  });
}

QJsonObject GeckoPresentationSurface::inspect() const {
  if (!container_ || !owner_) return {};
  QJsonObject state = embedder_->inspect(owner_, container_);
  state.insert(QStringLiteral("pendingPageFocus"), !pendingPageFocus_.isNull());
  state.insert(QStringLiteral("displayShown"), displayShown_);
  state.insert(QStringLiteral("displayShowFailed"), displayShowFailed_);
  state.insert(QStringLiteral("keyboardRecovery"),
               QJsonObject{{QStringLiteral("available"), keyboardRecoveryAvailable_},
                           {QStringLiteral("recovered"), keyboardRecoveries_},
                           {QStringLiteral("declinedRepeated"), keyboardRecoveriesDeclined_},
                           {QStringLiteral("last"), lastKeyboardRecovery_}});
  return state;
}

bool GeckoPresentationSurface::isPresenting(const GeckoEngineView *view) const {
  return view && container_ && current_ == view && container_->parentWidget() == view;
}

QImage GeckoPresentationSurface::lastFrameFor(const GeckoEngineView *view) const {
  // Not isPageShown(): it is asked from the view's hideEvent, where the view
  // (and so the container) already reports invisible.
  if (!embedder_ || !isPresenting(view) || displayShowFailed_ || !displayReady()) return {};
  return embedder_->lastPresentedFrame();
}

bool GeckoPresentationSurface::isPageShown(const GeckoEngineView *view) const {
  return isPresenting(view) && container_->isVisible() && !displayShowFailed_ && displayReady();
}

void GeckoPresentationSurface::viewResized(GeckoEngineView *view) {
  if (isPresenting(view)) container_->setGeometry(view->rect());
}

void GeckoPresentationSurface::focusPage(GeckoEngineView *view) {
  // Only for the view holding Qt's focus now: a late call (a delayed host
  // activation reply) never takes the keyboard from a newer focus widget.
  pendingPageFocus_.clear();
  if (pageFocusAllowed(view)) {
    // Before Gecko showed its display, or while Qt has not mapped the page's
    // native window yet, the keyboard cannot stay there: the request is kept
    // for the show acknowledgement / the backend's viewable report (events,
    // no timer or polling) and dropped when Qt's focus moves meanwhile.
    const bool done = displayReady() && embedder_->focusEmbedded();
    qCInfo(lcGeckoStartupSurface) << "DNG-T focus-page" << QDateTime::currentMSecsSinceEpoch() << done;
    if (!done && (embedder_->hasSurface() || container_)) pendingPageFocus_ = view;
  }
}

void GeckoPresentationSurface::viewHidden(GeckoEngineView *view) {
  if (pendingPageFocus_ == view) pendingPageFocus_.clear();
  if (isPresenting(view)) returnKeyboardToQt();
}

void GeckoPresentationSurface::returnKeyboardToQt() {
  if (container_ && owner_ && embedder_->hasSurface() && embedder_->ownsKeyboardFocus())
    embedder_->focusQt(owner_);
}

void GeckoPresentationSurface::onFocusChanged(QWidget *, QWidget *now) {
  // Qt's focus moved (the address bar, another widget or window, or away from
  // the application): a pending page-focus request no longer reflects it.
  if (pendingPageFocus_ && now != pendingPageFocus_) pendingPageFocus_.clear();
  if (!now || !owner_ || !container_ || now->window() != owner_) return;
  keyboardRecoveryAvailable_ = true;  // a new focus widget in this window
  if (now == current_ || now == container_ || container_->isAncestorOf(now)) return;
  returnKeyboardToQt();  // e.g. the address bar (Ctrl+L), Settings, a dialog of the window
}

void GeckoPresentationSurface::release(GeckoEngineView *view) {
  if (pendingPageFocus_ == view) pendingPageFocus_.clear();
  if (current_ == view) {
    returnKeyboardToQt();
    current_ = nullptr;
  }
  if (container_ && container_->parentWidget() == view) park();
}

// A hidden child of the window: the surface stays in its window, unmapped.
QWidget *GeckoPresentationSurface::parking() {
  if (!parking_ && owner_) {
    parking_ = new QWidget(owner_);
    parking_->setObjectName(QStringLiteral("gecko-surface-parking"));
    parking_->setGeometry(0, 0, 1, 1);
    parking_->hide();
  }
  return parking_;
}

void GeckoPresentationSurface::park() {
  if (container_) container_->setParent(parking());
}

void GeckoPresentationSurface::tryEmbed() {
  QString why;
  if (container_ || !owner_ || !session_ || session_->state() != GeckoSession::State::Ready || windowClosed_ ||
      (bound_ && !session_->isWindowOpen(windowId_)) || !embedder_->isUsable(&why)) {
    findTimer_.stop();
    return;
  }
  const QString tag = bound_ ? session_->windowTag(windowId_) : session_->windowTag();
  container_ = embedder_->attach(session_->hostPid(), QStringLiteral("DNG-HOST ") + tag, parking(), &why);
  if (!container_) {
    qCInfo(lcGeckoStartupSurface) << "DNG-T attach-miss" << QDateTime::currentMSecsSinceEpoch() << findAttempts_ << why;
    if (++findAttempts_ > kFindAttempts) {
      findTimer_.stop();
      setStatus(QStringLiteral("The Gecko surface was not attached: %1.").arg(why));
    } else if (!findTimer_.isActive()) findTimer_.start();
    return;
  }
  findTimer_.stop();
  qCInfo(lcGeckoSurface) << "attached the Gecko host surface" << QDateTime::currentMSecsSinceEpoch();
  qCInfo(lcGeckoStartupSurface) << "DNG-T attached" << QDateTime::currentMSecsSinceEpoch() << findAttempts_;
  keyboardRecoveryAvailable_ = true;
  setStatus({});
  if (current_) {
    present(current_);
    // The view may have taken Qt's focus while its page was still being
    // found; its focus-in hand-off was refused then (nothing presented).
    queueKeyboardHandoff();
  }
}

void GeckoPresentationSurface::queueKeyboardHandoff() {
  if (keyboardHandoffQueued_ || !current_ || !current_->hasFocus()) {
    qCDebug(lcGeckoSurface) << "keyboard handoff not queued:"
                            << (keyboardHandoffQueued_ ? "already queued" : "view not focused")
                            << QDateTime::currentMSecsSinceEpoch();
    return;
  }
  keyboardHandoffQueued_ = true;
  const QPointer<GeckoEngineView> view(current_);
  const QPointer<QWidget> container(container_);
  qCDebug(lcGeckoSurface) << "keyboard handoff queued" << QDateTime::currentMSecsSinceEpoch();
  // One turn later: the container is mapped by then (focusEmbedded refuses
  // an unmapped window). Everything is checked again first: the same view
  // and page, presented, with Qt's focus, in this window, the active one.
  // Never the keyboard of another window or application.
  QTimer::singleShot(0, this, [this, view, container] {
    keyboardHandoffQueued_ = false;
    const char *skipped = nullptr;
    if (!view || view != current_) skipped = "another view";
    else if (!container || container != container_) skipped = "another surface";
    else if (!session_ || session_->state() != GeckoSession::State::Ready || windowClosed_) skipped = "session not ready";
    else if (!owner_ || !owner_->isActiveWindow() || QApplication::activeWindow() != owner_) skipped = "window not active";
    else if (!view->hasFocus()) skipped = "view lost focus";
    else if (!isPresenting(view)) skipped = "not presented";
    else if (embedder_->ownsKeyboardFocus()) skipped = "page has the keyboard";
    if (skipped) {
      qCDebug(lcGeckoSurface) << "keyboard handoff skipped:" << skipped << QDateTime::currentMSecsSinceEpoch();
      return;
    }
    focusPage(view);  // the existing route (presented and focused, checked again there)
    qCDebug(lcGeckoSurface) << "keyboard handoff" << (embedder_->ownsKeyboardFocus() ? "done" : "refused")
                            << QDateTime::currentMSecsSinceEpoch();
  });
}

void GeckoPresentationSurface::noteKeyboardRecovery(const QString &outcome) {
  lastKeyboardRecovery_ = outcome;
  qCDebug(lcGeckoSurface) << "keyboard recovery" << outcome << QDateTime::currentMSecsSinceEpoch();
}

void GeckoPresentationSurface::queueKeyboardRecovery(QWidget *topLevel) {
  // Only this window's page, lost to this window's own top level.
  if (!owner_ || topLevel != owner_ || !container_) return noteKeyboardRecovery(QStringLiteral("not queued: another window"));
  if (keyboardRecoveryQueued_) return noteKeyboardRecovery(QStringLiteral("not queued: already queued"));
  if (!current_ || !current_->hasFocus()) return noteKeyboardRecovery(QStringLiteral("not queued: view not focused"));
  if (!keyboardRecoveryAvailable_) {
    // Taken back again after a recovery, with no focus change in between:
    // the keyboard stays with the window manager's choice (Qt's top level).
    ++keyboardRecoveriesDeclined_;
    noteKeyboardRecovery(QStringLiteral("declined: taken back again"));
    qCWarning(lcGeckoSurface) << "the page's keyboard was taken back again; not recovering it until Qt's focus changes"
                              << QDateTime::currentMSecsSinceEpoch() << embedder_->inspect(owner_, container_);
    return;
  }
  keyboardRecoveryQueued_ = true;
  const QPointer<GeckoEngineView> view(current_);
  const QPointer<QWidget> container(container_);
  noteKeyboardRecovery(QStringLiteral("queued"));
  QTimer::singleShot(0, this, [this, view, container] {
    keyboardRecoveryQueued_ = false;
    const char *skipped = nullptr;
    if (!view || view != current_) skipped = "another view";
    else if (!container || container != container_) skipped = "another surface";
    else if (!session_ || session_->state() != GeckoSession::State::Ready || windowClosed_) skipped = "session not ready";
    else if (!owner_ || !owner_->isActiveWindow() || QApplication::activeWindow() != owner_) skipped = "window not active";
    else if (QApplication::activePopupWidget()) skipped = "a menu or popup is open";
    else if (QApplication::activeModalWidget() && QApplication::activeModalWidget() != owner_) skipped = "a dialog is open";
    else if (QApplication::focusWidget() != view || !view->hasFocus()) skipped = "view lost focus";
    else if (!isPresenting(view) || !view->isVisible()) skipped = "not presented";
    else if (embedder_->ownsKeyboardFocus()) skipped = "page has the keyboard";
    else if (!embedder_->topLevelHasKeyboard()) skipped = "the keyboard left the window";
    if (skipped) return noteKeyboardRecovery(QStringLiteral("skipped: ") + QLatin1String(skipped));
    keyboardRecoveryAvailable_ = false;  // once, until Qt's focus changes
    focusPage(view);  // the existing route (presented and focused, checked again there)
    const bool done = embedder_->ownsKeyboardFocus();
    if (done) ++keyboardRecoveries_;
    noteKeyboardRecovery(done ? QStringLiteral("done") : QStringLiteral("refused"));
  });
}

bool GeckoPresentationSurface::eventFilter(QObject *watched, QEvent *event) {
  const auto *widget = qobject_cast<QWidget *>(watched);
  // A menu or popup (which leaves Qt's focus widget unchanged) or a modal
  // window opening, or this window losing activation, ends the intent of a
  // pending page-focus request: it is dropped, not deferred.
  if (pendingPageFocus_ && widget &&
      ((event->type() == QEvent::Show && widget->isWindow() && widget != owner_ &&
        (widget->windowType() == Qt::Popup || widget->isModal())) ||
       (event->type() == QEvent::WindowDeactivate && widget == owner_))) pendingPageFocus_.clear();
  if (widget && current_ && owner_ && widget->window() == owner_ &&
      (widget == current_ || widget == container_ || widget == current_->parentWidget() ||
       widget->property("daliniraNativeOverlay").toBool()) &&
      (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
       event->type() == QEvent::Resize || event->type() == QEvent::Move ||
       event->type() == QEvent::LayoutRequest || event->type() == QEvent::ParentChange ||
       event->type() == QEvent::WinIdChange)) schedulePresentationSync();
  if (widget && owner_ && widget->window() == owner_ && !restackingOverlays_ &&
      (widget == container_ || widget->property("daliniraNativeOverlay").toBool()) &&
      (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
       event->type() == QEvent::ZOrderChange || event->type() == QEvent::ParentChange ||
       event->type() == QEvent::WinIdChange || event->type() == QEvent::DynamicPropertyChange)) scheduleOverlayStacking();
  if (event->type() == QEvent::Close && watched == owner_ && container_ && session_ &&
      (windowClosed_ || session_->state() == GeckoSession::State::Stopping || !session_->hostIsRunning())) {
    // The window is about to be destroyed (BrowserWindow accepts every close
    // once the host closed its display window or stops): take the host's
    // window out of it first.
    container_->hide();
    container_->setParent(nullptr);
    current_ = nullptr;
  } else if (event->type() == QEvent::MouseButtonPress && container_ && owner_ && embedder_->hasSurface()) {
    // A click on a widget of the window that takes the keyboard on click
    // gives it back to Qt (also when Qt's focus is there already); a click on
    // a button that takes no focus leaves it with the page, as in other
    // browsers. The embedder moves it to the page on a click there.
    auto *widget = qobject_cast<QWidget *>(watched);
    if (widget && widget->window() == owner_ && widget != container_ && (widget->focusPolicy() & Qt::ClickFocus)) {
      returnKeyboardToQt();
    }
  }
  return QObject::eventFilter(watched, event);
}

}  // namespace dalinira::engine
