#include "tor/torrc_writer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

constexpr int kMaxUnixSocketPathBytes = 104;
constexpr int kMaxPathLength = 1024;
constexpr int kMaxBridgeLineLength = 512;

bool writeAllFsync(int fd, const QByteArray &data) {
  qsizetype written = 0;
  while (written < data.size()) {
    const ssize_t n = ::write(fd, data.constData() + written, static_cast<size_t>(data.size() - written));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    written += n;
  }
  return ::fsync(fd) == 0;
}

bool fsyncDirectory(const QString &dirPath) {
  const int dfd = ::open(QFile::encodeName(dirPath).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dfd < 0) return false;
  const bool ok = (::fsync(dfd) == 0);
  ::close(dfd);
  return ok;
}

bool checkPrivateOwnedDirectory(const QString &dirPath, QString *error) {
  struct stat st {};
  if (::lstat(QFile::encodeName(dirPath).constData(), &st) != 0) {
    if (error) *error = QStringLiteral("private directory does not exist: %1").arg(dirPath);
    return false;
  }
  if (!S_ISDIR(st.st_mode)) {
    if (error) *error = QStringLiteral("path is not a real directory (symlink refused): %1").arg(dirPath);
    return false;
  }
  if (st.st_uid != ::getuid()) {
    if (error) *error = QStringLiteral("directory is not owned by the current user: %1").arg(dirPath);
    return false;
  }
  if ((st.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("directory permissions must be 0700: %1").arg(dirPath);
    return false;
  }
  return true;
}

}  // namespace

bool isSafeTorPath(const QString &path, QString *error) {
  if (path.isEmpty() || path.size() > kMaxPathLength) {
    if (error) *error = QStringLiteral("Tor path is empty or exceeds length bound");
    return false;
  }
  if (!path.startsWith(QLatin1Char('/'))) {
    if (error) *error = QStringLiteral("Tor path must be absolute: %1").arg(path);
    return false;
  }
  for (const QChar ch : path) {
    const ushort u = ch.unicode();
    if (u <= 0x20 || u == 0x7f || ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char('\\')) {
      if (error) *error = QStringLiteral("Tor path contains forbidden whitespace, quote, or control character");
      return false;
    }
  }
  const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  for (const QString &part : parts) {
    if (part == QLatin1String(".") || part == QLatin1String("..")) {
      if (error) *error = QStringLiteral("Tor path contains relative traversal component: %1").arg(path);
      return false;
    }
  }
  return true;
}

bool isSafeUnixSocketPath(const QString &path, QString *error) {
  if (!isSafeTorPath(path, error)) return false;
  const QByteArray encoded = QFile::encodeName(path);
  if (encoded.size() > kMaxUnixSocketPathBytes) {
    if (error) {
      *error = QStringLiteral("Unix socket path exceeds %1-byte sun_path limit (%2 bytes)")
                   .arg(kMaxUnixSocketPathBytes)
                   .arg(encoded.size());
    }
    return false;
  }
  return true;
}

bool isSafeBridgeLine(const QString &line, QString *error) {
  const QString trimmed = line.trimmed();
  if (trimmed.isEmpty() || trimmed.size() > kMaxBridgeLineLength) {
    if (error) *error = QStringLiteral("bridge line is empty or exceeds maximum length");
    return false;
  }
  for (const QChar ch : line) {
    const ushort u = ch.unicode();
    if (u < 0x20 || u == 0x7f || ch == QLatin1Char('\r') || ch == QLatin1Char('\n') || ch == QLatin1Char('\0')) {
      if (error) *error = QStringLiteral("bridge line contains forbidden control or newline character");
      return false;
    }
  }
  // Reject leading "Bridge " prefix duplication or directive-like characters (quotes/backslashes/semicolons).
  if (trimmed.startsWith(QLatin1String("Bridge "), Qt::CaseInsensitive) ||
      trimmed.contains(QLatin1Char('"')) || trimmed.contains(QLatin1Char('\'')) ||
      trimmed.contains(QLatin1Char('\\')) || trimmed.contains(QLatin1Char(';')) ||
      trimmed.contains(QLatin1Char('#'))) {
    if (error) *error = QStringLiteral("bridge line contains forbidden directive or quoting characters");
    return false;
  }
  // Require at least "<addr:port>" or "<transport> <addr:port> [args...]".
  static const QRegularExpression kAllowedChars(QStringLiteral(R"(\A[A-Za-z0-9._:/=\[\]+-][A-Za-z0-9._:/=\[\]+ -]*\z)"));
  if (!kAllowedChars.match(trimmed).hasMatch()) {
    if (error) *error = QStringLiteral("bridge line contains unsupported characters");
    return false;
  }
  const QStringList tokens = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  if (tokens.isEmpty()) {
    if (error) *error = QStringLiteral("bridge line has no tokens");
    return false;
  }
  // Must contain a host:port token in token[0] (vanilla) or token[1] (pluggable transport).
  const auto hasHostPort = [](const QString &tok) {
    const qsizetype colon = tok.lastIndexOf(QLatin1Char(':'));
    if (colon <= 0 || colon + 1 >= tok.size()) return false;
    bool ok = false;
    const int port = tok.mid(colon + 1).toInt(&ok);
    return ok && port >= 1 && port <= 65535;
  };
  if (!hasHostPort(tokens[0]) && !(tokens.size() >= 2 && hasHostPort(tokens[1]))) {
    if (error) *error = QStringLiteral("bridge line missing valid host:port endpoint");
    return false;
  }
  return true;
}

bool validateTorrcConfig(const TorrcConfig &config, QString *error) {
  if (!isSafeTorPath(config.dataDirectory, error)) return false;
  if (!isSafeUnixSocketPath(config.socksSocketPath, error)) return false;
  if (!isSafeUnixSocketPath(config.controlSocketPath, error)) return false;
  if (!isSafeTorPath(config.cookieAuthFile, error)) return false;
  if (!config.geoipFile.isEmpty() && !isSafeTorPath(config.geoipFile, error)) return false;
  if (!config.geoip6File.isEmpty() && !isSafeTorPath(config.geoip6File, error)) return false;
  if (config.owningControllerPid <= 0) {
    if (error) *error = QStringLiteral("owningControllerPid must be a positive PID");
    return false;
  }
  const QSet<QString> uniquePaths{
      config.dataDirectory, config.socksSocketPath, config.controlSocketPath, config.cookieAuthFile};
  if (uniquePaths.size() != 4) {
    if (error) *error = QStringLiteral("dataDirectory, socksSocketPath, controlSocketPath, and cookieAuthFile must be distinct");
    return false;
  }
  for (const QString &bridge : config.bridgeLines) {
    if (!isSafeBridgeLine(bridge, error)) return false;
  }
  return true;
}

std::optional<QByteArray> renderTorrc(const TorrcConfig &config, QString *error) {
  if (!validateTorrcConfig(config, error)) return std::nullopt;

  QByteArray out;
  out.reserve(1024);
  out += "# Generated by DaliNira TorrcWriter (do not edit manually)\n";
  out += QByteArray("ClientOnly ") + (config.clientOnly ? "1\n" : "0\n");
  out += QByteArray("AvoidDiskWrites ") + (config.avoidDiskWrites ? "1\n" : "0\n");
  out += "SafeSocks 1\n";
  out += "TestSocks 0\n";
  out += QByteArray("DisableNetwork ") + (config.disableNetwork ? "1\n" : "0\n");
  out += QByteArray("Sandbox ") + (config.sandbox ? "1\n" : "0\n");
  out += "DataDirectory " + config.dataDirectory.toUtf8() + "\n";
  if (!config.geoipFile.isEmpty()) out += "GeoIPFile " + config.geoipFile.toUtf8() + "\n";
  if (!config.geoip6File.isEmpty()) out += "GeoIPv6File " + config.geoip6File.toUtf8() + "\n";
  out += "SocksPort unix:" + config.socksSocketPath.toUtf8()
       + (config.isolateSocksAuth ? " IsolateSOCKSAuth\n" : "\n");
  out += "ControlPort unix:" + config.controlSocketPath.toUtf8() + "\n";
  out += "CookieAuthentication 1\n";
  out += "CookieAuthFile " + config.cookieAuthFile.toUtf8() + "\n";
  out += "__OwningControllerProcess " + QByteArray::number(config.owningControllerPid) + "\n";

  if (!config.bridgeLines.isEmpty()) {
    out += "UseBridges 1\n";
    for (const QString &line : config.bridgeLines) {
      out += "Bridge " + line.trimmed().toUtf8() + "\n";
    }
  }
  return out;
}

bool writeTorrcFile(const QString &torrcPath, const TorrcConfig &config, QString *error) {
  if (!isSafeTorPath(torrcPath, error)) return false;
  const std::optional<QByteArray> rendered = renderTorrc(config, error);
  if (!rendered.has_value()) return false;

  const QString parentDir = QFileInfo(torrcPath).absolutePath();
  if (!checkPrivateOwnedDirectory(parentDir, error)) return false;

  struct stat existing {};
  if (::lstat(QFile::encodeName(torrcPath).constData(), &existing) == 0) {
    if (!S_ISREG(existing.st_mode) || existing.st_uid != ::getuid() || existing.st_nlink != 1) {
      if (error) *error = QStringLiteral("refusing to replace unsafe or symlinked torrc: %1").arg(torrcPath);
      return false;
    }
  }

  const quint64 nonce = QRandomGenerator::system()->generate64();
  const QString tempPath = QStringLiteral("%1/.torrc-tmp-%2").arg(parentDir, QString::number(nonce, 16));
  const QByteArray tempEnc = QFile::encodeName(tempPath);
  const QByteArray destEnc = QFile::encodeName(torrcPath);

  const int fd = ::open(tempEnc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    if (error) *error = QStringLiteral("failed to create temporary torrc: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
    return false;
  }

  bool ok = false;
  struct stat st {};
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::getuid() && st.st_nlink == 1) {
    ::fchmod(fd, 0600);
    ok = writeAllFsync(fd, *rendered);
  }
  const bool closed = (::close(fd) == 0);
  if (!ok || !closed) {
    ::unlink(tempEnc.constData());
    if (error) *error = QStringLiteral("failed to write and fsync torrc");
    return false;
  }
  if (::rename(tempEnc.constData(), destEnc.constData()) != 0) {
    ::unlink(tempEnc.constData());
    if (error) *error = QStringLiteral("failed to atomically install torrc: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
    return false;
  }
  if (!fsyncDirectory(parentDir)) {
    if (error) *error = QStringLiteral("failed to fsync torrc parent directory");
    return false;
  }
  return true;
}

}  // namespace dalinira::tor
