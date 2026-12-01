#pragma once

#include <QRegularExpression>
#include <QSettings>
#include <QString>
#include <QUrl>

namespace dalinira::startup {

inline constexpr auto kRestoreSessionKey = "browser/restoreSession";
inline constexpr auto kNewWindowModeKey = "browser/newWindowMode";
inline constexpr auto kNewWindowCustomUrlKey = "browser/newWindowCustomUrl";
inline constexpr auto kNewTabModeKey = "browser/newTabMode";
inline constexpr auto kNewTabCustomUrlKey = "browser/newTabCustomUrl";

inline constexpr auto kModeHome = "home";
inline constexpr auto kModeBlank = "blank";
inline constexpr auto kModeCustom = "custom";

inline QUrl defaultHomeUrl() {
  return QUrl(QStringLiteral("dalinira://newtab/"));
}

inline QUrl blankPageUrl() {
  return QUrl(QStringLiteral("about:blank"));
}

inline QString normalizeTargetMode(const QString &raw) {
  const QString lower = raw.trimmed().toLower();
  if (lower == QLatin1String(kModeBlank)) return QString::fromLatin1(kModeBlank);
  if (lower == QLatin1String(kModeCustom)) return QString::fromLatin1(kModeCustom);
  return QString::fromLatin1(kModeHome);
}

inline bool validateCustomStartUrl(const QString &rawInput, QUrl *outUrl = nullptr,
                                   QString *errorKey = nullptr) {
  const QString trimmed = rawInput.trimmed();
  if (trimmed.isEmpty()) {
    if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_empty");
    return false;
  }
  if (trimmed.toUtf8().size() > 2048) {
    if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_invalid");
    return false;
  }
  for (const QChar ch : trimmed) {
    if (ch.unicode() < 32 || ch.unicode() == 127) {
      if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_invalid");
      return false;
    }
  }

  // Reject explicit non-HTTP(S) schemes before any https:// prefix normalization
  // so dangerous inputs like javascript:, data:, file:, blob:, vbscript:, about:
  // are never accepted or silently rewritten into hostnames.
  static const QRegularExpression explicitScheme(QStringLiteral("^([a-zA-Z][a-zA-Z0-9+.-]*):"));
  const auto match = explicitScheme.match(trimmed);
  QString candidate = trimmed;
  if (match.hasMatch()) {
    const QString scheme = match.captured(1).toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
      // Distinguish "localhost:8080" (host:port) from an explicit non-web scheme.
      const int colonIdx = trimmed.indexOf(QLatin1Char(':'));
      const QString afterColon = trimmed.mid(colonIdx + 1);
      static const QRegularExpression portPrefix(QStringLiteral("^\\d{1,5}(?:/|$)"));
      if (trimmed.contains(QLatin1String("://")) || !portPrefix.match(afterColon).hasMatch()) {
        if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_invalid_scheme");
        return false;
      }
      candidate = QStringLiteral("https://") + trimmed;
    } else if (!trimmed.startsWith(scheme + QStringLiteral("://"), Qt::CaseInsensitive)) {
      if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_invalid");
      return false;
    }
  } else {
    candidate = QStringLiteral("https://") + trimmed;
  }

  const QUrl parsed(candidate, QUrl::StrictMode);
  const QString scheme = parsed.scheme().toLower();
  const QString host = parsed.host().trimmed();
  const bool validHost = !host.isEmpty() &&
                         (host.contains(QLatin1Char('.')) ||
                          host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0);
  if (!parsed.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")) ||
      !validHost || !parsed.userName().isEmpty() || !parsed.password().isEmpty()) {
    if (errorKey) *errorKey = QStringLiteral("settings.home.custom_url_invalid");
    return false;
  }

  if (outUrl) *outUrl = parsed;
  if (errorKey) errorKey->clear();
  return true;
}

inline QString newWindowMode(const QSettings &settings = QSettings()) {
  return normalizeTargetMode(
      settings.value(QString::fromLatin1(kNewWindowModeKey), QString::fromLatin1(kModeHome)).toString());
}

inline QString newWindowCustomUrl(const QSettings &settings = QSettings()) {
  return settings.value(QString::fromLatin1(kNewWindowCustomUrlKey)).toString().trimmed();
}

inline QString newTabMode(const QSettings &settings = QSettings()) {
  return normalizeTargetMode(
      settings.value(QString::fromLatin1(kNewTabModeKey), QString::fromLatin1(kModeHome)).toString());
}

inline QString newTabCustomUrl(const QSettings &settings = QSettings()) {
  return settings.value(QString::fromLatin1(kNewTabCustomUrlKey)).toString().trimmed();
}

inline QUrl resolveNewWindowUrl(const QSettings &settings = QSettings(), bool incognito = false) {
  if (incognito) return defaultHomeUrl();
  const QString mode = newWindowMode(settings);
  if (mode == QLatin1String(kModeBlank)) return blankPageUrl();
  if (mode == QLatin1String(kModeCustom)) {
    QUrl valid;
    if (validateCustomStartUrl(newWindowCustomUrl(settings), &valid)) return valid;
  }
  return defaultHomeUrl();
}

inline QUrl resolveNewTabUrl(const QSettings &settings = QSettings(), bool incognito = false) {
  if (incognito) return defaultHomeUrl();
  const QString mode = newTabMode(settings);
  if (mode == QLatin1String(kModeBlank)) return blankPageUrl();
  if (mode == QLatin1String(kModeCustom)) {
    QUrl valid;
    if (validateCustomStartUrl(newTabCustomUrl(settings), &valid)) return valid;
  }
  return defaultHomeUrl();
}

inline void restoreHomepageDefaults(QSettings &settings) {
  settings.setValue(QString::fromLatin1(kNewWindowModeKey), QString::fromLatin1(kModeHome));
  settings.remove(QString::fromLatin1(kNewWindowCustomUrlKey));
  settings.setValue(QString::fromLatin1(kNewTabModeKey), QString::fromLatin1(kModeHome));
  settings.remove(QString::fromLatin1(kNewTabCustomUrlKey));
  settings.sync();
}

}  // namespace dalinira::startup
