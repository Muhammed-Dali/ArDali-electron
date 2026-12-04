#include "tor/tor_jailed_gecko_host.h"

#include "engine/gecko/gecko_ipc_server.h"
#include "tor/tor_gecko_controller.h"
#include "tor/tor_session_manager.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QPointer>
#include <QThread>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

using dalinira::engine::GeckoHostProcess;
using dalinira::engine::GeckoIpcServer;

TorJailedGeckoHost::TorJailedGeckoHost(JailSettings settings, QObject *parent)
    : GeckoHostProcess(parent), settings_(std::move(settings)) {
  connect(&jail_, &TorNetworkJail::exited, this, [this](int code, QProcess::ExitStatus status) {
    writeLog();
    emit exited(code, status);
  });
}

TorJailedGeckoHost::~TorJailedGeckoHost() {
  if (jail_.isRunning()) stop(0);
}

bool TorJailedGeckoHost::settingsFromController(const TorGeckoController &controller,
                                                const QStringList &forbiddenNormalDirectories,
                                                JailSettings *out, QString *error) {
  if (!controller.isTorConnected()) {
    if (error) *error = QStringLiteral("Tor is not connected: no Tor Gecko session");
    return false;
  }
  const QString socks = controller.sessionManager()->verifiedSocksSocketPath();
  if (socks.isEmpty()) {
    if (error) *error = QStringLiteral("Tor has no verified SOCKS5 socket: no Tor Gecko session");
    return false;
  }
  JailSettings settings;
  settings.torSocksSocketPath = socks;
  settings.forbiddenNormalDirectories = forbiddenNormalDirectories;
  *out = settings;
  return true;
}

bool TorJailedGeckoHost::startSession(TorGeckoController &controller,
                                      dalinira::engine::GeckoSession &session,
                                      const dalinira::engine::GeckoSession::Config &baseConfig,
                                      const SessionOptions &options,
                                      QString *error,
                                      TorJailedGeckoHost **hostOut) {
  if (hostOut) *hostOut = nullptr;
  if (controller.isJailedProcessRunning()) {
    if (error) *error = QStringLiteral("a jailed Tor Gecko host is already running");
    return false;
  }
  JailSettings settings;
  if (!settingsFromController(controller, options.forbiddenNormalDirectories, &settings, error)) {
    return false;
  }
  settings.profile = options.profile;
  if (!options.bwrapBinaryPath.isEmpty()) settings.bwrapBinaryPath = options.bwrapBinaryPath;
  settings.isolationProbe = options.isolationProbe;

  QPointer<TorJailedGeckoHost> liveHost;
  dalinira::engine::GeckoSession::Config cfg = baseConfig;
  cfg.loginCapture = false;
  cfg.hostFactory = [settings, &liveHost](QObject *parent) -> GeckoHostProcess * {
    auto *host = new TorJailedGeckoHost(settings, parent);
    liveHost = host;
    return host;
  };
  if (!session.start(cfg, error)) {
    return false;
  }
  if (hostOut) *hostOut = liveHost.data();
  controller.recordHostedSessionLaunch(session.runDirectory(), liveHost ? liveHost->profileDirectory() : QString());

  QPointer<dalinira::engine::GeckoSession> sessionPtr(&session);
  QPointer<TorJailedGeckoHost> hostPtr = liveHost;
  QPointer<TorGeckoController> controllerPtr(&controller);
  controller.registerHostedSession(
      &session,
      [sessionPtr, hostPtr]() {
        return (hostPtr && hostPtr->isRunning()) || (sessionPtr && sessionPtr->hostIsRunning());
      },
      [sessionPtr, hostPtr]() -> qint64 {
        if (hostPtr && hostPtr->pid() > 0) return hostPtr->pid();
        return sessionPtr ? sessionPtr->hostPid() : 0;
      },
      [sessionPtr](const QString &reason) {
        if (sessionPtr &&
            (sessionPtr->hostIsRunning() || sessionPtr->state() != dalinira::engine::GeckoSession::State::Stopped)) {
          sessionPtr->forceStopHost(reason, 0);
        }
      });
  const quint64 generation = session.generation();
  QObject::connect(&session, &dalinira::engine::GeckoSession::hostExited, &controller,
                   [controllerPtr, sessionPtr, generation](int, QProcess::ExitStatus) {
                     if (controllerPtr && sessionPtr && sessionPtr->generation() == generation) {
                       controllerPtr->clearHostedSession(sessionPtr.data());
                     }
                   },
                   Qt::SingleShotConnection);
  return true;
}

bool TorJailedGeckoHost::jailConfigFor(const Config &config, const JailSettings &settings,
                                       TorNetworkJail::Config *jailOut, TorGeckoProfileConfig *profileOut,
                                       QString *profileDirectoryOut, QString *error) {
  auto refuse = [error](const QString &why) {
    if (error) *error = why;
    return false;
  };
  if (!config.runtime.isValid()) return refuse(QStringLiteral("no validated Gecko runtime"));
  const bool softwareWayland = config.display == Display::SoftwareWaylandPrototype;
  if (config.display != Display::Headless && !softwareWayland)
    return refuse(QStringLiteral("the jailed Tor Gecko host supports only headless or private software Wayland display"));
  if (softwareWayland && (config.privateWaylandDisplay.isEmpty() || QDir::isRelativePath(config.privateWaylandDisplay)))
    return refuse(QStringLiteral("the jailed Tor Gecko host needs an absolute private Wayland socket"));
  if (config.testInput || !config.testExtensionXpi.isEmpty())
    return refuse(QStringLiteral("the jailed Tor Gecko host takes no test input or test extension"));
  if (config.runDirectory.isEmpty() || QDir::isRelativePath(config.runDirectory))
    return refuse(QStringLiteral("the jailed Tor Gecko host needs an absolute run directory"));
  if (settings.torSocksSocketPath.isEmpty() || QDir::isRelativePath(settings.torSocksSocketPath))
    return refuse(QStringLiteral("the jailed Tor Gecko host needs a verified Tor SOCKS5 socket"));
  // GeckoIpcServer keeps the socket and the token in one private directory:
  // that directory, and nothing else, is bound at /run/dng-ipc.
  const QFileInfo socket(config.socketPath);
  const QFileInfo token(config.tokenFile);
  if (config.socketPath.isEmpty() || config.tokenFile.isEmpty() || socket.isRelative() || token.isRelative() ||
      socket.absolutePath() != token.absolutePath())
    return refuse(QStringLiteral("the IPC socket and token must share one private directory"));

  TorNetworkJail::Config jail;
  jail.bwrapBinaryPath = settings.bwrapBinaryPath;
  jail.torSocksSocketPath = settings.torSocksSocketPath;
  jail.torRunDirectory = QDir::cleanPath(config.runDirectory);
  const QString profile = config.profileDirectory.isEmpty()
                              ? jail.torRunDirectory + QStringLiteral("/tor-profile")
                              : QDir::cleanPath(config.profileDirectory);
  if (!areDisjointDirectories(profile, jail.torRunDirectory) &&
      !profile.startsWith(jail.torRunDirectory + QLatin1Char('/'))) {
    return refuse(QStringLiteral("Tor profile directory must be disjoint from or inside the run directory"));
  }
  jail.torProfileDirectory = profile;
  jail.forbiddenNormalDirectories = settings.forbiddenNormalDirectories;
  jail.geckoIpcDirectory = socket.absolutePath();
  for (const QString &forbidden : settings.forbiddenNormalDirectories) {
    if (forbidden.isEmpty()) continue;
    if (!areDisjointDirectories(jail.torRunDirectory, forbidden) ||
        !areDisjointDirectories(jail.geckoIpcDirectory, forbidden) ||
        (softwareWayland && !areDisjointDirectories(QFileInfo(config.privateWaylandDisplay).absolutePath(), forbidden))) {
      return refuse(QStringLiteral("Tor jail directories overlap normal DaliNira directory: %1").arg(forbidden));
    }
  }
  jail.geckoIpcSocketName = socket.fileName();
  jail.geckoIpcTokenFileName = token.fileName();
  jail.geckoRuntimeDirectory = config.runtime.greDirectory;
  jail.geckoHostAppDirectory = config.runtime.hostApplicationDirectory;
  jail.standardFontsRoot = config.standardFontsRoot;
  if (softwareWayland) {
    jail.displayMode = TorNetworkJail::DisplayMode::NativeWayland;
    jail.waylandSocketPath = config.privateWaylandDisplay;
  } else {
    jail.displayMode = TorNetworkJail::DisplayMode::Headless;
  }
  jail.enableGpu = false;
  jail.isolationProbe = settings.isolationProbe;

  TorGeckoProfileConfig profileConfig = settings.profile;
  profileConfig.profileDirectory = profile;
  profileConfig.forbiddenNormalDirectories = settings.forbiddenNormalDirectories;
  // The gecko-host directory is bound at its own path inside the jail.
  profileConfig.updatePolicyFile = config.runtime.updatePolicyFile;
  // startTorGecko fills in the jailed SOCKS path; validate with it already set.
  TorGeckoProfileConfig probe = profileConfig;
  probe.jailedSocksSocketPath = QString::fromLatin1(TorNetworkJail::kJailedSocksMountDir) + QLatin1Char('/') +
                                QFileInfo(settings.torSocksSocketPath).fileName();
  if (!validateTorGeckoProfileConfig(probe, error)) return false;

  if (jailOut) *jailOut = jail;
  if (profileOut) *profileOut = profileConfig;
  if (profileDirectoryOut) *profileDirectoryOut = profile;
  return true;
}

bool TorJailedGeckoHost::start(const Config &config, QString *error) {
  QString ignored;
  QString *why = error ? error : &ignored;
  if (jail_.isRunning()) {
    *why = QStringLiteral("the jailed Tor Gecko host is already running");
    return false;
  }
  TorNetworkJail::Config jail;
  TorGeckoProfileConfig profile;
  QString profileDirectory;
  if (!jailConfigFor(config, settings_, &jail, &profile, &profileDirectory, why)) return false;
  executable_ = config.runtime.executable;
  logFile_ = config.logFile.isEmpty() ? config.runDirectory + QStringLiteral("/host-output.log") : config.logFile;
  signalled_ = false;
  jailPid_ = 0;
  if (!jail_.startTorGecko(jail, profile, config.runtime.executable, argumentsFor(config, profileDirectory), why))
    return false;
  jailPid_ = jail_.pid();
  setProfileDirectory(profileDirectory);
  return true;
}

QList<GeckoHostProcess::ProcessId> TorJailedGeckoHost::descendants() const {
  return jail_.isRunning() && jailPid_ > 0 ? descendantsOf(jailPid_) : QList<ProcessId>{};
}

void TorJailedGeckoHost::admitPeer(GeckoIpcServer &ipc) const {
  ipc.setExpectedPeerDescendant(jailPid_, executable_, kPeerMaxDepth);
}

QJsonObject TorJailedGeckoHost::stop(int graceMs) {
  const QList<ProcessId> tree = descendants();
  QJsonArray treePids;
  for (const ProcessId &id : tree) treePids.append(id.pid);
  QString how = QStringLiteral("already-exited");
  if (jail_.isRunning()) {
    how = QStringLiteral("graceful");
    if (graceMs <= 0 || !jail_.waitForFinished(graceMs)) {
      // SIGTERM to the launcher, then SIGKILL; the jailed Gecko dies with it
      // (--die-with-parent). Urgent fail-closed stops (graceMs <= 0) escalate
      // promptly instead of waiting 5 s.
      how = QStringLiteral("sigterm");
      signalled_ = true;
      jail_.stop(graceMs > 0 ? 5000 : 500);
      if (jail_.isRunning()) how = QStringLiteral("sigkill-failed");
    }
  }
  const qint64 sweepWaitMs = graceMs > 0 ? 10000 : 1500;
  QElapsedTimer timer;
  timer.start();
  QList<ProcessId> leftovers;
  do {
    leftovers.clear();
    for (const ProcessId &id : tree)
      if (isSameProcess(id)) leftovers.append(id);
    if (leftovers.isEmpty()) break;
    QThread::msleep(50);
  } while (timer.elapsed() < sweepWaitMs);
  QJsonArray killed;
  for (const ProcessId &id : std::as_const(leftovers)) {
    if (isSameProcess(id)) {
      ::kill(static_cast<pid_t>(id.pid), SIGKILL);
      killed.append(id.pid);
    }
  }
  if (!killed.isEmpty()) {
    QElapsedTimer killWait;
    killWait.start();
    while (killWait.elapsed() < 2000) {
      bool anyAlive = false;
      for (const ProcessId &id : std::as_const(leftovers)) {
        if (isSameProcess(id)) {
          anyAlive = true;
          break;
        }
      }
      if (!anyAlive) break;
      QThread::msleep(25);
    }
  }
  return {{"hostPid", jailPid_}, {"how", how}, {"jailed", true}, {"descendantsAtStop", treePids},
          {"leftoversKilled", killed}};
}

void TorJailedGeckoHost::writeLog() {
  if (logFile_.isEmpty()) return;
  const QByteArray out = jail_.readAllOutput();
  const QByteArray path = QFile::encodeName(logFile_);
  const int fd = ::open(path.constData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return;
  qsizetype written = 0;
  while (written < out.size()) {
    const ssize_t n = ::write(fd, out.constData() + written, static_cast<size_t>(out.size() - written));
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    written += n;
  }
  ::fchmod(fd, 0600);
  ::close(fd);
}

}  // namespace dalinira::tor
