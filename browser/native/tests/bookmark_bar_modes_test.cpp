// Bookmarks bar visibility (BookmarkBarController): the four modes, the
// preference's default and migration, docking under the navigation bar, and
// the floating auto-hide bar (reveal band, delays, holds for menus, drags and
// keyboard focus, fullscreen, side layouts, resize, reduced motion, no
// polling). Offscreen, no web engine: this is the window layer shared by
// every engine.
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout.h"

#include <QApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QGraphicsEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPropertyAnimation>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <cassert>
#include <iostream>

using namespace dalinira::layout;

namespace {

const QString kModeKey = QStringLiteral("browser/bookmarkBarVisibility");

void wait(int ms) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

// A browser window's column: [navigation bar] [bookmarks bar] [body], the
// body being [optional side panel] [page stack], as BrowserWindow builds it.
struct Window {
  QWidget window;
  QVBoxLayout *root = nullptr;
  QWidget *nav = nullptr;
  QToolBar *bar = nullptr;
  QToolButton *folder = nullptr;
  QWidget *body = nullptr;
  QWidget *sidePanel = nullptr;
  QStackedWidget *pages = nullptr;
  QLineEdit *pageInput = nullptr;
  BookmarkBarController *controller = nullptr;

  explicit Window(bool withSidePanel = false) {
    root = new QVBoxLayout(&window);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    nav = new QWidget(&window);
    nav->setFixedHeight(46);
    root->addWidget(nav);
    bar = new QToolBar(&window);
    bar->setObjectName(QStringLiteral("bookmark-bar"));
    bar->setFixedHeight(34);
    folder = new QToolButton(bar);
    folder->setText(QStringLiteral("Folder"));
    folder->setFocusPolicy(Qt::StrongFocus);
    bar->addWidget(folder);
    root->addWidget(bar);
    body = new QWidget(&window);
    auto *bodyLayout = new QHBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    if (withSidePanel) {
      sidePanel = new QWidget(body);
      sidePanel->setFixedWidth(200);
      bodyLayout->addWidget(sidePanel);
    }
    pages = new QStackedWidget(body);
    pageInput = new QLineEdit(pages);
    pages->addWidget(pageInput);
    bodyLayout->addWidget(pages, 1);
    root->addWidget(body, 1);
    bar->setVisible(false);  // as BrowserWindow, before the first evaluation
    controller = new BookmarkBarController(bar, root, nav, body, pages, &window);
    FloatingBookmarkBarOptions instant;
    instant.revealDelayMs = 0;
    instant.hideDelayMs = 150;
    instant.animated = false;
    controller->setFloatingOptions(instant);
    window.resize(1000, 700);
    window.move(0, 0);
    window.show();
    window.activateWindow();
    wait(50);
  }

  BookmarkBarPresentation state() const { return controller->presentation(); }
  bool inLayout() const { return root->indexOf(bar) == 1; }
  // Global points: in the reveal band, on the revealed bar, deep in the page.
  QPoint band() const { return controller->revealBand().center(); }
  QPoint onBar() const {
    const QRect shown = controller->floatingRect(true);
    return body->mapToGlobal(shown.center());
  }
  QPoint deep() const { return pages->mapToGlobal(QPoint(pages->width() / 2, pages->height() - 40)); }
  void point(const QPoint &global) {
    QCursor::setPos(global);
    controller->updateForPointer(global);
  }
  bool timersIdle() const {
    for (QTimer *timer : controller->findChildren<QTimer *>())
      if (timer->isActive()) return false;
    return true;
  }
};

void preferenceAndMigration() {
  QSettings().remove(kModeKey);
  QSettings().remove(QStringLiteral("browser/layout"));
  // No stored value: New Tab only, never "always", and reading writes nothing.
  assert(currentBookmarkBarMode() == BookmarkBarMode::NewTabOnly);
  assert(!QSettings().contains(kModeKey));
  for (auto layout : {BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft,
                      BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::FloatingSidebar}) {
    setPersistedLayoutMode(layout);
    assert(currentBookmarkBarMode() == (layout == BrowserLayoutMode::Classic ? BookmarkBarMode::NewTabOnly : BookmarkBarMode::Never));
    assert(!hasExplicitBookmarkBarMode() && !QSettings().contains(kModeKey));
    for (auto mode : {BookmarkBarMode::AlwaysShow, BookmarkBarMode::NewTabOnly, BookmarkBarMode::AutoHideFloating, BookmarkBarMode::Never}) {
      setPersistedBookmarkBarMode(mode);
      assert(hasExplicitBookmarkBarMode());
      for (auto other : {BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft, BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::FloatingSidebar})
        assert(currentBookmarkBarMode(other) == mode);
    }
    QSettings().remove(kModeKey);
  }
  QSettings().remove(QStringLiteral("browser/layout"));
  // The tokens the preference has always stored keep their meaning.
  assert(bookmarkBarModeFromString(QStringLiteral("new_tab")) == BookmarkBarMode::NewTabOnly);
  assert(bookmarkBarModeFromString(QStringLiteral("always")) == BookmarkBarMode::AlwaysShow);
  assert(bookmarkBarModeFromString(QStringLiteral("never")) == BookmarkBarMode::Never);
  assert(bookmarkBarModeFromString(QStringLiteral("floating")) == BookmarkBarMode::AutoHideFloating);
  assert(bookmarkBarModeFromString(QStringLiteral(" Always ")) == BookmarkBarMode::AlwaysShow);
  // Unknown values (a newer version, a hand edit) are the default.
  assert(bookmarkBarModeFromString(QStringLiteral("bogus")) == BookmarkBarMode::NewTabOnly);
  assert(bookmarkBarModeFromString(QString()) == BookmarkBarMode::NewTabOnly);
  for (BookmarkBarMode mode : {BookmarkBarMode::AlwaysShow, BookmarkBarMode::NewTabOnly,
                               BookmarkBarMode::AutoHideFloating, BookmarkBarMode::Never}) {
    setPersistedBookmarkBarMode(mode);
    assert(currentBookmarkBarMode() == mode);
    assert(bookmarkBarModeFromString(bookmarkBarModeToString(mode)) == mode);
  }
  setPersistedBookmarkBarMode(BookmarkBarMode::NewTabOnly);
  assert(QSettings().value(kModeKey).toString() == QStringLiteral("new_tab"));

  // Floating options: defaults, persistence and clamping of stored values.
  QSettings settings;
  settings.remove(QStringLiteral("browser/bookmarkBarRevealDelayMs"));
  settings.remove(QStringLiteral("browser/bookmarkBarHideDelayMs"));
  settings.remove(QStringLiteral("browser/bookmarkBarFloatingAnimation"));
  settings.sync();
  FloatingBookmarkBarOptions options = currentFloatingBookmarkBarOptions();
  assert(options.revealDelayMs == FloatingBookmarkBarOptions::kDefaultRevealDelayMs);
  assert(options.hideDelayMs == FloatingBookmarkBarOptions::kDefaultHideDelayMs);
  assert(options.animated);
  settings.setValue(QStringLiteral("browser/bookmarkBarRevealDelayMs"), -50);
  settings.setValue(QStringLiteral("browser/bookmarkBarHideDelayMs"), 999999);
  settings.sync();
  options = currentFloatingBookmarkBarOptions();
  assert(options.revealDelayMs == 0);
  assert(options.hideDelayMs == FloatingBookmarkBarOptions::kMaxHideDelayMs);
  options.revealDelayMs = 300;
  options.hideDelayMs = 700;
  options.animated = false;
  setPersistedFloatingBookmarkBarOptions(options);
  const FloatingBookmarkBarOptions stored = currentFloatingBookmarkBarOptions();
  assert(stored.revealDelayMs == 300 && stored.hideDelayMs == 700 && !stored.animated);
  settings.remove(QStringLiteral("browser/bookmarkBarRevealDelayMs"));
  settings.remove(QStringLiteral("browser/bookmarkBarHideDelayMs"));
  settings.remove(QStringLiteral("browser/bookmarkBarFloatingAnimation"));
  settings.sync();
  std::cout << "preference: default new_tab, stored tokens kept, unknown -> default, options clamped: ok\n";
}

void resolution() {
  using P = BookmarkBarPresentation;
  using M = BookmarkBarMode;
  assert(resolveBookmarkBarPresentation(M::NewTabOnly, true, false) == P::Docked);
  assert(resolveBookmarkBarPresentation(M::NewTabOnly, false, false) == P::Hidden);
  assert(resolveBookmarkBarPresentation(M::NewTabOnly, true, true) == P::Hidden);
  assert(resolveBookmarkBarPresentation(M::AlwaysShow, true, false) == P::Docked);
  assert(resolveBookmarkBarPresentation(M::AlwaysShow, false, false) == P::Docked);
  assert(resolveBookmarkBarPresentation(M::AlwaysShow, false, true) == P::Hidden);
  assert(resolveBookmarkBarPresentation(M::Never, true, false) == P::Hidden);
  assert(resolveBookmarkBarPresentation(M::Never, false, false) == P::Hidden);
  assert(resolveBookmarkBarPresentation(M::AutoHideFloating, true, false) == P::FloatingCollapsed);
  assert(resolveBookmarkBarPresentation(M::AutoHideFloating, false, false) == P::FloatingCollapsed);
  assert(resolveBookmarkBarPresentation(M::AutoHideFloating, false, true) == P::FloatingCollapsed);
  std::cout << "resolution: four modes x New Tab/website x fullscreen: ok\n";
}

void standardModes() {
  Window w;
  // Default mode: the existing New Tab only behavior.
  w.controller->update(BookmarkBarMode::NewTabOnly, true, false);
  assert(w.state() == BookmarkBarPresentation::Docked && !w.bar->isHidden() && w.inLayout());
  const QRect pageWithBar = w.pages->geometry();
  w.controller->update(BookmarkBarMode::NewTabOnly, false, false);
  assert(w.state() == BookmarkBarPresentation::Hidden && w.bar->isHidden() && w.inLayout());
  w.controller->update(BookmarkBarMode::NewTabOnly, true, false);
  assert(!w.bar->isHidden());
  // Repeated evaluation (every tab switch, every navigation) changes nothing.
  for (int i = 0; i < 5; ++i) w.controller->update(BookmarkBarMode::NewTabOnly, true, false);
  wait(20);
  assert(!w.bar->isHidden() && w.pages->geometry() == pageWithBar);
  // The standard modes cost nothing: no application filter, no timer.
  assert(!w.controller->hasApplicationFilter() && w.timersIdle());

  w.controller->update(BookmarkBarMode::AlwaysShow, false, false);
  assert(w.state() == BookmarkBarPresentation::Docked && !w.bar->isHidden() && w.inLayout());
  w.controller->update(BookmarkBarMode::AlwaysShow, false, true);
  assert(w.state() == BookmarkBarPresentation::Hidden && w.bar->isHidden());
  w.controller->update(BookmarkBarMode::AlwaysShow, false, false);
  assert(!w.bar->isHidden());

  w.controller->update(BookmarkBarMode::Never, true, false);
  assert(w.state() == BookmarkBarPresentation::Hidden && w.bar->isHidden());
  w.controller->update(BookmarkBarMode::Never, false, false);
  assert(w.bar->isHidden());
  // The bar's contents are never touched by a mode switch.
  assert(w.bar->actions().size() == 1 && w.folder->parentWidget() == w.bar);
  assert(!w.controller->hasApplicationFilter());
  std::cout << "standard modes: always / new tab only / never, docked under the navigation bar: ok\n";
}

void floatingRevealAndHide() {
  Window w;
  w.controller->update(BookmarkBarMode::NewTabOnly, true, false);
  w.controller->update(BookmarkBarMode::AutoHideFloating, true, false);
  wait(30);
  // Out of the layout: the page gets the bar's row, once, at the mode switch.
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  assert(!w.inLayout() && w.bar->parentWidget() == w.body && w.bar->isHidden());
  assert(w.bar->property("floatingCard").toBool());
  assert(w.controller->hasApplicationFilter());
  const QRect page = w.pages->geometry();
  const QSize bodySize = w.body->size();

  // Ordinary page movement never reveals it.
  w.point(w.deep());
  w.point(w.pages->mapToGlobal(QPoint(300, 40)));
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  assert(w.timersIdle());

  // The band (navigation bar's lower edge and the top of the page) does.
  w.pageInput->setFocus();
  wait(20);
  QWidget *focused = QApplication::focusWidget();
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  assert(w.bar->isVisible());
  assert(w.bar->geometry() == w.controller->floatingRect(true));
  // An overlay: the page is not resized or moved, focus stays on it.
  wait(30);
  assert(w.pages->geometry() == page && w.body->size() == bodySize);
  assert(QApplication::focusWidget() == focused);
  // Inset card over the page, below the navigation bar.
  const QRect shown = w.controller->floatingRect(true);
  assert(shown.left() == BookmarkBarController::kInsetPx);
  assert(shown.width() == w.pages->width() - 2 * BookmarkBarController::kInsetPx);
  assert(shown.top() >= 0 && shown.height() == 34);
  // The band reaches into the navigation bar (Qt sees it on every engine).
  assert(w.controller->revealBand().top() < w.body->mapToGlobal(QPoint(0, 0)).y());

  // Pointer resting on the bar, or between band and bar: stays.
  w.point(w.onBar());
  w.point(w.band());
  w.point(w.onBar());
  wait(250);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);

  // Leaving schedules the hide; coming back cancels it.
  w.point(w.deep());
  assert(w.controller->findChild<QTimer *>(QStringLiteral("bookmarkBarHideTimer"))->isActive());
  wait(60);
  w.point(w.onBar());
  assert(!w.controller->findChild<QTimer *>(QStringLiteral("bookmarkBarHideTimer"))->isActive());
  wait(250);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);

  // Leaving for good: hidden after the delay.
  w.point(w.deep());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  wait(250);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed && !w.bar->isVisible());
  assert(w.pages->geometry() == page);
  wait(20);
  assert(w.timersIdle());  // collapsed and idle: nothing runs (no polling)

  // A tab switch or navigation while revealed (a bookmark click) keeps it.
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  w.controller->update(BookmarkBarMode::AutoHideFloating, true, false);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);

  // Window resize: the revealed bar follows the page width.
  w.window.resize(760, 600);
  wait(50);
  assert(w.bar->geometry() == w.controller->floatingRect(true));
  assert(w.bar->width() == w.pages->width() - 2 * BookmarkBarController::kInsetPx);

  // Fullscreen: collapsed, and the band no longer reveals it.
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, true);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed && !w.bar->isVisible());
  w.point(w.band());
  wait(30);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);

  // Back to a standard mode: in its row again, plain style, no filter.
  w.controller->update(BookmarkBarMode::AlwaysShow, false, false);
  assert(w.state() == BookmarkBarPresentation::Docked && w.inLayout() && !w.bar->isHidden());
  assert(w.bar->parentWidget() == &w.window);
  assert(!w.bar->property("floatingCard").toBool());
  assert(!w.bar->graphicsEffect() && w.bar->mask().isEmpty());
  assert(!w.controller->hasApplicationFilter() && w.timersIdle());
  w.controller->update(BookmarkBarMode::NewTabOnly, false, false);
  assert(w.bar->isHidden() && w.inLayout());
  // And floating again: a clean repeatable switch.
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  assert(!w.inLayout() && w.state() == BookmarkBarPresentation::FloatingCollapsed);
  std::cout << "floating: band reveal, overlay without relayout, hide delay, cancel, resize, fullscreen: ok\n";
}

void revealDelay() {
  Window w;
  FloatingBookmarkBarOptions options = w.controller->floatingOptions();
  options.revealDelayMs = 150;
  w.controller->setFloatingOptions(options);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  // Passing through the band is not a reveal.
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  w.point(w.deep());
  wait(220);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  // Resting there is; the pointer is read again when the delay ends (a
  // native page may hide the moves that left the band).
  w.point(w.band());
  wait(220);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  // Pointer gone without a move Qt saw (Gecko page): the delay re-checks it.
  w.point(w.deep());
  wait(250);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  QCursor::setPos(w.band());
  w.controller->updateForPointer(w.band());
  QCursor::setPos(w.deep());  // left the band unseen
  wait(220);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  std::cout << "reveal delay: passing through ignored, resting reveals, unseen leave re-checked: ok\n";
}

void holds() {
  Window w;
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);

  // A folder or context menu open from the bar keeps it.
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  QMenu menu(w.folder);
  menu.addAction(QStringLiteral("bookmark"));
  menu.popup(w.folder->mapToGlobal(QPoint(0, w.folder->height())));
  wait(50);
  assert(QApplication::activePopupWidget() == &menu);
  w.point(w.deep());
  wait(400);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  menu.close();
  wait(400);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);

  // A shortcut drag keeps it until the drag ends.
  w.point(w.band());
  w.controller->setDragActive(true);
  w.point(w.deep());
  wait(400);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  w.controller->setDragActive(false);
  wait(300);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);

  // Keyboard focus inside the bar keeps it; leaving the bar hides it.
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  w.folder->setFocus(Qt::TabFocusReason);
  wait(30);
  const bool focusAvailable = QApplication::focusWidget() == w.folder;
  if (focusAvailable) {
    w.point(w.deep());
    wait(400);
    assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
    w.pageInput->setFocus(Qt::MouseFocusReason);
    wait(400);
    assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
    std::cout << "holds: menu, drag, keyboard focus: ok\n";
  } else {
    std::cout << "holds: menu, drag: ok; keyboard focus: NOT TESTED (window not active on this platform)\n";
  }
}

void sideLayout() {
  Window w(true);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  const QRect shown = w.controller->floatingRect(true);
  // Over the page only, never over the side tab panel.
  assert(shown.left() == 200 + BookmarkBarController::kInsetPx);
  assert(shown.right() < w.body->width());
  const QRect band = w.controller->revealBand();
  assert(band.left() == w.pages->mapToGlobal(QPoint(0, 0)).x());
  // The side panel's own area is not part of the band.
  w.point(w.sidePanel->mapToGlobal(QPoint(50, 2)));
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  assert(w.bar->geometry() == shown);
  std::cout << "vertical tabs: the floating bar and its band cover the page column only: ok\n";
}

void animationAndReducedMotion() {
  Window w;
  FloatingBookmarkBarOptions options = w.controller->floatingOptions();
  options.animated = true;
  w.controller->setFloatingOptions(options);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  // Animated: a short slide of the bar alone, ending at its place.
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  auto animations = w.controller->findChildren<QPropertyAnimation *>();
  assert(animations.size() == 1 && animations.first()->state() == QAbstractAnimation::Running);
  wait(BookmarkBarController::kSlideMs + 120);
  assert(w.controller->findChildren<QPropertyAnimation *>().isEmpty());
  assert(w.bar->geometry() == w.controller->floatingRect(true));
  w.point(w.deep());
  wait(150 + BookmarkBarController::kSlideMs + 150);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed && !w.bar->isVisible());

  // Reduced motion: placed at once, no animation object.
  QSettings settings;
  settings.setValue(QStringLiteral("ui/reduceMotion"), true);
  settings.sync();
  assert(reducedMotionRequested());
  w.point(w.band());
  assert(w.controller->findChildren<QPropertyAnimation *>().isEmpty());
  assert(w.bar->geometry() == w.controller->floatingRect(true));
  settings.remove(QStringLiteral("ui/reduceMotion"));
  settings.sync();
  assert(!reducedMotionRequested());
  std::cout << "animation: short slide; reduced motion: none: ok\n";
}

void sendKey(int key) {
  QWidget *target = QApplication::focusWidget();
  assert(target);
  QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
  QApplication::sendEvent(target, &press);
  QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
  QApplication::sendEvent(target, &release);
  QApplication::processEvents();
}

void keyboardAccess() {
  Window w;
  // A bar with three buttons: folder (menu), bookmark, and a remove button
  // that arrow keys skip, as on the real bar.
  auto *menu = new QMenu(w.folder);
  menu->addAction(QStringLiteral("inside"));
  w.folder->setMenu(menu);
  w.folder->setPopupMode(QToolButton::InstantPopup);
  auto *bookmark = new QToolButton(w.bar);
  bookmark->setText(QStringLiteral("Bookmark"));
  int clicks = 0;
  QObject::connect(bookmark, &QToolButton::clicked, [&clicks] { ++clicks; });
  w.bar->addWidget(bookmark);
  auto *remove = new QToolButton(w.bar);
  remove->setObjectName(QStringLiteral("bookmarkRemoveButton"));
  w.bar->addWidget(remove);
  w.pageInput->setFocus();
  wait(30);
  if (QApplication::focusWidget() != w.pageInput) {
    std::cout << "keyboard: NOT TESTED (window not active on this platform)\n";
    return;
  }

  // New Tab only on a website, always hidden: no bar, focus stays.
  w.controller->update(BookmarkBarMode::NewTabOnly, false, false);
  assert(!w.controller->focusFromKeyboard() && QApplication::focusWidget() == w.pageInput);
  w.controller->update(BookmarkBarMode::Never, true, false);
  assert(!w.controller->focusFromKeyboard() && QApplication::focusWidget() == w.pageInput);

  // Floating, collapsed: the shortcut reveals it and focuses the first button.
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  QCursor::setPos(w.deep());
  assert(w.controller->focusFromKeyboard());
  assert(w.controller->keyboardTargets().size() == 2);  // the remove button is skipped
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed && w.bar->isVisible());
  assert(QApplication::focusWidget() == w.folder && w.controller->keyboardSessionActive());
  // Focus holds it, the pointer being elsewhere.
  w.point(w.deep());
  wait(400);
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  sendKey(Qt::Key_Right);
  assert(QApplication::focusWidget() == bookmark);
  sendKey(Qt::Key_Right);  // wraps within the bar
  assert(QApplication::focusWidget() == w.folder);
  sendKey(Qt::Key_Left);
  assert(QApplication::focusWidget() == bookmark);
  sendKey(Qt::Key_Home);
  assert(QApplication::focusWidget() == w.folder);
  sendKey(Qt::Key_End);
  assert(QApplication::focusWidget() == bookmark);
  sendKey(Qt::Key_Return);
  assert(clicks == 1);
  // Enter on a folder opens its menu; focus comes back to the folder.
  sendKey(Qt::Key_Home);
  bool menuWasOpen = false;
  QTimer::singleShot(150, [&menuWasOpen, menu] {
    menuWasOpen = QApplication::activePopupWidget() == menu;
    menu->close();
  });
  sendKey(Qt::Key_Return);
  wait(50);
  assert(menuWasOpen);
  assert(w.controller->keyboardSessionActive());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed);
  // Escape gives focus back to the page; then the bar hides.
  sendKey(Qt::Key_Escape);
  assert(QApplication::focusWidget() == w.pageInput && !w.controller->keyboardSessionActive());
  wait(400);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed);

  // Docked (always shown): focus moves in and back; the filter exists only
  // during keyboard access.
  w.controller->update(BookmarkBarMode::AlwaysShow, false, false);
  assert(!w.controller->hasApplicationFilter());
  assert(w.controller->focusFromKeyboard() && QApplication::focusWidget() == w.folder);
  assert(w.controller->hasApplicationFilter());
  sendKey(Qt::Key_Right);
  assert(QApplication::focusWidget() == bookmark);
  // Leaving by clicking elsewhere (focus moves) ends it too.
  w.pageInput->setFocus(Qt::MouseFocusReason);
  wait(30);
  assert(!w.controller->keyboardSessionActive() && !w.controller->hasApplicationFilter());
  assert(w.state() == BookmarkBarPresentation::Docked);

  // Fullscreen: nothing to focus.
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, true);
  assert(!w.controller->focusFromKeyboard() && QApplication::focusWidget() == w.pageInput);
  std::cout << "keyboard: hidden modes refuse, reveal + focus, arrows/Home/End, Enter, folder menu, Escape restores, docked: ok\n";
}

void nativeOverlayHost() {
  // A Gecko page (a foreign native window): the floating bar is hosted by
  // the browser window itself, over the page column, appearing in place.
  Window w(true);
  FloatingBookmarkBarOptions options = w.controller->floatingOptions();
  options.animated = true;  // still no slide in the native host
  w.controller->setFloatingOptions(options);
  w.controller->setNativeOverlayHost(&w.window);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  // In a plain container (never a toolbar directly on a main window).
  QWidget *host = w.controller->surface();
  assert(host != w.bar && host->parentWidget() == &w.window && w.bar->parentWidget() == host && !w.inLayout());
  const QRect pageInWindow(w.pages->mapTo(&w.window, QPoint(0, 0)), w.pages->size());
  const QRect shown = w.controller->floatingRect(true);
  assert(shown.left() == pageInWindow.left() + BookmarkBarController::kInsetPx);
  assert(shown.top() == pageInWindow.top() + BookmarkBarController::kTopGapPx);
  assert(shown.width() == pageInWindow.width() - 2 * BookmarkBarController::kInsetPx);
  assert(w.controller->floatingRect(false) == shown);  // never above its place
  const QRect pageBefore = w.pages->geometry();
  w.point(w.band());
  assert(w.state() == BookmarkBarPresentation::FloatingRevealed && w.bar->isVisible());
  assert(w.controller->findChildren<QPropertyAnimation *>().isEmpty());
  assert(host->isVisible() && host->geometry() == shown && host->internalWinId() && w.bar->isVisible());
  assert(w.bar->geometry() == QRect(QPoint(0, 0), shown.size()));
  assert(w.pages->geometry() == pageBefore);
  w.point(w.deep());
  wait(300);
  assert(w.state() == BookmarkBarPresentation::FloatingCollapsed && !host->isVisible());
  // Back to a standard mode: in its row again.
  w.controller->update(BookmarkBarMode::AlwaysShow, false, false);
  assert(w.inLayout() && w.bar->parentWidget() == &w.window && !w.bar->isHidden() && !host->isVisible());
  // Setting the host while floating re-places the bar.
  w.controller->setNativeOverlayHost(nullptr);
  w.controller->update(BookmarkBarMode::AutoHideFloating, false, false);
  assert(w.bar->parentWidget() == w.body);
  w.controller->setNativeOverlayHost(&w.window);
  assert(w.controller->surface()->parentWidget() == &w.window && w.bar->parentWidget() == w.controller->surface());
  assert(w.controller->isFloating());
  std::cout << "native overlay host (Gecko): window child over the page column, in place, hides, re-docks: ok\n";
}

void multipleWindows() {
  // One preference, each window places its own bar from it.
  Window a;
  Window b;
  setPersistedBookmarkBarMode(BookmarkBarMode::AutoHideFloating);
  for (Window *w : {&a, &b}) w->controller->update(currentBookmarkBarMode(), false, false);
  assert(a.state() == BookmarkBarPresentation::FloatingCollapsed);
  assert(b.state() == BookmarkBarPresentation::FloatingCollapsed);
  // Revealing one window's bar leaves the other's alone.
  a.point(a.band());
  assert(a.state() == BookmarkBarPresentation::FloatingRevealed);
  assert(b.state() == BookmarkBarPresentation::FloatingCollapsed);
  setPersistedBookmarkBarMode(BookmarkBarMode::NewTabOnly);
  for (Window *w : {&a, &b}) w->controller->update(currentBookmarkBarMode(), true, false);
  assert(a.state() == BookmarkBarPresentation::Docked && b.state() == BookmarkBarPresentation::Docked);
  QSettings().remove(kModeKey);
  std::cout << "windows: one preference applied per window: ok\n";
}

}  // namespace

int main(int argc, char **argv) {
  QTemporaryDir config;
  qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
  qunsetenv("DALINIRA_REDUCED_MOTION");
  qunsetenv("DALINIRA_DISABLE_ANIMATIONS");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
  QApplication app(argc, argv);
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraTest"));
  QCoreApplication::setApplicationName(QStringLiteral("BookmarkBarModes"));
  preferenceAndMigration();
  resolution();
  standardModes();
  floatingRevealAndHide();
  revealDelay();
  holds();
  sideLayout();
  animationAndReducedMotion();
  keyboardAccess();
  nativeOverlayHost();
  multipleWindows();
  std::cout << "bookmarks bar modes: all checks passed\n";
  return 0;
}
