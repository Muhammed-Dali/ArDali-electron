// DaliNira Tor F4 anonymity prefs, RFP non-randomization, SIGNAL NEWNYM rate-limit,
// and full New Identity lifecycle verification (zero external network traffic).
#include "tor/tor_gecko_controller.h"
#include "tor/tor_gecko_profile.h"
#include "tor/tor_network_jail.h"
#include "tor/tor_session_manager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>

#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using namespace dalinira::tor;

#define CHECK(cond)                                                                           \
  do {                                                                                        \
    if (!(cond)) {                                                                            \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl;       \
      return 1;                                                                               \
    }                                                                                         \
  } while (false)

namespace {

bool waitUntil(const std::function<bool()> &pred, int timeoutMs = 8000) {
  QElapsedTimer t;
  t.start();
  while (!pred()) {
    if (t.elapsed() > timeoutMs) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(10);
  }
  return true;
}

bool makeDir0700(const QString &path) {
  const QByteArray enc = QFile::encodeName(path);
  return ::mkdir(enc.constData(), 0700) == 0 && ::chmod(enc.constData(), 0700) == 0;
}

int testF4ProfileAnonymityPrefs(const QString &base) {
  const QString torProf = base + QStringLiteral("/f4-tor-prof");
  TorGeckoProfileConfig cfg;
  cfg.profileDirectory = torProf;
  cfg.jailedSocksSocketPath = QStringLiteral("/run/tor-socks/socks.sock");
  cfg.updatePolicyFile = QStringLiteral("/tmp/policies.json");

  QString err;
  CHECK(prepareTorGeckoProfile(cfg, &err));
  QFile f(torProf + QStringLiteral("/user.js"));
  CHECK(f.open(QIODevice::ReadOnly));
  const QByteArray js = f.readAll();

  // Uniform RFP & Letterboxing (NO random FPP overrides!)
  CHECK(js.contains("user_pref(\"privacy.resistFingerprinting\", true);"));
  CHECK(js.contains("user_pref(\"privacy.resistFingerprinting.pbmode\", true);"));
  CHECK(js.contains("user_pref(\"privacy.resistFingerprinting.letterboxing\", true);"));
  CHECK(js.contains("user_pref(\"privacy.resistFingerprinting.block_mozAddonManager\", true);"));
  CHECK(js.contains("user_pref(\"privacy.resistFingerprinting.exemptedDomains\", \"\");"));
  CHECK(js.contains("user_pref(\"privacy.fingerprintingProtection\", false);"));
  CHECK(js.contains("user_pref(\"privacy.fingerprintingProtection.pbmode\", false);"));
  CHECK(js.contains("user_pref(\"privacy.fingerprintingProtection.overrides\", \"\");"));
  CHECK(!js.contains("CanvasRandomization"));
  CHECK(!js.contains("WebGLRandomization"));

  // Locale, WebGL, hardware surface, fonts
  CHECK(js.contains("user_pref(\"privacy.spoof_english\", 2);"));
  CHECK(js.contains("user_pref(\"webgl.enable-debug-renderer-info\", true);"));
  CHECK(js.contains("user_pref(\"webgl.min_capability_mode\", true);"));
  CHECK(js.contains("user_pref(\"dom.gamepad.enabled\", false);"));
  CHECK(js.contains("user_pref(\"dom.battery.enabled\", false);"));
  CHECK(js.contains("user_pref(\"media.webspeech.synth.enabled\", false);"));
  CHECK(js.contains("user_pref(\"layout.css.font-visibility\", 1);"));
  CHECK(js.contains("user_pref(\"layout.css.font-visibility.standard\", 1);"));
  CHECK(js.contains("user_pref(\"layout.css.font-visibility.private\", 1);"));

  // First-party partitioning, proxy connection partitioning, TLS session isolation
  CHECK(js.contains("user_pref(\"network.cookie.cookieBehavior\", 5);"));
  CHECK(js.contains("user_pref(\"privacy.partition.network_state.connection_with_proxy\", true);"));
  CHECK(js.contains("user_pref(\"privacy.partition.bloburl_per_partition_key\", true);"));
  CHECK(js.contains("user_pref(\"privacy.partition.serviceWorkers\", true);"));
  CHECK(js.contains("user_pref(\"network.http.referer.disallowCrossSiteRelaxingDefault\", true);"));
  CHECK(js.contains("user_pref(\"network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation\", true);"));
  CHECK(js.contains("user_pref(\"network.http.referer.hideOnionSource\", true);"));
  CHECK(js.contains("user_pref(\"security.ssl.disable_session_identifiers\", true);"));
  CHECK(js.contains("user_pref(\"security.tls.version.min\", 3);"));
  CHECK(js.contains("user_pref(\"security.tls.version.max\", 4);"));
  CHECK(js.contains("user_pref(\"security.tls.version.enable-deprecated\", false);"));
  CHECK(js.contains("user_pref(\"dom.security.https_only_mode\", true);"));
  CHECK(js.contains("user_pref(\"dom.security.https_only_mode.upgrade_onion\", false);"));

  // No QUIC/HTTP3/WebTransport/EarlyHints/Beacon/Pre-warming
  CHECK(js.contains("user_pref(\"network.http.http3.enable\", false);"));
  CHECK(js.contains("user_pref(\"network.webtransport.enabled\", false);"));
  CHECK(js.contains("user_pref(\"network.early-hints.enabled\", false);"));
  CHECK(js.contains("user_pref(\"network.early-hints.preconnect.enabled\", false);"));
  CHECK(js.contains("user_pref(\"network.http.connection-retry-timeout\", 0);"));
  CHECK(js.contains("user_pref(\"beacon.enabled\", false);"));

  // Certificate & Remote Settings safety preserved
  CHECK(js.contains("user_pref(\"security.pki.crlite_mode\", 2);"));
  CHECK(js.contains("user_pref(\"security.ssl.enable_ocsp_stapling\", true);"));
  CHECK(js.contains("user_pref(\"security.ssl.enable_ocsp_must_staple\", true);"));
  CHECK(js.contains("user_pref(\"services.settings.verify_signature\", true);"));
  CHECK(js.contains("user_pref(\"security.sandbox.content.level\", 6);"));

  std::cout << "PASS f4_profile_anonymity_prefs (uniform RFP, letterboxing, no random FPP noise, proxy connection partitioning, TLS/HTTP3/EarlyHints, cert safety)" << std::endl;
  return 0;
}

int testNewIdentityAndRateLimit(const QString &base, const QString &fakeTorBin, bool withLiveHostJail) {
  const QString normalSentinelDir = base + QStringLiteral("/normal-dalinira-profile");
  const QString identityRoot = base + QStringLiteral("/tor-identities");
  CHECK(makeDir0700(normalSentinelDir));
  CHECK(makeDir0700(identityRoot));

  const QString normalCookiePath = normalSentinelDir + QStringLiteral("/cookies.sqlite");
  {
    QFile f(normalCookiePath);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write("NORMAL_DALINIRA_PROFILE_UNTOUCHED");
  }

  // 1. Fail-closed: requestNewNym & requestNewIdentity MUST fail when Disabled!
  {
    TorGeckoController ctrl;
    bool rl = false;
    QString err;
    CHECK(!ctrl.sessionManager()->requestNewNym(&rl, &err));
    TorNetworkJail::Config jcfg;
    TorGeckoProfileConfig pcfg;
    const auto r = ctrl.requestNewIdentity(jcfg, pcfg, QStringLiteral("/usr/bin/sleep"), {QStringLiteral("30")},
                                           identityRoot, false, false);
    CHECK(!r.ok && !r.signalNewNymSent);
  }

  // 2. Full New Identity on Connected fake Tor daemon:
  //    verifies overlap refusal, old process termination, old ephemeral profile wipe,
  //    SIGNAL NEWNYM + 10s rate-limit tracking, fresh 0700 profile & nonce, normal profile untouched!
  {
    TorGeckoController ctrl;
    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = fakeTorBin;
    smCfg.processConfig.runDirectory = base + QStringLiteral("/f4-tor-run");
    smCfg.processConfig.dataDirectory = base + QStringLiteral("/f4-tor-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("bootstrap-complete"));
    if (!withLiveHostJail) {
      smCfg.isolationProbe = [](QString *) { return true; };
    }

    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 5000));

    // Refuse identityParentDir that overlaps normal DaliNira profile!
    {
      TorNetworkJail::Config badJail;
      badJail.forbiddenNormalDirectories = {normalSentinelDir};
      TorGeckoProfileConfig pcfg;
      const auto bad = ctrl.requestNewIdentity(badJail, pcfg, QStringLiteral("/usr/bin/sleep"),
                                               {QStringLiteral("30")}, normalSentinelDir, false, false);
      CHECK(!bad.ok);
    }

    TorNetworkJail::Config jcfg;
    jcfg.forbiddenNormalDirectories = {normalSentinelDir};
    TorGeckoProfileConfig pcfg;

    // Identity #1
    const auto id1 = ctrl.requestNewIdentity(jcfg, pcfg, QStringLiteral("/usr/bin/sleep"),
                                             {QStringLiteral("30")}, identityRoot, false, withLiveHostJail);
    CHECK(id1.ok);
    CHECK(id1.newGeneration == 1);
    CHECK(id1.signalNewNymSent && !id1.torNewNymRateLimited);
    CHECK(QFileInfo::exists(id1.newProfileDirectory + QStringLiteral("/user.js")));
    if (withLiveHostJail) {
      CHECK(id1.newGeckoPid > 0 && ctrl.isJailedProcessRunning());
    }

    // Plant session state (cookie/storage sentinel) in Identity #1's ephemeral profile.
    const QString id1Cookie = id1.newProfileDirectory + QStringLiteral("/session-cookie.txt");
    {
      QFile f(id1Cookie);
      CHECK(f.open(QIODevice::WriteOnly));
      f.write("IDENTITY_1_SECRET_COOKIE");
    }
    CHECK(QFileInfo::exists(id1Cookie));

    // Identity #2 (immediate -> triggers Tor 10s NEWNYM rate-limit flag honestly, STILL wipes profile & restarts Gecko!)
    const auto id2 = ctrl.requestNewIdentity(jcfg, pcfg, QStringLiteral("/usr/bin/sleep"),
                                             {QStringLiteral("30")}, identityRoot, false, withLiveHostJail);
    CHECK(id2.ok);
    CHECK(id2.previousGeneration == 1 && id2.newGeneration == 2);
    CHECK(id2.oldProcessTerminated);
    CHECK(id2.oldProfileWiped);
    CHECK(!QFileInfo::exists(id1.newProfileDirectory));
    CHECK(!QFileInfo::exists(id1Cookie));
    CHECK(id2.signalNewNymSent);
    CHECK(id2.torNewNymRateLimited);  // Honestly flags <10s NEWNYM cooldown!
    CHECK(id2.newProfileDirectory != id1.newProfileDirectory);
    CHECK(id2.socksIsolationNonce != id1.socksIsolationNonce);
    CHECK(QFileInfo::exists(id2.newProfileDirectory + QStringLiteral("/user.js")));
    if (withLiveHostJail) {
      CHECK(id2.newGeckoPid > 0 && id2.newGeckoPid != id1.newGeckoPid);
      CHECK(ctrl.isJailedProcessRunning());
    }

    // Normal DaliNira profile must remain 100% untouched!
    QFile nf(normalCookiePath);
    CHECK(nf.open(QIODevice::ReadOnly));
    CHECK(nf.readAll() == "NORMAL_DALINIRA_PROFILE_UNTOUCHED");

    ctrl.shutdownAll();
    CHECK(!ctrl.isJailedProcessRunning());
    CHECK(!ctrl.isTorConnected());
  }

  std::cout << "PASS f4_new_identity (" << (withLiveHostJail ? "live kernel TorNetworkJail" : "unit")
            << ": fail-closed gate, old Gecko terminated, old profile wiped, SIGNAL NEWNYM + 10s rate-limit, fresh profile/nonce, normal profile untouched)"
            << std::endl;
  return 0;
}

}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  bool hostNewIdentity = false;
  QString fakeTorBin;
  for (int i = 1; i < argc; ++i) {
    const QString arg = QString::fromLocal8Bit(argv[i]);
    if (arg == QLatin1String("--host-new-identity")) {
      hostNewIdentity = true;
    } else if (fakeTorBin.isEmpty()) {
      fakeTorBin = arg;
    }
  }
  if (fakeTorBin.isEmpty()) {
    fakeTorBin = QCoreApplication::applicationDirPath() + QStringLiteral("/dalinira-tor-fake-daemon");
  }
  if (!QFileInfo::exists(fakeTorBin)) {
    std::cerr << "FAIL: fake tor binary missing: " << fakeTorBin.toStdString() << std::endl;
    return 2;
  }

  QTemporaryDir temp(QStringLiteral("/tmp/dng-tor-f4-XXXXXX"));
  CHECK(temp.isValid());
  const QString base = QFileInfo(temp.path()).canonicalFilePath();
  CHECK(::chmod(QFile::encodeName(base).constData(), 0700) == 0);

  const QString stagedFakeTor = base + QStringLiteral("/fake-tor");
  CHECK(QFile::copy(fakeTorBin, stagedFakeTor));
  CHECK(::chmod(QFile::encodeName(stagedFakeTor).constData(), 0700) == 0);

  if (testF4ProfileAnonymityPrefs(base) != 0) return 1;
  if (testNewIdentityAndRateLimit(base, stagedFakeTor, hostNewIdentity) != 0) return 1;

  std::cout << "=== ALL TOR F4 ANONYMITY & NEW IDENTITY TESTS PASSED ===" << std::endl;
  return 0;
}
