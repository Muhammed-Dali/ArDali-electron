#ifndef BROWSER_WINDOW_H_
#define BROWSER_WINDOW_H_

#include <functional>
#include <QJsonArray>
#include <QJsonObject>
#include <memory>
#include <QFrame>
#include <QCache>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QList>
#include <QMainWindow>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <optional>

class QSettings;
class QShortcut;

namespace dalinira::window_chrome {
class CaptionButton;
}

// `geometry` made to fit the screens whose available areas are `areas` (primary
// first). Unchanged when it lies entirely inside their union, even when it (or
// its title strip) spans several screens. Otherwise shrunk only where larger
// than the area it overlaps most and moved the least needed to fit inside it,
// so its title strip is visible; unchanged when that area is empty.
QRect windowGeometryFittingAreas(const QRect &geometry, const QList<QRect> &areas,
                                 const QSize &minimum = QSize());

// The resize edges of a frameless window for a pointer at `pos` (window
// coordinates), within a 6px margin; none when maximized or full screen.
Qt::Edges windowResizeEdges(const QSize &size, const QPoint &pos, Qt::WindowStates state);

namespace dalinira::core {
class INavigationCandidateProvider;
}

namespace dalinira::desktop_tabs {
class FindBarWidget;
}

namespace dalinira::engine {
class GeckoBackend;
class EngineView;
class GeckoEngineView;
}

namespace dalinira::webapp {
class WebAppPanelHost;
class WebAppQuickLauncher;
}

namespace dalinira::layout {
class BookmarkBarController;
class BrowserLayoutController;
class BrowserSidePanel;
class BrowserSidePanelController;
class NavigationControlsController;
struct SidePanelQuickAccessItem;
enum class BrowserLayoutMode;
}

#include "audio/audio_effects_page.h"
#include "audio/web_audio_effects_controller.h"
#include "core/browser_policy.h"
#include "core/browser_profile_service.h"
#include "core/web_app_installer.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_group_model.h"
#include "downloads/media_download_page.h"
#include "downloads/media_download_service.h"
#include "downloads/local_media_routing.h"
#include "downloads/media_platform_registry.h"
#include "engine/engine_capabilities.h"
#include "eq/eq_preset_page.h"
#include "eq/eq_preset_repository.h"
#include "passwords/lang_password_page.h"
#include "pulse/pulse_toolbar_button.h"
#include "pulse/song_finder_page.h"
#include "pulse/song_finder_settings.h"
#include "pulse/song_recognition_service.h"
#include "session/session_store.h"
#include "settings/settings_page.h"
#include "translate/page_translator.h"
#include "translate/translate_bubble_popup.h"
#include "site_permission_prompt_bubble.h"
#include "site_controls_bubble.h"
#include "tor/tor_browser_service.h"
#include "tor/tor_ui_widgets.h"

struct TabSessionPermissionKey {
  uint64_t tabId = 0;
  QString canonicalOrigin;
  QString permissionKey;

  bool operator==(const TabSessionPermissionKey &other) const {
    return tabId == other.tabId && canonicalOrigin == other.canonicalOrigin && permissionKey == other.permissionKey;
  }
};

inline size_t qHash(const TabSessionPermissionKey &key, size_t seed = 0) {
  return qHash(key.tabId, seed) ^ qHash(key.canonicalOrigin, seed) ^ qHash(key.permissionKey, seed);
}


class BookmarkBarReorder;
class BookmarksLibrary;
class CredentialVaultManager;
class SongFinderSettingsPage;
class TranslateService;
class QLineEdit;
class QDialog;
class QCompleter;
class QStandardItemModel;
class QStackedWidget;
class QToolButton;
class QToolBar;
class QProgressBar;
class TabHoverCard;
class DownloadUiModel;
class DownloadPopup;
class LangPasswordPopup;
class LangPasswordInlineKey;
class DownloadToolbarButton;

namespace dalinira::desktop_tabs {
class TabStripWidget;
class TabSearchPopup;
class TabGroupPopup;
class TabGroupLauncherPopup;
} // namespace dalinira::desktop_tabs

struct BrowserServices {
  std::shared_ptr<BrowserProfileService> privateProfileOwner;
  BrowserProfileService *profileService = nullptr;
  TabManager *tabManager = nullptr;
  const BrowserPolicy *policy = nullptr;
  SessionStore *sessionStore = nullptr;
  WebAudioEffectsController *audioEffects = nullptr;
  EqPresetRepository *eqPresetRepo = nullptr;
  SongRecognitionService *songRecognition = nullptr;
  SongFinderSettings *songFinderSettings = nullptr;
  MediaDownloadService *mediaDownload = nullptr;
  dalinira::tor::TorBrowserService *torService = nullptr;
};

// Authoritative tab state held within a BrowserWindow.
// INVARIANT (Dual-Identity Tab Model):
// - `id` (uint64_t): Window-scoped monotonic identifier for fast tab strip
//   lookup, tab drag/transfer routing, and TabSessionPermission grants.
// - `uuid` (QUuid): Global application-scoped identifier matching
//   TabManager::TabRecord::id and TabPerformanceManager tracking across windows.
struct BrowserTabInfo {
  uint64_t id = 0;
  QUuid uuid;
  QString title;
  QUrl url;
  QIcon icon;
  QString faviconHost;  // Host whose favicon state `icon` holds: its real favicon, or the engine reported none.
  QPointer<QWidget> content;
  QPointer<dalinira::engine::EngineView> engineView;
  bool isInternal = false;
  QString internalId;
  std::optional<QUuid> groupId;
  QUrl expectedTypedUrl;
  bool activeCamera = false;
  bool activeMicrophone = false;
  bool isPinned = false;
  // Saved site represented by this live tab in the sidebar (independent of
  // the current URL, which can navigate within/away from that site).
  QUrl quickAccessUrl;
  bool translationOffered = false;
  // The current page's own favicon reached the tab (reset per load).
  bool pageIconReported = false;
  // Set by login-capture-v1 when the current top-level HTTPS document contains
  // a conservative login form; automatically stale once documentId changes.
  QString loginFormDocumentId;
  QString loginFormOrigin;
  QPointer<PageTranslator> translator;
  bool isLoading = false;
  // Set when the UI language changed while this New Tab was in the
  // background (and possibly frozen by tab sleep); reloaded on activation.
  bool pendingLanguageReload = false;
  // M3-B8 Phase 1e: a stand-in for a Gecko tab carried by a drag gesture (or
  // waiting for its live move after the drop). It has no page of its own,
  // is never saved or managed, and only the drag transaction moves or removes it.
  bool isTransferProxy = false;
  bool transferPending = false;  // dropped: the live tab's move is in progress
  // F6 Tor isolation: true only for tabs isolated in the separate Tor session.
  bool isTor = false;
  // Installed platform represented by this view inside a Web App window.
  std::optional<dalinira::core::InstalledWebApp> webApp;
  QIcon webAppIcon;
};

class BrowserWindow : public QMainWindow {
  Q_OBJECT
public:
  explicit BrowserWindow(const BrowserServices &services = {},
                         bool isCaptureShell = false,
                         QWidget *parent = nullptr);
  ~BrowserWindow() override;

  const BrowserServices &services() const { return services_; }

  // Tab management
  // activate=false opens a background tab: the current tab stays selected,
  // visible and focused (the link menu's "Open link in new tab").
  int addNewTab(const QUrl &url = QUrl(QStringLiteral("dalinira://newtab/")),
                int insertIndex = -1, bool initiallyPinned = false,
                const QString &initialTitle = QString{}, bool activate = true);
  // Opens a new tab using the user's configured New Tab preference
  // (DaliNira Home, Blank Page, or Custom URL).
  int openConfiguredNewTab(int insertIndex = -1);
  int addInternalTab(QWidget *page, const QString &title, const QIcon &icon,
                     const QString &internalId, int insertIndex = -1);
  // A browser page the user opened from the UI (Settings, Downloads, ...):
  // takes the place of an unused New Tab in front, else opens a new tab.
  int openInternalTab(QWidget *page, const QString &title, const QIcon &icon,
                      const QString &internalId);
  // The active tab when it is a New Tab the user has not used (no history,
  // not loading, pinned or being moved), which a browser page may replace;
  // -1 otherwise.
  int reusableNewTabIndex() const;
  // Closes the tab once its page allows it (see EngineView::requestClose).
  void closeTab(int index);
  void restoreLastClosedTab();
  void switchTab(int index);
  void moveTab(int fromIndex, int toIndex);

  // Tab drag transfer. A Gecko tab (tab-move-v1) moves
  // asynchronously: true means the move started; the tab stays here until
  // the Gecko host confirmed it, then the same live view moves to
  // `destination`. A refused or failed move leaves it here (and closes a
  // destination window that is still empty).
  bool transferTabTo(uint64_t tabId, BrowserWindow *destination,
                     int targetIndex);
  void adoptTab(BrowserTabInfo info, int targetIndex);
  int findIndexByTabId(uint64_t tabId) const;
  // Whether the tab's page can move to another window: a Gecko tab only with
  // a host of tab-move-v1, and not while it moves, closes or is crashed.
  bool canMoveTabToAnotherWindow(uint64_t tabId) const;
  // Whether a tab drag gesture can carry it to another window. Drags need
  // the move to finish at once, which a Gecko tab cannot: never Gecko.
  bool canDragTabToAnotherWindow(uint64_t tabId) const;
  // A Gecko tab move involving this window is in progress.
  bool hasPendingTabTransfer() const { return pendingTransfers_ > 0; }
  // The tab drag controller's delegates (detached windows, transfers,
  // reorders) and the end of a Gecko tab's drag (Phase 1e: the drop commits
  // its one live move). main.cpp installs them once; tests too.
  static void installTabDragDelegates();
  // Applies an appearance theme ("system"/"light"/"dark") to the application
  // palette and restyles every browser window's chrome (Settings, onboarding,
  // live OS color-scheme changes).
  static void applyAppearanceToAllWindows(const QString &themeString);
  int indexOfEngineView(const dalinira::engine::EngineView *view) const;
  uint64_t findTabIdByIndex(int index) const;

  // Tab Context Menu & Actions
  void onTabContextMenuRequested(int index, const QPoint &globalPos);
  void toggleTabPin(int index);

  // Tab sleeping (the shared memory saver, TabPerformanceManager).
  bool sleepTabAt(int index);
  int sleepOtherTabs(int index);
  void setNeverSleepSite(int index, bool neverSleep);
  bool isTabSleeping(int index) const;
  // Wakes a sleeping tab in place, through the same path as activating it.
  bool wakeTabAt(int index);
  void showSleepingTabsManager();
  // The tab context menu's "Uyku / Bellek" submenu; its actions follow the
  // tab's real lifecycle state.
  void populateTabSleepMenu(QMenu *sleepMenu, int index);
  // The shared resource model of a tab (lifecycle, memory, CPU), as the hover
  // card shows it.
  dalinira::TabResourceSnapshot tabResourceSnapshot(int index) const;
  void closeOtherTabs(int index);
  void closeTabsToRight(int index);
  BrowserWindow *openNewWindow(const QUrl &url = QUrl());
  // A further window the user opens (New Window, a link or popup in a new
  // window, a moved or detached tab): deleted when it is closed, so its tabs'
  // pages end with it, as for the first window.
  // `origin`, when given, is the window the user opened this one from: the new
  // window takes its normal size, cascaded by 24px within the screen, and is
  // maximized only if the origin is.
  static BrowserWindow *createWindow(const BrowserServices &services,
                                     const BrowserWindow *origin = nullptr);
  void placeRelativeTo(const BrowserWindow *origin);
  // The one persistence path for the window's size and state
  // (browser/mainWindowGeometry): restore clamps a saved normal geometry to
  // the available screen; save skips minimized windows.
  // `key`: another saved geometry (a web app window's), else the browser's.
  void restoreSavedWindowGeometry(QSettings &settings, const QString &key = QString());
  void saveWindowGeometry(QSettings &settings) const;
  BrowserWindow *openIncognitoWindow(const QUrl &url = QUrl());

  // Installed web apps (web-app-v1): the app's own window, with the app's
  // icon and name in a slim title bar instead of tabs and an address bar. It
  // shows the app's one page in the normal profile (same blocker, logins and
  // site settings); a new tab, a page-opened tab or a browser page goes to a
  // normal browser window instead. Its tab is never part of the saved
  // session. An app that already has a window is brought to the front.
  static BrowserWindow *openWebAppWindow(const BrowserServices &services,
                                         const dalinira::core::InstalledWebApp &app,
                                         const QUrl &page = QUrl(), bool *created = nullptr);
  bool isWebAppWindow() const { return webApp_.has_value(); }
  const std::optional<dalinira::core::InstalledWebApp> &installedWebApp() const { return webApp_; }
  // How a web app window gets a normal browser window when none is open
  // (main.cpp: the startup window, session restored when `urls` is empty).
  using BrowserWindowOpener = std::function<BrowserWindow *(const QList<QUrl> &urls)>;
  static void setBrowserWindowOpener(BrowserWindowOpener opener);
  // A visible normal (not private, not web app) browser window of this
  // profile, the active one first; nullptr without one.
  static BrowserWindow *findBrowserWindow(const BrowserProfileService *profile);
  // Opens `url` in a normal browser window (opened first when none is) and
  // brings that window to the front.
  void openInBrowserWindow(const QUrl &url);

  bool isIncognito() const {
    return services_.privateProfileOwner != nullptr ||
           (services_.profileService && services_.profileService->isPrivate());
  }
  // F6 Tor UI & service isolation helpers.
  dalinira::tor::TorBrowserService *torService() const;
  dalinira::tor::TorToolbarButton *torButton() const { return torButton_; }
  dalinira::tor::TorTabBanner *torBanner() const { return torBanner_; }
  bool isActiveTabTor() const;
  int openTorTab(const QUrl &url = QUrl());
  dalinira::engine::GeckoBackend *torGeckoBackend() const;
  void updateTorTabVisuals();
  // Whether local search/history data belongs to this window's profile.
  bool usesPersistentProfile() const {
    return services_.profileService && !isIncognito();
  }
  void showBookmarkContextMenu(const QUrl &url, const QString &title, const QPoint &globalPos);
  void showLinkContextMenu(const QUrl &linkUrl, const QString &linkText, const QPoint &globalPos);
  void showSelectionContextMenu(const QString &selectedText, const QPoint &globalPos);
  void showPageContextMenu(const QPoint &globalPos);
  // A page text field's edit menu; its commands go back to `view`.
  void showEditableContextMenu(dalinira::engine::EngineView *view, int editFlags, const QPoint &globalPos);

  // Whether a web page may run its own JavaScript: the JavaScript setting and
  // the site's "block scripts" policy.
  bool pageScriptsAllowed(const QUrl &url) const;

  // Shared browser actions behind the configurable keyboard shortcuts
  // (KeyboardShortcutService ids). The window holds exactly one QShortcut per
  // action and rebinds it in place.
  bool triggerBrowserAction(const QString &actionId);
  QShortcut *shortcutForAction(const QString &actionId) const { return actionShortcuts_.value(actionId); }
  // The key hint a menu item shows for an action ("\tCtrl+H"), empty without one.
  static QString shortcutMenuHint(const QString &actionId);
  // Appends that hint to a menu item's text.
  static void addShortcutHint(QAction *action, const QString &actionId);
  void saveCurrentPage();
  void viewCurrentPageSource();

  void showFindBar();
  void hideFindBar();
  void printCurrentPage();
  void printCurrentPageToPdf();
  void captureVisiblePage();
  void showReaderMode();
  // Page (element) fullscreen: hides the browser chrome and fullscreens the
  // window, or restores both.
  // `owner` is the page that asked; closing its tab leaves fullscreen.
  void setPageFullScreen(bool on, QWidget *owner = nullptr);

  dalinira::desktop_tabs::TabStripWidget *tabStrip() const { return tabStrip_; }
  // Height of the window-level title-drag zone: the visible header row (the
  // tab strip row, or the slim header in side-panel mode).
  int titleDragZoneHeight() const;
  int tabCount() const { return tabs_.size(); }
  int sleepingTabCount() const;
  int totalDownloadCount() const;
  DownloadUiModel *downloadUiModel() const { return downloadUiModel_; }
  TabManager *tabManager() const { return services_.tabManager; }
  const BrowserTabInfo &tabInfo(int index) const { return tabs_[index]; }
  const QVector<BrowserTabInfo> &allTabs() const { return tabs_; }
  dalinira::engine::EngineView *currentEngineView() const;
  // Whether the current tab's engine implements `capability`. Shared UI
  // disables or hides an action the engine lacks instead of doing nothing.
  bool currentEngineSupports(dalinira::engine::EngineCapability capability) const;
  // Enables `action` when `enabled` and the engine implements `capability`;
  // an action the engine lacks stays visible but disabled, saying why.
  void enableForEngine(QAction *action, dalinira::engine::EngineCapability capability, bool enabled) const;
  // The page menus' "Inspect", added only where developer tools exist.
  void addInspectAction(QMenu &menu);
  void showContentContextMenu(std::unique_ptr<QMenu> menu, const QPoint &globalPos);
  void closeActiveContentContextMenu();
  // Reloads the shown page once, on the next turn, after a blocker or privacy
  // policy change (coalesces the shield's and the automatic reload request).
  void scheduleProtectionReload();
  bool protectionReloadPending_ = false;
  QPointer<QMenu> activeContentContextMenu_;
  // What "Save page as" needs: PageSave, or PrintToPdf on engines where it
  // saves a PDF instead (saveCurrentPage).
  dalinira::engine::EngineCapability savePageCapability() const;
  QUrl currentTabUrl() const;
  QString currentTabTitle() const;
  bool currentTabAudible() const;
  QUrl currentActiveWebUrl() const;

  // The engine workspace this window's tabs belong to ("gecko", SessionStore).
  dalinira::engine::EngineType currentWorkspaceEngine() const { return currentWorkspaceEngine_; }
  QString currentEngineScope() const;

  QString currentSearchEngine() const;
  void navigateFromUserInput(const QString &rawInput, const QString &searchEngine = QString{});
  // Loads an already-resolved URL in the current tab (a new tab only when the
  // current tab is an internal Qt page).
  void navigateCurrentTab(const QUrl &url, bool typed = false);
  // Bookmark/quick-access activation: current tab unless `newTab` is requested.
  void openBookmarkUrl(const QUrl &url, bool newTab);
  // A search suggestion is the final query; navigates to its search URL once.
  void activateSearchSuggestion(const QString &query);
  dalinira::core::INavigationCandidateProvider *candidateProvider() const { return candidateProvider_.get(); }
  void requestEngineNewTabSuggestions(dalinira::engine::EngineView *view, const QString &query, int requestId);
  // Gecko's New Tab: the same suggestion rows, rules and privacy checks, as
  // data for the host's fixed New Tab module (no page script is run).
  using NewTabSuggestionDelivery = std::function<void(int requestId, const QString &query, const QJsonArray &rows)>;
  void requestEngineNewTabSuggestions(dalinira::engine::EngineView *view, const QString &query, int requestId,
                                      NewTabSuggestionDelivery deliver);
  void setSearchEngine(const QString &engine);
  void syncNewTabViews();
  void onEngineFaviconLoaded(const QUrl &pageUrl, const QIcon &icon);
  void handleFrequentSitesCommand(const QString &op, const QUrl &url, const QString &engine = QString{}, const QString &name = QString{}, const QString &original = QString{});
  void handleEngineInternalNavigation(dalinira::engine::EngineView *sourceView,
                                      const QUrl &url);
  void handleEngineNewTabBackgroundCommand(dalinira::engine::EngineView *sourceView,
                                           const QString &command);
  void updateSearchEngineIcon();
  void toggleTabSearchPopup();

  // Tab Groups
  dalinira::desktop_tabs::TabGroupModel *groupModel() const { return groupModel_; }
  void toggleTabGroupLauncher();
  void createNewTabGroupWithNewTab();
  void createGroupFromExistingTab(uint64_t tabId);
  void showTabGroupPopup(const QUuid &groupId, const QPoint &globalPos = QPoint());
  void addTabToGroup(const QUuid &groupId);
  void moveGroupToNewWindow(const QUuid &groupId);
  void closeTabGroup(const QUuid &groupId);
  void ungroupTabs(const QUuid &groupId);
  void deleteTabGroup(const QUuid &groupId);
  std::optional<dalinira::desktop_tabs::TabGroup> groupForTab(uint64_t tabId) const;

  // Feature page navigations
  void showOnboarding();
  void finishOnboarding();
  void showSettings(
      SettingsPage::Category category = SettingsPage::Category::Startup);
  void showPasswords();
  void showLangPassword(LangPasswordPage::Section section);
  void toggleLangPasswordPopup();
  void fillCurrentPageFromVault();
  void fillCurrentPageFromVaultRecord(const QString &recordId);
  void showAudioEffects();
  void showEqPresetBrowser();
  void showSongFinder();
  void showSongFinderSettings();
  void showMediaDownloads(const QUrl &sourceUrl = {},
                          bool analyzeImmediately = false);
  void openLocalMedia(const LocalMediaOpenRequest &request);
  void showTranslatePopup();
  void dismissTranslateBubble();
  QPoint translateBubbleAnchorPos() const;
  void repositionTranslateBubble();
  bool isInsideTranslateBubble(QWidget *target, const QPoint &globalPos) const;
  void updateTranslateActionVisibility();
  // web-app-v1: the address bar's "Install" button for an installable page.
  void updateInstallAppAction();
  void showWebAppPopup();
  void dismissWebAppPopup();
  void refreshWebAppPopupTheme();
  void refreshWebAppActionsForProfile(QDialog *keep = nullptr);
  void repositionWebAppPopup();
  void reopenTabInWebApp(const dalinira::core::InstalledWebApp &app, uint64_t tabId, const QUrl &url);
  QWidget *webAppActionAnchor() const;
  void showZoomPopup();
  void changeCurrentZoom(qreal delta);
  void setCurrentZoom(qreal factor);
  void showMainMenu();
  void showHistoryMenu();
  void showDownloadsMenu();
  void toggleCurrentBookmark();
  void renderBookmarks();
  void showBookmarksLibrary();
  void editBookmark(const QUrl &url, const QString &title = QString{});
  void populateBookmarkFolderMenu(QMenu *menu, const QString &folder);
  void populateBookmarkLocationsMenu(QMenu *menu);
  QIcon bookmarkFavicon(const QUrl &url) const;
  void requestBookmarkFavicon(const QUrl &url, std::function<void(const QIcon &)> callback);
  void fetchFaviconFromNetwork(const QUrl &url, std::function<void(const QIcon &)> callback);
  void updateBookmarkIconsForUrl(const QUrl &url, const QIcon &icon);
  bool isCurrentTabNewTab() const;
  void updateBookmarkBarVisibility();
  void toggleBookmarkBar();
  QToolBar *bookmarkBar() const { return bookmarkBar_; }
  dalinira::layout::BookmarkBarController *bookmarkBarController() const { return bookmarkBarController_; }
  // The bookmarks bar preference (mode and floating options) was changed:
  // every window and every open Settings page follows it at once.
  static void applyBookmarkBarModeToAllWindows();
  // Keyboard access to the bar (reveals the floating one); false where the
  // current mode and page show no bar.
  bool focusBookmarkBar();

  bool isCurrentTabLoading() const;
  void updateReloadStopButton(bool isLoading);

public slots:
  void onBackClicked();
  void onForwardClicked();
  void onReloadOrStopClicked();
  void onHomeClicked();

public:

  // Layout mode management
  void applyLayoutMode(dalinira::layout::BrowserLayoutMode mode);
  dalinira::layout::BrowserLayoutMode currentLayoutMode() const;
  void updateSidePanelTabs();
  QVector<dalinira::layout::SidePanelQuickAccessItem> refreshSidePanelQuickAccess();
  void refreshSidePanelBookmarks();
  void activateQuickAccessSite(const QUrl &url);
  QUrl currentQuickAccessSite() const;
  // Feeds the side panel's auto-hide: New Tab active, active tab loading.
  void updateSidePanelAutoHide();
  // The docked panel's glass shows the active New Tab page's background.
  void scheduleSidePanelBackdrop();
  // The "Auto-hide side tabs" preference, applied to every window at once.
  static void applySidePanelAutoHideToAllWindows(bool enabled);
  // Back/forward/reload/add-site/main menu: the side panel's top bar in side
  // layouts, the toolbar in the classic layout (never both).
  void placeNavigationControls(bool inSidePanel);
  bool navigationInSidePanel() const;
  dalinira::layout::BrowserLayoutController *layoutController() const { return layoutController_; }
  QIcon tabIconForRecord(const BrowserTabInfo &info) const;

  // Tab-scoped session permission management
  void clearTabSessionPermissions(uint64_t tabId);
  void clearTabSessionPermissionsForOrigin(uint64_t tabId, const QString &canonicalOrigin);
  void clearAllTabSessionPermissionsForOrigin(const QString &canonicalOrigin);
  void grantTabSessionPermission(uint64_t tabId, const QString &canonicalOrigin, const QString &permissionKey);
  bool hasTabSessionPermission(uint64_t tabId, const QString &canonicalOrigin, const QString &permissionKey) const;

  // Site controls & omnibox leading icon
  SiteControlsBubble *siteControlsBubble() const { return siteControlsBubble_.data(); }
  void toggleSiteControlsBubble();
  void dismissSiteControlsBubble();
  bool isInsideSiteControls(QWidget *target, const QPoint &globalPos) const;
  void updateOmniboxLeadingIcon();
  // Built-in engines use bundled icons; custom engines use their cached site icon.
  QIcon searchEngineIconFor(const QString &engineName);
  QAction *omniboxLeadingAction() const { return searchEngineAction_; }
  void setTabActiveMediaForTesting(int tabIndex, bool camera, bool mic);

  // HTTPS by default, after a tab's load finished: a successful upgrade is
  // settled; for a failed one, the http:// URL the tab retries (else empty).
  QUrl httpsUpgradeResult(const QList<QUrl> &urls, bool ok);
  // zapper: uBlock Origin's element zapper (removes clicked elements from
  // the page only, saves nothing) instead of the filter-creating picker.
  void saveSessionNow();
  void restoreSession(const QVector<SavedTab> &savedTabs);
  void ensureInitialTab();
  void openStartupUrl(const QUrl &url);

  QSize restoredSize() const;
  QRect restoredGeometry() const;
  void updateBookmarkButtonState();
  // Gecko actions use the authoritative document, never an uncommitted URL intent.
  QUrl tabActionUrl(int index) const;
  void updateExtensionAction();
  void connectExtensionUpdateNotices();

protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  bool event(QEvent *event) override;
  void closeEvent(QCloseEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;
  void showEvent(QShowEvent *event) override;
  void changeEvent(QEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void moveEvent(QMoveEvent *event) override;
  void hideEvent(QHideEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void mouseDoubleClickEvent(QMouseEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  void mouseReleaseEvent(QMouseEvent *event) override;

private slots:
  void onOmniboxReturnPressed();
  void showOmniboxContextMenu(const QPoint &pos);
  void onMinimizeClicked();
  void onMaximizeRestoreClicked();
  void onCloseWindowClicked();
  void onTabHovered(int index, const QPoint &globalPos, const QRect &globalTabRect);
  void onTabHoverLeave();

private:
  void syncBackgroundTabInsertion();
  // A vertical (side panel) tab's transfer to another window.
  bool transferSidePanelTabTo(uint64_t tabId, BrowserWindow *destination,
                              int targetIndex);
  void setupUi();
  void setupBrowserShortcuts();
  void applyShortcutBindings();
  void refreshShortcutHints();
  QString shortcutTooltip(const QString &labelKey, const QString &actionId) const;
  void setupStyle();
  void setupTabStripSignals();
  void wireEngineViewSignals(dalinira::engine::EngineView *engineView, uint64_t tabId);
  dalinira::engine::GeckoBackend *ensureTorBackend(QString *error);
  int addTorTab(const QUrl &url, const QString &hostTabId, bool activate);
  void wireTorViewSignals(dalinira::engine::GeckoEngineView *view, uint64_t tabId);
  void stopTorTabSession(const QString &reason);
  bool closeTorTabs(bool keepWindowOpen = false);
  // TabManager's tab order for this window follows tabs_.
  void syncTabManagerOrder();
  void updateNavButtons();
  void retranslateUi();
  // Page URL updates never replace text the user is still editing; tab switches force it.
  void updateOmniboxForCurrentTab(bool force = false);
  Qt::Edges calculateEdges(const QPoint &pos) const;
  void updateCursorShape(const QPoint &pos);
  void handleManualResize(const QPoint &globalPos);
  void onThrobberTick();

  BrowserServices services_;
  QHash<QString, QShortcut *> actionShortcuts_;
  QHash<QString, std::function<void()>> browserActions_;
  bool isCaptureShell_ = false;
  bool isMovingTab_ = false;
  bool isSwitchingTab_ = false;
  // Set while addNewTab routes a dalinira:// page (session restore, "open in
  // new tab"): such a page is a tab of its own and never replaces a New Tab.
  bool suppressNewTabReuse_ = false;
  // Moves the tab's widget and native state to `destination` at once.
  bool moveTabTo(int sourceIndex, BrowserWindow *destination, int targetIndex);
  // `proxyId`: the drop's stand-in in `destination`, replaced by the live tab
  // at its position once the host confirmed the move (removed if it failed).
  bool startGeckoTransfer(int sourceIndex, BrowserWindow *destination, int targetIndex, uint64_t proxyId = 0);
  // Phase 1e: a transfer the drag gesture asks for while it is in progress.
  bool dragGeckoTransfer(int index, BrowserWindow *destination, int targetIndex);
  uint64_t insertTransferProxy(const BrowserTabInfo &from, int index);
  BrowserTabInfo takeTransferProxy(int index);
  // Removes a stand-in; a window left with nothing else closes.
  void dropTransferProxy(uint64_t proxyId);
  static void finishGeckoDrag(bool completed);
  void endTabTransfer();
  int pendingTransfers_ = 0;           // Gecko moves out of or into this window
  bool closeAfterTransfers_ = false;   // a close waits for them
  bool adoptingEnginePopup_ = false;  // addNewTab() for a page-opened tab: the engine loads it

  // Web app window (openWebAppWindow).
  int addPageTab(const QUrl &url, int insertIndex, bool initiallyPinned, const QString &initialTitle,
                 bool activate, const dalinira::core::InstalledWebApp *app);
  bool activateWebAppPlatform(const dalinira::core::InstalledWebApp &app, const QUrl &page = {});
  void updateWebAppMediaFocus(const BrowserTabInfo &active);
  const BrowserTabInfo *activeWebAppTab() const;
  void requestTabClose(int index, bool closeWindowAfter);
  void enterWebAppMode(const dalinira::core::InstalledWebApp &app);
  void setupWebAppTitleBar();
  void restrictBrowserActionsForWebApp();
  void updateWebAppTitleBar();
  void showWebAppMenu();
  void applyWebAppTaskbarIdentity();
  // A page-opened tab of the app's page moves on to a normal browser window.
  void moveTabToBrowserWindow(uint64_t tabId);
  // The top-level title of the browser, or the active Web App's name.
  QString windowTitleForPage(const QString &pageTitle) const;
  QString webAppGeometryKey() const;
  std::optional<dalinira::core::InstalledWebApp> webApp_;
  QIcon webAppLaunchIcon_;
  QWidget *webAppTitleBox_ = nullptr;
  QLabel *webAppIconLabel_ = nullptr;
  QLabel *webAppTitleLabel_ = nullptr;
  QLabel *webAppOriginLabel_ = nullptr;
  QToolButton *webAppBackBtn_ = nullptr;
  QToolButton *webAppReloadBtn_ = nullptr;
  QToolButton *webAppMenuBtn_ = nullptr;
  // The floating quick-access button (browser_window_web_app_launcher.cpp).
  void setupWebAppQuickLauncher();
  void applyWebAppQuickLauncherSettings();
  void applyWebAppQuickLauncherBehavior();
  void triggerWebAppQuickItem(const QString &id, QWidget *anchor);
  QString webAppQuickLauncherPositionKey() const;
  // A feature page in the app window's panel ("downloads", "song_recognition",
  // "song_recognition_settings", "sound_effects", "eq_presets").
  // `settingsCategory`: a SettingsPage::Category for "settings" (-1: Web apps,
  // where the Quick Access preferences are).
  void showWebAppPanelPage(const QString &id, const QUrl &mediaUrl = {}, bool analyze = false,
                           int settingsCategory = -1);
  SettingsPage *createSettingsPage(SettingsPage::Category category);
  QPointer<SettingsPage> webAppSettingsPage_;
  // Back inside the open panel (from its first page: closes it).
  bool webAppPanelBack();
  dalinira::webapp::WebAppQuickLauncher *webAppQuickLauncher_ = nullptr;
  dalinira::webapp::WebAppPanelHost *webAppPanel_ = nullptr;
  QPointer<MediaDownloadPage> webAppDownloadsPage_;
  quint64 webAppDownloadRequest_ = 0;
  QPointer<SongFinderPage> webAppSongFinderPage_;
  QPointer<SongFinderSettingsPage> webAppSongSettingsPage_;
  QPointer<AudioEffectsPage> webAppAudioEffectsPage_;
  QPointer<EqPresetPage> webAppEqPresetPage_;
  static BrowserWindowOpener s_browserWindowOpener;
  void closeTabForWindowClose(uint64_t tabId);
  // rememberClosed=false: the tab is not offered by "reopen closed tab" (a
  // New Tab replaced by a browser page).
  void closeTabNow(int index, bool rememberClosed = true, bool keepWindowOpen = false);
  QList<BrowserTabInfo> tabs_;

  dalinira::engine::EngineType currentWorkspaceEngine_ = dalinira::engine::EngineType::Gecko;

  // Frameless Top Bar
  QWidget *topBar_ = nullptr;
  QToolButton *tabSearchBtn_ = nullptr;
  dalinira::desktop_tabs::TabStripWidget *tabStrip_ = nullptr;
  QPointer<TabHoverCard> hoverCard_;
  dalinira::window_chrome::CaptionButton *minBtn_ = nullptr;
  dalinira::window_chrome::CaptionButton *maxBtn_ = nullptr;
  dalinira::window_chrome::CaptionButton *closeBtn_ = nullptr;

  // Navigation Bar & Features
  QWidget *navBar_ = nullptr;
  QToolButton *backBtn_ = nullptr;
  QToolButton *forwardBtn_ = nullptr;
  QToolButton *reloadBtn_ = nullptr;
  QToolButton *homeBtn_ = nullptr;
  QToolButton *bookmarkBtn_ = nullptr;
  QLineEdit *omnibox_ = nullptr;
  QCompleter *suggestionCompleter_ = nullptr;
  QPointer<QAbstractItemView> suggestionPopup_;
  // The address bar's right-click menu is open (or about to open): the
  // suggestion list stays closed meanwhile and does not reopen when the
  // focus returns from the menu.
  bool omniboxMenuOpen_ = false;
  QStandardItemModel *suggestionModel_ = nullptr;
  bool suggestionActivated_ = false;
  QCache<QString, QIcon> suggestionIconCache_{64};

  QJsonArray searchRows(const QString &query, const QStringList &remote) const;
  void updateOmniboxSuggestions(const QString &query);
  // Tab favicon policy: DaliNira icon on internal
  // pages, the page's favicon on web pages, a per-site fallback otherwise.
  // `engineReported`: the icon comes from the engine's icon signal, so a null
  // icon means the page has no favicon. Otherwise null only means "not known
  // yet" and a favicon already shown for the same site is kept (e.g. reload).
  void applyTabFavicon(int idx, const QObject *throbberKey, const QIcon &pageIcon, bool engineReported);
  // Engine-independent New Tab suggestion delivery. Each engine adapter
  // supplies its page object, privacy state, liveness check and JS runner.
  struct NewTabSuggestionTarget {
    QPointer<QObject> owner;
    bool privateMode = true;
    std::function<bool()> isCurrent;
    std::function<void(const QString &)> runScript;
    NewTabSuggestionDelivery deliver;  // set instead of runScript: rows as data
  };
  void deliverNewTabSuggestions(const NewTabSuggestionTarget &target, const QString &query, int requestId);
  void handleEngineSuggestCommand(dalinira::engine::EngineView *sourceView, const QUrl &url);
  void activateSuggestion(const QUrl &url, const QString &text = QString{}, const QString &type = QString{});
  QAction *searchEngineAction_ = nullptr;
  QAction *translateAction_ = nullptr;
  QAction *installAppAction_ = nullptr;
  QPointer<QDialog> webAppPopup_;
  QPointer<BookmarksLibrary> bookmarksLibrary_;
  QToolBar *bookmarkBar_ = nullptr;
  BookmarkBarReorder *bookmarkReorder_ = nullptr;
  dalinira::layout::BookmarkBarController *bookmarkBarController_ = nullptr;
  // Places the bookmarks bar for the mode, the active tab and fullscreen.
  void applyBookmarkBarPresentation();
  QToolButton *appsBtn_ = nullptr;
  QPointer<dalinira::desktop_tabs::TabSearchPopup> tabSearchPopup_;
  dalinira::desktop_tabs::TabGroupModel *groupModel_ = nullptr;
  QPointer<dalinira::desktop_tabs::TabGroupPopup> tabGroupPopup_;
  QPointer<dalinira::desktop_tabs::TabGroupLauncherPopup> tabGroupLauncherPopup_;
  QProgressBar *progressBar_ = nullptr;
  QWidget *bodyContainer_ = nullptr;
  QBoxLayout *bodyLayout_ = nullptr;
  dalinira::layout::BrowserSidePanel *sidePanel_ = nullptr;
  dalinira::layout::BrowserSidePanelController *sidePanelController_ = nullptr;
  dalinira::layout::NavigationControlsController *navigationControls_ = nullptr;
  dalinira::layout::BrowserLayoutController *layoutController_ = nullptr;
  QStackedWidget *pageStack_ = nullptr;


  // Feature buttons in navBar_
  QToolButton *zoomButton_ = nullptr;
  QFrame *zoomPopup_ = nullptr;
  QLabel *zoomPercent_ = nullptr;
  QToolButton *findButton_ = nullptr;
  QToolButton *extensionActionButton_ = nullptr;
  // Last visible uBlock Origin action of a Gecko page: keeps the button on
  // DaliNira's own pages (Lang Password, ...) and gives extension pages
  // (moz-extension://, e.g. the uBO dashboard) the extension's tab icon.
  QJsonObject lastExtensionAction_;
  QIcon extensionTabIcon_;
  QString lastAvailableUboVersion_;
  PulseToolbarButton *pulseButton_ = nullptr;
  DownloadToolbarButton *mediaDownload_ = nullptr;
  DownloadUiModel *downloadUiModel_ = nullptr;
  DownloadPopup *downloadPopup_ = nullptr;
  QToolButton *passwordsBtn_ = nullptr;
  LangPasswordPopup *langPasswordPopup_ = nullptr;
  LangPasswordInlineKey *langPasswordInlineKey_ = nullptr;
  LangPasswordPopup *ensureLangPasswordPopup();
  LangPasswordInlineKey *ensureLangPasswordInlineKey();
  void triggerInlineKeyAutofill();
  bool tabHasActiveLoginForm(int tabIndex, const QString &origin) const;
  QIcon resolveSiteIconForOrigin(int tabIndex, const QUrl &originUrl) const;
  dalinira::tor::TorToolbarButton *torButton_ = nullptr;
  dalinira::tor::TorTabBanner *torBanner_ = nullptr;
  dalinira::tor::TorBrowserService *ownedTorService_ = nullptr;
  QPointer<dalinira::engine::GeckoBackend> torBackend_;
  QToolButton *mainMenuBtn_ = nullptr;

  void updateDownloadToolbar();
  void showDownloadStartedAnimation();
  void resolveActiveMediaPageUrl(const QUrl &fallbackUrl,
                                 std::function<void(const QUrl &)> callback);
  bool downloadAnimationsEnabled() const;

  TranslateBubblePopup *translateBubble_ = nullptr;
  PageTranslator *pageTranslator_ = nullptr;
  QSet<QString> dismissedTranslationOffers_;
  PageTranslator *getOrCreatePageTranslator(int tabIndex);

  QPointer<SitePermissionPromptBubble> permissionBubble_;
  QPointer<SiteControlsBubble> siteControlsBubble_;
  QSet<TabSessionPermissionKey> tabSessionGrants_;
  void updateSiteControlsBubblePosition();
  // The open site controls follow the shown tab: its navigations update them,
  // a page they do not apply to closes them.
  void refreshSiteControlsBubble();
  void updatePermissionBubblePosition();
  // A Gecko page is a foreign X window inside this window: an alien overlay
  // (find bar, permission prompt) would be painted under it. Made native, marked
  // ("daliniraNativeOverlay", which the Gecko surface keeps above the page)
  // and raised.
  void keepOverlayAboveNativePage(QWidget *overlay);
  void updatePermissionProtection();
  void syncTabSleepingIndicator(const QUuid &uuid);
  void resleepRestoredTabs(const QList<uint64_t> &tabIds);
  // M3-B6: a Gecko page's geolocation or notification request, decided by
  // the profile's rules, per-tab session grants and the permission prompt.
  struct GeckoPermissionRequest {
    uint64_t tabId = 0;
    QPointer<dalinira::engine::GeckoEngineView> view;
    QString permissionId;
    SitePermission::PermissionType type = SitePermission::PermissionType::Unsupported;
    QUrl origin;
    QString canonicalOrigin;
  };
  QList<GeckoPermissionRequest> geckoPermissionQueue_;
  std::optional<GeckoPermissionRequest> activeGeckoPermission_;
  QMetaObject::Connection geckoPermissionChoice_;
  void handleGeckoPermissionRequest(uint64_t tabId, dalinira::engine::GeckoEngineView *view,
                                    const QString &permissionId, const QString &kind, const QUrl &origin);
  void cancelGeckoPermissionRequest(const QString &permissionId);
  // Shows the selected tab's next request; hides the prompt of another tab.
  void updateGeckoPermissionPrompt();
  void resolveGeckoPermissionRequest(SitePermissionChoice choice);

  bool resizing_ = false;
  Qt::Edges resizeEdges_{};
  QPoint resizeStartPos_;
  QRect resizeStartGeometry_;
  bool manualMoving_ = false;
  QPoint manualMoveOffset_;
  bool titleMovePending_ = false;
  QPoint titleMovePressPos_;
  bool hasOverrideCursor_ = false;
  Qt::CursorShape currentOverrideShape_ = Qt::ArrowCursor;

  QSize lastNormalSize_{1280, 800};
  QRect lastNormalGeometry_{100, 100, 1280, 800};
  QUrl lastActiveWebUrl_;

  std::unique_ptr<dalinira::core::INavigationCandidateProvider> candidateProvider_;

  QPointer<dalinira::desktop_tabs::FindBarWidget> findBar_;
  void updateFindBarPosition();
  void handleFindRequest(const QString &text, bool forward, bool caseSensitive);
  void handleClearFind();
  void toggleBrowserFullScreen();

  bool isWebFullScreen_ = false;
  QPointer<QWidget> pageFullScreenOwner_;  // the page holding element fullscreen, if any
  Qt::WindowStates windowStateBeforeFullScreen_;
  QRect geometryBeforeFullScreen_;
};

#endif // BROWSER_WINDOW_H_
