// DaliNira Tor F5 circuit isolation & extended New Identity unit verification
// (zero external network traffic, zero live Tor network).
#include "tor/tor_gecko_controller.h"
#include "tor/tor_gecko_profile.h"
#include "tor/torrc_writer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>

#include <cerrno>
#include <csignal>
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

int testTorrcIsolateSocksAuth(const QString &base) {
  TorrcConfig cfg;
  cfg.dataDirectory = base + QStringLiteral("/data");
  cfg.socksSocketPath = base + QStringLiteral("/socks.sock");
  cfg.controlSocketPath = base + QStringLiteral("/control.sock");
  cfg.cookieAuthFile = base + QStringLiteral("/control.authcookie");
  cfg.owningControllerPid = ::getpid();

  CHECK(cfg.isolateSocksAuth == true);
  QString err;
  const auto rendered = renderTorrc(cfg, &err);
  CHECK(rendered.has_value());
  CHECK(rendered->contains("SocksPort unix:" + cfg.socksSocketPath.toUtf8() + " IsolateSOCKSAuth\n"));
  CHECK(rendered->contains("SafeSocks 1\n"));
  std::cout << "PASS f5_torrc_isolate_socks_auth (Unix SocksPort + IsolateSOCKSAuth + SafeSocks 1)" << std::endl;
  return 0;
}

int testF5ProfileCircuitIsolationPrefs(const QString &base) {
  const QString torProf = base + QStringLiteral("/f5-tor-prof");
  TorGeckoProfileConfig cfg;
  cfg.profileDirectory = torProf;
  cfg.jailedSocksSocketPath = QStringLiteral("/run/tor-socks/socks.sock");
  cfg.updatePolicyFile = QStringLiteral("/tmp/policies.json");

  QString err;
  CHECK(prepareTorGeckoProfile(cfg, &err));
  QFile f(torProf + QStringLiteral("/user.js"));
  CHECK(f.open(QIODevice::ReadOnly));
  const QByteArray js = f.readAll();

  CHECK(js.contains("user_pref(\"dalinira.tor.mode\", true);"));
  CHECK(js.contains("user_pref(\"dalinira.tor.isolateSocksAuth\", true);"));
  CHECK(js.contains("user_pref(\"network.proxy.type\", 1);"));
  CHECK(js.contains("user_pref(\"network.proxy.socks\", \"file:///run/tor-socks/socks.sock\");"));
  CHECK(js.contains("user_pref(\"network.proxy.socks_port\", 0);"));
  CHECK(js.contains("user_pref(\"network.proxy.socks_version\", 5);"));
  CHECK(js.contains("user_pref(\"network.proxy.socks5_remote_dns\", true);"));
  CHECK(js.contains("user_pref(\"network.proxy.allow_bypass\", false);"));
  CHECK(js.contains("user_pref(\"network.proxy.failover_direct\", false);"));
  CHECK(js.contains("user_pref(\"network.proxy.allow_hijacking_localhost\", true);"));
  CHECK(js.contains("user_pref(\"privacy.partition.network_state.connection_with_proxy\", true);"));
  CHECK(js.contains("user_pref(\"privacy.partition.serviceWorkers\", true);"));
  CHECK(js.contains("user_pref(\"security.ssl.disable_session_identifiers\", true);"));
  CHECK(js.contains("user_pref(\"browser.privatebrowsing.autostart\", true);"));
  CHECK(js.contains("user_pref(\"browser.cache.disk.enable\", false);"));
  // Never persist any SOCKS5 credentials into user.js:
  CHECK(!js.contains("socks_username"));
  CHECK(!js.contains("socks_password"));
  CHECK(!js.contains("identitySecret"));

  std::cout << "PASS f5_profile_circuit_isolation_prefs (dalinira.tor.isolateSocksAuth, fail-closed proxy prefs, zero persisted credentials)" << std::endl;
  return 0;
}

int testF5NewIdentityProcessGoneAndProfileWipe(const QString &base, const QString &fakeTorBin) {
  const QString normalSentinelDir = base + QStringLiteral("/normal-dalinira-profile");
  const QString identityRoot = base + QStringLiteral("/tor-identities");
  CHECK(makeDir0700(normalSentinelDir));
  CHECK(makeDir0700(identityRoot));

  const QString langVaultSentinel = normalSentinelDir + QStringLiteral("/lang-vault.db");
  {
    QFile f(langVaultSentinel);
    CHECK(f.open(QIODevice::WriteOnly));
    f.write("LANG_VAULT_SENTINEL_F5");
  }

  TorGeckoController ctrl;
  TorSessionManager::Config smCfg;
  smCfg.processConfig.torBinaryPath = fakeTorBin;
  smCfg.processConfig.runDirectory = base + QStringLiteral("/f5-tor-run");
  smCfg.processConfig.dataDirectory = base + QStringLiteral("/f5-tor-data");
  smCfg.processConfig.disableNetwork = false;
  smCfg.processConfig.allowTestEnv = true;
  smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                             QStringLiteral("bootstrap-complete"));
  smCfg.isolationProbe = [](QString *) { return true; };

  QString err;
  CHECK(ctrl.sessionManager()->enable(smCfg, &err));
  CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 5000));

  TorNetworkJail::Config jcfg;
  jcfg.forbiddenNormalDirectories = {normalSentinelDir};
  TorGeckoProfileConfig pcfg;

  const auto id1 = ctrl.requestNewIdentity(jcfg, pcfg, QStringLiteral("/usr/bin/sleep"),
                                           {QStringLiteral("30")}, identityRoot, false, false);
  CHECK(id1.ok);
  CHECK(id1.oldProcessTerminated && id1.oldProcessVerifiedGone);
  CHECK(id1.newGeneration == 1);
  CHECK(!id1.socksIsolationNonce.isEmpty());

  // Plant simulated ephemeral state artifacts in id1 profile (cookies, IDB, SW, cache).
  for (const char *rel : {"cookies.sqlite", "storage-idb.bin", "serviceworker.txt", "cache-api.bin"}) {
    QFile f(id1.newProfileDirectory + QLatin1Char('/') + QLatin1String(rel));
    CHECK(f.open(QIODevice::WriteOnly));
    f.write("ID1_EPHEMERAL_STATE");
  }

  const auto id2 = ctrl.requestNewIdentity(jcfg, pcfg, QStringLiteral("/usr/bin/sleep"),
                                           {QStringLiteral("30")}, identityRoot, false, false);
  CHECK(id2.ok);
  CHECK(id2.oldProcessTerminated && id2.oldProcessVerifiedGone);
  CHECK(id2.oldProfileWiped);
  CHECK(!QFileInfo::exists(id1.newProfileDirectory));
  CHECK(id2.newProfileDirectory != id1.newProfileDirectory);
  CHECK(id2.socksIsolationNonce != id1.socksIsolationNonce);
  CHECK(id2.signalNewNymSent);

  // Normal DaliNira Lang vault sentinel remains 100% untouched.
  QFile lf(langVaultSentinel);
  CHECK(lf.open(QIODevice::ReadOnly));
  CHECK(lf.readAll() == "LANG_VAULT_SENTINEL_F5");

  ctrl.shutdownAll();
  CHECK(!ctrl.isTorConnected());
  std::cout << "PASS f5_new_identity_controller (oldProcessVerifiedGone, ephemeral state wipe, rotated nonce, Lang sentinel untouched)" << std::endl;
  return 0;
}

}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  QString fakeTorBin;
  if (argc >= 2) {
    fakeTorBin = QString::fromLocal8Bit(argv[1]);
  } else {
    fakeTorBin = QCoreApplication::applicationDirPath() + QStringLiteral("/dalinira-tor-fake-daemon");
  }

  QTemporaryDir tmp(QStringLiteral("/tmp/dalinira-tor-f5-XXXXXX"));
  CHECK(tmp.isValid());
  ::chmod(QFile::encodeName(tmp.path()).constData(), 0700);

  // Stage an operator-owned 0700 copy of fakeTorBin (sandbox builds may leave 0777).
  const QString stagedFake = tmp.path() + QStringLiteral("/fake-tor");
  CHECK(QFile::copy(fakeTorBin, stagedFake));
  ::chmod(QFile::encodeName(stagedFake).constData(), 0700);

  if (testTorrcIsolateSocksAuth(tmp.path()) != 0) return 1;
  if (testF5ProfileCircuitIsolationPrefs(tmp.path()) != 0) return 1;
  if (testF5NewIdentityProcessGoneAndProfileWipe(tmp.path(), stagedFake) != 0) return 1;

  std::cout << "ALL F5 C++ CIRCUIT ISOLATION & NEW IDENTITY UNIT TESTS PASSED" << std::endl;
  return 0;
}
