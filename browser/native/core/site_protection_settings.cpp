#include "site_protection_settings.h"
#include "core/engine_settings_scope.h"

#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonObject>
#include <QUrl>
#include <libpsl.h>

namespace {
SiteProtectionPolicy readPolicy(const QJsonObject &object) {
  SiteProtectionPolicy policy;
  policy.trackerProtection = object.value(QStringLiteral("trackerProtection")).toBool(true);
  policy.whitelisted = object.value(QStringLiteral("whitelisted")).toBool();
  policy.exemptHttps = object.value(QStringLiteral("exemptHttps")).toBool();
  policy.exemptFingerprinting = object.value(QStringLiteral("exemptFingerprinting")).toBool();
  policy.temporaryDisabledUntil = object.value(QStringLiteral("temporaryDisabledUntil")).toVariant().toLongLong();
  policy.blockScripts = object.value(QStringLiteral("blockScripts")).toBool();
  policy.blockFingerprinting = object.value(QStringLiteral("blockFingerprinting")).toBool();
  policy.upgradeHttps = object.value(QStringLiteral("upgradeHttps")).toBool();
  policy.forgetOnClose = object.value(QStringLiteral("forgetOnClose")).toBool();
  policy.cookiePolicy = object.value(QStringLiteral("cookiePolicy")).toString(QStringLiteral("global"));
  return policy;
}
}

SiteProtectionSettings::SiteProtectionSettings(const QString &dataDirectory, QObject *parent)
    : QObject(parent),
      settings_(dataDirectory + QStringLiteral("/site-protection.ini"), QSettings::IniFormat) {
  // Read existing preferences during migration. Leave the legacy file intact.
  const QString legacyPath = dataDirectory + QStringLiteral("/adblock-settings.ini");
  const QString geckoSnapshot = dataDirectory + QStringLiteral("/engine-settings/gecko/adblock-settings.ini");
  const QString owner = QSettings(legacyPath, QSettings::IniFormat)
                            .value(QLatin1String(dalinira::core::EngineSettingsScope::kOwnerKey)).toString();
  const bool useSnapshot = !owner.isEmpty() && owner != QLatin1String("gecko") && QFileInfo::exists(geckoSnapshot);
  QSettings legacy(useSnapshot ? geckoSnapshot : legacyPath, QSettings::IniFormat);
  const auto read = [this, &legacy](const QString &key, bool fallback) {
    return settings_.value(key, legacy.value(QStringLiteral("blocker/") + key,
          legacy.value(QStringLiteral("adblock/") + key, fallback))).toBool();
  };
  protectionEnabled_ = read(QStringLiteral("protectionEnabled"), dalinira::privacy::kDefaultSiteProtectionEnabled);
  autoReload_ = read(QStringLiteral("autoReload"), dalinira::privacy::kDefaultSiteProtectionAutoReload);
  httpsByDefault_ = read(QStringLiteral("httpsByDefault"), dalinira::privacy::kDefaultHttpsByDefault);
  fingerprintProtection_ = read(QStringLiteral("fingerprintProtection"), dalinira::privacy::kDefaultFingerprintProtection);
  hidesCookieNotices_ = settings_.value(QStringLiteral("hideCookieNotices"),
      legacy.value(QStringLiteral("blocker/cookieBannerBlocking"),
                   legacy.value(QStringLiteral("adblock/cookieBannerBlocking"), dalinira::privacy::kDefaultHideCookieNotices))).toBool();

  QJsonObject sites = settings_.value(QStringLiteral("sites")).toJsonObject();
  if (!settings_.contains(QStringLiteral("sites"))) {
    for (const QString &group : {QStringLiteral("blocker/sites"), QStringLiteral("adblock/sites")}) {
      legacy.beginGroup(group);
      for (const QString &host : legacy.childKeys()) sites.insert(host, legacy.value(host).toJsonObject());
      legacy.endGroup();
      if (!sites.isEmpty()) break;
    }
  }
  for (auto it = sites.constBegin(); it != sites.constEnd(); ++it) {
    const QString host = normalizeSiteHost(it.key());
    if (!host.isEmpty()) policies_.insert(host, readPolicy(it.value().toObject()));
  }
}

void SiteProtectionSettings::updateSetting(const QString &key, bool value, bool &current) {
  current = value;
  settings_.setValue(key, value);
  settings_.sync();
  QFile::setPermissions(settings_.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  emit settingsChanged();
}

void SiteProtectionSettings::setProtectionEnabled(bool enabled) {
  if (protectionEnabled_ == enabled) return;
  updateSetting(QStringLiteral("protectionEnabled"), enabled, protectionEnabled_);
  emit protectionEnabledChanged(enabled);
}

void SiteProtectionSettings::setAutoReload(bool enabled) {
  if (autoReload_ != enabled) updateSetting(QStringLiteral("autoReload"), enabled, autoReload_);
}

void SiteProtectionSettings::setHttpsByDefault(bool enabled) {
  if (httpsByDefault_ != enabled) updateSetting(QStringLiteral("httpsByDefault"), enabled, httpsByDefault_);
}

void SiteProtectionSettings::setFingerprintProtection(bool enabled) {
  if (fingerprintProtection_ != enabled)
    updateSetting(QStringLiteral("fingerprintProtection"), enabled, fingerprintProtection_);
}

void SiteProtectionSettings::setHidesCookieNotices(bool enabled) {
  if (hidesCookieNotices_ != enabled)
    updateSetting(QStringLiteral("hideCookieNotices"), enabled, hidesCookieNotices_);
}

void SiteProtectionSettings::saveSites() {
  QJsonObject sites;
  for (auto it = policies_.constBegin(); it != policies_.constEnd(); ++it) {
    const auto &policy = it.value();
    sites.insert(it.key(), QJsonObject{
        {"trackerProtection", policy.trackerProtection},
        {"whitelisted", policy.whitelisted},
        {"exemptHttps", policy.exemptHttps},
        {"exemptFingerprinting", policy.exemptFingerprinting},
        {"temporaryDisabledUntil", policy.temporaryDisabledUntil},
        {"blockScripts", policy.blockScripts},
        {"blockFingerprinting", policy.blockFingerprinting},
        {"upgradeHttps", policy.upgradeHttps},
        {"forgetOnClose", policy.forgetOnClose},
        {"cookiePolicy", policy.cookiePolicy}});
  }
  settings_.setValue(QStringLiteral("sites"), sites);
  settings_.sync();
  QFile::setPermissions(settings_.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  emit settingsChanged();
}

void SiteProtectionSettings::setSitePolicy(const QString &rawHost, const SiteProtectionPolicy &policy) {
  const QString host = normalizeSiteHost(rawHost);
  if (host.isEmpty()) return;
  policies_.insert(host, policy);
  saveSites();
  emit sitePolicyChanged(host);
}

void SiteProtectionSettings::removeSitePolicy(const QString &rawHost) {
  const QString host = normalizeSiteHost(rawHost);
  if (policies_.remove(host) == 0) return;
  saveSites();
  emit sitePolicyChanged(host);
}

QString SiteProtectionSettings::normalizeSiteHost(const QString &host) {
  const QString input = host.trimmed();
  if (input.isEmpty() || input.size() > 2048) return {};
  const QHostAddress directAddress(input);
  if (!directAddress.isNull()) return directAddress.toString();
  QUrl url(input.contains(QStringLiteral("://")) ? input : QStringLiteral("https://") + input,
           QUrl::StrictMode);
  if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https")) ||
      !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() ||
      (!url.path().isEmpty() && url.path() != QLatin1String("/"))) return {};
  const QHostAddress address(url.host());
  if (!address.isNull()) return address.toString();
  QString clean = QString::fromLatin1(QUrl::toAce(url.host())).toLower();
  if (clean.endsWith(QLatin1Char('.'))) clean.chop(1);
  if (clean.startsWith(QStringLiteral("www."))) clean.remove(0, 4);
  if (clean.isEmpty() || clean.size() > 253 || clean.contains(QStringLiteral(".."))) return {};
  if (psl_is_public_suffix(psl_builtin(), clean.toUtf8().constData())) return {};
  return clean;
}

std::optional<SiteProtectionPolicy> SiteProtectionSettings::findSitePolicy(const QString &rawHost, const QHash<QString, SiteProtectionPolicy> &policies) {
  QString candidate = normalizeSiteHost(rawHost);
  if (candidate.isEmpty()) return std::nullopt;
  const bool address = !QHostAddress(candidate).isNull();
  while (!candidate.isEmpty()) {
    const auto it = policies.constFind(candidate);
    if (it != policies.constEnd()) return it.value();
    if (address) break; // Never walk DNS parents of an IP literal.
    const int dot = candidate.indexOf(QLatin1Char('.'));
    if (dot < 0 || psl_is_public_suffix(psl_builtin(), candidate.mid(dot + 1).toUtf8().constData())) break;
    candidate.remove(0, dot + 1);
  }
  return std::nullopt;
}

SiteProtectionPolicy SiteProtectionSettings::sitePolicy(const QString &rawHost) const {
  return findSitePolicy(rawHost, policies_).value_or(SiteProtectionPolicy{});
}

