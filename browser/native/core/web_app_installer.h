#pragma once

#include "engine/web_app_manifest.h"

#include <QColor>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QString>
#include <QUrl>

#include <optional>

namespace dalinira::core {

// A site installed as an app (web-app-v1), as DaliNira keeps it.
struct InstalledWebApp {
  QString id;  // 16 lowercase hex digits, from the manifest identity or start URL
  QString name;
  QUrl startUrl;
  QUrl scope;
  QColor themeColor;
  QDateTime installedAt{};
  QByteArray iconSha256{};
  QUrl manifestId{};
};

// Installs a web app for the desktop: its record and launcher icon in
// DaliNira's data directory (owner-only) and a launcher (.desktop entry) in
// the user's applications directory that starts DaliNira with --app-id=<id>.
// Every page-chosen value is checked again here; the launcher never carries
// page text where it could start a new key or command.
class WebAppInstaller {
 public:
  WebAppInstaller(QString dataDirectory, QString applicationsDirectory, QString executable);

  static QString appIdFor(const QUrl &startUrl);
  static bool isValidAppId(const QString &id);
  static QString desktopId(const QString &id);
  // Whether `url` belongs to the app: same origin as its scope (the start
  // page's directory without one) and under the scope's path.
  static bool isInScope(const InstalledWebApp &app, const QUrl &url);
  enum class NavigationAction { Allow, Block, OpenInBrowser };
  static NavigationAction navigationAction(const InstalledWebApp &app, const QUrl &url,
                                           const QString &destination, const QString &method,
                                           bool userNavigation);
  // $XDG_DATA_HOME/applications.
  static QString defaultApplicationsDirectory();
  // How the desktop starts this DaliNira: /usr/bin/dalinira-browser when it
  // is this same program, otherwise this program's own path.
  static QString defaultExecutable();
  // The launcher's text, or empty when `executable` cannot be written safely.
  static QString desktopEntry(const InstalledWebApp &app, const QString &iconPath, const QString &executable);

  std::optional<InstalledWebApp> install(const dalinira::engine::WebAppManifest &manifest, const QImage &icon,
                                         QString *error = nullptr) const;
  std::optional<InstalledWebApp> installForPage(const QUrl &url, const dalinira::engine::WebAppManifest &manifest,
                                               const QImage &icon, QString *error = nullptr) const;
  std::optional<InstalledWebApp> find(const QString &id) const;
  QList<InstalledWebApp> installedApps() const;
  static bool canInstallForPage(const QUrl &url, const dalinira::engine::WebAppManifest &manifest);
  std::optional<InstalledWebApp> appForPage(const QUrl &url,
      const dalinira::engine::WebAppManifest &manifest) const;
  QImage installedIcon(const InstalledWebApp &app) const;
  // The record is removed last so an interrupted operation can be retried.
  bool uninstall(const InstalledWebApp &app) const;
  QString desktopFilePath(const QString &id) const;
  QString iconPath(const QString &id) const;

 private:
  QString appDirectory(const QString &id) const;
  QString dataDirectory_;
  QString applicationsDirectory_;
  QString executable_;
};

}  // namespace dalinira::core
