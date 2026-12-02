#include "gecko_wayland_presentation_adapter.h"
#include "gecko_wayland_host_connection.h"
#include "gecko_wayland_subsurface_stacking.h"
#include "../gecko_session.h"
#include <QApplication>
#include <QTimer>
#include <QEvent>
#include <QResizeEvent>
#include <QWidget>
#include <QWindow>
#include <QtMath>

namespace dalinira::engine::wayland {
GeckoWaylandPresentationAdapter::GeckoWaylandPresentationAdapter(GeckoWaylandHostConnection *connection,
    GeckoSession *session, QObject *owner) : GeckoPresentationBackend(owner), connection_(connection), session_(session) {}
GeckoWaylandPresentationAdapter::~GeckoWaylandPresentationAdapter() { forget(); }
bool GeckoWaylandPresentationAdapter::isUsable(QString *why) const {
  if (outerDisplayLost_) {
    if (why) *why = QStringLiteral("outer Wayland display connection lost");
    return false;
  }
  return connection_ && connection_->platformUsable(why);
}
QWidget *GeckoWaylandPresentationAdapter::attach(qint64 pid, const QString &title, QWidget *parent, QString *why) {
  auto refuse = [why](const QString &text) -> QWidget * { if (why) *why = text; return nullptr; };
  if (outerDisplayLost_ || (connection_ && connection_->isOuterDisplayLost()))
    return refuse(QStringLiteral("outer Wayland display connection lost"));
  if (!parent || !session_ || session_->state() != GeckoSession::State::Ready || !connection_ ||
      !connection_->matches(pid, session_->generation()) || session_->hostPid() != pid)
    return refuse(QStringLiteral("host/session generation is not ready for native presentation"));
  if (!title.startsWith(QLatin1String("DNG-HOST "))) return refuse(QStringLiteral("invalid display title"));
  const QString tag = title.mid(9);
  QString windowId;
  if (session_->supportsMultiWindow()) {
    for (const QString &id : session_->windowIds()) if (session_->windowTag(id) == tag) windowId = id;
    if (windowId.isEmpty()) return refuse(QStringLiteral("display tag is not an open issued IPC window"));
  } else {
    if (tag != session_->windowTag()) return refuse(QStringLiteral("display tag is not the primary IPC window"));
    windowId = QStringLiteral("primary-%1").arg(session_->generation());
  }
  if (owner_ && owner_ != parent->window()) return refuse(QStringLiteral("another Qt window owns this native surface"));
  // One adapter presents one host window: a second attach for another tag
  // must not get this page's container.
  if (container_) return windowId == windowId_ ? container_.data() : refuse(QStringLiteral("this presentation is bound to another window"));
  auto *page = connection_->compositor()->expectSurface({pid, tag, session_->generation(), windowId}, why);
  if (!page) return nullptr;
  page->setResizeContentToViewport(true);
  owner_ = parent->window(); generation_ = session_->generation(); page_ = page; windowId_ = windowId;
  lastPresentedSize_ = parent->size();
  container_ = QWidget::createWindowContainer(page, parent);
  container_->setObjectName(QStringLiteral("gecko-wayland-container"));
  container_->setFocusPolicy(Qt::StrongFocus);
  // Return an empty Qt-owned page before GTK maps. This breaks the hidden
  // display cycle: IPC present_window can now Show GTK at its configured size.
  // Viewable = presentable: the client acked a page configure. Before that
  // nothing is shown and a keyboard hand-off would be refused (pending).
  connect(page, &GeckoWaylandPageWindow::presentable, this, [this] { emit embeddedViewable(); });
  // The gate will not open (no ack): an explicit, recoverable error instead
  // of a black page. The seam's recoverable failure today is
  // embeddedGeometryRefused (GeckoPresentationSurface: container hidden,
  // status shown, retried on the next presentation attempt, when the page
  // re-sends its configure). A dedicated signal is proposed in
  // STAGE2-OUTSIDE.patch.
  connect(page, &GeckoWaylandPageWindow::presentationFailed, this, [this](const QString &why) {
    emit embeddedGeometryRefused(QStringLiteral("the page was not acknowledged: ") + why);
  });
  // Legacy content-painted messages cannot identify a Wayland commit and
  // therefore are never connected to presentation authority.
  connect(session_, &GeckoSession::presentationChanging, page,
          [this, page, windowId](const QString &id) {
            if (page->hasSurface() && (id == windowId || (!session_->supportsMultiWindow() && id.isEmpty()))) {
              page->armDocumentFence(QString());
              // What the presented document was when this navigation began
              // (see the same-document rule in checkIdentity).
              const QString tab = session_->supportsMultiWindow() ? session_->activeTabId(windowId_)
                                                                  : session_->activeTabId();
              const auto *view = session_->view(tab);
              unknownFenceTab_ = tab;
              unknownFenceUrl_ = view ? view->url() : QUrl();
              unknownFenceSawLoading_ = false;
              unknownFenceClock_.start();
            }
          });
  auto checkIdentity = [this, page] {
    if (!session_ || generation_ != session_->generation()) {
      page->invalidateContent(QStringLiteral("session generation changed"));
      return;
    }
    const QString tab = session_->supportsMultiWindow() ? session_->activeTabId(windowId_) : session_->activeTabId();
    const auto *view = session_->view(tab);
    const QString document = view ? view->documentId() : QString();
    const auto isNewTab = [](const GeckoSessionView *v) {
      return v && (v->url() == QUrl(QStringLiteral("dalinira://newtab/")) ||
                   v->snapshot().value(QStringLiteral("internalPage")).toString() == QLatin1String("newtab"));
    };
    // A navigation that never replaces the document: a same-document history
    // step (YouTube's watch page back to its home feed is pushState/popstate
    // inside one document), a load the page cancelled, or a back the page
    // ignored. presentationChanging armed the fence before its document was
    // known and no document change will ever name one, so the fence (frozen
    // last frame, no input; after its deadline a blank page) would stay for
    // good, until another tab activation re-armed it. Once the host reports
    // that same document settled after the navigation (its URL changed, its
    // load ended, or the host stayed idle on it), the fence waits for that
    // document: only a frame the renderer sealed for it after the fence lifts
    // it, as for any other navigation.
    if (page->hasSurface() && page->isAwaitingUnknownDocument() && view && tab == observedTab_ &&
        tab == unknownFenceTab_ && !document.isEmpty() && document == observedDocument_) {
      if (view->isLoading()) {
        unknownFenceSawLoading_ = true;
      } else if (view->url() != unknownFenceUrl_ || unknownFenceSawLoading_ ||
                 (unknownFenceClock_.isValid() && unknownFenceClock_.elapsed() >= kSameDocumentSettleMs)) {
        page->armDocumentFence(document);
      }
    }
    if (page->hasSurface() && (tab != observedTab_ || document != observedDocument_)) {
      page->armDocumentFence(document);
      // Another tab is presented: never keep showing the previous tab's frame.
      if (tab != observedTab_)
        page->switchRetainedTab(observedTab_, tab, observedTabIsNewTab_ || isNewTab(session_->view(observedTab_)),
                                isNewTab(view));
    }
    // A New Tab page without its own retained frame shows the last New Tab
    // (same background) until its first certified paint (Brave-like).
    if (page->hasSurface() && isNewTab(view)) page->retainNewTabTemplate();
    observedTab_ = tab;
    observedDocument_ = document;
    if (view) observedTabIsNewTab_ = isNewTab(view);
    // The new document exists: its renderer seal (bound to this document id)
    // may lift the fence on its first paint, as browsers show a page while it
    // loads. Waiting for the load to finish kept slow pages (YouTube) black.
    page->setDocumentSettled(view && !document.isEmpty());
  };
  checkIdentity();
  connect(session_, &GeckoSession::eventReceived, page, checkIdentity);
  // A host that stays silent after a same-document step still gets the
  // settle check (connected after the fence-arming handler above).
  connect(session_, &GeckoSession::presentationChanging, page, [page, checkIdentity](const QString &) {
    QTimer::singleShot(kSameDocumentSettleMs + 50, page, checkIdentity);
  });
  page->setKeyFilter(keyFilter_);
  // A keyboard request still pending when the client acks completes only if
  // the same rules as focusEmbedded() hold then (the X11 pending page focus
  // rules): Qt focus on the page's container, owner active, no popup/modal.
  page->setFocusIntent([this] { return focusAllowedNow(); });
  connect(page, &GeckoWaylandPageWindow::embeddedClicked, this, &GeckoPresentationBackend::embeddedClicked);
  // Extension popups opened via IPC from Qt chrome have no Wayland input
  // serial and therefore no xdg_popup.grab; GTK unmaps them on popup_done
  // without firing GDK_GRAB_BROKEN, so tell the Gecko host to hide any open
  // extension panel when the compositor dismisses popups.
  connect(page, &GeckoWaylandPageWindow::popupsDismissed, this, [this] {
    if (!session_ || session_->state() != GeckoSession::State::Ready || generation_ != session_->generation())
      return;
    const QString tab = session_->supportsMultiWindow() ? session_->activeTabId(windowId_) : session_->activeTabId();
    if (!tab.isEmpty())
      session_->submit(QStringLiteral("extension_action_dismiss"), {{QStringLiteral("tabId"), tab}});
  });
  connect(connection_, &GeckoWaylandHostConnection::outerDisplayLost, this,
          &GeckoWaylandPresentationAdapter::handleOuterDisplayLost, Qt::UniqueConnection);
  connect(page, &GeckoWaylandPageWindow::surfaceLost, this, &GeckoPresentationBackend::embeddedGone);
  connect(session_, &GeckoSession::windowClosed, this, [this, windowId](const QString &id, const QString &) {
    if (id == windowId && page_) { forget(); emit embeddedGone(QStringLiteral("IPC window closed")); }
  });
  page->installEventFilter(this);
  container_->installEventFilter(this);
  if (parent != owner_) parent->installEventFilter(this);
  owner_->installEventFilter(this);
  connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
    // Owned, or requested and still pending (gate closed).
    if (!page_ || !owner_ || !container_ || (!ownsKeyboardFocus() && !page_->hasPendingFocus())) return;
    // A Qt widget of the same window took the focus (the address field, a
    // dialog): only the page lets go of the keyboard. focusQt(owner_) here
    // would move Qt's focus to the top level and away from that widget.
    if (now && now->window() == owner_ && now != container_ && now != owner_ && now != container_->parentWidget()) {
      page_->focusQt(nullptr);
      // The platform focus is still on the page's window: give it back to
      // the top level, whose focus widget is `now`.
      if (owner_->windowHandle() && QGuiApplication::focusWindow() != owner_->windowHandle()) owner_->activateWindow();
    }
  });
  return container_;
}
void GeckoWaylandPresentationAdapter::handleOuterDisplayLost(const QString &reason) {
  if (outerDisplayLost_) return;
  outerDisplayLost_ = true;
  if (page_) page_->markOuterDisplayLost(reason);
  forget();
}

void GeckoWaylandPresentationAdapter::forget() {
  if (forgetting_) return;
  forgetting_ = true;

  // Local-steal all QPointer state BEFORE disconnecting or deleting so any
  // reentrant signal (destroyed, surfaceLost, focusChanged) sees clean state
  // and cannot double-free or use-after-free.
  QPointer<GeckoSession> session = session_;
  QPointer<GeckoWaylandPageWindow> page = page_;
  QPointer<QWidget> container = container_;
  QPointer<QWidget> owner = owner_;
  page_.clear();
  container_.clear();
  owner_.clear();
  generation_ = 0;
  windowId_.clear();
  lastPresentedSize_ = QSize();
  observedTabIsNewTab_ = false;

  if (connection_) disconnect(connection_, nullptr, this, nullptr);
  if (session) disconnect(session, nullptr, this, nullptr);
  if (page && session) disconnect(session, nullptr, page, nullptr);
  if (qApp) disconnect(qApp, nullptr, this, nullptr);
  if (owner) owner->removeEventFilter(this);
  if (container) {
    if (container->parentWidget() && container->parentWidget() != owner)
      container->parentWidget()->removeEventFilter(this);
    container->removeEventFilter(this);
    container->hide();
  }
  if (page) {
    disconnect(page, nullptr, this, nullptr);
    page->removeEventFilter(this);
    if (outerDisplayLost_) page->markOuterDisplayLost();
    // QWidget::createWindowContainer() takes Qt ownership of `page`; deleting
    // `page` explicitly clears QWindowContainer's internal QPointer safely
    // (and if `container` already destroyed `page`, our QPointer `page` is null).
    delete page.data();
  }
  forgetting_ = false;
}
bool GeckoWaylandPresentationAdapter::hasSurface() const {
  return page_ && session_ && connection_ && connection_->matches(session_->hostPid(), generation_) && page_->hasSurface();
}
bool GeckoWaylandPresentationAdapter::ownsKeyboardFocus() const { return hasSurface() && page_->ownsKeyboardFocus(); }
bool GeckoWaylandPresentationAdapter::focusAllowedNow() const {
  if (!page_ || !session_ || !container_ || !owner_ || session_->state() != GeckoSession::State::Ready ||
      !container_->isVisible() || !owner_->isActiveWindow() || QApplication::activeWindow() != owner_ ||
      QGuiApplication::applicationState() != Qt::ApplicationActive || QApplication::activePopupWidget() ||
      (QApplication::activeModalWidget() && QApplication::activeModalWidget() != owner_) || !keyboardInTopLevel())
    return false;
  QWidget *focused = QApplication::focusWidget();
  return !focused || focused == container_ || focused == owner_ || focused == container_->parentWidget();
}
bool GeckoWaylandPresentationAdapter::focusEmbedded() {
  if (!hasSurface() || !focusAllowedNow()) return false;
  QWidget *focused = QApplication::focusWidget();
  if (!focused || focused == owner_) container_->setFocus(Qt::OtherFocusReason);
  return page_->focusEmbedded();
}
void GeckoWaylandPresentationAdapter::focusQt(QWidget *owner) {
  if (owner == owner_ && ownsKeyboardFocus()) page_->focusQt(owner);
}
bool GeckoWaylandPresentationAdapter::keepBelowOverlay(QWidget *overlay) {
  if (!overlay || !owner_ || overlay->window() != owner_ || !container_) return false;
  // Both are Qt-owned native children. QWidget::raise() keeps Qt's own order
  // (painting, input), but Qt's Wayland client never restacks a child's
  // subsurface: the page's native window, created or re-created after an
  // overlay, would cover it. Place the subsurfaces explicitly.
  overlay->raise();
  QWindow *topLevel = owner_->windowHandle();
  const auto directChild = [topLevel](QWindow *window) -> QWindow * {
    while (window && window->parent() && window->parent() != topLevel) window = window->parent();
    return window && window->parent() == topLevel ? window : nullptr;
  };
  QWindow *overlayWindow = directChild(overlay->windowHandle());
  QWindow *pageWindow = directChild(page_ ? static_cast<QWindow *>(page_.data()) : container_->windowHandle());
  if (!topLevel || !overlayWindow || !pageWindow || overlayWindow == pageWindow) return true;
  // One restacking pass (GeckoPresentationSurface::restoreOverlayStacking)
  // visits the overlays bottom to top: each goes above the previous one, the
  // first above the page, so their own order is kept.
  QWindow *below = stackTop_ ? stackTop_.data() : pageWindow;
  if (!stackPassQueued_) {
    stackPassQueued_ = true;
    QTimer::singleShot(0, this, [this] {
      stackPassQueued_ = false;
      stackTop_.clear();
    });
  }
  if (placeNativeChildAbove(overlayWindow, below, topLevel) ||
      (below != pageWindow && placeNativeChildAbove(overlayWindow, pageWindow, topLevel)))
    stackTop_ = overlayWindow;
  return true;
}
void GeckoWaylandPresentationAdapter::synchronizePresentation(QWidget *container) {
  if (!container_ || container != container_ || container->window() != owner_ || !page_) return;
  if (container->parentWidget() && container->parentWidget() != owner_) {
    container->parentWidget()->removeEventFilter(this);
    container->parentWidget()->installEventFilter(this);
  }
  const QSize targetSize = container->size();
  if (targetSize != lastPresentedSize_ && !targetSize.isEmpty()) {
    // Only arm a resize fence when page_ will actually be resized to a new size
    // (sending a fresh xdg_toplevel.configure). When container_ already resized
    // page_ before synchronizePresentation() ran (e.g. initial geometry out of
    // the 1x1 parking widget), page_->resize(targetSize) is a no-op and Gecko
    // will not repaint a static page.
    if (page_->hasSurface() && page_->size() != targetSize) {
      QString docId;
      if (session_) {
        const QString tabId = !windowId_.isEmpty() ? session_->activeTabId(windowId_) : session_->activeTabId();
        if (const auto *v = session_->view(tabId)) {
          docId = v->documentId();
        }
      }
      page_->armContentReadinessFence(targetSize, docId);
    }
    lastPresentedSize_ = targetSize;
  }
  page_->resize(container->size());
  if (container->isVisible()) page_->show(); else page_->hide();
}
QJsonObject GeckoWaylandPresentationAdapter::inspect(QWidget *owner, QWidget *container) const {
  QJsonObject result = page_ ? page_->inspect() : QJsonObject{};
  bool inside = false;
  if (owner && owner == owner_ && container && container == container_ && container->window() == owner && page_)
    for (QWindow *native = page_->parent(); native; native = native->parent())
      if (native == owner->windowHandle()) { inside = true; break; }
  result.insert(QStringLiteral("transport"), QStringLiteral("private-wayland-software-prototype"));
  result.insert(QStringLiteral("insideQtTopLevel"), inside);
  result.insert(QStringLiteral("inputFocusOnEmbedded"), ownsKeyboardFocus());
  return result;
}
bool GeckoWaylandPresentationAdapter::topLevelHasKeyboard() const {
  return owner_ && QGuiApplication::focusWindow() == owner_->windowHandle();
}
void GeckoWaylandPresentationAdapter::setKeyFilter(GeckoWaylandPageWindow::KeyFilter filter) {
  keyFilter_ = std::move(filter);
  if (page_) page_->setKeyFilter(keyFilter_);
}
qreal GeckoWaylandPresentationAdapter::hostDevicePixelRatio(qreal ratio) const { return qMax(1,qCeil(ratio-0.001)); }
QImage GeckoWaylandPresentationAdapter::lastPresentedFrame() const {
  return page_ && !page_->hasPresentationFailed() ? page_->presentedFrame() : QImage();
}
bool GeckoWaylandPresentationAdapter::keyboardInTopLevel() const {
  if (!owner_) return false;
  for (QWindow *window = QGuiApplication::focusWindow(); window; window = window->parent())
    if (window == owner_->windowHandle()) return true;
  return false;
}
bool GeckoWaylandPresentationAdapter::eventFilter(QObject *object, QEvent *event) {
  if (object == page_ && event->type() == QEvent::Expose && page_->isPresentable()) emit embeddedViewable();
  if (object == container_ && event->type() == QEvent::Resize) {
    auto *re = static_cast<QResizeEvent *>(event);
    if (!re->size().isEmpty()) {
      const bool sizeChanged = re->oldSize().isValid()
          ? re->oldSize() != re->size()
          : (lastPresentedSize_.isValid() && lastPresentedSize_ != re->size());
      if (sizeChanged && page_ && page_->hasSurface() && page_->size() != re->size()) {
        QString docId;
        if (session_) {
          const QString tabId = !windowId_.isEmpty() ? session_->activeTabId(windowId_) : session_->activeTabId();
          if (const auto *v = session_->view(tabId)) {
            docId = v->documentId();
          }
        }
        page_->armContentReadinessFence(re->size(), docId);
      }
      lastPresentedSize_ = re->size();
    }
  }
  if ((event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) && ownsKeyboardFocus() && page_ &&
      container_ && (object == container_ || object == owner_ || object == container_->parentWidget())) {
    QWidget *focused = QApplication::focusWidget();
    if (!focused || focused == container_ || focused == owner_ || focused == container_->parentWidget()) {
      QCoreApplication::sendEvent(page_, event);
      return true;
    }
  }
  return false;
}
}
