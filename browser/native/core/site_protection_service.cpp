#include "site_protection_service.h"

#include <QDateTime>
#include <QHostAddress>

SiteProtectionService::SiteProtectionService(const QString &dataDirectory, QObject *parent)
    : QObject(parent),
      settings_(new SiteProtectionSettings(dataDirectory, this)) {
  pauseExpiry_.setSingleShot(true);
  connect(&pauseExpiry_, &QTimer::timeout, this, &SiteProtectionService::publishPolicy);
  connect(settings_, &SiteProtectionSettings::settingsChanged, this, &SiteProtectionService::publishPolicy);
  connect(settings_, &SiteProtectionSettings::sitePolicyChanged, this, [this](const QString &host) {
    if (settings_->autoReload()) emit siteAutoReloadRequested(host);
  });
  connect(settings_, &SiteProtectionSettings::protectionEnabledChanged, this, [this] {
    if (settings_->autoReload()) emit autoReloadRequested();
  });
  publishPolicy();
}

void SiteProtectionService::publishPolicy() {
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  qint64 next = 0;
  const auto policies = settings_->sitePolicies();
  for (const auto &policy : policies) {
    const qint64 expiry = policy.temporaryDisabledUntil;
    if (expiry > now && (next == 0 || expiry < next)) next = expiry;
  }
  if (next) pauseExpiry_.start(static_cast<int>(qMin<qint64>(next - now + 1, 24 * 3600 * 1000)));
  else pauseExpiry_.stop();
  emit privacyPolicyChanged();
}

bool SiteProtectionService::allowsPageScripts(const QUrl &pageUrl) const {
  const SiteProtectionPolicy policy = settings_->sitePolicy(pageUrl.host());
  return !settings_->protectionEnabled() || policy.whitelisted || !policy.blockScripts ||
         policy.temporaryDisabledUntil > QDateTime::currentMSecsSinceEpoch();
}

SiteProtectionService::NavigationDecision SiteProtectionService::decideRequest(
    const QUrl &url, const QUrl &firstParty, const QString &destination, const QString &method) {
  if (!settings_->protectionEnabled() || !url.isValid() || url.host().isEmpty() ||
      (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) return {};

  const QString host = url.host().toLower();
  const SiteProtectionPolicy target = settings_->sitePolicy(host);
  const SiteProtectionPolicy policy = firstParty.host().isEmpty() ? target : settings_->sitePolicy(firstParty.host());
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (policy.whitelisted || target.whitelisted || policy.temporaryDisabledUntil > now) return {};
  const bool navigation = destination == QLatin1String("document") && method.compare(QLatin1String("GET"), Qt::CaseInsensitive) == 0;
  if (destination == QLatin1String("script") && policy.blockScripts) return {true, {}};

  QUrl result = url;
  if (navigation && stripTrackingEnabled_ && policy.trackerProtection && target.trackerProtection)
    stripTrackingParameters(result);
  const bool local = host == QLatin1String("localhost") || host.endsWith(QLatin1String(".local")) ||
      host.endsWith(QLatin1String(".test")) || host.endsWith(QLatin1String(".invalid")) ||
      host.endsWith(QLatin1String(".onion")) || !QHostAddress(host).isNull();
  const bool httpsExempt = policy.exemptHttps || target.exemptHttps;
  if (url.scheme() == QLatin1String("http") && !local && !httpsExempt) {
    if (policy.upgradeHttps) {
      result.setScheme(QStringLiteral("https"));
    } else if (navigation && url.port(80) == 80 && settings_->httpsByDefault()) {
      const auto pending = httpsUpgrades_.constFind(host);
      if (pending != httpsUpgrades_.constEnd() && now - pending->second < 10000) {
        httpsUpgrades_.remove(host);
        httpsFallbackHosts_.insert(host);
      } else if (!httpsFallbackHosts_.contains(host)) {
        httpsUpgrades_.insert(host, {result, now});
        result.setScheme(QStringLiteral("https"));
        result.setPort(-1);
      }
    }
  }
  return {false, result == url ? QUrl{} : result};
}

QUrl SiteProtectionService::httpsUpgradeFallback(const QUrl &failedUrl) {
  const QString host = failedUrl.host().toLower();
  const auto pending = httpsUpgrades_.constFind(host);
  if (pending == httpsUpgrades_.constEnd() ||
      QDateTime::currentMSecsSinceEpoch() - pending->second > 60000) return {};
  const QUrl original = pending->first;
  httpsUpgrades_.remove(host);
  httpsFallbackHosts_.insert(host);
  return original;
}

void SiteProtectionService::noteHttpsLoadSucceeded(const QUrl &url) {
  if (url.scheme() == QLatin1String("https")) httpsUpgrades_.remove(url.host().toLower());
}

void SiteProtectionService::registerTab(quint64 id, const QUrl &url) {
  if (id) tabs_.insert(id, SiteProtectionSettings::normalizeSiteHost(url.host()));
}

void SiteProtectionService::updateTabUrl(quint64 id, const QUrl &url) {
  registerTab(id, url);
}

void SiteProtectionService::unregisterTab(quint64 id) {
  const QString host = tabs_.take(id);
  if (!host.isEmpty() && !tabs_.values().contains(host)) emit siteClosed(host);
}

bool SiteProtectionService::stripTrackingParameters(QUrl &url) {
  if (!url.hasQuery()) return false;
  // Keep untouched query components byte-for-byte: decoding/re-encoding can
  // invalidate signatures and change the meaning of encoded delimiters.
  const QStringList items = url.query(QUrl::FullyEncoded).split(QLatin1Char('&'));
  QStringList kept;
  bool changed = false;
  // Brave's query-filter list (brave-core query_filter.cc), plus mc_cid and
  // _hsmi; names are compared lower-cased.
  static const QSet<QString> trackingKeys = {
      QStringLiteral("__hsfp"), QStringLiteral("__hssc"), QStringLiteral("__hstc"), QStringLiteral("__s"),
      QStringLiteral("_bhlid"), QStringLiteral("_branch_match_id"), QStringLiteral("_branch_referrer"),
      QStringLiteral("_gl"), QStringLiteral("_hsenc"), QStringLiteral("_hsmi"), QStringLiteral("_kx"),
      QStringLiteral("_openstat"), QStringLiteral("at_recipient_id"), QStringLiteral("at_recipient_list"),
      QStringLiteral("bbeml"), QStringLiteral("bsft_clkid"), QStringLiteral("bsft_uid"), QStringLiteral("dclid"),
      QStringLiteral("et_rid"), QStringLiteral("fb_action_ids"), QStringLiteral("fb_comment_id"),
      QStringLiteral("fbclid"), QStringLiteral("gbraid"), QStringLiteral("gclid"), QStringLiteral("guce_referrer"),
      QStringLiteral("guce_referrer_sig"), QStringLiteral("hsctatracking"), QStringLiteral("igshid"),
      QStringLiteral("irclickid"), QStringLiteral("mc_cid"), QStringLiteral("mc_eid"), QStringLiteral("mkt_tok"),
      QStringLiteral("ml_subscriber"), QStringLiteral("ml_subscriber_hash"), QStringLiteral("msclkid"),
      QStringLiteral("mtm_cid"), QStringLiteral("oft_c"), QStringLiteral("oft_ck"), QStringLiteral("oft_d"),
      QStringLiteral("oft_id"), QStringLiteral("oft_ids"), QStringLiteral("oft_k"), QStringLiteral("oft_lk"),
      QStringLiteral("oft_sk"), QStringLiteral("oly_anon_id"), QStringLiteral("oly_enc_id"),
      QStringLiteral("pk_cid"), QStringLiteral("rb_clickid"), QStringLiteral("s_cid"),
      QStringLiteral("sc_customer"), QStringLiteral("sc_eh"), QStringLiteral("sc_uid"), QStringLiteral("srsltid"),
      QStringLiteral("ss_email_id"), QStringLiteral("twclid"), QStringLiteral("unicorn_click_id"),
      QStringLiteral("vero_conv"), QStringLiteral("vero_id"), QStringLiteral("vgo_ee"), QStringLiteral("wbraid"),
      QStringLiteral("wickedid"), QStringLiteral("yclid"), QStringLiteral("ymclid"), QStringLiteral("ysclid")};
  // Marketo unsubscribe links need their token (Brave keeps it there too).
  const bool unsubscribe = url.path().contains(QLatin1String("unsubscribe"), Qt::CaseInsensitive);
  for (const QString &item : items) {
    const QString key = QUrl::fromPercentEncoding(item.section(QLatin1Char('='), 0, 0).toUtf8()).toLower();
    // Signed/authentication navigations must retain their complete query.
    if (key == QLatin1String("sig") || key == QLatin1String("signature") ||
        key == QLatin1String("token") || key == QLatin1String("state") ||
        key.startsWith(QLatin1String("x-amz-")) || key.startsWith(QLatin1String("x-goog-"))) return false;
    const bool tracking = (trackingKeys.contains(key) && !(unsubscribe && key == QLatin1String("mkt_tok"))) ||
                          key.startsWith(QLatin1String("utm_"));
    if (tracking) changed = true;
    else kept.append(item);
  }
  if (changed) url.setQuery(kept.isEmpty() ? QString() : kept.join(QLatin1Char('&')), QUrl::StrictMode);
  return changed;
}
