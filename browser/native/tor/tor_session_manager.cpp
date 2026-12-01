#include "tor/tor_session_manager.h"
#include "tor/torrc_writer.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>

#include <cerrno>
#include <cstring>
#include <sched.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace dalinira::tor {

QString torSessionStateName(TorSessionState state) {
  switch (state) {
    case TorSessionState::Disabled: return QStringLiteral("Disabled");
    case TorSessionState::Starting: return QStringLiteral("Starting");
    case TorSessionState::Bootstrapping: return QStringLiteral("Bootstrapping");
    case TorSessionState::Connected: return QStringLiteral("Connected");
    case TorSessionState::Disconnecting: return QStringLiteral("Disconnecting");
    case TorSessionState::Failed: return QStringLiteral("Failed");
  }
  return QStringLiteral("Failed");
}

bool probeLinuxNetworkIsolation(QString *reason) {
  auto readSysctlInt = [](const char *path, int *out) -> bool {
    QFile f(QString::fromLatin1(path));
    if (!f.open(QIODevice::ReadOnly)) return false;
    bool ok = false;
    const int val = QString::fromLatin1(f.readAll()).trimmed().toInt(&ok);
    if (ok) *out = val;
    return ok;
  };
  int val = 0;
  if (readSysctlInt("/proc/sys/kernel/unprivileged_userns_clone", &val) && val == 0) {
    if (reason) *reason = QStringLiteral("unprivileged user namespaces are disabled by kernel sysctl");
    return false;
  }
  if (readSysctlInt("/proc/sys/user/max_user_namespaces", &val) && val <= 0) {
    if (reason) *reason = QStringLiteral("max_user_namespaces is 0; Tor network isolation unavailable");
    return false;
  }

  const pid_t pid = ::fork();
  if (pid < 0) {
    if (reason) *reason = QStringLiteral("fork failed during Tor isolation probe");
    return false;
  }
  if (pid == 0) {
    if (::unshare(CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWNS) != 0) {
      ::_exit(errno == EPERM ? 10 : (errno == ENOSYS ? 11 : 12));
    }
    ::_exit(0);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (reason) {
      *reason = QStringLiteral("unprivileged user/net/mount namespace isolation unavailable (probe exit %1)")
                    .arg(code);
    }
    return false;
  }
  return true;
}

TorSessionManager::TorSessionManager(QObject *parent) : QObject(parent) {
  // Default state is Disabled: zero processes, sockets, or running timers.
  readyPollTimer_.setInterval(50);
  controlReadyDeadlineTimer_.setSingleShot(true);
  bootstrapDeadlineTimer_.setSingleShot(true);
  socksHealthTimer_.setInterval(1000);

  connect(&readyPollTimer_, &QTimer::timeout, this, &TorSessionManager::pollControlSocketReady);
  connect(&controlReadyDeadlineTimer_, &QTimer::timeout, this, [this] {
    if (state_ == TorSessionState::Starting) {
      failClosed(QStringLiteral("timed out waiting for Tor control socket and cookie"));
    }
  });
  connect(&bootstrapDeadlineTimer_, &QTimer::timeout, this, &TorSessionManager::onBootstrapTimeout);
  connect(&socksHealthTimer_, &QTimer::timeout, this, [this] {
    if (state_ != TorSessionState::Connected) return;
    QString err;
    if (!process_.isSameProcessAlive()) {
      failClosed(QStringLiteral("Tor process is no longer alive"));
    } else if (!control_.isAuthenticated()) {
      failClosed(QStringLiteral("Tor control session lost authentication"));
    } else if (!verifySocksSocketPresent(&err)) {
      failClosed(QStringLiteral("Tor SOCKS socket lost: %1").arg(err));
    }
  });

  connect(&process_, &TorProcess::exited, this, &TorSessionManager::onProcessExited);
  connect(&control_, &TorControlClient::authenticated, this, &TorSessionManager::onControlAuthenticated);
  connect(&control_, &TorControlClient::authenticationFailed, this, &TorSessionManager::onControlAuthFailed);
  connect(&control_, &TorControlClient::bootstrapStatusReceived, this, &TorSessionManager::onBootstrapStatus);
  connect(&control_, &TorControlClient::networkLivenessChanged, this, &TorSessionManager::onNetworkLivenessChanged);
  connect(&control_, &TorControlClient::torVersionReceived, this, [this](const QString &ver) { torVersion_ = ver; });
  connect(&control_, &TorControlClient::protocolError, this, &TorSessionManager::onControlProtocolError);
  connect(&control_, &TorControlClient::disconnected, this, &TorSessionManager::onControlDisconnected);
}

TorSessionManager::~TorSessionManager() {
  if (state_ != TorSessionState::Disabled) {
    disable();
  }
}

QString TorSessionManager::verifiedSocksSocketPath() const {
  if (state_ != TorSessionState::Connected) return {};
  return verifiedSocksSocket_;
}

bool TorSessionManager::enable(const Config &config, QString *error) {
  if (state_ != TorSessionState::Disabled && state_ != TorSessionState::Failed) {
    if (error) *error = QStringLiteral("Tor session cannot be enabled from state %1").arg(torSessionStateName(state_));
    return false;
  }

  // Enforce OS network isolation prerequisite BEFORE launching Tor (Decision D2).
  QString isoReason;
  const bool isolated = config.isolationProbe ? config.isolationProbe(&isoReason)
                                              : probeLinuxNetworkIsolation(&isoReason);
  if (!isolated) {
    const QString msg = isoReason.isEmpty() ? QStringLiteral("required Linux network isolation unavailable") : isoReason;
    if (error) *error = msg;
    failClosed(msg);
    return false;
  }

  config_ = config;
  bootstrapProgress_ = 0;
  bootstrapTag_.clear();
  bootstrapSummary_.clear();
  lastError_.clear();
  torVersion_.clear();
  verifiedSocksSocket_.clear();
  networkLivenessUp_ = false;
  controlConnectIssued_ = false;

  setState(TorSessionState::Starting);

  QString startErr;
  if (!process_.start(config_.processConfig, &startErr)) {
    if (error) *error = startErr;
    failClosed(startErr);
    return false;
  }

  controlReadyDeadlineTimer_.start(config_.controlReadyTimeoutMs > 0 ? config_.controlReadyTimeoutMs : 15000);
  readyPollTimer_.start();
  return true;
}

void TorSessionManager::disable() {
  if (state_ == TorSessionState::Disabled) return;

  readyPollTimer_.stop();
  controlReadyDeadlineTimer_.stop();
  bootstrapDeadlineTimer_.stop();
  socksHealthTimer_.stop();
  verifiedSocksSocket_.clear();

  setState(TorSessionState::Disconnecting);

  if (control_.isAuthenticated()) {
    control_.sendShutdown();
  }
  control_.disconnectFromControl();
  process_.stop(4000);

  bootstrapProgress_ = 0;
  bootstrapTag_.clear();
  bootstrapSummary_.clear();
  lastError_.clear();
  networkLivenessUp_ = false;
  controlConnectIssued_ = false;

  setState(TorSessionState::Disabled);
}

bool TorSessionManager::requestNewNym(bool *rateLimitedOut, QString *error) {
  if (rateLimitedOut) *rateLimitedOut = false;
  if (state_ != TorSessionState::Connected || !control_.isAuthenticated() || !process_.isSameProcessAlive()) {
    if (error) {
      *error = QStringLiteral("cannot send SIGNAL NEWNYM: Tor session is not Connected (state=%1)")
                   .arg(torSessionStateName(state_));
    }
    return false;
  }
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  if (lastNewNymEpochMs_ > 0 && (nowMs - lastNewNymEpochMs_) < 10000) {
    if (rateLimitedOut) *rateLimitedOut = true;
  }
  if (!control_.sendNewNym(error)) {
    return false;
  }
  lastNewNymEpochMs_ = nowMs;
  return true;
}

void TorSessionManager::setState(TorSessionState next) {
  if (state_ == next) return;
  const TorSessionState prev = state_;
  state_ = next;
  emit stateChanged(next, prev);
}

void TorSessionManager::failClosed(const QString &reason) {
  readyPollTimer_.stop();
  controlReadyDeadlineTimer_.stop();
  bootstrapDeadlineTimer_.stop();
  socksHealthTimer_.stop();

  verifiedSocksSocket_.clear();
  networkLivenessUp_ = false;
  controlConnectIssued_ = false;
  lastError_ = reason;

  // Ensure no live Tor daemon or control socket remains usable on failure.
  control_.disconnectFromControl();
  if (process_.isRunning() || process_.pid() > 0) {
    process_.stop(1500);
  }

  setState(TorSessionState::Failed);
  emit errorOccurred(reason);
  emit failClosedTriggered(reason);
}

void TorSessionManager::pollControlSocketReady() {
  if (state_ != TorSessionState::Starting || controlConnectIssued_) {
    readyPollTimer_.stop();
    return;
  }
  if (!process_.isSameProcessAlive()) {
    failClosed(QStringLiteral("Tor process exited before control socket became ready"));
    return;
  }
  struct stat sst {};
  struct stat cst {};
  const bool sockOk = (::lstat(QFile::encodeName(process_.controlSocketPath()).constData(), &sst) == 0 &&
                       S_ISSOCK(sst.st_mode) && sst.st_uid == ::getuid() && (sst.st_mode & 0077) == 0);
  const bool cookieOk = (::lstat(QFile::encodeName(process_.cookieAuthFile()).constData(), &cst) == 0 &&
                         S_ISREG(cst.st_mode) && cst.st_uid == ::getuid() && (cst.st_mode & 0077) == 0 &&
                         cst.st_size == TorControlClient::kCookieSizeBytes);
  if (!sockOk || !cookieOk) return;

  readyPollTimer_.stop();
  controlConnectIssued_ = true;

  TorControlClient::ConnectConfig ccfg;
  ccfg.controlSocketPath = process_.controlSocketPath();
  ccfg.cookieAuthFile = process_.cookieAuthFile();
  ccfg.expectedPeerPid = process_.pid();
  ccfg.authTimeoutMs = 10000;

  QString err;
  if (!control_.connectAndAuthenticate(ccfg, &err)) {
    failClosed(QStringLiteral("failed to initiate Tor control authentication: %1").arg(err));
  }
}

void TorSessionManager::onControlAuthenticated() {
  if (state_ != TorSessionState::Starting) return;
  controlReadyDeadlineTimer_.stop();

  setState(TorSessionState::Bootstrapping);
  if (config_.bootstrapTimeoutMs > 0) {
    bootstrapDeadlineTimer_.start(config_.bootstrapTimeoutMs);
  }

  QString err;
  if (!control_.subscribeDefaultEvents(&err) || !control_.queryVersion(&err) || !control_.queryBootstrapPhase(&err)) {
    failClosed(QStringLiteral("failed to initialize Tor control session: %1").arg(err));
  }
}

void TorSessionManager::onControlAuthFailed(const QString &reason) {
  if (state_ == TorSessionState::Disconnecting || state_ == TorSessionState::Disabled) return;
  failClosed(QStringLiteral("Tor control authentication failed: %1").arg(reason));
}

bool TorSessionManager::verifySocksSocketPresent(QString *error) const {
  const QString sockPath = process_.socksSocketPath();
  if (!isSafeUnixSocketPath(sockPath, error)) return false;
  const QString parentDir = QFileInfo(sockPath).absolutePath();
  struct stat pst {};
  if (::lstat(QFile::encodeName(parentDir).constData(), &pst) != 0 || !S_ISDIR(pst.st_mode) ||
      pst.st_uid != ::getuid() || (pst.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("SOCKS socket parent directory is not operator-owned 0700");
    return false;
  }
  struct stat sst {};
  if (::lstat(QFile::encodeName(sockPath).constData(), &sst) != 0 || !S_ISSOCK(sst.st_mode) ||
      sst.st_uid != ::getuid() || (sst.st_mode & 0077) != 0) {
    if (error) *error = QStringLiteral("SOCKS socket missing or has unsafe permissions");
    return false;
  }
  return true;
}

void TorSessionManager::onBootstrapStatus(int progress, const QString &tag, const QString &summary) {
  if (state_ != TorSessionState::Bootstrapping && state_ != TorSessionState::Connected) return;
  bootstrapProgress_ = progress;
  bootstrapTag_ = tag;
  bootstrapSummary_ = summary;
  emit bootstrapProgressChanged(progress, tag, summary);

  // Never mark Connected if network is disabled (DisableNetwork 1) or verification fails.
  if (state_ == TorSessionState::Bootstrapping && progress == 100 && tag == QLatin1String("done")) {
    if (config_.processConfig.disableNetwork) {
      // Offline mode must never report Connected even if a peer claims 100%.
      return;
    }
    QString err;
    if (!process_.isSameProcessAlive() || !control_.isAuthenticated() || !verifySocksSocketPresent(&err)) {
      failClosed(QStringLiteral("bootstrap reported done without verified Tor process/control/SOCKS socket: %1").arg(err));
      return;
    }
    bootstrapDeadlineTimer_.stop();
    verifiedSocksSocket_ = process_.socksSocketPath();
    networkLivenessUp_ = true;
    setState(TorSessionState::Connected);
    socksHealthTimer_.start();
  }
}

void TorSessionManager::onNetworkLivenessChanged(bool up) {
  networkLivenessUp_ = up;
  if (!up && state_ == TorSessionState::Connected) {
    // Do NOT allow direct fallback; keep state fail-closed until explicitly handled.
    failClosed(QStringLiteral("Tor reported NETWORK_LIVENESS DOWN"));
  }
}

void TorSessionManager::onControlDisconnected(const QString &reason) {
  if (state_ == TorSessionState::Disconnecting || state_ == TorSessionState::Disabled ||
      state_ == TorSessionState::Failed) {
    return;
  }
  failClosed(QStringLiteral("Tor control connection lost: %1").arg(reason));
}

void TorSessionManager::onControlProtocolError(const QString &reason) {
  if (state_ == TorSessionState::Disconnecting || state_ == TorSessionState::Disabled ||
      state_ == TorSessionState::Failed) {
    return;
  }
  failClosed(QStringLiteral("Tor control protocol error: %1").arg(reason));
}

void TorSessionManager::onProcessExited(int exitCode, QProcess::ExitStatus status, bool expected) {
  if (expected || state_ == TorSessionState::Disconnecting || state_ == TorSessionState::Disabled ||
      state_ == TorSessionState::Failed) {
    return;
  }
  const QString kind = (status == QProcess::CrashExit) ? QStringLiteral("crashed") : QStringLiteral("exited unexpectedly");
  failClosed(QStringLiteral("Tor process %1 (exit code %2)").arg(kind).arg(exitCode));
}

void TorSessionManager::onBootstrapTimeout() {
  if (state_ == TorSessionState::Bootstrapping) {
    failClosed(QStringLiteral("Tor bootstrap timed out at %1% (%2)").arg(bootstrapProgress_).arg(bootstrapTag_));
  }
}

}  // namespace dalinira::tor
