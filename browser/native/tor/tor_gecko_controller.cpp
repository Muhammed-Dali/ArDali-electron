#include "tor/tor_gecko_controller.h"
#include "tor/torrc_writer.h"

#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>

#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

QString generateHexNonce16() {
  const quint64 a = QRandomGenerator::system()->generate64();
  const quint64 b = QRandomGenerator::system()->generate64();
  return QStringLiteral("%1%2").arg(a, 16, 16, QLatin1Char('0')).arg(b, 16, 16, QLatin1Char('0'));
}

bool createPrivateDir0700(const QString &path) {
  const QByteArray enc = QFile::encodeName(path);
  return ::mkdir(enc.constData(), 0700) == 0 && ::chmod(enc.constData(), 0700) == 0;
}

}  // namespace

TorGeckoController::TorGeckoController(QObject *parent) : QObject(parent) {
  connect(&session_, &TorSessionManager::failClosedTriggered, this, [this](const QString &reason) {
    handleTorLoss(reason);
  });
  connect(&session_, &TorSessionManager::stateChanged, this,
          [this](TorSessionState next, TorSessionState prev) {
            if (prev == TorSessionState::Connected && next != TorSessionState::Connected) {
              handleTorLoss(QStringLiteral("Tor session left Connected state (%1)").arg(torSessionStateName(next)));
            }
          });
}

TorGeckoController::~TorGeckoController() {
  shutdownAll();
}

bool TorGeckoController::isHostedSessionRunning() const {
  return hostedSession_.owner && hostedSession_.isRunning && hostedSession_.isRunning();
}

void TorGeckoController::registerHostedSession(QObject *owner,
                                               std::function<bool()> isRunning,
                                               std::function<qint64()> pid,
                                               std::function<void(const QString &reason)> forceStop) {
  hostedSession_.owner = owner;
  hostedSession_.isRunning = std::move(isRunning);
  hostedSession_.pid = std::move(pid);
  hostedSession_.forceStop = std::move(forceStop);
}

void TorGeckoController::clearHostedSession(QObject *owner) {
  if (!owner || hostedSession_.owner == owner) {
    hostedSession_ = HostedSessionHook{};
  }
}

void TorGeckoController::recordHostedSessionLaunch(const QString &runDirectory, const QString &profileDirectory) {
  failClosedTripped_ = false;
  lastFailClosedReason_.clear();
  if (identityGeneration_ == 0) identityGeneration_ = 1;
  activeRunDir_ = runDirectory;
  activeProfileDir_ = profileDirectory;
  if (activeSocksIsolationNonce_.isEmpty()) activeSocksIsolationNonce_ = generateHexNonce16();
}

void TorGeckoController::stopHostedSession(const QString &reason) {
  HostedSessionHook hook = std::move(hostedSession_);
  hostedSession_ = HostedSessionHook{};
  if (hook.owner && hook.forceStop) {
    hook.forceStop(reason);
  }
}

bool TorGeckoController::launchJailedTarget(const TorNetworkJail::Config &baseConfig,
                                            const QString &targetExecutable,
                                            const QStringList &targetArguments,
                                            QString *error) {
  const QString socks = session_.verifiedSocksSocketPath();
  if (session_.state() != TorSessionState::Connected || socks.isEmpty()) {
    if (error) {
      *error = QStringLiteral("refusing to launch Tor Gecko: Tor session is not Connected (state=%1)")
                   .arg(torSessionStateName(session_.state()));
    }
    return false;
  }
  TorNetworkJail::Config cfg = baseConfig;
  cfg.torSocksSocketPath = socks;
  failClosedTripped_ = false;
  lastFailClosedReason_.clear();
  if (!jail_.startCommand(cfg, targetExecutable, targetArguments, nullptr, error)) {
    return false;
  }
  if (identityGeneration_ == 0) identityGeneration_ = 1;
  activeProfileDir_ = cfg.torProfileDirectory;
  activeRunDir_ = cfg.torRunDirectory;
  if (activeSocksIsolationNonce_.isEmpty()) activeSocksIsolationNonce_ = generateHexNonce16();
  return true;
}

bool TorGeckoController::launchJailedTorGecko(const TorNetworkJail::Config &baseConfig,
                                              const TorGeckoProfileConfig &profileConfig,
                                              const QString &geckoExecutable,
                                              const QStringList &geckoArguments,
                                              QString *error) {
  const QString socks = session_.verifiedSocksSocketPath();
  if (session_.state() != TorSessionState::Connected || socks.isEmpty()) {
    if (error) {
      *error = QStringLiteral("refusing to launch Tor Gecko: Tor session is not Connected (state=%1)")
                   .arg(torSessionStateName(session_.state()));
    }
    return false;
  }
  TorNetworkJail::Config cfg = baseConfig;
  cfg.torSocksSocketPath = socks;
  failClosedTripped_ = false;
  lastFailClosedReason_.clear();
  if (!jail_.startTorGecko(cfg, profileConfig, geckoExecutable, geckoArguments, error)) {
    return false;
  }
  if (identityGeneration_ == 0) identityGeneration_ = 1;
  activeProfileDir_ = cfg.torProfileDirectory;
  activeRunDir_ = cfg.torRunDirectory;
  if (activeSocksIsolationNonce_.isEmpty()) activeSocksIsolationNonce_ = generateHexNonce16();
  return true;
}

bool TorGeckoController::safelyWipeEphemeralDir(const QString &dir,
                                                 const QString &allowedParentDir,
                                                 const QStringList &forbiddenNormalDirs) {
  if (dir.isEmpty() || allowedParentDir.isEmpty()) return false;
  const QString cleanDir = QDir::cleanPath(dir);
  const QString cleanParent = QDir::cleanPath(allowedParentDir);
  if (!cleanDir.startsWith(cleanParent + QLatin1Char('/'))) return false;
  for (const QString &forbidden : forbiddenNormalDirs) {
    if (!forbidden.isEmpty() && !areDisjointDirectories(cleanDir, forbidden)) return false;
  }
  struct stat st {};
  if (::lstat(QFile::encodeName(cleanDir).constData(), &st) != 0) {
    return true;  // Already gone
  }
  if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) return false;
  QDir d(cleanDir);
  return d.removeRecursively();
}

TorGeckoController::NewIdentityResult TorGeckoController::requestNewIdentity(
    const TorNetworkJail::Config &baseConfig,
    const TorGeckoProfileConfig &profileConfig,
    const QString &targetExecutable,
    const QStringList &targetArguments,
    const QString &identityParentDir,
    bool isGeckoTarget,
    bool relaunchTarget) {
  NewIdentityResult res;
  res.previousGeneration = identityGeneration_;
  res.oldGeckoPid = jail_.pid();
  if (res.oldGeckoPid <= 0 && hostedSession_.owner && hostedSession_.pid) {
    res.oldGeckoPid = hostedSession_.pid();
  }
  res.previousProfileDirectory = activeProfileDir_;

  const QString socks = session_.verifiedSocksSocketPath();
  if (session_.state() != TorSessionState::Connected || socks.isEmpty()) {
    res.error = QStringLiteral("New Identity refused: Tor session is not Connected (state=%1)")
                    .arg(torSessionStateName(session_.state()));
    return res;
  }
  if (!isSafeTorPath(identityParentDir, &res.error)) {
    return res;
  }
  for (const QString &forbidden : baseConfig.forbiddenNormalDirectories) {
    if (!forbidden.isEmpty() && !areDisjointDirectories(identityParentDir, forbidden)) {
      res.error = QStringLiteral("identityParentDir overlaps forbidden normal DaliNira directory: %1").arg(forbidden);
      return res;
    }
  }
  struct stat pst {};
  if (::lstat(QFile::encodeName(identityParentDir).constData(), &pst) != 0 ||
      !S_ISDIR(pst.st_mode) || pst.st_uid != ::getuid() || (pst.st_mode & 0777) != 0700) {
    res.error = QStringLiteral("identityParentDir must be an existing operator-owned 0700 directory");
    return res;
  }

  // Step 1: Terminate the old jailed Tor Gecko process completely (no surviving
  // sockets, TLS sessions, cookies, or DOM state) and verify PID absence via ESRCH.
  const bool hadHostedSession = bool(hostedSession_.owner);
  stopHostedSession(QStringLiteral("New Identity"));
  if (jail_.isRunning()) {
    jail_.stop(2000);
  }
  res.oldProcessTerminated = !jail_.isRunning() && !isHostedSessionRunning();
  if (res.oldGeckoPid > 0) {
    res.oldProcessVerifiedGone = (::kill(static_cast<pid_t>(res.oldGeckoPid), 0) == -1 && errno == ESRCH);
  } else {
    res.oldProcessVerifiedGone = true;
  }
  if (!res.oldProcessTerminated || !res.oldProcessVerifiedGone) {
    res.error = QStringLiteral("failed to terminate previous Tor Gecko process during New Identity");
    return res;
  }

  // Step 2: Wipe old ephemeral Tor profile & run directories (never touches normal DaliNira!).
  auto alreadyGone = [](const QString &dir) {
    struct stat st {};
    return ::lstat(QFile::encodeName(dir).constData(), &st) != 0 && errno == ENOENT;
  };
  bool wiped = true;
  if (!activeProfileDir_.isEmpty() && !(hadHostedSession && alreadyGone(activeProfileDir_))) {
    wiped = safelyWipeEphemeralDir(activeProfileDir_, identityParentDir, baseConfig.forbiddenNormalDirectories) && wiped;
  }
  if (!activeRunDir_.isEmpty() && !(hadHostedSession && alreadyGone(activeRunDir_))) {
    wiped = safelyWipeEphemeralDir(activeRunDir_, identityParentDir, baseConfig.forbiddenNormalDirectories) && wiped;
  }
  // Also remove the parent slot directory if it was created under identityParentDir.
  if (!activeProfileDir_.isEmpty()) {
    const QString slotDir = QFileInfo(activeProfileDir_).absolutePath();
    if (slotDir != QDir::cleanPath(identityParentDir) &&
        slotDir.startsWith(QDir::cleanPath(identityParentDir) + QLatin1Char('/'))) {
      safelyWipeEphemeralDir(slotDir, identityParentDir, baseConfig.forbiddenNormalDirectories);
    }
  }
  res.oldProfileWiped = wiped;
  activeProfileDir_.clear();
  activeRunDir_.clear();
  if (!wiped) {
    res.error = QStringLiteral("failed to wipe previous ephemeral Tor profile directory");
    return res;
  }

  // Step 3: Issue SIGNAL NEWNYM over authenticated SAFECOOKIE Tor control port
  // so Tor marks existing circuits dirty and creates fresh circuits for new streams.
  QString nymErr;
  res.signalNewNymSent = session_.requestNewNym(&res.torNewNymRateLimited, &nymErr);
  if (!res.signalNewNymSent) {
    res.error = QStringLiteral("SIGNAL NEWNYM failed during New Identity: %1").arg(nymErr);
    return res;
  }

  // Step 4: Allocate brand-new 0700 ephemeral profile & run dirs + rotate epoch/nonce.
  const quint64 nextGen = identityGeneration_ + 1;
  const QString nonce = generateHexNonce16();
  const QString slot = QStringLiteral("%1/id-%2-%3").arg(QDir::cleanPath(identityParentDir)).arg(nextGen).arg(nonce.left(12));
  const QString newRun = slot + QStringLiteral("/run");
  const QString newProf = slot + QStringLiteral("/profile");
  if (!createPrivateDir0700(slot) || !createPrivateDir0700(newRun) || !createPrivateDir0700(newProf)) {
    res.error = QStringLiteral("failed to create fresh 0700 identity directories under %1").arg(slot);
    return res;
  }

  TorNetworkJail::Config nextJailCfg = baseConfig;
  nextJailCfg.torSocksSocketPath = socks;
  nextJailCfg.torRunDirectory = newRun;
  nextJailCfg.torProfileDirectory = newProf;

  TorGeckoProfileConfig nextProfCfg = profileConfig;
  nextProfCfg.profileDirectory = newProf;
  for (const QString &f : baseConfig.forbiddenNormalDirectories) {
    if (!nextProfCfg.forbiddenNormalDirectories.contains(f)) {
      nextProfCfg.forbiddenNormalDirectories.append(f);
    }
  }
  nextProfCfg.jailedSocksSocketPath =
      QString::fromLatin1(TorNetworkJail::kJailedSocksMountDir) + QLatin1Char('/') + QFileInfo(socks).fileName();

  // Always prepare fresh hardened user.js even if relaunchTarget is false.
  if (!prepareTorGeckoProfile(nextProfCfg, &res.error)) {
    return res;
  }

  // Step 5: Relaunch fresh jailed Tor Gecko (or target) on the brand-new profile.
  if (relaunchTarget) {
    QStringList effArgs = targetArguments;
    if (isGeckoTarget) {
      // Replace any `-profile <old>` value with the brand-new profile path.
      for (int i = 0; i + 1 < effArgs.size(); ++i) {
        if (effArgs[i] == QLatin1String("-profile")) {
          effArgs[i + 1] = newProf;
          break;
        }
      }
    }
    const bool launched = isGeckoTarget
                              ? jail_.startTorGecko(nextJailCfg, nextProfCfg, targetExecutable, effArgs, &res.error)
                              : jail_.startCommand(nextJailCfg, targetExecutable, effArgs, nullptr, &res.error);
    if (!launched) {
      return res;
    }
    res.newGeckoPid = jail_.pid();
  }

  identityGeneration_ = nextGen;
  activeProfileDir_ = newProf;
  activeRunDir_ = newRun;
  activeSocksIsolationNonce_ = nonce;

  res.newGeneration = nextGen;
  res.newProfileDirectory = newProf;
  res.newRunDirectory = newRun;
  res.socksIsolationNonce = nonce;
  res.ok = true;
  emit newIdentityCompleted(res);
  return res;
}

void TorGeckoController::handleTorLoss(const QString &reason) {
  failClosedTripped_ = true;
  lastFailClosedReason_ = reason;
  stopHostedSession(reason);
  if (jail_.isRunning()) {
    jail_.stop(1000);
  }
  emit torGeckoFailClosed(reason);
}

void TorGeckoController::shutdownAll() {
  stopHostedSession(QStringLiteral("Tor disabled"));
  if (jail_.isRunning()) {
    jail_.stop(1500);
  }
  if (session_.state() != TorSessionState::Disabled) {
    session_.disable();
  }
  activeProfileDir_.clear();
  activeRunDir_.clear();
  activeSocksIsolationNonce_.clear();
  identityGeneration_ = 0;
}

}  // namespace dalinira::tor
