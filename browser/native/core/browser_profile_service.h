#pragma once

#include <QObject>
#include <QPointer>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QSettings>
#include <QSet>
#include <QUrl>
#include <QNetworkCookie>

#include <functional>
#include <optional>
#include <memory>

#include "browser_profile_data_provider.h"
#include "engine/engine_download_context.h"
#include "core/site_permission.h"

class SearchSuggestionService;
class QNetworkAccessManager;
class QThread;
class BrowserPolicy;
class NewTabBackgroundStore;
class SiteProtectionService;
class TrackerStatsStore;
class CredentialVaultManager;
class TranslateService;
class GeneralDownloadManager;

struct BrowserDownloadEntry {
  QString fileName;
  QString path;
  QString state;
};

struct ClosedTabEntry {
  QString title;
  QUrl url;
  QDateTime closedAt;
};

struct CustomSearchEngine {
  QString name;
  QString urlTemplate;
};

// The browser profile: its preferences (content settings, site permissions,
// privacy and security, downloads, search), history, bookmarks, New Tab data
// and the browser-wide services (blocker, password vault, translation,
// downloads), independent of an individual tab or window. Gecko enforces the
// page-level parts through its host (GeckoBackend).
class BrowserProfileService final : public QObject, public dalinira::core::IBrowserProfileDataProvider {
  Q_OBJECT
 public:
  BrowserProfileService(const QString &dataDirectory, const BrowserPolicy *policy, QObject *parent = nullptr, bool privateMode = false, QNetworkAccessManager *suggestionNetwork = nullptr);
  ~BrowserProfileService() override;

  NewTabBackgroundStore *newTabBackgroundStore() const;
  SiteProtectionService *siteProtection() const;
  TrackerStatsStore *trackerStats() const;
  CredentialVaultManager *credentialVault() const;
  TranslateService *translateService() const;
  QString dataDirectory() const;
  GeneralDownloadManager *downloadManager() const;

  void handleDownloadRequest(const QUrl &url, const QString &suggestedName, const QString &mimeType, qint64 totalBytes);
  void handleDownloadContext(const dalinira::engine::EngineDownloadContext &context);
  enum class OriginPolicyResult { Allow, Deny, Prompt };
  OriginPolicyResult evaluatePermissionPolicy(const QUrl &origin, SitePermission::PermissionType type) const;
  static QString permissionKeyFromType(SitePermission::PermissionType type);
  static SitePermission::PermissionType permissionTypeFromKey(const QString &key);

  static QString canonicalOrigin(const QUrl &url);
  static bool isPermissibleWebOrigin(const QUrl &url);
  static bool isTrustedInternalScheme(const QUrl &url);

  bool stripsTrackingParameters() const;
  void setStripsTrackingParameters(bool enabled);

  // Enhanced Tracking Protection (Firefox Nightly–aligned Gecko prefs):
  // "standard", "strict" (default: dalinira::privacy::defaultEtpMode()), or "custom".
  QString etpMode() const;
  void setEtpMode(const QString &mode);
  // Custom ETP controls ("all", "pbm_only", "off" for trackers & suspected FP).
  QString etpCustomTrackers() const;
  void setEtpCustomTrackers(const QString &mode);
  bool etpCustomCryptominers() const;
  void setEtpCustomCryptominers(bool enabled);
  bool etpCustomKnownFingerprinters() const;
  void setEtpCustomKnownFingerprinters(bool enabled);
  QString etpCustomSuspectedFingerprinters() const;
  void setEtpCustomSuspectedFingerprinters(const QString &mode);
  // Gecko native HTTPS-Only mode ("off", "pbm_only", "all").
  QString httpsOnlyMode() const;
  void setHttpsOnlyMode(const QString &mode);
  // Global Privacy Control (Sec-GPC: 1) header.
  bool isGlobalPrivacyControlEnabled() const;
  void setGlobalPrivacyControlEnabled(bool enabled);
  // Strict Resist Fingerprinting (privacy.resistFingerprinting + letterboxing).
  // Opt-in stronger anti-fingerprinting with documented site-compatibility tradeoffs.
  bool isStrictResistFingerprintingEnabled() const;
  void setStrictResistFingerprintingEnabled(bool enabled);
  // Bundled standard font set for the Gecko host, one switch per supported
  // mode; takes effect after a host restart. Katı (strict resist
  // fingerprinting on): on by default, an explicit legacy
  // privacy/standardFonts value counts as the choice. Sıkı (ETP strict, Katı
  // off): off by default. Standard/Custom ETP without Katı: never applied.
  bool isStandardFontsKatiEnabled() const;
  void setStandardFontsKatiEnabled(bool enabled);
  bool isStandardFontsSikiEnabled() const;
  void setStandardFontsSikiEnabled(bool enabled);

  bool isAdultContentProtectionEnabled() const;
  void setAdultContentProtectionEnabled(bool enabled);

  bool isPasswordAutofillEnabled() const;
  void setPasswordAutofillEnabled(bool enabled);

  // Permission policies
  QString permissionDefaultPolicy(const QString &permissionKey) const;
  void setPermissionDefaultPolicy(const QString &permissionKey, const QString &policy);
  bool autoRevokeUnusedPermissions() const;
  void setAutoRevokeUnusedPermissions(bool enabled);
  void revokeUnusedPermissionsNow();

  // Customized site behaviors / exceptions
  QStringList allowedOrigins(const QString &permissionKey) const;
  QStringList deniedOrigins(const QString &permissionKey) const;
  bool addSitePermissionRule(const QString &permissionKey, const QString &origin, bool allow);
  bool removeSitePermissionRule(const QString &permissionKey, const QString &origin);
  bool hasSitePermissionRule(const QString &permissionKey, const QString &origin) const;

  // Request display mode ("collapsed", "quiet", "expanded")
  QString requestDisplayMode(const QString &permissionKey) const;
  void setRequestDisplayMode(const QString &permissionKey, const QString &mode);

  // Preferred audio input device
  QString preferredAudioInputDevice() const;
  void setPreferredAudioInputDevice(const QString &deviceName);

  // Content settings
  QString cookiePolicy() const;
  // Gives the engine, which enforces cookies in its own store, this
  // profile's cookie policy. Called on every policy change; call it once
  // more after registering the engine backend. Private profiles leave the
  // shared engine policy alone.
  void applyEngineCookiePolicy();
  void setCookiePolicy(const QString &policy);
  bool isJavascriptEnabled() const;
  void setJavascriptEnabled(bool enabled);
  bool isAutoLoadImagesEnabled() const;
  void setAutoLoadImagesEnabled(bool enabled);
  bool arePopupsAllowed() const;
  void setPopupsAllowed(bool allowed);
  bool isSoundAllowed() const;
  void setSoundAllowed(bool allowed);
  // Autoplay policy ("allow", "block_audio", "block_all"), separate from sound permission.
  QString autoplayPolicy() const;
  void setAutoplayPolicy(const QString &policy);
  bool openPdfInBrowser() const;
  void setOpenPdfInBrowser(bool enabled);
  bool isProtectedContentEnabled() const;
  void setProtectedContentEnabled(bool enabled);
  QString insecureContentPolicy() const;
  void setInsecureContentPolicy(const QString &policy);
  QString siteDataPolicy() const;
  void setSiteDataPolicy(const QString &policy);
  bool isJsOptimizationEnabled() const;
  void setJsOptimizationEnabled(bool enabled);
  bool isAutoFullscreenAllowed() const;
  void setAutoFullscreenAllowed(bool allowed);

  QString configuredDownloadDirectory() const;
  void setDownloadDirectory(const QString &directory);
  bool asksDownloadLocation() const;
  // A private window's profile: its downloads follow `source`'s download
  // folder and "ask where to save" setting (read only, never written there).
  void setDownloadSettingsSource(BrowserProfileService *source);
  void setAsksDownloadLocation(bool enabled);
  // True when the running Gecko host exposes safe API-backed profile-wide data
  // clearing and site-storage inspection (privacy-data-v1).
  bool supportsProfileWideDataClearing() const;
  void querySiteDataUsage(std::function<void(bool ok, const QJsonObject &data, const QString &error)> done);
  void clearBrowsingData(bool cookies, bool siteData, bool cache, const QString &timeRange,
                         std::function<void(bool ok, const QJsonObject &data, const QString &error)> done);
  void clearSiteDataScoped(const QString &host, bool cookies, bool siteData, bool cache,
                           std::function<void(bool ok, const QJsonObject &data, const QString &error)> done);
  void clearHttpCache();
  void clearCookies();
  int cookiesCountForHost(const QString &host) const;
  void clearCookiesForHost(const QString &host);

  // The profile's saved per-site decisions (allowed and denied origins).
  QList<SitePermission> sitePermissions() const;
  bool resetSitePermission(const QUrl &origin, SitePermission::PermissionType type);
  void resetAllSitePermissions();

  void recordHistory(const QUrl &url, const QString &title = QString{}, bool isTyped = false, const QString &engine = QString{});
  struct HistoryImportEntry {
    QUrl url;
    QString title;
    QDateTime visitedAt;
    int visitCount = 1;
    int typedCount = 0;
  };
  void importHistoryEntries(const QList<HistoryImportEntry> &entries,
                            const QString &engine = QString{});
  bool updateHistoryTitle(const QUrl &url, const QString &title);
  QList<BrowserHistoryEntry> recentHistory() const override;
  QList<BrowserFrequentSite> frequentSites(int limit = 6) const override;
  QList<BrowserFrequentSite> frequentSites(int limit, const QString &engine) const override;
  QString profilePath() const override { return dataDirectory(); }
  QStringList hiddenFrequentSites() const override;
  QStringList hiddenFrequentSites(const QString &engine) const override;
  bool hideFrequentSite(const QUrl &url) override;
  bool hideFrequentSite(const QUrl &url, const QString &engine) override;
  bool restoreHiddenFrequentSites() override;
  bool restoreHiddenFrequentSites(const QString &engine) override;
  bool isFrequentSiteHidden(const QUrl &url, const QString &engine = QString{}) const;

  struct QuickAccessItem {
    QUrl url;
    QString title;
  };
  QList<QuickAccessItem> quickAccessItems(const QString &engine = QString{}) const;
  QList<QUrl> quickAccess(const QString &engine = QString{}) const override;
  bool isQuickAccess(const QUrl &url, const QString &engine = QString{}) const override;
  bool addQuickAccess(const QUrl &url, const QString &title = QString{}, const QString &engine = QString{}) override;
  bool removeQuickAccess(const QUrl &url, const QString &engine = QString{}) override;
  bool toggleQuickAccess(const QUrl &url, const QString &title = QString{}, const QString &engine = QString{});
  // Moves a New Tab shortcut to `toIndex` (clamped) in the engine's order.
  bool moveQuickAccess(const QUrl &url, int toIndex, const QString &engine = QString{});
  void recordSearch(const QString &query);
  QStringList recentSearches(const QString &query = QString{}, int limit = 8) const;
  bool removeSearchHistory(const QString &query);
  bool removeSuggestion(const QString &type, const QString &text, const QUrl &url);
  void clearSearchHistory();
  void clearHistory();
  void clearHistorySince(const QDateTime &sinceUtc);

  QList<BrowserDownloadEntry> recentDownloads() const;
  int recentDownloadCount() const override;
  QList<BrowserDownloadEntry> nativeDownloads() const;

  QList<BrowserHistoryEntry> searchHistory(const QString &query, int maxResults = 100) const;
  bool removeHistoryEntry(const QUrl &url, const QDateTime &visitedAt = QDateTime{});
  bool removeHistoryEntriesForUrl(const QUrl &url);

  void rememberClosedTab(const QUrl &url, const QString &title);
  bool hasClosedTabs() const;
  std::optional<ClosedTabEntry> takeMostRecentClosedTab();
  const QList<ClosedTabEntry> &closedTabs() const;
  std::optional<ClosedTabEntry> takeClosedTab(int index);

  SearchSuggestionService *searchSuggestions() const;
  void setSearchSuggestionsEnabled(bool enabled);
  void setTorSession(bool enabled);
  bool isTorSession() const { return torSession_; }

  bool isPrivate() const { return privateMode_; }
  QString searchEngine() const override;
  // Exact stored identifier; Gecko must reject unsupported legacy aliases.
  QString configuredSearchEngineId() const;
  void setSearchEngine(const QString &engine);
  QList<CustomSearchEngine> customSearchEngines() const;
  bool saveCustomSearchEngine(const QString &name, const QString &urlTemplate,
                              const QString &previousName = QString{});
  bool removeCustomSearchEngine(const QString &name);
  QUrl searchUrlForEngine(const QString &engine, const QString &query) const;
  static bool isValidSearchTemplate(const QString &urlTemplate);

  QList<QUrl> bookmarks() const override;
  bool isBookmarked(const QUrl &url) const;
  bool toggleBookmark(const QUrl &url);

  struct BookmarkItem {
    QString title;
    QUrl url;
    QString folder;
    QDateTime dateAdded;
    QStringList tags;
  };
  // Folder paths start with one stable location: toolbar, menu or other.
  static QStringList bookmarkRoots();
  static QString bookmarkFolderLabel(const QString &folder);
  bool updateBookmark(const QUrl &original, const QUrl &url, const QString &title,
                      const QString &folder, const QStringList &tags);
  bool moveBookmark(const QUrl &url, int index);
  QList<BookmarkItem> bookmarkItems() const;
  bool addBookmark(const QUrl &url, const QString &title = QString{}, const QString &folder = QString{});
  bool removeBookmark(const QUrl &url);
  bool createBookmarkFolder(const QString &folderName);
  bool removeBookmarkFolder(const QString &folderName, bool deleteContents = true);
  bool moveBookmarkToFolder(const QUrl &url, const QString &targetFolder);
  bool renameBookmarkFolder(const QString &oldName, const QString &newName);
  QStringList bookmarkFolders() const;
  QString exportBookmarksToHtml() const;
  int importBookmarksFromHtml(const QString &htmlContent);

  // Onboarding status
  bool isOnboardingCompleted() const;
  void setOnboardingCompleted(bool completed);
  int onboardingCurrentStep() const;
  void setOnboardingCurrentStep(int step);

  QString secureDnsMode() const;
  void setSecureDnsMode(const QString &mode);
  QString secureDnsTemplate() const;
  void setSecureDnsTemplate(const QString &templateUrl);
  void applySecureDnsSettings();

  // The Privacy & Security page's "Restore defaults": every privacy/security
  // configuration preference of that page back to its default
  // (dalinira::privacy::resettablePreferenceKeys() removed, the global
  // site-protection switches stored at their defaults), with the usual change
  // signals so live consumers and the page update. Never touches user or
  // per-site data: passwords, bookmarks, history, cookies and site data,
  // downloads, uBlock Origin, site permissions and per-site exceptions, the
  // DoH resolver address, proxy settings.
  struct PrivacyResetResult {
    QStringList removedKeys;              // browser-preferences.ini keys that were stored
    QStringList changedSiteProtection;    // site-protection.ini switches that changed
    bool resistFingerprintingChanged = false;
    bool standardFontsWantedChanged = false;
    bool standardFontsWantedAfter = false;
    // A reset value the running Gecko host only fully applies after a
    // restart (strict resist fingerprinting, the bundled standard fonts).
    bool restartRecommended() const { return resistFingerprintingChanged || standardFontsWantedChanged; }
  };
  PrivacyResetResult resetPrivacySecurityDefaults();

 signals:
  void downloadsChanged();
  void bookmarksChanged();
  void quickAccessChanged();
  void historyChanged();
  void trackingProtectionChanged();
  void contentSettingsChanged();
  void permissionsPolicyChanged();
  void searchSuggestionsChanged(bool enabled);
  void searchEngineChanged(const QString &engine);
  void closedTabsChanged();
  void secureDnsChanged();
  void adultContentProtectionChanged(bool enabled);
  void passwordAutofillChanged(bool enabled);
  void onboardingCompletedChanged(bool completed);

 private:
  void migrateBookmarks();
  void saveBookmarkItems(const QList<BookmarkItem> &items);
  QString downloadDirectory() const;
  void sanitizeStoredPersistentUrls();
  void expireSiteDataForHost(const QString &host);

  const BrowserPolicy *policy_ = nullptr;
  bool privateMode_ = false;
  bool torSession_ = false;
  QPointer<BrowserProfileService> downloadSettingsSource_;
  QString dataDirectory_;
  QSettings preferences_;
  SiteProtectionService *siteProtection_ = nullptr;
  TrackerStatsStore *trackerStats_ = nullptr;
  CredentialVaultManager *credentialVault_ = nullptr;
  // One low-priority keyring orphan sweep per start (normal profile only);
  // the destructor waits for it before the vault manager goes away.
  QThread *keyringSweep_ = nullptr;
  TranslateService *translateService_ = nullptr;
  GeneralDownloadManager *generalDownloadManager_ = nullptr;
  SearchSuggestionService *searchSuggestions_ = nullptr;
  std::unique_ptr<NewTabBackgroundStore> newTabBackgroundStore_;
  QList<BrowserDownloadEntry> downloads_;
  QList<ClosedTabEntry> closedTabs_;
};
