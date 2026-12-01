#pragma once

#include <QSettings>
#include <QString>
#include "engine/engine_type.h"
#include "core/application_identity.h"

namespace dalinira::engine {

// DaliNira starts Gecko, its only engine; there is no engine choice.
class EngineResolver {
 public:
  static constexpr EngineType defaultEngine() { return EngineType::Gecko; }

  // Installations from the multi-engine releases stored the user's engine
  // choice ("chromium", "webkit" or "gecko"; Settings and setup both wrote
  // it) under browser/engine. The choice is retired: only that key is removed,
  // so no later code treats it as a choice. Nothing else is touched; the
  // engine-scoped settings and sessions of the retired engines stay on disk
  // (EngineSettingsScope keeps their stores). Returns the key that was
  // stored, empty when there was none.
  static QString retireStoredEngineChoice() {
    QSettings settings(QString::fromLatin1(dalinira::application_identity::kOrganizationName),
                       QString::fromLatin1(dalinira::application_identity::kApplicationName));
    if (!settings.contains(QStringLiteral("browser/engine"))) return {};
    const QString stored = settings.value(QStringLiteral("browser/engine")).toString().trimmed().toLower();
    settings.remove(QStringLiteral("browser/engine"));
    settings.sync();
    return stored;
  }

  // Why the Gecko engine could not start in this process (no usable runtime,
  // unsupported display); empty while it runs. Settings and the start-up
  // error dialog show it.
  static void recordStartupFailure(const QString &reason) { startupFailureStorage() = reason; }
  static QString startupFailure() { return startupFailureStorage(); }

 private:
  static QString &startupFailureStorage() {
    static QString failure;
    return failure;
  }
};

} // namespace dalinira::engine
