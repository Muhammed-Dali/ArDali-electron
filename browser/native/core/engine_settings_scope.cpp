#include "core/engine_settings_scope.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

namespace dalinira::core {

namespace {

Q_LOGGING_CATEGORY(lcEngineSettings, "dalinira.engine.settings")

// Settings files hold preferences and secrets of the user only.
void restrictToOwner(const QString &path) {
  QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

}  // namespace

bool EngineSettingsScope::isEngineScoped(const EngineSettingsFile &file, const QString &key) {
  const qsizetype slash = key.indexOf(QLatin1Char('/'));
  if (slash <= 0 || !file.scopedGroups.contains(key.left(slash))) return false;
  for (const QString &global : file.globalKeys) {
    if (global.endsWith(QLatin1Char('/')) ? key.startsWith(global) : key == global) return false;
  }
  return true;
}

QString EngineSettingsScope::storePath(const EngineSettingsFile &file, const QString &engine) {
  const QFileInfo live(file.path);
  return live.absolutePath() + QStringLiteral("/engine-settings/") + engine + QLatin1Char('/') + live.fileName();
}

EngineSettingsSwitch EngineSettingsScope::activate(const EngineSettingsFile &file, const QString &engine) {
  EngineSettingsSwitch result;
  result.path = file.path;
  if (!dalinira::engine::parseEngineKey(engine)) {
    result.error = QStringLiteral("unknown engine");
    return result;
  }
  QSettings live(file.path, QSettings::IniFormat);
  const QString ownerKey = QString::fromLatin1(kOwnerKey);
  result.previousOwner = live.value(ownerKey).toString();
  if (result.previousOwner == engine) return result;

  QStringList scopedKeys;
  for (const QString &key : live.allKeys())
    if (isEngineScoped(file, key)) scopedKeys.append(key);

  // 1. The previous owner's values go to its store first. The live file is
  //    changed only once that store is safely written, so an interruption
  //    leaves the old owner's values (and owner mark) in place. A retired
  //    engine (Chromium, WebKit: the multi-engine releases) is saved the
  //    same way, so the update to Gecko-only keeps its settings on disk.
  if (!result.previousOwner.isEmpty() && (dalinira::engine::parseEngineKey(result.previousOwner) ||
                                          dalinira::engine::isRetiredEngineKey(result.previousOwner))) {
    const QString ownerStore = storePath(file, result.previousOwner);
    if (!QDir().mkpath(QFileInfo(ownerStore).absolutePath())) {
      result.error = QStringLiteral("cannot create %1").arg(QFileInfo(ownerStore).absolutePath());
      return result;
    }
    QSettings store(ownerStore, QSettings::IniFormat);
    store.clear();
    for (const QString &key : std::as_const(scopedKeys)) store.setValue(key, live.value(key));
    store.sync();
    if (store.status() != QSettings::NoError) {
      result.error = QStringLiteral("cannot write %1").arg(ownerStore);
      return result;
    }
    restrictToOwner(ownerStore);
    result.saved = true;
  }

  // 2. The starting engine's own values replace them; without a store yet it
  //    keeps the current values (they become its own from now on).
  const QString engineStore = storePath(file, engine);
  if (QFileInfo::exists(engineStore)) {
    QSettings store(engineStore, QSettings::IniFormat);
    if (store.status() != QSettings::NoError) {
      result.saved = false;
      result.error = QStringLiteral("cannot read %1").arg(engineStore);
      return result;
    }
    for (const QString &key : std::as_const(scopedKeys)) live.remove(key);
    for (const QString &key : store.allKeys())
      if (isEngineScoped(file, key)) live.setValue(key, store.value(key));
    result.restored = true;
  } else {
    result.inherited = !result.previousOwner.isEmpty();
  }
  // One write: QSettings saves the whole file atomically.
  live.setValue(ownerKey, engine);
  live.sync();
  if (live.status() != QSettings::NoError) result.error = QStringLiteral("cannot write %1").arg(file.path);
  return result;
}

QList<EngineSettingsFile> EngineSettingsScope::applicationFiles(const QString &configFile, const QString &dataDir) {
  // Translation provider keys are only legacy copies of secrets, migrated into
  // the credential vault once: never duplicated into engine stores.
  const QStringList translationSecrets{QStringLiteral("translation/sec_lt"), QStringLiteral("translation/sec_deepl"),
                                       QStringLiteral("translation/sec_gcp")};
  EngineSettingsFile application;
  application.path = configFile;
  application.scopedGroups = {QStringLiteral("appearance"), QStringLiteral("audioEffects"), QStringLiteral("browser"),
                              QStringLiteral("i18n"), QStringLiteral("language"), QStringLiteral("performance"),
                              QStringLiteral("shortcuts"), QStringLiteral("spellcheck"), QStringLiteral("translation"),
                              QStringLiteral("ui")};
  // Global inside those groups:
  //  - browser/engine: the choice of engine itself;
  //  - browser/mainWindowGeometry: where the one browser window opens;
  //  - browser/passwords/: the password vault is shared, and its auto-lock
  //    must not get weaker by switching engines;
  //  - browser/defaultBrowser*: the desktop has one default browser.
  // Not engine-scoped at all: onboarding (setup state of the installation),
  // songFinder (desktop audio recognition, service credentials), newtab and
  // ui_<engine> (their keys already name their engine), engineSettings.
  application.globalKeys = QStringList{QStringLiteral("browser/engine"), QStringLiteral("browser/mainWindowGeometry"),
                                       QStringLiteral("browser/passwords/"),
                                       QStringLiteral("browser/defaultBrowserLastPromptUtc"),
                                       QStringLiteral("browser/defaultBrowserPromptDisabled")} + translationSecrets;

  // The profile's preferences: content settings, site permissions, privacy
  // and security, downloads, search engine and translation. Bookmarks,
  // history, search history and New Tab data (keyed by engine already) are
  // the user's data and stay shared, as the bookmark library always was.
  EngineSettingsFile preferences;
  preferences.path = dataDir + QStringLiteral("/browser-preferences.ini");
  preferences.scopedGroups = {QStringLiteral("browser"), QStringLiteral("content"), QStringLiteral("customPermissions"),
                              QStringLiteral("downloads"), QStringLiteral("hardware"), QStringLiteral("permissions"),
                              QStringLiteral("permissionsDisplayMode"), QStringLiteral("privacy"),
                              QStringLiteral("security"), QStringLiteral("translation")};
  preferences.globalKeys = translationSecrets;

  return {application, preferences};
}

QList<EngineSettingsSwitch> EngineSettingsScope::activateApplication(dalinira::engine::EngineType engine,
                                                                     const QString &dataDir) {
  QList<EngineSettingsSwitch> results;
  const QString key = dalinira::engine::engineKey(engine);
  for (const EngineSettingsFile &file : applicationFiles(QSettings().fileName(), dataDir)) {
    const EngineSettingsSwitch result = activate(file, key);
    if (!result.error.isEmpty()) {
      qCWarning(lcEngineSettings).noquote() << "Engine settings for" << key << "were not switched:" << result.error
                                            << "- keeping the current values.";
    } else if (result.saved || result.restored) {
      qCInfo(lcEngineSettings).noquote() << "Engine settings:" << QFileInfo(file.path).fileName() << "from"
                                         << result.previousOwner << "to" << key
                                         << (result.restored ? "(restored)" : "(kept, first use)");
    }
    results.append(result);
  }
  return results;
}

}  // namespace dalinira::core
