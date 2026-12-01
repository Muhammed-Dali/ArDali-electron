#pragma once

#include <QString>
#include <optional>

namespace dalinira::engine {

// DaliNira has one browser engine: Mozilla Gecko, run out of process by the
// DaliNira Gecko host. The type stays an enum so engine-scoped data (sessions,
// UI settings, New Tab data) keeps a stable key.
enum class EngineType {
  Gecko
};

// The engine's stable key: the name of its workspace scopes (sessions, UI
// settings, New Tab data).
inline QString engineKey(EngineType) {
  return QStringLiteral("gecko");
}

// The engine a key names, ignoring case and surrounding whitespace; none for
// an empty or unknown key (including the retired "chromium" and "webkit").
inline std::optional<EngineType> parseEngineKey(const QString &key) {
  if (key.trimmed().toLower() == QLatin1String("gecko")) return EngineType::Gecko;
  return std::nullopt;
}

// Keys of the engines earlier DaliNira versions offered. Their stored data
// (sessions, engine-scoped settings) is kept on disk but no longer used.
inline bool isRetiredEngineKey(const QString &key) {
  const QString normalized = key.trimmed().toLower();
  return normalized == QLatin1String("chromium") || normalized == QLatin1String("webkit");
}

inline QString engineTypeName(EngineType) { return QStringLiteral("Gecko"); }
inline QString engineLayoutEngineName(EngineType) { return QStringLiteral("Gecko"); }
inline QString engineJsEngineName(EngineType) { return QStringLiteral("SpiderMonkey"); }

} // namespace dalinira::engine
