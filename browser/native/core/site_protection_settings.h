#pragma once

#include <QHash>
#include <QObject>
#include <QSettings>
#include <optional>

#include "core/privacy_defaults.h"

struct SiteProtectionPolicy {
  bool trackerProtection = true;
  bool whitelisted = false;
  bool exemptHttps = false;
  bool exemptFingerprinting = false;
  qint64 temporaryDisabledUntil = 0;
  bool blockScripts = false;
  bool blockFingerprinting = false;
  bool upgradeHttps = false;
  bool forgetOnClose = false;
  QString cookiePolicy = QStringLiteral("global");
};

class SiteProtectionSettings final : public QObject {
  Q_OBJECT

 public:
  explicit SiteProtectionSettings(const QString &dataDirectory, QObject *parent = nullptr);

  bool protectionEnabled() const { return protectionEnabled_; }
  void setProtectionEnabled(bool enabled);
  bool autoReload() const { return autoReload_; }
  void setAutoReload(bool enabled);
  bool httpsByDefault() const { return httpsByDefault_; }
  void setHttpsByDefault(bool enabled);
  bool fingerprintProtection() const { return fingerprintProtection_; }
  void setFingerprintProtection(bool enabled);
  bool hidesCookieNotices() const { return hidesCookieNotices_; }
  void setHidesCookieNotices(bool enabled);

  static QString normalizeSiteHost(const QString &host);
  static std::optional<SiteProtectionPolicy> findSitePolicy(
      const QString &host, const QHash<QString, SiteProtectionPolicy> &policies);
  QHash<QString, SiteProtectionPolicy> sitePolicies() const { return policies_; }
  SiteProtectionPolicy sitePolicy(const QString &host) const;
  void setSitePolicy(const QString &host, const SiteProtectionPolicy &policy);
  void removeSitePolicy(const QString &host);

 signals:
  void settingsChanged();
  void protectionEnabledChanged(bool enabled);
  void sitePolicyChanged(const QString &host);

 private:
  void updateSetting(const QString &key, bool value, bool &current);
  void saveSites();
  QSettings settings_;
  QHash<QString, SiteProtectionPolicy> policies_;
  bool protectionEnabled_ = dalinira::privacy::kDefaultSiteProtectionEnabled;
  bool autoReload_ = dalinira::privacy::kDefaultSiteProtectionAutoReload;
  bool httpsByDefault_ = dalinira::privacy::kDefaultHttpsByDefault;
  bool fingerprintProtection_ = dalinira::privacy::kDefaultFingerprintProtection;
  bool hidesCookieNotices_ = dalinira::privacy::kDefaultHideCookieNotices;
};
