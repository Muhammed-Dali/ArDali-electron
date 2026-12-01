#include "core/single_instance.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>

#include <memory>

namespace dalinira::core {

namespace {

constexpr int kConnectionTimeoutMs = 3000;

bool allowedUrl(const QUrl &url) {
  if (!url.isValid() || url.toString().size() > SingleInstance::kMaxUrlLength) return false;
  const QString scheme = url.scheme().toLower();
  if (scheme == QLatin1String("dalinira")) return true;
  return (scheme == QLatin1String("http") || scheme == QLatin1String("https")) && !url.host().isEmpty();
}

bool validAppId(const QString &id) {
  static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{16}$"));
  return pattern.match(id).hasMatch();
}

}  // namespace

SingleInstance::SingleInstance(QObject *parent) : QObject(parent) {
  connect(&server_, &QLocalServer::newConnection, this, &SingleInstance::onNewConnection);
}

QString SingleInstance::socketPath(const QString &dataDirectory, const QString &runtimeDirectory) {
  const QString runtime = runtimeDirectory.isEmpty()
                              ? QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
                              : runtimeDirectory;
  if (runtime.isEmpty() || dataDirectory.isEmpty()) return {};
  const QFileInfo info(dataDirectory);
  const QString key = info.exists() ? info.canonicalFilePath() : info.absoluteFilePath();
  const QByteArray digest = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
  return QDir(runtime).filePath(QStringLiteral("dalinira-") + QString::fromLatin1(digest) + QStringLiteral(".sock"));
}

QList<QUrl> SingleInstance::urlsFromArguments(const QStringList &arguments) {
  QList<QUrl> urls;
  for (int i = 1; i < arguments.size() && urls.size() < kMaxUrls; ++i) {
    const QString argument = arguments.at(i).trimmed();
    if (argument == QLatin1String("--engine") || argument == QLatin1String("--wait-for-pid")) {
      ++i;
      continue;
    }
    if (argument.isEmpty() || argument.startsWith(QLatin1Char('-'))) continue;
    const QUrl candidate = QUrl::fromUserInput(argument);
    if (allowedUrl(candidate)) urls.append(candidate);
  }
  return urls;
}

QString SingleInstance::appIdFromArguments(const QStringList &arguments) {
  for (int i = 1; i < arguments.size(); ++i) {
    const QString &argument = arguments.at(i);
    if (!argument.startsWith(QLatin1String("--app-id="))) continue;
    const QString id = argument.mid(int(qstrlen("--app-id=")));
    return validAppId(id) ? id : QString();
  }
  return {};
}

QByteArray SingleInstance::encode(const Request &request) {
  QJsonArray urls;
  for (const QUrl &url : request.urls) urls.append(url.toString(QUrl::FullyEncoded));
  QJsonObject object{{QStringLiteral("v"), 1}, {QStringLiteral("urls"), urls}};
  if (!request.appId.isEmpty()) object.insert(QStringLiteral("app"), request.appId);
  return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

std::optional<SingleInstance::Request> SingleInstance::decode(const QByteArray &message) {
  if (message.isEmpty() || message.size() > kMaxMessageBytes || !message.endsWith('\n') ||
      message.indexOf('\n') != message.size() - 1)
    return std::nullopt;
  QJsonParseError error{};
  const QJsonDocument document = QJsonDocument::fromJson(message.chopped(1), &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
  const QJsonObject object = document.object();
  // v and urls, and nothing else but an app id.
  const bool hasApp = object.contains(QStringLiteral("app"));
  if (object.size() != (hasApp ? 3 : 2) || object.value(QStringLiteral("v")) != QJsonValue(1) ||
      !object.value(QStringLiteral("urls")).isArray())
    return std::nullopt;
  if (hasApp && (!object.value(QStringLiteral("app")).isString() ||
                 !validAppId(object.value(QStringLiteral("app")).toString())))
    return std::nullopt;
  const QJsonArray urls = object.value(QStringLiteral("urls")).toArray();
  if (urls.size() > kMaxUrls) return std::nullopt;
  Request request;
  if (hasApp) request.appId = object.value(QStringLiteral("app")).toString();
  for (const QJsonValue &value : urls) {
    if (!value.isString() || value.toString().size() > kMaxUrlLength) return std::nullopt;
    const QUrl url(value.toString(), QUrl::StrictMode);
    if (!allowedUrl(url)) return std::nullopt;
    request.urls.append(url);
  }
  return request;
}

bool SingleInstance::forward(const QString &socketPath, const Request &request, int timeoutMs) {
  if (socketPath.isEmpty()) return false;
  QElapsedTimer timer;
  timer.start();
  const auto remaining = [&] { return qMax(1, timeoutMs - static_cast<int>(timer.elapsed())); };
  QLocalSocket socket;
  socket.connectToServer(socketPath);
  if (!socket.waitForConnected(remaining())) return false;
  socket.write(encode(request));
  if (!socket.waitForBytesWritten(remaining())) return false;
  QByteArray reply;
  while (!reply.contains('\n') && reply.size() < 16 && timer.elapsed() < timeoutMs) {
    if (!socket.waitForReadyRead(remaining())) break;
    reply += socket.readAll();
  }
  socket.disconnectFromServer();
  return reply == "ok\n";
}

bool SingleInstance::listen(const QString &socketPath) {
  if (socketPath.isEmpty()) return false;
  // With socket options set, QLocalServer binds elsewhere and renames over
  // the path: it would silently take a running process's socket. So check
  // first that nobody answers there.
  {
    QLocalSocket probe;
    probe.connectToServer(socketPath);
    if (probe.waitForConnected(300)) return false;  // another DaliNira owns this data directory
  }
  // A socket left behind by a process that exited without removing it.
  if (QFileInfo::exists(socketPath)) QLocalServer::removeServer(socketPath);
  server_.setSocketOptions(QLocalServer::UserAccessOption);
  return server_.listen(socketPath);
}

void SingleInstance::onNewConnection() {
  while (QLocalSocket *socket = server_.nextPendingConnection()) {
    socket->setParent(this);
    connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
    QTimer::singleShot(kConnectionTimeoutMs, socket, [socket] { socket->abort(); });
    auto buffer = std::make_shared<QByteArray>();
    connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
      *buffer += socket->readAll();
      if (buffer->size() > kMaxMessageBytes) {
        socket->abort();
        return;
      }
      const int end = buffer->indexOf('\n');
      if (end < 0) return;
      const std::optional<Request> request = decode(buffer->left(end + 1));
      if (end != buffer->size() - 1 || !request) {
        socket->write("error\n");
        socket->flush();
        socket->disconnectFromServer();
        return;
      }
      socket->write("ok\n");
      socket->flush();
      socket->disconnectFromServer();
      emit requestReceived(*request);
    });
  }
}

}  // namespace dalinira::core
