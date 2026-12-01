#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include "site_protection_settings.h"

namespace dalinira::privacy {

// Work only with the immutable snapshot captured on the owning UI thread.
// A pause exempts the site override; it never changes the browser-wide policy.
inline bool siteCookiePolicyActive(const SiteProtectionPolicy &policy, qint64 now) {
  return !policy.whitelisted && policy.temporaryDisabledUntil <= now;
}

inline QString cookiePolicyForRequest(const QHash<QString, SiteProtectionPolicy> &policies,
                                     bool protection, const QString &global,
                                     const QString &host, qint64 now) {
  if (protection) {
    const auto policy = SiteProtectionSettings::findSitePolicy(host, policies);
    // "global" stops at the browser-wide setting (never at a parent's rule).
    if (policy && siteCookiePolicyActive(*policy, now) && policy->cookiePolicy != QLatin1String("global"))
      return policy->cookiePolicy;
  }
  return global;
}

inline QJsonArray cookieSitePolicySnapshot(const QHash<QString, SiteProtectionPolicy> &policies,
                                          bool protection, qint64 now) {
  QJsonArray sites;
  if (!protection) return sites;
  for (auto it = policies.cbegin(); it != policies.cend(); ++it) {
    // Keep an explicit global entry: dropping a paused/whitelisted child
    // would incorrectly expose its restrictive or permissive parent rule.
    sites.append(QJsonObject{{"host", it.key()}, {"policy", siteCookiePolicyActive(it.value(), now)
        ? it.value().cookiePolicy : QStringLiteral("global")}});
  }
  return sites;
}

}  // namespace dalinira::privacy
