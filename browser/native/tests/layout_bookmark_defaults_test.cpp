#include <QApplication>
#include <QProcess>
#include <QDir>
#include <QLabel>
#include <QRadioButton>
#include <QScrollArea>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolBar>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include "settings/settings_page.h"

using namespace dalinira::layout;
#define CHECK(c) do { if (!(c)) { std::cerr << "Failed at " << __LINE__ << ": " << #c << '\n'; return 1; } } while (false)
static const QString modeKey = QStringLiteral("browser/bookmarkBarVisibility");
static const QList<BrowserLayoutMode> layouts{BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft,
    BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::FloatingSidebar};
static const QList<BookmarkBarMode> modes{BookmarkBarMode::NewTabOnly, BookmarkBarMode::AlwaysShow,
    BookmarkBarMode::AutoHideFloating, BookmarkBarMode::Never};
static void settle() { for (int i=0; i<5; ++i) QApplication::processEvents(); }
static void reveal(SettingsPage *page, QWidget *control) {
  for (auto *scroll : page->findChildren<QScrollArea *>())
    if (scroll->widget() && scroll->widget()->isAncestorOf(control)) scroll->ensureWidgetVisible(control, 8, 8);
  settle();
}
static bool radioMatches(SettingsPage *page, BrowserLayoutMode layout, BookmarkBarMode barMode) {
  for (auto candidate : layouts) {
    auto *radio = page->findChild<QRadioButton *>(QStringLiteral("settings-layout-%1").arg(layoutModeToString(candidate)));
    if (!radio || radio->isChecked() != (candidate == layout)) return false;
  }
  for (auto candidate : modes) {
    auto *radio = page->findChild<QRadioButton *>(QStringLiteral("settings-bookmark-bar-mode-%1").arg(bookmarkBarModeToString(candidate)));
    if (!radio || radio->isChecked() != (candidate == barMode)) return false;
  }
  return true;
}
// Actual bar visibility and controller mode, plus persisted value.
static bool barMatches(BrowserWindow &window, BookmarkBarMode mode, bool newTab) {
  settle(); auto *bar = window.bookmarkBar(); auto *controller = window.bookmarkBarController();
  if (!bar || !controller || controller->mode() != mode) { std::cerr << "controller mode mismatch, expected " << bookmarkBarModeToString(mode).toStdString() << " got " << (controller ? bookmarkBarModeToString(controller->mode()).toStdString() : "null") << '\n'; return false; }
  if (QSettings().value(modeKey).toString() != bookmarkBarModeToString(mode)) { std::cerr << "persisted mismatch " << QSettings().value(modeKey).toString().toStdString() << '\n'; return false; }
  if (mode == BookmarkBarMode::AutoHideFloating) return controller->isFloating();
  return bar->isVisible() == (mode == BookmarkBarMode::AlwaysShow || (mode == BookmarkBarMode::NewTabOnly && newTab));
}
static bool restartCheck(BrowserLayoutMode layout, BookmarkBarMode mode, const QString &profilePath) {
  QSettings().sync();
  QProcess child; child.start(QCoreApplication::applicationFilePath(),
      {QStringLiteral("--restart"), layoutModeToString(layout), bookmarkBarModeToString(mode), QStringLiteral("1"), profilePath});
  if (!child.waitForFinished(20000) || child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
    std::cerr << child.readAllStandardOutput().constData() << child.readAllStandardError().constData(); return false;
  }
  return true;
}
static BookmarkBarMode defaultFor(BrowserLayoutMode l) { return l == BrowserLayoutMode::Classic ? BookmarkBarMode::NewTabOnly : BookmarkBarMode::Never; }
int main(int argc, char **argv) {
  // Isolated config home (inherited by restart children): never touches the personal profile.
  if (!qEnvironmentVariableIsSet("DALINIRA_LAYOUT_TEST_CFG")) {
    QDir().mkpath(QStringLiteral("/tmp/dalinira-layout-test-cfg"));
    qputenv("DALINIRA_LAYOUT_TEST_CFG", "1");
  }
  qputenv("XDG_CONFIG_HOME", "/tmp/dalinira-layout-test-cfg");
  QApplication app(argc, argv);
  QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, QStringLiteral("/tmp/dalinira-layout-test-cfg"));
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraLayoutDefaultTest"));
  QCoreApplication::setApplicationName(QStringLiteral("DaliNiraLayoutDefaultTest"));
  dalinira::test::ScopedRecordingBackend backend;
  const bool restart = app.arguments().contains(QStringLiteral("--restart"));
  QTemporaryDir data; CHECK(data.isValid());
  if (!restart) QSettings().clear();
  BrowserProfileService profile(restart ? app.arguments().value(5) : data.path(), nullptr);
  const QUrl saved(QStringLiteral("https://saved.example/")), pin(QStringLiteral("https://pin.example/"));
  if (!restart) {
    CHECK(currentLayoutMode() == BrowserLayoutMode::Classic);
    CHECK(currentBookmarkBarMode() == BookmarkBarMode::NewTabOnly);
    CHECK(profile.updateBookmark({}, saved, "Keep this bookmark", "menu/Keep", {"keep"}));
    CHECK(profile.addQuickAccess(pin, "Keep this shortcut"));
  }
  CHECK(profile.isBookmarked(saved) && profile.quickAccess() == QList<QUrl>{pin});
  const auto bookmarks = profile.exportBookmarksToHtml();
  const auto shortcutTitle = profile.quickAccessItems()[0].title;
  TabManager tabs; BrowserServices services; services.profileService = &profile; services.tabManager = &tabs;
  BrowserWindow window(services); window.resize(1100,800); window.show();
  const int newTab = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  const int web = window.addNewTab(QUrl(QStringLiteral("https://page.example/")));
  window.showSettings(SettingsPage::Category::Appearance); settle();
  auto *page = window.findChild<SettingsPage *>(); CHECK(page);
  if (restart) {
    const auto layout = layoutModeFromString(app.arguments().value(2));
    const auto mode = bookmarkBarModeFromString(app.arguments().value(3));
    CHECK(window.currentLayoutMode() == layout && currentLayoutMode() == layout);
    CHECK(radioMatches(page, layout, mode));
    window.switchTab(newTab); CHECK(barMatches(window, mode, true));
    window.switchTab(web); CHECK(barMatches(window, mode, false));
    CHECK(profile.exportBookmarksToHtml() == bookmarks && profile.quickAccessItems()[0].title == shortcutTitle);
    return 0;
  }
  // Fresh install: Classic + New Tab Only, bar follows the active tab.
  CHECK(radioMatches(page, BrowserLayoutMode::Classic, BookmarkBarMode::NewTabOnly));
  window.switchTab(newTab); CHECK(window.bookmarkBar()->isVisible());
  window.switchTab(web); settle(); CHECK(!window.bookmarkBar()->isVisible());
  int clicks = 0;
  // Two passes + cross transitions: every ordered pair of layouts, plus re-clicking the same card.
  for (auto from : layouts) for (auto to : layouts) {
    for (auto target : {from, to}) {
      window.showSettings(SettingsPage::Category::Appearance); settle();
      auto *radio = page->findChild<QRadioButton *>(QStringLiteral("settings-layout-%1").arg(layoutModeToString(target))); CHECK(radio);
      // Manual override first, so the card click must re-apply the default.
      auto *manual = page->findChild<QRadioButton *>(QStringLiteral("settings-bookmark-bar-mode-always")); CHECK(manual);
      manual->click(); settle();
      window.switchTab(web); CHECK(barMatches(window, BookmarkBarMode::AlwaysShow, false)); CHECK(window.bookmarkBar()->isVisible());
      reveal(page, radio); radio->click(); settle(); ++clicks;
      const auto mode = defaultFor(target);
      CHECK(window.currentLayoutMode() == target && currentLayoutMode() == target);
      CHECK(radioMatches(page, target, mode));            // 1 radio checked immediately, no second click
      window.switchTab(newTab); CHECK(barMatches(window, mode, true));   // 2/3 bar + settings + persisted in sync
      window.switchTab(web); CHECK(barMatches(window, mode, false));
      CHECK(!window.bookmarkBar()->isVisible() || mode == BookmarkBarMode::AlwaysShow);
    }
  }
  for (auto layout : layouts) {
    window.showSettings(SettingsPage::Category::Appearance); settle();
    auto *radio = page->findChild<QRadioButton *>(QStringLiteral("settings-layout-%1").arg(layoutModeToString(layout))); CHECK(radio);
    reveal(page, radio); radio->click(); settle();
    const auto mode = defaultFor(layout);
    CHECK(radioMatches(page, layout, mode));
    CHECK(page->grab().save(QStringLiteral("layout-default-%1.png").arg(layoutModeToString(layout))));
    CHECK(restartCheck(layout, mode, data.path()));       // 4 restart preserves layout + bar setting
    // 5 manual changes work, and persist, until the next card selection.
    for (auto manualMode : modes) {
      auto *r = page->findChild<QRadioButton *>(QStringLiteral("settings-bookmark-bar-mode-%1").arg(bookmarkBarModeToString(manualMode))); CHECK(r);
      reveal(page, r); r->click(); settle();
      window.switchTab(newTab); CHECK(barMatches(window, manualMode, true));
      window.switchTab(web); CHECK(barMatches(window, manualMode, false));
      CHECK(radioMatches(page, layout, manualMode) && window.currentLayoutMode() == layout);
      CHECK(restartCheck(layout, manualMode, data.path()));
    }
    // Restore this layout's default for the next iteration via its card.
    reveal(page, radio); radio->click(); settle();
    CHECK(radioMatches(page, layout, mode));
  }
  CHECK(profile.exportBookmarksToHtml() == bookmarks && profile.quickAccess() == QList<QUrl>{pin});
  CHECK(profile.quickAccessItems()[0].title == shortcutTitle);
  std::cout << "PASS " << clicks << " layout-card clicks (all ordered pairs + same-card), radio/bar/persist sync, manual overrides, restarts, bookmarks/quick access intact\n";
}
