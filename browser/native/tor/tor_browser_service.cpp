#include "tor/tor_browser_service.h"
#include "tor/tor_gecko_profile.h"
#include "tor/torrc_writer.h"
#include "i18n/i18n.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

bool makeDir0700(const QString &path) {
  const QByteArray enc = QFile::encodeName(path);
  return ::mkdir(enc.constData(), 0700) == 0 && ::chmod(enc.constData(), 0700) == 0;
}

QString createPrivateEphemeralRoot() {
  const quint64 nonce = QRandomGenerator::system()->generate64();
  const QString path = QStringLiteral("/tmp/dalinira-tor-%1-%2")
                           .arg(static_cast<qulonglong>(::getuid()))
                           .arg(nonce, 16, 16, QLatin1Char('0'));
  if (!makeDir0700(path)) return {};
  return path;
}

}  // namespace

TorBrowserService::TorBrowserService(QObject *parent) : QObject(parent) {
  // Strictly lazy / OFF by default: ZERO Tor processes, ZERO timers, ZERO
  // network sockets, ZERO temporary directories allocated here.
  auto *sm = controller_.sessionManager();
  connect(sm, &TorSessionManager::stateChanged, this,
          [this](TorSessionState next, TorSessionState prev) {
            if (next == TorSessionState::Connected || next == TorSessionState::Disabled) {
              failClosedReason_.clear();
              lastError_.clear();
            }
            emit stateChanged(next, prev);
            const bool prevAvail = (prev == TorSessionState::Connected);
            const bool nextAvail = (next == TorSessionState::Connected);
            if (prevAvail != nextAvail) {
              emit torTabAvailabilityChanged(nextAvail);
            }
          });
  connect(sm, &TorSessionManager::bootstrapProgressChanged, this,
          [this](int percent, const QString &, const QString &summary) {
            emit bootstrapProgressChanged(percent, summary);
          });
  connect(sm, &TorSessionManager::failClosedTriggered, this,
          [this](const QString &reason) {
            failClosedReason_ = reason;
            lastError_ = reason;
            emit failClosedNotified(reason);
          });
  connect(sm, &TorSessionManager::errorOccurred, this,
          [this](const QString &msg) {
            lastError_ = msg;
            emit errorOccurred(msg);
          });
}

TorBrowserService::~TorBrowserService() {
  disableTor();
}

QString TorBrowserService::honestAnonymityNotice() {
  return I18n::text(QStringLiteral("tor.anonymity_notice"));
}

QString TorBrowserService::localizedStateLabel(TorSessionState state) {
  switch (state) {
    case TorSessionState::Disabled: return I18n::text(QStringLiteral("tor.state.disabled"));
    case TorSessionState::Starting: return I18n::text(QStringLiteral("tor.state.starting"));
    case TorSessionState::Bootstrapping: return I18n::text(QStringLiteral("tor.state.bootstrapping"));
    case TorSessionState::Connected: return I18n::text(QStringLiteral("tor.state.connected"));
    case TorSessionState::Disconnecting: return I18n::text(QStringLiteral("tor.state.disconnecting"));
    case TorSessionState::Failed: return I18n::text(QStringLiteral("tor.state.failed"));
  }
  return I18n::text(QStringLiteral("tor.state.unknown"));
}

bool TorBrowserService::isEnabled() const {
  const TorSessionState s = state();
  return s != TorSessionState::Disabled && s != TorSessionState::Disconnecting;
}

bool TorBrowserService::canOpenTorTab() const {
  return isConnected() && !verifiedSocksSocketPath().isEmpty();
}

bool TorBrowserService::enableTor(QString *error) {
  EnableOptions opts;
  opts.binaryOptions.applicationDirPath = QCoreApplication::applicationDirPath();
  opts.binaryOptions.allowSystemFallback = false;
  opts.binaryOptions.requireOfficialBundle = true;
  opts.forbiddenNormalDirectories = {
      QDir::homePath() + QStringLiteral("/.config/DaliNira"),
      QDir::homePath() + QStringLiteral("/.local/share/DaliNira"),
  };
  return enableTor(opts, error);
}

bool TorBrowserService::enableTor(const EnableOptions &options, QString *error) {
  const TorSessionState cur = state();
  if (cur == TorSessionState::Starting || cur == TorSessionState::Bootstrapping ||
      cur == TorSessionState::Connected) {
    return true;
  }

  lastError_.clear();
  failClosedReason_.clear();

  // 0. Tor tabs need Qt on native Wayland; refuse before any Tor process runs.
  if (!torTabsUnavailableReason_.isEmpty()) {
    lastError_ = torTabsUnavailableReason_;
    failClosedReason_ = lastError_;
    if (error) *error = lastError_;
    emit errorOccurred(lastError_);
    emit failClosedNotified(lastError_);
    return false;
  }

  // 1. Resolve and verify official C Tor binary (bundled first, optional dev fallback).
  TorBinaryLocatorOptions binOpts = options.binaryOptions;
  if (binOpts.applicationDirPath.isEmpty()) {
    binOpts.applicationDirPath = QCoreApplication::applicationDirPath();
  }
  lastBinaryResolution_ = locateTorBinary(binOpts);
  if (!lastBinaryResolution_.ok) {
    lastError_ = lastBinaryResolution_.error;
    failClosedReason_ = lastError_;
    if (error) *error = lastError_;
    emit errorOccurred(lastError_);
    emit failClosedNotified(lastError_);
    return false;
  }

  // 2. Allocate private 0700 ephemeral root strictly disjoint from normal DaliNira dirs.
  cleanupEphemeralRoot();
  forbiddenNormalDirs_ = options.forbiddenNormalDirectories;
  if (forbiddenNormalDirs_.isEmpty()) {
    forbiddenNormalDirs_ = {
        QDir::homePath() + QStringLiteral("/.config/DaliNira"),
        QDir::homePath() + QStringLiteral("/.local/share/DaliNira"),
    };
  }

  if (!options.ephemeralRootDirectory.isEmpty()) {
    if (!isSafeTorPath(options.ephemeralRootDirectory, &lastError_)) {
      failClosedReason_ = lastError_;
      if (error) *error = lastError_;
      emit failClosedNotified(lastError_);
      return false;
    }
    for (const QString &forbidden : forbiddenNormalDirs_) {
      if (!forbidden.isEmpty() && !areDisjointDirectories(options.ephemeralRootDirectory, forbidden)) {
        lastError_ = QStringLiteral("Tor ephemeral root overlaps forbidden normal DaliNira directory");
        failClosedReason_ = lastError_;
        if (error) *error = lastError_;
        emit failClosedNotified(lastError_);
        return false;
      }
    }
    ephemeralRoot_ = QDir::cleanPath(options.ephemeralRootDirectory);
    ownsEphemeralRoot_ = false;
    if (!QFileInfo::exists(ephemeralRoot_) && !makeDir0700(ephemeralRoot_)) {
      lastError_ = QStringLiteral("failed to create private 0700 Tor ephemeral root");
      failClosedReason_ = lastError_;
      if (error) *error = lastError_;
      emit failClosedNotified(lastError_);
      return false;
    }
  } else {
    ephemeralRoot_ = createPrivateEphemeralRoot();
    ownsEphemeralRoot_ = !ephemeralRoot_.isEmpty();
    if (ephemeralRoot_.isEmpty()) {
      lastError_ = QStringLiteral("failed to allocate private 0700 Tor runtime directory");
      failClosedReason_ = lastError_;
      if (error) *error = lastError_;
      emit failClosedNotified(lastError_);
      return false;
    }
  }

  const QString torRunDir = ephemeralRoot_ + QStringLiteral("/tor-run");
  const QString torDataDir = ephemeralRoot_ + QStringLiteral("/tor-data");
  const QString identitiesDir = ephemeralRoot_ + QStringLiteral("/identities");
  if (!makeDir0700(identitiesDir)) {
    // Allow pre-existing 0700 directory when caller supplied ephemeralRootDirectory.
    struct stat st {};
    if (::lstat(QFile::encodeName(identitiesDir).constData(), &st) != 0 ||
        !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 0777) != 0700) {
      lastError_ = QStringLiteral("failed to create private 0700 Tor identities directory");
      failClosedReason_ = lastError_;
      cleanupEphemeralRoot();
      if (error) *error = lastError_;
      emit failClosedNotified(lastError_);
      return false;
    }
  }

  TorSessionManager::Config smCfg;
  smCfg.processConfig.torBinaryPath = lastBinaryResolution_.binaryPath;
  smCfg.processConfig.officialBundleDirectory = lastBinaryResolution_.officialBundleDirectory;
  smCfg.processConfig.runDirectory = torRunDir;
  smCfg.processConfig.dataDirectory = torDataDir;
  smCfg.processConfig.disableNetwork = options.disableNetwork;
  smCfg.processConfig.allowTestEnv = options.allowTestEnv;
  smCfg.processConfig.testEnvironment = options.testEnvironment;
  smCfg.isolationProbe = options.isolationProbe;

  QString enableErr;
  if (!controller_.sessionManager()->enable(smCfg, &enableErr)) {
    lastError_ = enableErr;
    failClosedReason_ = enableErr;
    cleanupEphemeralRoot();
    if (error) *error = enableErr;
    return false;
  }
  offlinePageFixture_ = options.offlinePageFixture && options.allowTestEnv &&
                        !options.binaryOptions.explicitBinaryPath.isEmpty() &&
                        options.testEnvironment.value(QStringLiteral("DALINIRA_FAKE_TOR_MODE")) == QLatin1String("offline-page");
  return true;
}

void TorBrowserService::disableTor() {
  offlinePageFixture_ = false;
  const bool hadError = !failClosedReason_.isEmpty() || !lastError_.isEmpty();
  const TorSessionState prev = state();
  controller_.shutdownAll();
  cleanupEphemeralRoot();
  lastNewNymRateLimited_ = false;
  if (state() == TorSessionState::Disabled) {
    failClosedReason_.clear();
    lastError_.clear();
    if (hadError && prev == TorSessionState::Disabled) {
      emit stateChanged(TorSessionState::Disabled, TorSessionState::Disabled);
    }
  }
}

TorGeckoController::NewIdentityResult TorBrowserService::requestNewIdentity(
    const QStringList &forbiddenNormalDirs, QString *error) {
  TorGeckoController::NewIdentityResult res;
  if (!isConnected()) {
    res.error = I18n::text(QStringLiteral("tor.new_identity_rejected")).arg(localizedStateLabel(state()));
    lastError_ = res.error;
    if (error) *error = res.error;
    emit errorOccurred(res.error);
    return res;
  }

  const QString identitiesDir = ephemeralRoot_ + QStringLiteral("/identities");
  TorNetworkJail::Config jcfg;
  jcfg.enableGpu = false;  // Software WebRender enforced in Tor mode.
  jcfg.forbiddenNormalDirectories = forbiddenNormalDirs.isEmpty() ? forbiddenNormalDirs_ : forbiddenNormalDirs;

  TorGeckoProfileConfig pcfg;
  pcfg.disableWebRtc = true;
  pcfg.disableBundledExtensions = true;  // uBlock Origin off in Tor profile.
  pcfg.enableResistFingerprinting = true;
  pcfg.enableLetterboxing = true;

  // Perform full process teardown (ESRCH verified) + ephemeral profile wipe +
  // SIGNAL NEWNYM + fresh 0700 profile generation without auto-spawning an
  // unconfigured binary until the browser view attaches.
  res = controller_.requestNewIdentity(jcfg, pcfg, QString(), {}, identitiesDir, false, false);
  if (!res.ok) {
    lastError_ = res.error;
    if (error) *error = res.error;
    emit errorOccurred(res.error);
    return res;
  }

  lastError_.clear();
  failClosedReason_.clear();
  lastNewNymRateLimited_ = res.torNewNymRateLimited;
  emit newIdentityCompleted(res.newGeneration, res.torNewNymRateLimited);
  return res;
}

bool TorBrowserService::guardQtService(bool isTorTab, TorQtService service, QString *reason) const {
  return isQtServiceAllowedForSession(isTorTab, service, reason);
}

TorIpcDecision TorBrowserService::guardInboundGeckoIpc(bool isTorTab, const QJsonObject &message) const {
  return evaluateGeckoIpcMessageForSession(isTorTab, message);
}

TorIpcDecision TorBrowserService::guardOutboundGeckoCommand(bool isTorTab, const QJsonObject &command) const {
  return evaluateQtToGeckoCommandForSession(isTorTab, command);
}

void TorBrowserService::cleanupEphemeralRoot() {
  if (ephemeralRoot_.isEmpty()) return;
  const QString root = ephemeralRoot_;
  const bool wipeWholeRoot = ownsEphemeralRoot_;
  ephemeralRoot_.clear();
  ownsEphemeralRoot_ = false;

  for (const QString &forbidden : forbiddenNormalDirs_) {
    if (!forbidden.isEmpty() && !areDisjointDirectories(root, forbidden)) {
      return;
    }
  }
  struct stat st {};
  if (::lstat(QFile::encodeName(root).constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
    return;
  }
  if (wipeWholeRoot) {
    QDir(root).removeRecursively();
  } else {
    // Only wipe our own subdirs inside caller-provided root.
    for (const char *sub : {"tor-run", "tor-data", "identities"}) {
      const QString subPath = root + QLatin1Char('/') + QLatin1String(sub);
      if (QFileInfo::exists(subPath)) {
        QDir(subPath).removeRecursively();
      }
    }
  }
}

}  // namespace dalinira::tor
