#include "tor/tor_binary_locator.h"
#include "tor/tor_process.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

bool isHexSha256(const QString &value) {
  static const QRegularExpression kRe(QStringLiteral(R"(\A[0-9a-fA-F]{64}\z)"));
  return kRe.match(value).hasMatch();
}

bool readBundledManifest(const QString &manifestPath,
                         QString *expectedSha256,
                         QString *version,
                         QJsonObject *officialFiles,
                         QString *error) {
  struct stat st {};
  const QByteArray enc = QFile::encodeName(manifestPath);
  if (::lstat(enc.constData(), &st) != 0) {
    if (error) *error = QStringLiteral("bundled tor-manifest.json unreadable");
    return false;
  }
  if (!S_ISREG(st.st_mode) || (st.st_uid != 0 && st.st_uid != ::getuid()) || (st.st_mode & 0022) != 0) {
    if (error) *error = QStringLiteral("bundled tor-manifest.json has unsafe ownership/permissions");
    return false;
  }
  if (st.st_size <= 0 || st.st_size > 65536) {
    if (error) *error = QStringLiteral("bundled tor-manifest.json exceeds size bound");
    return false;
  }
  QFile f(manifestPath);
  if (!f.open(QIODevice::ReadOnly)) {
    if (error) *error = QStringLiteral("failed to open bundled tor-manifest.json");
    return false;
  }
  QJsonParseError pe{};
  const QByteArray payload = f.read(65537);
  if (payload.size() > 65536) return false;
  if (officialFiles && QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex() !=
                           QByteArrayLiteral(DALINIRA_TOR_MANIFEST_SHA256)) {
    if (error) *error = QStringLiteral("bundled Tor manifest differs from the release manifest");
    return false;
  }
  const QJsonDocument doc = QJsonDocument::fromJson(payload, &pe);
  if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
    if (error) *error = QStringLiteral("invalid JSON in bundled tor-manifest.json");
    return false;
  }
  const QJsonObject obj = doc.object();
  const QString sha = obj.value(QStringLiteral("sha256")).toString().trimmed().toLower();
  const QString ver = obj.value(QStringLiteral("version")).toString().trimmed();
  if (!isHexSha256(sha)) {
    if (error) *error = QStringLiteral("bundled tor-manifest.json missing valid 64-char sha256");
    return false;
  }
  if (expectedSha256) *expectedSha256 = sha;
  if (version) *version = ver;
  if (officialFiles) *officialFiles = obj.value(QStringLiteral("files")).toObject();
  return true;
}

bool verifyOfficialFiles(const QString &directory, const QJsonObject &files, QString *error) {
  const auto fail = [error](const QString &why) {
    if (error) *error = why;
    return false;
  };
  for (QDir parent(directory); ; parent.cdUp()) {
    struct stat st {};
    if (::lstat(QFile::encodeName(parent.absolutePath()).constData(), &st) != 0 || !S_ISDIR(st.st_mode) ||
        (st.st_uid != 0 && st.st_uid != ::getuid()) ||
        ((st.st_mode & 0022) && !(st.st_uid == 0 && (st.st_mode & S_ISVTX)))) {
      return fail(QStringLiteral("unsafe Tor bundle directory: %1").arg(parent.absolutePath()));
    }
    if (parent.isRoot()) break;
  }
  const QDir bundle(directory);
  const QStringList names = bundle.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
  const QStringList expected = files.keys() + QStringList{QStringLiteral("tor-manifest.json")};
  if (QSet<QString>(names.cbegin(), names.cend()) != QSet<QString>(expected.cbegin(), expected.cend()))
    return fail(QStringLiteral("unexpected Tor bundle files"));
  for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
    const QString path = bundle.filePath(it.key());
    struct stat st {};
    QString digest;
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISREG(st.st_mode) ||
        (st.st_uid != 0 && st.st_uid != ::getuid()) || (st.st_mode & (0022 | S_ISUID | S_ISGID)) ||
        !computeRegularFileSha256(path, &digest) || digest != it.value().toString()) {
      return fail(QStringLiteral("Tor bundle integrity check failed: %1").arg(it.key()));
    }
  }
  return true;
}

}  // namespace

bool computeRegularFileSha256(const QString &path, QString *sha256Hex, QString *error) {
  const QByteArray enc = QFile::encodeName(path);
  const int fd = ::open(enc.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (error) {
      *error = QStringLiteral("cannot open file for SHA-256 (%1): %2")
                   .arg(path, QString::fromLocal8Bit(std::strerror(errno)));
    }
    return false;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    if (error) *error = QStringLiteral("file is not a regular file: %1").arg(path);
    return false;
  }

  QCryptographicHash hasher(QCryptographicHash::Sha256);
  char buf[16384];
  while (true) {
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      if (error) *error = QStringLiteral("read error while hashing %1").arg(path);
      return false;
    }
    if (n == 0) break;
    hasher.addData(QByteArrayView(buf, n));
  }
  ::close(fd);
  if (sha256Hex) *sha256Hex = QString::fromLatin1(hasher.result().toHex());
  return true;
}

QStringList bundledTorBinaryCandidates(const QString &applicationDirPath) {
  if (applicationDirPath.isEmpty()) return {};
  const QDir appDir(QDir::cleanPath(applicationDirPath));
  return {
      QDir::cleanPath(appDir.filePath(QStringLiteral("tor/tor"))),
      QDir::cleanPath(appDir.filePath(QStringLiteral("../lib/dalinira/tor/tor"))),
      QDir::cleanPath(appDir.filePath(QStringLiteral("../libexec/dalinira/tor"))),
  };
}

TorBinaryResolution locateTorBinary(const TorBinaryLocatorOptions &options) {
  TorBinaryResolution res;

  if (!options.expectedSha256Hex.isEmpty() && !isHexSha256(options.expectedSha256Hex)) {
    res.error = QStringLiteral("expectedSha256Hex is not a valid 64-character SHA-256 digest");
    return res;
  }

  auto tryCandidate = [&](const QString &candidatePath, bool bundled) -> bool {
    if (candidatePath.isEmpty() || !QFileInfo::exists(candidatePath)) return false;
    QString valErr;
    if (!TorProcess::validateBinaryPath(candidatePath, &valErr)) {
      res.error = valErr;
      return false;
    }

    QString manifestSha;
    QString manifestVer;
    QString manifestPath;
    QJsonObject officialFiles;
    if (bundled) {
      const QString candidateManifest = QFileInfo(candidatePath).absolutePath() + QStringLiteral("/tor-manifest.json");
      if (QFileInfo::exists(candidateManifest)) {
        QString mErr;
        if (!readBundledManifest(candidateManifest, &manifestSha, &manifestVer,
                                 options.requireOfficialBundle ? &officialFiles : nullptr, &mErr)) {
          res.error = mErr;
          return false;
        }
        manifestPath = candidateManifest;
      } else if (options.requireBundledManifest || options.requireOfficialBundle) {
        res.error = QStringLiteral("required bundled tor-manifest.json missing next to %1").arg(candidatePath);
        return false;
      }
    }

    QString computedSha;
    QString hashErr;
    if (!computeRegularFileSha256(candidatePath, &computedSha, &hashErr)) {
      res.error = hashErr;
      return false;
    }

    const QString requiredSha = !options.expectedSha256Hex.isEmpty()
                                    ? options.expectedSha256Hex.toLower()
                                    : manifestSha;
    if (!requiredSha.isEmpty() && computedSha != requiredSha) {
      res.error = QStringLiteral("Tor binary SHA-256 integrity mismatch for %1").arg(candidatePath);
      return false;
    }
    if (options.requireOfficialBundle) {
      const QString directory = QFileInfo(candidatePath).absolutePath();
      if (!bundled || !verifyOfficialFiles(directory, officialFiles, &res.error)) return false;
      res.officialBundleDirectory = directory;
    }

    res.ok = true;
    res.isBundled = bundled;
    res.binaryPath = candidatePath;
    res.computedSha256 = computedSha;
    res.manifestVersion = manifestVer;
    res.manifestPath = manifestPath;
    res.error.clear();
    return true;
  };

  // 1. Explicit override (e.g., tests or operator override)
  if (!options.explicitBinaryPath.isEmpty()) {
    if (!tryCandidate(options.explicitBinaryPath, false) && res.error.isEmpty()) {
      res.error = QStringLiteral("explicit Tor binary not found: %1").arg(options.explicitBinaryPath);
    }
    return res;
  }

  // 2. Bundled DaliNira C Tor paths (highest priority for end-user distribution)
  for (const QString &bundledPath : bundledTorBinaryCandidates(options.applicationDirPath)) {
    if (QFileInfo::exists(bundledPath)) {
      // Fail closed if a bundled binary exists on disk but fails integrity/permission checks:
      // never silently fall back to another binary when a bundled binary is tampered with.
      tryCandidate(bundledPath, true);
      return res;
    }
  }

  // 3. Optional development fallback to official system /usr/bin/tor
  if (options.allowSystemFallback && !options.requireBundledManifest && !options.requireOfficialBundle) {
    if (tryCandidate(QStringLiteral("/usr/bin/tor"), false)) {
      return res;
    }
  }

  if (res.error.isEmpty()) {
    res.error = QStringLiteral("no verified bundled or system C Tor binary available");
  }
  return res;
}

}  // namespace dalinira::tor
