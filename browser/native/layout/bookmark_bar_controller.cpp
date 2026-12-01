#include "bookmark_bar_controller.h"
#include "browser_layout.h"

#include <QApplication>
#include <QBoxLayout>
#include <QCursor>
#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QRegion>
#include <QSettings>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>

namespace dalinira::layout {

namespace {
const QString kModeKey = QStringLiteral("browser/bookmarkBarVisibility");
const QString kRevealDelayKey = QStringLiteral("browser/bookmarkBarRevealDelayMs");
const QString kHideDelayKey = QStringLiteral("browser/bookmarkBarHideDelayMs");
const QString kAnimatedKey = QStringLiteral("browser/bookmarkBarFloatingAnimation");
}  // namespace

QString bookmarkBarModeToString(BookmarkBarMode mode) {
  switch (mode) {
    case BookmarkBarMode::AlwaysShow: return QStringLiteral("always");
    case BookmarkBarMode::NewTabOnly: return QStringLiteral("new_tab");
    case BookmarkBarMode::AutoHideFloating: return QStringLiteral("floating");
    case BookmarkBarMode::Never: return QStringLiteral("never");
  }
  return QStringLiteral("new_tab");
}

BookmarkBarMode bookmarkBarModeFromString(const QString &value) {
  const QString token = value.trimmed().toLower();
  if (token == QLatin1String("always")) return BookmarkBarMode::AlwaysShow;
  if (token == QLatin1String("floating")) return BookmarkBarMode::AutoHideFloating;
  if (token == QLatin1String("never")) return BookmarkBarMode::Never;
  // "new_tab", missing, or a value this version does not know.
  return BookmarkBarMode::NewTabOnly;
}

bool hasExplicitBookmarkBarMode() {
  return QSettings().contains(kModeKey);
}

BookmarkBarMode currentBookmarkBarMode(BrowserLayoutMode layout) {
  const QSettings settings;
  if (settings.contains(kModeKey)) return bookmarkBarModeFromString(settings.value(kModeKey).toString());
  // Never materialize an automatic value: key presence is the provenance.
  // Existing unsourced values are deliberately preserved as user choices.
  return layout == BrowserLayoutMode::Classic ? BookmarkBarMode::NewTabOnly : BookmarkBarMode::Never;
}

BookmarkBarMode currentBookmarkBarMode() {
  return currentBookmarkBarMode(currentLayoutMode());
}

void setPersistedBookmarkBarMode(BookmarkBarMode mode) {
  QSettings settings;
  settings.setValue(kModeKey, bookmarkBarModeToString(mode));
  settings.sync();
}

FloatingBookmarkBarOptions currentFloatingBookmarkBarOptions() {
  const QSettings settings;
  FloatingBookmarkBarOptions options;
  options.revealDelayMs = qBound(0, settings.value(kRevealDelayKey, options.revealDelayMs).toInt(),
                                 FloatingBookmarkBarOptions::kMaxRevealDelayMs);
  options.hideDelayMs = qBound(FloatingBookmarkBarOptions::kMinHideDelayMs,
                               settings.value(kHideDelayKey, options.hideDelayMs).toInt(),
                               FloatingBookmarkBarOptions::kMaxHideDelayMs);
  options.animated = settings.value(kAnimatedKey, true).toBool();
  return options;
}

void setPersistedFloatingBookmarkBarOptions(const FloatingBookmarkBarOptions &options) {
  QSettings settings;
  settings.setValue(kRevealDelayKey, qBound(0, options.revealDelayMs, FloatingBookmarkBarOptions::kMaxRevealDelayMs));
  settings.setValue(kHideDelayKey, qBound(FloatingBookmarkBarOptions::kMinHideDelayMs, options.hideDelayMs,
                                          FloatingBookmarkBarOptions::kMaxHideDelayMs));
  settings.setValue(kAnimatedKey, options.animated);
  settings.sync();
}

bool reducedMotionRequested() {
  if (qEnvironmentVariableIntValue("DALINIRA_REDUCED_MOTION") == 1 ||
      qEnvironmentVariableIntValue("DALINIRA_DISABLE_ANIMATIONS") == 1)
    return true;
  const QSettings settings;
  return settings.value(QStringLiteral("ui/reduceMotion"), false).toBool() ||
         !settings.value(QStringLiteral("ui/animationsEnabled"), true).toBool() ||
         !settings.value(QStringLiteral("browser/animationsEnabled"), true).toBool();
}

QString bookmarkBarPresentationName(BookmarkBarPresentation presentation) {
  switch (presentation) {
    case BookmarkBarPresentation::Hidden: return QStringLiteral("hidden");
    case BookmarkBarPresentation::Docked: return QStringLiteral("docked");
    case BookmarkBarPresentation::FloatingCollapsed: return QStringLiteral("floating-collapsed");
    case BookmarkBarPresentation::FloatingRevealed: return QStringLiteral("floating-revealed");
  }
  return QStringLiteral("hidden");
}

BookmarkBarPresentation resolveBookmarkBarPresentation(BookmarkBarMode mode, bool newTabActive, bool fullScreen) {
  switch (mode) {
    case BookmarkBarMode::AlwaysShow:
      return fullScreen ? BookmarkBarPresentation::Hidden : BookmarkBarPresentation::Docked;
    case BookmarkBarMode::NewTabOnly:
      return !fullScreen && newTabActive ? BookmarkBarPresentation::Docked : BookmarkBarPresentation::Hidden;
    case BookmarkBarMode::AutoHideFloating:
      // Stays an overlay in fullscreen too (no relayout); fullscreen only
      // disables the reveal.
      return BookmarkBarPresentation::FloatingCollapsed;
    case BookmarkBarMode::Never:
      return BookmarkBarPresentation::Hidden;
  }
  return BookmarkBarPresentation::Hidden;
}

BookmarkBarController::BookmarkBarController(QWidget *bar, QBoxLayout *dockLayout, QWidget *dockAfter,
                                             QWidget *overlayParent, QWidget *pageArea, QObject *parent)
    : QObject(parent),
      bar_(bar),
      dockLayout_(dockLayout),
      dockAfter_(dockAfter),
      overlayParent_(overlayParent),
      pageArea_(pageArea),
      dockParent_(bar ? bar->parentWidget() : nullptr),
      options_(currentFloatingBookmarkBarOptions()) {
  // Revealing never takes keyboard focus from the page or the address bar.
  if (bar_) bar_->setAttribute(Qt::WA_ShowWithoutActivating);
  presentation_ = bar_ && !bar_->isHidden() ? BookmarkBarPresentation::Docked : BookmarkBarPresentation::Hidden;

  revealTimer_ = new QTimer(this);
  revealTimer_->setObjectName(QStringLiteral("bookmarkBarRevealTimer"));
  revealTimer_->setSingleShot(true);
  connect(revealTimer_, &QTimer::timeout, this, &BookmarkBarController::onRevealTimeout);

  hideTimer_ = new QTimer(this);
  hideTimer_->setObjectName(QStringLiteral("bookmarkBarHideTimer"));
  hideTimer_->setSingleShot(true);
  connect(hideTimer_, &QTimer::timeout, this, &BookmarkBarController::onHideTimeout);
}

BookmarkBarController::~BookmarkBarController() {
  setApplicationFilter(false);
  stopSlide();
}

void BookmarkBarController::update(BookmarkBarMode mode, bool newTabActive, bool fullScreen) {
  mode_ = mode;
  fullScreen_ = fullScreen;
  BookmarkBarPresentation next = resolveBookmarkBarPresentation(mode, newTabActive, fullScreen);
  // A tab switch or navigation (a bookmark click) while the bar is revealed
  // leaves it where the user is; the pointer decides when it goes.
  if (next == BookmarkBarPresentation::FloatingCollapsed &&
      presentation_ == BookmarkBarPresentation::FloatingRevealed && !fullScreen)
    next = BookmarkBarPresentation::FloatingRevealed;
  if (next != presentation_) {
    applyPresentation(next);
  } else if (bar_ && (next == BookmarkBarPresentation::Docked || next == BookmarkBarPresentation::Hidden)) {
    bar_->setVisible(next == BookmarkBarPresentation::Docked);
  }
}

void BookmarkBarController::setFloatingOptions(const FloatingBookmarkBarOptions &options) {
  options_ = options;
  if (revealTimer_->isActive()) revealTimer_->start(qMax(0, options_.revealDelayMs));
  if (hideTimer_->isActive()) hideTimer_->start(options_.hideDelayMs);
}

void BookmarkBarController::applyPresentation(BookmarkBarPresentation next) {
  if (!bar_) return;
  revealTimer_->stop();
  if (next != BookmarkBarPresentation::FloatingRevealed) hideTimer_->stop();
  const BookmarkBarPresentation previous = presentation_;
  presentation_ = next;
  switch (next) {
    case BookmarkBarPresentation::Hidden:
    case BookmarkBarPresentation::Docked:
      stopSlide();
      if (!docked_) dock();
      bar_->setVisible(next == BookmarkBarPresentation::Docked);
      refreshApplicationFilter();
      break;
    case BookmarkBarPresentation::FloatingCollapsed:
      setApplicationFilter(true);
      if (docked_) undock();  // hidden by the move
      else if (surface()->isVisible()) slideTo(floatingRect(false), true);
      else surface()->hide();
      break;
    case BookmarkBarPresentation::FloatingRevealed:
      setApplicationFilter(true);
      if (docked_) undock();
      ensureStacksAbovePage();
      if (!surface()->isVisible()) {
        surface()->setGeometry(floatingRect(false));
        surface()->show();
      }
      surface()->raise();
      slideTo(floatingRect(true), false);
      break;
  }
  if (next != previous) emit presentationChanged(next);
}

void BookmarkBarController::dock() {
  if (!bar_ || docked_) return;
  if (floatHost_) floatHost_->hide();
  bar_->hide();
  setFloatingStyle(false);
  if (dockParent_ && bar_->parentWidget() != dockParent_) bar_->setParent(dockParent_);
  if (dockLayout_) {
    const int after = dockAfter_ ? dockLayout_->indexOf(dockAfter_) : -1;
    dockLayout_->insertWidget(after >= 0 ? after + 1 : dockLayout_->count(), bar_);
  }
  docked_ = true;
}

void BookmarkBarController::undock() {
  if (!bar_ || !docked_) return;
  if (dockLayout_) dockLayout_->removeWidget(bar_);
  bar_->hide();
  if (nativeHost_) {
    // Never a direct child of the window: a QToolBar whose parent is a
    // QMainWindow is looked up in its toolbar areas (it was never added
    // there). A plain container holds it instead, as the window's other
    // overlays are plain widgets.
    if (!floatHost_) {
      floatHost_ = new QWidget(nativeHost_);
      floatHost_->setObjectName(QStringLiteral("bookmarkBarFloatHost"));
      floatHost_->setAttribute(Qt::WA_ShowWithoutActivating);
      auto *layout = new QVBoxLayout(floatHost_);
      layout->setContentsMargins(0, 0, 0, 0);
      layout->setSpacing(0);
      floatHost_->hide();
    }
    bar_->setParent(floatHost_);
    floatHost_->layout()->addWidget(bar_);
    bar_->show();  // shown inside the (hidden) container
  } else if (overlayParent_ && bar_->parentWidget() != overlayParent_) {
    bar_->setParent(overlayParent_);
  }
  docked_ = false;  // surface() is the container from here
  setFloatingStyle(true);
  surface()->setGeometry(floatingRect(false));
}

void BookmarkBarController::setFloatingStyle(bool floating) {
  if (!bar_) return;
  // The window stylesheet styles #bookmark-bar[floatingCard="true"] as a card in
  // the current theme (setupStyle runs again on every theme change).
  bar_->setProperty("floatingCard", floating);
  bar_->style()->unpolish(bar_);
  bar_->style()->polish(bar_);
  if (!floating) {
    bar_->setGraphicsEffect(nullptr);
    if (!bar_->mask().isEmpty()) bar_->clearMask();
    if (floatHost_ && !floatHost_->mask().isEmpty()) floatHost_->clearMask();
  }
  bar_->update();
}

// A Gecko page is an embedded native window, and with it the overlay parent:
// an alien bar would be painted under the page. A native bar stacks above it,
// but cannot be translucent: no shadow, and the rounded corners need a shape.
void BookmarkBarController::ensureStacksAbovePage() {
  if (!bar_ || !overlayParent_) return;
  QWidget *target = surface();
  const bool nativePage = nativeHost_ || overlayParent_->internalWinId();
  if (nativePage && !target->internalWinId()) {
    bar_->setGraphicsEffect(nullptr);
    target->winId();
  }
  if (!target->internalWinId() && !bar_->graphicsEffect()) {
    auto *shadow = new QGraphicsDropShadowEffect(bar_);
    shadow->setBlurRadius(18);
    shadow->setOffset(0, 3);
    shadow->setColor(QColor(0, 0, 0, 70));
    bar_->setGraphicsEffect(shadow);
  }
  updateShape();
}

void BookmarkBarController::updateShape() {
  if (!bar_) return;
  QWidget *target = surface();
  if (!docked_ && target->internalWinId()) {
    QPainterPath path;
    path.addRoundedRect(QRectF(target->rect()), kCornerRadius, kCornerRadius);
    target->setMask(QRegion(path.toFillPolygon().toPolygon()));
  } else if (!target->mask().isEmpty()) {
    target->clearMask();
  }
}

QRect BookmarkBarController::floatingRect(bool shown) const {
  QWidget *parent = floatParent();
  if (!bar_ || !parent) return {};
  QRect page = overlayParent_ ? QRect(overlayParent_->mapTo(parent, QPoint(0, 0)), overlayParent_->size()) : parent->rect();
  if (pageArea_ && pageArea_->isVisible() && parent->isAncestorOf(pageArea_))
    page = QRect(pageArea_->mapTo(parent, QPoint(0, 0)), pageArea_->size());
  // The stylesheet fixes the bar's height (min = max); its size hint may be
  // taller and would never be reached.
  const int height = qBound(bar_->minimumHeight(), bar_->sizeHint().height(), qMax(bar_->minimumHeight(), bar_->maximumHeight()));
  const int width = qMax(1, page.width() - kInsetPx * 2);
  const QRect visible(page.left() + kInsetPx, page.top() + kTopGapPx, width, height);
  // Hosted natively it appears in place (no slide), never above its place.
  return shown || nativeHost_ ? visible : visible.translated(0, -(height + kTopGapPx + 2));
}

QRect BookmarkBarController::revealBand() const {
  if (!overlayParent_) return {};
  const QWidget *page = pageArea_ && pageArea_->isVisible() ? pageArea_.data() : overlayParent_.data();
  const QRect pageRect(page->mapToGlobal(QPoint(0, 0)), page->size());
  int top = pageRect.top();
  if (dockAfter_ && dockAfter_->isVisible())
    top = dockAfter_->mapToGlobal(QPoint(0, dockAfter_->height())).y() - kRevealNavEdgePx;
  return QRect(QPoint(pageRect.left(), top), QPoint(pageRect.right(), pageRect.top() + kRevealPageEdgePx - 1));
}

bool BookmarkBarController::pointerInBand(const QPoint &globalPos) const {
  return revealBand().contains(globalPos);
}

bool BookmarkBarController::pointerHeld(const QPoint &globalPos, int slack) const {
  if (!overlayParent_) return false;
  // Where the bar is shown, not where a slide currently has it, plus the band
  // that revealed it: moving between the two never hides it.
  const QRect shown = floatingRect(true);
  const QRect global(floatParent()->mapToGlobal(shown.topLeft()), shown.size());
  return global.adjusted(-slack, -slack, slack, slack).contains(globalPos) || pointerInBand(globalPos);
}

bool BookmarkBarController::focusInBar() const {
  QWidget *focus = QApplication::focusWidget();
  return bar_ && focus && (focus == bar_ || bar_->isAncestorOf(focus));
}

// A menu (folder, context, overflow) or a pressed button: the user is still
// working with the bar, it must not slide away under them.
bool BookmarkBarController::transientBusy() const {
  return QApplication::activePopupWidget() != nullptr || QApplication::mouseButtons() != Qt::NoButton;
}

bool BookmarkBarController::belongsToWindow(QObject *object) const {
  auto *widget = qobject_cast<QWidget *>(object);
  return widget && overlayParent_ && widget->window() == overlayParent_->window();
}

void BookmarkBarController::reveal() {
  if (!isFloating() || fullScreen_) return;
  if (presentation_ != BookmarkBarPresentation::FloatingRevealed)
    applyPresentation(BookmarkBarPresentation::FloatingRevealed);
}

void BookmarkBarController::collapse() {
  if (presentation_ == BookmarkBarPresentation::FloatingRevealed)
    applyPresentation(BookmarkBarPresentation::FloatingCollapsed);
}

void BookmarkBarController::scheduleHide() {
  if (presentation_ == BookmarkBarPresentation::FloatingRevealed && !hideTimer_->isActive())
    hideTimer_->start(options_.hideDelayMs);
}

void BookmarkBarController::onRevealTimeout() {
  if (presentation_ != BookmarkBarPresentation::FloatingCollapsed || fullScreen_) return;
  // The pointer may have left without Qt seeing it (over a native page).
  if (QApplication::mouseButtons() == Qt::NoButton && pointerInBand(QCursor::pos())) reveal();
}

void BookmarkBarController::onHideTimeout() {
  if (presentation_ != BookmarkBarPresentation::FloatingRevealed) return;
  // Keyboard focus and a shortcut drag hold it; their end schedules a hide.
  if (dragging_ || focusInBar()) return;
  if (transientBusy()) {
    hideTimer_->start(options_.hideDelayMs);
    return;
  }
  // Still on the bar or in the band: a later move or leave schedules again.
  if (pointerHeld(QCursor::pos(), 0)) return;
  collapse();
}

void BookmarkBarController::updateForPointer(const QPoint &globalPos) {
  if (presentation_ == BookmarkBarPresentation::FloatingCollapsed) {
    if (fullScreen_ || !pointerInBand(globalPos)) {
      revealTimer_->stop();
      return;
    }
    // A text selection or a tab drag passing through the band is not a reveal.
    if (QApplication::mouseButtons() != Qt::NoButton) return;
    if (options_.revealDelayMs <= 0) reveal();
    else if (!revealTimer_->isActive()) revealTimer_->start(options_.revealDelayMs);
    return;
  }
  if (presentation_ != BookmarkBarPresentation::FloatingRevealed) return;
  if (pointerHeld(globalPos, kHoldSlackPx)) {
    hideTimer_->stop();
    return;
  }
  scheduleHide();
}

void BookmarkBarController::setDragActive(bool active) {
  if (dragging_ == active) return;
  dragging_ = active;
  if (active) {
    hideTimer_->stop();
  } else if (presentation_ == BookmarkBarPresentation::FloatingRevealed && !pointerHeld(QCursor::pos(), 0)) {
    scheduleHide();
  }
}

void BookmarkBarController::slideTo(const QRect &target, bool hideAtEnd) {
  stopSlide();
  if (!bar_) return;
  QWidget *moving = surface();
  if (!options_.animated || reducedMotionRequested() || !moving->isVisible() || nativeHost_) {
    moving->setGeometry(target);
    if (hideAtEnd) moving->hide();
    return;
  }
  // The bar alone moves; the page is never relaid out or repainted by it.
  auto *animation = new QPropertyAnimation(moving, "geometry", this);
  animation->setDuration(kSlideMs);
  animation->setEasingCurve(hideAtEnd ? QEasingCurve::InCubic : QEasingCurve::OutCubic);
  animation->setStartValue(moving->geometry());
  animation->setEndValue(target);
  if (hideAtEnd) {
    connect(animation, &QPropertyAnimation::finished, this, [this] {
      if (presentation_ == BookmarkBarPresentation::FloatingCollapsed && bar_) surface()->hide();
    });
  }
  slide_ = animation;
  animation->start(QAbstractAnimation::DeleteWhenStopped);
}

void BookmarkBarController::stopSlide() {
  if (slide_) slide_->stop();  // DeleteWhenStopped
  slide_.clear();
}

void BookmarkBarController::setApplicationFilter(bool installed) {
  if (installed == filterInstalled_ || !qApp) return;
  // Only the floating mode watches the pointer; the other modes cost nothing.
  if (installed) qApp->installEventFilter(this);
  else qApp->removeEventFilter(this);
  filterInstalled_ = installed;
}

bool BookmarkBarController::eventFilter(QObject *watched, QEvent *event) {
  if (!bar_) return QObject::eventFilter(watched, event);
  if (keyboardSession_) {
    if (event->type() == QEvent::KeyPress && watched->isWidgetType() &&
        (watched == bar_ || bar_->isAncestorOf(static_cast<QWidget *>(watched))) &&
        handleKeyboardKey(static_cast<QWidget *>(watched), static_cast<QKeyEvent *>(event)))
      return true;
    // Focus left the bar for good (not into one of its menus): done.
    if (event->type() == QEvent::FocusOut && watched->isWidgetType() &&
        bar_->isAncestorOf(static_cast<QWidget *>(watched)) &&
        static_cast<QFocusEvent *>(event)->reason() != Qt::PopupFocusReason && !focusInBar() &&
        !QApplication::activePopupWidget()) {
      QTimer::singleShot(0, this, [this] {
        if (keyboardSession_ && !focusInBar() && !QApplication::activePopupWidget()) endKeyboardSession(false);
      });
    }
  }
  if (docked_) return QObject::eventFilter(watched, event);
  // Every application event passes here while floating: keep it cheap.
  const auto onBar = [this, watched] {
    return watched == bar_ || (watched->isWidgetType() && bar_->isAncestorOf(static_cast<QWidget *>(watched)));
  };
  switch (event->type()) {
    case QEvent::MouseMove:
      if (belongsToWindow(watched))
        updateForPointer(static_cast<QMouseEvent *>(event)->globalPosition().toPoint());
      break;
    case QEvent::Enter:
      if (onBar()) hideTimer_->stop();
      break;
    case QEvent::Leave:
      // A native bar reports leaving even onto a page that hides moves from
      // Qt; so does the window when the pointer leaves it.
      if ((watched == bar_ || (floatHost_ && watched == floatHost_) || (overlayParent_ && watched == overlayParent_->window())) &&
          !pointerHeld(QCursor::pos(), 0))
        scheduleHide();
      break;
    case QEvent::DragEnter:
    case QEvent::DragMove:
      if (onBar()) hideTimer_->stop();
      break;
    case QEvent::FocusIn:
      // Keyboard navigation into the collapsed bar reveals it.
      if (onBar()) {
        hideTimer_->stop();
        reveal();
      }
      break;
    case QEvent::FocusOut:
      if (onBar() && !focusInBar() && !pointerHeld(QCursor::pos(), 0)) scheduleHide();
      break;
    case QEvent::Resize:
      if (watched == bar_ || (floatHost_ && watched == floatHost_)) {
        updateShape();
      } else if ((watched == overlayParent_ || watched == pageArea_ || (nativeHost_ && watched == nativeHost_)) && !slide_) {
        surface()->setGeometry(floatingRect(presentation_ == BookmarkBarPresentation::FloatingRevealed));
      }
      break;
    default:
      break;
  }
  return QObject::eventFilter(watched, event);
}

QList<QWidget *> BookmarkBarController::keyboardTargets() const {
  QList<QWidget *> targets;
  if (!bar_) return targets;
  for (QToolButton *button : bar_->findChildren<QToolButton *>()) {
    if (!button->isVisibleTo(bar_) || button->focusPolicy() == Qt::NoFocus || !button->isEnabled()) continue;
    if (button->objectName() == QLatin1String("bookmarkRemoveButton")) continue;
    targets.append(button);
  }
  // Left to right as shown; the chrome is always left-to-right.
  std::stable_sort(targets.begin(), targets.end(), [this](QWidget *a, QWidget *b) {
    return a->mapTo(bar_.data(), QPoint(0, 0)).x() < b->mapTo(bar_.data(), QPoint(0, 0)).x();
  });
  return targets;
}

QWidget *BookmarkBarController::surface() const {
  return nativeHost_ && floatHost_ && !docked_ ? floatHost_.data() : bar_.data();
}

QWidget *BookmarkBarController::floatParent() const {
  return nativeHost_ ? nativeHost_.data() : overlayParent_.data();
}

void BookmarkBarController::setNativeOverlayHost(QWidget *host) {
  if (nativeHost_ == host) return;
  const BookmarkBarPresentation current = presentation_;
  // Re-place under the new parent: dock, then float again if floating.
  if (!docked_) {
    stopSlide();
    dock();
  }
  if (floatHost_) floatHost_->deleteLater();  // empty: dock() took the bar back
  floatHost_ = nullptr;
  nativeHost_ = host;
  if (current == BookmarkBarPresentation::FloatingCollapsed || current == BookmarkBarPresentation::FloatingRevealed) {
    presentation_ = BookmarkBarPresentation::Docked;
    applyPresentation(current);
  }
}

bool BookmarkBarController::focusFromKeyboard() {
  if (!bar_ || presentation_ == BookmarkBarPresentation::Hidden) return false;
  if (presentation_ == BookmarkBarPresentation::FloatingCollapsed) {
    if (fullScreen_) return false;
    applyPresentation(BookmarkBarPresentation::FloatingRevealed);
  }
  const QList<QWidget *> targets = keyboardTargets();
  if (targets.isEmpty()) return false;
  QWidget *current = QApplication::focusWidget();
  if (!current || !(current == bar_ || bar_->isAncestorOf(current))) returnFocus_ = current;
  keyboardSession_ = true;
  refreshApplicationFilter();
  hideTimer_->stop();
  targets.first()->setFocus(Qt::ShortcutFocusReason);
  return true;
}

void BookmarkBarController::endKeyboardSession(bool restoreFocus) {
  if (!keyboardSession_) return;
  keyboardSession_ = false;
  QPointer<QWidget> target = returnFocus_;
  returnFocus_.clear();
  if (restoreFocus) {
    if (target && target->isVisible() && target->window() == bar_->window()) target->setFocus(Qt::OtherFocusReason);
    else if (QWidget *focus = QApplication::focusWidget(); focus && bar_->isAncestorOf(focus)) focus->clearFocus();
  }
  refreshApplicationFilter();
  // A floating bar goes once the pointer is not on it.
  if (presentation_ == BookmarkBarPresentation::FloatingRevealed && !focusInBar() && !pointerHeld(QCursor::pos(), 0))
    scheduleHide();
}

bool BookmarkBarController::handleKeyboardKey(QWidget *target, QKeyEvent *event) {
  if (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return false;
  const QList<QWidget *> targets = keyboardTargets();
  const int index = targets.indexOf(target);
  const auto move = [&](int to) {
    if (targets.isEmpty()) return;
    targets.at((to % targets.size() + targets.size()) % targets.size())->setFocus(Qt::TabFocusReason);
  };
  switch (event->key()) {
    case Qt::Key_Escape:
      endKeyboardSession(true);
      return true;
    case Qt::Key_Left:
      move(index < 0 ? 0 : index - 1);
      return true;
    case Qt::Key_Right:
      move(index < 0 ? 0 : index + 1);
      return true;
    case Qt::Key_Home:
      move(0);
      return true;
    case Qt::Key_End:
      move(int(targets.size()) - 1);
      return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
    case Qt::Key_Down: {
      auto *button = qobject_cast<QToolButton *>(target);
      if (!button) return false;
      if (button->menu() || button->popupMode() == QToolButton::InstantPopup) {
        button->showMenu();
        return true;
      }
      if (event->key() == Qt::Key_Down) return false;
      button->click();
      return true;
    }
    default:
      return false;
  }
}

void BookmarkBarController::refreshApplicationFilter() {
  setApplicationFilter(isFloating() || keyboardSession_);
}

}  // namespace dalinira::layout
