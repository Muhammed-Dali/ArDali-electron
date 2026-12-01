#include "tor/tor_control_client.h"
#include "tor/torrc_writer.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

constexpr char kServerHmacKey[] = "Tor safe cookie authentication server-to-controller hash";
constexpr char kClientHmacKey[] = "Tor safe cookie authentication controller-to-server hash";

void secureWipe(QByteArray &buf) {
  if (!buf.isEmpty()) {
    volatile char *p = buf.data();
    for (qsizetype i = 0; i < buf.size(); ++i) p[i] = 0;
  }
  buf.clear();
}

bool constantTimeEqual(const QByteArray &a, const QByteArray &b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (qsizetype i = 0; i < a.size(); ++i) {
    diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
  }
  return diff == 0;
}

bool checkPrivateSocketAndParent(const QString &socketPath, QString *error) {
  const QString parentDir = QFileInfo(socketPath).absolutePath();
  struct stat pst {};
  if (::lstat(QFile::encodeName(parentDir).constData(), &pst) != 0 || !S_ISDIR(pst.st_mode) ||
      pst.st_uid != ::getuid() || (pst.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("control socket parent must be an operator-owned 0700 directory");
    return false;
  }
  struct stat sst {};
  if (::lstat(QFile::encodeName(socketPath).constData(), &sst) != 0 || !S_ISSOCK(sst.st_mode) ||
      sst.st_uid != ::getuid() || (sst.st_mode & 0077) != 0) {
    if (error) *error = QStringLiteral("control socket must be an operator-owned 0600 Unix socket");
    return false;
  }
  return true;
}

QString extractQuotedOrToken(const QString &text, const QString &key) {
  const QString prefix = key + QLatin1Char('=');
  const qsizetype idx = text.indexOf(prefix);
  if (idx < 0) return {};
  qsizetype pos = idx + prefix.size();
  if (pos >= text.size()) return {};
  if (text[pos] == QLatin1Char('"')) {
    ++pos;
    QString out;
    while (pos < text.size()) {
      const QChar c = text[pos++];
      if (c == QLatin1Char('\\') && pos < text.size()) {
        out.append(text[pos++]);
      } else if (c == QLatin1Char('"')) {
        break;
      } else {
        out.append(c);
      }
    }
    return out;
  }
  qsizetype end = pos;
  while (end < text.size() && !text[end].isSpace()) ++end;
  return text.mid(pos, end - pos);
}

}  // namespace

TorControlClient::TorControlClient(QObject *parent) : QObject(parent) {
  authTimer_.setSingleShot(true);
  connect(&socket_, &QLocalSocket::connected, this, &TorControlClient::onSocketConnected);
  connect(&socket_, &QLocalSocket::readyRead, this, &TorControlClient::onSocketReadyRead);
  connect(&socket_, &QLocalSocket::disconnected, this, &TorControlClient::onSocketDisconnected);
  connect(&socket_, &QLocalSocket::errorOccurred, this, &TorControlClient::onSocketError);
  connect(&authTimer_, &QTimer::timeout, this, &TorControlClient::onAuthTimeout);
}

TorControlClient::~TorControlClient() {
  disconnectFromControl();
}

QByteArray TorControlClient::computeSafeCookieServerHash(const QByteArray &cookie,
                                                         const QByteArray &clientNonce,
                                                         const QByteArray &serverNonce) {
  return QMessageAuthenticationCode::hash(cookie + clientNonce + serverNonce,
                                          QByteArray(kServerHmacKey),
                                          QCryptographicHash::Sha256);
}

QByteArray TorControlClient::computeSafeCookieClientHash(const QByteArray &cookie,
                                                         const QByteArray &clientNonce,
                                                         const QByteArray &serverNonce) {
  return QMessageAuthenticationCode::hash(cookie + clientNonce + serverNonce,
                                          QByteArray(kClientHmacKey),
                                          QCryptographicHash::Sha256);
}

bool TorControlClient::isConnected() const {
  return socket_.state() == QLocalSocket::ConnectedState;
}

bool TorControlClient::connectAndAuthenticate(const ConnectConfig &config, QString *error) {
  if (connecting_ || isConnected()) {
    if (error) *error = QStringLiteral("control client is already active");
    return false;
  }
  if (!isSafeUnixSocketPath(config.controlSocketPath, error)) return false;
  if (!isSafeTorPath(config.cookieAuthFile, error)) return false;
  if (!checkPrivateSocketAndParent(config.controlSocketPath, error)) return false;
  if (config.authTimeoutMs <= 0) {
    if (error) *error = QStringLiteral("authTimeoutMs must be positive");
    return false;
  }

  // Validate cookie file presence & permissions before opening socket.
  QByteArray cookieCheck;
  if (!readCookieFile(config.cookieAuthFile, &cookieCheck, error)) return false;
  secureWipe(cookieCheck);

  config_ = config;
  authenticated_ = false;
  connecting_ = true;
  closingExplicitly_ = false;
  verifiedPeerPid_ = 0;
  readBuffer_.clear();
  pending_.clear();
  inDataBlock_ = false;
  currentCode_ = 0;
  currentIsAsync_ = false;
  currentLines_.clear();
  currentReplyBytes_ = 0;

  authTimer_.start(config_.authTimeoutMs);
  socket_.connectToServer(config_.controlSocketPath, QIODevice::ReadWrite);
  return true;
}

void TorControlClient::disconnectFromControl() {
  closingExplicitly_ = true;
  authTimer_.stop();
  connecting_ = false;
  authenticated_ = false;
  verifiedPeerPid_ = 0;
  pending_.clear();
  readBuffer_.clear();
  currentLines_.clear();
  inDataBlock_ = false;
  currentCode_ = 0;
  currentReplyBytes_ = 0;
  wipeSecrets();
  if (socket_.state() != QLocalSocket::UnconnectedState) {
    socket_.abort();
  }
}

bool TorControlClient::verifyPeerCredentials(QString *error) {
  const qintptr fd = socket_.socketDescriptor();
  if (fd < 0) {
    if (error) *error = QStringLiteral("control socket descriptor unavailable");
    return false;
  }
  struct ucred cred {};
  socklen_t len = sizeof(cred);
  if (::getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 || len != sizeof(cred)) {
    if (error) *error = QStringLiteral("SO_PEERCRED verification failed");
    return false;
  }
  if (cred.uid != ::getuid()) {
    if (error) {
      *error = QStringLiteral("control socket peer UID mismatch (got %1, expected %2)")
                   .arg(cred.uid)
                   .arg(::getuid());
    }
    return false;
  }
  if (cred.pid <= 0) {
    if (error) *error = QStringLiteral("control socket peer PID unavailable");
    return false;
  }
  if (config_.expectedPeerPid > 0 && static_cast<qint64>(cred.pid) != config_.expectedPeerPid) {
    if (error) {
      *error = QStringLiteral("control socket peer PID mismatch (got %1, expected %2)")
                   .arg(cred.pid)
                   .arg(config_.expectedPeerPid);
    }
    return false;
  }
  verifiedPeerPid_ = static_cast<qint64>(cred.pid);
  return true;
}

bool TorControlClient::readCookieFile(const QString &cookiePath, QByteArray *cookieOut, QString *error) const {
  if (cookiePath.isEmpty()) {
    if (error) *error = QStringLiteral("cookie path is empty");
    return false;
  }
  const QString pdir = QFileInfo(cookiePath).absolutePath();
  struct stat pst {};
  if (::lstat(QFile::encodeName(pdir).constData(), &pst) != 0 || !S_ISDIR(pst.st_mode) ||
      pst.st_uid != ::getuid() || (pst.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("cookie parent directory must be operator-owned 0700");
    return false;
  }
  const int fd = ::open(QFile::encodeName(cookiePath).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    if (error) *error = QStringLiteral("cannot open control cookie file: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
    return false;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 0077) != 0 || st.st_nlink != 1 || st.st_size != kCookieSizeBytes) {
    ::close(fd);
    if (error) *error = QStringLiteral("control cookie must be an operator-owned, 0600/0400, single-link, 32-byte regular file");
    return false;
  }
  QByteArray buf(kCookieSizeBytes + 1, '\0');
  const ssize_t n = ::read(fd, buf.data(), static_cast<size_t>(buf.size()));
  ::close(fd);
  if (n != kCookieSizeBytes) {
    secureWipe(buf);
    if (error) *error = QStringLiteral("control cookie read length mismatch (expected 32 bytes)");
    return false;
  }
  buf.truncate(kCookieSizeBytes);
  *cookieOut = buf;
  return true;
}

void TorControlClient::onSocketConnected() {
  QString err;
  if (!verifyPeerCredentials(&err)) {
    failAndAbort(err, true);
    return;
  }
  if (!readCookieFile(config_.cookieAuthFile, &authCookie_, &err)) {
    failAndAbort(err, true);
    return;
  }
  beginProtocolInfo();
}

void TorControlClient::beginProtocolInfo() {
  QString err;
  if (!writeRawCommand(QStringLiteral("PROTOCOLINFO 1"),
                       [this](const Reply &reply) { handleProtocolInfoReply(reply); }, &err)) {
    failAndAbort(err, true);
  }
}

void TorControlClient::handleProtocolInfoReply(const Reply &reply) {
  if (!reply.ok()) {
    failAndAbort(QStringLiteral("PROTOCOLINFO failed with code %1").arg(reply.code), true);
    return;
  }
  QString methods;
  for (const QString &line : reply.lines) {
    if (line.startsWith(QLatin1String("AUTH "))) {
      methods = extractQuotedOrToken(line, QStringLiteral("METHODS"));
      break;
    }
  }
  const QStringList methodList = methods.split(QLatin1Char(','), Qt::SkipEmptyParts);
  const bool hasSafeCookie = methodList.contains(QLatin1String("SAFECOOKIE"));
  const bool hasCookie = methodList.contains(QLatin1String("COOKIE"));
  if (!hasSafeCookie && !hasCookie) {
    failAndAbort(QStringLiteral("control port does not advertise SAFECOOKIE or COOKIE authentication"), true);
    return;
  }

  QString err;
  if (hasSafeCookie) {
    clientNonce_.resize(kCookieSizeBytes);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(clientNonce_.data()),
                                          kCookieSizeBytes / static_cast<int>(sizeof(quint32)));
    const QString cmd = QStringLiteral("AUTHCHALLENGE SAFECOOKIE ") + QString::fromLatin1(clientNonce_.toHex().toUpper());
    if (!writeRawCommand(cmd, [this](const Reply &r) { handleAuthChallengeReply(r); }, &err)) {
      failAndAbort(err, true);
    }
  } else {
    const QString cmd = QStringLiteral("AUTHENTICATE ") + QString::fromLatin1(authCookie_.toHex().toUpper());
    if (!writeRawCommand(cmd, [this](const Reply &r) { handleAuthenticateReply(r); }, &err)) {
      failAndAbort(err, true);
    }
  }
}

void TorControlClient::handleAuthChallengeReply(const Reply &reply) {
  if (!reply.ok() || reply.lines.isEmpty()) {
    failAndAbort(QStringLiteral("AUTHCHALLENGE SAFECOOKIE rejected (code %1)").arg(reply.code), true);
    return;
  }
  const QString line = reply.lines.first();
  if (!line.startsWith(QLatin1String("AUTHCHALLENGE "))) {
    failAndAbort(QStringLiteral("malformed AUTHCHALLENGE reply"), true);
    return;
  }
  const QString serverHashHex = extractQuotedOrToken(line, QStringLiteral("SERVERHASH"));
  const QString serverNonceHex = extractQuotedOrToken(line, QStringLiteral("SERVERNONCE"));
  static const QRegularExpression kHex64(QStringLiteral(R"(\A[0-9A-Fa-f]{64}\z)"));
  if (!kHex64.match(serverHashHex).hasMatch() || !kHex64.match(serverNonceHex).hasMatch()) {
    failAndAbort(QStringLiteral("invalid SAFECOOKIE SERVERHASH or SERVERNONCE format"), true);
    return;
  }
  const QByteArray serverHash = QByteArray::fromHex(serverHashHex.toLatin1());
  const QByteArray serverNonce = QByteArray::fromHex(serverNonceHex.toLatin1());
  const QByteArray expectedServerHash = computeSafeCookieServerHash(authCookie_, clientNonce_, serverNonce);
  if (!constantTimeEqual(serverHash, expectedServerHash)) {
    failAndAbort(QStringLiteral("SAFECOOKIE SERVERHASH verification failed (possible spoofing)"), true);
    return;
  }
  const QByteArray clientHash = computeSafeCookieClientHash(authCookie_, clientNonce_, serverNonce);
  const QString cmd = QStringLiteral("AUTHENTICATE ") + QString::fromLatin1(clientHash.toHex().toUpper());
  QString err;
  if (!writeRawCommand(cmd, [this](const Reply &r) { handleAuthenticateReply(r); }, &err)) {
    failAndAbort(err, true);
  }
}

void TorControlClient::handleAuthenticateReply(const Reply &reply) {
  wipeSecrets();
  authTimer_.stop();
  connecting_ = false;
  if (!reply.ok()) {
    failAndAbort(QStringLiteral("AUTHENTICATE rejected (code %1)").arg(reply.code), true);
    return;
  }
  authenticated_ = true;
  emit authenticated();
}

bool TorControlClient::writeRawCommand(const QString &line, std::function<void(const Reply &)> callback, QString *error) {
  if (!isConnected()) {
    if (error) *error = QStringLiteral("control socket is not connected");
    return false;
  }
  for (const QChar ch : line) {
    const ushort u = ch.unicode();
    if (u < 0x20 || u == 0x7f) {
      if (error) *error = QStringLiteral("control command contains forbidden control/newline character");
      return false;
    }
  }
  if (line.isEmpty() || line.size() > kMaxLineBytes - 2) {
    if (error) *error = QStringLiteral("control command empty or exceeds line bound");
    return false;
  }
  const QByteArray wire = line.toUtf8() + "\r\n";
  pending_.enqueue({line.section(QLatin1Char(' '), 0, 0), std::move(callback)});
  const qint64 written = socket_.write(wire);
  if (written != wire.size()) {
    pending_.removeLast();
    if (error) *error = QStringLiteral("failed to write control command to socket");
    return false;
  }
  return true;
}

bool TorControlClient::sendCommand(const QString &command, std::function<void(const Reply &)> callback, QString *error) {
  if (!authenticated_) {
    if (error) *error = QStringLiteral("control client is not authenticated");
    return false;
  }
  return writeRawCommand(command, std::move(callback), error);
}

bool TorControlClient::subscribeDefaultEvents(QString *error) {
  return sendCommand(QStringLiteral("SETEVENTS STATUS_CLIENT NETWORK_LIVENESS"),
                     [this](const Reply &r) {
                       if (!r.ok()) failAndAbort(QStringLiteral("SETEVENTS rejected (code %1)").arg(r.code), false);
                     },
                     error);
}

bool TorControlClient::queryBootstrapPhase(QString *error) {
  return sendCommand(QStringLiteral("GETINFO status/bootstrap-phase"),
                     [this](const Reply &r) {
                       if (!r.ok()) return;
                       for (const QString &line : r.lines) {
                         if (line.startsWith(QLatin1String("status/bootstrap-phase="))) {
                           parseBootstrapLine(line.mid(23));
                         }
                       }
                     },
                     error);
}

bool TorControlClient::queryVersion(QString *error) {
  return sendCommand(QStringLiteral("GETINFO version"),
                     [this](const Reply &r) {
                       if (!r.ok()) return;
                       for (const QString &line : r.lines) {
                         if (line.startsWith(QLatin1String("version="))) {
                           emit torVersionReceived(line.mid(8).trimmed());
                         }
                       }
                     },
                     error);
}

bool TorControlClient::sendShutdown(QString *error) {
  if (!sendCommand(QStringLiteral("SIGNAL SHUTDOWN"), nullptr, error)) return false;
  socket_.flush();
  socket_.waitForBytesWritten(300);
  return true;
}

bool TorControlClient::sendNewNym(QString *error) {
  return sendCommand(QStringLiteral("SIGNAL NEWNYM"), nullptr, error);
}

void TorControlClient::onSocketReadyRead() {
  readBuffer_.append(socket_.readAll());
  if (readBuffer_.size() > kMaxReplyBytes) {
    failAndAbort(QStringLiteral("control socket buffer exceeded maximum reply bound"), !authenticated_);
    return;
  }
  while (true) {
    const qsizetype lf = readBuffer_.indexOf('\n');
    if (lf < 0) {
      if (readBuffer_.size() > kMaxLineBytes) {
        failAndAbort(QStringLiteral("control socket line exceeded maximum length"), !authenticated_);
      }
      return;
    }
    if (lf > kMaxLineBytes) {
      failAndAbort(QStringLiteral("control socket line exceeded maximum length"), !authenticated_);
      return;
    }
    QByteArray line = readBuffer_.left(lf);
    readBuffer_.remove(0, lf + 1);
    if (line.endsWith('\r')) line.chop(1);
    processLine(line);
    if (!isConnected()) return;
  }
}

void TorControlClient::processLine(const QByteArray &line) {
  currentReplyBytes_ += line.size() + 1;
  if (currentReplyBytes_ > kMaxReplyBytes) {
    failAndAbort(QStringLiteral("control reply exceeded maximum size"), !authenticated_);
    return;
  }
  if (inDataBlock_) {
    if (line == ".") {
      inDataBlock_ = false;
      return;
    }
    QByteArray unescaped = line;
    if (unescaped.startsWith("..")) unescaped.remove(0, 1);
    currentLines_.append(QString::fromUtf8(unescaped));
    return;
  }
  if (line.size() < 4 || !std::isdigit(static_cast<unsigned char>(line[0])) ||
      !std::isdigit(static_cast<unsigned char>(line[1])) ||
      !std::isdigit(static_cast<unsigned char>(line[2]))) {
    failAndAbort(QStringLiteral("malformed Tor control protocol line"), !authenticated_);
    return;
  }
  const int code = line.left(3).toInt();
  const char sep = line[3];
  if (sep != ' ' && sep != '-' && sep != '+') {
    failAndAbort(QStringLiteral("invalid Tor control protocol separator"), !authenticated_);
    return;
  }
  if (currentCode_ == 0) {
    currentCode_ = code;
    currentIsAsync_ = (code == 650);
  } else if (code != currentCode_) {
    failAndAbort(QStringLiteral("inconsistent status code inside multi-line Tor control reply"), !authenticated_);
    return;
  }
  currentLines_.append(QString::fromUtf8(line.mid(4)));
  if (sep == '+') {
    inDataBlock_ = true;
    return;
  }
  if (sep == ' ') {
    const int doneCode = currentCode_;
    const bool doneAsync = currentIsAsync_;
    const QStringList doneLines = currentLines_;
    currentCode_ = 0;
    currentIsAsync_ = false;
    currentLines_.clear();
    currentReplyBytes_ = 0;
    dispatchCompletedReply(doneAsync, doneCode, doneLines);
  }
}

void TorControlClient::dispatchCompletedReply(bool isAsync, int code, const QStringList &lines) {
  if (isAsync) {
    if (!authenticated_) {
      failAndAbort(QStringLiteral("unexpected asynchronous event before authentication"), true);
      return;
    }
    parseAsyncEvent(lines);
    return;
  }
  if (pending_.isEmpty()) {
    failAndAbort(QStringLiteral("unsolicited synchronous reply from control port"), !authenticated_);
    return;
  }
  const PendingCommand cmd = pending_.dequeue();
  if (cmd.callback) {
    cmd.callback(Reply{code, lines});
  }
}

void TorControlClient::parseAsyncEvent(const QStringList &lines) {
  for (const QString &line : lines) {
    if (line.startsWith(QLatin1String("STATUS_CLIENT "))) {
      parseBootstrapLine(line.mid(14));
    } else if (line.startsWith(QLatin1String("NETWORK_LIVENESS "))) {
      const QString state = line.mid(17).trimmed();
      if (state == QLatin1String("UP")) emit networkLivenessChanged(true);
      else if (state == QLatin1String("DOWN")) emit networkLivenessChanged(false);
    }
  }
}

void TorControlClient::parseBootstrapLine(const QString &text) {
  // Format: "<SEVERITY> BOOTSTRAP PROGRESS=<0..100> TAG=<tag> SUMMARY=\"...\""
  if (!text.contains(QLatin1String("BOOTSTRAP "))) return;
  const QString progStr = extractQuotedOrToken(text, QStringLiteral("PROGRESS"));
  bool ok = false;
  const int progress = progStr.toInt(&ok);
  if (!ok || progress < 0 || progress > 100) return;
  const QString tag = extractQuotedOrToken(text, QStringLiteral("TAG"));
  const QString summary = extractQuotedOrToken(text, QStringLiteral("SUMMARY"));
  emit bootstrapStatusReceived(progress, tag, summary);
}

void TorControlClient::onSocketDisconnected() {
  authTimer_.stop();
  const bool wasAuth = authenticated_;
  const bool wasConnecting = connecting_;
  authenticated_ = false;
  connecting_ = false;
  verifiedPeerPid_ = 0;
  pending_.clear();
  wipeSecrets();
  if (closingExplicitly_) return;
  if (wasConnecting && !wasAuth) {
    emit authenticationFailed(QStringLiteral("control socket closed before authentication completed"));
  }
  emit disconnected(QStringLiteral("control socket disconnected"));
}

void TorControlClient::onSocketError(QLocalSocket::LocalSocketError) {
  if (closingExplicitly_) return;
  const QString reason = socket_.errorString();
  failAndAbort(reason.isEmpty() ? QStringLiteral("control socket error") : reason, !authenticated_);
}

void TorControlClient::onAuthTimeout() {
  if (!authenticated_ && connecting_) {
    failAndAbort(QStringLiteral("control port authentication timed out"), true);
  }
}

void TorControlClient::failAndAbort(const QString &reason, bool isAuthFailure) {
  authTimer_.stop();
  const bool wasExplicit = closingExplicitly_;
  closingExplicitly_ = true;
  connecting_ = false;
  authenticated_ = false;
  verifiedPeerPid_ = 0;
  pending_.clear();
  wipeSecrets();
  if (socket_.state() != QLocalSocket::UnconnectedState) {
    socket_.abort();
  }
  closingExplicitly_ = wasExplicit;
  if (isAuthFailure) {
    emit authenticationFailed(reason);
  } else {
    emit protocolError(reason);
  }
  emit disconnected(reason);
}

void TorControlClient::wipeSecrets() {
  secureWipe(authCookie_);
  secureWipe(clientNonce_);
}

}  // namespace dalinira::tor
