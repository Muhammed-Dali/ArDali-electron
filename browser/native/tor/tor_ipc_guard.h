#pragma once

#include <QJsonObject>
#include <QString>

namespace dalinira::tor {

// Qt-side services that can initiate direct host network traffic, access the
// normal user's Lang credential vault, or talk to host D-Bus / portals.
// All of these MUST be blocked in Tor sessions so Tor tabs cannot leak outside
// the isolated Tor network namespace via Qt or IPC.
enum class TorQtService {
  DirectDownloadManager,   // GeneralDownloadManager (QNetworkAccessManager)
  MediaDownloadService,    // MediaDownloadService / yt-dlp
  SearchSuggestions,       // SearchSuggestionService (QNetworkAccessManager)
  TranslationService,      // TranslateService (Google GTX / DeepL / LibreTranslate)
  SongRecognition,         // SongRecognitionService / Pulse (Shazam API)
  NewTabFaviconFetch,      // requestNewTabShortcutFavicon (QNetworkAccessManager)
  LangPasswordVault,       // CredentialVaultManager (normal profile password vault)
  DesktopPortalAndDbus,    // Host D-Bus / xdg-desktop-portal / OpenURI / notifications
  WebAppInstaller,         // web-app-v1 host desktop integration / icon fetch
  BundledExtensions,       // uBlock Origin preinstall / AMO update checks
};

struct TorIpcDecision {
  bool allowed = false;
  QString reason;
};

// Returns true iff `service` may run for the given session mode.
// - Normal DaliNira session (isTorSession == false): true (normal behavior untouched).
// - Tor session (isTorSession == true): false (fail-closed, zero host-side leaks).
bool isQtServiceAllowedForSession(bool isTorSession, TorQtService service, QString *reason = nullptr);

// Evaluates an inbound Gecko-to-Qt IPC message (protocol 3) for a Tor session.
// Blocks every message that would trigger a direct host-side network fetch,
// Lang password vault access, D-Bus/portal call, or extension escalation.
// In non-Tor sessions, returns allowed=true (leaving normal IPC untouched).
TorIpcDecision evaluateGeckoIpcMessageForSession(bool isTorSession, const QJsonObject &message);

// Evaluates an outbound Qt-to-Gecko IPC command for a Tor session.
// Blocks `fill_login`, `manage_extension` (enable/check_update), and `install_extension_update`.
TorIpcDecision evaluateQtToGeckoCommandForSession(bool isTorSession, const QJsonObject &command);

QString torQtServiceName(TorQtService service);

}  // namespace dalinira::tor
