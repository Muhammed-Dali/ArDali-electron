#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_native_display_transport.h"

#include <QApplication>
#include "engine/display_platform.h"
#include <QEvent>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QDateTime>
#include <QJsonArray>
#include <QRegularExpression>
#include <QNetworkCookie>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>

#include "engine/engine_storage_manager.h"
#include "core/site_protection_service.h"
#include "core/site_protection_settings.h"
#include "core/tracker_stats_store.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "engine/gecko/gecko_ipc_server.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_shortcut_router.h"
#include "i18n/i18n.h"

Q_LOGGING_CATEGORY(lcGeckoBackend, "dalinira.gecko.backend")

namespace dalinira::engine {

namespace {

// Creates `path` (0700), or accepts an existing directory of this user that
// nobody else can write (`privateOnly`: nobody else can enter). Never
// changes an existing directory.
bool ownDirectory(const QString &path, bool privateOnly, QString *error) {
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
    if (::mkdir(QFile::encodeName(path).constData(), 0700) == 0) return true;
    *error = QStringLiteral("cannot create %1").arg(path);
    return false;
  }
  if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & (privateOnly ? 0077 : 0022)) != 0) {
    *error = QStringLiteral("%1 is not a %2directory of this user").arg(path, privateOnly ? QStringLiteral("private ") : QString());
    return false;
  }
  return true;
}

}  // namespace

GeckoBackend::GeckoBackend(Config config, QObject *parent)
    : EngineBackend(parent), config_(std::move(config)), session_(new GeckoSession(this)) {
  if (qApp && !config_.isolated) qApp->installEventFilter(this);
  surface_ = new GeckoPresentationSurface(session_, this,
      config_.nativeDisplay ? config_.nativeDisplay->createPresentation(session_, nullptr) : nullptr);
  connect(surface_, &GeckoPresentationSurface::statusChanged, this, &GeckoBackend::presentationStatusChanged);
  shortcutRouter_ = new GeckoShortcutRouter(this);
  connect(session_, &GeckoSession::windowOpened, this, &GeckoBackend::onWindowOpened);
  connect(session_, &GeckoSession::windowClosed, this, &GeckoBackend::onWindowClosed);
  connect(session_, &GeckoSession::viewCreated, this, &GeckoBackend::onViewCreated);
  connect(session_, &GeckoSession::viewClosed, this, [this](GeckoSessionView *view) {
    spareTabs_.removeAll(view->tabId());
    contentTabs_.removeAll(view->tabId());
  });
  connect(session_, &GeckoSession::ready, this, &GeckoBackend::applyCookiePolicy);
  connect(session_, &GeckoSession::ready, this, &GeckoBackend::applyLivePreferences);
  connect(session_, &GeckoSession::workerNetworkRequested, this, [this](const QJsonObject &request) {
    const auto decision = siteProtection_ ? siteProtection_->decideRequest(
        QUrl(request.value(QStringLiteral("url")).toString()),
        QUrl(request.value(QStringLiteral("firstPartyUrl")).toString()),
        request.value(QStringLiteral("destination")).toString(),
        request.value(QStringLiteral("method")).toString()) : SiteProtectionService::NavigationDecision{};
    const bool blocked = decision.block || !decision.redirect.userInfo().isEmpty();
    const bool redirect = !blocked && !decision.redirect.isEmpty();
    session_->submit(QStringLiteral("worker_network_response"), {
        {"networkId", request.value(QStringLiteral("networkId")).toString()},
        {"action", blocked ? "block" : redirect ? "redirect" : "allow"},
        {"redirectUrl", redirect ? decision.redirect.toString(QUrl::FullyEncoded) : QString{}}});
  });
  connect(session_, &GeckoSession::downloadRequested, this, [this](const QString &tabId, const QJsonObject &request) {
    if (config_.isolated) return;
    const auto context = downloadContext(request);
    if (!context) return;
    if (!context->isPrivate) {
      emit downloadContextRequested(*context);
      return;
    }
    // Only the private page's own window may take a private download.
    for (const QPointer<GeckoEngineView> &view : std::as_const(views_)) {
      if (view && view->isPrivateBrowsing() && view->hostTabId() == tabId) {
        emit view->privateDownloadRequested(*context);
        return;
      }
    }
    qCWarning(lcGeckoBackend) << "a private download without its private page was dropped" << tabId;
  });
  connect(session_, &GeckoSession::downloadBlocked, this, [](const QString &tabId, const QString &reason) {
    qCWarning(lcGeckoBackend) << "a Gecko download cannot be handed to the download manager:" << reason << tabId;
  });
}

std::optional<EngineDownloadContext> GeckoBackend::downloadContext(const QJsonObject &request) {
  // The IPC server validated the event's shape; the URL is checked again
  // here, where it becomes a download.
  if (!isGeckoPageWebUrl(request.value(QStringLiteral("url")).toString())) return std::nullopt;
  const QUrl url(request.value(QStringLiteral("url")).toString(), QUrl::TolerantMode);
  EngineDownloadContext context;
  context.sourceEngine = EngineType::Gecko;
  context.url = url;
  context.originalUrl = url;
  const QUrl referrer(request.value(QStringLiteral("referrer")).toString(), QUrl::TolerantMode);
  if (isGeckoPageWebUrl(request.value(QStringLiteral("referrer")).toString())) {
    context.pageUrl = referrer;
    context.referrer = referrer.toEncoded(QUrl::FullyEncoded);
  }
  // Only a name: BrowserProfileService sanitizes it and chooses the folder.
  context.suggestedName = request.value(QStringLiteral("suggestedName")).toString();
  context.mimeType = request.value(QStringLiteral("mimeType")).toString();
  context.totalBytes = request.value(QStringLiteral("totalBytes")).toInteger(-1);
  context.userAgent = request.value(QStringLiteral("userAgent")).toString().toUtf8();
  for (const QJsonValue &value : request.value(QStringLiteral("cookies")).toArray()) {
    const QJsonObject c = value.toObject();
    QNetworkCookie cookie(c.value(QStringLiteral("name")).toString().toUtf8(), c.value(QStringLiteral("value")).toString().toUtf8());
    cookie.setDomain(c.value(QStringLiteral("domain")).toString());
    cookie.setPath(c.value(QStringLiteral("path")).toString());
    cookie.setSecure(c.value(QStringLiteral("secure")).toBool());
    cookie.setHttpOnly(c.value(QStringLiteral("httpOnly")).toBool());
    context.cookies.append(cookie);
  }
  context.isPrivate = request.value(QStringLiteral("private")).toBool();  // a private window's download
  return context;
}

void GeckoBackend::bindPrivacyControls(SiteProtectionService *protection) {
  if (!protection || siteProtection_) return;
  siteProtection_ = protection;
  connect(protection, &SiteProtectionService::privacyPolicyChanged, this, &GeckoBackend::applyPrivacyControls);
  connect(session_, &GeckoSession::ready, this, &GeckoBackend::applyPrivacyControls);
  applyPrivacyControls();
}

void GeckoBackend::setFingerprintingProfile(const QString &profile) {
  const QString normalized = (profile.trimmed().toLower() == QLatin1String("strict"))
      ? QStringLiteral("strict")
      : QStringLiteral("standard");
  if (fingerprintingProfile_ == normalized) return;
  fingerprintingProfile_ = normalized;
  applyPrivacyControls();
}

void GeckoBackend::bindTrackerStats(TrackerStatsStore *stats) {
  if (!stats || trackerStats_) return;
  trackerStats_ = stats;
  connect(session_, &GeckoSession::trackerBlocked, this,
          [this](const QString &, const QString &site, const QString &category, int count) {
            if (trackerStats_) trackerStats_->record(site, category, count);
          });
}

void GeckoBackend::applyPrivacyControls() {
  if (!siteProtection_ || !session_ || session_->state() != GeckoSession::State::Ready || !session_->supportsPrivacyControls())
    return;
  SiteProtectionSettings *settings = siteProtection_->settings();
  const bool protection = settings->protectionEnabled();
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  QJsonArray exempt, strict, cookieBlock, cookieAllow, scripts, scriptAllow, cookieDefault;
  QJsonArray trackingAllow, httpsExempt, cookieNoticeExempt;
  static const QRegularExpression siteName(QStringLiteral("^[a-z0-9.-]{1,253}$"));
  const QHash<QString, SiteProtectionPolicy> policies = settings->sitePolicies();
  for (auto it = policies.cbegin(); it != policies.cend(); ++it) {
    const QString site = QString::fromLatin1(QUrl::toAce(it.key().trimmed().toLower()));
    if (!siteName.match(site).hasMatch() || site.startsWith(QLatin1Char('.'))) continue;
    const SiteProtectionPolicy &policy = it.value();
    // As the other engines: an allowlisted (or paused) site is exempt from
    // every protection, and nothing applies with protection off.
    if (!protection) continue;
    if (policy.whitelisted || policy.temporaryDisabledUntil > now) {
      exempt.append(site);
      cookieNoticeExempt.append(site);
      trackingAllow.append(site);
      httpsExempt.append(site);
      scriptAllow.append(site);
      // Exempt this host from inherited site restrictions, retaining the
      // global cookie policy (including third-party blocking).
      cookieDefault.append(site);
      continue;
    }
    if (policy.exemptFingerprinting) exempt.append(site);
    else if (policy.blockFingerprinting) strict.append(site);
    if (!policy.trackerProtection) trackingAllow.append(site);
    if (policy.exemptHttps) httpsExempt.append(site);
    if (policy.blockScripts) scripts.append(site);
    else scriptAllow.append(site);
    if (policy.cookiePolicy == QLatin1String("block_all")) cookieBlock.append(site);
    else if (policy.cookiePolicy == QLatin1String("allow_all")) cookieAllow.append(site);
    else cookieDefault.append(site);
  }
  QJsonObject message{{"fingerprinting", protection && settings->fingerprintProtection()}, {"exemptSites", exempt},
                      {"strictSites", strict}, {"cookieBlockSites", cookieBlock}, {"cookieAllowSites", cookieAllow},
                      {"scriptBlockSites", scripts}};
  if (session_->supportsPrivacySiteOverrides()) {
    message.insert(QStringLiteral("scriptAllowSites"), scriptAllow);
    message.insert(QStringLiteral("cookieDefaultSites"), cookieDefault);
    message.insert(QStringLiteral("trackingAllowSites"), trackingAllow);
    message.insert(QStringLiteral("httpsExemptSites"), httpsExempt);
    message.insert(QStringLiteral("fpProfile"), fingerprintingProfile_);
  }
  if (session_->supportsCookieNotices()) {
    message.insert(QStringLiteral("hideCookieNotices"), protection && settings->hidesCookieNotices());
    if (session_->supportsPrivacySiteOverrides())
      message.insert(QStringLiteral("cookieNoticeExemptSites"), cookieNoticeExempt);
  }
  GeckoRequest *request = session_->submit(QStringLiteral("set_privacy_policy"), message, 5000);
  // As set_cookie_policy: a refused per-site policy must not pass silently.
  connect(request, &GeckoRequest::finished, this, [](const QString &status, const QJsonObject &result) {
    if (status != QLatin1String("completed"))
      qCWarning(lcGeckoBackend) << "privacy policy refused:" << result.value(QStringLiteral("code")).toString(status);
  });
}

bool GeckoBackend::clearSiteData(const QString &host) {
  static const QRegularExpression siteName(QStringLiteral("^[a-z0-9.-]{1,253}$"));
  const QString site = QString::fromLatin1(QUrl::toAce(host.trimmed().toLower()));
  if (!session_ || !session_->supportsPrivacyControls() || !siteName.match(site).hasMatch() || site.startsWith(QLatin1Char('.')))
    return false;
  GeckoRequest *request = session_->submit(QStringLiteral("clear_site_data"), {{"site", site}}, 10000);
  connect(request, &GeckoRequest::finished, this, [site](const QString &status, const QJsonObject &result) {
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    if (status != QLatin1String("completed") || !data.value(QStringLiteral("cleared")).toBool() ||
        data.value(QStringLiteral("failedFlags")).toInt(-1) != 0)
      qCWarning(lcGeckoBackend) << "Gecko site-data clearing failed:" << site << status << result;
  });
  return true;
}

bool GeckoBackend::supportsProfileWideDataClearing() const {
  return session_ && session_->state() == GeckoSession::State::Ready && session_->supportsPrivacyData();
}

void GeckoBackend::querySiteDataUsage(std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  if (!done) return;
  if (!session_ || session_->state() != GeckoSession::State::Ready || !session_->supportsPrivacyData()) {
    done(false, {}, QStringLiteral("session-not-ready"));
    return;
  }
  GeckoRequest *request = session_->submit(QStringLiteral("get_site_data_usage"), {}, 20000);
  connect(request, &GeckoRequest::finished, this, [done = std::move(done)](const QString &status, const QJsonObject &result) {
    if (status == QLatin1String("completed")) {
      done(true, result.value(QStringLiteral("data")).toObject(), {});
    } else {
      done(false, {}, result.value(QStringLiteral("code")).toString(status));
    }
  });
}

void GeckoBackend::clearBrowsingData(bool cookies, bool siteData, bool cache, const QString &timeRange,
                                     std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  if (!cookies && !siteData && !cache) {
    if (done) done(false, {}, QStringLiteral("invalid-argument"));
    return;
  }
  if (timeRange != QLatin1String("hour") && timeRange != QLatin1String("day") &&
      timeRange != QLatin1String("week") && timeRange != QLatin1String("all")) {
    if (done) done(false, {}, QStringLiteral("invalid-argument"));
    return;
  }
  if (!session_ || session_->state() != GeckoSession::State::Ready || !session_->supportsPrivacyData()) {
    if (done) done(false, {}, QStringLiteral("session-not-ready"));
    return;
  }
  if (clearInFlight_) {
    if (done) done(false, {}, QStringLiteral("clear-in-progress"));
    return;
  }
  clearInFlight_ = true;
  GeckoRequest *request = session_->submit(
      QStringLiteral("clear_browsing_data"),
      {{QStringLiteral("cookies"), cookies},
       {QStringLiteral("siteData"), siteData},
       {QStringLiteral("cache"), cache},
       {QStringLiteral("timeRange"), timeRange}},
      30000);
  connect(request, &GeckoRequest::finished, this,
          [this, done = std::move(done)](const QString &status, const QJsonObject &result) {
            clearInFlight_ = false;
            if (!done) return;
            if (status == QLatin1String("completed")) {
              const QJsonObject data = result.value(QStringLiteral("data")).toObject();
              done(data.value(QStringLiteral("cleared")).toBool(), data,
                   data.value(QStringLiteral("cleared")).toBool() ? QString() : QStringLiteral("partial-failure"));
            } else {
              done(false, {}, result.value(QStringLiteral("code")).toString(status));
            }
          });
}

void GeckoBackend::clearSiteDataScoped(const QString &host, bool cookies, bool siteData, bool cache,
                                       std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) {
  static const QRegularExpression siteName(QStringLiteral("^[a-z0-9.-]{1,253}$"));
  const QString site = QString::fromLatin1(QUrl::toAce(host.trimmed().toLower()));
  if (!siteName.match(site).hasMatch() || site.startsWith(QLatin1Char('.')) || site.contains(QStringLiteral("..")) ||
      (!cookies && !siteData && !cache)) {
    if (done) done(false, {}, QStringLiteral("invalid-argument"));
    return;
  }
  if (!session_ || session_->state() != GeckoSession::State::Ready || !session_->supportsPrivacyData()) {
    if (done) done(false, {}, QStringLiteral("session-not-ready"));
    return;
  }
  GeckoRequest *request = session_->submit(
      QStringLiteral("clear_site_data"),
      {{QStringLiteral("site"), site},
       {QStringLiteral("cookies"), cookies},
       {QStringLiteral("siteData"), siteData},
       {QStringLiteral("cache"), cache}},
      15000);
  connect(request, &GeckoRequest::finished, this,
          [done = std::move(done)](const QString &status, const QJsonObject &result) {
            if (!done) return;
            if (status == QLatin1String("completed")) {
              const QJsonObject data = result.value(QStringLiteral("data")).toObject();
              done(data.value(QStringLiteral("cleared")).toBool(), data,
                   data.value(QStringLiteral("cleared")).toBool() ? QString() : QStringLiteral("partial-failure"));
            } else {
              done(false, {}, result.value(QStringLiteral("code")).toString(status));
            }
          });
}

GeckoHostProcess::StandardFontsResult GeckoBackend::standardFonts() const {
  return session_ ? session_->standardFonts() : GeckoHostProcess::StandardFontsResult{};
}

bool GeckoBackend::isUBlockOriginActive() const {
  return session_ && session_->isUBlockOriginActive();
}

GeckoBackend::~GeckoBackend() {
  if (qApp) qApp->removeEventFilter(this);
  // Views are gone by now (main.cpp deletes the windows first).
  for (HostWindow &host : hostWindows_)
    if (host.surface != surface_) delete host.surface;
  hostWindows_.clear();
  delete surface_;
  surface_ = nullptr;
  delete session_;  // stops a host still running
  session_ = nullptr;
}

QString GeckoBackend::versionString() const {
  return milestone_.isEmpty() ? QString() : QStringLiteral("Gecko %1").arg(milestone_);
}

bool GeckoBackend::supportsCapability(EngineCapability cap) const {
  switch (cap) {
    case EngineCapability::Navigation:
    case EngineCapability::History:
    case EngineCapability::Popups:
      return true;
    case EngineCapability::PrivateProfile:
      return session_ && session_->supportsPrivateWindows();
    case EngineCapability::Translation:
      return session_ && session_->supportsTranslationOperations();
    case EngineCapability::AudioEffects:
      return session_ && session_->supportsAudioEffects();
    case EngineCapability::PasswordAutofill:
      return session_ && session_->supportsLoginFill();
    // Print, Save as PDF (also "Save page as") and "Save link as".
    case EngineCapability::Print:
    case EngineCapability::PrintToPdf:
    case EngineCapability::Downloads:
      return session_ && session_->supportsPageTools();
    default:
      return false;
  }
}

bool GeckoBackend::initialize(const EngineStorageManager &storage) {
  if (config_.isolated) {
    lastError_ = QStringLiteral("isolated Gecko requires a dedicated launcher");
    return false;
  }
  const bool native = config_.display == GeckoHostProcess::Display::SoftwareWaylandPrototype ||
                      config_.display == GeckoHostProcess::Display::IntelGpuWaylandPrototype;
  if (native || config_.nativeDisplay) {
    if (!native || !config_.nativeDisplay) { lastError_ = QStringLiteral("native-display-transport-mismatch"); return false; }
    if (!config_.nativeDisplay->platformUsable(&lastError_)) return false;
  } else if (config_.display != GeckoHostProcess::Display::Headless) {
    const auto caps = displayCapabilities(currentDisplayConnection());
    if (!caps.presentation) { lastError_ = caps.reason; return false; }
  }

  dataDirectory_ = config_.dataDirectory.isEmpty() ? storage.engineDir(EngineType::Gecko) : config_.dataDirectory;
  const QString runtimeRoot = dataDirectory_ + QStringLiteral("/runtime");
  const QString profileDirectory = dataDirectory_ + QStringLiteral("/profile");
  profile_ = std::make_unique<EngineProfile>(EngineType::Gecko, profileDirectory, this);
  QString error;
  // <AppData>/gecko also holds the Gecko UI's New Tab background (gecko/ui,
  // BrowserProfileService); the host's own directories are private.
  if (!ownDirectory(dataDirectory_, false, &error) || !ownDirectory(runtimeRoot, true, &error)) {
    lastError_ = error;
    qCWarning(lcGeckoBackend) << "Gecko storage:" << error;
    return false;
  }
  QStringList problems;
  milestone_ = GeckoRuntime::validate(config_.runtime, &problems).milestone;

  GeckoSession::Config session;
  session.networkFilter = true;  // Adult Protection and independent site security policy.
  session.multiWindow = true;    // Every browser window gets its own host display window.
  session.tabMove = true;        // Live tabs move between them (BrowserWindow::transferTabTo).
  session.runtime = config_.runtime;
  session.runtimeRoot = runtimeRoot;
  session.ipcRoot = config_.ipcRoot;
  session.display = config_.display;
  session.nativeDisplay = config_.nativeDisplay;
  session.profileDirectory = profileDirectory;
  session.logFile = dataDirectory_ + QStringLiteral("/host-output.log");
  session.testInput = config_.testInput;
  session.testExtensionXpi = config_.testExtensionXpi;
  session.standardFontsRoot = config_.standardFontsRoot;
  if (!session_->start(session, &error)) {
    lastError_ = error;
    qCWarning(lcGeckoBackend) << "the Gecko host did not start:" << error;
    return false;
  }
  return true;
}

EngineView *GeckoBackend::createView(QWidget *parent) {
  auto *view = new GeckoEngineView(this, parent);
  if (!adoptNext_.isEmpty()) {
    adopted_.insert(view, adoptNext_);
    adoptNext_.clear();
  }
  return view;
}

void GeckoBackend::setCookiePolicy(const QString &policy) {
  cookiePolicy_ = policy;
  applyCookiePolicy();
}

void GeckoBackend::applyCookiePolicy() {
  if (cookiePolicy_.isEmpty() || !session_ || session_->state() != GeckoSession::State::Ready || !session_->supportsPageTools())
    return;
  GeckoRequest *request = session_->submit(QStringLiteral("set_cookie_policy"), {{"policy", cookiePolicy_}}, 5000);
  connect(request, &GeckoRequest::finished, this, [](const QString &status, const QJsonObject &result) {
    if (status != QLatin1String("completed"))
      qCWarning(lcGeckoBackend) << "cookie policy refused:" << result.value(QStringLiteral("code")).toString(status);
  });
}

void GeckoBackend::setLivePreferences(const QJsonObject &prefs) {
  livePreferences_ = prefs;
  applyLivePreferences();
}

void GeckoBackend::applyLivePreferences() {
  if (livePreferences_.isEmpty() || !session_ || session_->state() != GeckoSession::State::Ready ||
      !session_->supportsPageTools())
    return;
  GeckoRequest *request = session_->submit(QStringLiteral("set_preferences"), {{"prefs", livePreferences_}}, 5000);
  connect(request, &GeckoRequest::finished, this, [](const QString &status, const QJsonObject &result) {
    if (status != QLatin1String("completed"))
      qCWarning(lcGeckoBackend) << "live preferences refused:" << result.value(QStringLiteral("code")).toString(status);
  });
}

EngineView *GeckoBackend::createEphemeralView(QWidget *parent) {
  // A private page lives in a private display window (Gecko's own private
  // browsing: nothing reaches the persistent profile). Without that feature
  // there is no private page.
  if (!session_->supportsPrivateWindows()) return nullptr;
  auto *view = new GeckoEngineView(this, parent);
  view->setPrivateBrowsing(true);
  return view;
}

void GeckoBackend::registerView(GeckoEngineView *view) { views_.append(view); }

void GeckoBackend::unregisterView(GeckoEngineView *view) {
  views_.removeAll(view);
  adopted_.remove(view);
}

GeckoEngineView *GeckoBackend::viewShowing(const QString &tabId) const {
  for (const auto &view : views_) {
    if (view && view->hostTabId() == tabId) return view;
  }
  return nullptr;
}

GeckoSessionView *GeckoBackend::takeHostTab(GeckoEngineView *view, const QString &windowId) {
  // Only a tab of the view's own display window: tabs never move.
  const auto inWindow = [this, &windowId](const QString &id) {
    return session_->view(id) && session_->view(id)->windowId() == windowId;
  };
  QString id = adopted_.take(view);
  if (!id.isEmpty()) {
    if (!inWindow(id)) return nullptr;
    contentTabs_.removeAll(id);
  } else {
    const auto spare = std::find_if(spareTabs_.begin(), spareTabs_.end(), inWindow);
    if (spare != spareTabs_.end()) {
      id = *spare;
      spareTabs_.erase(spare);
    }
  }
  GeckoSessionView *hostTab = id.isEmpty() ? nullptr : session_->view(id);
  return hostTab && !viewShowing(id) ? hostTab : nullptr;
}

GeckoBackend::HostWindow *GeckoBackend::hostWindow(const QWidget *window) {
  for (HostWindow &host : hostWindows_)
    if (window && host.owner == window) return &host;
  return nullptr;
}

const GeckoBackend::HostWindow *GeckoBackend::hostWindow(const QWidget *window) const {
  return const_cast<GeckoBackend *>(this)->hostWindow(window);
}

GeckoBackend::HostWindow *GeckoBackend::hostWindowById(const QString &windowId) {
  for (HostWindow &host : hostWindows_)
    if (host.windowId == windowId) return &host;
  return nullptr;
}

GeckoPresentationSurface *GeckoBackend::surfaceFor(const QWidget *view) const {
  const HostWindow *host = view ? hostWindow(view->window()) : nullptr;
  return host && host->surface ? host->surface : surface_;
}

QString GeckoBackend::hostWindowFor(QWidget *window, bool isPrivate) {
  if (!window || !session_->supportsMultiWindow() || session_->state() != GeckoSession::State::Ready) return {};
  if (isPrivate && !session_->supportsPrivateWindows()) return {};
  if (HostWindow *host = hostWindow(window)) {
    // A browser window's tabs are all private or all not: never mixed.
    if (host->isPrivate != isPrivate) return {};
    return host->shown() ? host->windowId : QString();
  }
  HostWindow host;
  host.owner = window;
  host.isPrivate = isPrivate;
  const QString primary = session_->primaryWindowId();
  const bool primaryTaken = std::any_of(hostWindows_.cbegin(), hostWindows_.cend(),
                                        [&](const HostWindow &item) { return item.windowId == primary; });
  // The host's first display window is a normal one.
  if (!isPrivate && !primaryTaken && session_->isWindowOpen(primary)) {
    // The host's first display window and its first tab exist already.
    host.windowId = primary;
    host.surface = surface_;
    host.ready = true;
  } else {
    QString windowId;
    GeckoRequest *request = session_->createWindow(&windowId, isPrivate);
    if (windowId.isEmpty()) {
      qCWarning(lcGeckoBackend) << "no Gecko window for a browser window: window limit";
      return {};
    }
    host.windowId = windowId;
    host.surface = new GeckoPresentationSurface(session_, this,
        config_.nativeDisplay ? config_.nativeDisplay->createPresentation(session_, nullptr) : nullptr);
    connect(host.surface, &GeckoPresentationSurface::statusChanged, this, &GeckoBackend::presentationStatusChanged);
    const QPointer<QWidget> owner(window);
    connect(request, &GeckoRequest::finished, this, [this, windowId, owner](const QString &status, const QJsonObject &result) {
      HostWindow *created = hostWindowById(windowId);
      if (!created) return;
      if (status == QLatin1String("completed")) {
        if (created->closed) return;  // closed as nobody's (onWindowOpened)
        created->ready = true;
        if (created->shown()) emit hostWindowReady(owner);
        else onWindowOpened(windowId);  // its browser window went away meanwhile
        return;
      }
      // Never used: a window the host still opens later is closed (onWindowOpened).
      created->closed = true;
      qCWarning(lcGeckoBackend) << "the Gecko host did not open a window:" << status << result;
      if (owner && !created->released) emit hostWindowFailed(owner, result.value(QStringLiteral("code")).toString(status));
    });
  }
  host.surface->bind(window, host.windowId);
  hostWindows_.push_back(host);
  return host.windowId;
}

bool GeckoBackend::isHostWindowReady(QWidget *window) const {
  const HostWindow *host = hostWindow(window);
  return host && host->ready && !host->closed && session_->isWindowOpen(host->windowId);
}

// A display window nobody shows (its browser window went away while it
// opened, or its creation timed out): closed. It has only its first, empty
// tab; a refusal leaves it to the session's shutdown.
void GeckoBackend::onWindowOpened(const QString &windowId) {
  HostWindow *host = hostWindowById(windowId);
  // Not one this backend asked for (the first window, not bound yet), shown,
  // or already being closed.
  if (!host || host->shown() || host->closing) return;
  host->closed = true;
  // The host tags a window before it reports the window's first tab, and a
  // close names every document of the window: closed once they are known.
  const QJsonObject documents = session_->documentSnapshot(windowId);
  if (documents.isEmpty() ||
      std::any_of(documents.begin(), documents.end(), [](const QJsonValue &document) { return document.toString().isEmpty(); })) {
    orphans_.insert(windowId);
    return;
  }
  host->closing = true;
  if (!session_->isWindowOpen(windowId)) return;
  qCInfo(lcGeckoBackend) << "closing a Gecko window no browser window shows";
  session_->closeWindow(windowId);
}

void GeckoBackend::onWindowClosed(const QString &windowId) {
  orphans_.remove(windowId);
  if (HostWindow *host = hostWindowById(windowId)) host->closed = true;
}

GeckoBackend::WindowClosure GeckoBackend::closureFor(QWidget *window) const {
  if (!session_->hostIsRunning() || session_->state() == GeckoSession::State::Stopping) return WindowClosure::None;
  if (!session_->supportsMultiWindow()) return WindowClosure::Shutdown;
  // Another browser window shows (or is about to show) a display window of
  // its own: the host stays.
  const bool others = std::any_of(hostWindows_.cbegin(), hostWindows_.cend(), [window](const HostWindow &host) {
    return host.shown() && host.owner != window;
  });
  if (!others) return WindowClosure::Shutdown;
  const HostWindow *own = hostWindow(window);
  return own && own->shown() && session_->isWindowOpen(own->windowId) ? WindowClosure::CloseWindow : WindowClosure::None;
}

void GeckoBackend::releaseHostWindow(QWidget *window) {
  HostWindow *own = hostWindow(window);
  if (!own || own->released) return;
  own->released = true;
  // Already open with its first tab: closed now; else when it opens.
  if (own->ready && !own->closed) onWindowOpened(own->windowId);
}

void GeckoBackend::requestWindowClose(QWidget *window, std::function<void(bool)> done) {
  HostWindow *own = hostWindow(window);
  if (!own || !own->shown() || !session_->isWindowOpen(own->windowId)) { done(true); return; }
  if (own->closing || session_->state() != GeckoSession::State::Ready) { done(false); return; }
  own->closing = true;
  const QString windowId = own->windowId;
  const quint64 generation = session_->generation();
  const QJsonObject documents = session_->documentSnapshot(windowId);
  QPointer<GeckoBackend> self(this);
  QPointer<QWidget> owner(window);
  auto finish = [self, windowId, done](bool allowed) {
    if (!self) return;
    if (HostWindow *host = self->hostWindowById(windowId)) host->closing = false;
    done(allowed);
  };
  GeckoRequest *request = session_->closeWindow(windowId);
  connect(request, &GeckoRequest::finished, this,
          [self, owner, windowId, generation, documents, finish](const QString &status, const QJsonObject &result) {
    if (!self) return;
    if (self->session_->generation() != generation) { finish(false); return; }
    if (status == QLatin1String("completed")) { finish(true); return; }
    if (status != QLatin1String("rejected") ||
        result.value(QStringLiteral("code")).toString() != QLatin1String("beforeunload-confirmation-required") ||
        result.value(QStringLiteral("documents")).toObject() != documents ||
        self->session_->documentSnapshot(windowId) != documents) { finish(false); return; }
    const bool confirmed = self->confirmDiscard(owner, QStringLiteral("Open Gecko pages"));
    if (!self) return;
    if (!confirmed || self->session_->generation() != generation || self->session_->state() != GeckoSession::State::Ready ||
        !self->session_->isWindowOpen(windowId) || self->session_->documentSnapshot(windowId) != documents) {
      finish(false); return;
    }
    GeckoRequest *discard = self->session_->closeWindow(windowId, true, documents);
    connect(discard, &GeckoRequest::finished, self.data(),
            [finish](const QString &status, const QJsonObject &) { finish(status == QLatin1String("completed")); });
  });
}

void GeckoBackend::expectCreatedTab(GeckoRequest *request, GeckoEngineView *view) {
  const QString requestId = request->id();
  expectedCreations_.insert(requestId, view);
  // Forget it once the request is over (the creation event came, or never will).
  connect(request, &GeckoRequest::finished, this, [this, requestId] {
    expectedCreations_.remove(requestId);
  }, Qt::SingleShotConnection);
}

void GeckoBackend::onViewCreated(GeckoSessionView *view, const QString &source) {
  const QJsonObject created = view->snapshot();
  const QString requestId = created.value(QStringLiteral("requestId")).toString();
  if (!requestId.isEmpty() && expectedCreations_.contains(requestId)) {
    const QPointer<GeckoEngineView> owner = expectedCreations_.take(requestId);
    if (owner && !owner->view_) {
      owner->bind(view);
    } else if (!owner) {
      qCWarning(lcGeckoBackend) << "retaining host tab whose widget disappeared" << view->tabId();
    }
    return;
  }
  if (!requestId.isEmpty()) {
    // A late creation after timeout/cancellation is not a reusable empty tab.
    qCWarning(lcGeckoBackend) << "retaining late host creation" << view->tabId();
    return;
  }
  const bool pagePopup = source == QLatin1String("content");
  if (pagePopup || source == QLatin1String("extension")) {
    // Route adoption through a view in the host tab's own window.
    contentTabs_.append(view->tabId());
    const QString openerId = created.value(QStringLiteral("openerTabId")).toString();
    auto *opener = openerId.isEmpty() ? nullptr : viewShowing(openerId);
    if (opener && opener->view_->windowId() != view->windowId()) opener = nullptr;
    if (!opener && !pagePopup) {
      for (const auto &candidate : views_) {
        if (candidate && candidate->view_ && candidate->view_->windowId() == view->windowId()) {
          opener = candidate;
          break;
        }
      }
    }
    if (opener) {
      const bool select = pagePopup || created.value(QStringLiteral("select")).toBool();
      emit opener->contentTabOpened(view->tabId(), select, pagePopup);
    }
    return;
  }
  // A tab of a display window nobody shows: the window closes with it, once
  // the tab's document is known.
  if (orphans_.contains(view->windowId())) {
    const QString windowId = view->windowId();
    connect(view, &GeckoSessionView::documentChanged, this, [this, windowId] {
      if (orphans_.remove(windowId)) onWindowOpened(windowId);
    });
    return;
  }
  spareTabs_.append(view->tabId());
}

bool GeckoBackend::confirmDiscard(QWidget *parent, const QString &title) const {
  if (confirmation_) return confirmation_(parent, title);
  QMessageBox box(QMessageBox::Warning, I18n::text(QStringLiteral("dialog.leave_page_title")),
                  I18n::text(QStringLiteral("dialog.leave_page_body"))
                      .arg(title.isEmpty() ? I18n::text(QStringLiteral("dialog.leave_page_untitled")) : title.left(120)),
                  QMessageBox::Discard | QMessageBox::Cancel, parent);
  box.button(QMessageBox::Discard)->setText(I18n::text(QStringLiteral("dialog.leave_page_discard")));
  box.button(QMessageBox::Cancel)->setText(I18n::text(QStringLiteral("common.cancel")));
  box.setDefaultButton(QMessageBox::Cancel);
  return box.exec() == QMessageBox::Discard;
}

void GeckoBackend::requestShutdown(QWidget *parent, std::function<void(bool)> done) {
  if (session_->state() == GeckoSession::State::Stopping || !session_->hostIsRunning()) { done(true); return; }
  // The host already completed an approved shutdown for this session and is
  // exiting on its own; its IPC is gone, but nothing is left to refuse.
  if (shutdownCompletedGeneration_ && shutdownCompletedGeneration_ == session_->generation()) { done(true); return; }
  if (session_->state() == GeckoSession::State::Starting && session_->views().isEmpty()) {
    done(session_->cancelStartup());
    return;
  }
  if (shutdownPending_ || session_->state() != GeckoSession::State::Ready) { done(false); return; }
  shutdownPending_ = true;
  const quint64 generation = session_->generation();
  const QJsonObject documents = session_->documentSnapshot();
  QPointer<GeckoBackend> self(this);
  QPointer<QWidget> owner(parent);
  auto finish = [self, done](bool allowed) {
    if (!self) return;
    self->shutdownPending_ = false;
    done(allowed);
  };
  GeckoRequest *request = session_->shutdown();
  connect(request, &GeckoRequest::finished, this,
          [self, owner, generation, documents, finish](const QString &status, const QJsonObject &result) {
    if (!self) return;
    if (self->session_->generation() != generation) { finish(false); return; }
    if (status == QLatin1String("completed")) self->shutdownCompletedGeneration_ = generation;
    if (status == QLatin1String("completed") || !self->session_->hostIsRunning()) { finish(true); return; }
    if (status != QLatin1String("rejected") ||
        result.value(QStringLiteral("code")).toString() != QLatin1String("beforeunload-confirmation-required") ||
        result.value(QStringLiteral("documents")).toObject() != documents ||
        self->session_->documentSnapshot() != documents) { finish(false); return; }
    const bool confirmed = self->confirmDiscard(owner, QStringLiteral("Open Gecko pages"));
    if (!self) return;
    if (!confirmed || self->session_->generation() != generation ||
        self->session_->state() != GeckoSession::State::Ready || self->session_->documentSnapshot() != documents) {
      finish(false); return;
    }
    GeckoRequest *discard = self->session_->shutdown(true, documents);
    connect(discard, &GeckoRequest::finished, self.data(),
            [self, generation, finish](const QString &status, const QJsonObject &) {
      if (self && status == QLatin1String("completed")) self->shutdownCompletedGeneration_ = generation;
      finish(status == QLatin1String("completed"));
    });
  });
}

bool GeckoBackend::eventFilter(QObject *watched, QEvent *event) {
  if (watched == qApp && event->type() == QEvent::Quit && session_->hostIsRunning() &&
      session_->state() != GeckoSession::State::Stopping) {
    // Covers menu/shortcut quit as well as window-manager close. Refusal keeps
    // the event loop and all windows alive; no destructor is used as consent.
    requestShutdown(QApplication::activeWindow(), [](bool allowed) {
      if (allowed && qApp) QTimer::singleShot(0, qApp, &QCoreApplication::quit);
    });
    return true;
  }
  return EngineBackend::eventFilter(watched, event);
}

bool GeckoBackend::shutdownHost(int timeoutMs) {
  if (!session_) return true;
  if (session_->hostIsRunning() && session_->state() != GeckoSession::State::Stopping) {
    struct Decision { bool accepted = false; bool finished = false; };
    auto decision = std::make_shared<Decision>();
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QPointer<QEventLoop> waiting(&loop);
    requestShutdown(QApplication::activeWindow(), [decision, waiting](bool allowed) {
      decision->accepted = allowed;
      decision->finished = true;
      if (waiting) waiting->quit();
    });
    timeout.start(timeoutMs);
    if (!decision->finished) loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!decision->finished) { qCWarning(lcGeckoBackend) << "shutdown still pending"; return false; }
    if (!decision->accepted) return false;
  }
  const QJsonObject cleanup = session_->stopHost(timeoutMs);
  qCInfo(lcGeckoBackend) << "Gecko host stopped" << cleanup;
  return cleanup.value(QStringLiteral("leftoversKilled")).toArray().isEmpty() &&
         cleanup.value(QStringLiteral("how")).toString() != QLatin1String("refused-live-session");
}

}  // namespace dalinira::engine
