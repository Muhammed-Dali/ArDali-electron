#pragma once

#include "tor/tor_ipc_guard.h"
#include "tor/tor_network_jail.h"
#include "tor/tor_session_manager.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>

namespace dalinira::tor {

// Coordinates TorSessionManager (C Tor daemon) + TorNetworkJail (jailed Tor
// Gecko process) with strict fail-closed semantics and full New Identity:
// - Default off: zero Tor processes, zero Tor Gecko processes on init.
// - Never launches Tor Gecko unless TorSessionManager is Connected with a
//   verified 0600 Unix SOCKS5 socket.
// - Immediately tears down the jailed Tor Gecko session fail-closed if Tor
//   crashes, loses its control connection, reports NETWORK_LIVENESS DOWN, or
//   loses its SOCKS5 socket. Never falls back to direct internet.
// - requestNewIdentity() performs a full identity transition (NOT just SIGNAL
//   NEWNYM): stops the old jailed Tor Gecko process, wipes the old ephemeral
//   Tor profile & run directory, issues SIGNAL NEWNYM over SAFECOOKIE control
//   (recording Tor's 10-second rate-limit cooldown), rotates the per-identity
//   epoch/nonce, allocates a fresh 0700 profile & run dir, and relaunches a
//   clean jailed Tor Gecko process without affecting the normal DaliNira profile.
class TorGeckoController : public QObject {
  Q_OBJECT

 public:
  struct NewIdentityResult {
    bool ok = false;
    quint64 previousGeneration = 0;
    quint64 newGeneration = 0;
    qint64 oldGeckoPid = 0;
    qint64 newGeckoPid = 0;
    bool oldProcessTerminated = false;
    bool oldProcessVerifiedGone = false;
    bool oldProfileWiped = false;
    bool signalNewNymSent = false;
    bool torNewNymRateLimited = false;
    QString previousProfileDirectory;
    QString newProfileDirectory;
    QString newRunDirectory;
    QString socksIsolationNonce;
    QString error;
  };

  explicit TorGeckoController(QObject *parent = nullptr);
  ~TorGeckoController() override;

  static constexpr bool enabledByDefault() { return false; }
  static constexpr bool directFallbackAllowed() { return false; }

  TorSessionManager *sessionManager() { return &session_; }
  const TorSessionManager *sessionManager() const { return &session_; }
  TorNetworkJail *networkJail() { return &jail_; }
  const TorNetworkJail *networkJail() const { return &jail_; }

  bool isTorConnected() const { return session_.state() == TorSessionState::Connected; }
  bool isHostedSessionRunning() const;
  bool isJailedProcessRunning() const { return jail_.isRunning() || isHostedSessionRunning(); }
  bool wasFailClosedTripped() const { return failClosedTripped_; }
  QString lastFailClosedReason() const { return lastFailClosedReason_; }

  // Registers an external jailed GeckoSession (started via TorJailedGeckoHost::startSession)
  // so Tor loss, shutdownAll(), and requestNewIdentity() tear it down fail-closed
  // without coupling dalinira-tor-core to dalinira-gecko-adapter.
  void registerHostedSession(QObject *owner,
                             std::function<bool()> isRunning,
                             std::function<qint64()> pid,
                             std::function<void(const QString &reason)> forceStop);
  void clearHostedSession(QObject *owner = nullptr);
  void recordHostedSessionLaunch(const QString &runDirectory, const QString &profileDirectory);

  quint64 identityGeneration() const { return identityGeneration_; }
  QString activeProfileDirectory() const { return activeProfileDir_; }
  QString activeRunDirectory() const { return activeRunDir_; }
  QString activeSocksIsolationNonce() const { return activeSocksIsolationNonce_; }

  // Launches a jailed command/Gecko ONLY when TorSessionManager is Connected
  // and has a verified SOCKS5 Unix socket. Populates config.torSocksSocketPath
  // from sessionManager()->verifiedSocksSocketPath().
  bool launchJailedTarget(const TorNetworkJail::Config &baseConfig,
                          const QString &targetExecutable,
                          const QStringList &targetArguments,
                          QString *error = nullptr);

  bool launchJailedTorGecko(const TorNetworkJail::Config &baseConfig,
                            const TorGeckoProfileConfig &profileConfig,
                            const QString &geckoExecutable,
                            const QStringList &geckoArguments,
                            QString *error = nullptr);

  // Full New Identity transition: terminates old jailed process, wipes old
  // ephemeral profile/run dir (only inside `identityParentDir` and strictly
  // disjoint from `baseConfig.forbiddenNormalDirectories`), issues SIGNAL
  // NEWNYM, rotates epoch/nonce, creates a brand-new 0700 profile/run dir,
  // and (when `relaunchTarget` is true) launches a fresh jailed target/Gecko.
  NewIdentityResult requestNewIdentity(const TorNetworkJail::Config &baseConfig,
                                       const TorGeckoProfileConfig &profileConfig,
                                       const QString &targetExecutable,
                                       const QStringList &targetArguments,
                                       const QString &identityParentDir,
                                       bool isGeckoTarget = true,
                                       bool relaunchTarget = true);

  void shutdownAll();

 signals:
  void torGeckoFailClosed(const QString &reason);
  void newIdentityCompleted(const dalinira::tor::TorGeckoController::NewIdentityResult &result);

 private:
  struct HostedSessionHook {
    QPointer<QObject> owner;
    std::function<bool()> isRunning;
    std::function<qint64()> pid;
    std::function<void(const QString &reason)> forceStop;
  };

  void stopHostedSession(const QString &reason);
  void handleTorLoss(const QString &reason);
  static bool safelyWipeEphemeralDir(const QString &dir,
                                     const QString &allowedParentDir,
                                     const QStringList &forbiddenNormalDirs);

  TorSessionManager session_;
  TorNetworkJail jail_;
  HostedSessionHook hostedSession_;
  bool failClosedTripped_ = false;
  QString lastFailClosedReason_;
  quint64 identityGeneration_ = 0;
  QString activeProfileDir_;
  QString activeRunDir_;
  QString activeSocksIsolationNonce_;
};

}  // namespace dalinira::tor
