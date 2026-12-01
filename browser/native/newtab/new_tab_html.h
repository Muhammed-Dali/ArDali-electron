#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QtGlobal>
#include <QUrl>

QString searchEnginePlaceholder(const QString &engine);

enum class NewTabTransport { Legacy, GeckoDocument };

QString newTabHtml(const QString &defaultEngine,
                   const QJsonArray &frequentSites = {},
                   const QJsonArray &bookmarks = {},
                   int recentDownloadCount = 0,
                   bool showDownloadsCard = false,
                   const QString &managedBackgroundCapability = QString{},
                   NewTabTransport transport = NewTabTransport::Legacy);
QString incognitoNewTabHtml(const QString &defaultEngine);
QString newTabTopSitesUpdateScript(const QJsonArray &frequentSites,
                                   const QJsonArray &bookmarks);
QString newTabDownloadCountScript(int count);
QString newTabCardSettingsUpdateScript(bool showDownloadsCard);

struct NewTabCardSettings {
  bool showDownloads = true;
};
NewTabCardSettings storedNewTabCardSettings();
void storeNewTabCardSettings(const NewTabCardSettings &settings);
// A New Tab customization value kept by DaliNira for the selected engine
// (the page's own storage is not available on every engine). Only known keys
// with valid values are stored; frequentPanelOpacity/frequentIconOpacity are
// the same values as Settings › Appearance.
bool storeNewTabVisualSetting(const QString &key, const QString &value);
// The stored values of those keys (opacities excluded: the appearance
// config sends them as panelOpacity/iconOpacity), typed, only those set.
QJsonObject storedNewTabVisualSettings();
QString newTabBackgroundStateUpdateScript(bool available, quint64 revision);
QString newTabBackgroundResultScript(bool ok, const QString &message,
                                     bool available, quint64 revision,
                                     bool selectCustom);
QString adultBlockedWarningHtml();
