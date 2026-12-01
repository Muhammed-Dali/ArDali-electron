// A private window's downloads follow the normal profile's download folder
// and "ask where to save" setting, read only; nothing of the private download
// reaches the normal profile's files or download list. Engine-free (offscreen).
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QMap>
#include <QTemporaryDir>
#include <iostream>

#include "core/browser_policy.h"
#include "core/browser_profile_service.h"
#include "engine/engine_download_context.h"

#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << ": " << #c << std::endl; return 1; } } while (false)

static QMap<QString, QString> snapshot(const QString &root) {
  QMap<QString, QString> files;
  QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QFileInfo info(it.next());
    files.insert(info.absoluteFilePath(), QString::number(info.size()) + "@" +
                                             QString::number(info.lastModified().toMSecsSinceEpoch()));
  }
  return files;
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("PrivateDownloadSettings"));
  QString error;
  const BrowserPolicy policy = BrowserPolicy::load(QStringLiteral(DALINIRA_BROWSER_POLICY_PATH), &error);
  CHECK(policy.allowsDownloadPrompt());
  QTemporaryDir normalDir, privateDir, folder;
  CHECK(normalDir.isValid() && privateDir.isValid() && folder.isValid());

  BrowserProfileService normal(normalDir.path(), &policy, nullptr);
  normal.setDownloadDirectory(folder.path());
  normal.setAsksDownloadLocation(false);
  BrowserProfileService privateProfile(privateDir.path(), &policy, nullptr, /*privateMode=*/true);
  // Without a source: its own (temporary) defaults, as before.
  CHECK(privateProfile.configuredDownloadDirectory().isEmpty() && privateProfile.asksDownloadLocation());
  privateProfile.setDownloadSettingsSource(&normal);
  CHECK(QFileInfo(privateProfile.configuredDownloadDirectory()).canonicalFilePath() == QFileInfo(folder.path()).canonicalFilePath());
  CHECK(!privateProfile.asksDownloadLocation());
  normal.setAsksDownloadLocation(true);   // follows the user's setting live
  CHECK(privateProfile.asksDownloadLocation());
  normal.setAsksDownloadLocation(false);
  // A normal profile never takes another profile's settings.
  normal.setDownloadSettingsSource(&privateProfile);
  CHECK(QFileInfo(normal.configuredDownloadDirectory()).canonicalFilePath() == QFileInfo(folder.path()).canonicalFilePath());

  // A private download (not http(s): recorded without starting a transfer).
  const QMap<QString, QString> before = snapshot(normalDir.path());
  dalinira::engine::EngineDownloadContext context;
  context.url = QUrl(QStringLiteral("ftp://downloads.example/private-report.pdf"));
  context.suggestedName = QStringLiteral("private-report.pdf");
  context.isPrivate = true;
  privateProfile.handleDownloadContext(context);
  const auto privateList = privateProfile.nativeDownloads();
  CHECK(privateList.size() == 1);
  CHECK(QFileInfo(privateList.first().path).absolutePath() == QFileInfo(folder.path()).absoluteFilePath());
  CHECK(normal.nativeDownloads().isEmpty() && normal.recentDownloads().isEmpty());
  CHECK(snapshot(normalDir.path()) == before);  // no file of the normal profile written or touched
  std::cout << "PASS private download: the normal profile's folder and ask setting, nothing written to the normal profile" << std::endl;

  // The normal path is unchanged.
  dalinira::engine::EngineDownloadContext normalContext = context;
  normalContext.isPrivate = false;
  normalContext.suggestedName = QStringLiteral("report.pdf");
  normal.handleDownloadContext(normalContext);
  CHECK(normal.nativeDownloads().size() == 1);
  CHECK(QFileInfo(normal.nativeDownloads().first().path).absolutePath() == QFileInfo(folder.path()).absoluteFilePath());
  CHECK(privateProfile.nativeDownloads().size() == 1);
  std::cout << "PASS normal download path unchanged" << std::endl;
  return 0;
}
