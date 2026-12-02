// WebAppInstaller: the app record, launcher icon and .desktop launcher of an
// installed web app (web-app-v1). Temporary directories only; no display.
#include "core/web_app_installer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>

#include <cstdio>
#include <iostream>
#include <unistd.h>

using dalinira::core::InstalledWebApp;
using dalinira::core::WebAppInstaller;
using dalinira::engine::WebAppManifest;

static int failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                         \
    }                                                                     \
  } while (0)

namespace {

QString read(const QString &path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QImage icon(int size) {
  QImage image(size, size, QImage::Format_ARGB32);
  image.fill(QColor(QStringLiteral("#ff0000")));
  return image;
}

WebAppManifest youtube() {
  return {true, QStringLiteral("YouTube"), QUrl(QStringLiteral("https://www.youtube.com/?feature=ytca")),
          QUrl(QStringLiteral("https://www.youtube.com/")), QUrl(QStringLiteral("https://www.gstatic.com/yt.png")),
          QColor(QStringLiteral("#ff0000"))};
}

bool overwrite(const QString &path, const QByteArray &bytes) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

void checkManagement() {
  QTemporaryDir root;
  CHECK(root.isValid());
  const QString data = root.filePath(QStringLiteral("data"));
  const QString applications = root.filePath(QStringLiteral("applications"));
  const WebAppInstaller installer(data, applications, QStringLiteral("/usr/bin/dalinira-browser"));
  CHECK(installer.installedApps().isEmpty());

  const auto youtubeApp = installer.install(youtube(), icon(128));
  CHECK(youtubeApp && installer.installedApps().size() == 1);
  auto github = youtube();
  github.name = QStringLiteral("GitHub");
  github.startUrl = github.scope = QUrl(QStringLiteral("https://github.com/"));
  const auto githubApp = installer.install(github, icon(128));
  CHECK(githubApp && installer.installedApps().size() == 2);
  if (!youtubeApp || !githubApp) return;
  CHECK(installer.installedApps().front().id == githubApp->id);
  const QString launcher = installer.desktopFilePath(youtubeApp->id);
  const QString image = installer.iconPath(youtubeApp->id);
  const QDir appDir(QFileInfo(image).absolutePath());
  const QString record = appDir.filePath(QStringLiteral("app.json"));
  const QString extra = appDir.filePath(QStringLiteral("keep.txt"));
  CHECK(overwrite(extra, "keep"));
  const auto found = installer.find(youtubeApp->id);
  CHECK(found && found->installedAt == youtubeApp->installedAt && found->installedAt.isValid() &&
        !installer.installedIcon(*found).isNull());
  const QByteArray launcherBytes = read(launcher).toUtf8();
  const QByteArray recordBytes = read(record).toUtf8();

  auto unsafe = *youtubeApp;
  unsafe.id = QStringLiteral("../") + githubApp->id;
  CHECK(!installer.uninstall(unsafe) && installer.iconPath(unsafe.id).isEmpty());
  unsafe.id = youtubeApp->id + QLatin1Char('\n');
  CHECK(!installer.uninstall(unsafe) && installer.desktopFilePath(unsafe.id).isEmpty());

  CHECK(overwrite(record, "{"));
  CHECK(!installer.find(youtubeApp->id) && installer.installedApps().size() == 1 &&
        !installer.uninstall(*youtubeApp) && QFileInfo::exists(image));
  CHECK(overwrite(record, recordBytes));

  CHECK(overwrite(launcher, "[Desktop Entry]\nExec=/usr/bin/another-app\n"));
  CHECK(!installer.uninstall(*youtubeApp) && QFileInfo::exists(record) && QFileInfo::exists(image));
  CHECK(QFile::remove(launcher));
  CHECK(QFile::link(installer.desktopFilePath(githubApp->id), launcher));
  CHECK(!installer.uninstall(*youtubeApp) && QFileInfo(launcher).isSymLink());
  CHECK(QFile::remove(launcher) && overwrite(launcher, launcherBytes));
  const QString renamed = appDir.filePath(QStringLiteral("saved-icon.png"));
  CHECK(QFile::rename(image, renamed));
  CHECK(QFile::link(installer.iconPath(githubApp->id), image));
  CHECK(!installer.uninstall(*youtubeApp) && QFileInfo(image).isSymLink() && QFileInfo::exists(launcher));
  CHECK(QFile::remove(image) && QFile::rename(renamed, image));
  CHECK(QFile::rename(record, record + QStringLiteral(".saved")));
  CHECK(QFile::link(record + QStringLiteral(".saved"), record));
  CHECK(!installer.find(youtubeApp->id) && !installer.uninstall(*youtubeApp));
  CHECK(QFile::remove(record) && QFile::rename(record + QStringLiteral(".saved"), record));
  const auto otherImagePath = QFile::encodeName(installer.iconPath(githubApp->id));
  const auto aliasPath = QFile::encodeName(root.filePath(QStringLiteral("hard-link.png")));
  CHECK(::link(otherImagePath.constData(), aliasPath.constData()) == 0);
  CHECK(!installer.uninstall(*githubApp) && QFileInfo::exists(installer.desktopFilePath(githubApp->id)));
  CHECK(QFile::remove(QFile::decodeName(aliasPath)));

  const QString movedApplications = root.filePath(QStringLiteral("real-applications"));
  CHECK(QDir().rename(applications, movedApplications));
  CHECK(QFile::link(movedApplications, applications));
  CHECK(!installer.uninstall(*youtubeApp) && QFileInfo::exists(launcher));
  CHECK(QFile::remove(applications) && QDir().rename(movedApplications, applications));

  // Unlink the valid launcher, then fail on the read-only app directory.
  // The record stays visible so one retry can finish.
  if (::geteuid() != 0) {
    const auto originalPermissions = QFileInfo(appDir.path()).permissions();
    CHECK(QFile::setPermissions(appDir.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    CHECK(!installer.uninstall(*youtubeApp) && !QFileInfo::exists(launcher) &&
          QFileInfo::exists(image) && installer.find(youtubeApp->id));
    CHECK(QFile::setPermissions(appDir.path(), originalPermissions));
    CHECK(QFile::remove(image));  // a retry also accepts a missing icon
    CHECK(installer.uninstall(*youtubeApp) && !QFileInfo::exists(record));
  } else {
    // Root can unlink files despite mode 0500, so the non-root retry scenario
    // cannot be meaningfully exercised in the CI container.
    CHECK(installer.uninstall(*youtubeApp));
  }
  CHECK(read(extra) == QLatin1String("keep") && installer.installedApps().size() == 1);
  CHECK(installer.find(githubApp->id) && QFileInfo::exists(installer.iconPath(githubApp->id)) &&
        QFileInfo::exists(installer.desktopFilePath(githubApp->id)));

  // Older records still list and uninstall, without an invented date.
  const QString legacy = QDir(QFileInfo(installer.iconPath(githubApp->id)).absolutePath()).filePath(QStringLiteral("app.json"));
  auto fields = QJsonDocument::fromJson(read(legacy).toUtf8()).object();
  fields.remove(QStringLiteral("installedAt"));
  fields.remove(QStringLiteral("iconSha256"));
  CHECK(overwrite(legacy, QJsonDocument(fields).toJson()));
  const auto legacyApp = installer.find(githubApp->id);
  CHECK(legacyApp && !legacyApp->installedAt.isValid() && installer.uninstall(*legacyApp));
  CHECK(installer.installedApps().isEmpty());
}

void checkPageIdentity() {
  QTemporaryDir root;
  CHECK(root.isValid());
  const WebAppInstaller installer(root.filePath("data"), root.filePath("apps"), "/usr/bin/dalinira-browser");
  auto media = youtube();
  media.startUrl = QUrl("https://site.example/media/start");
  media.scope = QUrl("https://site.example/media/");
  media.manifestId = QUrl("https://site.example/ids/media#ignored");
  auto alternate = media;
  alternate.manifestId = QUrl("https://site.example/ids/alternate");
  const auto first = installer.install(media, icon(128));
  const auto second = installer.install(alternate, icon(128));
  CHECK(first && second && first->id != second->id && installer.installedApps().size() == 2);
  if (!first || !second) return;
  const auto matches = [&](const QUrl &url, const WebAppManifest &manifest, const QString &id) {
    const auto app = installer.appForPage(url, manifest);
    return app && app->id == id;
  };
  const QUrl page("https://site.example/media/watch");
  CHECK(matches(page, media, first->id) && matches(page, alternate, second->id));
  CHECK(!installer.appForPage(page, {}));
  CHECK(!installer.appForPage(QUrl("https://other.example/media/watch"), media));
  CHECK(!installer.appForPage(QUrl("https://site.example/outside"), {}));
  CHECK(matches(QUrl("https://site.example/landing"), media, first->id));
  CHECK(installer.find(first->id)->manifestId == QUrl("https://site.example/ids/media"));
  auto updated = media;
  updated.startUrl = QUrl("https://site.example/media/new-start");
  CHECK(matches(page, updated, first->id));
  auto other = media;
  other.manifestId = QUrl("https://site.example/ids/unknown");
  CHECK(!installer.appForPage(page, other) && WebAppInstaller::canInstallForPage(page, other));
  other.manifestId = QUrl("https://other.example/ids/foreign");
  CHECK(!WebAppInstaller::canInstallForPage(page, other) && !installer.install(other, icon(128)));
  CHECK(installer.uninstall(*first) && matches(page, {}, second->id) && !installer.appForPage(page, media));
  auto broader = media;
  broader.manifestId = QUrl("https://site.example/ids/broader");
  broader.scope = QUrl("https://site.example/");
  CHECK(installer.install(broader, icon(128)) && matches(page, {}, second->id));

  auto legacy = media;
  legacy.scope = legacy.startUrl = QUrl("https://site.example/legacy/");
  legacy.manifestId = QUrl();
  const auto old = installer.install(legacy, icon(128));
  CHECK(old && old->id == WebAppInstaller::appIdFor(legacy.startUrl));
  if (!old) return;
  auto modern = legacy;
  modern.manifestId = QUrl("https://site.example/ids/legacy");
  CHECK(matches(legacy.startUrl, modern, old->id));
  modern.scope = QUrl("https://site.example/");
  CHECK(!installer.appForPage(legacy.startUrl, modern));
}

void checkVerifiedPageInstall() {
  QTemporaryDir root;
  CHECK(root.isValid());
  const QString data = root.filePath("data");
  const WebAppInstaller installer(data, root.filePath("apps"), "/usr/bin/dalinira-browser");
  const auto manifest = youtube();
  CHECK(QDir().mkpath(QDir(data).filePath("web-apps")));
  QLockFile inProgress(QDir(data).filePath("web-apps/.install.lock"));
  CHECK(inProgress.tryLock(0));
  CHECK(!installer.installForPage(manifest.startUrl, manifest, icon(128)) && installer.installedApps().isEmpty());
  inProgress.unlock();
  const auto installed = installer.installForPage(manifest.startUrl, manifest, icon(128));
  CHECK(installed);
  if (!installed) return;
  const auto duplicate = installer.installForPage(manifest.startUrl, manifest, {});
  CHECK(duplicate && duplicate->id == installed->id && duplicate->installedAt == installed->installedAt &&
        installer.installedApps().size() == 1);
  const QString launcher = installer.desktopFilePath(installed->id);
  CHECK(overwrite(launcher, "[Desktop Entry]\nExec=/usr/bin/another-app\n"));
  CHECK(!installer.installForPage(manifest.startUrl, manifest, icon(128)) &&
        read(launcher).contains(QStringLiteral("/usr/bin/another-app")));
}

}  // namespace

int main(int argc, char **argv) {
  QGuiApplication app(argc, argv);
  QTemporaryDir root;
  CHECK(root.isValid());
  const QString data = root.filePath(QStringLiteral("data"));
  const QString applications = root.filePath(QStringLiteral("applications"));
  const QString executable = QStringLiteral("/usr/bin/dalinira-browser");
  QDir().mkpath(data);
  const WebAppInstaller installer(data, applications, executable);

  // Ids: stable per start URL (fragment ignored), 16 hex digits.
  const QString id = WebAppInstaller::appIdFor(youtube().startUrl);
  CHECK(WebAppInstaller::isValidAppId(id));
  CHECK(id == WebAppInstaller::appIdFor(QUrl(QStringLiteral("https://www.youtube.com/?feature=ytca#top"))));
  CHECK(id != WebAppInstaller::appIdFor(QUrl(QStringLiteral("https://github.com/"))));
  for (const char *bad : {"", "0123456789abcde", "0123456789abcdef0", "0123456789ABCDEF", "../../../etc/pass", "0123456789abcdeg"})
    CHECK(!WebAppInstaller::isValidAppId(QString::fromLatin1(bad)));

  // Scope: the manifest's, else the start page's directory; same origin only.
  {
    InstalledWebApp scoped;
    scoped.startUrl = QUrl(QStringLiteral("https://example.com/app/start?x=1"));
    const auto in = [&scoped](const char *url) { return WebAppInstaller::isInScope(scoped, QUrl(QString::fromLatin1(url))); };
    CHECK(in("https://example.com/app/") && in("https://example.com/app/inbox#1") && in("https://example.com/app/start"));
    CHECK(!in("https://example.com/") && !in("https://example.com/other/app/"));
    CHECK(!in("http://example.com/app/") && !in("https://example.com:8443/app/") && !in("https://evil.example/app/"));
    CHECK(!in("https://accounts.example.com/app/") && !in("about:blank") && !in(""));
    CHECK(in("https://example.com:443/app/inbox") && !in("https://example.com/app%2Finbox"));
    CHECK(!in("https://example.com/app/../other"));
    using Action = WebAppInstaller::NavigationAction;
    const auto action = [&](const char *target, const char *destination, const char *method, bool gesture) {
      return WebAppInstaller::navigationAction(scoped, QUrl(QString::fromLatin1(target)),
                                                QString::fromLatin1(destination), QString::fromLatin1(method), gesture);
    };
    CHECK(action("https://example.com/app/start?x=1", "document", "GET", false) == Action::Allow);
    CHECK(action("https://example.com/app/inbox", "document", "GET", true) == Action::Allow);
    CHECK(action("https://example.com/app/save", "document", "POST", true) == Action::Allow);
    CHECK(action("https://example.com/help#top", "document", "GET", true) == Action::OpenInBrowser);
    CHECK(action("https://external.example/a?x=1#top", "document", "GET", true) == Action::OpenInBrowser);
    CHECK(action("https://external.example/", "document", "GET", false) == Action::Block);
    CHECK(action("https://external.example/", "document", "POST", true) == Action::Block);
    CHECK(action("https://user:pass@external.example/", "document", "GET", true) == Action::Block);
    CHECK(action("dalinira://settings/", "document", "GET", true) == Action::Block);
    CHECK(action("https://external.example/frame", "iframe", "GET", true) == Action::Allow);
    CHECK(action("https://external.example/script", "script", "GET", true) == Action::Allow);
    scoped.scope = QUrl(QStringLiteral("https://example.com/"));
    CHECK(in("https://example.com/") && in("https://example.com/other/") && !in("https://www.example.com/"));
    InstalledWebApp root;
    root.startUrl = QUrl(QStringLiteral("https://www.youtube.com/"));
    CHECK(WebAppInstaller::isInScope(root, QUrl(QStringLiteral("https://www.youtube.com/watch?v=1"))));
    CHECK(WebAppInstaller::isInScope(root, QUrl(QStringLiteral("https://www.youtube.com"))));
    CHECK(!WebAppInstaller::isInScope(root, QUrl(QStringLiteral("https://accounts.google.com/ServiceLogin"))));
  }

  // Install: record, icon (128 px, owner-only) and launcher.
  QString error;
  const auto installed = installer.install(youtube(), icon(512), &error);
  CHECK(installed && error.isEmpty());
  if (!installed) {
    std::cerr << error.toStdString() << std::endl;
    return 1;
  }
  CHECK(installed && installed->id == id && installed->name == QLatin1String("YouTube"));
  const QImage stored(installer.iconPath(id));
  CHECK(stored.size() == QSize(128, 128));
  CHECK(QFileInfo(installer.iconPath(id)).permissions() == (QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                            QFileDevice::ReadUser | QFileDevice::WriteUser));
  CHECK(QFileInfo(QDir(data).filePath(QStringLiteral("web-apps"))).permissions() & QFileDevice::ExeOwner);
  CHECK(!(QFileInfo(QDir(data).filePath(QStringLiteral("web-apps"))).permissions() & QFileDevice::ReadOther));
  const QString launcher = read(installer.desktopFilePath(id));
  CHECK(installer.desktopFilePath(id) == QDir(applications).filePath(QStringLiteral("dalinira-app-") + id + QStringLiteral(".desktop")));
  CHECK(launcher.startsWith(QLatin1String("[Desktop Entry]\n")));
  CHECK(launcher.contains(QStringLiteral("\nName=YouTube\n")));
  CHECK(launcher.contains(QStringLiteral("\nExec=/usr/bin/dalinira-browser --app-id=") + id + QLatin1Char('\n')));
  CHECK(launcher.contains(QStringLiteral("\nIcon=") + installer.iconPath(id) + QLatin1Char('\n')));
  CHECK(launcher.contains(QStringLiteral("\nStartupWMClass=dalinira-app-") + id + QLatin1Char('\n')));
  CHECK(launcher.contains(QStringLiteral("\nComment=www.youtube.com\n")));
  CHECK(launcher.count(QLatin1Char('\n')) == 12 && launcher.count(QStringLiteral("Exec=")) == 1);

  // Find: the record round-trips; unknown or invalid ids find nothing.
  const auto found = installer.find(id);
  CHECK(found && found->startUrl == youtube().startUrl && found->scope == youtube().scope &&
        found->themeColor == QColor(QStringLiteral("#ff0000")) && found->name == QLatin1String("YouTube"));
  auto scopeMismatch = youtube();
  scopeMismatch.startUrl = QUrl(QStringLiteral("https://www.youtube.com/player/start"));
  scopeMismatch.scope = QUrl(QStringLiteral("https://www.youtube.com/other/"));
  const auto corrected = installer.install(scopeMismatch, icon(128));
  CHECK(corrected && corrected->startUrl == scopeMismatch.startUrl && corrected->scope.isEmpty());
  if (corrected) {
    CHECK(WebAppInstaller::isInScope(*corrected, QUrl(QStringLiteral("https://www.youtube.com/player/watch"))));
    CHECK(!WebAppInstaller::isInScope(*corrected, QUrl(QStringLiteral("https://www.youtube.com/other/"))));
  }
  CHECK(!installer.find(WebAppInstaller::appIdFor(QUrl(QStringLiteral("https://github.com/")))));
  CHECK(!installer.find(QStringLiteral("../web-apps")) && !installer.find(QString()));

  // Page-chosen text never becomes a launcher key, command or line.
  WebAppManifest hostile = youtube();
  hostile.startUrl = QUrl(QStringLiteral("https://evil.example/"));
  hostile.scope = QUrl();
  hostile.name = QStringLiteral("Evil\nExec=/bin/sh -c 'rm -rf ~'\r\n[Desktop Entry]\tName=x\\n");
  const auto evil = installer.install(hostile, icon(64), &error);
  CHECK(evil);
  if (evil) {
    const QString text = read(installer.desktopFilePath(evil->id));
    CHECK(text.count(QStringLiteral("Exec=")) == 2);  // its own Exec line, and the name's text on the Name line
    CHECK(text.count(QLatin1Char('\n')) == 12 && text.count(QStringLiteral("[Desktop Entry]")) == 2);
    for (const QString &line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
      CHECK(line == QLatin1String("[Desktop Entry]") || line.contains(QLatin1Char('=')));
    CHECK(text.contains(QStringLiteral("\nExec=/usr/bin/dalinira-browser --app-id=") + evil->id + QLatin1Char('\n')));
    CHECK(text.contains(QStringLiteral("Name=Evil Exec=/bin/sh -c 'rm -rf ~' [Desktop Entry] Name=x\\\\n\n")));
  }

  // Refused: not installable, insecure or credentialed start URL, another
  // origin's scope, no icon, an unusable program path.
  for (auto change : std::initializer_list<void (*)(WebAppManifest &)>{
           [](WebAppManifest &m) { m.installable = false; },
           [](WebAppManifest &m) { m.name = QStringLiteral("   "); },
           [](WebAppManifest &m) { m.startUrl = QUrl(QStringLiteral("http://www.youtube.com/")); },
           [](WebAppManifest &m) { m.startUrl = QUrl(QStringLiteral("https://u:p@www.youtube.com/")); },
           [](WebAppManifest &m) { m.startUrl = QUrl(QStringLiteral("file:///etc/passwd")); },
           [](WebAppManifest &m) { m.scope = QUrl(QStringLiteral("https://evil.example/")); },
       }) {
    WebAppManifest m = youtube();
    change(m);
    CHECK(!installer.install(m, icon(128), &error) && !error.isEmpty());
  }
  CHECK(!installer.install(youtube(), QImage(), &error));
  for (const char *path : {"relative/dalinira-browser", "/opt/Dali Nira/dalinira-browser", "/usr/bin/dalinira;reboot",
                           "/usr/bin/dalinira\nExec=x", "/usr/bin/../bin/sh", ""}) {
    const WebAppInstaller unsafe(data, root.filePath(QStringLiteral("other-apps")), QString::fromLatin1(path));
    CHECK(!unsafe.install(youtube(), icon(128), &error));
  }
  CHECK(!QDir(root.filePath(QStringLiteral("other-apps"))).exists());
  // A local development app is allowed.
  WebAppManifest local = youtube();
  local.startUrl = QUrl(QStringLiteral("http://localhost:8080/app/"));
  local.scope = QUrl(QStringLiteral("http://localhost:8080/app/"));
  CHECK(installer.install(local, icon(128), &error));

  // A tampered record is not trusted.
  const QString record = QDir(data).filePath(QStringLiteral("web-apps/") + id + QStringLiteral("/app.json"));
  {
    QFile file(record);
    CHECK(file.open(QIODevice::ReadOnly));
    QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    o.insert(QStringLiteral("startUrl"), QStringLiteral("https://evil.example/"));
    CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(o).toJson());
  }
  CHECK(!installer.find(id) && "a start URL that does not match the id");
  // Installing again repairs it.
  CHECK(installer.install(youtube(), icon(256), &error) && installer.find(id));

  checkManagement();
  checkPageIdentity();
  checkVerifiedPageInstall();
  if (failures) {
    std::fprintf(stderr, "%d web-app installer check(s) failed\n", failures);
    return 1;
  }
  std::cout << "PASS web-app installer: record, icon, launcher, hostile names and tampering" << std::endl;
  std::cout << "PASS web-app management: listing, legacy records, safe removal and retry" << std::endl;
  return 0;
}
