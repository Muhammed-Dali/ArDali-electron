#pragma once

#include <QList>
#include <QLocalServer>
#include <QObject>
#include <QString>
#include <QUrl>

#include <optional>

namespace dalinira::core {

// One DaliNira process owns a data directory (its Gecko profile cannot be
// opened twice). A later launch for the same directory hands its request to
// that process over a local socket only the user can reach (in
// XDG_RUNTIME_DIR) and exits instead of failing on the locked profile.
class SingleInstance : public QObject {
  Q_OBJECT

 public:
  // What a launch asks for: pages to open (empty = show a window), and an
  // installed web app to open in its own window (--app-id=<id>; empty: none).
  struct Request {
    QList<QUrl> urls;
    QString appId;
  };

  static constexpr int kMaxUrls = 32;
  static constexpr int kMaxUrlLength = 8192;
  static constexpr int kMaxMessageBytes = 64 * 1024;

  explicit SingleInstance(QObject *parent = nullptr);

  // The socket path for `dataDirectory` inside `runtimeDirectory` (empty:
  // XDG_RUNTIME_DIR), or empty when there is no private runtime directory.
  static QString socketPath(const QString &dataDirectory, const QString &runtimeDirectory = QString());

  // The pages a launch may open: http(s) and dalinira URLs from the command
  // line (options and their values skipped), in order, bounded.
  static QList<QUrl> urlsFromArguments(const QStringList &arguments);
  // The first --app-id=<id> of the command line when <id> has an installed
  // app's form (16 lowercase hex digits), else empty.
  static QString appIdFromArguments(const QStringList &arguments);

  static QByteArray encode(const Request &request);
  // Exactly one bounded, well-formed message, or nothing.
  static std::optional<Request> decode(const QByteArray &message);

  // True when a running process accepted `request` within `timeoutMs`.
  static bool forward(const QString &socketPath, const Request &request, int timeoutMs = 3000);

  // Starts receiving requests (a stale socket of an exited process is
  // replaced). False when another process already listens or on error.
  bool listen(const QString &socketPath);
  bool isListening() const { return server_.isListening(); }

 signals:
  void requestReceived(const dalinira::core::SingleInstance::Request &request);

 private:
  void onNewConnection();
  QLocalServer server_;
};

}  // namespace dalinira::core
