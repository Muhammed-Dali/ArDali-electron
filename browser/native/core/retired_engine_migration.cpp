#include "core/retired_engine_migration.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStringList>

#include "engine/engine_type.h"

namespace dalinira::core {

namespace {

// Copies every key under `from` to the same key under `to` when no key under
// `to` exists yet. Returns the number of keys copied.
int seedGroup(QSettings &settings, const QString &from, const QString &to) {
  const QStringList keys = settings.allKeys();
  for (const QString &key : keys)
    if (key.startsWith(to)) return 0;
  int copied = 0;
  for (const QString &key : keys) {
    if (!key.startsWith(from)) continue;
    settings.setValue(to + key.mid(from.size()), settings.value(key));
    ++copied;
  }
  return copied;
}

int seedFile(const QString &path, const QString &engine, int *newTabKeys) {
  if (!QFileInfo(path).isFile()) return 0;
  QSettings settings(path, QSettings::IniFormat);
  const int ui = seedGroup(settings, QStringLiteral("ui_") + engine + QLatin1Char('/'), QStringLiteral("ui_gecko/"));
  *newTabKeys += seedGroup(settings, QStringLiteral("newtab/") + engine + QLatin1Char('/'), QStringLiteral("newtab/gecko/"));
  settings.sync();
  return ui;
}

}  // namespace

QString RetiredEngineMigration::backgroundDirectory(const QString &engine, const QString &dataDir) {
  const QString key = engine.trimmed().toLower();
  const QString base = key == QLatin1String("chromium") ? dataDir : QDir(dataDir).filePath(key + QStringLiteral("/ui"));
  return QDir(base).filePath(QStringLiteral("new-tab-backgrounds"));
}

RetiredEngineMigrationResult RetiredEngineMigration::seedGecko(const QString &lastEngine, const QString &configFile,
                                                               const QString &dataDir) {
  RetiredEngineMigrationResult result;
  if (!dalinira::engine::isRetiredEngineKey(lastEngine)) return result;
  const QString engine = lastEngine.trimmed().toLower();

  result.interfaceKeys += seedFile(configFile, engine, &result.newTabKeys);
  if (!dataDir.isEmpty())
    result.interfaceKeys += seedFile(dataDir + QStringLiteral("/browser-preferences.ini"), engine, &result.newTabKeys);

  if (!dataDir.isEmpty()) {
    const QDir source(backgroundDirectory(engine, dataDir));
    const QDir target(backgroundDirectory(QStringLiteral("gecko"), dataDir));
    const QString image = QStringLiteral("custom-background.png");
    const QString thumbnail = QStringLiteral("custom-background-thumbnail.jpg");
    if (QFileInfo(source.filePath(image)).isFile() && !QFileInfo::exists(target.filePath(image)) &&
        QDir().mkpath(target.path())) {
      bool ok = QFile::copy(source.filePath(image), target.filePath(image));
      if (ok && QFileInfo(source.filePath(thumbnail)).isFile() && !QFileInfo::exists(target.filePath(thumbnail)))
        ok = QFile::copy(source.filePath(thumbnail), target.filePath(thumbnail));
      for (const QString &name : {image, thumbnail})
        QFile::setPermissions(target.filePath(name), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
      result.background = ok;
    }
  }
  return result;
}

}  // namespace dalinira::core
