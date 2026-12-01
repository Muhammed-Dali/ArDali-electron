#pragma once

#include <QByteArray>
#include <QLocalSocket>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

namespace dalinira::tor {

// Strict Tor ControlPort client over a private Unix domain socket.
// Enforces private 0700 parent directory, 0600/owner-only socket & cookie files,
// SO_PEERCRED UID/PID ownership verification, SAFECOOKIE (HMAC-SHA256) or COOKIE
// authentication (refusing NULL auth), and bounded response parsing.
class TorControlClient : public QObject {
  Q_OBJECT

 public:
  struct ConnectConfig {
    QString controlSocketPath;
    QString cookieAuthFile;
    // When > 0, SO_PEERCRED PID must match exactly (fail-closed otherwise).
    qint64 expectedPeerPid = 0;
    int authTimeoutMs = 10000;
  };

  struct Reply {
    int code = 0;
    QStringList lines;
    bool ok() const { return code >= 200 && code < 300; }
  };

  static constexpr int kMaxLineBytes = 16 * 1024;
  static constexpr int kMaxReplyBytes = 256 * 1024;
  static constexpr int kCookieSizeBytes = 32;

  explicit TorControlClient(QObject *parent = nullptr);
  ~TorControlClient() override;

  bool connectAndAuthenticate(const ConnectConfig &config, QString *error = nullptr);
  void disconnectFromControl();

  bool isConnected() const;
  bool isAuthenticated() const { return authenticated_; }
  qint64 verifiedPeerPid() const { return verifiedPeerPid_; }

  // Safe command helpers (require authenticated state; reject CRLF/NUL injection).
  bool sendCommand(const QString &command, std::function<void(const Reply &)> callback = nullptr, QString *error = nullptr);
  bool subscribeDefaultEvents(QString *error = nullptr);
  bool queryBootstrapPhase(QString *error = nullptr);
  bool queryVersion(QString *error = nullptr);
  bool sendShutdown(QString *error = nullptr);
  bool sendNewNym(QString *error = nullptr);

  // Exposed for unit testing of SAFECOOKIE HMAC-SHA256 calculations (control-spec §3.24).
  static QByteArray computeSafeCookieServerHash(const QByteArray &cookie,
                                                const QByteArray &clientNonce,
                                                const QByteArray &serverNonce);
  static QByteArray computeSafeCookieClientHash(const QByteArray &cookie,
                                                const QByteArray &clientNonce,
                                                const QByteArray &serverNonce);

 signals:
  void authenticated();
  void authenticationFailed(const QString &reason);
  void bootstrapStatusReceived(int progress, const QString &tag, const QString &summary);
  void networkLivenessChanged(bool up);
  void torVersionReceived(const QString &version);
  void protocolError(const QString &reason);
  void disconnected(const QString &reason);

 private:
  struct PendingCommand {
    QString commandName;
    std::function<void(const Reply &)> callback;
  };

  void onSocketConnected();
  void onSocketReadyRead();
  void onSocketDisconnected();
  void onSocketError(QLocalSocket::LocalSocketError err);
  void onAuthTimeout();

  bool verifyPeerCredentials(QString *error);
  bool readCookieFile(const QString &cookiePath, QByteArray *cookieOut, QString *error) const;
  void beginProtocolInfo();
  void handleProtocolInfoReply(const Reply &reply);
  void handleAuthChallengeReply(const Reply &reply);
  void handleAuthenticateReply(const Reply &reply);

  bool writeRawCommand(const QString &line, std::function<void(const Reply &)> callback, QString *error = nullptr);
  void processLine(const QByteArray &line);
  void dispatchCompletedReply(bool isAsync, int code, const QStringList &lines);
  void parseAsyncEvent(const QStringList &lines);
  void parseBootstrapLine(const QString &text);
  void failAndAbort(const QString &reason, bool isAuthFailure);
  void wipeSecrets();

  QLocalSocket socket_;
  QTimer authTimer_;
  ConnectConfig config_;
  QByteArray readBuffer_;

  bool connecting_ = false;
  bool authenticated_ = false;
  bool closingExplicitly_ = false;
  qint64 verifiedPeerPid_ = 0;

  QByteArray authCookie_;
  QByteArray clientNonce_;

  // Multi-line reply accumulation state
  bool inDataBlock_ = false;
  int currentCode_ = 0;
  bool currentIsAsync_ = false;
  QStringList currentLines_;
  qsizetype currentReplyBytes_ = 0;
  QQueue<PendingCommand> pending_;
};

}  // namespace dalinira::tor
