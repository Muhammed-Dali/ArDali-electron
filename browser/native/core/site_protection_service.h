#pragma once

#include "core/site_protection_settings.h"

#include <QHash>
#include <QSet>
#include <QTimer>
#include <QUrl>

class SiteProtectionService final : public QObject {
  Q_OBJECT

 public:
  explicit SiteProtectionService(const QString &dataDirectory, QObject *parent = nullptr);
  SiteProtectionSettings *settings() const { return settings_; }
  bool allowsPageScripts(const QUrl &pageUrl) const;
  void setTrackingParameterStrippingEnabled(bool enabled) { stripTrackingEnabled_ = enabled; }

  struct NavigationDecision {
    bool block = false;
    QUrl redirect;
  };
  NavigationDecision decideRequest(const QUrl &url, const QUrl &firstParty,
                                   const QString &destination, const QString &method);
  QUrl httpsUpgradeFallback(const QUrl &failedUrl);
  void noteHttpsLoadSucceeded(const QUrl &url);

  void registerTab(quint64 id, const QUrl &url);
  void updateTabUrl(quint64 id, const QUrl &url);
  void unregisterTab(quint64 id);

 signals:
  void privacyPolicyChanged();
  void siteClosed(const QString &host);
  void autoReloadRequested();
  void siteAutoReloadRequested(const QString &host);

 private:
  static bool stripTrackingParameters(QUrl &url);
  void publishPolicy();

  SiteProtectionSettings *settings_;
  bool stripTrackingEnabled_ = true;
  QHash<quint64, QString> tabs_;
  QTimer pauseExpiry_;
  QHash<QString, QPair<QUrl, qint64>> httpsUpgrades_;
  QSet<QString> httpsFallbackHosts_;
};
