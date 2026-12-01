#include <QNetworkCookie>
#include "core/proxy_policy.h"
#include "core/privacy_defaults.h"
#include "core/application_identity.h"
#include "search_suggestion_service.h"
#include "browser_profile_service.h"
#include "tor/tor_ipc_guard.h"
#include <QDateTime>
#include "engine/engine_backend.h"
#include "core/engine_ui_profile.h"

#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QMessageBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QUrlQuery>
#include <QPointer>
#include <QThread>
#include <QTimer>

#include <memory>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QTimeZone>

#include <algorithm>

#include "browser_policy.h"
#include "search_engine_definition.h"
#include "security_utils.h"
#include "adult_content_protection.h"
#include "new_tab_asset_resolver.h"
#include "new_tab_background_store.h"
#include "credential_vault_manager.h"
#include "downloads/general_download_manager.h"
#include "translate/translate_service.h"
#include "onboarding/onboarding_manager.h"

namespace {

QString frequentSiteKey(const QUrl &url) {
  QString host = url.host().toLower();
  if (host.startsWith(QStringLiteral("www."))) host.remove(0, 4);
  if (host.isEmpty()) return {};
  const int port = url.port();
  if (port > 0 && port != 80 && port != 443) host += QStringLiteral(":%1").arg(port);
  return host;
}

QUrl frequentSiteRootUrl(const QUrl &url) {
  QUrl root;
  root.setScheme(url.scheme());
  root.setHost(url.host().toLower());
  const int port = url.port();
  if (port > 0 && port != 80 && port != 443) root.setPort(port);
  root.setPath(QStringLiteral("/"));
  return root;
}

// An empty or unknown engine means the running engine's scope.
QString normalizeEngineScope(const QString &engine) {
  return dalinira::engine::engineKey(dalinira::engine::parseEngineKey(engine).value_or(
      dalinira::engine::EngineBackend::selectedEngineType()));
}

// Builds before per-engine scopes kept the frequent sites and the hidden list
// unscoped (history/frequentSites, newtab/hiddenFrequentSites), and that
// engine's Quick Access started from the root bookmarks; all of it belonged to
// the default engine of that time, whose data Gecko inherits
// (RetiredEngineMigration). Gecko reads it while it has no scoped value of its
// own and keeps it in step, so clearing or restoring cannot revive it.
bool ownsLegacyUnscopedData(const QString &scope) {
  return scope == QLatin1String("gecko");
}

QString frequentSitesStorageKey(const QString &engine) {
  return QStringLiteral("newtab/%1/frequentSites").arg(normalizeEngineScope(engine));
}

QString hiddenFrequentSitesStorageKey(const QString &engine) {
  return QStringLiteral("newtab/%1/hiddenFrequentSites").arg(normalizeEngineScope(engine));
}

QString quickAccessStorageKey(const QString &engine) {
  return QStringLiteral("newtab/%1/quickAccess").arg(normalizeEngineScope(engine));
}

}  // namespace

#include "site_protection_service.h"
#include "core/tracker_stats_store.h"
#include "i18n/i18n.h"

BrowserProfileService::BrowserProfileService(const QString &dataDirectory, const BrowserPolicy *policy, QObject *parent, bool privateMode, QNetworkAccessManager *suggestionNetwork)
    : QObject(parent), policy_(policy), privateMode_(privateMode), dataDirectory_(QFileInfo(dataDirectory).absoluteFilePath()),
      preferences_(dataDirectory_ + "/browser-preferences.ini", QSettings::IniFormat) {
  QDir().mkpath(dataDirectory);
  QFile::setPermissions(dataDirectory_, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
  QFile::setPermissions(dataDirectory_ + QStringLiteral("/browser-preferences.ini"), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  // Shared readers take the adult-content switch from this file; a private
  // window's temporary profile does not replace the user's own.
  if (!privateMode_) dalinira::core::AdultContentProtectionService::setPreferencesFile(dataDirectory_ + QStringLiteral("/browser-preferences.ini"));
  // DaliNira's proxy setting ([network] in the same file; private windows follow it).
  if (!privateMode_) dalinira::network::ProxyPolicy::setPreferencesFile(dataDirectory_ + QStringLiteral("/browser-preferences.ini"));
  sanitizeStoredPersistentUrls();
  migrateBookmarks();
  // Managed New Tab backgrounds are visual profile data of the engine
  // (<engine>/ui; RetiredEngineMigration carries a retired engine's over).
  const QString appearanceDataDirectory = QDir(dataDirectory_).filePath(
      dalinira::engine::engineKey(dalinira::engine::EngineBackend::selectedEngineType()) + QStringLiteral("/ui"));
  newTabBackgroundStore_ = std::make_unique<NewTabBackgroundStore>(appearanceDataDirectory);

  if (autoRevokeUnusedPermissions()) {
    revokeUnusedPermissionsNow();
  }

  searchSuggestions_ = new SearchSuggestionService(this, suggestionNetwork);
  searchSuggestions_->setEnabled(!privateMode && QSettings().value(QStringLiteral("browser/searchSuggestionsEnabled"), false).toBool());
  siteProtection_ = new SiteProtectionService(dataDirectory, this);
  siteProtection_->setTrackingParameterStrippingEnabled(stripsTrackingParameters());
  trackerStats_ = new TrackerStatsStore(dataDirectory_, privateMode_, this);
  credentialVault_ = new CredentialVaultManager(dataDirectory, this);
  if (!privateMode_) {
    // Off the UI thread and after start-up: the Secret Service can be slow.
    QTimer::singleShot(15000, this, [this] {
      if (keyringSweep_) return;
      CredentialVaultManager *vaults = credentialVault_;
      keyringSweep_ = QThread::create([vaults] { vaults->sweepOrphanedKeyringItems(); });
      keyringSweep_->start(QThread::LowestPriority);
    });
  }
  translateService_ = new TranslateService(this, nullptr, credentialVault_);
  translateService_->loadPreferences(preferences_);
  applySecureDnsSettings();
  // Settings edits and time-driven pause expiry publish the same snapshot.
  connect(siteProtection_, &SiteProtectionService::privacyPolicyChanged, this, &BrowserProfileService::applyEngineCookiePolicy);
  connect(this, &BrowserProfileService::contentSettingsChanged, this, &BrowserProfileService::applyEngineCookiePolicy);
  applyEngineCookiePolicy();
  connect(siteProtection_, &SiteProtectionService::siteClosed, this, [this](const QString &host) {
    const auto policy = siteProtection_->settings()->sitePolicy(host);
    if (!siteProtection_->settings()->protectionEnabled() || policy.whitelisted || !policy.forgetOnClose) return;
    expireSiteDataForHost(host);
  });
  generalDownloadManager_ = new GeneralDownloadManager(
      dataDirectory_ + QStringLiteral("/general-downloads.json"), nullptr, this);
  connect(generalDownloadManager_, &GeneralDownloadManager::jobsChanged,
          this, &BrowserProfileService::downloadsChanged);
}

BrowserProfileService::~BrowserProfileService() {
  if (keyringSweep_) {
    keyringSweep_->wait();
    delete keyringSweep_;
  }
}

void BrowserProfileService::setTorSession(bool enabled) {
  torSession_ = enabled;
  if (torSession_ && searchSuggestions_) {
    searchSuggestions_->setEnabled(false);
  }
}

QString BrowserProfileService::dataDirectory() const { return dataDirectory_; }
GeneralDownloadManager *BrowserProfileService::downloadManager() const {
  if (!dalinira::tor::isQtServiceAllowedForSession(torSession_, dalinira::tor::TorQtService::DirectDownloadManager)) {
    return nullptr;
  }
  return generalDownloadManager_;
}

NewTabBackgroundStore *BrowserProfileService::newTabBackgroundStore() const { return newTabBackgroundStore_.get(); }

SiteProtectionService *BrowserProfileService::siteProtection() const { return siteProtection_; }
TrackerStatsStore *BrowserProfileService::trackerStats() const { return trackerStats_; }
CredentialVaultManager *BrowserProfileService::credentialVault() const {
  if (!dalinira::tor::isQtServiceAllowedForSession(torSession_, dalinira::tor::TorQtService::LangPasswordVault)) {
    return nullptr;
  }
  return credentialVault_;
}
TranslateService *BrowserProfileService::translateService() const {
  if (!dalinira::tor::isQtServiceAllowedForSession(torSession_, dalinira::tor::TorQtService::TranslationService)) {
    return nullptr;
  }
  return translateService_;
}

QString BrowserProfileService::downloadDirectory() const {
  if (privateMode_ && downloadSettingsSource_) return downloadSettingsSource_->downloadDirectory();
  const QString configured = preferences_.value(QStringLiteral("downloads/directory")).toString();
  if (!configured.isEmpty() && QFileInfo(configured).isDir()) return configured;
  return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

void BrowserProfileService::handleDownloadContext(const dalinira::engine::EngineDownloadContext &context) {
  if (!dalinira::tor::isQtServiceAllowedForSession(torSession_, dalinira::tor::TorQtService::DirectDownloadManager)) {
    return;
  }
  if (!context.url.isValid() || !policy_ || !policy_->allowsDownloadPrompt()) return;

  const QString rawName = context.suggestedName.isEmpty() ? QFileInfo(context.url.path()).fileName() : context.suggestedName;
  const QString safeFileName = BrowserSecurity::sanitizeDownloadFileName(rawName.isEmpty() ? QStringLiteral("download") : rawName);
  const QString suggested = QDir(downloadDirectory()).filePath(safeFileName);
  const bool ask = asksDownloadLocation();
  QString target = suggested;
  if (ask) target = QFileDialog::getSaveFileName(QApplication::activeWindow(), I18n::text(QStringLiteral("downloads.save_download_title")), suggested);
  if (target.isEmpty()) return;

  const QFileInfo info(target);
  if (generalDownloadManager_ && GeneralDownloadManager::canHandleUrl(context.url)) {
    GeneralDownloadRequest request;
    request.sourceEngine = context.sourceEngine;
    request.sourceTabId = context.sourceTabId;
    request.url = context.url;
    request.pageUrl = context.pageUrl;
    request.originalUrl = context.originalUrl;
    request.suggestedFileName = info.fileName();
    request.targetDirectory = info.absolutePath();
    request.mimeType = context.mimeType;
    request.expectedBytes = context.totalBytes;
    request.connectionCount = 4;
    request.allowParallel = true;
    request.overwriteExisting = true;
    request.userAgent = !context.userAgent.isEmpty() ? context.userAgent : QByteArray("DaliNira/9.0.0 (Gecko)");
    request.referrer = context.referrer;
    request.cookies = context.cookies;
    request.isPrivate = context.isPrivate;
    request.navigationGeneration = context.navigationGeneration;
    if (!generalDownloadManager_->enqueue(request).isNull()) {
      return;
    }
  }

  downloads_.prepend({info.fileName(), info.absoluteFilePath(), I18n::text(QStringLiteral("downloads.state_downloading"))});
  while (downloads_.size() > 30) downloads_.removeLast();
  emit downloadsChanged();
}

void BrowserProfileService::handleDownloadRequest(const QUrl &url, const QString &suggestedName,
                                                  const QString &mimeType, qint64 totalBytes) {
  dalinira::engine::EngineDownloadContext ctx;
  ctx.sourceEngine = dalinira::engine::EngineType::Gecko;
  ctx.url = url;
  ctx.suggestedName = suggestedName;
  ctx.mimeType = mimeType;
  ctx.totalBytes = totalBytes;
  handleDownloadContext(ctx);
}


QString BrowserProfileService::permissionKeyFromType(SitePermission::PermissionType type) {
  switch (type) {
    case SitePermission::PermissionType::Geolocation: return QStringLiteral("geolocation");
    case SitePermission::PermissionType::MediaVideoCapture: return QStringLiteral("camera");
    case SitePermission::PermissionType::MediaAudioCapture: return QStringLiteral("microphone");
    case SitePermission::PermissionType::MediaAudioVideoCapture: return QStringLiteral("cameraMicrophone");
    case SitePermission::PermissionType::Notifications: return QStringLiteral("notifications");
    case SitePermission::PermissionType::ClipboardReadWrite: return QStringLiteral("clipboard");
    case SitePermission::PermissionType::LocalFontsAccess: return QStringLiteral("localFonts");
    case SitePermission::PermissionType::MouseLock: return QStringLiteral("mouseLock");
    case SitePermission::PermissionType::DesktopVideoCapture:
    case SitePermission::PermissionType::DesktopAudioVideoCapture: return QStringLiteral("screenShare");
    default: return {};
  }
}

SitePermission::PermissionType BrowserProfileService::permissionTypeFromKey(const QString &key) {
  if (key == QStringLiteral("geolocation")) return SitePermission::PermissionType::Geolocation;
  if (key == QStringLiteral("camera")) return SitePermission::PermissionType::MediaVideoCapture;
  if (key == QStringLiteral("microphone")) return SitePermission::PermissionType::MediaAudioCapture;
  if (key == QStringLiteral("cameraMicrophone")) return SitePermission::PermissionType::MediaAudioVideoCapture;
  if (key == QStringLiteral("notifications")) return SitePermission::PermissionType::Notifications;
  if (key == QStringLiteral("clipboard")) return SitePermission::PermissionType::ClipboardReadWrite;
  if (key == QStringLiteral("localFonts")) return SitePermission::PermissionType::LocalFontsAccess;
  if (key == QStringLiteral("mouseLock")) return SitePermission::PermissionType::MouseLock;
  if (key == QStringLiteral("screenShare")) return SitePermission::PermissionType::DesktopVideoCapture;
  return SitePermission::PermissionType::Unsupported;
}

BrowserProfileService::OriginPolicyResult BrowserProfileService::evaluatePermissionPolicy(
    const QUrl &origin, SitePermission::PermissionType type) const {
  if (type == SitePermission::PermissionType::MediaAudioVideoCapture) {
    const auto camResult = evaluatePermissionPolicy(origin, SitePermission::PermissionType::MediaVideoCapture);
    const auto micResult = evaluatePermissionPolicy(origin, SitePermission::PermissionType::MediaAudioCapture);
    if (camResult == OriginPolicyResult::Deny || micResult == OriginPolicyResult::Deny) {
      return OriginPolicyResult::Deny;
    }
    const QString canon = canonicalOrigin(origin);
    const QString host = origin.host().toLower();
    const QString originStr = origin.toDisplayString();
    const QStringList denied = deniedOrigins(QStringLiteral("cameraMicrophone"));
    for (const QString &d : denied) {
      const QString dClean = d.trimmed().toLower();
      if (dClean == canon || dClean == host || dClean == originStr.toLower() ||
          (dClean.startsWith(QStringLiteral("[*.]")) && host.endsWith(dClean.mid(4)))) {
        return OriginPolicyResult::Deny;
      }
    }
    const QStringList allowed = allowedOrigins(QStringLiteral("cameraMicrophone"));
    for (const QString &a : allowed) {
      const QString aClean = a.trimmed().toLower();
      if (aClean == canon || aClean == host || aClean == originStr.toLower() ||
          (aClean.startsWith(QStringLiteral("[*.]")) && host.endsWith(aClean.mid(4)))) {
        return OriginPolicyResult::Allow;
      }
    }
    if (camResult == OriginPolicyResult::Allow && micResult == OriginPolicyResult::Allow) {
      return OriginPolicyResult::Allow;
    }
    return OriginPolicyResult::Prompt;
  }

  const QString permKey = permissionKeyFromType(type);
  if (permKey.isEmpty()) return OriginPolicyResult::Deny;

  const QString canon = canonicalOrigin(origin);
  const QString host = origin.host().toLower();
  const QString originStr = origin.toDisplayString();

  const QStringList denied = deniedOrigins(permKey);
  for (const QString &d : denied) {
    const QString dClean = d.trimmed().toLower();
    if (dClean == canon || dClean == host || dClean == originStr.toLower() ||
        (dClean.startsWith(QStringLiteral("[*.]")) && host.endsWith(dClean.mid(4)))) {
      return OriginPolicyResult::Deny;
    }
  }

  const QStringList allowed = allowedOrigins(permKey);
  for (const QString &a : allowed) {
    const QString aClean = a.trimmed().toLower();
    if (aClean == canon || aClean == host || aClean == originStr.toLower() ||
        (aClean.startsWith(QStringLiteral("[*.]")) && host.endsWith(aClean.mid(4)))) {
      return OriginPolicyResult::Allow;
    }
  }

  const QString policy = permissionDefaultPolicy(permKey);
  if (policy == QStringLiteral("deny")) {
    return OriginPolicyResult::Deny;
  } else if (policy == QStringLiteral("allow")) {
    return OriginPolicyResult::Allow;
  }

  return OriginPolicyResult::Prompt;
}

QString BrowserProfileService::canonicalOrigin(const QUrl &url) {
  if (!url.isValid()) return {};
  const QString scheme = url.scheme().toLower();
  const QString host = url.host().toLower();
  if (host.isEmpty()) return {};
  const int port = url.port();
  if (port > 0 && port != 80 && port != 443) {
    return QStringLiteral("%1://%2:%3").arg(scheme, host).arg(port);
  }
  return QStringLiteral("%1://%2").arg(scheme, host);
}

bool BrowserProfileService::isPermissibleWebOrigin(const QUrl &url) {
  if (!url.isValid()) return false;
  const QString scheme = url.scheme().toLower();
  if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
    return !url.host().trimmed().isEmpty();
  }
  return false;
}

bool BrowserProfileService::isTrustedInternalScheme(const QUrl &url) {
  if (!url.isValid()) return false;
  return url.scheme().toLower() == QLatin1String("dalinira");
}

namespace {
// Settings > Third-party cookies > "Allowed sites" is the blocker's per-site
// cookie policy "allow_all" (the value the shield's selector writes and every
// engine enforces). The old customPermissions/thirdPartyCookies list was read
// by no engine; its entries are left in place, unapplied.
bool isSiteCookieKey(const QString &permissionKey) {
  return permissionKey == QLatin1String("thirdPartyCookies");
}
QString siteCookieHost(QString text) {
  text = text.trimmed();
  if (text.startsWith(QLatin1String("[*.]"))) text.remove(0, 4);  // a site rule covers subdomains
  const QUrl url = QUrl::fromUserInput(text.contains(QLatin1String("://")) ? text : QStringLiteral("https://") + text);
  if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) return {};
  return SiteProtectionSettings::normalizeSiteHost(url.host());
}
}  // namespace

QStringList BrowserProfileService::allowedOrigins(const QString &permissionKey) const {
  if (isSiteCookieKey(permissionKey) && siteProtection_) {
    QStringList hosts;
    const auto policies = siteProtection_->settings()->sitePolicies();
    for (auto it = policies.cbegin(); it != policies.cend(); ++it)
      if (it.value().cookiePolicy == QLatin1String("allow_all")) hosts.append(it.key());
    hosts.sort();
    return hosts;
  }
  return preferences_.value(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/allowed")).toStringList();
}

QStringList BrowserProfileService::deniedOrigins(const QString &permissionKey) const {
  return preferences_.value(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/denied")).toStringList();
}

bool BrowserProfileService::addSitePermissionRule(const QString &permissionKey, const QString &origin, bool allow) {
  if (isSiteCookieKey(permissionKey) && siteProtection_) {
    const QString host = siteCookieHost(origin);
    if (host.isEmpty() || !allow) return false;
    auto *settings = siteProtection_->settings();
    SiteProtectionPolicy policy = settings->sitePolicy(host);
    if (policy.cookiePolicy == QLatin1String("allow_all") && settings->sitePolicies().contains(host)) return true;
    policy.cookiePolicy = QStringLiteral("allow_all");
    settings->setSitePolicy(host, policy);  // engines follow the settings signals
    return true;
  }
  QString clean = origin.trimmed();
  if (clean.isEmpty()) return false;

  QUrl testUrl(clean);
  if (testUrl.scheme().isEmpty()) {
    testUrl = QUrl(QStringLiteral("https://") + clean);
  }
  if (!isPermissibleWebOrigin(testUrl)) return false;
  clean = canonicalOrigin(testUrl);
  if (clean.isEmpty()) return false;

  QStringList allowed = allowedOrigins(permissionKey);
  QStringList denied = deniedOrigins(permissionKey);
  allowed.removeAll(clean);
  denied.removeAll(clean);
  if (allow) {
    allowed.append(clean);
  } else {
    denied.append(clean);
  }
  preferences_.setValue(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/allowed"), allowed);
  preferences_.setValue(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/denied"), denied);
  preferences_.sync();


  emit permissionsPolicyChanged();
  return true;
}

bool BrowserProfileService::removeSitePermissionRule(const QString &permissionKey, const QString &origin) {
  if (isSiteCookieKey(permissionKey) && siteProtection_) {
    const QString host = siteCookieHost(origin);
    auto *settings = siteProtection_->settings();
    const auto policies = settings->sitePolicies();
    const auto it = policies.constFind(host);
    if (host.isEmpty() || it == policies.constEnd() || it.value().cookiePolicy != QLatin1String("allow_all")) return false;
    SiteProtectionPolicy policy = it.value();
    policy.cookiePolicy = QStringLiteral("global");
    settings->setSitePolicy(host, policy);
    return true;
  }
  QString clean = origin.trimmed();
  if (clean.isEmpty()) return false;
  QStringList allowed = allowedOrigins(permissionKey);
  QStringList denied = deniedOrigins(permissionKey);
  const int removedCount = allowed.removeAll(clean) + denied.removeAll(clean);
  if (removedCount == 0) return false;
  preferences_.setValue(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/allowed"), allowed);
  preferences_.setValue(QStringLiteral("customPermissions/") + permissionKey + QStringLiteral("/denied"), denied);
  preferences_.sync();


  emit permissionsPolicyChanged();
  return true;
}

bool BrowserProfileService::hasSitePermissionRule(const QString &permissionKey, const QString &origin) const {
  const QString clean = origin.trimmed().toLower();
  if (clean.isEmpty() || permissionKey.isEmpty()) return false;
  const QString canon = canonicalOrigin(QUrl(clean.startsWith(QStringLiteral("http")) ? clean : QStringLiteral("https://") + clean));
  const QString host = QUrl(clean.startsWith(QStringLiteral("http")) ? clean : QStringLiteral("https://") + clean).host().toLower();

  const QStringList allowed = allowedOrigins(permissionKey);
  for (const QString &item : allowed) {
    const QString c = item.trimmed().toLower();
    if (c == clean || c == canon || c == host ||
        (c.startsWith(QStringLiteral("[*.]")) && (host.endsWith(c.mid(4)) || clean.endsWith(c.mid(4))))) {
      return true;
    }
  }

  const QStringList denied = deniedOrigins(permissionKey);
  for (const QString &item : denied) {
    const QString c = item.trimmed().toLower();
    if (c == clean || c == canon || c == host ||
        (c.startsWith(QStringLiteral("[*.]")) && (host.endsWith(c.mid(4)) || clean.endsWith(c.mid(4))))) {
      return true;
    }
  }

  return false;
}

QString BrowserProfileService::requestDisplayMode(const QString &permissionKey) const {
  return preferences_.value(QStringLiteral("permissionsDisplayMode/") + permissionKey, QStringLiteral("quiet")).toString();
}

void BrowserProfileService::setRequestDisplayMode(const QString &permissionKey, const QString &mode) {
  if (requestDisplayMode(permissionKey) == mode) return;
  preferences_.setValue(QStringLiteral("permissionsDisplayMode/") + permissionKey, mode);
  preferences_.sync();
  emit permissionsPolicyChanged();
}

QString BrowserProfileService::preferredAudioInputDevice() const {
  return preferences_.value(QStringLiteral("hardware/preferredAudioInputDevice")).toString();
}

void BrowserProfileService::setPreferredAudioInputDevice(const QString &deviceName) {
  if (preferredAudioInputDevice() == deviceName) return;
  preferences_.setValue(QStringLiteral("hardware/preferredAudioInputDevice"), deviceName);
  preferences_.sync();
}

QString BrowserProfileService::permissionDefaultPolicy(const QString &permissionKey) const {
  if (permissionKey == QStringLiteral("notifications")) {
    return preferences_.value(QStringLiteral("permissions/notifications"), QStringLiteral("quiet")).toString();
  }
  return preferences_.value(QStringLiteral("permissions/") + permissionKey, QStringLiteral("prompt")).toString();
}

void BrowserProfileService::setPermissionDefaultPolicy(const QString &permissionKey, const QString &policy) {
  if (permissionDefaultPolicy(permissionKey) == policy) return;
  preferences_.setValue(QStringLiteral("permissions/") + permissionKey, policy);
  preferences_.sync();
  emit permissionsPolicyChanged();
}

bool BrowserProfileService::autoRevokeUnusedPermissions() const {
  return preferences_.value(QStringLiteral("privacy/autoRevokeUnusedPermissions"), true).toBool();
}

void BrowserProfileService::setAutoRevokeUnusedPermissions(bool enabled) {
  if (autoRevokeUnusedPermissions() == enabled) return;
  preferences_.setValue(QStringLiteral("privacy/autoRevokeUnusedPermissions"), enabled);
  preferences_.sync();
  emit permissionsPolicyChanged();
  if (enabled) {
    revokeUnusedPermissionsNow();
  }
}

void BrowserProfileService::revokeUnusedPermissionsNow() {
  // Gecko keeps no permission store of its own that outlives a tab (decisions
  // are the profile's rules and per-tab session grants), so there is nothing
  // unused to revoke; the user's explicit site rules are never removed.
}

QString BrowserProfileService::cookiePolicy() const {
  const QString value =
      preferences_.value(dalinira::privacy::cookiePolicyKey(), dalinira::privacy::defaultCookiePolicy()).toString().trimmed().toLower();
  if (value == QLatin1String("partition_foreign") || value == QLatin1String("reject_trackers") ||
      value == QLatin1String("third_party") || value == QLatin1String("block_all") ||
      value == QLatin1String("allow_all")) {
    return value;
  }
  return dalinira::privacy::defaultCookiePolicy();
}

void BrowserProfileService::setCookiePolicy(const QString &policy) {
  const QString normalized = policy.trimmed().toLower();
  if (normalized != QLatin1String("partition_foreign") && normalized != QLatin1String("reject_trackers") &&
      normalized != QLatin1String("third_party") && normalized != QLatin1String("block_all") &&
      normalized != QLatin1String("allow_all")) {
    return;
  }
  if (cookiePolicy() == normalized) return;
  preferences_.setValue(dalinira::privacy::cookiePolicyKey(), normalized);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isJavascriptEnabled() const {
  return preferences_.value(QStringLiteral("content/javascriptEnabled"), true).toBool();
}

void BrowserProfileService::setJavascriptEnabled(bool enabled) {
  if (isJavascriptEnabled() == enabled) return;
  preferences_.setValue(QStringLiteral("content/javascriptEnabled"), enabled);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isAutoLoadImagesEnabled() const {
  return preferences_.value(QStringLiteral("content/autoLoadImages"), true).toBool();
}

void BrowserProfileService::setAutoLoadImagesEnabled(bool enabled) {
  if (isAutoLoadImagesEnabled() == enabled) return;
  preferences_.setValue(QStringLiteral("content/autoLoadImages"), enabled);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::arePopupsAllowed() const {
  return preferences_.value(QStringLiteral("content/popupsAllowed"), false).toBool();
}

void BrowserProfileService::setPopupsAllowed(bool allowed) {
  if (arePopupsAllowed() == allowed) return;
  preferences_.setValue(QStringLiteral("content/popupsAllowed"), allowed);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isSoundAllowed() const {
  return preferences_.value(QStringLiteral("content/soundAllowed"), true).toBool();
}

void BrowserProfileService::setSoundAllowed(bool allowed) {
  if (isSoundAllowed() == allowed) return;
  preferences_.setValue(QStringLiteral("content/soundAllowed"), allowed);
  preferences_.sync();
  emit contentSettingsChanged();
}

QString BrowserProfileService::autoplayPolicy() const {
  const QString policy =
      preferences_.value(QStringLiteral("content/autoplayPolicy"), QStringLiteral("block_audio")).toString().trimmed().toLower();
  if (policy == QLatin1String("allow") || policy == QLatin1String("block_audio") || policy == QLatin1String("block_all"))
    return policy;
  return QStringLiteral("block_audio");
}

void BrowserProfileService::setAutoplayPolicy(const QString &policy) {
  const QString normalized = policy.trimmed().toLower();
  if (normalized != QLatin1String("allow") && normalized != QLatin1String("block_audio") &&
      normalized != QLatin1String("block_all"))
    return;
  if (autoplayPolicy() == normalized) return;
  preferences_.setValue(QStringLiteral("content/autoplayPolicy"), normalized);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::openPdfInBrowser() const {
  return preferences_.value(QStringLiteral("content/openPdfInBrowser"), true).toBool();
}

void BrowserProfileService::setOpenPdfInBrowser(bool enabled) {
  if (openPdfInBrowser() == enabled) return;
  preferences_.setValue(QStringLiteral("content/openPdfInBrowser"), enabled);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isProtectedContentEnabled() const {
  return preferences_.value(QStringLiteral("content/protectedContentEnabled"), true).toBool();
}

void BrowserProfileService::setProtectedContentEnabled(bool enabled) {
  preferences_.setValue(QStringLiteral("content/protectedContentEnabled"), enabled);
  preferences_.sync();
  emit contentSettingsChanged();
}

QString BrowserProfileService::insecureContentPolicy() const {
  return preferences_.value(dalinira::privacy::insecureContentPolicyKey(), dalinira::privacy::defaultInsecureContentPolicy()).toString();
}

void BrowserProfileService::setInsecureContentPolicy(const QString &policy) {
  preferences_.setValue(dalinira::privacy::insecureContentPolicyKey(), policy);
  preferences_.sync();
  emit contentSettingsChanged();
}

QString BrowserProfileService::siteDataPolicy() const {
  return preferences_.value(dalinira::privacy::siteDataPolicyKey(), dalinira::privacy::defaultSiteDataPolicy()).toString();
}

void BrowserProfileService::setSiteDataPolicy(const QString &policy) {
  preferences_.setValue(dalinira::privacy::siteDataPolicyKey(), policy);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isJsOptimizationEnabled() const {
  return preferences_.value(QStringLiteral("content/jsOptimizationEnabled"), true).toBool();
}

void BrowserProfileService::setJsOptimizationEnabled(bool enabled) {
  preferences_.setValue(QStringLiteral("content/jsOptimizationEnabled"), enabled);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::isAutoFullscreenAllowed() const {
  return preferences_.value(QStringLiteral("content/autoFullscreenAllowed"), false).toBool();
}

void BrowserProfileService::setAutoFullscreenAllowed(bool allowed) {
  preferences_.setValue(QStringLiteral("content/autoFullscreenAllowed"), allowed);
  preferences_.sync();
  emit contentSettingsChanged();
}

bool BrowserProfileService::stripsTrackingParameters() const {
  return preferences_.value(dalinira::privacy::stripTrackingParametersKey(), dalinira::privacy::kDefaultStripTrackingParameters).toBool();
}

void BrowserProfileService::setStripsTrackingParameters(bool enabled) {
  if (stripsTrackingParameters() == enabled) return;
  preferences_.setValue(dalinira::privacy::stripTrackingParametersKey(), enabled);
  if (siteProtection_) siteProtection_->setTrackingParameterStrippingEnabled(enabled);
  preferences_.sync();
  emit trackingProtectionChanged();
}

QString BrowserProfileService::etpMode() const {
  // The default (key never stored) is shared with the Gecko host's projection.
  return dalinira::privacy::etpModeFrom(preferences_);
}

void BrowserProfileService::setEtpMode(const QString &mode) {
  const QString normalized = mode.trimmed().toLower();
  if (!dalinira::privacy::isEtpMode(normalized)) return;
  if (etpMode() == normalized) return;
  preferences_.setValue(dalinira::privacy::etpModeKey(), normalized);
  preferences_.sync();
  emit trackingProtectionChanged();
}

QString BrowserProfileService::etpCustomTrackers() const {
  const QString mode =
      preferences_.value(dalinira::privacy::etpCustomTrackersKey(), dalinira::privacy::defaultEtpCustomTrackers()).toString().trimmed().toLower();
  if (mode == QLatin1String("all") || mode == QLatin1String("pbm_only") || mode == QLatin1String("off"))
    return mode;
  return dalinira::privacy::defaultEtpCustomTrackers();
}

void BrowserProfileService::setEtpCustomTrackers(const QString &mode) {
  const QString normalized = mode.trimmed().toLower();
  if (normalized != QLatin1String("all") && normalized != QLatin1String("pbm_only") &&
      normalized != QLatin1String("off"))
    return;
  if (etpCustomTrackers() == normalized) return;
  preferences_.setValue(dalinira::privacy::etpCustomTrackersKey(), normalized);
  preferences_.sync();
  emit trackingProtectionChanged();
}

bool BrowserProfileService::etpCustomCryptominers() const {
  return preferences_.value(dalinira::privacy::etpCustomCryptominersKey(), dalinira::privacy::kDefaultEtpCustomCryptominers).toBool();
}

void BrowserProfileService::setEtpCustomCryptominers(bool enabled) {
  if (etpCustomCryptominers() == enabled) return;
  preferences_.setValue(dalinira::privacy::etpCustomCryptominersKey(), enabled);
  preferences_.sync();
  emit trackingProtectionChanged();
}

bool BrowserProfileService::etpCustomKnownFingerprinters() const {
  return preferences_.value(dalinira::privacy::etpCustomKnownFingerprintersKey(), dalinira::privacy::kDefaultEtpCustomKnownFingerprinters).toBool();
}

void BrowserProfileService::setEtpCustomKnownFingerprinters(bool enabled) {
  if (etpCustomKnownFingerprinters() == enabled) return;
  preferences_.setValue(dalinira::privacy::etpCustomKnownFingerprintersKey(), enabled);
  preferences_.sync();
  emit trackingProtectionChanged();
}

QString BrowserProfileService::etpCustomSuspectedFingerprinters() const {
  const QString mode =
      preferences_.value(dalinira::privacy::etpCustomSuspectedFingerprintersKey(), dalinira::privacy::defaultEtpCustomSuspectedFingerprinters())
          .toString()
          .trimmed()
          .toLower();
  if (mode == QLatin1String("all") || mode == QLatin1String("pbm_only") || mode == QLatin1String("off"))
    return mode;
  return dalinira::privacy::defaultEtpCustomSuspectedFingerprinters();
}

void BrowserProfileService::setEtpCustomSuspectedFingerprinters(const QString &mode) {
  const QString normalized = mode.trimmed().toLower();
  if (normalized != QLatin1String("all") && normalized != QLatin1String("pbm_only") &&
      normalized != QLatin1String("off"))
    return;
  if (etpCustomSuspectedFingerprinters() == normalized) return;
  preferences_.setValue(dalinira::privacy::etpCustomSuspectedFingerprintersKey(), normalized);
  preferences_.sync();
  if (siteProtection_ && siteProtection_->settings()) {
    if (normalized == QLatin1String("all")) siteProtection_->settings()->setFingerprintProtection(true);
    else if (normalized == QLatin1String("off")) siteProtection_->settings()->setFingerprintProtection(false);
  }
  emit trackingProtectionChanged();
}

QString BrowserProfileService::httpsOnlyMode() const {
  const QString mode =
      preferences_.value(dalinira::privacy::httpsOnlyModeKey(), dalinira::privacy::defaultHttpsOnlyMode()).toString().trimmed().toLower();
  if (mode == QLatin1String("off") || mode == QLatin1String("pbm_only") || mode == QLatin1String("all"))
    return mode;
  return dalinira::privacy::defaultHttpsOnlyMode();
}

void BrowserProfileService::setHttpsOnlyMode(const QString &mode) {
  const QString normalized = mode.trimmed().toLower();
  if (normalized != QLatin1String("off") && normalized != QLatin1String("pbm_only") &&
      normalized != QLatin1String("all"))
    return;
  if (httpsOnlyMode() == normalized) return;
  preferences_.setValue(dalinira::privacy::httpsOnlyModeKey(), normalized);
  preferences_.sync();
  emit trackingProtectionChanged();
}

bool BrowserProfileService::isGlobalPrivacyControlEnabled() const {
  return preferences_.value(dalinira::privacy::globalPrivacyControlKey(), dalinira::privacy::kDefaultGlobalPrivacyControl).toBool();
}

void BrowserProfileService::setGlobalPrivacyControlEnabled(bool enabled) {
  if (isGlobalPrivacyControlEnabled() == enabled) return;
  preferences_.setValue(dalinira::privacy::globalPrivacyControlKey(), enabled);
  preferences_.sync();
  emit trackingProtectionChanged();
}

bool BrowserProfileService::isStrictResistFingerprintingEnabled() const {
  return dalinira::privacy::resistFingerprintingFrom(preferences_);
}

void BrowserProfileService::setStrictResistFingerprintingEnabled(bool enabled) {
  if (isStrictResistFingerprintingEnabled() == enabled) return;
  preferences_.setValue(dalinira::privacy::resistFingerprintingKey(), enabled);
  preferences_.sync();
  emit trackingProtectionChanged();
}

bool BrowserProfileService::isStandardFontsKatiEnabled() const {
  return dalinira::privacy::standardFontsKatiFrom(preferences_);
}

void BrowserProfileService::setStandardFontsKatiEnabled(bool enabled) {
  // Stored even when it equals the resolved value: a default (or the legacy
  // key) turned into the user's explicit choice. The legacy key is left alone.
  if (preferences_.contains(dalinira::privacy::standardFontsKatiKey()) && isStandardFontsKatiEnabled() == enabled) return;
  const bool changed = isStandardFontsKatiEnabled() != enabled;
  preferences_.setValue(dalinira::privacy::standardFontsKatiKey(), enabled);
  preferences_.sync();
  if (changed) emit trackingProtectionChanged();
}

bool BrowserProfileService::isStandardFontsSikiEnabled() const {
  return dalinira::privacy::standardFontsSikiFrom(preferences_);
}

void BrowserProfileService::setStandardFontsSikiEnabled(bool enabled) {
  if (preferences_.contains(dalinira::privacy::standardFontsSikiKey()) && isStandardFontsSikiEnabled() == enabled) return;
  const bool changed = isStandardFontsSikiEnabled() != enabled;
  preferences_.setValue(dalinira::privacy::standardFontsSikiKey(), enabled);
  preferences_.sync();
  if (changed) emit trackingProtectionChanged();
}

bool BrowserProfileService::isAdultContentProtectionEnabled() const {
  return preferences_.value(dalinira::privacy::adultContentProtectionKey(), dalinira::privacy::kDefaultAdultContentProtection).toBool();
}

void BrowserProfileService::setAdultContentProtectionEnabled(bool enabled) {
  if (isAdultContentProtectionEnabled() == enabled) return;
  preferences_.setValue(dalinira::privacy::adultContentProtectionKey(), enabled);
  preferences_.sync();
  emit adultContentProtectionChanged(enabled);
}

bool BrowserProfileService::isPasswordAutofillEnabled() const {
  return preferences_.value(QStringLiteral("passwords/autofillEnabled"), true).toBool();
}

void BrowserProfileService::setPasswordAutofillEnabled(bool enabled) {
  if (isPasswordAutofillEnabled() == enabled) return;
  preferences_.setValue(QStringLiteral("passwords/autofillEnabled"), enabled);
  preferences_.sync();
  emit passwordAutofillChanged(enabled);
}

QString BrowserProfileService::configuredDownloadDirectory() const {
  if (privateMode_ && downloadSettingsSource_) return downloadSettingsSource_->configuredDownloadDirectory();
  return preferences_.value(QStringLiteral("downloads/directory")).toString();
}

void BrowserProfileService::setDownloadDirectory(const QString &directory) {
  const QFileInfo info(directory);
  if (!info.isDir()) return;
  preferences_.setValue(QStringLiteral("downloads/directory"), info.absoluteFilePath());
  preferences_.sync();
}

bool BrowserProfileService::asksDownloadLocation() const {
  if (privateMode_ && downloadSettingsSource_) return downloadSettingsSource_->asksDownloadLocation();
  return preferences_.value(QStringLiteral("downloads/askLocation"), true).toBool();
}

void BrowserProfileService::setDownloadSettingsSource(BrowserProfileService *source) {
  if (privateMode_ && source != this && (!source || !source->isPrivate())) downloadSettingsSource_ = source;
}

void BrowserProfileService::setAsksDownloadLocation(bool enabled) {
  preferences_.setValue(QStringLiteral("downloads/askLocation"), enabled);
  preferences_.sync();
}

bool BrowserProfileService::supportsProfileWideDataClearing() const {
  if (privateMode_) return false;
  auto *backend = dalinira::engine::EngineBackend::instance();
  return backend && backend->supportsProfileWideDataClearing();
}

void BrowserProfileService::querySiteDataUsage(
    std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  if (!done) return;
  if (privateMode_) {
    done(false, {}, QStringLiteral("private-profile"));
    return;
  }
  auto *backend = dalinira::engine::EngineBackend::instance();
  if (!backend) {
    done(false, {}, QStringLiteral("engine-unavailable"));
    return;
  }
  backend->querySiteDataUsage(std::move(done));
}

void BrowserProfileService::clearBrowsingData(
    bool cookies, bool siteData, bool cache, const QString &timeRange,
    std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  if (privateMode_) {
    if (done) done(false, {}, QStringLiteral("private-profile"));
    return;
  }
  auto *backend = dalinira::engine::EngineBackend::instance();
  if (!backend) {
    if (done) done(false, {}, QStringLiteral("engine-unavailable"));
    return;
  }
  backend->clearBrowsingData(cookies, siteData, cache, timeRange, std::move(done));
}

void BrowserProfileService::clearSiteDataScoped(
    const QString &host, bool cookies, bool siteData, bool cache,
    std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  if (privateMode_) {
    if (done) done(false, {}, QStringLiteral("private-profile"));
    return;
  }
  const QString cleanHost = SiteProtectionSettings::normalizeSiteHost(host);
  if (cleanHost.isEmpty()) {
    if (done) done(false, {}, QStringLiteral("invalid-argument"));
    return;
  }
  auto *backend = dalinira::engine::EngineBackend::instance();
  if (!backend) {
    if (done) done(false, {}, QStringLiteral("engine-unavailable"));
    return;
  }
  backend->clearSiteDataScoped(cleanHost, cookies, siteData, cache, std::move(done));
}

void BrowserProfileService::clearHttpCache() {
  clearBrowsingData(false, false, true, QStringLiteral("all"), nullptr);
}

void BrowserProfileService::clearCookies() {
  clearBrowsingData(true, true, false, QStringLiteral("all"), nullptr);
}

int BrowserProfileService::cookiesCountForHost(const QString &host) const {
  Q_UNUSED(host);
  return 0;
}

void BrowserProfileService::clearCookiesForHost(const QString &host) {
  const QString cleanHost = SiteProtectionSettings::normalizeSiteHost(host);
  if (cleanHost.isEmpty() || privateMode_) return;
  if (auto *backend = dalinira::engine::EngineBackend::instance()) backend->clearSiteData(cleanHost);
}

void BrowserProfileService::expireSiteDataForHost(const QString &host) {
  const QString cleanHost = SiteProtectionSettings::normalizeSiteHost(host);
  if (cleanHost.isEmpty()) return;
  // Gecko clears the site in its own profile.
  if (auto *backend = dalinira::engine::EngineBackend::instance()) backend->clearSiteData(cleanHost);
}

QList<SitePermission> BrowserProfileService::sitePermissions() const {
  QList<SitePermission> result;
  QSet<QString> seenKeys;

  static const QStringList kAllPermissionKeys = {
    QStringLiteral("geolocation"),
    QStringLiteral("camera"),
    QStringLiteral("microphone"),
    QStringLiteral("cameraMicrophone"),
    QStringLiteral("notifications"),
    QStringLiteral("clipboard"),
    QStringLiteral("localFonts"),
    QStringLiteral("mouseLock"),
    QStringLiteral("screenShare")
  };

  for (const QString &key : kAllPermissionKeys) {
    const SitePermission::PermissionType pType = permissionTypeFromKey(key);
    if (pType == SitePermission::PermissionType::Unsupported) continue;
    for (const auto &[origins, state] : {std::pair{allowedOrigins(key), SitePermission::State::Granted},
                                         std::pair{deniedOrigins(key), SitePermission::State::Denied}}) {
      for (const QString &originStr : origins) {
        const QString trimmed = originStr.trimmed();
        if (trimmed.isEmpty()) continue;
        const QUrl url(trimmed.startsWith(QStringLiteral("http")) ? trimmed : QStringLiteral("https://") + trimmed);
        if (!url.isValid() || url.host().isEmpty()) continue;
        const QString uniqueKey = QStringLiteral("%1|%2").arg(url.toDisplayString(), QString::number(static_cast<int>(pType)));
        if (seenKeys.contains(uniqueKey)) continue;
        seenKeys.insert(uniqueKey);
        result.append(SitePermission(url, pType, state));
      }
    }
  }
  return result;
}

bool BrowserProfileService::resetSitePermission(const QUrl &origin, SitePermission::PermissionType type) {
  if (!origin.isValid()) return false;
  const QString permKey = permissionKeyFromType(type);
  if (!permKey.isEmpty()) {
    QStringList allowed = allowedOrigins(permKey);
    QStringList denied = deniedOrigins(permKey);
    const QString canon = canonicalOrigin(origin);
    const QString raw = origin.toDisplayString();
    const QString host = origin.host();
    bool changed = false;
    for (const QString &item : {canon, raw, host}) {
      if (!item.isEmpty()) {
        if (allowed.removeAll(item) > 0) changed = true;
        if (denied.removeAll(item) > 0) changed = true;
      }
    }
    if (changed) {
      preferences_.setValue(QStringLiteral("customPermissions/") + permKey + QStringLiteral("/allowed"), allowed);
      preferences_.setValue(QStringLiteral("customPermissions/") + permKey + QStringLiteral("/denied"), denied);
      preferences_.sync();
    }
  }
  emit permissionsPolicyChanged();
  return true;
}

void BrowserProfileService::resetAllSitePermissions() {
  static const QStringList kAllPermissionKeys = {
      QStringLiteral("geolocation"),
      QStringLiteral("camera"),
      QStringLiteral("microphone"),
      QStringLiteral("cameraMicrophone"),
      QStringLiteral("notifications"),
      QStringLiteral("clipboard"),
      QStringLiteral("localFonts"),
      QStringLiteral("mouseLock"),
      QStringLiteral("screenShare")};
  for (const QString &key : kAllPermissionKeys) {
    preferences_.remove(QStringLiteral("customPermissions/") + key + QStringLiteral("/allowed"));
    preferences_.remove(QStringLiteral("customPermissions/") + key + QStringLiteral("/denied"));
  }
  preferences_.sync();
  emit permissionsPolicyChanged();
}

void BrowserProfileService::recordHistory(const QUrl &url, const QString &title, bool isTyped, const QString &engine) {
  if (privateMode_) return;
  const QUrl persistentUrl = BrowserSecurity::sanitizeUrlForPersistence(url);
  if (!persistentUrl.isValid() || (persistentUrl.scheme() != QLatin1String("http") && persistentUrl.scheme() != QLatin1String("https"))) return;
  if (dalinira::core::frequent_sites::isExcludedUrl(persistentUrl)) return;
  QJsonArray values;
  const QJsonDocument existing = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (existing.isArray()) values = existing.array();
  const QString normalized = persistentUrl.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
  const QString cleanTitle = title.trimmed().left(180);
  const QString recordTitle = (cleanTitle.isEmpty() || I18n::isTranslationOf(QStringLiteral("newtab.title"), cleanTitle))
      ? persistentUrl.host() : cleanTitle;
  int typedCount = 0;
  for (const QJsonValue &value : values) {
    const QJsonObject item = value.toObject();
    if (item.value(QStringLiteral("url")).toString() == normalized) {
      typedCount = std::max(0, item.value(QStringLiteral("typedCount")).toInt());
      break;
    }
  }
  if (isTyped) ++typedCount;
  QJsonArray next;
  QJsonObject current{{QStringLiteral("url"), normalized}, {QStringLiteral("title"), recordTitle},
                      {QStringLiteral("visitedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                      {QStringLiteral("isTyped"), isTyped},
                      {QStringLiteral("typedCount"), typedCount}};
  next.append(current);
  for (const QJsonValue &value : values) {
    const QJsonObject item = value.toObject();
    if (item.value(QStringLiteral("url")).toString() == normalized) continue;
    next.append(item);
    if (next.size() >= 300) break;
  }
  preferences_.setValue(QStringLiteral("history/entries"), QJsonDocument(next).toJson(QJsonDocument::Compact));

  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = frequentSitesStorageKey(scope);
  QHash<QString, QJsonObject> sites;
  QJsonDocument frequentDocument = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray());
  if (!frequentDocument.isArray() && ownsLegacyUnscopedData(scope)) {
    frequentDocument = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/frequentSites")).toByteArray());
  }
  if (frequentDocument.isArray()) {
    for (const QJsonValue &value : frequentDocument.array()) {
      const QJsonObject site = value.toObject();
      const QString key = site.value(QStringLiteral("key")).toString();
      if (!key.isEmpty()) sites.insert(key, site);
    }
  } else if (ownsLegacyUnscopedData(scope)) {
    // Seed the counter from history recorded by builds without one.
    for (const QJsonValue &value : values) {
      const QJsonObject historyItem = value.toObject();
      const QUrl historyUrl(historyItem.value(QStringLiteral("url")).toString());
      if (dalinira::core::frequent_sites::isExcludedUrl(historyUrl)) continue;
      const QString key = frequentSiteKey(historyUrl);
      if (key.isEmpty()) continue;
      QJsonObject site = sites.value(key);
      site.insert(QStringLiteral("key"), key);
      site.insert(QStringLiteral("url"), frequentSiteRootUrl(historyUrl).toString(QUrl::FullyEncoded));
      site.insert(QStringLiteral("iconLookupUrl"), historyUrl.toString(QUrl::FullyEncoded));
      site.insert(QStringLiteral("title"), historyItem.value(QStringLiteral("title")).toString().left(180));
      site.insert(QStringLiteral("visitCount"), site.value(QStringLiteral("visitCount")).toInt() + 1);
      site.insert(QStringLiteral("lastVisitedAt"), historyItem.value(QStringLiteral("visitedAt")).toString());
      if (historyItem.value(QStringLiteral("isTyped")).toBool()) {
        site.insert(QStringLiteral("typedCount"), site.value(QStringLiteral("typedCount")).toInt() + 1);
      }
      sites.insert(key, site);
    }
  }
  const QString siteKey = frequentSiteKey(persistentUrl);
  if (!siteKey.isEmpty()) {
    QJsonObject site = sites.value(siteKey);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime lastVisited = QDateTime::fromString(site.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate);
    int rapidReloads = site.value(QStringLiteral("rapidReloads")).toInt();
    if (lastVisited.isValid() && !isTyped) {
      const qint64 secsSinceLast = lastVisited.secsTo(now);
      if (secsSinceLast >= 0 && secsSinceLast < 10) {
        ++rapidReloads;
      }
    }
    site.insert(QStringLiteral("key"), siteKey);
    site.insert(QStringLiteral("url"), frequentSiteRootUrl(persistentUrl).toString(QUrl::FullyEncoded));
    site.insert(QStringLiteral("iconLookupUrl"), normalized);
    const QString existingTitle = site.value(QStringLiteral("title")).toString();
    const bool isAuthOrError = recordTitle.contains(QLatin1String("login"), Qt::CaseInsensitive)
        || recordTitle.contains(QLatin1String("sign in"), Qt::CaseInsensitive)
        || recordTitle.contains(QLatin1String("404"), Qt::CaseInsensitive)
        || recordTitle.contains(QLatin1String("error"), Qt::CaseInsensitive);
    if (existingTitle.isEmpty() || (!isAuthOrError && (existingTitle == persistentUrl.host() || existingTitle.isEmpty()))) {
      site.insert(QStringLiteral("title"), recordTitle);
    }
    site.insert(QStringLiteral("visitCount"), site.value(QStringLiteral("visitCount")).toInt() + 1);
    site.insert(QStringLiteral("rapidReloads"), rapidReloads);
    site.insert(QStringLiteral("lastVisitedAt"), now.toString(Qt::ISODate));
    if (isTyped) {
      site.insert(QStringLiteral("typedCount"), site.value(QStringLiteral("typedCount")).toInt() + 1);
    }
    sites.insert(siteKey, site);
  }
  QList<QJsonObject> orderedSites = sites.values();
  const QDateTime now = QDateTime::currentDateTimeUtc();
  std::sort(orderedSites.begin(), orderedSites.end(), [&](const QJsonObject &left, const QJsonObject &right) {
    const double leftScore = dalinira::core::frequent_sites::calculateScore(
        left.value(QStringLiteral("visitCount")).toInt(),
        left.value(QStringLiteral("typedCount")).toInt(),
        QDateTime::fromString(left.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate),
        left.value(QStringLiteral("rapidReloads")).toInt(),
        now);
    const double rightScore = dalinira::core::frequent_sites::calculateScore(
        right.value(QStringLiteral("visitCount")).toInt(),
        right.value(QStringLiteral("typedCount")).toInt(),
        QDateTime::fromString(right.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate),
        right.value(QStringLiteral("rapidReloads")).toInt(),
        now);
    if (std::abs(leftScore - rightScore) > 0.001) return leftScore > rightScore;
    return left.value(QStringLiteral("lastVisitedAt")).toString() > right.value(QStringLiteral("lastVisitedAt")).toString();
  });
  QJsonArray frequentValues;
  const qsizetype maxCount = std::min<qsizetype>(100, orderedSites.size());
  for (qsizetype i = 0; i < maxCount; ++i) frequentValues.append(orderedSites.at(i));
  preferences_.setValue(scopeKey, QJsonDocument(frequentValues).toJson(QJsonDocument::Compact));
  if (ownsLegacyUnscopedData(scope)) {
    preferences_.setValue(QStringLiteral("history/frequentSites"), QJsonDocument(frequentValues).toJson(QJsonDocument::Compact));
  }
  preferences_.sync();
  emit historyChanged();
}

void BrowserProfileService::importHistoryEntries(const QList<HistoryImportEntry> &entries,
                                                 const QString &engine) {
  if (privateMode_ || entries.isEmpty()) return;

  QHash<QString, QJsonObject> historyByUrl;
  const QJsonDocument existingHistory = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (existingHistory.isArray()) {
    for (const QJsonValue &value : existingHistory.array()) {
      const QJsonObject item = value.toObject();
      const QString url = item.value(QStringLiteral("url")).toString();
      if (!url.isEmpty()) historyByUrl.insert(url, item);
    }
  }

  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = frequentSitesStorageKey(scope);
  QHash<QString, QJsonObject> sites;
  const QJsonDocument existingSites = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray());
  if (existingSites.isArray()) {
    for (const QJsonValue &value : existingSites.array()) {
      const QJsonObject item = value.toObject();
      const QString key = item.value(QStringLiteral("key")).toString();
      if (!key.isEmpty()) sites.insert(key, item);
    }
  }

  for (const auto &entry : entries) {
    const QUrl url = BrowserSecurity::sanitizeUrlForPersistence(entry.url);
    if (!url.isValid() || (url.scheme() != QLatin1String("http") &&
                           url.scheme() != QLatin1String("https")) ||
        dalinira::core::frequent_sites::isExcludedUrl(url)) {
      continue;
    }

    const QString normalized = url.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
    const QDateTime visitedAt = entry.visitedAt.isValid()
        ? entry.visitedAt.toUTC() : QDateTime::currentDateTimeUtc();
    const QString title = entry.title.trimmed().left(180).isEmpty()
        ? url.host() : entry.title.trimmed().left(180);
    const QJsonObject previous = historyByUrl.value(normalized);
    const QDateTime previousVisit = QDateTime::fromString(
        previous.value(QStringLiteral("visitedAt")).toString(), Qt::ISODate);
    if (!previousVisit.isValid() || visitedAt >= previousVisit) {
      historyByUrl.insert(normalized, QJsonObject{
          {QStringLiteral("url"), normalized},
          {QStringLiteral("title"), title},
          {QStringLiteral("visitedAt"), visitedAt.toString(Qt::ISODate)},
          {QStringLiteral("isTyped"), entry.typedCount > 0},
          {QStringLiteral("typedCount"), std::max(0, entry.typedCount)}});
    }

    const QString key = frequentSiteKey(url);
    if (key.isEmpty()) continue;
    QJsonObject site = sites.value(key);
    const QDateTime previousSiteVisit = QDateTime::fromString(
        site.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate);
    site.insert(QStringLiteral("key"), key);
    site.insert(QStringLiteral("url"), frequentSiteRootUrl(url).toString(QUrl::FullyEncoded));
    site.insert(QStringLiteral("iconLookupUrl"), normalized);
    site.insert(QStringLiteral("title"), title);
    site.insert(QStringLiteral("visitCount"),
                std::max(site.value(QStringLiteral("visitCount")).toInt(),
                         std::max(1, entry.visitCount)));
    site.insert(QStringLiteral("typedCount"),
                std::max(site.value(QStringLiteral("typedCount")).toInt(),
                         std::max(0, entry.typedCount)));
    if (!previousSiteVisit.isValid() || visitedAt >= previousSiteVisit) {
      site.insert(QStringLiteral("lastVisitedAt"), visitedAt.toString(Qt::ISODate));
    }
    sites.insert(key, site);
  }

  QList<QJsonObject> orderedHistory = historyByUrl.values();
  std::sort(orderedHistory.begin(), orderedHistory.end(), [](const QJsonObject &left,
                                                             const QJsonObject &right) {
    return left.value(QStringLiteral("visitedAt")).toString() >
           right.value(QStringLiteral("visitedAt")).toString();
  });
  QJsonArray historyValues;
  const qsizetype historyCount = std::min<qsizetype>(300, orderedHistory.size());
  for (qsizetype i = 0; i < historyCount; ++i) historyValues.append(orderedHistory.at(i));

  QList<QJsonObject> orderedSites = sites.values();
  const QDateTime now = QDateTime::currentDateTimeUtc();
  std::sort(orderedSites.begin(), orderedSites.end(), [&](const QJsonObject &left,
                                                          const QJsonObject &right) {
    return dalinira::core::frequent_sites::calculateScore(
               left.value(QStringLiteral("visitCount")).toInt(),
               left.value(QStringLiteral("typedCount")).toInt(),
               QDateTime::fromString(left.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate),
               left.value(QStringLiteral("rapidReloads")).toInt(), now) >
           dalinira::core::frequent_sites::calculateScore(
               right.value(QStringLiteral("visitCount")).toInt(),
               right.value(QStringLiteral("typedCount")).toInt(),
               QDateTime::fromString(right.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate),
               right.value(QStringLiteral("rapidReloads")).toInt(), now);
  });
  QJsonArray frequentValues;
  const qsizetype siteCount = std::min<qsizetype>(100, orderedSites.size());
  for (qsizetype i = 0; i < siteCount; ++i) frequentValues.append(orderedSites.at(i));

  preferences_.setValue(QStringLiteral("history/entries"),
                        QJsonDocument(historyValues).toJson(QJsonDocument::Compact));
  preferences_.setValue(scopeKey, QJsonDocument(frequentValues).toJson(QJsonDocument::Compact));
  if (ownsLegacyUnscopedData(scope)) {
    preferences_.setValue(QStringLiteral("history/frequentSites"),
                          QJsonDocument(frequentValues).toJson(QJsonDocument::Compact));
  }
  preferences_.sync();
  emit historyChanged();
}

bool BrowserProfileService::updateHistoryTitle(const QUrl &url, const QString &title) {
  const QUrl persistentUrl = BrowserSecurity::sanitizeUrlForPersistence(url);
  if (!persistentUrl.isValid() || (persistentUrl.scheme() != QLatin1String("http") && persistentUrl.scheme() != QLatin1String("https"))) return false;

  const QString cleanTitle = title.trimmed().left(180);
  if (cleanTitle.isEmpty() || I18n::isTranslationOf(QStringLiteral("newtab.title"), cleanTitle)
      || cleanTitle == persistentUrl.toString()) return false;

  const QString normalized = persistentUrl.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
  bool changed = false;

  // 1. Update title in history/entries in-place (do not modify visitedAt or visit count)
  const QJsonDocument existing = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (existing.isArray()) {
    QJsonArray next;
    for (const QJsonValue &value : existing.array()) {
      QJsonObject item = value.toObject();
      if (item.value(QStringLiteral("url")).toString() == normalized) {
        if (item.value(QStringLiteral("title")).toString() != cleanTitle) {
          item.insert(QStringLiteral("title"), cleanTitle);
          changed = true;
        }
      }
      next.append(item);
    }
    if (changed) {
      preferences_.setValue(QStringLiteral("history/entries"), QJsonDocument(next).toJson(QJsonDocument::Compact));
    }
  }

  // 2. Update title in frequent sites across all engine scopes
  const QString siteKey = frequentSiteKey(persistentUrl);
  if (!siteKey.isEmpty()) {
    const QStringList keys = {QStringLiteral("history/frequentSites"),
                              QStringLiteral("newtab/chromium/frequentSites"),
                              QStringLiteral("newtab/webkit/frequentSites"),
                               QStringLiteral("newtab/gecko/frequentSites")};
    for (const QString &k : keys) {
      const QJsonDocument frequentDoc = QJsonDocument::fromJson(preferences_.value(k).toByteArray());
      if (frequentDoc.isArray()) {
        QJsonArray nextFrequent;
        bool frequentUpdated = false;
        for (const QJsonValue &val : frequentDoc.array()) {
          QJsonObject site = val.toObject();
          if (site.value(QStringLiteral("key")).toString() == siteKey) {
            if (site.value(QStringLiteral("title")).toString() != cleanTitle) {
              site.insert(QStringLiteral("title"), cleanTitle);
              frequentUpdated = true;
              changed = true;
            }
          }
          nextFrequent.append(site);
        }
        if (frequentUpdated) {
          preferences_.setValue(k, QJsonDocument(nextFrequent).toJson(QJsonDocument::Compact));
        }
      }
    }
  }

  if (changed) {
    preferences_.sync();
    emit historyChanged();
    return true;
  }
  return false;
}

QList<BrowserHistoryEntry> BrowserProfileService::recentHistory() const {
  QList<BrowserHistoryEntry> entries;
  const QJsonDocument document = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (!document.isArray()) return entries;
  for (const QJsonValue &value : document.array()) {
    const QJsonObject item = value.toObject();
    const QUrl url = BrowserSecurity::sanitizeUrlForPersistence(QUrl(item.value(QStringLiteral("url")).toString()));
    if (!url.isValid()) continue;
    entries.append({item.value(QStringLiteral("title")).toString(), url,
                    QDateTime::fromString(item.value(QStringLiteral("visitedAt")).toString(), Qt::ISODate)});
  }
  return entries;
}

QList<BrowserFrequentSite> BrowserProfileService::frequentSites(int limit) const {
  return frequentSites(limit, QString{});
}

QList<BrowserFrequentSite> BrowserProfileService::frequentSites(int limit, const QString &engine) const {
  QList<BrowserFrequentSite> sites;
  if (limit <= 0) return sites;
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = frequentSitesStorageKey(scope);
  QJsonDocument document = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray());
  if (!document.isArray() && ownsLegacyUnscopedData(scope)) {
    document = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/frequentSites")).toByteArray());
  }
  if (document.isArray()) {
    for (const QJsonValue &value : document.array()) {
      const QJsonObject item = value.toObject();
      const QUrl url = BrowserSecurity::sanitizeUrlForPersistence(QUrl(item.value(QStringLiteral("url")).toString()));
      const QUrl iconLookupUrl = BrowserSecurity::sanitizeUrlForPersistence(QUrl(item.value(QStringLiteral("iconLookupUrl")).toString()));
      const int visitCount = item.value(QStringLiteral("visitCount")).toInt();
      const int typedCount = item.value(QStringLiteral("typedCount")).toInt();
      if (!url.isValid() || visitCount <= 0) continue;
      sites.append({item.value(QStringLiteral("title")).toString(), url,
                    iconLookupUrl.isValid() ? iconLookupUrl : url, visitCount, typedCount,
                    QDateTime::fromString(item.value(QStringLiteral("lastVisitedAt")).toString(), Qt::ISODate)});
    }
  } else if (ownsLegacyUnscopedData(scope)) {
    QHash<QString, BrowserFrequentSite> migrated;
    for (const BrowserHistoryEntry &entry : recentHistory()) {
      const QString key = frequentSiteKey(entry.url);
      if (key.isEmpty()) continue;
      BrowserFrequentSite site = migrated.value(key);
      site.title = entry.title;
      site.url = frequentSiteRootUrl(entry.url);
      site.iconLookupUrl = entry.url;
      ++site.visitCount;
      if (!site.lastVisitedAt.isValid() || entry.visitedAt > site.lastVisitedAt) site.lastVisitedAt = entry.visitedAt;
      migrated.insert(key, site);
    }
    sites = migrated.values();
  }
  const QDateTime now = QDateTime::currentDateTimeUtc();
  std::sort(sites.begin(), sites.end(), [&](const BrowserFrequentSite &left, const BrowserFrequentSite &right) {
    const double leftScore = dalinira::core::frequent_sites::calculateScore(
        left.visitCount, left.typedCount, left.lastVisitedAt, 0, now);
    const double rightScore = dalinira::core::frequent_sites::calculateScore(
        right.visitCount, right.typedCount, right.lastVisitedAt, 0, now);
    if (std::abs(leftScore - rightScore) > 0.001) return leftScore > rightScore;
    return left.lastVisitedAt > right.lastVisitedAt;
  });
  if (sites.isEmpty() || limit <= 0) return {};
  const qsizetype count = std::min<qsizetype>(limit, sites.size());
  return sites.mid(0, count);
}

QStringList BrowserProfileService::hiddenFrequentSites() const {
  return hiddenFrequentSites(QString{});
}

QStringList BrowserProfileService::hiddenFrequentSites(const QString &engine) const {
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = hiddenFrequentSitesStorageKey(scope);
  if (preferences_.contains(scopeKey)) {
    return preferences_.value(scopeKey).toStringList();
  }
  if (ownsLegacyUnscopedData(scope)) {
    if (preferences_.contains(QStringLiteral("newtab/hiddenFrequentSites"))) {
      return preferences_.value(QStringLiteral("newtab/hiddenFrequentSites")).toStringList();
    }
    return dalinira::ui_profile::getVisualValue(QStringLiteral("browser/hiddenFrequentSites")).toStringList();
  }
  return dalinira::ui_profile::getVisualValue(QStringLiteral("browser/%1/hiddenFrequentSites").arg(scope)).toStringList();
}

bool BrowserProfileService::hideFrequentSite(const QUrl &url) {
  return hideFrequentSite(url, QString{});
}

bool BrowserProfileService::hideFrequentSite(const QUrl &url, const QString &engine) {
  if (privateMode_) return false;
  QUrl normalizedUrl = url;
  if (normalizedUrl.scheme().isEmpty() && !normalizedUrl.path().isEmpty()) {
    normalizedUrl = QUrl::fromUserInput(url.toString());
  }
  const QString key = dalinira::core::frequent_sites::frequentSiteKey(normalizedUrl);
  if (key.isEmpty()) return false;
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = hiddenFrequentSitesStorageKey(scope);
  QStringList hidden = hiddenFrequentSites(scope);
  bool found = false;
  for (const QString &item : hidden) {
    if (item.compare(key, Qt::CaseInsensitive) == 0) {
      found = true;
      break;
    }
  }
  if (!found) {
    hidden.append(key);
    preferences_.setValue(scopeKey, hidden);
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/%1/hiddenFrequentSites").arg(scope), hidden);
    if (ownsLegacyUnscopedData(scope)) {
      preferences_.setValue(QStringLiteral("newtab/hiddenFrequentSites"), hidden);
      dalinira::ui_profile::setVisualValue(QStringLiteral("browser/hiddenFrequentSites"), hidden);
    }
    preferences_.sync();
    emit historyChanged();
    return true;
  }
  return false;
}

bool BrowserProfileService::restoreHiddenFrequentSites() {
  return restoreHiddenFrequentSites(QString{});
}

bool BrowserProfileService::restoreHiddenFrequentSites(const QString &engine) {
  if (privateMode_) return false;
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = hiddenFrequentSitesStorageKey(scope);
  preferences_.remove(scopeKey);
  dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/%1/hiddenFrequentSites").arg(scope));
  if (ownsLegacyUnscopedData(scope)) {
    preferences_.remove(QStringLiteral("newtab/hiddenFrequentSites"));
    dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/hiddenFrequentSites"));
  }
  preferences_.sync();
  emit historyChanged();
  return true;
}

bool BrowserProfileService::isFrequentSiteHidden(const QUrl &url, const QString &engine) const {
  QUrl normalizedUrl = url;
  if (normalizedUrl.scheme().isEmpty() && !normalizedUrl.path().isEmpty()) {
    normalizedUrl = QUrl::fromUserInput(url.toString());
  }
  const QString key = dalinira::core::frequent_sites::frequentSiteKey(normalizedUrl);
  if (key.isEmpty()) return false;
  for (const QString &item : hiddenFrequentSites(engine)) {
    if (item.compare(key, Qt::CaseInsensitive) == 0) return true;
    const QString itemKey = dalinira::core::frequent_sites::frequentSiteKey(QUrl::fromUserInput(item));
    if (!itemKey.isEmpty() && itemKey.compare(key, Qt::CaseInsensitive) == 0) return true;
  }
  return false;
}

QList<BrowserProfileService::QuickAccessItem> BrowserProfileService::quickAccessItems(const QString &engine) const {
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = quickAccessStorageKey(scope);
  QList<QuickAccessItem> items;
  if (preferences_.contains(scopeKey)) {
    const QJsonDocument doc = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray());
    if (doc.isArray()) {
      for (const QJsonValue &val : doc.array()) {
        const QJsonObject obj = val.toObject();
        const QUrl u = BrowserSecurity::sanitizeUrlForPersistence(QUrl(obj.value(QStringLiteral("url")).toString()));
        if (u.isValid()) {
          QString t = obj.value(QStringLiteral("title")).toString();
          if (t.isEmpty()) t = u.host();
          items.append({u, t});
        }
      }
    }
    return items;
  }
  // The retired default engine's Quick Access started from the root bookmarks;
  // Gecko inherits that data (ownsLegacyUnscopedData) and starts the same way
  // until it stores a list of its own. The Gecko-only migration had dropped
  // this seeding with the old chromium branch (smart_omnibox_phase2_1_test).
  if (ownsLegacyUnscopedData(scope)) {
    for (const auto &bm : bookmarkItems()) {
      if (bm.folder.isEmpty()) {
        items.append({bm.url, bm.title.isEmpty() ? bm.url.host() : bm.title});
      }
    }
    if (items.isEmpty()) {
      for (const QUrl &u : bookmarks()) {
        items.append({u, u.host()});
      }
    }
    return items;
  }
  return {};
}

QList<QUrl> BrowserProfileService::quickAccess(const QString &engine) const {
  QList<QUrl> urls;
  for (const auto &item : quickAccessItems(engine)) {
    if (!urls.contains(item.url)) urls.append(item.url);
  }
  return urls;
}

bool BrowserProfileService::isQuickAccess(const QUrl &url, const QString &engine) const {
  const QString scope = normalizeEngineScope(engine);
  const QString normalized = url.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
  for (const auto &item : quickAccessItems(scope)) {
    if (item.url.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded) == normalized) return true;
  }
  return false;
}

bool BrowserProfileService::toggleQuickAccess(const QUrl &url, const QString &title, const QString &engine) {
  const QString scope = normalizeEngineScope(engine);
  if (isQuickAccess(url, scope)) {
    return removeQuickAccess(url, scope);
  }
  return addQuickAccess(url, title, scope);
}

bool BrowserProfileService::moveQuickAccess(const QUrl &url, int toIndex, const QString &engine) {
  if (privateMode_) return false;
  const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(url);
  if (!safe.isValid()) return false;
  const QString scope = normalizeEngineScope(engine);
  QJsonArray list;
  for (const auto &item : quickAccessItems(scope)) {
    list.append(QJsonObject{{QStringLiteral("url"), item.url.toString(QUrl::FullyEncoded)}, {QStringLiteral("title"), item.title}});
  }
  const QString encoded = safe.toString(QUrl::FullyEncoded);
  int from = -1;
  for (int i = 0; i < list.size(); ++i) {
    if (list.at(i).toObject().value(QStringLiteral("url")).toString() == encoded) {
      from = i;
      break;
    }
  }
  if (from < 0) return false;
  const int to = std::clamp(toIndex, 0, int(list.size()) - 1);
  if (to == from) return false;
  const QJsonValue moved = list.takeAt(from);
  list.insert(to, moved);
  preferences_.setValue(quickAccessStorageKey(scope), QJsonDocument(list).toJson(QJsonDocument::Compact));
  preferences_.sync();
  emit quickAccessChanged();
  emit historyChanged();
  return true;
}

bool BrowserProfileService::addQuickAccess(const QUrl &url, const QString &title, const QString &engine) {
  if (privateMode_) return false;
  const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(url);
  if (!safe.isValid()) return false;
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = quickAccessStorageKey(scope);
  QJsonArray list;
  if (preferences_.contains(scopeKey)) {
    list = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray()).array();
  } else if (ownsLegacyUnscopedData(scope)) {
    for (const auto &b : quickAccessItems(scope)) {
      list.append(QJsonObject{{QStringLiteral("url"), b.url.toString(QUrl::FullyEncoded)}, {QStringLiteral("title"), b.title}});
    }
  }
  const QString encoded = safe.toString(QUrl::FullyEncoded);
  for (const QJsonValue &v : list) {
    if (v.toObject().value(QStringLiteral("url")).toString() == encoded) return false;
  }
  QString t = title.trimmed();
  if (t.isEmpty()) t = safe.host();
  list.append(QJsonObject{{QStringLiteral("url"), encoded}, {QStringLiteral("title"), t}});
  preferences_.setValue(scopeKey, QJsonDocument(list).toJson(QJsonDocument::Compact));
  preferences_.sync();
  emit quickAccessChanged();
  emit historyChanged();
  return true;
}

bool BrowserProfileService::removeQuickAccess(const QUrl &url, const QString &engine) {
  if (privateMode_) return false;
  const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(url);
  if (!safe.isValid()) return false;
  const QString scope = normalizeEngineScope(engine);
  const QString scopeKey = quickAccessStorageKey(scope);
  QJsonArray list;
  if (preferences_.contains(scopeKey)) {
    list = QJsonDocument::fromJson(preferences_.value(scopeKey).toByteArray()).array();
  } else if (ownsLegacyUnscopedData(scope)) {
    for (const auto &b : quickAccessItems(scope)) {
      if (b.url != safe) {
        list.append(QJsonObject{{QStringLiteral("url"), b.url.toString(QUrl::FullyEncoded)}, {QStringLiteral("title"), b.title}});
      }
    }
    preferences_.setValue(scopeKey, QJsonDocument(list).toJson(QJsonDocument::Compact));
    preferences_.sync();
    emit quickAccessChanged();
    emit historyChanged();
    return true;
  }
  const QString encoded = safe.toString(QUrl::FullyEncoded);
  QJsonArray updated;
  bool removed = false;
  for (const QJsonValue &v : list) {
    if (v.toObject().value(QStringLiteral("url")).toString() == encoded) {
      removed = true;
      continue;
    }
    updated.append(v);
  }
  if (removed) {
    preferences_.setValue(scopeKey, QJsonDocument(updated).toJson(QJsonDocument::Compact));
    preferences_.sync();
    emit quickAccessChanged();
    emit historyChanged();
    return true;
  }
  return false;
}

void BrowserProfileService::recordSearch(const QString &query) {
  const QString cleanQuery = query.simplified().left(256);
  // A private window keeps no search history (restored: this guarded the
  // retired off-the-record engine profile before the Gecko-only migration).
  if (cleanQuery.isEmpty() || privateMode_) return;

  QJsonArray existingValues;
  const QJsonDocument existing = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("search/history")).toByteArray());
  if (existing.isArray()) existingValues = existing.array();

  int useCount = 1;
  for (const QJsonValue &value : existingValues) {
    const QJsonObject item = value.toObject();
    if (item.value(QStringLiteral("query")).toString().compare(cleanQuery, Qt::CaseInsensitive) == 0) {
      useCount = std::max(0, item.value(QStringLiteral("useCount")).toInt()) + 1;
      break;
    }
  }

  QJsonArray next;
  next.append(QJsonObject{
      {QStringLiteral("query"), cleanQuery},
      {QStringLiteral("searchedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
      {QStringLiteral("useCount"), useCount}});
  for (const QJsonValue &value : existingValues) {
    const QJsonObject item = value.toObject();
    const QString storedQuery = item.value(QStringLiteral("query")).toString().simplified().left(256);
    if (storedQuery.isEmpty() || storedQuery.compare(cleanQuery, Qt::CaseInsensitive) == 0) continue;
    next.append(item);
    if (next.size() >= 100) break;
  }
  preferences_.setValue(QStringLiteral("search/history"),
                        QJsonDocument(next).toJson(QJsonDocument::Compact));
  preferences_.sync();
  emit historyChanged();
}

QStringList BrowserProfileService::recentSearches(const QString &query, int limit) const {
  QStringList result;
  if (limit <= 0 || privateMode_) return result;
  const QString needle = query.simplified();
  const QJsonDocument document = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("search/history")).toByteArray());
  if (!document.isArray()) return result;
  for (const QJsonValue &value : document.array()) {
    const QString storedQuery = value.toObject().value(QStringLiteral("query")).toString().simplified().left(256);
    if (storedQuery.isEmpty() || (!needle.isEmpty() && !storedQuery.contains(needle, Qt::CaseInsensitive))) continue;
    result.append(storedQuery);
    if (result.size() >= limit) break;
  }
  return result;
}

bool BrowserProfileService::removeSearchHistory(const QString &query) {
  const QString cleanQuery = query.simplified().left(256);
  if (cleanQuery.isEmpty() || privateMode_) return false;
  const QJsonDocument document = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("search/history")).toByteArray());
  if (!document.isArray()) return false;
  QJsonArray remaining;
  bool removed = false;
  for (const QJsonValue &value : document.array()) {
    const QString storedQuery = value.toObject().value(QStringLiteral("query")).toString().simplified();
    if (storedQuery.compare(cleanQuery, Qt::CaseInsensitive) == 0) {
      removed = true;
      continue;
    }
    remaining.append(value);
  }
  if (!removed) return false;
  preferences_.setValue(QStringLiteral("search/history"),
                        QJsonDocument(remaining).toJson(QJsonDocument::Compact));
  preferences_.sync();
  emit historyChanged();
  return true;
}

void BrowserProfileService::clearSearchHistory() {
  preferences_.remove(QStringLiteral("search/history"));
  preferences_.sync();
  emit historyChanged();
}

void BrowserProfileService::clearHistory() {
  preferences_.remove(QStringLiteral("history/entries"));
  preferences_.remove(QStringLiteral("history/frequentSites"));
  preferences_.remove(QStringLiteral("search/history"));
  preferences_.sync();
  emit historyChanged();
}

void BrowserProfileService::clearHistorySince(const QDateTime &sinceUtc) {
  if (!sinceUtc.isValid()) {
    clearHistory();
    return;
  }
  const QJsonDocument existing = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (existing.isArray()) {
    QJsonArray kept;
    for (const QJsonValue &val : existing.array()) {
      const QJsonObject obj = val.toObject();
      const QDateTime dt = QDateTime::fromString(obj.value(QStringLiteral("visitedAt")).toString(), Qt::ISODate);
      if (!dt.isValid() || dt.toUTC() < sinceUtc.toUTC()) {
        kept.append(val);
      }
    }
    preferences_.setValue(QStringLiteral("history/entries"), QJsonDocument(kept).toJson(QJsonDocument::Compact));
  }
  preferences_.sync();
  emit historyChanged();
}

QList<BrowserDownloadEntry> BrowserProfileService::recentDownloads() const {
  QList<BrowserDownloadEntry> result = downloads_;
  if (generalDownloadManager_) {
    for (const GeneralDownloadJob &job : generalDownloadManager_->jobs())
      result.prepend({job.fileName, job.targetPath, GeneralDownloadManager::stateText(job.state)});
  }
  return result;
}

int BrowserProfileService::recentDownloadCount() const {
  return static_cast<int>(recentDownloads().size());
}

QList<BrowserDownloadEntry> BrowserProfileService::nativeDownloads() const { return downloads_; }

void BrowserProfileService::rememberClosedTab(const QUrl &url, const QString &title) {
  if (!url.isValid()) return;
  closedTabs_.prepend({title.left(180), url, QDateTime::currentDateTimeUtc()});
  while (closedTabs_.size() > 25) closedTabs_.removeLast();
  emit closedTabsChanged();
}

bool BrowserProfileService::hasClosedTabs() const { return !closedTabs_.isEmpty(); }

std::optional<ClosedTabEntry> BrowserProfileService::takeMostRecentClosedTab() {
  if (closedTabs_.isEmpty()) return std::nullopt;
  const auto entry = closedTabs_.takeFirst();
  emit closedTabsChanged();
  return entry;
}

const QList<ClosedTabEntry> &BrowserProfileService::closedTabs() const {
  return closedTabs_;
}

std::optional<ClosedTabEntry> BrowserProfileService::takeClosedTab(int index) {
  if (index < 0 || index >= closedTabs_.size()) return std::nullopt;
  const auto entry = closedTabs_.takeAt(index);
  emit closedTabsChanged();
  return entry;
}

QString BrowserProfileService::configuredSearchEngineId() const {
  return preferences_.value(QStringLiteral("browser/searchEngine"), QStringLiteral("DuckDuckGo")).toString();
}

QString BrowserProfileService::searchEngine() const {
  const QString stored = preferences_.value(QStringLiteral("browser/searchEngine"), QStringLiteral("DuckDuckGo")).toString();
  if (stored.compare(QLatin1String("Brave Search"), Qt::CaseInsensitive) == 0 ||
      stored.compare(QLatin1String("Brave"), Qt::CaseInsensitive) == 0 ||
      stored.compare(QLatin1String("Bing"), Qt::CaseInsensitive) == 0) {
    return QStringLiteral("Google");
  }
  static const QStringList builtIns{QStringLiteral("Google"), QStringLiteral("DuckDuckGo"), QStringLiteral("Startpage"), QStringLiteral("Mojeek")};
  if (builtIns.contains(stored)) return stored;
  for (const auto &custom : customSearchEngines()) if (custom.name == stored) return stored;
  return QStringLiteral("DuckDuckGo");
}

void BrowserProfileService::setSearchEngine(const QString &engine) {
  QString trimmed = engine.trimmed();
  if (trimmed.isEmpty()) return;
  if (trimmed.compare(QLatin1String("Brave Search"), Qt::CaseInsensitive) == 0 ||
      trimmed.compare(QLatin1String("Brave"), Qt::CaseInsensitive) == 0 ||
      trimmed.compare(QLatin1String("Bing"), Qt::CaseInsensitive) == 0) {
    trimmed = QStringLiteral("Google");
  }
  static const QStringList builtIns{QStringLiteral("Google"), QStringLiteral("DuckDuckGo"), QStringLiteral("Startpage"), QStringLiteral("Mojeek")};
  bool known = builtIns.contains(trimmed);
  for (const auto &custom : customSearchEngines()) known = known || custom.name == trimmed;
  if (!known) return;
  if (searchEngine() == trimmed) return;
  preferences_.setValue(QStringLiteral("browser/searchEngine"), trimmed);
  preferences_.sync();
  emit searchEngineChanged(trimmed);
}

QList<CustomSearchEngine> BrowserProfileService::customSearchEngines() const {
  QList<CustomSearchEngine> result;
  const QJsonArray stored = QJsonDocument::fromJson(
      preferences_.value(QStringLiteral("browser/customSearchEngines")).toByteArray()).array();
  for (const QJsonValue &value : stored) {
    const QJsonObject item = value.toObject();
    const QString name = item.value(QStringLiteral("name")).toString().trimmed();
    const QString urlTemplate = item.value(QStringLiteral("template")).toString().trimmed();
    if (!name.isEmpty() && isValidSearchTemplate(urlTemplate)) result.push_back({name, urlTemplate});
  }
  return result;
}

bool BrowserProfileService::isValidSearchTemplate(const QString &urlTemplate) {
  const QString value = urlTemplate.trimmed();
  if (value.count(QStringLiteral("%s")) != 1) return false;
  QString probe = value;
  probe.replace(QStringLiteral("%s"), QStringLiteral("dalinira-query"));
  const QUrl url(probe, QUrl::StrictMode);
  return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty()
      && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http"));
}

bool BrowserProfileService::saveCustomSearchEngine(const QString &name, const QString &urlTemplate,
                                                   const QString &previousName) {
  const QString cleanName = name.trimmed().left(80);
  const QString cleanTemplate = urlTemplate.trimmed();
  static const QStringList builtIns{QStringLiteral("DuckDuckGo"), QStringLiteral("Google")};
  if (cleanName.isEmpty() || builtIns.contains(cleanName, Qt::CaseInsensitive)
      || !isValidSearchTemplate(cleanTemplate)) return false;
  const bool replacingDefault = !previousName.isEmpty()
      && preferences_.value(QStringLiteral("browser/searchEngine")).toString() == previousName;
  auto engines = customSearchEngines();
  int replaceIndex = -1;
  for (int i = 0; i < engines.size(); ++i) {
    if ((!previousName.isEmpty() && engines[i].name == previousName)
        || engines[i].name.compare(cleanName, Qt::CaseInsensitive) == 0) {
      replaceIndex = i;
      break;
    }
  }
  if (replaceIndex >= 0) engines[replaceIndex] = {cleanName, cleanTemplate};
  else engines.push_back({cleanName, cleanTemplate});
  QJsonArray json;
  for (const auto &engine : engines)
    json.append(QJsonObject{{QStringLiteral("name"), engine.name}, {QStringLiteral("template"), engine.urlTemplate}});
  preferences_.setValue(QStringLiteral("browser/customSearchEngines"), QJsonDocument(json).toJson(QJsonDocument::Compact));
  if (replacingDefault) {
    preferences_.setValue(QStringLiteral("browser/searchEngine"), cleanName);
    emit searchEngineChanged(cleanName);
  }
  preferences_.sync();
  return true;
}

bool BrowserProfileService::removeCustomSearchEngine(const QString &name) {
  auto engines = customSearchEngines();
  const qsizetype before = engines.size();
  engines.removeIf([&](const CustomSearchEngine &engine) { return engine.name == name; });
  if (engines.size() == before) return false;
  QJsonArray json;
  for (const auto &engine : engines)
    json.append(QJsonObject{{QStringLiteral("name"), engine.name}, {QStringLiteral("template"), engine.urlTemplate}});
  preferences_.setValue(QStringLiteral("browser/customSearchEngines"), QJsonDocument(json).toJson(QJsonDocument::Compact));
  if (preferences_.value(QStringLiteral("browser/searchEngine")).toString() == name) {
    preferences_.setValue(QStringLiteral("browser/searchEngine"), QStringLiteral("DuckDuckGo"));
    emit searchEngineChanged(QStringLiteral("DuckDuckGo"));
  }
  preferences_.sync();
  return true;
}

QUrl BrowserProfileService::searchUrlForEngine(const QString &engine, const QString &query) const {
  for (const auto &custom : customSearchEngines()) {
    if (custom.name != engine) continue;
    QString resolved = custom.urlTemplate;
    resolved.replace(QStringLiteral("%s"), QString::fromLatin1(QUrl::toPercentEncoding(query.trimmed())));
    const QUrl url(resolved, QUrl::StrictMode);
    return isValidSearchTemplate(custom.urlTemplate) ? url : QUrl{};
  }
  const auto &def = dalinira::core::searchEngineDefinition(engine);
  QUrl url(QString::fromLatin1(def.searchUrl));
  QUrlQuery parameters;
  const QString paramName = (def.queryParam && def.queryParam[0]) ? QString::fromLatin1(def.queryParam) : QStringLiteral("q");
  parameters.addQueryItem(paramName, query.trimmed());
  url.setQuery(parameters);
  return url;
}


QList<QUrl> BrowserProfileService::bookmarks() const {
  QList<QUrl> result;
  const QStringList stored = preferences_.value(QStringLiteral("bookmarks/urls")).toStringList();
  for (const QString &value : stored) {
    const QUrl url = BrowserSecurity::sanitizeUrlForPersistence(QUrl(value));
    if (url.isValid() && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"))) result.append(url);
  }
  return result;
}

bool BrowserProfileService::isBookmarked(const QUrl &url) const {
  const QString normalized = BrowserSecurity::sanitizeUrlForPersistence(url).toString(QUrl::FullyEncoded);
  for (const QUrl &bookmark : bookmarks()) {
    if (bookmark.toString(QUrl::FullyEncoded) == normalized) return true;
  }
  return false;
}

bool BrowserProfileService::toggleBookmark(const QUrl &url) {
  if (isBookmarked(url)) {
    removeBookmark(url);
    return false;
  }
  return addBookmark(url, url.host(), QString{});
}

void BrowserProfileService::sanitizeStoredPersistentUrls() {
  const auto isPersistentWebUrl = [](const QUrl &url) {
    return url.isValid() && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
  };
  bool changed = false;
  QJsonArray history;
  const QJsonDocument historyDocument = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (historyDocument.isArray()) {
    for (const QJsonValue &value : historyDocument.array()) {
      QJsonObject item = value.toObject();
      const QString original = item.value(QStringLiteral("url")).toString();
      const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(QUrl(original));
      if (!isPersistentWebUrl(safe)) { changed = true; continue; }
      const QString encoded = safe.toString(QUrl::FullyEncoded);
      if (encoded != original) { item.insert(QStringLiteral("url"), encoded); changed = true; }
      history.append(item);
    }
    if (changed) preferences_.setValue(QStringLiteral("history/entries"), QJsonDocument(history).toJson(QJsonDocument::Compact));
  }

  bool frequentChanged = false;
  QJsonArray frequent;
  const QJsonDocument frequentDocument = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/frequentSites")).toByteArray());
  if (frequentDocument.isArray()) {
    for (const QJsonValue &value : frequentDocument.array()) {
      QJsonObject item = value.toObject();
      for (const QString &field : {QStringLiteral("url"), QStringLiteral("iconLookupUrl")}) {
        const QString original = item.value(field).toString();
        if (original.isEmpty()) continue;
        const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(QUrl(original));
        if (!isPersistentWebUrl(safe)) { item.remove(field); frequentChanged = true; continue; }
        const QString encoded = safe.toString(QUrl::FullyEncoded);
        if (encoded != original) { item.insert(field, encoded); frequentChanged = true; }
      }
      frequent.append(item);
    }
    if (frequentChanged) preferences_.setValue(QStringLiteral("history/frequentSites"), QJsonDocument(frequent).toJson(QJsonDocument::Compact));
  }

  QStringList safeBookmarks;
  const QStringList bookmarks = preferences_.value(QStringLiteral("bookmarks/urls")).toStringList();
  for (const QString &original : bookmarks) {
    const QUrl safe = BrowserSecurity::sanitizeUrlForPersistence(QUrl(original));
    if (isPersistentWebUrl(safe)) safeBookmarks.append(safe.toString(QUrl::FullyEncoded));
  }
  if (safeBookmarks != bookmarks) { preferences_.setValue(QStringLiteral("bookmarks/urls"), safeBookmarks); changed = true; }
  if (changed || frequentChanged) preferences_.sync();
}

SearchSuggestionService *BrowserProfileService::searchSuggestions() const {
  if (!dalinira::tor::isQtServiceAllowedForSession(torSession_, dalinira::tor::TorQtService::SearchSuggestions)) {
    return nullptr;
  }
  return searchSuggestions_;
}
void BrowserProfileService::setSearchSuggestionsEnabled(bool enabled) {
  if (privateMode_) return;
  QSettings().setValue(QStringLiteral("browser/searchSuggestionsEnabled"), enabled);
  searchSuggestions_->setEnabled(enabled);
  emit searchSuggestionsChanged(enabled);
}

void BrowserProfileService::applyEngineCookiePolicy() {
  if (privateMode_) return;
  if (auto *backend = dalinira::engine::EngineBackend::instance()) backend->setCookiePolicy(cookiePolicy());
}

QList<BrowserHistoryEntry> BrowserProfileService::searchHistory(const QString &query, int maxResults) const {
  const auto all = recentHistory();
  const QString cleanQuery = query.trimmed();
  if (cleanQuery.isEmpty()) {
    return all.mid(0, maxResults);
  }
  const QStringList tokens = cleanQuery.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
  QList<BrowserHistoryEntry> matched;
  for (const auto &entry : all) {
    const QString title = entry.title;
    const QString urlStr = entry.url.toString();
    const QString displayStr = entry.url.toDisplayString();
    const QString host = entry.url.host();
    const QString path = entry.url.path();

    bool allMatch = true;
    for (const QString &tok : tokens) {
      if (!title.contains(tok, Qt::CaseInsensitive) &&
          !urlStr.contains(tok, Qt::CaseInsensitive) &&
          !displayStr.contains(tok, Qt::CaseInsensitive) &&
          !host.contains(tok, Qt::CaseInsensitive) &&
          !path.contains(tok, Qt::CaseInsensitive)) {
        allMatch = false;
        break;
      }
    }
    if (allMatch) {
      matched.append(entry);
      if (matched.size() >= maxResults) break;
    }
  }
  return matched;
}

bool BrowserProfileService::removeHistoryEntry(const QUrl &url, const QDateTime &visitedAt) {
  const QJsonDocument existing = QJsonDocument::fromJson(preferences_.value(QStringLiteral("history/entries")).toByteArray());
  if (!existing.isArray()) return false;
  QJsonArray next;
  bool removed = false;
  const QString targetIso = visitedAt.isValid() ? visitedAt.toUTC().toString(Qt::ISODate) : QString();
  const QString targetUrlStr = url.toString(QUrl::FullyEncoded);
  const QString targetUrlPlain = url.toString();
  const QUrl cleanTargetUrl = url.adjusted(QUrl::RemoveFragment);

  for (const QJsonValue &val : existing.array()) {
    const QJsonObject obj = val.toObject();
    const QString itemUrl = obj.value(QStringLiteral("url")).toString();
    const QString itemTime = obj.value(QStringLiteral("visitedAt")).toString();
    const QUrl parsedItem(itemUrl);

    const bool urlMatches = (itemUrl == targetUrlStr || itemUrl == targetUrlPlain ||
                             parsedItem == url || parsedItem.adjusted(QUrl::RemoveFragment) == cleanTargetUrl);

    bool timeMatches = targetIso.isEmpty();
    if (!timeMatches && !itemTime.isEmpty()) {
      if (itemTime == targetIso) {
        timeMatches = true;
      } else {
        const QDateTime itemDt = QDateTime::fromString(itemTime, Qt::ISODate);
        if (itemDt.isValid() && visitedAt.isValid()) {
          timeMatches = (itemDt == visitedAt || qAbs(itemDt.toSecsSinceEpoch() - visitedAt.toSecsSinceEpoch()) <= 2);
        }
      }
    }

    if ((!removed || targetIso.isEmpty()) && urlMatches && timeMatches) {
      removed = true;
      continue;
    }
    next.append(val);
  }

  if (removed) {
    preferences_.setValue(QStringLiteral("history/entries"), QJsonDocument(next).toJson(QJsonDocument::Compact));
    bool hasRemaining = false;
    for (const QJsonValue &val : next) {
      const QString remainingUrl = val.toObject().value(QStringLiteral("url")).toString();
      if (remainingUrl == targetUrlStr || remainingUrl == targetUrlPlain || QUrl(remainingUrl) == url) {
        hasRemaining = true;
        break;
      }
    }
    if (!hasRemaining) {
      for (const QString &key : {QStringLiteral("history/frequentSites"),
                                 QStringLiteral("newtab/chromium/frequentSites"),
                                 QStringLiteral("newtab/webkit/frequentSites"),
                               QStringLiteral("newtab/gecko/frequentSites")}) {
        const QJsonDocument freqDoc = QJsonDocument::fromJson(preferences_.value(key).toByteArray());
        if (freqDoc.isArray()) {
          QJsonArray nextFreq;
          for (const QJsonValue &fVal : freqDoc.array()) {
            const QJsonObject fObj = fVal.toObject();
            const QString fUrl = fObj.value(QStringLiteral("url")).toString();
            const QString fIcon = fObj.value(QStringLiteral("iconLookupUrl")).toString();
            if (fUrl != targetUrlStr && fUrl != targetUrlPlain && QUrl(fUrl) != url &&
                fIcon != targetUrlStr && fIcon != targetUrlPlain && QUrl(fIcon) != url) {
              nextFreq.append(fVal);
            }
          }
          preferences_.setValue(key, QJsonDocument(nextFreq).toJson(QJsonDocument::Compact));
        }
      }
    }
    preferences_.sync();
    emit historyChanged();
  }
  return removed;
}

bool BrowserProfileService::removeHistoryEntriesForUrl(const QUrl &url) {
  return removeHistoryEntry(url, QDateTime{});
}

bool BrowserProfileService::removeSuggestion(const QString &type, const QString &text, const QUrl &url) {
  if (isPrivate()) return false;
  if (type == QLatin1String("search-history")) return removeSearchHistory(text);
  if (type != QLatin1String("history") && type != QLatin1String("frequent")) return false;
  if (!url.isValid() || !url.userInfo().isEmpty() || url.host().isEmpty() ||
      (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) return false;
  bool removed = removeHistoryEntriesForUrl(url);
  // Frequent rows point at a site root, which may have no exact history visit.
  // Remove that aggregate without deleting unrelated paths on the same site.
  if (type == QLatin1String("frequent")) {
    for (const QString &key : {QStringLiteral("history/frequentSites"),
                               QStringLiteral("newtab/chromium/frequentSites"),
                               QStringLiteral("newtab/webkit/frequentSites"),
                               QStringLiteral("newtab/gecko/frequentSites")}) {
      const auto document = QJsonDocument::fromJson(preferences_.value(key).toByteArray());
      if (!document.isArray()) continue;
      QJsonArray kept;
      for (const auto &value : document.array()) {
        if (QUrl(value.toObject().value(QStringLiteral("url")).toString()) == url) removed = true;
        else kept.append(value);
      }
      preferences_.setValue(key, QJsonDocument(kept).toJson(QJsonDocument::Compact));
    }
    if (removed) { preferences_.sync(); emit historyChanged(); }
  }
  return removed;
}

namespace {
QString bookmarkKey(const QUrl &url) {
  return BrowserSecurity::sanitizeUrlForPersistence(url).toString(QUrl::FullyEncoded);
}
QString bookmarkPath(QString path) {
  path = path.trimmed();
  if (path.isEmpty()) return QStringLiteral("toolbar");
  if (!BrowserProfileService::bookmarkRoots().contains(path.section('/', 0, 0)))
    path.prepend(QStringLiteral("toolbar/"));
  const auto parts = path.split('/', Qt::SkipEmptyParts);
  for (const auto &part : parts) if (part.trimmed().isEmpty() || part == "." || part == "..") return {};
  return parts.join('/');
}
bool inBookmarkFolder(const QString &path, const QString &parent) {
  return path == parent || path.startsWith(parent + '/');
}
}

QStringList BrowserProfileService::bookmarkRoots() {
  return {QStringLiteral("toolbar"), QStringLiteral("menu"), QStringLiteral("other")};
}
QString BrowserProfileService::bookmarkFolderLabel(const QString &folder) {
  const QString root = folder.section('/', 0, 0);
  const QString label = I18n::text(QStringLiteral("library.root.") + root);
  return folder.contains('/') ? label + QStringLiteral(" / ") + folder.section('/', 1).replace('/', QStringLiteral(" / ")) : label;
}

void BrowserProfileService::migrateBookmarks() {
  if (preferences_.value(QStringLiteral("bookmarks/schema"), 0).toInt() >= 2) return;
  // Freeze the old New Tab projection once, before any bookmark mutation.
  // Even an empty projection is saved, so later bookmarks cannot create pins.
  const QString quickKey = quickAccessStorageKey(QStringLiteral("gecko"));
  if (!preferences_.contains(quickKey)) {
    QJsonArray shortcuts;
    const auto legacy = bookmarkItems();
    for (const auto &item : legacy)
      if (item.folder.isEmpty()) shortcuts.append(QJsonObject{{"url", item.url.toString(QUrl::FullyEncoded)}, {"title", item.title}});
    if (shortcuts.isEmpty())
      for (const auto &url : bookmarks()) shortcuts.append(QJsonObject{{"url", url.toString(QUrl::FullyEncoded)}, {"title", url.host()}});
    preferences_.setValue(quickKey, QJsonDocument(shortcuts).toJson(QJsonDocument::Compact));
  }
  auto items = bookmarkItems();
  for (auto &item : items) item.folder = QStringLiteral("toolbar") + (item.folder.isEmpty() ? QString() : '/' + item.folder);
  QStringList folders;
  for (const auto &folder : preferences_.value(QStringLiteral("bookmarks/folders")).toStringList())
    if (!folder.trimmed().isEmpty()) folders.append(QStringLiteral("toolbar/") + folder);
  preferences_.setValue(QStringLiteral("bookmarks/folders"), folders);
  preferences_.setValue(QStringLiteral("bookmarks/schema"), 2);
  saveBookmarkItems(items);
}

QList<BrowserProfileService::BookmarkItem> BrowserProfileService::bookmarkItems() const {
  QList<BookmarkItem> result;
  QSet<QString> seen;
  const auto array = QJsonDocument::fromJson(preferences_.value(QStringLiteral("bookmarks/items")).toByteArray()).array();
  for (const auto &value : array) {
    const auto obj = value.toObject();
    const QUrl url = BrowserSecurity::sanitizeUrlForPersistence(QUrl(obj.value("url").toString()));
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https")) continue;
    BookmarkItem item;
    item.url = url; item.title = obj.value("title").toString(url.host()); item.folder = obj.value("folder").toString();
    item.dateAdded = QDateTime::fromString(obj.value("dateAdded").toString(), Qt::ISODate);
    if (!item.dateAdded.isValid()) item.dateAdded = QDateTime::fromSecsSinceEpoch(0, QTimeZone::utc());
    for (const auto &tag : obj.value("tags").toArray()) item.tags.append(tag.toString());
    result.append(item); seen.insert(url.toString(QUrl::FullyEncoded));
  }
  for (const auto &url : bookmarks()) {
    if (seen.contains(url.toString(QUrl::FullyEncoded))) continue;
    BookmarkItem item{url.host(), url, QString{}, QDateTime::fromSecsSinceEpoch(0, QTimeZone::utc()), {}};
    if (preferences_.value(QStringLiteral("bookmarks/schema")).toInt() >= 2) item.folder = QStringLiteral("toolbar");
    result.append(item); seen.insert(url.toString(QUrl::FullyEncoded));
  }
  return result;
}

void BrowserProfileService::saveBookmarkItems(const QList<BookmarkItem> &items) {
  QJsonArray array;
  QStringList urls;
  for (const auto &item : items) {
    urls.append(item.url.toString(QUrl::FullyEncoded));
    array.append(QJsonObject{{"url", item.url.toString(QUrl::FullyEncoded)}, {"title", item.title},
        {"folder", item.folder}, {"dateAdded", item.dateAdded.toUTC().toString(Qt::ISODate)},
        {"tags", QJsonArray::fromStringList(item.tags)}});
  }
  preferences_.setValue(QStringLiteral("bookmarks/urls"), urls);
  preferences_.setValue(QStringLiteral("bookmarks/items"), QJsonDocument(array).toJson(QJsonDocument::Compact));
  preferences_.sync();
  emit bookmarksChanged();
}

bool BrowserProfileService::updateBookmark(const QUrl &original, const QUrl &url, const QString &title,
                                           const QString &folder, const QStringList &tags) {
  const auto safe = BrowserSecurity::sanitizeUrlForPersistence(url);
  const auto path = bookmarkPath(folder);
  if (!safe.isValid() || (safe.scheme() != "http" && safe.scheme() != "https") || path.isEmpty()) return false;
  auto items = bookmarkItems();
  int index = -1;
  for (int i = 0; i < items.size(); ++i) {
    if (!original.isEmpty() && bookmarkKey(items[i].url) == bookmarkKey(original)) index = i;
    if (bookmarkKey(items[i].url) == bookmarkKey(safe) && bookmarkKey(items[i].url) != bookmarkKey(original)) return false;
  }
  if (!original.isEmpty() && index < 0) return false;
  BookmarkItem item = index >= 0 ? items[index] : BookmarkItem{};
  item.url = safe; item.title = title.trimmed().isEmpty() ? safe.host() : title.trimmed(); item.folder = path;
  if (!item.dateAdded.isValid()) item.dateAdded = QDateTime::currentDateTimeUtc();
  item.tags.clear();
  for (const auto &tag : tags) if (!tag.trimmed().isEmpty() && !item.tags.contains(tag.trimmed())) item.tags.append(tag.trimmed());
  // Commit parent and item together: observers must never see a missing row.
  auto folders = preferences_.value(QStringLiteral("bookmarks/folders")).toStringList();
  if (path.contains('/') && !folders.contains(path)) folders.append(path);
  preferences_.setValue(QStringLiteral("bookmarks/folders"), folders);
  if (index < 0) items.append(item); else items[index] = item;
  saveBookmarkItems(items); return true;
}

bool BrowserProfileService::addBookmark(const QUrl &url, const QString &title, const QString &folder) {
  QStringList tags;
  for (const auto &item : bookmarkItems()) if (bookmarkKey(item.url) == bookmarkKey(url)) tags = item.tags;
  return updateBookmark(isBookmarked(url) ? url : QUrl{}, url, title, folder, tags);
}
bool BrowserProfileService::removeBookmark(const QUrl &url) {
  auto items = bookmarkItems();
  const auto count = items.size();
  items.erase(std::remove_if(items.begin(), items.end(), [&](const auto &item) { return bookmarkKey(item.url) == bookmarkKey(url); }), items.end());
  if (count == items.size()) return false;
  saveBookmarkItems(items); return true;
}
bool BrowserProfileService::moveBookmark(const QUrl &url, int index) {
  auto items = bookmarkItems();
  QList<int> siblings;
  int from = -1;
  for (int i = 0; i < items.size(); ++i) if (bookmarkKey(items[i].url) == bookmarkKey(url)) from = i;
  if (from < 0) return false;
  for (int i = 0; i < items.size(); ++i) if (items[i].folder == items[from].folder) siblings.append(i);
  index = std::clamp(index, 0, int(siblings.size()) - 1);
  const auto item = items.takeAt(from);
  int to = siblings[index];
  items.insert(to, item);
  saveBookmarkItems(items); return true;
}
bool BrowserProfileService::createBookmarkFolder(const QString &folderName) {
  const auto path = bookmarkPath(folderName);
  if (path.isEmpty() || bookmarkRoots().contains(path) || bookmarkFolders().contains(path)) return false;
  auto folders = preferences_.value(QStringLiteral("bookmarks/folders")).toStringList();
  folders.append(path); preferences_.setValue(QStringLiteral("bookmarks/folders"), folders);
  preferences_.sync(); emit bookmarksChanged(); return true;
}
bool BrowserProfileService::removeBookmarkFolder(const QString &folderName, bool deleteContents) {
  const auto path = bookmarkPath(folderName);
  if (path.isEmpty() || bookmarkRoots().contains(path) || !bookmarkFolders().contains(path)) return false;
  auto folders = preferences_.value(QStringLiteral("bookmarks/folders")).toStringList();
  folders.removeIf([&](const QString &f) { return inBookmarkFolder(f, path); });
  preferences_.setValue(QStringLiteral("bookmarks/folders"), folders);
  auto items = bookmarkItems();
  if (deleteContents) items.removeIf([&](const auto &item) { return inBookmarkFolder(item.folder, path); });
  else for (auto &item : items) if (inBookmarkFolder(item.folder, path)) item.folder = path.section('/', 0, -2);
  saveBookmarkItems(items); return true;
}
bool BrowserProfileService::moveBookmarkToFolder(const QUrl &url, const QString &targetFolder) {
  for (const auto &item : bookmarkItems()) if (bookmarkKey(item.url) == bookmarkKey(url))
    return updateBookmark(url, item.url, item.title, targetFolder, item.tags);
  return false;
}
bool BrowserProfileService::renameBookmarkFolder(const QString &oldName, const QString &newName) {
  const auto from = bookmarkPath(oldName), to = bookmarkPath(newName);
  if (from.isEmpty() || to.isEmpty() || bookmarkRoots().contains(from) || bookmarkRoots().contains(to) ||
      !bookmarkFolders().contains(from) || bookmarkFolders().contains(to) || inBookmarkFolder(to, from)) return false;
  auto folders = bookmarkFolders();
  for (auto &folder : folders) if (inBookmarkFolder(folder, from)) folder = to + folder.mid(from.size());
  folders.removeAll(QStringLiteral("toolbar")); folders.removeAll(QStringLiteral("menu")); folders.removeAll(QStringLiteral("other"));
  preferences_.setValue(QStringLiteral("bookmarks/folders"), folders);
  auto items = bookmarkItems();
  for (auto &item : items) if (inBookmarkFolder(item.folder, from)) item.folder = to + item.folder.mid(from.size());
  saveBookmarkItems(items); return true;
}
QStringList BrowserProfileService::bookmarkFolders() const {
  QSet<QString> folders;
  for (const auto &root : bookmarkRoots()) folders.insert(root);
  QStringList paths = preferences_.value(QStringLiteral("bookmarks/folders")).toStringList();
  for (const auto &item : bookmarkItems()) paths.append(item.folder);
  for (const auto &path : paths) {
    QString current = bookmarkPath(path);
    while (!current.isEmpty()) {
      folders.insert(current);
      const auto slash = current.lastIndexOf('/');
      current = slash < 0 ? QString{} : current.left(slash);
    }
  }
  auto list = folders.values(); list.sort(); return list;
}

QString BrowserProfileService::exportBookmarksToHtml() const {
  QString html = QStringLiteral("<!DOCTYPE NETSCAPE-Bookmark-file-1>\n<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n<TITLE>Bookmarks</TITLE>\n<H1>Bookmarks</H1>\n<DL><p>\n");
  const auto folders = bookmarkFolders();
  const auto items = bookmarkItems();
  std::function<void(const QString &)> writeFolder = [&](const QString &path) {
    const bool root = bookmarkRoots().contains(path);
    const QString attributes = root ? QStringLiteral(" DATA-DALINIRA-ROOT=\"%1\"%2").arg(path, path == "toolbar" ? QStringLiteral(" PERSONAL_TOOLBAR_FOLDER=\"true\"") : QString{}) : QString{};
    html += QStringLiteral("<DT><H3%1>%2</H3>\n<DL><p>\n").arg(attributes, (root ? bookmarkFolderLabel(path) : path.section('/', -1)).toHtmlEscaped());
    for (const auto &child : folders)
      if (child.startsWith(path + '/') && child.count('/') == path.count('/') + 1) writeFolder(child);
    for (const auto &item : items) {
      if (item.folder != path) continue;
      html += QStringLiteral("<DT><A HREF=\"%1\" ADD_DATE=\"%2\" TAGS=\"%3\">%4</A>\n")
          .arg(item.url.toString(QUrl::FullyEncoded).toHtmlEscaped()).arg(item.dateAdded.toSecsSinceEpoch())
          .arg(item.tags.join(',').toHtmlEscaped(), item.title.toHtmlEscaped());
    }
    html += QStringLiteral("</DL><p>\n");
  };
  for (const auto &root : bookmarkRoots()) writeFolder(root);
  html += QStringLiteral("</DL><p>\n"); return html;
}

int BrowserProfileService::importBookmarksFromHtml(const QString &htmlContent) {
  // Tokenize Netscape bookmark HTML independent of line breaks and attribute
  // order. The folder stack mirrors DL nesting; parsing never executes HTML.
  static const QRegularExpression tokens(QStringLiteral(R"(<(H3|A)\b([^>]*)>([\s\S]*?)</\1\s*>|<(\/?)DL\b[^>]*>)"), QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression attributes(QStringLiteral(R"attr(([\w-]+)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))attr"));
  const auto decode = [](const QString &text) { return QTextDocumentFragment::fromHtml(text).toPlainText(); };
  auto items = bookmarkItems(); auto folders = bookmarkFolders(); QSet<QString> seen;
  for (const auto &item : items) seen.insert(bookmarkKey(item.url));
  QString current = QStringLiteral("other"), pending; QStringList stack; int count = 0;
  auto matches = tokens.globalMatch(htmlContent);
  while (matches.hasNext()) {
    const auto match = matches.next();
    if (match.captured(1).isEmpty()) {
      if (match.captured(4).isEmpty()) { stack.append(current); if (!pending.isEmpty()) current = pending; pending.clear(); }
      else if (!stack.isEmpty()) current = stack.takeLast();
      continue;
    }
    QMap<QString, QString> attrs; auto attrMatches = attributes.globalMatch(match.captured(2));
    while (attrMatches.hasNext()) { const auto a = attrMatches.next(); attrs[a.captured(1).toLower()] = decode(a.captured(2).isNull() ? (a.captured(3).isNull() ? a.captured(4) : a.captured(3)) : a.captured(2)); }
    const auto title = decode(match.captured(3)).trimmed();
    if (match.captured(1).compare(QStringLiteral("H3"), Qt::CaseInsensitive) == 0) {
      QString root = attrs.value(QStringLiteral("data-dalinira-root"));
      if (!bookmarkRoots().contains(root)) root.clear();
      if (attrs.value(QStringLiteral("personal_toolbar_folder")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) root = QStringLiteral("toolbar");
      if (root.isEmpty() && stack.size() <= 1) {
        if (title == QStringLiteral("Bookmarks Menu")) root = QStringLiteral("menu");
        if (title == QStringLiteral("Other Bookmarks")) root = QStringLiteral("other");
        if (title == QStringLiteral("Bookmarks Toolbar")) root = QStringLiteral("toolbar");
      }
      pending = !root.isEmpty() ? root : bookmarkPath(current + '/' + title);
      if (!title.isEmpty() && !pending.isEmpty() && !folders.contains(pending)) folders.append(pending);
      continue;
    }
    const auto url = BrowserSecurity::sanitizeUrlForPersistence(QUrl(attrs.value(QStringLiteral("href"))));
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") || seen.contains(bookmarkKey(url))) continue;
    BookmarkItem item; item.url = url; item.title = title.isEmpty() ? url.host() : title; item.folder = current;
    bool validDate = false; const auto seconds = attrs.value(QStringLiteral("add_date")).toLongLong(&validDate);
    item.dateAdded = validDate ? QDateTime::fromSecsSinceEpoch(seconds, QTimeZone::utc()) : QDateTime::currentDateTimeUtc();
    if (!item.dateAdded.isValid()) item.dateAdded = QDateTime::currentDateTimeUtc();
    for (const auto &tag : attrs.value(QStringLiteral("tags")).split(',')) if (!tag.trimmed().isEmpty() && !item.tags.contains(tag.trimmed())) item.tags.append(tag.trimmed());
    items.append(item); seen.insert(bookmarkKey(url)); ++count;
  }
  preferences_.setValue(QStringLiteral("bookmarks/folders"), folders); saveBookmarkItems(items); return count;
}

QString BrowserProfileService::secureDnsMode() const {
  return preferences_.value(dalinira::privacy::secureDnsModeKey(), dalinira::privacy::defaultSecureDnsMode()).toString();
}

void BrowserProfileService::setSecureDnsMode(const QString &mode) {
  preferences_.setValue(dalinira::privacy::secureDnsModeKey(), mode);
  preferences_.sync();
  applySecureDnsSettings();
  emit secureDnsChanged();
}

QString BrowserProfileService::secureDnsTemplate() const {
  return preferences_.value(dalinira::privacy::secureDnsTemplateKey(), dalinira::privacy::defaultSecureDnsTemplate()).toString();
}

void BrowserProfileService::setSecureDnsTemplate(const QString &templateUrl) {
  preferences_.setValue(dalinira::privacy::secureDnsTemplateKey(), templateUrl);
  preferences_.sync();
  applySecureDnsSettings();
  emit secureDnsChanged();
}

// Secure DNS (DNS over HTTPS) is a Gecko host preference set; the host does
// not take DaliNira's mode yet, so the stored choice is kept for it.
void BrowserProfileService::applySecureDnsSettings() {}

BrowserProfileService::PrivacyResetResult BrowserProfileService::resetPrivacySecurityDefaults() {
  namespace privacy = dalinira::privacy;
  PrivacyResetResult result;
  const privacy::StandardFontsInputs fontsBefore = privacy::standardFontsInputsFrom(preferences_);
  const bool adultBefore = isAdultContentProtectionEnabled();
  const QString dnsBefore = secureDnsMode();

  // "Never stored" is the default of every key here: removing it lets a later
  // default change apply too.
  for (const QString &key : privacy::resettablePreferenceKeys()) {
    if (!preferences_.contains(key)) continue;
    preferences_.remove(key);
    result.removedKeys.append(key);
  }
  preferences_.sync();

  // The global site-protection switches: stored explicitly (an absent key
  // would fall back to a migrated legacy blocker file). The master switch
  // last, so its reload request sees the reset auto-reload choice.
  if (SiteProtectionSettings *site = siteProtection_ ? siteProtection_->settings() : nullptr) {
    const auto reset = [&result](const char *name, bool current, bool value, const std::function<void(bool)> &set) {
      if (current == value) return;
      set(value);
      result.changedSiteProtection.append(QString::fromLatin1(name));
    };
    reset("autoReload", site->autoReload(), privacy::kDefaultSiteProtectionAutoReload,
          [site](bool v) { site->setAutoReload(v); });
    reset("httpsByDefault", site->httpsByDefault(), privacy::kDefaultHttpsByDefault,
          [site](bool v) { site->setHttpsByDefault(v); });
    reset("fingerprintProtection", site->fingerprintProtection(), privacy::kDefaultFingerprintProtection,
          [site](bool v) { site->setFingerprintProtection(v); });
    reset("hideCookieNotices", site->hidesCookieNotices(), privacy::kDefaultHideCookieNotices,
          [site](bool v) { site->setHidesCookieNotices(v); });
    reset("protectionEnabled", site->protectionEnabled(), privacy::kDefaultSiteProtectionEnabled,
          [site](bool v) { site->setProtectionEnabled(v); });
  }
  if (siteProtection_) siteProtection_->setTrackingParameterStrippingEnabled(stripsTrackingParameters());

  const privacy::StandardFontsInputs fontsAfter = privacy::standardFontsInputsFrom(preferences_);
  result.resistFingerprintingChanged = fontsBefore.resistFingerprinting != fontsAfter.resistFingerprinting;
  result.standardFontsWantedAfter = privacy::standardFontsWanted(fontsAfter);
  result.standardFontsWantedChanged = privacy::standardFontsWanted(fontsBefore) != result.standardFontsWantedAfter;

  // The signals each setter would have sent: the Gecko host's live
  // preferences, its cookie policy and the page follow them.
  emit trackingProtectionChanged();
  emit contentSettingsChanged();
  if (secureDnsMode() != dnsBefore) applySecureDnsSettings();
  emit secureDnsChanged();
  if (isAdultContentProtectionEnabled() != adultBefore) emit adultContentProtectionChanged(isAdultContentProtectionEnabled());
  return result;
}

bool BrowserProfileService::isOnboardingCompleted() const {
  return dalinira::onboarding::OnboardingManager::instance().isOnboardingCompleted();
}

void BrowserProfileService::setOnboardingCompleted(bool completed) {
  dalinira::onboarding::OnboardingManager::instance().setOnboardingCompleted(completed);
  emit onboardingCompletedChanged(completed);
}

int BrowserProfileService::onboardingCurrentStep() const {
  return dalinira::onboarding::OnboardingManager::instance().currentStepIndex();
}

void BrowserProfileService::setOnboardingCurrentStep(int step) {
  dalinira::onboarding::OnboardingManager::instance().setCurrentStepIndex(step);
}
