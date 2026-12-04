#include "tor/tor_ipc_guard.h"

#include <QSet>

namespace dalinira::tor {

QString torQtServiceName(TorQtService service) {
  switch (service) {
    case TorQtService::DirectDownloadManager: return QStringLiteral("DirectDownloadManager");
    case TorQtService::MediaDownloadService: return QStringLiteral("MediaDownloadService");
    case TorQtService::SearchSuggestions: return QStringLiteral("SearchSuggestions");
    case TorQtService::TranslationService: return QStringLiteral("TranslationService");
    case TorQtService::SongRecognition: return QStringLiteral("SongRecognition");
    case TorQtService::NewTabFaviconFetch: return QStringLiteral("NewTabFaviconFetch");
    case TorQtService::LangPasswordVault: return QStringLiteral("LangPasswordVault");
    case TorQtService::DesktopPortalAndDbus: return QStringLiteral("DesktopPortalAndDbus");
    case TorQtService::WebAppInstaller: return QStringLiteral("WebAppInstaller");
    case TorQtService::BundledExtensions: return QStringLiteral("BundledExtensions");
  }
  return QStringLiteral("UnknownService");
}

bool isQtServiceAllowedForSession(bool isTorSession, TorQtService service, QString *reason) {
  if (!isTorSession) return true;
  if (reason) {
    *reason = QStringLiteral("Qt service %1 is blocked in Tor sessions to prevent direct network, IPC, or profile leakage")
                  .arg(torQtServiceName(service));
  }
  return false;
}

TorIpcDecision evaluateGeckoIpcMessageForSession(bool isTorSession, const QJsonObject &message) {
  if (!isTorSession) return {true, {}};

  const QString type = message.value(QStringLiteral("type")).toString();
  if (type.isEmpty()) {
    return {false, QStringLiteral("Tor IPC refused message with missing type")};
  }

  // Explicit high-risk blocklist (indirect host network, D-Bus/portal, vault,
  // or desktop integration leaks).
  if (type == QLatin1String("download-request")) {
    return {false, QStringLiteral("Tor IPC blocked download-request (Qt GeneralDownloadManager would bypass Tor)")};
  }
  if (type == QLatin1String("permission-request")) {
    return {false, QStringLiteral("Tor IPC blocked permission-request (prevents host geolocation/D-Bus notification leaks)")};
  }
  if (type == QLatin1String("web-app")) {
    return {false, QStringLiteral("Tor IPC blocked web-app manifest event in Tor session")};
  }
  if (type == QLatin1String("login-submitted") || type == QLatin1String("login-form-detected") ||
      type == QLatin1String("login-field-focus")) {
    return {false, QStringLiteral("Tor IPC blocked %1 (normal Lang password vault must never touch Tor sessions)").arg(type)};
  }
  if (type == QLatin1String("extension-update")) {
    return {false, QStringLiteral("Tor IPC blocked extension-update notice in Tor session")};
  }
  if (type == QLatin1String("new-tab-suggestions-request") || type == QLatin1String("translation-request") ||
      type == QLatin1String("open-external-uri")) {
    return {false, QStringLiteral("Tor IPC blocked indirect host network trigger: %1").arg(type)};
  }

  // Strict allowlist of safe UI/navigation/presentation events (default deny!).
  // Note: `favicon` is allowed ONLY as in-band sanitized PNG bytes fetched
  // inside the jailed Tor Gecko process (never a Qt HTTP fetch).
  static const QSet<QString> kAllowedInbound = {
      QStringLiteral("hello"),
      QStringLiteral("reply"),
      QStringLiteral("tab-state"),
      QStringLiteral("tab-created"),
      QStringLiteral("tab-closed"),
      QStringLiteral("tab-crashed"),
      QStringLiteral("tab-moved"),
      QStringLiteral("load-finished"),
      QStringLiteral("window-tagged"),
      QStringLiteral("window-closed"),
      QStringLiteral("favicon"),
      QStringLiteral("find-result"),
      QStringLiteral("context-menu"),
      QStringLiteral("fullscreen"),
      QStringLiteral("download-blocked"),
      QStringLiteral("permission-cancelled"),
      QStringLiteral("extension-state"),
      QStringLiteral("extensions-list"),
      QStringLiteral("shortcut"),
  };

  if (kAllowedInbound.contains(type)) {
    return {true, {}};
  }
  return {false, QStringLiteral("Tor IPC default-denied unrecognized inbound event type: %1").arg(type)};
}

TorIpcDecision evaluateQtToGeckoCommandForSession(bool isTorSession, const QJsonObject &command) {
  if (!isTorSession) return {true, {}};

  const QString type = command.value(QStringLiteral("type")).toString();
  if (type.isEmpty()) {
    return {false, QStringLiteral("Tor IPC refused command with missing type")};
  }
  if (type == QLatin1String("fill_login")) {
    return {false, QStringLiteral("Tor IPC blocked fill_login (normal Lang password vault must never touch Tor sessions)")};
  }
  if (type == QLatin1String("install_extension_update") || type == QLatin1String("manage_extension") ||
      type == QLatin1String("set_extension_state")) {
    return {false, QStringLiteral("Tor IPC blocked extension modification command in Tor session: %1").arg(type)};
  }
  if (type == QLatin1String("internal_suggestions")) {
    return {false, QStringLiteral("Tor IPC blocked internal_suggestions in Tor session")};
  }
  return {true, {}};
}

}  // namespace dalinira::tor
