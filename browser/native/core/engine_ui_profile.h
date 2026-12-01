#pragma once

#include <QString>
#include <QVariant>
#include <QSettings>
#include "engine/engine_backend.h"

namespace dalinira::ui_profile {

inline QString profilePrefix(::dalinira::engine::EngineType engine) {
  return QStringLiteral("ui_") + ::dalinira::engine::engineKey(engine) + QLatin1Char('/');
}

inline QString profilePrefix() {
  return profilePrefix(::dalinira::engine::EngineBackend::selectedEngineType());
}

inline QString scopedKey(const QString &baseKey) {
  // A key already scoped to the engine keeps that scope.
  if (baseKey.startsWith(profilePrefix())) return baseKey;
  return profilePrefix() + baseKey;
}

inline QVariant getVisualValue(const QString &key, const QVariant &defaultValue = QVariant()) {
  QSettings s;
  const QString scoped = scopedKey(key);
  if (s.contains(scoped)) {
    return s.value(scoped);
  }
  // Unscoped values predate engine profiles and belonged to the original
  // Chromium interface; they are not Gecko's (RetiredEngineMigration seeds
  // Gecko from the last engine's scoped profile instead).
  return defaultValue;
}

inline void setVisualValue(const QString &key, const QVariant &value) {
  QSettings s;
  s.setValue(scopedKey(key), value);
}

inline void removeVisualValue(const QString &key) {
  QSettings s;
  s.remove(scopedKey(key));
}

} // namespace dalinira::ui_profile
