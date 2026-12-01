#pragma once

#include "tor/tor_control_client.h"
#include "tor/tor_process.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>

namespace dalinira::tor {

enum class TorSessionState {
  Disabled,
  Starting,
  Bootstrapping,
  Connected,
  Disconnecting,
  Failed,
};

QString torSessionStateName(TorSessionState state);

// Probes whether the host kernel permits unprivileged user+net namespaces
// required for Tor network isolation (Decision D2: fail-closed if unavailable).
bool probeLinuxNetworkIsolation(QString *reason = nullptr);

// Fail-closed Tor lifecycle state machine.
// - Default state is Disabled (zero processes, sockets, or timers on startup).
// - Never reports Connected without verified process, SO_PEERCRED + cookie auth,
//   bootstrap 100% ("done"), active network (!disableNetwork), and verified SOCKS socket.
// - Never falls back to direct internet on process crash, control disconnect, or error.
class TorSessionManager : public QObject {
  Q_OBJECT

 public:
  struct Config {
    TorProcess::Config processConfig;
    int controlReadyTimeoutMs = 15000;
    int bootstrapTimeoutMs = 90000;
    // Optional override for contained unit tests; defaults to probeLinuxNetworkIsolation.
    std::function<bool(QString *reason)> isolationProbe;
  };

  explicit TorSessionManager(QObject *parent = nullptr);
  ~TorSessionManager() override;

  // Architectural invariant: Tor is disabled by default and never falls back to DIRECT.
  static constexpr bool enabledByDefault() { return false; }
  static constexpr bool directFallbackAllowed() { return false; }

  TorSessionState state() const { return state_; }
  int bootstrapProgress() const { return bootstrapProgress_; }
  QString bootstrapTag() const { return bootstrapTag_; }
  QString bootstrapSummary() const { return bootstrapSummary_; }
  QString lastError() const { return lastError_; }
  QString torVersion() const { return torVersion_; }
  bool networkLivenessUp() const { return networkLivenessUp_; }
  qint64 torPid() const { return process_.pid(); }

  // Returns the verified Unix SOCKS socket path ONLY when state() == Connected;
  // empty string in every other state (fail-closed).
  QString verifiedSocksSocketPath() const;

  bool enable(const Config &config, QString *error = nullptr);
  void disable();

  // Issues SIGNAL NEWNYM over the authenticated Tor control connection.
  // NOTE: SIGNAL NEWNYM alone is NOT a full New Identity (it does not clear
  // Gecko state, open sockets, or TLS/HTTP caches); callers MUST use
  // TorGeckoController::requestNewIdentity() to terminate Gecko, wipe its
  // ephemeral profile, rotate SOCKS isolation state, and relaunch.
  // Sets *rateLimitedOut=true if called within Tor's 10-second NEWNYM cooldown.
  bool requestNewNym(bool *rateLimitedOut = nullptr, QString *error = nullptr);

 signals:
  void stateChanged(TorSessionState newState, TorSessionState previousState);
  void bootstrapProgressChanged(int percent, const QString &tag, const QString &summary);
  void failClosedTriggered(const QString &reason);
  void errorOccurred(const QString &reason);

 private:
  void setState(TorSessionState next);
  void failClosed(const QString &reason);
  void pollControlSocketReady();
  void onControlAuthenticated();
  void onControlAuthFailed(const QString &reason);
  void onBootstrapStatus(int progress, const QString &tag, const QString &summary);
  void onNetworkLivenessChanged(bool up);
  void onControlDisconnected(const QString &reason);
  void onControlProtocolError(const QString &reason);
  void onProcessExited(int exitCode, QProcess::ExitStatus status, bool expected);
  void onBootstrapTimeout();
  bool verifySocksSocketPresent(QString *error) const;

  TorProcess process_;
  TorControlClient control_;
  QTimer readyPollTimer_;
  QTimer controlReadyDeadlineTimer_;
  QTimer bootstrapDeadlineTimer_;
  QTimer socksHealthTimer_;

  Config config_;
  TorSessionState state_ = TorSessionState::Disabled;
  int bootstrapProgress_ = 0;
  QString bootstrapTag_;
  QString bootstrapSummary_;
  QString lastError_;
  QString torVersion_;
  QString verifiedSocksSocket_;
  bool networkLivenessUp_ = false;
  bool controlConnectIssued_ = false;
  qint64 lastNewNymEpochMs_ = 0;
};

}  // namespace dalinira::tor
