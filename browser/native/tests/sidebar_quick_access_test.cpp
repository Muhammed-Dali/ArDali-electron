#include <QApplication>
#include <QElapsedTimer>
#include <QListWidget>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolBar>
#include <QToolButton>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel.h"

#define CHECK(c) do { if (!(c)) { std::cerr << "Failed at " << __LINE__ << ": " << #c << '\n'; return 1; } } while (false)
static void settle() { for (int i = 0; i < 8; ++i) QApplication::processEvents(); }
static QToolButton *pin(QWidget *window, const QUrl &url) {
  for (auto *button : window->findChildren<QToolButton *>(QStringLiteral("sidePanelQuickAccessButton")))
    if (button->property("quickAccessUrl").toUrl() == url && !button->isHidden()) return button;
  return nullptr;
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  dalinira::test::ScopedRecordingBackend backend;
  using namespace dalinira::layout;
  QSettings().setValue(QStringLiteral("browser/layout"), QStringLiteral("classic"));
  setPersistedBookmarkBarMode(BookmarkBarMode::AlwaysShow);
  QTemporaryDir directory;
  CHECK(directory.isValid());
  BrowserProfileService profile(directory.path(), nullptr);
  const QUrl ebay(QStringLiteral("https://ebay.example/")), github(QStringLiteral("https://github.example/"));
  CHECK(profile.addQuickAccess(ebay, QStringLiteral("eBay"), QStringLiteral("gecko")));
  CHECK(profile.addQuickAccess(github, QStringLiteral("GitHub"), QStringLiteral("gecko")));
  TabManager tabs;
  SessionStore sessions(directory.path());
  BrowserServices services; services.profileService = &profile; services.tabManager = &tabs; services.sessionStore = &sessions;
  BrowserWindow window(services);
  window.resize(1000, 700); window.show();
  const int ordinary = window.addNewTab(QUrl(QStringLiteral("https://ordinary.example/")));
  const auto ordinaryId = window.tabInfo(ordinary).id;
  const int alreadyOpen = window.addNewTab(ebay);
  const auto alreadyOpenId = window.tabInfo(alreadyOpen).id;
  window.switchTab(window.findIndexByTabId(ordinaryId));
  auto *bar = window.findChild<QToolBar *>(QStringLiteral("bookmark-bar"));
  CHECK(bar && bar->isVisible());
  window.applyLayoutMode(BrowserLayoutMode::FloatingSidebar);
  window.layoutController()->setAutoHideEnabled(false);
  settle();
  CHECK(window.tabCount() == 2 && bar->isVisible());
  CHECK(pin(&window, ebay) && pin(&window, github));
  CHECK(pin(&window, ebay)->property("quickAccessLoaded").toBool());
  CHECK(!pin(&window, github)->property("quickAccessLoaded").toBool());

  pin(&window, ebay)->click(); settle();
  auto *ebayView = static_cast<dalinira::test::RecordingView *>(window.currentEngineView());
  const auto ebayId = window.tabInfo(window.tabStrip()->currentIndex()).id;
  CHECK(ebayView && ebayView->url() == ebay && window.tabCount() == 2);
  CHECK(ebayId == alreadyOpenId);
  CHECK(window.tabInfo(window.tabStrip()->currentIndex()).quickAccessUrl == ebay);
  auto *list = window.findChild<QListWidget *>(QStringLiteral("sidePanelTabList"));
  CHECK(list && list->item(window.findIndexByTabId(ebayId))->isHidden());
  CHECK(!list->item(window.findIndexByTabId(ordinaryId))->isHidden());
  const QUrl detail(QStringLiteral("https://ebay.example/item/42"));
  ebayView->load(detail);
  const int navigations = ebayView->navigations.size();
  const int beforeLazy = window.tabCount();
  pin(&window, github)->click(); settle();
  CHECK(window.tabCount() == beforeLazy + 1);
  const int opened = window.tabCount();
  for (int i = 0; i < 4; ++i) { pin(&window, ebay)->click(); settle(); }
  CHECK(window.tabCount() == opened && window.currentEngineView() == ebayView);
  CHECK(ebayView->url() == detail && ebayView->navigations.size() == navigations);
  CHECK(pin(&window, ebay)->isChecked());

  // Layout changes project the same records, retaining the live page.
  window.applyLayoutMode(BrowserLayoutMode::Classic); settle();
  CHECK(bar->isVisible() && !list->item(window.findIndexByTabId(ebayId))->isHidden());
  window.applyLayoutMode(BrowserLayoutMode::VerticalTabsRight); settle();
  CHECK(bar->isVisible());
  pin(&window, ebay)->click(); settle();
  CHECK(window.currentEngineView() == ebayView && ebayView->url() == detail && window.tabCount() == opened);

  // Pin the already-open ordinary page in place, without another live tab.
  window.switchTab(window.findIndexByTabId(ordinaryId));
  auto *save = window.findChild<QToolButton *>(QStringLiteral("bookmark-button"));
  CHECK(save);
  const int beforePin = window.tabCount();
  const QUrl ordinaryUrl(QStringLiteral("https://ordinary.example/"));
  CHECK(profile.addQuickAccess(ordinaryUrl, QStringLiteral("Ordinary"))); settle();
  CHECK(profile.isQuickAccess(ordinaryUrl, QStringLiteral("gecko")));
  CHECK(window.tabCount() == beforePin && window.tabInfo(window.findIndexByTabId(ordinaryId)).quickAccessUrl == ordinaryUrl);
  CHECK(list->item(window.findIndexByTabId(ordinaryId))->isHidden());

  // Session identity keeps the pin's original URL, even after navigating.
  window.saveSessionNow();
  const auto saved = sessions.load(QStringLiteral("gecko"));
  bool found = false;
  for (const auto &tab : saved) if (tab.url == detail) { CHECK(tab.quickAccessUrl == ebay); found = true; }
  CHECK(found);
  BrowserWindow restored(services); restored.show(); restored.restoreSession(saved); settle();
  int detailIndex = -1;
  for (int i = 0; i < restored.tabCount(); ++i) if (restored.tabInfo(i).url == detail) detailIndex = i;
  CHECK(detailIndex >= 0);
  auto *restoredEbay = restored.tabInfo(detailIndex).engineView.data();
  const int restoredCount = restored.tabCount();
  pin(&restored, ebay)->click(); settle();
  CHECK(restored.currentEngineView() == restoredEbay && restored.tabCount() == restoredCount);

  // Unpinning from a navigated page removes its original pin, leaving the
  // live document as an ordinary tab. Closing a page keeps its saved row.
  pin(&window, ebay)->click(); settle(); CHECK(profile.removeQuickAccess(ebay)); settle();
  CHECK(!profile.isQuickAccess(ebay, QStringLiteral("gecko")));
  CHECK(!pin(&window, ebay));
  CHECK(window.tabInfo(window.findIndexByTabId(ebayId)).quickAccessUrl.isEmpty());
  CHECK(window.currentEngineView() == ebayView && ebayView->url() == detail);
  CHECK(!list->item(window.findIndexByTabId(ebayId))->isHidden());
  pin(&window, github)->click(); settle();
  const int toClose = window.tabStrip()->currentIndex();
  window.closeTab(toClose); settle();
  CHECK(pin(&window, github) && !pin(&window, github)->property("quickAccessLoaded").toBool());
  const int closedCount = window.tabCount();
  pin(&window, github)->click(); settle();
  CHECK(window.tabCount() == closedCount + 1);
  pin(&window, github)->click(); settle();
  CHECK(window.tabCount() == closedCount + 1);
  // Different saved destinations on one site keep independent identities.
  const QUrl anchorA(QStringLiteral("https://github.example/#one")), anchorB(QStringLiteral("https://github.example/#two"));
  CHECK(profile.addQuickAccess(anchorA, QStringLiteral("One"), QStringLiteral("gecko")));
  CHECK(profile.addQuickAccess(anchorB, QStringLiteral("Two"), QStringLiteral("gecko")));
  pin(&window, anchorA)->click(); settle();
  auto *one = window.currentEngineView();
  CHECK(one && one->url() == anchorA);
  pin(&window, anchorB)->click(); settle();
  CHECK(window.currentEngineView() != one && window.currentEngineView()->url() == anchorB);
  const int anchoredCount = window.tabCount();
  pin(&window, anchorA)->click(); settle();
  CHECK(window.currentEngineView() == one && window.tabCount() == anchoredCount);
  std::cout << "PASS saved site rows, lazy in-place pages, repeated clicks, layout changes, adoption, unpinning and session restore\n";
}
