#include "core/site_protection_service.h"
#include "core/tracker_stats_store.h"

#include <QCoreApplication>
#include <QDate>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <cassert>

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QTemporaryDir directory;
  assert(directory.isValid());

  QSettings legacy(directory.filePath(QStringLiteral("adblock-settings.ini")), QSettings::IniFormat);
  legacy.setValue(QStringLiteral("blocker/fingerprintProtection"), false);
  legacy.setValue(QStringLiteral("blocker/autoReload"), false);
  legacy.setValue(QStringLiteral("blocker/sites/example.com"), QJsonObject{
      {"blockScripts", true}, {"upgradeHttps", true}, {"cookiePolicy", "block_all"}, {"forgetOnClose", true}});
  legacy.setValue(QStringLiteral("blocker/sites/exempt.example"), QJsonObject{
      {"whitelisted", true}, {"blockScripts", true}, {"upgradeHttps", true}, {"cookiePolicy", "block_all"}});
  legacy.setValue(QStringLiteral("blocker/sites/compatibility.example"),
                  QJsonObject{{"cookiePolicy", "third_party"}});
  legacy.sync();

  {
    SiteProtectionService service(directory.path());
    assert(!service.settings()->fingerprintProtection());
    assert(!service.settings()->autoReload());
    assert(!service.allowsPageScripts(QUrl(QStringLiteral("https://sub.example.com/"))));
    const auto script = service.decideRequest(QUrl(QStringLiteral("https://cdn.example.org/script.js")),
        QUrl(QStringLiteral("https://sub.example.com/")), QStringLiteral("script"), QStringLiteral("GET"));
    assert(script.block);
    const auto upgradeByPolicy = service.decideRequest(QUrl(QStringLiteral("http://example.com/pixel")),
        QUrl(QStringLiteral("http://example.com/")), QStringLiteral("image"), QStringLiteral("GET"));
    assert(upgradeByPolicy.redirect == QUrl(QStringLiteral("https://example.com/pixel")));
    assert(service.settings()->sitePolicy(QStringLiteral("sub.example.com")).cookiePolicy == QLatin1String("block_all"));

    const QUrl exempt(QStringLiteral("http://exempt.example/"));
    assert(service.allowsPageScripts(exempt));
    const auto beforeExemptionChange = service.decideRequest(exempt, {}, QStringLiteral("document"), QStringLiteral("GET"));
    assert(!beforeExemptionChange.block && beforeExemptionChange.redirect.isEmpty());
    auto exemptPolicy = service.settings()->sitePolicy(exempt.host());
    assert(exemptPolicy.whitelisted);
    exemptPolicy.whitelisted = false;
    service.settings()->setSitePolicy(exempt.host(), exemptPolicy);
    assert(!service.allowsPageScripts(exempt));
    assert(service.decideRequest(exempt, {}, QStringLiteral("document"), QStringLiteral("GET")).redirect.scheme()
           == QLatin1String("https"));
    for (const QString &choice : {QStringLiteral("allow_all"), QStringLiteral("global"), QStringLiteral("block_all")}) {
      auto updated = service.settings()->sitePolicy(exempt.host());
      updated.cookiePolicy = choice;
      service.settings()->setSitePolicy(exempt.host(), updated);
      const auto saved = service.settings()->sitePolicy(exempt.host());
      assert(saved.cookiePolicy == choice && !saved.whitelisted && saved.blockScripts && saved.upgradeHttps);
    }
    const QString compatibilityHost = QStringLiteral("compatibility.example");
    auto compatibilityPolicy = service.settings()->sitePolicy(compatibilityHost);
    assert(compatibilityPolicy.cookiePolicy == QLatin1String("third_party"));
    compatibilityPolicy.forgetOnClose = true;
    service.settings()->setSitePolicy(compatibilityHost, compatibilityPolicy);

    auto ordinaryScript = service.decideRequest(QUrl(QStringLiteral("https://cdn.example.org/ad.js")),
        QUrl(QStringLiteral("https://example.net/")), QStringLiteral("script"), QStringLiteral("GET"));
    assert(!ordinaryScript.block && ordinaryScript.redirect.isEmpty());

    const QUrl tracking(QStringLiteral("http://example.net/path?id=1&utm_source=tracker"));
    const auto request = service.decideRequest(tracking, {}, QStringLiteral("document"), QStringLiteral("GET"));
    assert(request.redirect == QUrl(QStringLiteral("https://example.net/path?id=1")));
    assert(service.httpsUpgradeFallback(request.redirect) == QUrl(QStringLiteral("http://example.net/path?id=1")));

    const QUrl signedUrl(QStringLiteral("https://example.net/path?token=fixture&utm_source=email"));
    assert(service.decideRequest(signedUrl, {}, QStringLiteral("document"), QStringLiteral("GET")).redirect.isEmpty());
    assert(service.decideRequest(tracking, {}, QStringLiteral("document"), QStringLiteral("POST")).redirect.isEmpty());

    // Granular per-protection-type exceptions must stay isolated:
    // 1. Tracking exception skips tracking parameter stripping but KEEPS HTTPS upgrade active.
    SiteProtectionPolicy trackingOnlyExempt;
    trackingOnlyExempt.trackerProtection = false;
    service.settings()->setSitePolicy(QStringLiteral("track-exempt.example"), trackingOnlyExempt);
    const auto trackDecision = service.decideRequest(
        QUrl(QStringLiteral("http://track-exempt.example/page?id=1&utm_source=keepme")),
        {}, QStringLiteral("document"), QStringLiteral("GET"));
    assert(!trackDecision.block);
    assert(trackDecision.redirect == QUrl(QStringLiteral("https://track-exempt.example/page?id=1&utm_source=keepme")));

    // 2. HTTPS exception skips HTTP->HTTPS upgrade but KEEPS tracking parameter stripping active.
    SiteProtectionPolicy httpsOnlyExempt;
    httpsOnlyExempt.exemptHttps = true;
    httpsOnlyExempt.exemptFingerprinting = true;
    service.settings()->setSitePolicy(QStringLiteral("https-exempt.example"), httpsOnlyExempt);
    const auto httpsDecision = service.decideRequest(
        QUrl(QStringLiteral("http://https-exempt.example/page?id=2&utm_source=stripme")),
        {}, QStringLiteral("document"), QStringLiteral("GET"));
    assert(!httpsDecision.block);
    assert(httpsDecision.redirect == QUrl(QStringLiteral("http://https-exempt.example/page?id=2")));

    int closes = 0;
    QObject::connect(&service, &SiteProtectionService::siteClosed, &service, [&](const QString &host) {
      assert(host == QLatin1String("example.com"));
      ++closes;
    });
    service.registerTab(1, QUrl(QStringLiteral("https://example.com/")));
    service.registerTab(2, QUrl(QStringLiteral("https://www.example.com/")));
    service.unregisterTab(1);
    assert(closes == 0);
    service.unregisterTab(2);
    assert(closes == 1);

    int reloads = 0;
    QObject::connect(&service, &SiteProtectionService::autoReloadRequested, &service, [&] { ++reloads; });
    QObject::connect(&service, &SiteProtectionService::siteAutoReloadRequested, &service, [&](const QString &host) {
      assert(host == QLatin1String("example.com"));
      ++reloads;
    });
    service.settings()->setProtectionEnabled(false);
    assert(reloads == 0);
    service.settings()->setAutoReload(true);
    assert(reloads == 0);
    service.settings()->setProtectionEnabled(true);
    assert(reloads == 1);
    service.settings()->setFingerprintProtection(true);
    service.settings()->removeSitePolicy(QStringLiteral("example.com"));
    assert(reloads == 2);
  }

  SiteProtectionService reloaded(directory.path());
  assert(reloaded.settings()->autoReload());
  assert(reloaded.settings()->fingerprintProtection());
  assert(reloaded.settings()->sitePolicies().size() == 4);
  const auto restoredTrackEx = reloaded.settings()->sitePolicy(QStringLiteral("track-exempt.example"));
  assert(!restoredTrackEx.trackerProtection && !restoredTrackEx.exemptHttps && !restoredTrackEx.whitelisted);
  const auto restoredHttpsEx = reloaded.settings()->sitePolicy(QStringLiteral("https-exempt.example"));
  assert(restoredHttpsEx.exemptHttps && restoredHttpsEx.exemptFingerprinting && restoredHttpsEx.trackerProtection && !restoredHttpsEx.whitelisted);
  const auto restored = reloaded.settings()->sitePolicy(QStringLiteral("exempt.example"));
  assert(!restored.whitelisted && restored.blockScripts && restored.upgradeHttps);
  assert(restored.cookiePolicy == QLatin1String("block_all"));
  const auto compatible = reloaded.settings()->sitePolicy(QStringLiteral("compatibility.example"));
  assert(compatible.cookiePolicy == QLatin1String("third_party") && compatible.forgetOnClose);
  assert(legacy.value(QStringLiteral("blocker/sites/example.com")).toJsonObject().value("blockScripts").toBool());
  assert(!legacy.value(QStringLiteral("blocker/autoReload")).toBool());
  assert(legacy.value(QStringLiteral("blocker/sites/exempt.example")).toJsonObject().value("whitelisted").toBool());

  // TrackerStatsStore: privacy-preserving real ETP statistics, retention, private mode & isolated reset
  {
    QTemporaryDir statsDir;
    assert(statsDir.isValid());
    const QDate today(2026, 11, 23);

    // Private mode must never persist or record anything.
    {
      TrackerStatsStore priv(statsDir.path(), true);
      assert(!priv.record(QStringLiteral("example.com"), QStringLiteral("trackers"), 5, today));
      assert(!priv.summary(today).hasAnyData());
      assert(!QFileInfo::exists(statsDir.filePath(QStringLiteral("tracker-stats.json"))));
    }

    // Normal profile records genuine categories, rejects invalid inputs, enforces 0600 permissions.
    {
      TrackerStatsStore store(statsDir.path(), false);
      assert(!store.summary(today).hasAnyData());
      assert(!store.record(QStringLiteral("example.com"), QStringLiteral("ublock"), 1, today));
      assert(!store.record(QStringLiteral("example.com"), QStringLiteral("trackers"), 0, today));
      assert(!store.record(QStringLiteral("example.com"), QStringLiteral("trackers"), 1001, today));

      assert(store.record(QStringLiteral("www.news.example.com"), QStringLiteral("trackers"), 3, today));
      assert(store.record(QStringLiteral("news.example.com"), QStringLiteral("trackingCookies"), 2, today));
      assert(store.record(QStringLiteral("social.example.org"), QStringLiteral("socialTrackers"), 4, today.addDays(-3)));
      assert(store.record(QStringLiteral("mine.example.net"), QStringLiteral("cryptominers"), 1, today.addDays(-15)));
      assert(store.record(QStringLiteral("fp.example.net"), QStringLiteral("fingerprinters"), 2, today.addDays(-40)));
      // Older than 90 days must be pruned when recording today's date.
      store.record(QStringLiteral("ancient.example.com"), QStringLiteral("trackers"), 9, today.addDays(-100));
      assert(store.record(QStringLiteral("news.example.com"), QStringLiteral("trackers"), 1, today));

      const auto s = store.summary(today);
      assert(s.hasAnyData());
      assert(s.today == 6);          // 3 + 2 + 1
      assert(s.last7Days == 10);     // 6 + 4
      assert(s.last30Days == 11);    // 10 + 1
      assert(s.totalAllTime == 13);  // 11 + 2 (ancient 100d pruned)
      assert(s.last30DaysByCategory.trackers == 4);
      assert(s.last30DaysByCategory.trackingCookies == 2);
      assert(s.last30DaysByCategory.socialTrackers == 4);
      assert(s.last30DaysByCategory.cryptominers == 1);
      assert(s.last30DaysByCategory.fingerprinters == 0);
      assert(!s.topSites30Days.isEmpty() && s.topSites30Days.first().site == QLatin1String("news.example.com"));
      assert(s.topSites30Days.first().count == 6);

      const QFileInfo fi(store.filePath());
      assert(fi.exists());
      const QFileDevice::Permissions perms = fi.permissions();
      assert((perms & QFileDevice::ReadGroup) == 0 && (perms & QFileDevice::WriteGroup) == 0 &&
             (perms & QFileDevice::ReadOther) == 0 && (perms & QFileDevice::WriteOther) == 0);
    }

    // Reload persistence & reset isolation (must NOT touch sibling profile files).
    QFile sibling(statsDir.filePath(QStringLiteral("browser-preferences.ini")));
    assert(sibling.open(QIODevice::WriteOnly) && sibling.write("keep=true\n") == 10);
    sibling.close();
    {
      TrackerStatsStore reloadedStats(statsDir.path(), false);
      assert(reloadedStats.summary(today).totalAllTime == 13);
      assert(reloadedStats.reset());
      assert(!reloadedStats.summary(today).hasAnyData());
      assert(!QFileInfo::exists(reloadedStats.filePath()));
      assert(QFileInfo::exists(statsDir.filePath(QStringLiteral("browser-preferences.ini"))));
    }
  }
}
