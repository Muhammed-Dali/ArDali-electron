#include "browser_layout_controller.h"

#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QSettings>
#include <QWindow>

namespace dalinira::layout {

namespace {
const QString kAutoHideKey = QStringLiteral("browser/sidePanelAutoHide");

// A menu (context menu, the panel's own popups) or a pressed button means the
// user is still working with the panel: it must not slide away under them.
bool userBusyElsewhere() {
  return QApplication::activePopupWidget() != nullptr || QApplication::mouseButtons() != Qt::NoButton;
}
}  // namespace

QString sidePanelStateName(SidePanelState state) {
  switch (state) {
    case SidePanelState::None: return QStringLiteral("none");
    case SidePanelState::Docked: return QStringLiteral("docked");
    case SidePanelState::Collapsed: return QStringLiteral("collapsed");
    case SidePanelState::Revealed: return QStringLiteral("revealed");
  }
  return QStringLiteral("none");
}

bool sidePanelAutoHideEnabled(BrowserLayoutMode mode) {
  const QSettings settings;
  if (settings.contains(kAutoHideKey)) return settings.value(kAutoHideKey).toBool();
  return mode == BrowserLayoutMode::FloatingSidebar;
}

namespace {
int storedAutoHideSetting() {
  const QSettings settings;
  return settings.contains(kAutoHideKey) ? (settings.value(kAutoHideKey).toBool() ? 1 : 0) : -1;
}
}  // namespace

void setSidePanelAutoHideEnabled(bool enabled) {
  QSettings settings;
  settings.setValue(kAutoHideKey, enabled);
  settings.sync();
}

BrowserLayoutController::BrowserLayoutController(QWidget *window,
                                                 QWidget *bodyContainer,
                                                 QBoxLayout *bodyLayout,
                                                 QWidget *sidePanel,
                                                 QWidget *pageStack,
                                                 QWidget *topBar,
                                                 QWidget *tabStrip,
                                                 QWidget *navBar,
                                                 QObject *parent)
    : QObject(parent),
      window_(window),
      bodyContainer_(bodyContainer),
      bodyLayout_(bodyLayout),
      sidePanel_(sidePanel),
      pageStack_(pageStack),
      topBar_(topBar),
      tabStrip_(tabStrip),
      navBar_(navBar),
      mode_(BrowserLayoutMode::Classic),
      autoHideSetting_(storedAutoHideSetting()) {
  if (bodyContainer_) bodyContainer_->setMouseTracking(true);
  // Revealing never takes keyboard focus from the page or the address bar.
  if (sidePanel_) sidePanel_->setAttribute(Qt::WA_ShowWithoutActivating);
  // One application filter sees the body's and the panel's events once each.
  if (qApp) qApp->installEventFilter(this);

  hideTimer_ = new QTimer(this);
  hideTimer_->setObjectName(QStringLiteral("sidePanelHideTimer"));
  hideTimer_->setSingleShot(true);
  hideTimer_->setInterval(kHideDelayMs);
  connect(hideTimer_, &QTimer::timeout, this, [this] {
    if (!pointerRevealed_ || state_ != SidePanelState::Revealed) return;
    if (userBusyElsewhere()) {
      hideTimer_->start();
      return;
    }
    if (!pointerOverPanel(QCursor::pos())) hidePointerRevealed();
  });

}

bool BrowserLayoutController::isSidePanelVisible() const {
  return sidePanel_ && !sidePanel_->isHidden();
}

bool BrowserLayoutController::isSidePanelOnLeft() const {
  return mode_ != BrowserLayoutMode::Classic && panelOnLeft() && isSidePanelVisible();
}

bool BrowserLayoutController::isSidePanelOnRight() const {
  return mode_ != BrowserLayoutMode::Classic && !panelOnLeft() && isSidePanelVisible();
}

bool BrowserLayoutController::isHorizontalTabsVisible() const {
  return tabStrip_ && !tabStrip_->isHidden();
}

bool BrowserLayoutController::isVerticalTabsEnabled() const {
  return mode_ == BrowserLayoutMode::VerticalTabsLeft ||
         mode_ == BrowserLayoutMode::VerticalTabsRight;
}

bool BrowserLayoutController::isFloatingPanelEnabled() const {
  return mode_ == BrowserLayoutMode::FloatingSidebar;
}

bool BrowserLayoutController::isBottomTabsEnabled() const { return false; }

bool BrowserLayoutController::isAutoHideActive() const {
  if (mode_ == BrowserLayoutMode::Classic) return false;
  return autoHideSetting_ < 0 ? isFloatingPanelEnabled() : autoHideSetting_ == 1;
}

bool BrowserLayoutController::preservesPageWidget(QWidget *page) const {
  return page && pageStack_ && (page == pageStack_ || page->parentWidget() == pageStack_ ||
                               pageStack_->isAncestorOf(page));
}

void BrowserLayoutController::setLayoutMode(BrowserLayoutMode mode, bool animated) {
  mode_ = mode;
  if (mode == BrowserLayoutMode::FloatingSidebar)
    floatingOnRight_ = QSettings().value(QStringLiteral("browser/sidePanelDockedMode"), QStringLiteral("left_panel")).toString() == QLatin1String("right_panel");
  animationsEnabled_ = animated;
  stopSlide();
  hideTimer_->stop();
  pointerRevealed_ = false;
  revealSuppressed_ = false;
  // Start from a clean slate: the panel's place follows from the new mode.
  undock();
  if (sidePanel_) sidePanel_->hide();
  state_ = SidePanelState::None;
  switch (mode) {
    case BrowserLayoutMode::Classic:
      applyClassicLayout(animated);
      break;
    case BrowserLayoutMode::VerticalTabsLeft:
      applyLeftPanelLayout(animated);
      break;
    case BrowserLayoutMode::VerticalTabsRight:
      applyRightPanelLayout(animated);
      break;
    case BrowserLayoutMode::FloatingSidebar:
      applyFloatingPanelLayout(animated);
      break;
  }
  // A layout switch places the panel at once; only reveals and hides slide.
  animationsEnabled_ = false;
  applyState(targetState());
  animationsEnabled_ = animated;
  emit pinnedChanged(isPinned());
  emit layoutModeChanged(mode_);
}

void BrowserLayoutController::applyClassicLayout(bool /*animated*/) {
  if (topBar_) topBar_->setVisible(!fullScreen_);
  if (navBar_) navBar_->setVisible(!fullScreen_);
  if (tabStrip_) tabStrip_->show();
}

void BrowserLayoutController::applyLeftPanelLayout(bool /*animated*/) {
  if (topBar_) topBar_->setVisible(!fullScreen_);
  if (navBar_) navBar_->hide();
  if (tabStrip_) tabStrip_->hide();
}

void BrowserLayoutController::applyRightPanelLayout(bool animated) {
  applyLeftPanelLayout(animated);
}

void BrowserLayoutController::applyVerticalTabsLayout(bool animated) {
  applyLeftPanelLayout(animated);
}

void BrowserLayoutController::applyFloatingPanelLayout(bool animated) {
  applyLeftPanelLayout(animated);
}

void BrowserLayoutController::setAutoHideEnabled(bool enabled) {
  const bool wasPinned = isPinned();
  autoHideSetting_ = enabled ? 1 : 0;
  if (isPinned() == wasPinned) return;
  pointerRevealed_ = false;
  hideTimer_->stop();
  evaluate();
  emit pinnedChanged(isPinned());
}

void BrowserLayoutController::setNewTabActive(bool newTab, bool loading) {
  Q_UNUSED(loading);
  // Only New Tab owns this hold. A stale engine loading snapshot must never
  // keep a website docked after navigation/search has already left New Tab.
  if (newTabHold_ == newTab) return;
  newTabHold_ = newTab;
  if (!newTab && sidePanel_ && isAutoHideActive()) {
    // Leaving New Tab (the address bar, the page's own search, a tile, a
    // website tab picked in the panel) is a navigation: the panel glides
    // away by itself, wherever the pointer rests, and focus left in the
    // omnibox (it lives in this panel) does not hold it.
    collapseForNavigation();
    return;
  }
  evaluate();
}

bool BrowserLayoutController::pointerInRevealBand(const QPoint &globalPos) const {
  if (!bodyContainer_) return false;
  const QPoint local = bodyContainer_->mapFromGlobal(globalPos);
  const int edgeDistance = panelOnLeft() ? local.x() : bodyContainer_->width() - 1 - local.x();
  return local.y() >= 0 && local.y() < bodyContainer_->height() && edgeDistance >= 0 && edgeDistance < kRevealEdgePx;
}

void BrowserLayoutController::collapseForNavigation() {
  if (!sidePanel_ || !isAutoHideActive() || newTabHold_) {
    evaluate();
    return;
  }
  hideTimer_->stop();
  pointerRevealed_ = false;
  clearPanelFocus();
  // The pointer may rest on the window edge where the panel was: that is not
  // a new approach. It reveals again once it has left the band (or by key).
  revealSuppressed_ = pointerInRevealBand(QCursor::pos());
  navigationCollapse_ = true;
  evaluate(true);
  navigationCollapse_ = false;
}

bool BrowserLayoutController::clearPanelFocus() {
  QWidget *focus = QApplication::focusWidget();
  if (!focus || !sidePanel_ || (focus != sidePanel_ && !sidePanel_->isAncestorOf(focus))) return false;
  focus->clearFocus();
  return true;
}

void BrowserLayoutController::releaseKeyboardReveal() {
  if (!sidePanel_ || !isAutoHideActive() || newTabHold_) return;
  // The user navigated (address bar, bookmark, search) and the page takes
  // focus: a revealed panel goes now, also with the pointer resting on it.
  // An embedded native page may leave Qt's focus widget on the omnibox (it
  // lives in this panel); collapseForNavigation releases it explicitly.
  QWidget *focus = QApplication::focusWidget();
  const bool panelFocus = focus && (focus == sidePanel_ || sidePanel_->isAncestorOf(focus));
  if (state_ == SidePanelState::Revealed || panelFocus) collapseForNavigation();
}

void BrowserLayoutController::panelFocusLost() {
  if (userBusyElsewhere()) return;
  if (!pointerOverPanel(QCursor::pos())) {
    hidePointerRevealed();
    return;
  }
  // Revealed only by focus, pointer on the panel: the pointer owns the
  // reveal from now on, so leaving the panel hides it.
  if (state_ == SidePanelState::Revealed && isAutoHideActive() && !fullScreen_) pointerRevealed_ = true;
  evaluate();
}

void BrowserLayoutController::setFullScreen(bool fullScreen) {
  if (fullScreen_ == fullScreen) return;
  fullScreen_ = fullScreen;
  pointerRevealed_ = false;
  hideTimer_->stop();
  evaluate();
}

void BrowserLayoutController::setTabDragActive(bool dragging) {
  if (dragging_ == dragging) return;
  dragging_ = dragging;
  if (!dragging && state_ == SidePanelState::Revealed && isAutoHideActive()) {
    // The drag kept it open; now the pointer decides again.
    pointerRevealed_ = true;
    if (!pointerOverPanel(QCursor::pos())) hideTimer_->start();
  }
  evaluate();
}

SidePanelState BrowserLayoutController::targetState() const {
  if (mode_ == BrowserLayoutMode::Classic || !sidePanel_ || !bodyLayout_) return SidePanelState::None;
  // Fullscreen content (page element or browser fullscreen) is never covered.
  if (fullScreen_) return SidePanelState::Collapsed;
  // A drag that started in the visible panel keeps it where it is.
  if (dragging_ && (state_ == SidePanelState::Docked || state_ == SidePanelState::Revealed)) return state_;
  // Pinned, or the New Tab page: part of the window, beside the page (also
  // in the floating layout, whose card style is for the overlay reveal).
  if (!isAutoHideActive() || newTabHold_) return SidePanelState::Docked;
  QWidget *focus = QApplication::focusWidget();
  if (focus && (focus == sidePanel_ || sidePanel_->isAncestorOf(focus))) return SidePanelState::Revealed;
  if (pointerRevealed_) return SidePanelState::Revealed;
  return SidePanelState::Collapsed;
}

void BrowserLayoutController::evaluate(bool navigation) {
  SidePanelState next = targetState();
  // A docked panel that stops being held without a navigation (auto-hide
  // switched on with the pointer on the pin button) stays usable over the
  // page until the pointer leaves. A navigation never takes this hold: the
  // panel glides away (collapseForNavigation).
  if (!navigation && next == SidePanelState::Collapsed && state_ == SidePanelState::Docked && !fullScreen_ &&
      pointerOverPanel(QCursor::pos())) {
    pointerRevealed_ = true;
    next = SidePanelState::Revealed;
  }
  if (next != state_) applyState(next);
  updateRevealEdge();
}

void BrowserLayoutController::applyState(SidePanelState next) {
  if (!sidePanel_ || !bodyContainer_) return;
  const QPointer<QWidget> focused = QApplication::focusWidget();
  const bool panelHadFocus = focused && sidePanel_->isAncestorOf(focused);
  const SidePanelState previous = state_;
  state_ = next;
  if (next != SidePanelState::Revealed) hideTimer_->stop();
  // A Gecko page is an embedded native window, and with it the page stack: an alien
  // panel would be painted under the page. A native panel stacks above it.
  if (next != SidePanelState::None && pageStack_ && pageStack_->internalWinId() && !sidePanel_->internalWinId())
    sidePanel_->winId();
  // The floating layout's overlay is an inset, rounded card.
  // A docked panel gliding out keeps its docked look.
  sidePanel_->setProperty("floatingCard",
                          isFloatingPanelEnabled() && (next == SidePanelState::Revealed ||
                                                       (next == SidePanelState::Collapsed && sidePanel_->isVisible() &&
                                                        !docked_)));
  switch (next) {
    case SidePanelState::None:
      stopSlide();
      undock();
      sidePanel_->hide();
      break;
    case SidePanelState::Docked:
      // From an overlay at the same place: docking is seamless.
      stopSlide();
      dock();
      break;
    case SidePanelState::Collapsed: {
      const bool wasShown = sidePanel_->isVisible();
      if (docked_) {
        const QRect dockedGlobal(sidePanel_->mapToGlobal(QPoint(0, 0)), sidePanel_->size());
        undock();  // the page takes the full width once, here
        prepareNativeOverlay();
        if (wasShown && animationsEnabled_) {
          // The docked panel becomes an overlay where it is (reparenting
          // to the native overlay host hid it) and glides out over the page.
          QWidget *parent = sidePanel_->parentWidget();
          const QRect start(parent ? parent->mapFromGlobal(dockedGlobal.topLeft()) : dockedGlobal.topLeft(),
                            dockedGlobal.size());
          sidePanel_->setGeometry(start);
          sidePanel_->show();
          sidePanel_->raise();
          slideTo(outsideBody(start), true, navigationCollapse_ ? kNavigationSlideMs : kSlideMs);
          break;
        }
        sidePanel_->setGeometry(overlayGeometry(true));
        sidePanel_->raise();
      }
      if (wasShown) slideTo(overlayGeometry(false), true, navigationCollapse_ ? kNavigationSlideMs : kSlideMs);
      else sidePanel_->hide();
      break;
    }
    case SidePanelState::Revealed:
      if (docked_) {
        undock();
        prepareNativeOverlay();
        sidePanel_->setGeometry(overlayGeometry(true));
        sidePanel_->show();
        sidePanel_->raise();
        stopSlide();
        break;
      }
      prepareNativeOverlay();
      if (!sidePanel_->isVisible() || previous == SidePanelState::Collapsed) {
        if (!sidePanel_->isVisible()) sidePanel_->setGeometry(overlayGeometry(false));
        sidePanel_->show();
      }
      sidePanel_->raise();
      slideTo(overlayGeometry(true), false);
      break;
  }
  if (panelHadFocus && focused && sidePanel_->isVisible()) focused->setFocus(Qt::OtherFocusReason);
  updateRevealEdge();
  emit sidePanelStateChanged(next);
}

void BrowserLayoutController::updateRevealEdge() {
  if (!nativeOverlayHost_ || !bodyContainer_) return;
  const bool shown = (state_ == SidePanelState::Collapsed || state_ == SidePanelState::Revealed) &&
                     isAutoHideActive() && !fullScreen_;
  if (!shown) { if (revealEdge_) revealEdge_->hide(); return; }
  if (!revealEdge_) {
    revealEdge_ = new QWidget(nativeOverlayHost_);
    revealEdge_->setObjectName(QStringLiteral("sidePanelRevealEdge"));
    revealEdge_->setAttribute(Qt::WA_ShowWithoutActivating);
    revealEdge_->setAutoFillBackground(true);
    revealEdge_->setFocusPolicy(Qt::NoFocus);
    revealEdge_->setMouseTracking(true);
    revealEdge_->setProperty("daliniraNativeOverlay", true);
    revealEdge_->winId();
  }
  // A native page does not forward Qt mouse moves. A thin native edge gets
  // Enter directly, without page scripts, polling or a visible toolbar button.
  const QPoint origin = nativeOverlayHost_->mapFromGlobal(bodyContainer_->mapToGlobal(QPoint()));
  const int x = panelOnLeft() ? 0 : bodyContainer_->width() - kRevealEdgePx;
  revealEdge_->setGeometry(origin.x() + x, origin.y(), kRevealEdgePx, bodyContainer_->height());
  revealEdge_->show();
  revealEdge_->raise();
}

void BrowserLayoutController::prepareNativeOverlay() {
  if (!sidePanel_ || !nativeOverlayHost_) return;
  // A foreign page is a direct native child of the top-level window. An
  // overlay nested under the body cannot be stacked above that sibling.
  // Join the existing native-overlay restacking policy; never move the page.
  sidePanel_->setProperty("daliniraNativeOverlay", true);
  if (sidePanel_->parentWidget() != nativeOverlayHost_) sidePanel_->setParent(nativeOverlayHost_);
  if (!sidePanel_->internalWinId()) sidePanel_->winId();
}

QRect BrowserLayoutController::overlayGeometry(bool shown) const {
  QRect geometry = overlayRect(shown);
  if (sidePanel_ && bodyContainer_ && sidePanel_->parentWidget() && sidePanel_->parentWidget() != bodyContainer_)
    geometry.translate(sidePanel_->parentWidget()->mapFromGlobal(bodyContainer_->mapToGlobal(QPoint())));
  return geometry;
}

void BrowserLayoutController::dock() {
  if (!bodyLayout_ || !sidePanel_) return;
  if (!docked_) {
    bodyLayout_->removeWidget(sidePanel_);
    if (sidePanel_->parentWidget() != bodyContainer_) sidePanel_->setParent(bodyContainer_);
    if (panelOnLeft()) bodyLayout_->insertWidget(0, sidePanel_);
    else bodyLayout_->addWidget(sidePanel_);
    docked_ = true;
  }
  sidePanel_->show();
}

void BrowserLayoutController::undock() {
  if (!docked_ || !bodyLayout_ || !sidePanel_) return;
  if (sidePanel_->width() >= sidePanel_->minimumWidth()) dockedWidth_ = sidePanel_->width();
  bodyLayout_->removeWidget(sidePanel_);
  docked_ = false;
}

QRect BrowserLayoutController::overlayRect(bool shown) const {
  if (!bodyContainer_ || !sidePanel_) return {};
  const QRect body = bodyContainer_->rect();
  if (isFloatingPanelEnabled()) {
    // The floating layout: a card inset from its remembered left/right edge.
    const int margin = 8;
    const int width = qBound(sidePanel_->minimumWidth(), 224, sidePanel_->maximumWidth());
    const QRect visible(panelOnLeft() ? margin : body.width() - width - margin,
                        margin, width, qMax(1, body.height() - margin * 2));
    return shown ? visible : visible.translated((panelOnLeft() ? -1 : 1) * (width + margin + 2), 0);
  }
  // A docked layout's panel over the page, flush with its own edge.
  const int width = qBound(sidePanel_->minimumWidth(), dockedWidth_, sidePanel_->maximumWidth());
  const int height = qMax(1, body.height());
  if (panelOnLeft()) return QRect(shown ? 0 : -width - 2, 0, width, height);
  return QRect(shown ? body.width() - width : body.width() + 2, 0, width, height);
}

QRect BrowserLayoutController::outsideBody(const QRect &geometry) const {
  QRect target = geometry;
  if (!sidePanel_ || !bodyContainer_) return target;
  QWidget *parent = sidePanel_->parentWidget();
  const QPoint body = parent && parent != bodyContainer_ ? parent->mapFromGlobal(bodyContainer_->mapToGlobal(QPoint()))
                                                         : QPoint();
  if (panelOnLeft()) target.moveRight(body.x() - 2);
  else target.moveLeft(body.x() + bodyContainer_->width() + 2);
  return target;
}

void BrowserLayoutController::slideTo(const QRect &target, bool hideAtEnd, int durationMs) {
  stopSlide();
  if (!animationsEnabled_ || !sidePanel_->isVisible()) {
    sidePanel_->setGeometry(target);
    if (hideAtEnd) sidePanel_->hide();
    return;
  }
  // A short geometry slide of the panel alone: the page is never relaid out
  // or repainted by it (no engine-specific path).
  auto *animation = new QPropertyAnimation(sidePanel_, "geometry", this);
  animation->setDuration(durationMs);
  animation->setEasingCurve(QEasingCurve::OutCubic);
  animation->setStartValue(sidePanel_->geometry());
  animation->setEndValue(target);
  if (hideAtEnd) {
    connect(animation, &QPropertyAnimation::finished, this, [this] {
      if (state_ == SidePanelState::Collapsed && sidePanel_) sidePanel_->hide();
    });
  }
  slide_ = animation;
  animation->start(QAbstractAnimation::DeleteWhenStopped);
}

void BrowserLayoutController::stopSlide() {
  if (slide_) slide_->stop();  // DeleteWhenStopped
  slide_.clear();
}

void BrowserLayoutController::hidePointerRevealed() {
  hideTimer_->stop();
  pointerRevealed_ = false;
  evaluate();
}

bool BrowserLayoutController::pointerOverPanel(const QPoint &globalPos) const {
  if (!sidePanel_ || !sidePanel_->isVisible() || !bodyContainer_) return false;
  if (state_ != SidePanelState::Revealed)
    return QRect(sidePanel_->mapToGlobal(QPoint(0, 0)), sidePanel_->size()).contains(globalPos);
  // Revealed: where the panel is going, not where its slide currently is, and
  // the reveal band itself (the pointer resting on the window edge).
  const QRect shown = overlayRect(true);
  if (QRect(bodyContainer_->mapToGlobal(shown.topLeft()), shown.size()).contains(globalPos)) return true;
  const QPoint local = bodyContainer_->mapFromGlobal(globalPos);
  const int edgeDistance = panelOnLeft() ? local.x() : bodyContainer_->width() - 1 - local.x();
  return local.y() >= 0 && local.y() < bodyContainer_->height() && edgeDistance >= 0 && edgeDistance < kRevealEdgePx;
}

bool BrowserLayoutController::eventFilter(QObject *watched, QEvent *event) {
  if (watched == bodyContainer_ && event->type() == QEvent::Resize) updateRevealEdge();
  if (event->type() == QEvent::FocusOut && sidePanel_) {
    auto *widget = qobject_cast<QWidget *>(watched);
    if (widget && sidePanel_->isAncestorOf(widget)) {
      QTimer::singleShot(0, this, [this] { panelFocusLost(); });
    }
  }
  if (state_ == SidePanelState::Collapsed || state_ == SidePanelState::Revealed) {
    switch (event->type()) {
      case QEvent::Resize:
        if (watched == bodyContainer_ && state_ == SidePanelState::Revealed && !slide_)
          sidePanel_->setGeometry(overlayGeometry(true));
        break;
      case QEvent::Leave:
        // The pointer left the edge band: its next arrival is a new approach.
        if (watched == revealEdge_ && !pointerInRevealBand(QCursor::pos())) revealSuppressed_ = false;
        // Native panels report leaving even where the page hides moves.
        if ((watched == sidePanel_ || watched == revealEdge_) && pointerRevealed_ && state_ == SidePanelState::Revealed &&
            !pointerOverPanel(QCursor::pos()))
          hideTimer_->start();
        break;
      case QEvent::Enter:
        // Not while the pointer still rests where a navigation collapsed it
        // (the edge appearing under it reports an Enter of its own).
        if (watched == revealEdge_ && !revealSuppressed_) {
          pointerRevealed_ = true;
          evaluate();
        }
        if (watched == sidePanel_) hideTimer_->stop();
        break;
      case QEvent::MouseMove: {
        auto *widget = qobject_cast<QWidget *>(watched);
        if (!widget) {
          // A native Wayland page is a foreign QWindow embedded in the body
          // (createWindowContainer): its moves never reach a QWidget. Widget
          // windows are skipped (their QWidget gets the same event below).
          if (isEmbeddedPageWindow(qobject_cast<QWindow *>(watched)))
            updatePanelForPointer(static_cast<QMouseEvent *>(event)->globalPosition().toPoint());
          break;
        }
        if (!bodyContainer_ || (widget != bodyContainer_ && !bodyContainer_->isAncestorOf(widget)))
          break;
        updatePanelForPointer(static_cast<QMouseEvent *>(event)->globalPosition().toPoint());
        break;
      }
      default:
        break;
    }
  }
  return QObject::eventFilter(watched, event);
}

bool BrowserLayoutController::isEmbeddedPageWindow(const QWindow *window) const {
  if (!window || !bodyContainer_ || window->inherits("QWidgetWindow")) return false;
  const QWindow *topLevel = bodyContainer_->window() ? bodyContainer_->window()->windowHandle() : nullptr;
  if (!topLevel || window == topLevel) return false;
  for (const QWindow *ancestor = window->parent(); ancestor; ancestor = ancestor->parent())
    if (ancestor == topLevel) return true;
  return false;
}

void BrowserLayoutController::updatePanelForPointer(const QPoint &globalPos) {
  if (!isAutoHideActive() || fullScreen_ || !bodyContainer_ || !sidePanel_) return;
  if (state_ != SidePanelState::Collapsed && state_ != SidePanelState::Revealed) return;
  if (userBusyElsewhere()) return;
  const QRect body = bodyContainer_->rect();
  const QPoint local = bodyContainer_->mapFromGlobal(globalPos);
  if (state_ == SidePanelState::Collapsed) {
    // A narrow band along the panel's own edge of the body (the page area),
    // so ordinary page use never reveals it.
    if (pointerInRevealBand(globalPos)) {
      if (revealSuppressed_) return;  // still resting where a navigation collapsed it
      pointerRevealed_ = true;
      evaluate();
    } else {
      revealSuppressed_ = false;  // left the band: the next arrival reveals
    }
    return;
  }
  if (pointerOverPanel(globalPos)) {
    hideTimer_->stop();
    return;
  }
  if (!pointerRevealed_) return;  // kept open or dragging: the pointer does not hide it
  const QRect panel = overlayRect(true);  // where it is shown, also mid-slide
  const int beyond = panelOnLeft() ? local.x() - panel.right() : panel.left() - local.x();
  if (body.contains(local) && beyond > kLeaveSlackPx) {
    hidePointerRevealed();  // clearly gone: no delay
    return;
  }
  if (!hideTimer_->isActive()) hideTimer_->start();
}

void BrowserLayoutController::revealForKeyboard() {
  if (mode_ == BrowserLayoutMode::Classic || fullScreen_) return;
  hideTimer_->stop();
  revealSuppressed_ = false;
  pointerRevealed_ = true;
  evaluate();
}

} // namespace dalinira::layout
