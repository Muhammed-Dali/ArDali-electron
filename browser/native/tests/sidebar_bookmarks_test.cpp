#include <QApplication>
#include <QDir>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolBar>
#include <QTreeWidget>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"

using namespace dalinira::layout;
#define CHECK(c) do { if (!(c)) { std::cerr << "Failed at " << __LINE__ << ": " << #c << '\n'; return 1; } } while (false)
static void settle() { for (int i = 0; i < 8; ++i) QApplication::processEvents(); }

static QTreeWidgetItem *find(QTreeWidgetItem *item, const QString &title) {
  if (item->text(0) == title) return item;
  for (int i = 0; i < item->childCount(); ++i) if (auto *f = find(item->child(i), title)) return f;
  return nullptr;
}
static QTreeWidgetItem *find(QWidget *window, const QString &title) {
  auto *tree = window->findChild<QTreeWidget *>(QStringLiteral("sidePanelBookmarksTree"));
  if (!tree) return nullptr;
  for (int i = 0; i < tree->topLevelItemCount(); ++i) if (auto *f = find(tree->topLevelItem(i), title)) return f;
  return nullptr;
}
// Visible to the user: the tree and every ancestor row is expanded and the widget is shown.
static bool shown(QWidget *window, const QString &title) {
  auto *item = find(window, title); auto *tree = window->findChild<QTreeWidget *>(QStringLiteral("sidePanelBookmarksTree"));
  if (!item || !tree || !tree->isVisible()) return false;
  for (auto *p = item->parent(); p; p = p->parent()) if (!p->isExpanded()) return false;
  return true;
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, QStringLiteral("/tmp/dalinira-sidebar-bookmarks-cfg"));
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraSidebarBookmarksTest"));
  QCoreApplication::setApplicationName(QStringLiteral("DaliNiraSidebarBookmarksTest"));
  dalinira::test::ScopedRecordingBackend backend;
  QSettings().clear();
  QTemporaryDir data; CHECK(data.isValid());
  const QUrl a(QStringLiteral("https://alpha.example/")), b(QStringLiteral("https://beta.example/")),
      c(QStringLiteral("https://gamma.example/"));
  {
    BrowserProfileService profile(data.path(), nullptr);
    TabManager tabs; BrowserServices services; services.profileService = &profile; services.tabManager = &tabs;
    BrowserWindow window(services); window.resize(1100, 800); window.show();
    const int web = window.addNewTab(QUrl(QStringLiteral("https://page.example/")));
    window.switchTab(web);
    const QString modeBefore = QSettings().value(QStringLiteral("browser/bookmarkBarVisibility")).toString();
    for (auto layout : {BrowserLayoutMode::VerticalTabsLeft, BrowserLayoutMode::VerticalTabsRight,
                        BrowserLayoutMode::FloatingSidebar}) {
      window.applyLayoutMode(layout); settle();
      if (layout == BrowserLayoutMode::FloatingSidebar && window.layoutController()) window.layoutController()->setAutoHideEnabled(false);
      settle();
      const QString tag = layoutModeToString(layout);
      // Save to the Bookmarks Toolbar while in the sidebar layout: visible immediately.
      CHECK(profile.updateBookmark({}, a, "Alpha " + tag, "toolbar", {}));
      settle(); CHECK(shown(&window, "Alpha " + tag));
      // Folder hierarchy.
      CHECK(profile.createBookmarkFolder("toolbar/News"));
      CHECK(profile.updateBookmark({}, b, "Beta " + tag, "toolbar/News", {}));
      settle(); CHECK(find(&window, "News") && find(&window, "Beta " + tag));
      CHECK(find(&window, "Beta " + tag)->parent() == find(&window, "News"));
      // Edit.
      CHECK(profile.updateBookmark(a, a, "Alpha edited " + tag, "toolbar", {}));
      settle(); CHECK(!find(&window, "Alpha " + tag) && find(&window, "Alpha edited " + tag));
      // Move to Menu: distinct root, no longer under Toolbar.
      CHECK(profile.moveBookmarkToFolder(a, "menu"));
      settle();
      auto *moved = find(&window, "Alpha edited " + tag);
      CHECK(moved && moved->parent() && moved->parent()->data(0, Qt::UserRole + 2).toString() == "menu");
      // Navigation: clicking a sidebar bookmark opens it in the current tab.
      auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("sidePanelBookmarksTree"));
      for (auto *p = find(&window, "Beta " + tag)->parent(); p; p = p->parent()) p->setExpanded(true);
      emit tree->itemClicked(find(&window, "Beta " + tag), 0); settle();
      CHECK(window.tabInfo(web).url == b || window.currentEngineView()->url() == b);
      // Remove.
      CHECK(profile.removeBookmark(a)); CHECK(profile.removeBookmark(b)); CHECK(profile.removeBookmarkFolder("toolbar/News"));
      settle(); CHECK(!find(&window, "Alpha edited " + tag) && !find(&window, "Beta " + tag) && !find(&window, "News"));
      // Quick Access never receives bookmarks automatically.
      CHECK(profile.quickAccess().isEmpty());
      // User bookmarks-bar selection untouched by bookmark changes.
      CHECK(QSettings().value(QStringLiteral("browser/bookmarkBarVisibility")).toString() == modeBefore);
    }
    // Switching layouts keeps one coherent model: Classic bar and sidebar tree show the same toolbar bookmark.
    setPersistedBookmarkBarMode(BookmarkBarMode::AlwaysShow);
    CHECK(profile.updateBookmark({}, c, "Gamma", "toolbar", {}));
    window.applyLayoutMode(BrowserLayoutMode::Classic); settle();
    bool onBar = false;
    for (auto *btn : window.bookmarkBar()->findChildren<QToolButton *>()) onBar |= btn->text() == "Gamma";
    CHECK(onBar);
    for (auto layout : {BrowserLayoutMode::VerticalTabsLeft, BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::Classic,
                        BrowserLayoutMode::FloatingSidebar}) {
      window.applyLayoutMode(layout); settle();
      CHECK(find(&window, "Gamma"));
      CHECK(QSettings().value(QStringLiteral("browser/bookmarkBarVisibility")).toString() == "always");  // not overridden
    }
    CHECK(profile.quickAccess().isEmpty());
  }
  // Persistence: a fresh profile service + window in a sidebar layout shows the saved bookmark.
  {
    BrowserProfileService profile(data.path(), nullptr);
    CHECK(profile.isBookmarked(c));
    TabManager tabs; BrowserServices services; services.profileService = &profile; services.tabManager = &tabs;
    BrowserWindow window(services); window.resize(1100, 800); window.show();
    window.addNewTab(QUrl(QStringLiteral("https://page.example/")));
    window.applyLayoutMode(BrowserLayoutMode::VerticalTabsRight); settle();
    CHECK(shown(&window, "Gamma"));
    CHECK(profile.quickAccess().isEmpty());
  }
  std::cout << "PASS sidebar bookmarks: save/folder/edit/move/remove live in left/right/floating, navigation, layout switching, persistence, Quick Access untouched, bar setting preserved\n";
}
