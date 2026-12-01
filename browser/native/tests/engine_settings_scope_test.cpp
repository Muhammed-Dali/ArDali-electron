// Gecko-only migration: preserve old settings, secrets and data without
// accepting retired engines as runtime choices. No engine, display or network.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>

#include "core/engine_settings_scope.h"
#include "engine/engine_resolver.h"

using dalinira::core::EngineSettingsFile;
using dalinira::core::EngineSettingsScope;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL line " << __LINE__ << ": " #c << '\n'; return 1; } } while (false)

static QVariant read(const QString &path, const QString &key) {
  return QSettings(path, QSettings::IniFormat).value(key);
}
static void write(const QString &path, const QString &key, const QVariant &value) {
  QSettings settings(path, QSettings::IniFormat);
  settings.setValue(key, value);
  settings.sync();
}

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir root;
  CHECK(root.isValid());
  CHECK(dalinira::engine::EngineResolver::defaultEngine() == dalinira::engine::EngineType::Gecko);
  for (const QString &legacy : {QStringLiteral("chromium"), QStringLiteral("webkit")}) {
    const QString base = root.path() + QLatin1Char('/') + legacy;
    const QString config = base + QStringLiteral("/DaliNiraBrowser.conf");
    const auto files = EngineSettingsScope::applicationFiles(config, base + QStringLiteral("/data"));
    CHECK(files.size() == 2);
    const auto &application = files[0];
    const auto &preferences = files[1];
    // Seed an existing release's files rather than launching a retired engine.
    write(config, QString::fromLatin1(EngineSettingsScope::kOwnerKey), legacy);
    write(config, QStringLiteral("appearance/theme"), QStringLiteral("dark"));
    write(config, QStringLiteral("i18n/language"), QStringLiteral("tr"));
    write(config, QStringLiteral("audioEffects/web/equalizer/band3"), 3.5);
    write(config, QStringLiteral("onboarding/completed"), true);
    write(config, QStringLiteral("songFinder/provider"), QStringLiteral("fixture"));
    write(config, QStringLiteral("browser/passwords/autoLockMs"), 1000);
    write(config, QStringLiteral("translation/sec_deepl"), QStringLiteral("legacy-secret"));
    write(preferences.path, QString::fromLatin1(EngineSettingsScope::kOwnerKey), legacy);
    write(preferences.path, QStringLiteral("privacy/stripTrackingParameters"), true);
    write(preferences.path, QStringLiteral("downloads/directory"), base + QStringLiteral("/downloads"));
    write(preferences.path, QStringLiteral("bookmarks/urls"), QStringList{QStringLiteral("https://example.com/")});
    write(preferences.path, QStringLiteral("history/entries"), QStringLiteral("history-fixture"));
    for (const auto &file : files) {
      CHECK(!EngineSettingsScope::activate(file, legacy).error.isEmpty());
      const auto migrated = EngineSettingsScope::activate(file, QStringLiteral("gecko"));
      CHECK(migrated.error.isEmpty() && migrated.saved && migrated.inherited && !migrated.restored);
      CHECK(migrated.previousOwner == legacy);
      const QString store = EngineSettingsScope::storePath(file, legacy);
      CHECK(QFileInfo::exists(store));
      const auto others = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                          QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
      CHECK((QFile::permissions(store) & others) == 0);
      CHECK(read(file.path, QString::fromLatin1(EngineSettingsScope::kOwnerKey)) == QStringLiteral("gecko"));
      const auto repeated = EngineSettingsScope::activate(file, QStringLiteral("gecko"));
      CHECK(repeated.error.isEmpty() && !repeated.saved && !repeated.restored);
    }
    CHECK(read(config, QStringLiteral("appearance/theme")) == QStringLiteral("dark"));
    CHECK(read(config, QStringLiteral("i18n/language")) == QStringLiteral("tr"));
    CHECK(read(config, QStringLiteral("audioEffects/web/equalizer/band3")).toDouble() == 3.5);
    CHECK(read(config, QStringLiteral("onboarding/completed")).toBool());
    CHECK(read(config, QStringLiteral("songFinder/provider")) == QStringLiteral("fixture"));
    CHECK(read(config, QStringLiteral("browser/passwords/autoLockMs")).toInt() == 1000);
    CHECK(read(config, QStringLiteral("translation/sec_deepl")) == QStringLiteral("legacy-secret"));
    CHECK(!QSettings(EngineSettingsScope::storePath(application, legacy), QSettings::IniFormat)
               .contains(QStringLiteral("translation/sec_deepl")));
    CHECK(read(preferences.path, QStringLiteral("privacy/stripTrackingParameters")).toBool());
    CHECK(read(preferences.path, QStringLiteral("downloads/directory")) == base + QStringLiteral("/downloads"));
    CHECK(read(preferences.path, QStringLiteral("bookmarks/urls")).toStringList() == QStringList{QStringLiteral("https://example.com/")});
    CHECK(read(preferences.path, QStringLiteral("history/entries")) == QStringLiteral("history-fixture"));
    std::cout << "PASS " << legacy.toStdString() << " settings migrate to Gecko without losing user data\n";

    // If Gecko already has a store, restore it while archiving the live legacy
    // values and preserving global preferences/secrets.
    write(config, QString::fromLatin1(EngineSettingsScope::kOwnerKey), legacy);
    write(EngineSettingsScope::storePath(application, QStringLiteral("gecko")),
          QStringLiteral("appearance/theme"), QStringLiteral("light"));
    const auto restored = EngineSettingsScope::activate(application, QStringLiteral("gecko"));
    CHECK(restored.error.isEmpty() && restored.saved && restored.restored && !restored.inherited);
    CHECK(read(config, QStringLiteral("appearance/theme")) == QStringLiteral("light"));
    CHECK(read(config, QStringLiteral("translation/sec_deepl")) == QStringLiteral("legacy-secret"));
    CHECK(read(config, QStringLiteral("onboarding/completed")).toBool());
  }
  // Only the obsolete engine preference is retired.
  QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, root.path() + QStringLiteral("/choice"));
  QSettings choice(QString::fromLatin1(dalinira::application_identity::kOrganizationName),
                   QString::fromLatin1(dalinira::application_identity::kApplicationName));
  choice.setValue(QStringLiteral("browser/engine"), QStringLiteral(" WebKit "));
  choice.setValue(QStringLiteral("appearance/theme"), QStringLiteral("dark"));
  choice.sync();
  CHECK(dalinira::engine::EngineResolver::retireStoredEngineChoice() == QStringLiteral("webkit"));
  choice.sync();
  CHECK(!choice.contains(QStringLiteral("browser/engine")));
  CHECK(choice.value(QStringLiteral("appearance/theme")) == QStringLiteral("dark"));
  CHECK(dalinira::engine::EngineResolver::retireStoredEngineChoice().isEmpty());
  std::cout << "PASS existing Gecko store and obsolete choice migration\n";
  return 0;
}
