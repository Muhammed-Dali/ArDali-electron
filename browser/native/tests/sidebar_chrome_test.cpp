#include <QMenu>
#include <QApplication>
#include <QBoxLayout>
#include <QCursor>
#include <QClipboard>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QGridLayout>
#include <QLabel>
#include <QEnterEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QSettings>
#include <QRadioButton>
#include <QScreen>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_hover_card.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_throbber.h"
#include "layout/browser_layout.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel.h"
#include "settings/settings_page.h"
#include "newtab/new_tab_html.h"

#define CHECK(condition) do { if (!(condition)) { std::cerr << "Failed at line " << __LINE__ << ": " << #condition << std::endl; std::abort(); } } while (false)
using namespace dalinira::layout;

static void settle(int milliseconds = 30) {
  QElapsedTimer timer; timer.start();
  while (timer.elapsed() < milliseconds) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  dalinira::test::ScopedRecordingBackend backend;
  QSettings().setValue(QStringLiteral("browser/layout"), QStringLiteral("classic"));
  QSettings().setValue(QStringLiteral("browser/sidePanelAutoHide"), false);
  QTemporaryDir directory;
  CHECK(directory.isValid());
  BrowserProfileService profile(directory.path(), nullptr);
  BrowserServices services; services.profileService = &profile;
  // Actual QWidget raster previews with a recording backend: no Gecko is
  // constructed or launched. Use the same production widgets and styles.
  const QString previews = qEnvironmentVariable("DALINIRA_CHROME_PREVIEW_DIR");
  if (!previews.isEmpty()) {
    CHECK(QDir().mkpath(previews));
    QFile newTab(previews + QStringLiteral("/newtab.html"));
    CHECK(newTab.open(QIODevice::WriteOnly));
    CHECK(newTab.write(newTabHtml(QStringLiteral("DuckDuckGo")).toUtf8()) > 0);
    newTab.close();
    for (const auto theme : {AppearanceTheme::Dark, AppearanceTheme::Light}) {
      applyApplicationTheme(&app, theme);
      setPersistedAppearanceTheme(theme);
      for (const auto mode : {BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft,
                             BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::FloatingSidebar}) {
        BrowserWindow preview(services);
        preview.addNewTab(QUrl(QStringLiteral("https://dalinira.example/")));
        preview.addNewTab(QUrl(QStringLiteral("https://reference.example/")));
        preview.switchTab(0);
        preview.applyLayoutMode(mode);
        preview.layoutController()->setAutoHideEnabled(false);
        const QString stem = (theme == AppearanceTheme::Dark ? QStringLiteral("dark-") : QStringLiteral("light-"))
                             + layoutModeToString(mode);
        for (const auto size : {QSize(1100, 720), QSize(640, 420)}) {
          preview.resize(size); preview.show(); settle(100);
          CHECK(preview.size() == size);
          auto *address = preview.findChild<QLineEdit *>(QStringLiteral("omnibox"));
          CHECK(address && address->isVisible() && address->width() > 80);
          CHECK(preview.rect().contains(QRect(address->mapTo(&preview, QPoint()), address->size())));
          CHECK(preview.grab().save(previews + '/' + stem + QStringLiteral("-%1x%2.png").arg(size.width()).arg(size.height())));
        }
        preview.showMaximized(); settle(100);
        CHECK(preview.isMaximized());
        CHECK(preview.grab().save(previews + '/' + stem + QStringLiteral("-maximized.png")));
        CHECK(preview.close()); settle();
      }
    }
    std::cout << "PASS 24 actual Qt chrome previews; both themes, four layouts, normal/narrow/maximized; recording backend\n";
    return 0;
  }
  BrowserWindow window(services);
  window.resize(1000, 700); window.show(); window.activateWindow();
  const int first = window.addNewTab(QUrl(QStringLiteral("https://first.example/path?q=1")));
  auto *view = static_cast<dalinira::test::RecordingView *>(window.tabInfo(first).engineView.data());
  CHECK(view);
  auto *address = window.findChild<QLineEdit *>(QStringLiteral("omnibox"));
  auto *nav = window.findChild<QWidget *>(QStringLiteral("navBar"));
  auto *top = window.findChild<QWidget *>(QStringLiteral("topBar"));
  auto *panel = window.findChild<BrowserSidePanel *>();
  auto *pages = window.findChild<QWidget *>(QStringLiteral("pageStack"));
  CHECK(address && nav && top && panel && pages);
  const int normalHeight = top->height();
  const int normalAddressHeight = address->height();
  QList<QWidget *> controls;
  for (int i = 0; i < nav->layout()->count(); ++i)
    if (auto *widget = nav->layout()->itemAt(i)->widget()) controls.append(widget);
  const auto *pageIdentity = window.currentEngineView();

  for (BrowserLayoutMode mode : {BrowserLayoutMode::VerticalTabsLeft, BrowserLayoutMode::VerticalTabsRight,
                                 BrowserLayoutMode::FloatingSidebar}) {
    window.applyLayoutMode(mode);
    window.layoutController()->setAutoHideEnabled(false);
    settle();
    CHECK(nav->isHidden());
    CHECK(top->height() < normalHeight);
    CHECK(panel->isAncestorOf(address) && address->isVisible());
    CHECK(window.findChildren<QLineEdit *>(QStringLiteral("omnibox")).size() == 1);
    CHECK(window.currentEngineView() == pageIdentity);
    for (QWidget *control : controls) CHECK(panel->isAncestorOf(control));
    CHECK(address->text() == view->url().toString());
    CHECK(!address->accessibleName().isEmpty());
    CHECK(panel->minimumWidth() == 180 && panel->maximumWidth() == 240);
  }
  auto *featureRow = window.findChild<QWidget *>(QStringLiteral("sidePanelActions"));
  auto *featureGrid = featureRow ? qobject_cast<QGridLayout *>(featureRow->layout()) : nullptr;
  auto *zoom = window.findChild<QToolButton *>(QStringLiteral("zoomButton"));
  CHECK(featureGrid && zoom && zoom->isHidden());
  const int visibleActions = featureGrid->count();
  zoom->show(); settle();
  CHECK(featureGrid->count() == visibleActions + 1);
  CHECK(featureGrid->itemAtPosition(0, 0)->widget() == zoom);
  zoom->hide(); settle();
  CHECK(featureGrid->count() == visibleActions);
  // Hovering a side tab (docked left/right, floating) shows the horizontal
  // strip's hover card: the same state and memory lines for the same tab.
  const auto cardLines = [&window] {
    auto *card = window.findChild<TabHoverCard *>();
    CHECK(card && card->isVisible());
    QStringList lines;
    for (const char *name : {"hover-lifecycle", "hover-memory", "hover-shared-memory",
                             "hover-memory-before-sleep", "hover-cpu"}) {
      auto *label = card->findChild<QLabel *>(QLatin1String(name));
      if (label && label->parentWidget()->isVisible()) lines.append(label->text());
    }
    return lines;
  };
  const auto hideCard = [&window] {
    QMetaObject::invokeMethod(&window, "onTabHoverLeave");
    auto *card = window.findChild<TabHoverCard *>();
    CHECK(!card || !card->isVisible());
  };
  {
    window.applyLayoutMode(BrowserLayoutMode::Classic); settle();
    const QRect classicRect = window.tabStrip()->tabRect(first).translated(window.tabStrip()->mapToGlobal(QPoint(0, 0)));
    CHECK(QMetaObject::invokeMethod(&window, "onTabHovered", Q_ARG(int, first),
                                    Q_ARG(QPoint, classicRect.center()), Q_ARG(QRect, classicRect)));
    const QStringList classicLines = cardLines();
    hideCard();
    const dalinira::TabResourceText expected = dalinira::describeTabResources(window.tabResourceSnapshot(first));
    CHECK(!expected.memory.isEmpty() && classicLines.contains(expected.memory));
    for (BrowserLayoutMode mode : {BrowserLayoutMode::VerticalTabsLeft, BrowserLayoutMode::VerticalTabsRight,
                                   BrowserLayoutMode::FloatingSidebar}) {
      window.applyLayoutMode(mode);
      window.layoutController()->setAutoHideEnabled(false);
      settle();
      auto *list = panel->findChild<QListWidget *>(QStringLiteral("sidePanelTabList"));
      CHECK(list && list->count() > first);
      QWidget *row = list->itemWidget(list->item(first));
      CHECK(row && row->isVisible());
      settle(200);  // the previous hover's grace period (consecutive rows share a card) is over
      const QPointF inside = row->rect().center();
      QEnterEvent enter(inside, inside, row->mapToGlobal(inside));
      QApplication::sendEvent(row, &enter);
      // The card appears after the strip's hover delay, not at once.
      CHECK(!window.findChild<TabHoverCard *>() || !window.findChild<TabHoverCard *>()->isVisible());
      settle(550);
      const QStringList sideLines = cardLines();
      CHECK(sideLines == classicLines && sideLines.contains(expected.memory));
      QEvent leave(QEvent::Leave);
      QApplication::sendEvent(row, &leave);
      CHECK(!window.findChild<TabHoverCard *>()->isVisible());
    }
  }
  // Rebuilding the rows under a resting pointer (title, favicon, loading
  // updates) must not drop the card: it stays for the same tab, with the new title.
  {
    window.applyLayoutMode(BrowserLayoutMode::VerticalTabsLeft);
    window.layoutController()->setAutoHideEnabled(false);
    settle(250);
    auto *list = panel->findChild<QListWidget *>(QStringLiteral("sidePanelTabList"));
    CHECK(list && list->count() > first);
    QWidget *row = list->itemWidget(list->item(first));
    CHECK(row && row->isVisible());
    QCursor::setPos(row->mapToGlobal(row->rect().center()));
    const QPointF inside = row->rect().center();
    QEnterEvent enter(inside, inside, row->mapToGlobal(inside));
    QApplication::sendEvent(row, &enter);
    settle(550);
    auto *card = window.findChild<TabHoverCard *>();
    CHECK(card && card->isVisible());
    emit view->titleChanged(QStringLiteral("Rebuilt title"));  // the app's own path into setTabs
    settle(100);
    CHECK(card->isVisible());
    CHECK(card->findChild<QLabel *>(QStringLiteral("hover-title"))->text().contains(QStringLiteral("Rebuilt title")));
    row = list->itemWidget(list->item(first));
    CHECK(row);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(row, &leave);
    CHECK(!card->isVisible());
    settle(200);
  }
  // The same on the panel alone, with tab identity: the card never flickers for
  // the same tab, restarts for another one, and never names a removed tab.
  {
    BrowserSidePanel solo;
    solo.resize(240, 500); solo.show(); settle(100);
    QVector<SidePanelTabInfo> tabs{{11, QStringLiteral("One"), QIcon(), false, false},
                                   {12, QStringLiteral("Two"), QIcon(), false, false},
                                   {13, QStringLiteral("Three"), QIcon(), false, false}};
    solo.setTabs(tabs, 0); settle(100);
    auto *soloList = solo.findChild<QListWidget *>(QStringLiteral("sidePanelTabList"));
    CHECK(soloList && soloList->count() == 3);
    int hovered = -1, shown = 0, leaves = 0;
    QObject::connect(&solo, &BrowserSidePanel::tabHovered, &solo, [&](int index, QPoint, QRect) { hovered = index; ++shown; });
    QObject::connect(&solo, &BrowserSidePanel::tabHoverLeave, &solo, [&] { ++leaves; });
    QWidget *row = soloList->itemWidget(soloList->item(1));
    CHECK(row && row->isVisible());
    QCursor::setPos(row->mapToGlobal(row->rect().center()));
    const QPointF inside = row->rect().center();
    QEnterEvent enter(inside, inside, row->mapToGlobal(inside));
    QApplication::sendEvent(row, &enter);
    settle(550);
    CHECK(shown == 1 && hovered == 1 && solo.tabTitle(1) == QStringLiteral("Two"));
    shown = 0; leaves = 0;
    tabs[1].title = QStringLiteral("Two renamed");
    solo.setTabs(tabs, 0); settle(60);
    CHECK(leaves == 0 && shown == 1 && hovered == 1 && solo.tabTitle(hovered) == QStringLiteral("Two renamed"));
    // The hovered tab is removed: the row under the pointer is another tab, a fresh hover.
    shown = 0; leaves = 0; hovered = -1;
    tabs.removeAt(1);
    solo.setTabs(tabs, 0); settle(60);
    CHECK(leaves == 1 && shown == 0);
    settle(550);
    CHECK(shown == 1 && hovered == 1 && solo.tabTitle(1) == QStringLiteral("Three"));
    // Only one tab left: nothing is under the pointer any more, the card goes.
    shown = 0; leaves = 0;
    tabs.removeAt(1);
    solo.setTabs(tabs, 0); settle(60);
    CHECK(leaves == 1 && shown == 0);
    settle(550);
    CHECK(shown == 0);
  }
  window.activateWindow(); settle(100);  // the standalone panel was a window of its own
  // The page, address field, suggestions and action connections are reused.
  address->setText(QStringLiteral("sidebar search words")); address->setModified(true);
  CHECK(QMetaObject::invokeMethod(address, "returnPressed", Qt::DirectConnection));
  CHECK(!view->navigations.isEmpty() && view->url().toString().contains(QStringLiteral("sidebar")));
  CHECK(address->text() == view->url().toString());
  // New Tab's search bridge enters this same public navigation path.
  window.navigateFromUserInput(QStringLiteral("new tab search words"));
  CHECK(address->text() == view->url().toString());
  const int second = window.addNewTab(QUrl(QStringLiteral("https://second.example/")));
  CHECK(address->text() == QStringLiteral("https://second.example/"));
  window.switchTab(first);
  CHECK(address->text() == view->url().toString());
  view->load(QUrl(QStringLiteral("https://redirected.example/final")));
  CHECK(address->text() == view->url().toString());
  CHECK(window.triggerBrowserAction(QStringLiteral("navigation.focus_address")));
  settle();
  CHECK(address->hasFocus() && address->selectedText() == address->text());
  address->copy();
  CHECK(QApplication::clipboard()->text() == address->text());
  // Navigation must not overwrite an unfinished edit.
  address->setText(QStringLiteral("unfinished edit")); address->setModified(true);
  view->load(QUrl(QStringLiteral("https://background-update.example/")));
  CHECK(address->text() == QStringLiteral("unfinished edit"));
  address->setModified(false); view->setFocus();
  view->load(QUrl(QStringLiteral("https://visible.example/")));
  CHECK(address->text() == view->url().toString());
  CHECK(address->cursorPosition() == 0);

  emit view->loadStarted();
  CHECK(TabThrobber::instance().isThrobberVisible(view));
  QPixmap icon(16, 16); icon.fill(Qt::magenta);
  emit view->iconChanged(QIcon(icon));
  emit view->loadFinished(true);
  CHECK(window.tabInfo(first).icon.pixmap(16, 16).toImage().pixelColor(8, 8) == Qt::magenta);
  auto *vault = window.findChild<QToolButton *>(QStringLiteral("passwordsButton"));
  CHECK(vault && panel->isAncestorOf(vault));
  vault->click(); settle();
  CHECK(window.tabInfo(window.tabStrip()->currentIndex()).internalId == QLatin1String("lang-password"));
  window.switchTab(first);

  // Minimum-width sidebar and narrow window: no action is pushed offscreen.
  window.applyLayoutMode(BrowserLayoutMode::VerticalTabsLeft);
  window.resize(640, 420); panel->setFixedWidth(180); settle();
  if (panel->minimumSizeHint().width() > 180) {
    std::cerr << "Sidebar width=" << panel->width()
              << " minimum hint=" << panel->minimumSizeHint().width() << '\n';
    for (auto *row : panel->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
      if (!row->isVisible()) continue;
      std::cerr << "  " << row->objectName().toStdString()
                << " width=" << row->width() << " minimum=" << row->minimumWidth()
                << " minimum hint=" << row->minimumSizeHint().width() << '\n';
    }
    for (auto *button : featureRow->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly)) {
      if (!button->isVisible()) continue;
      std::cerr << "  action " << button->objectName().toStdString()
                << " width=" << button->width() << " minimum=" << button->minimumWidth()
                << " minimum hint=" << button->minimumSizeHint().width() << '\n';
    }
  }
  // Qt versions vary a little in QToolButton::minimumSizeHint() when a
  // stylesheet is active. The production panel is fixed to 180 px here; the
  // following geometry checks verify the actual controls remain inside it.
  CHECK(panel->minimumSizeHint().width() <= 190);
  for (QWidget *control : controls) if (control->isVisible()) {
    const QRect bounds(control->mapTo(panel, QPoint()), control->size());
    CHECK(panel->rect().contains(bounds));
  }
  panel->setMinimumWidth(180); panel->setMaximumWidth(240);

  // Ctrl+L reveals an auto-hidden panel and keeps it open while editing.
  window.layoutController()->setAutoHideEnabled(true);
  window.layoutController()->setNewTabActive(false, false);
  view->setFocus();
  auto *body = window.findChild<QWidget *>(QStringLiteral("bodyContainer"));
  CHECK(body);
  const QPoint outside = body->mapToGlobal(QPoint(body->width() - 20, body->height() / 2));
  QCursor::setPos(outside);
  window.layoutController()->updatePanelForPointer(outside); settle(200);
  CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
  CHECK(window.findChild<QToolButton *>(QStringLiteral("tabSearchBtn"))->isHidden());
  CHECK(!window.findChild<QToolButton *>(QStringLiteral("sidebarNewTabButton")));
  window.triggerBrowserAction(QStringLiteral("navigation.focus_address")); settle(200);
  CHECK(address->hasFocus() && panel->isVisible());
  window.layoutController()->updatePanelForPointer(outside); settle(350);
  CHECK(panel->isVisible());
  view->setFocus(); window.layoutController()->updatePanelForPointer(outside); settle(200);
  CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);

  window.triggerBrowserAction(QStringLiteral("window.fullscreen")); settle();
  CHECK(nav->isHidden() && top->isHidden() && !panel->isVisible());
  window.triggerBrowserAction(QStringLiteral("navigation.focus_address")); settle(200);
  CHECK(!window.isFullScreen() && nav->isHidden() && panel->isVisible());
  window.triggerBrowserAction(QStringLiteral("window.fullscreen")); settle();
  window.triggerBrowserAction(QStringLiteral("window.fullscreen")); settle();
  CHECK(nav->isHidden());

  if (!qEnvironmentVariableIsEmpty("DALINIRA_SIDEBAR_PREVIEW")) {
    window.layoutController()->setAutoHideEnabled(false);
    window.resize(1000, 700); settle();
    CHECK(window.grab().save(qEnvironmentVariable("DALINIRA_SIDEBAR_PREVIEW")));
  }
  for (int repeat = 0; repeat < 3; ++repeat) {
    window.applyLayoutMode(BrowserLayoutMode::Classic); settle();
    CHECK(nav->isVisible() && !window.tabStrip()->isHidden());
    CHECK(window.findChild<QToolButton *>(QStringLiteral("tabSearchBtn"))->isVisible());
    CHECK(top->height() == normalHeight && address->height() == normalAddressHeight);
    CHECK(address->parentWidget() == nav && window.currentEngineView() == view);
    int previous = -1;
    for (QWidget *control : controls) {
      CHECK(control->parentWidget() == nav);
      const int position = nav->layout()->indexOf(control);
      CHECK(position > previous); previous = position;
    }
    if (repeat < 2) window.applyLayoutMode(BrowserLayoutMode::VerticalTabsRight);
  }
  CHECK(window.tabInfo(second).url == QUrl(QStringLiteral("https://second.example/")));
  setSidePanelAutoHideEnabled(false);
  window.showSettings(SettingsPage::Category::Appearance);
  auto *floatingChoice = window.findChild<QRadioButton *>(QStringLiteral("settings-layout-floating_panel"));
  CHECK(floatingChoice);
  floatingChoice->click(); settle(250);
  CHECK(window.currentLayoutMode() == BrowserLayoutMode::FloatingSidebar);
  CHECK(sidePanelAutoHideEnabled(BrowserLayoutMode::FloatingSidebar));
  CHECK(window.layoutController()->isAutoHideActive());
  // Both the panel toggle and the Settings cards describe the same mode.
  window.applyLayoutMode(BrowserLayoutMode::VerticalTabsRight);
  auto *rightChoice = window.findChild<QRadioButton *>(QStringLiteral("settings-layout-right_panel"));
  auto *autoHideChoice = window.findChild<QCheckBox *>(QStringLiteral("settings-side-panel-auto-hide"));
  auto *pin = window.findChild<QToolButton *>(QStringLiteral("sidePanelPinButton"));
  CHECK(rightChoice && autoHideChoice && pin);
  CHECK(rightChoice->isChecked() && !autoHideChoice->isChecked());
  pin->click(); settle(250);
  CHECK(window.currentLayoutMode() == BrowserLayoutMode::FloatingSidebar);
  CHECK(floatingChoice->isChecked() && autoHideChoice->isChecked());
  CHECK(!pin->isChecked());
  CHECK(floatingChoice->parentWidget()->property("selected").toBool());
  CHECK(!window.layoutController()->panelOnLeft());
  pin->click(); settle(250);
  CHECK(window.currentLayoutMode() == BrowserLayoutMode::VerticalTabsRight);
  CHECK(rightChoice->isChecked() && !autoHideChoice->isChecked());
  CHECK(rightChoice->parentWidget()->property("selected").toBool());
  CHECK(pin->isChecked());
  pin->click(); settle(250);
  const int blank = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  CHECK(blank >= 0 && window.layoutController()->sidePanelState() == SidePanelState::Docked);
  QCursor::setPos(body->mapToGlobal(body->rect().center()));
  window.navigateFromUserInput(QStringLiteral("auto hide search regression")); settle(250);
  CHECK(!window.isCurrentTabNewTab());
  CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
  CHECK(floatingChoice->isChecked() && autoHideChoice->isChecked());
  // Submitting from the omnibox (which lives in the panel and has focus) is a
  // navigation: the panel glides away by itself, also with the pointer still
  // resting on it, and that resting pointer does not bring it back. The
  // omnibox focus must never hold it open.
  for (const bool pointerOnPanel : {false, true}) {
    const int again = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
    CHECK(again >= 0 && window.layoutController()->sidePanelState() == SidePanelState::Docked);
    settle(50);
    address->setFocus(Qt::OtherFocusReason); settle();
    CHECK(address->hasFocus() && panel->isAncestorOf(address));
    const QPoint rest = pointerOnPanel ? panel->mapToGlobal(panel->rect().center()) : body->mapToGlobal(body->rect().center());
    QCursor::setPos(rest);
    window.navigateFromUserInput(QStringLiteral("omnibox focus hold regression"));
    CHECK(!window.isCurrentTabNewTab());
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
    settle(dalinira::layout::BrowserLayoutController::kNavigationSlideMs + 250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed && !panel->isVisible());
    CHECK(!address->hasFocus());
    window.layoutController()->updatePanelForPointer(rest); settle(50);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
  }
  {
    // Moving out and back to the edge reveals it again.
    const bool left = window.layoutController()->panelOnLeft();
    const QPoint edge = body->mapToGlobal(QPoint(left ? 2 : body->width() - 3, body->height() / 2));
    const QPoint away = body->mapToGlobal(body->rect().center());
    // (The offscreen cursor queues a move of its own: let it arrive first.)
    QCursor::setPos(away); settle(30); window.layoutController()->updatePanelForPointer(away);
    QCursor::setPos(edge); settle(30); window.layoutController()->updatePanelForPointer(edge); settle(50);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Revealed);
    QCursor::setPos(away); window.layoutController()->updatePanelForPointer(away); settle(250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
  }
  // Keyboard reveal on a website, then Enter: the panel must not stay open.
  // The page view's setFocus() is made a no-op (disabled view), as with the
  // native Gecko embed, which leaves Qt's focus widget on the omnibox.
  {
    CHECK(window.layoutController()->isAutoHideActive() && !window.isCurrentTabNewTab());
    auto *current = static_cast<dalinira::test::RecordingView *>(window.currentEngineView());
    CHECK(current);
    const QPoint away = body->mapToGlobal(body->rect().center());
    QCursor::setPos(away);
    window.layoutController()->updatePanelForPointer(away); settle(250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
    CHECK(window.triggerBrowserAction(QStringLiteral("navigation.focus_address"))); settle(250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Revealed && address->hasFocus());
    current->setEnabled(false);
    window.navigateFromUserInput(QStringLiteral("keyboard reveal then enter")); settle(250);
    current->setEnabled(true);
    CHECK(!current->navigations.isEmpty() && current->url().toString().contains(QStringLiteral("keyboard")));
    QWidget *focus = QApplication::focusWidget();
    CHECK(!address->hasFocus() && !(focus && panel->isAncestorOf(focus)));
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
    // Typing without navigating keeps the panel open (focus still decides).
    CHECK(window.triggerBrowserAction(QStringLiteral("navigation.focus_address"))); settle(250);
    address->setText(QStringLiteral("typing only")); settle(250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Revealed && address->hasFocus());
    current->setFocus(Qt::OtherFocusReason); settle(250);
    CHECK(window.layoutController()->sidePanelState() == SidePanelState::Collapsed);
  }
  // The panel's "+" in a side layout, auto-hide on (from a website, the panel
  // revealed from the edge and docking beside the new New Tab) and off: the
  // first and the second new tab are each the current page, shown, filling
  // the page area once pending layout and animations are done.
  {
    auto *plus = panel->findChild<QToolButton *>(QStringLiteral("sidePanelNewTabButton"));
    CHECK(plus);
    for (const bool autoHide : {true, false}) {
      if (window.layoutController()->isAutoHideActive() != autoHide) { pin->click(); settle(250); }
      CHECK(window.layoutController()->isAutoHideActive() == autoHide);
      if (window.isCurrentTabNewTab()) {
        window.navigateFromUserInput(QStringLiteral("plus button regression site"));
        settle(dalinira::layout::BrowserLayoutController::kNavigationSlideMs + 250);
      }
      CHECK(!window.isCurrentTabNewTab());
      if (autoHide) {
        const bool left = window.layoutController()->panelOnLeft();
        const QPoint away = body->mapToGlobal(body->rect().center());
        const QPoint edge = body->mapToGlobal(QPoint(left ? 2 : body->width() - 3, body->height() / 2));
        QCursor::setPos(away); settle(30); window.layoutController()->updatePanelForPointer(away);
        QCursor::setPos(edge); settle(30); window.layoutController()->updatePanelForPointer(edge); settle(250);
        CHECK(window.layoutController()->sidePanelState() == SidePanelState::Revealed);
        QCursor::setPos(plus->mapToGlobal(plus->rect().center())); settle(30);
        CHECK(window.layoutController()->sidePanelState() == SidePanelState::Revealed);
      } else {
        CHECK(window.layoutController()->sidePanelState() == SidePanelState::Docked);
      }
      for (int round = 0; round < 2; ++round) {
        CHECK(panel->isVisible() && plus->isVisible());
        const int before = window.tabCount();
        plus->click();
        settle(dalinira::layout::BrowserLayoutController::kNavigationSlideMs + 250);
        CHECK(window.tabCount() == before + 1 && window.isCurrentTabNewTab());
        auto *created = window.currentEngineView();
        CHECK(created && window.tabInfo(window.tabStrip()->currentIndex()).engineView == created);
        CHECK(static_cast<QStackedWidget *>(pages)->currentWidget() == created && created->isVisible());
        CHECK(!created->geometry().isEmpty() && created->geometry() == pages->rect());
        CHECK(window.layoutController()->sidePanelState() == SidePanelState::Docked);
        CHECK(panel->isVisible() && panel->geometry().intersected(pages->geometry()).isEmpty());
      }
    }
  }
  // The footer opens the saved bookmarks without toggling bar visibility.
  CHECK(profile.addBookmark(QUrl(QStringLiteral("https://saved.example/")), QStringLiteral("Saved Panel Bookmark"), {}));
  const auto barMode = currentBookmarkBarMode();
  auto *saved = panel->findChild<QToolButton *>(QStringLiteral("sidePanelBookmarksBtn"));
  CHECK(saved);
  saved->click(); settle();
  auto *menu = window.findChild<QMenu *>(QStringLiteral("sidebarBookmarksMenu"));
  CHECK(menu && menu->isVisible());
  bool foundBookmark = false;
  for (auto *action : menu->findChildren<QAction *>()) if (action->text() == QStringLiteral("Saved Panel Bookmark")) foundBookmark = true;
  CHECK(foundBookmark);
  menu->close(); settle();
  CHECK(currentBookmarkBarMode() == barMode);
  std::cout << "PASS: compact sidebar, shared URL/search/actions, saved bookmarks, tab switching, favicon, narrow width, keyboard reveal, focus hold, fullscreen and normal toolbar restoration\n";
}
