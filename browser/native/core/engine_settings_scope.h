#pragma once

#include <QList>
#include <QSettings>
#include <QString>
#include <QStringList>

#include "engine/engine_type.h"

namespace dalinira::core {

// Each engine keeps its own settings (interface language, theme, audio
// effects, translation, privacy, downloads, tab sleep, ...).
//
// One engine runs per process and switching engines relaunches DaliNira, so
// every component keeps reading and writing the same settings keys: before
// anything reads them, the starting engine's values are put in place. The
// live files hold the values of the engine that last ran (its "owner"); a
// switch saves those engine-scoped keys to the owner's store and restores the
// starting engine's store. An engine that has no store yet keeps the current
// values, so an update or a first switch never loses a setting.
//
// Keys outside the engine-scoped groups (bookmarks, history, setup state,
// keys that already name their engine, ...) and the explicit global keys stay
// shared; see applicationFiles() for which and why.
struct EngineSettingsFile {
  QString path;  // the live file the application reads
  QStringList scopedGroups;  // top-level groups that belong to an engine
  QStringList globalKeys;  // exceptions inside them: exact keys, or prefixes ending in '/'
};

struct EngineSettingsSwitch {
  QString path;
  QString previousOwner;  // empty: the file predates engine settings
  bool saved = false;  // the previous owner's values went to its store
  bool restored = false;  // the starting engine's store was restored
  bool inherited = false;  // no store yet: the engine keeps the current values
  QString error;  // nothing was changed when set
};

class EngineSettingsScope {
 public:
  static constexpr const char *kOwnerKey = "engineSettings/owner";

  static bool isEngineScoped(const EngineSettingsFile &file, const QString &key);
  // <dir of the live file>/engine-settings/<engine>/<file name>
  static QString storePath(const EngineSettingsFile &file, const QString &engine);
  // Makes `engine` the owner of the file's engine-scoped keys.
  static EngineSettingsSwitch activate(const EngineSettingsFile &file, const QString &engine);

  // The application's settings: the main configuration file (QSettings()),
  // and the profile's preferences in `dataDir`.
  static QList<EngineSettingsFile> applicationFiles(const QString &configFile, const QString &dataDir);
  static QList<EngineSettingsSwitch> activateApplication(dalinira::engine::EngineType engine,
                                                         const QString &dataDir);
};

}  // namespace dalinira::core
