#include "core/web_app_installer.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::core {

namespace {

constexpr int kMaxName = 128;
constexpr int kMaxUrl = 2048;
constexpr int kIconSize = 128;
constexpr qint64 kMaxRecordBytes = 16 * 1024;
constexpr qint64 kMaxIconBytes = 128 * 1024;

// Pin each directory with O_NOFOLLOW, including intermediate components.
// Unlinking a literal name relative to that descriptor cannot follow links.
class ManagedDirectory {
 public:
  explicit ManagedDirectory(const QString &path, bool create = false) {
    if (!path.startsWith(QLatin1Char('/'))) return;
    const auto components = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (components.contains(QStringLiteral(".")) || components.contains(QStringLiteral(".."))) return;
    // Path-only handles let us walk ancestors that the process may traverse
    // but is not allowed to list under the test/prod filesystem sandbox.
    fd_ = ::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    for (const QString &component : components) {
      if (fd_ < 0) return;
      const QByteArray name = QFile::encodeName(component);
      constexpr int flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
      int child = ::openat(fd_, name.constData(), flags);
      if (child < 0 && errno == ENOENT && create &&
          (::mkdirat(fd_, name.constData(), 0700) == 0 || errno == EEXIST))
        child = ::openat(fd_, name.constData(), flags);
      const int result = errno;
      ::close(fd_);
      fd_ = child;
      if (child < 0) missing_ = result == ENOENT;
    }
    struct stat info{};
    if (fd_ >= 0 && (::fstat(fd_, &info) != 0 || info.st_uid != ::getuid() || (info.st_mode & 0022))) {
      ::close(fd_);
      fd_ = -1;
    }
  }
  ~ManagedDirectory() { if (fd_ >= 0) ::close(fd_); }
  ManagedDirectory(const ManagedDirectory &) = delete;
  ManagedDirectory &operator=(const ManagedDirectory &) = delete;
  int fd() const { return fd_; }
  bool missing() const { return missing_; }

 private:
  int fd_ = -1;
  bool missing_ = false;
};

struct ManagedFile {
  enum State { Invalid, Missing, Present };
  State state = Invalid;
  QByteArray data;
  struct stat info{};
};

ManagedFile readManagedFile(const ManagedDirectory &directory, const QByteArray &name,
                            qint64 limit, bool privateOnly) {
  if (directory.missing()) return {ManagedFile::Missing, {}, {}};
  if (directory.fd() < 0) return {};
  const int fd = ::openat(directory.fd(), name.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
  if (fd < 0) return {errno == ENOENT ? ManagedFile::Missing : ManagedFile::Invalid, {}, {}};
  QFile file;
  if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
    ::close(fd);
    return {};
  }
  ManagedFile result;
  if (::fstat(fd, &result.info) != 0 || !S_ISREG(result.info.st_mode) || result.info.st_uid != ::getuid() ||
      result.info.st_nlink != 1 || (result.info.st_mode & (privateOnly ? 0077 : 0022)) ||
      result.info.st_size <= 0 || result.info.st_size > limit)
    return {};
  result.data = file.read(limit + 1);
  if (result.data.size() != result.info.st_size) return {};
  result.state = ManagedFile::Present;
  return result;
}

bool removeManagedFile(const ManagedDirectory &directory, const QByteArray &name, const ManagedFile &file) {
  if (file.state == ManagedFile::Missing) return true;
  struct stat current{};
  return file.state == ManagedFile::Present &&
         ::fstatat(directory.fd(), name.constData(), &current, AT_SYMLINK_NOFOLLOW) == 0 &&
         current.st_dev == file.info.st_dev && current.st_ino == file.info.st_ino &&
         current.st_nlink == 1 && S_ISREG(current.st_mode) &&
         ::unlinkat(directory.fd(), name.constData(), 0) == 0;
}

QString cleanName(const QString &name) {
  QString out;
  for (const QChar c : name) out += (c.category() == QChar::Other_Control || c == QChar::LineSeparator ||
                                     c == QChar::ParagraphSeparator) ? QChar(u' ') : c;
  return out.simplified().left(kMaxName);
}

bool secureUrl(const QUrl &url) {
  if (!url.isValid() || url.toString().size() > kMaxUrl || url.host().isEmpty() || !url.userInfo().isEmpty())
    return false;
  const QString host = url.host();
  const bool local = host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") ||
                     host == QLatin1String("::1");
  return url.scheme() == QLatin1String("https") || (url.scheme() == QLatin1String("http") && local);
}

bool sameOrigin(const QUrl &a, const QUrl &b) {
  const int defaultPort = a.scheme() == QLatin1String("https") ? 443 : 80;
  return a.scheme() == b.scheme() && a.host() == b.host() && a.port(defaultPort) == b.port(defaultPort);
}

QString scopePath(const QUrl &url) {
  const QString path = url.adjusted(QUrl::NormalizePathSegments).path(QUrl::FullyEncoded);
  return path.isEmpty() ? QStringLiteral("/") : path;
}

// Paths written into the launcher as they are (no quoting needed).
bool plainPath(const QString &path) {
  static const QRegularExpression pattern(QStringLiteral("^/[A-Za-z0-9/._+-]{1,1024}$"));
  return pattern.match(path).hasMatch() && !path.contains(QLatin1String("/../")) && !path.endsWith(QLatin1String("/.."));
}

bool makePrivateDirectory(const QString &path) {
  const ManagedDirectory directory(path, true);
  if (directory.fd() < 0) return false;
  const int fd = ::openat(directory.fd(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = ::fchmod(fd, 0700) == 0;
  ::close(fd);
  return ok;
}

bool writeFile(const QString &path, const QByteArray &bytes, bool ownerOnly) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return false;
  if (ownerOnly) file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  return file.commit();
}

QUrl effectiveScope(const InstalledWebApp &app) {
  return app.scope.isEmpty()
      ? app.startUrl.adjusted(QUrl::NormalizePathSegments | QUrl::RemoveFilename) : app.scope;
}

QString manifestAppId(const QUrl &startUrl, const QUrl &manifestId) {
  if (manifestId.isEmpty()) return WebAppInstaller::appIdFor(startUrl);
  const QByteArray key = "manifest-id:" + manifestId.adjusted(QUrl::RemoveFragment).toEncoded();
  return QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

InstalledWebApp fromManifest(const dalinira::engine::WebAppManifest &manifest) {
  return {manifestAppId(manifest.startUrl, manifest.manifestId), manifest.name, manifest.startUrl,
          manifest.scope, manifest.themeColor, {}, {}, manifest.manifestId};
}

std::optional<InstalledWebApp> validated(InstalledWebApp app) {
  app.name = cleanName(app.name);
  if (!WebAppInstaller::isValidAppId(app.id) || app.name.isEmpty() || !secureUrl(app.startUrl) ||
      (!app.manifestId.isEmpty() && (!secureUrl(app.manifestId) || !sameOrigin(app.manifestId, app.startUrl))) ||
      app.id != manifestAppId(app.startUrl, app.manifestId))
    return std::nullopt;
  app.manifestId = app.manifestId.adjusted(QUrl::RemoveFragment);
  if (!app.scope.isEmpty() && (!secureUrl(app.scope) || !sameOrigin(app.scope, app.startUrl))) return std::nullopt;
  if (!app.scope.isEmpty() && !scopePath(app.startUrl).startsWith(scopePath(app.scope)))
    app.scope = QUrl();  // An invalid manifest path falls back to the start URL's directory.
  if (app.themeColor.isValid()) app.themeColor.setAlpha(255);
  return app;
}

std::optional<InstalledWebApp> parseRecord(const ManagedFile &file, const QString &id) {
  if (file.state != ManagedFile::Present) return std::nullopt;
  QJsonParseError parse{};
  const QJsonDocument document = QJsonDocument::fromJson(file.data, &parse);
  if (parse.error != QJsonParseError::NoError || !document.isObject()) return std::nullopt;
  const QJsonObject o = document.object();
  for (const char *key : {"id", "name", "startUrl", "scope", "themeColor"})
    if (!o.value(QLatin1String(key)).isString()) return std::nullopt;
  if (o.value(QStringLiteral("v")) != QJsonValue(1) || o.value(QStringLiteral("id")).toString() != id) return std::nullopt;
  static const QRegularExpression color(QStringLiteral("^(#[0-9a-f]{6})?$"));
  const QString themeColor = o.value(QStringLiteral("themeColor")).toString();
  if (!color.match(themeColor).hasMatch()) return std::nullopt;
  const QString scope = o.value(QStringLiteral("scope")).toString();
  const QDateTime installedAt = QDateTime::fromString(o.value(QStringLiteral("installedAt")).toString(), Qt::ISODateWithMs);
  static const QRegularExpression digest(QStringLiteral("\\A[0-9a-f]{64}\\z"));
  const QString iconHash = o.value(QStringLiteral("iconSha256")).toString();
  if (o.contains(QStringLiteral("iconSha256")) && !digest.match(iconHash).hasMatch()) return std::nullopt;
  const auto manifestId = o.value(QStringLiteral("manifestId"));
  if (!manifestId.isUndefined() && !manifestId.isString()) return std::nullopt;
  return validated({id, o.value(QStringLiteral("name")).toString(),
                    QUrl(o.value(QStringLiteral("startUrl")).toString(), QUrl::StrictMode),
                    scope.isEmpty() ? QUrl() : QUrl(scope, QUrl::StrictMode),
                    themeColor.isEmpty() ? QColor() : QColor(themeColor), installedAt, iconHash.toLatin1(),
                    QUrl(manifestId.toString(), QUrl::StrictMode)});
}

QImage decodeManagedIcon(const ManagedFile &file, const InstalledWebApp &app) {
  if (file.state != ManagedFile::Present ||
      (!app.iconSha256.isEmpty() && QCryptographicHash::hash(file.data, QCryptographicHash::Sha256).toHex() != app.iconSha256))
    return {};
  QBuffer buffer;
  buffer.setData(file.data);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer, "PNG");
  const QSize size = reader.size();
  if (!size.isValid() || size.isEmpty() || qMax(size.width(), size.height()) != kIconSize) return {};
  return reader.read();
}

bool matchesLauncher(const ManagedFile &launcher, const InstalledWebApp &app, const QString &iconPath) {
  if (launcher.state != ManagedFile::Present) return false;
  const QByteArray marker = "\nExec=";
  const qsizetype begin = launcher.data.indexOf(marker);
  if (begin < 0) return false;
  const qsizetype path = begin + marker.size();
  const qsizetype end = launcher.data.indexOf(" --app-id=" + app.id.toLatin1() + '\n', path);
  return end >= path &&
      WebAppInstaller::desktopEntry(app, iconPath, QString::fromUtf8(launcher.data.mid(path, end - path))).toUtf8() ==
          launcher.data;
}

}  // namespace

WebAppInstaller::WebAppInstaller(QString dataDirectory, QString applicationsDirectory, QString executable)
    : dataDirectory_(std::move(dataDirectory)),
      applicationsDirectory_(std::move(applicationsDirectory)),
      executable_(std::move(executable)) {}

QString WebAppInstaller::appIdFor(const QUrl &startUrl) {
  const QByteArray key = startUrl.adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded).toUtf8();
  return QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

bool WebAppInstaller::isValidAppId(const QString &id) {
  static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{16}\\z"));
  return pattern.match(id).hasMatch();
}

QString WebAppInstaller::desktopId(const QString &id) {
  return isValidAppId(id) ? QStringLiteral("dalinira-app-") + id : QString();
}

bool WebAppInstaller::isInScope(const InstalledWebApp &app, const QUrl &url) {
  // The manifest's scope, else the start page's directory (as the Web App
  // Manifest specification defines the default).
  const QUrl scope = effectiveScope(app);
  if (!url.isValid() || !scope.isValid() || !sameOrigin(url, scope)) return false;
  return scopePath(url).startsWith(scopePath(scope));
}

WebAppInstaller::NavigationAction WebAppInstaller::navigationAction(
    const InstalledWebApp &app, const QUrl &url, const QString &destination, const QString &method,
    bool userNavigation) {
  if (destination != QLatin1String("document")) return NavigationAction::Allow;
  if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
      (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")))
    return NavigationAction::Block;
  if (isInScope(app, url)) return NavigationAction::Allow;
  // A browser tab can safely start a fresh GET. Never replay a form body or
  // open a tab in response to an automatic navigation.
  return userNavigation && method == QLatin1String("GET") ? NavigationAction::OpenInBrowser
                                                         : NavigationAction::Block;
}

QString WebAppInstaller::defaultApplicationsDirectory() {
  const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
  return data.isEmpty() ? QString() : QDir(data).filePath(QStringLiteral("applications"));
}

QString WebAppInstaller::defaultExecutable() {
  const QString self = QCoreApplication::applicationFilePath();
  const QFileInfo installed(QStringLiteral("/usr/bin/dalinira-browser"));
  if (installed.exists() && installed.canonicalFilePath() == QFileInfo(self).canonicalFilePath())
    return installed.absoluteFilePath();
  return self;
}

QString WebAppInstaller::desktopEntry(const InstalledWebApp &app, const QString &iconPath, const QString &executable) {
  if (!isValidAppId(app.id) || !plainPath(executable) || !plainPath(iconPath)) return {};
  const QString name = cleanName(app.name);
  if (name.isEmpty()) return {};
  // Desktop Entry string values: a backslash starts an escape.
  const auto value = [](QString text) { return text.replace(QLatin1Char('\\'), QLatin1String("\\\\")); };
  QStringList lines{
      QStringLiteral("[Desktop Entry]"),
      QStringLiteral("Type=Application"),
      QStringLiteral("Version=1.0"),
      QStringLiteral("Name=") + value(name),
      QStringLiteral("Comment=") + value(app.startUrl.host()),
      QStringLiteral("Exec=") + executable + QStringLiteral(" --app-id=") + app.id,
      QStringLiteral("Icon=") + iconPath,
      QStringLiteral("Terminal=false"),
      QStringLiteral("Categories=Network;"),
      QStringLiteral("StartupNotify=true"),
      QStringLiteral("StartupWMClass=") + desktopId(app.id),
      QStringLiteral("X-DaliNira-App-Id=") + app.id,
  };
  return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString WebAppInstaller::appDirectory(const QString &id) const {
  return QDir(dataDirectory_).filePath(QStringLiteral("web-apps/") + id);
}

QString WebAppInstaller::iconPath(const QString &id) const {
  return isValidAppId(id) ? QDir(appDirectory(id)).filePath(QStringLiteral("icon.png")) : QString();
}

QString WebAppInstaller::desktopFilePath(const QString &id) const {
  const QString stem = desktopId(id);
  return stem.isEmpty() ? QString() : QDir(applicationsDirectory_).filePath(stem + QStringLiteral(".desktop"));
}

std::optional<InstalledWebApp> WebAppInstaller::install(const dalinira::engine::WebAppManifest &manifest,
                                                        const QImage &icon, QString *error) const {
  const auto fail = [error](const char *why) {
    if (error) *error = QString::fromLatin1(why);
    return std::nullopt;
  };
  if (!manifest.installable) return fail("not installable");
  if (dataDirectory_.isEmpty() || applicationsDirectory_.isEmpty()) return fail("no data or applications directory");
  std::optional<InstalledWebApp> app = validated(fromManifest(manifest));
  if (!app) return fail("invalid app");
  if (icon.isNull() || icon.width() > 4096 || icon.height() > 4096) return fail("no icon");
  const QString entry = desktopEntry(*app, iconPath(app->id), executable_);
  if (entry.isEmpty()) return fail("the program path cannot be used in a launcher");

  if (!makePrivateDirectory(QDir(dataDirectory_).filePath(QStringLiteral("web-apps"))) ||
      !makePrivateDirectory(appDirectory(app->id)))
    return fail("cannot create the app directory");
  const ManagedDirectory directory(appDirectory(app->id));
  const ManagedDirectory applications(applicationsDirectory_, true);
  const QByteArray launcherName = QFile::encodeName(QFileInfo(desktopFilePath(app->id)).fileName());
  const auto previousLauncher = readManagedFile(applications, launcherName, kMaxRecordBytes, false);
  if (directory.fd() < 0 || applications.fd() < 0 ||
      readManagedFile(directory, "app.json", kMaxRecordBytes, true).state == ManagedFile::Invalid ||
      readManagedFile(directory, "icon.png", kMaxIconBytes, true).state == ManagedFile::Invalid ||
      previousLauncher.state == ManagedFile::Invalid)
    return fail("unsafe installation files");
  const auto previous = find(app->id);
  if (previous && (previous->manifestId != app->manifestId ||
      (app->manifestId.isEmpty() &&
       (previous->startUrl.adjusted(QUrl::RemoveFragment) != app->startUrl.adjusted(QUrl::RemoveFragment) ||
        scopePath(effectiveScope(*previous)) != scopePath(effectiveScope(*app))))))
    return fail("application identity conflicts with an existing installation");
  app->installedAt = previous && previous->installedAt.isValid() ? previous->installedAt : QDateTime::currentDateTimeUtc();
  QByteArray png;
  {
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    const QImage scaled = icon.size() == QSize(kIconSize, kIconSize)
                              ? icon
                              : icon.scaled(kIconSize, kIconSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (!scaled.save(&buffer, "PNG")) return fail("cannot encode the icon");
  }
  app->iconSha256 = QCryptographicHash::hash(png, QCryptographicHash::Sha256).toHex();
  if (!writeFile(iconPath(app->id), png, true)) return fail("cannot write the icon");
  QJsonObject record{{QStringLiteral("v"), 1},
                           {QStringLiteral("id"), app->id},
                           {QStringLiteral("name"), app->name},
                           {QStringLiteral("startUrl"), app->startUrl.toString(QUrl::FullyEncoded)},
                           {QStringLiteral("scope"), app->scope.isEmpty() ? QString() : app->scope.toString(QUrl::FullyEncoded)},
                           {QStringLiteral("themeColor"), app->themeColor.isValid() ? app->themeColor.name() : QString()},
                           {QStringLiteral("installedAt"), app->installedAt.toString(Qt::ISODateWithMs)},
                           {QStringLiteral("iconSha256"), QString::fromLatin1(app->iconSha256)}};
  if (!app->manifestId.isEmpty())
    record.insert(QStringLiteral("manifestId"), app->manifestId.toString(QUrl::FullyEncoded));
  const QByteArray launcher = entry.toUtf8();
  if (!writeFile(desktopFilePath(app->id), launcher, false))
    return fail("cannot write the launcher");
  if (!writeFile(QDir(appDirectory(app->id)).filePath(QStringLiteral("app.json")),
                 QJsonDocument(record).toJson(QJsonDocument::Indented), true)) {
    if (previousLauncher.state == ManagedFile::Missing) {
      const auto written = readManagedFile(applications, launcherName, kMaxRecordBytes, false);
      if (written.data == launcher) removeManagedFile(applications, launcherName, written);
    }
    return fail("cannot write the app record");
  }
  return app;
}

std::optional<InstalledWebApp> WebAppInstaller::find(const QString &id) const {
  if (!isValidAppId(id) || dataDirectory_.isEmpty()) return std::nullopt;
  return parseRecord(readManagedFile(ManagedDirectory(appDirectory(id)), "app.json", kMaxRecordBytes, true), id);
}

std::optional<InstalledWebApp> WebAppInstaller::installForPage(const QUrl &url,
    const dalinira::engine::WebAppManifest &manifest, const QImage &icon, QString *error) const {
  if (!canInstallForPage(url, manifest) || dataDirectory_.isEmpty()) return std::nullopt;
  const QString root = QDir(dataDirectory_).filePath(QStringLiteral("web-apps"));
  if (!makePrivateDirectory(root)) return std::nullopt;
  QLockFile lock(QDir(root).filePath(QStringLiteral(".install.lock")));
  if (!lock.tryLock(0)) {
    if (error) *error = QStringLiteral("web app installation is already in progress");
    return std::nullopt;
  }
  auto app = appForPage(url, manifest);
  if (!app) app = install(manifest, icon, error);
  if (!app) return std::nullopt;
  const auto record = find(app->id);
  const ManagedDirectory applications(applicationsDirectory_);
  const auto launcher = readManagedFile(applications, QFile::encodeName(QFileInfo(desktopFilePath(app->id)).fileName()),
                                        kMaxRecordBytes, false);
  if (record && matchesLauncher(launcher, *record, iconPath(record->id)) && !installedIcon(*record).isNull())
    return record;
  if (error) *error = QStringLiteral("could not verify the app record, icon and launcher");
  return std::nullopt;
}

QList<InstalledWebApp> WebAppInstaller::installedApps() const {
  QList<InstalledWebApp> apps;
  if (dataDirectory_.isEmpty()) return apps;
  const QString root = QDir(dataDirectory_).filePath(QStringLiteral("web-apps"));
  if (ManagedDirectory(root).fd() < 0) return apps;
  const auto names = QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
  for (const QString &id : names) {
    if (const auto app = find(id)) apps.append(*app);
  }
  std::stable_sort(apps.begin(), apps.end(), [](const InstalledWebApp &a, const InstalledWebApp &b) {
    return QString::localeAwareCompare(a.name, b.name) < 0;
  });
  return apps;
}

std::optional<InstalledWebApp> WebAppInstaller::appForPage(
    const QUrl &url, const dalinira::engine::WebAppManifest &manifest) const {
  if (!secureUrl(url)) return std::nullopt;
  if (manifest.installable) {
    if (!canInstallForPage(url, manifest)) return std::nullopt;
    const auto candidate = validated(fromManifest(manifest));
    if (!candidate->manifestId.isEmpty()) {
      const auto app = find(candidate->id);
      if (app && app->manifestId == candidate->manifestId) return app;
    }
    // Phase 0–4 records lack manifest IDs. Keep their launcher IDs and only
    // match when both the manifest start URL and its effective scope agree.
    const auto legacy = find(appIdFor(candidate->startUrl));
    const auto startKey = [](const QUrl &address) { return address.adjusted(QUrl::RemoveFragment); };
    if (legacy && legacy->manifestId.isEmpty() && startKey(legacy->startUrl) == startKey(candidate->startUrl) &&
        scopePath(effectiveScope(*legacy)) == scopePath(effectiveScope(*candidate)))
      return legacy;
    return std::nullopt;
  }
  std::optional<InstalledWebApp> match;
  qsizetype bestLength = -1;
  for (const auto &app : installedApps()) {
    if (!isInScope(app, url)) continue;
    const qsizetype length = scopePath(effectiveScope(app)).size();
    if (length == bestLength) {
      match.reset();  // Equally specific scopes need a manifest to disambiguate.
    } else if (length > bestLength) {
      bestLength = length;
      match = app;
    }
  }
  return match;
}

bool WebAppInstaller::canInstallForPage(const QUrl &url, const dalinira::engine::WebAppManifest &manifest) {
  return manifest.installable && secureUrl(url) && sameOrigin(url, manifest.startUrl) &&
      validated(fromManifest(manifest)).has_value();
}

QImage WebAppInstaller::installedIcon(const InstalledWebApp &app) const {
  if (!isValidAppId(app.id) || dataDirectory_.isEmpty()) return {};
  return decodeManagedIcon(readManagedFile(ManagedDirectory(appDirectory(app.id)), "icon.png", kMaxIconBytes, true), app);
}

bool WebAppInstaller::uninstall(const InstalledWebApp &app) const {
  if (!isValidAppId(app.id) || dataDirectory_.isEmpty() || applicationsDirectory_.isEmpty()) return false;
  QLockFile lock(QDir(dataDirectory_).filePath(QStringLiteral("web-apps/.install.lock")));
  if (!lock.tryLock(0)) return false;
  const ManagedDirectory directory(appDirectory(app.id));
  const auto record = readManagedFile(directory, "app.json", kMaxRecordBytes, true);
  const auto current = parseRecord(record, app.id);
  if (!current || current->name != app.name || current->startUrl != app.startUrl || current->scope != app.scope ||
      current->manifestId != app.manifestId || current->installedAt != app.installedAt ||
      current->iconSha256 != app.iconSha256) return false;

  const ManagedDirectory applications(applicationsDirectory_);
  const QByteArray name = QFile::encodeName(QFileInfo(desktopFilePath(app.id)).fileName());
  const auto launcher = readManagedFile(applications, name, kMaxRecordBytes, false);
  const auto icon = readManagedFile(directory, "icon.png", kMaxIconBytes, true);
  if (launcher.state == ManagedFile::Invalid || icon.state == ManagedFile::Invalid ||
      (icon.state == ManagedFile::Present && decodeManagedIcon(icon, *current).isNull())) return false;
  if (launcher.state == ManagedFile::Present && !matchesLauncher(launcher, *current, iconPath(app.id))) return false;

  return removeManagedFile(applications, name, launcher) &&
         removeManagedFile(directory, "icon.png", icon) &&
         removeManagedFile(directory, "app.json", record);
}

}  // namespace dalinira::core
