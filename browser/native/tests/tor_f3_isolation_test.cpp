// DaliNira Tor F3 isolation, profile separation, FD close_range, Qt/IPC guard,
// controller fail-closed, and real-Tor SOCKS5 offline listener tests.
// Zero external network traffic. Never connects to the live Tor network.
#include "tor/tor_gecko_controller.h"
#include "tor/tor_gecko_profile.h"
#include "tor/tor_ipc_guard.h"
#include "tor/tor_network_jail.h"
#include "tor/tor_process.h"
#include "tor/tor_session_manager.h"
#include "tor/torrc_writer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QNetworkDatagram>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUdpSocket>

#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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

QString readSymlinkTarget(const QString &path) {
  char buf[256];
  const ssize_t n = ::readlink(QFile::encodeName(path).constData(), buf, sizeof(buf) - 1);
  if (n <= 0) return {};
  buf[n] = '\0';
  return QString::fromLocal8Bit(buf, static_cast<int>(n));
}

int testTorGeckoProfileIsolation(const QString &base) {
  const QString normalDir = base + QStringLiteral("/normal-dalinira");
  const QString torProfile = base + QStringLiteral("/tor-profile");
  CHECK(makeDir0700(normalDir));

  // Disjointness guard: refuse equal, child, parent.
  CHECK(!areDisjointDirectories(normalDir, normalDir));
  CHECK(!areDisjointDirectories(normalDir + QStringLiteral("/sub"), normalDir));
  CHECK(!areDisjointDirectories(normalDir, normalDir + QStringLiteral("/sub")));
  CHECK(areDisjointDirectories(torProfile, normalDir));

  TorGeckoProfileConfig cfg;
  cfg.profileDirectory = normalDir + QStringLiteral("/nested-tor");
  cfg.forbiddenNormalDirectories = {normalDir};
  cfg.jailedSocksSocketPath = QStringLiteral("/run/tor-socks/socks.sock");
  QString err;
  CHECK(!prepareTorGeckoProfile(cfg, &err));

  // Valid disjoint Tor profile writes 0700 dir + atomic 0600 user.js.
  cfg.profileDirectory = torProfile;
  cfg.updatePolicyFile = QStringLiteral("/tmp/policies.json");
  CHECK(prepareTorGeckoProfile(cfg, &err));

  struct stat dst {};
  CHECK(::lstat(QFile::encodeName(torProfile).constData(), &dst) == 0);
  CHECK(S_ISDIR(dst.st_mode) && (dst.st_mode & 0777) == 0700);

  const QString userJsPath = torProfile + QStringLiteral("/user.js");
  struct stat ust {};
  CHECK(::lstat(QFile::encodeName(userJsPath).constData(), &ust) == 0);
  CHECK(S_ISREG(ust.st_mode) && (ust.st_mode & 0777) == 0600);

  QFile f(userJsPath);
  CHECK(f.open(QIODevice::ReadOnly));
  const QByteArray js = f.readAll();
  CHECK(js.contains("user_pref(\"dalinira.tor.mode\", true);"));
  CHECK(js.contains("user_pref(\"dalinira.tor.disableBundledExtensions\", true);"));
  CHECK(js.contains("user_pref(\"network.proxy.type\", 1);"));
  CHECK(js.contains("user_pref(\"network.proxy.socks\", \"file:///run/tor-socks/socks.sock\");"));
  CHECK(js.contains("user_pref(\"network.proxy.socks_version\", 5);"));
  CHECK(js.contains("user_pref(\"network.proxy.socks5_remote_dns\", true);"));
  CHECK(js.contains("user_pref(\"network.proxy.allow_bypass\", false);"));
  CHECK(js.contains("user_pref(\"network.proxy.failover_direct\", false);"));
  CHECK(js.contains("user_pref(\"network.dns.disabled\", true);"));
  CHECK(js.contains("user_pref(\"network.trr.mode\", 5);"));
  CHECK(js.contains("user_pref(\"media.peerconnection.enabled\", false);"));
  CHECK(js.contains("user_pref(\"security.sandbox.content.level\", 6);"));
  CHECK(js.contains("user_pref(\"browser.privatebrowsing.autostart\", true);"));
  CHECK(js.contains("user_pref(\"browser.cache.disk.enable\", false);"));
  CHECK(js.contains("user_pref(\"signon.rememberSignons\", false);"));
  CHECK(js.contains("user_pref(\"browser.region.network.url\", \"\");"));
  CHECK(js.contains("user_pref(\"security.pki.crlite_mode\", 2);"));
  CHECK(js.contains("user_pref(\"security.ssl.enable_ocsp_stapling\", true);"));
  CHECK(js.contains("user_pref(\"services.settings.verify_signature\", true);"));

  // Refuse symlink user.js target.
  const QString symProfile = base + QStringLiteral("/tor-sym-profile");
  CHECK(makeDir0700(symProfile));
  CHECK(::symlink("/tmp/should-not-write", QFile::encodeName(symProfile + QStringLiteral("/user.js")).constData()) == 0);
  cfg.profileDirectory = symProfile;
  CHECK(!prepareTorGeckoProfile(cfg, &err));

  std::cout << "PASS tor_gecko_profile (disjointness, atomic 0600 user.js, SOCKS5 remote DNS, WebRTC off, Sandbox 6, Remote Settings cert safety)" << std::endl;
  return 0;
}

int testTorIpcGuard() {
  const TorQtService allServices[] = {
      TorQtService::DirectDownloadManager,
      TorQtService::MediaDownloadService,
      TorQtService::SearchSuggestions,
      TorQtService::TranslationService,
      TorQtService::SongRecognition,
      TorQtService::NewTabFaviconFetch,
      TorQtService::LangPasswordVault,
      TorQtService::DesktopPortalAndDbus,
      TorQtService::WebAppInstaller,
      TorQtService::BundledExtensions,
  };
  for (TorQtService svc : allServices) {
    QString reason;
    CHECK(!isQtServiceAllowedForSession(true, svc, &reason));
    CHECK(!reason.isEmpty());
    CHECK(isQtServiceAllowedForSession(false, svc, nullptr));  // Normal DaliNira untouched!
  }

  // Inbound Gecko -> Qt IPC filtering
  for (const char *blocked : {"download-request", "permission-request", "web-app", "extension-update",
                              "login-submitted", "login-form-detected", "login-field-focus",
                              "new-tab-suggestions-request", "translation-request", "open-external-uri",
                              "unknown-future-event"}) {
    const QJsonObject msg{{QStringLiteral("type"), QString::fromLatin1(blocked)}};
    CHECK(!evaluateGeckoIpcMessageForSession(true, msg).allowed);
    CHECK(evaluateGeckoIpcMessageForSession(false, msg).allowed);
  }
  for (const char *allowed : {"tab-state", "load-finished", "favicon", "find-result",
                              "context-menu", "fullscreen", "download-blocked", "window-tagged"}) {
    const QJsonObject msg{{QStringLiteral("type"), QString::fromLatin1(allowed)}};
    CHECK(evaluateGeckoIpcMessageForSession(true, msg).allowed);
  }

  // Outbound Qt -> Gecko IPC filtering
  for (const char *blockedCmd : {"fill_login", "manage_extension", "install_extension_update",
                                 "set_extension_state", "internal_suggestions"}) {
    const QJsonObject cmd{{QStringLiteral("type"), QString::fromLatin1(blockedCmd)}};
    CHECK(!evaluateQtToGeckoCommandForSession(true, cmd).allowed);
    CHECK(evaluateQtToGeckoCommandForSession(false, cmd).allowed);
  }
  CHECK(evaluateQtToGeckoCommandForSession(true, QJsonObject{{QStringLiteral("type"), QStringLiteral("load_url")}}).allowed);

  std::cout << "PASS tor_ipc_guard (all 10 Qt host services & indirect IPC triggers blocked in Tor mode; normal mode untouched)" << std::endl;
  return 0;
}

int testTorNetworkJailValidation(const QString &base) {
  // 1. X11 display parser refuses TCP hosts, accepts local Unix displays.
  int num = -1;
  QString err;
  CHECK(TorNetworkJail::parseLocalX11Display(QStringLiteral(":0"), &num, &err) && num == 0);
  CHECK(TorNetworkJail::parseLocalX11Display(QStringLiteral(":99.0"), &num, &err) && num == 99);
  CHECK(!TorNetworkJail::parseLocalX11Display(QStringLiteral("127.0.0.1:0"), &num, &err));
  CHECK(!TorNetworkJail::parseLocalX11Display(QStringLiteral("localhost:10.0"), &num, &err));
  CHECK(!TorNetworkJail::parseLocalX11Display(QStringLiteral("unix/:0"), &num, &err));

  // 2. Forced close_range failure returns false (fail-closed contract).
  CHECK(!TorNetworkJail::closeUnlistedFileDescriptors(nullptr, 0, true));

  // 3. Isolation unavailable -> refuse launch (fail-closed).
  const QString sockDir = base + QStringLiteral("/val-socks");
  CHECK(makeDir0700(sockDir));
  const QString sockPath = sockDir + QStringLiteral("/socks.sock");
  QLocalServer dummySocks;
  dummySocks.setSocketOptions(QLocalServer::UserAccessOption);
  CHECK(dummySocks.listen(sockPath));
  CHECK(::chmod(QFile::encodeName(sockPath).constData(), 0600) == 0);

  TorNetworkJail::Config cfg;
  cfg.torSocksSocketPath = sockPath;
  cfg.torRunDirectory = base + QStringLiteral("/val-run");
  cfg.torProfileDirectory = base + QStringLiteral("/val-prof");
  cfg.isolationProbe = [](QString *r) {
    if (r) *r = QStringLiteral("synthetic netns unavailable");
    return false;
  };
  TorNetworkJail jail;
  CHECK(!jail.startCommand(cfg, QStringLiteral("/usr/bin/true"), {}, nullptr, &err));
  CHECK(!jail.isRunning());

  // 4. Missing or 0644 SOCKS socket -> refuse launch.
  cfg.isolationProbe = [](QString *) { return true; };
  cfg.torSocksSocketPath = sockDir + QStringLiteral("/missing.sock");
  CHECK(!jail.startCommand(cfg, QStringLiteral("/usr/bin/true"), {}, nullptr, &err));

  CHECK(::chmod(QFile::encodeName(sockPath).constData(), 0644) == 0);
  cfg.torSocksSocketPath = sockPath;
  CHECK(!jail.startCommand(cfg, QStringLiteral("/usr/bin/true"), {}, nullptr, &err));
  CHECK(::chmod(QFile::encodeName(sockPath).constData(), 0600) == 0);

  std::cout << "PASS tor_network_jail validation (fail-closed isolation gate, X11 TCP refusal, SOCKS socket/perm refusal, FD fail-closed contract)" << std::endl;
  return 0;
}

int testTorGeckoControllerFailClosed(const QString &base, const QString &fakeTorBin) {
  // 1. Default-off invariant: zero processes on init.
  {
    TorGeckoController ctrl;
    CHECK(TorGeckoController::enabledByDefault() == false);
    CHECK(TorGeckoController::directFallbackAllowed() == false);
    CHECK(!ctrl.isTorConnected());
    CHECK(!ctrl.isJailedProcessRunning());
    CHECK(ctrl.sessionManager()->state() == TorSessionState::Disabled);
    CHECK(ctrl.sessionManager()->torPid() == 0);

    // Refuses to launch Tor Gecko while Disabled.
    TorNetworkJail::Config jcfg;
    jcfg.torRunDirectory = base + QStringLiteral("/ctrl-disabled-run");
    jcfg.torProfileDirectory = base + QStringLiteral("/ctrl-disabled-prof");
    QString err;
    CHECK(!ctrl.launchJailedTarget(jcfg, QStringLiteral("/usr/bin/true"), {}, &err));
  }

  // 2. Tor crash while Connected -> immediately triggers fail-closed teardown!
  {
    TorGeckoController ctrl;
    bool failClosedFired = false;
    QObject::connect(&ctrl, &TorGeckoController::torGeckoFailClosed, &ctrl, [&](const QString &) {
      failClosedFired = true;
    });

    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = fakeTorBin;
    smCfg.processConfig.runDirectory = base + QStringLiteral("/ctrl-crash-tor-run");
    smCfg.processConfig.dataDirectory = base + QStringLiteral("/ctrl-crash-tor-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("crash-after-connected"));
    smCfg.isolationProbe = [](QString *) { return true; };

    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 5000));
    CHECK(waitUntil([&] { return failClosedFired && ctrl.wasFailClosedTripped(); }, 5000));
    CHECK(!ctrl.isTorConnected());
    CHECK(!ctrl.isJailedProcessRunning());
    CHECK(ctrl.sessionManager()->verifiedSocksSocketPath().isEmpty());
  }

  std::cout << "PASS tor_gecko_controller (default-off, refuses launch before Connected, Tor-crash fail-closed)" << std::endl;
  return 0;
}

int testLiveHostJailAndRealTorSocks(const QString &base, const QString &fakeTorBin) {
  // 1. Live kernel TorNetworkJail: FD close_range(3, ~0U, 0), allowlist, fail-closed exit(125),
  //    network namespace isolation, IPv4/IPv6/DNS/D-Bus/normal-profile invisibility, SOCKS reachability.
  const QString socksDir = base + QStringLiteral("/live-socks");
  const QString normalProfileDir = base + QStringLiteral("/normal-profile-secret");
  CHECK(makeDir0700(socksDir));
  CHECK(makeDir0700(normalProfileDir));

  // Create normal DaliNira & Lang vault sentinel files that MUST be invisible inside the jail.
  {
    QFile normalSentinel(normalProfileDir + QStringLiteral("/cookies.sqlite"));
    CHECK(normalSentinel.open(QIODevice::WriteOnly));
    normalSentinel.write("NORMAL_DALINIRA_COOKIES_SECRET");
    QFile vaultSentinel(normalProfileDir + QStringLiteral("/lang-vault.db"));
    CHECK(vaultSentinel.open(QIODevice::WriteOnly));
    vaultSentinel.write("LANG_PASSWORD_VAULT_SECRET");
  }

  // Host loopback canaries (TCP4, UDP4, TCP6, UDP6) to prove jailed process cannot hit host netns!
  QTcpServer tcp4Canary;
  CHECK(tcp4Canary.listen(QHostAddress::LocalHost, 0));
  int canaryHits = 0;
  QObject::connect(&tcp4Canary, &QTcpServer::newConnection, &tcp4Canary, [&] {
    while (auto *c = tcp4Canary.nextPendingConnection()) { ++canaryHits; c->close(); c->deleteLater(); }
  });
  QUdpSocket udp4Canary;
  CHECK(udp4Canary.bind(QHostAddress::LocalHost, 0));
  QObject::connect(&udp4Canary, &QUdpSocket::readyRead, &udp4Canary, [&] {
    while (udp4Canary.hasPendingDatagrams()) { ++canaryHits; udp4Canary.receiveDatagram(); }
  });

  // Host Unix SOCKS stand-in inside socksDir that replies "TOR_SOCKS_OK" when connected.
  const QString socksPath = socksDir + QStringLiteral("/socks.sock");
  QLocalServer socksStandIn;
  socksStandIn.setSocketOptions(QLocalServer::UserAccessOption);
  CHECK(socksStandIn.listen(socksPath));
  CHECK(::chmod(QFile::encodeName(socksPath).constData(), 0600) == 0);
  int socksHits = 0;
  QObject::connect(&socksStandIn, &QLocalServer::newConnection, &socksStandIn, [&] {
    while (auto *s = socksStandIn.nextPendingConnection()) {
      ++socksHits;
      s->write("TOR_SOCKS_OK");
      s->flush();
      s->disconnectFromServer();
    }
  });

  // Open 3 non-CLOEXEC decoy pipes in parent to verify close_range(3, ~0U, 0) & allowlist!
  int pipeA[2]{-1, -1}, pipeB[2]{-1, -1}, pipeC[2]{-1, -1};
  CHECK(::pipe(pipeA) == 0 && ::pipe(pipeB) == 0 && ::pipe(pipeC) == 0);
  CHECK(::write(pipeB[1], "ALLOW_OK", 8) == 8);

  const QString probeScript = QStringLiteral(
      "import errno, json, os, socket, sys\n"
      "fds = sorted(int(x) for x in os.listdir('/proc/self/fd') if x.isdigit())\n"
      "decoy = [int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])]\n"
      "decoy_open = []\n"
      "for d in decoy:\n"
      "  try:\n"
      "    os.fstat(d)\n"
      "    decoy_open.append(d)\n"
      "  except OSError:\n"
      "    pass\n"
      "allow_data = ''\n"
      "if sys.argv[4] == 'read-b' and decoy[1] in decoy_open:\n"
      "  allow_data = os.read(decoy[1], 8).decode('ascii', 'replace')\n"
      "ifaces = sorted(os.listdir('/sys/class/net')) if os.path.isdir('/sys/class/net') else []\n"
      "def try_connect(af, stype, addr):\n"
      "  s = socket.socket(af, stype)\n"
      "  s.settimeout(0.5)\n"
      "  try:\n"
      "    s.connect(addr)\n"
      "    return 'CONNECTED'\n"
      "  except OSError as e:\n"
      "    return errno.errorcode.get(e.errno, str(e.errno))\n"
      "  finally:\n"
      "    s.close()\n"
      "ipv4_ext = try_connect(socket.AF_INET, socket.SOCK_STREAM, ('192.0.2.1', 80))\n"
      "ipv6_ext = try_connect(socket.AF_INET6, socket.SOCK_STREAM, ('2001:db8::1', 80))\n"
      "tcp4_canary = try_connect(socket.AF_INET, socket.SOCK_STREAM, ('127.0.0.1', int(sys.argv[5])))\n"
      "dns_err = 'NONE'\n"
      "try:\n"
      "  socket.getaddrinfo('example.com', 80)\n"
      "except OSError as e:\n"
      "  dns_err = type(e).__name__\n"
      "resolv = open('/etc/resolv.conf').read()\n"
      "socks_reply = ''\n"
      "try:\n"
      "  u = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)\n"
      "  u.settimeout(2.0)\n"
      "  u.connect('/run/tor-socks/socks.sock')\n"
      "  socks_reply = u.recv(32).decode('ascii', 'replace')\n"
      "  u.close()\n"
      "except OSError as e:\n"
      "  socks_reply = 'ERR:' + str(e)\n"
      "res = {\n"
      "  'decoy_open': decoy_open,\n"
      "  'allow_data': allow_data,\n"
      "  'ipv4_ext': ipv4_ext,\n"
      "  'ipv6_ext': ipv6_ext,\n"
      "  'tcp4_canary': tcp4_canary,\n"
      "  'dns_err': dns_err,\n"
      "  'resolv_has_nameserver': ('nameserver' in resolv),\n"
      "  'dbus_env': ('DBUS_SESSION_BUS_ADDRESS' in os.environ),\n"
      "  'proxy_env': any(k in os.environ for k in ('http_proxy','https_proxy','all_proxy','HTTP_PROXY','HTTPS_PROXY')),\n"
      "  'dbus_sock_exists': os.path.exists('/run/dbus/system_bus_socket'),\n"
      "  'run_user_exists': os.path.exists('/run/user'),\n"
      "  'normal_profile_exists': os.path.exists(sys.argv[6]),\n"
      "  'lang_vault_exists': os.path.exists(sys.argv[7]),\n"
      "  'socks_reply': socks_reply,\n"
      "}\n"
      "print(json.dumps(res))\n");

  const QStringList probeArgs = {
      QStringLiteral("-c"), probeScript,
      QString::number(pipeA[0]), QString::number(pipeB[0]), QString::number(pipeC[0]),
      QStringLiteral("none"),
      QString::number(tcp4Canary.serverPort()),
      normalProfileDir + QStringLiteral("/cookies.sqlite"),
      normalProfileDir + QStringLiteral("/lang-vault.db"),
  };

  // Run 1A: Empty FD allowlist -> close_range(3, ~0U, 0) closes ALL decoy FDs + full netns/profile/DNS/D-Bus checks!
  {
    TorNetworkJail::Config jcfg;
    jcfg.torSocksSocketPath = socksPath;
    jcfg.torRunDirectory = base + QStringLiteral("/live-jail-run-1");
    jcfg.torProfileDirectory = base + QStringLiteral("/live-jail-prof-1");
    jcfg.forbiddenNormalDirectories = {normalProfileDir};
    TorNetworkJail jail;
    QString err;
    CHECK(jail.startCommand(jcfg, QStringLiteral("/usr/bin/python3"), probeArgs, nullptr, &err));
    CHECK(waitUntil([&] { return !jail.isRunning(); }, 10000));
    CHECK(jail.lastExitCode() == 0);
    QCoreApplication::processEvents();
    const QByteArray out = jail.readAllOutput().trimmed();
    const QJsonObject obj = QJsonDocument::fromJson(out).object();
    if (obj.isEmpty()) {
      std::cerr << "[FAIL] bad probe JSON: " << out.toStdString() << std::endl;
      return 1;
    }
    CHECK(obj.value(QStringLiteral("decoy_open")).toArray().isEmpty());
    CHECK(obj.value(QStringLiteral("ipv4_ext")).toString() == QLatin1String("ENETUNREACH"));
    CHECK(obj.value(QStringLiteral("ipv6_ext")).toString() == QLatin1String("ENETUNREACH"));
    CHECK(obj.value(QStringLiteral("tcp4_canary")).toString() != QLatin1String("CONNECTED"));
    CHECK(canaryHits == 0);
    CHECK(obj.value(QStringLiteral("dns_err")).toString() != QLatin1String("NONE"));
    CHECK(obj.value(QStringLiteral("resolv_has_nameserver")).toBool() == false);
    CHECK(obj.value(QStringLiteral("dbus_env")).toBool() == false);
    CHECK(obj.value(QStringLiteral("proxy_env")).toBool() == false);
    CHECK(obj.value(QStringLiteral("dbus_sock_exists")).toBool() == false);
    CHECK(obj.value(QStringLiteral("run_user_exists")).toBool() == false);
    CHECK(obj.value(QStringLiteral("normal_profile_exists")).toBool() == false);
    CHECK(obj.value(QStringLiteral("lang_vault_exists")).toBool() == false);
    CHECK(obj.value(QStringLiteral("socks_reply")).toString() == QLatin1String("TOR_SOCKS_OK"));
    CHECK(socksHits >= 1);
    std::cout << "PASS live TorNetworkJail (close_range 0 leaks, IPv4/IPv6 ENETUNREACH, DNS blocked, D-Bus/normal-profile/Lang-vault hidden, SOCKS5 socket reachable)" << std::endl;
  }

  // Run 1B: Explicit allowlist = {pipeB[0]} -> ONLY pipeB[0] survives, pipeA[0] & pipeC[0] closed!
  {
    QStringList allowArgs = probeArgs;
    allowArgs[5] = QStringLiteral("read-b");
    TorNetworkJail::Config jcfg;
    jcfg.torSocksSocketPath = socksPath;
    jcfg.torRunDirectory = base + QStringLiteral("/live-jail-run-2");
    jcfg.torProfileDirectory = base + QStringLiteral("/live-jail-prof-2");
    jcfg.allowlistedFds = {pipeB[0]};
    TorNetworkJail jail;
    QString err;
    CHECK(jail.startCommand(jcfg, QStringLiteral("/usr/bin/python3"), allowArgs, nullptr, &err));
    CHECK(waitUntil([&] { return !jail.isRunning(); }, 10000));
    CHECK(jail.lastExitCode() == 0);
    const QJsonObject obj = QJsonDocument::fromJson(jail.readAllOutput().trimmed()).object();
    const QJsonArray openDecoys = obj.value(QStringLiteral("decoy_open")).toArray();
    CHECK(openDecoys.size() == 1 && openDecoys[0].toInt() == pipeB[0]);
    CHECK(obj.value(QStringLiteral("allow_data")).toString() == QLatin1String("ALLOW_OK"));
    std::cout << "PASS live TorNetworkJail FD allowlist (only allowlisted IPC fd=" << pipeB[0]
              << " survived; unlisted fds " << pipeA[0] << "," << pipeC[0] << " closed)" << std::endl;
  }

  // Run 1C: Forced close_range failure -> fail-closed exit(125), target NEVER executed!
  {
    const QString marker = base + QStringLiteral("/live-jail-run-3/must-not-exist");
    TorNetworkJail::Config jcfg;
    jcfg.torSocksSocketPath = socksPath;
    jcfg.torRunDirectory = base + QStringLiteral("/live-jail-run-3");
    jcfg.torProfileDirectory = base + QStringLiteral("/live-jail-prof-3");
    jcfg.forceCloseRangeFailureForTest = true;
    TorNetworkJail jail;
    QString err;
    CHECK(jail.startCommand(jcfg, QStringLiteral("/usr/bin/python3"),
                            {QStringLiteral("-c"), QStringLiteral("open('%1','w').write('BAD')").arg(marker)},
                            nullptr, &err));
    CHECK(waitUntil([&] { return !jail.isRunning(); }, 5000));
    CHECK(jail.lastExitCode() == TorNetworkJail::kFailClosedFdExitCode);
    CHECK(!QFileInfo::exists(marker));
    std::cout << "PASS live TorNetworkJail FD fail-closed (exit=125, target never executed)" << std::endl;
  }

  ::close(pipeA[0]); ::close(pipeA[1]);
  ::close(pipeB[0]); ::close(pipeB[1]);
  ::close(pipeC[0]); ::close(pipeC[1]);

  // 2. Live TorGeckoController with real jail + fake Tor crash -> jailed child immediately killed!
  {
    TorGeckoController ctrl;
    bool failClosedFired = false;
    QObject::connect(&ctrl, &TorGeckoController::torGeckoFailClosed, &ctrl, [&](const QString &) {
      failClosedFired = true;
    });
    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = fakeTorBin;
    smCfg.processConfig.runDirectory = base + QStringLiteral("/live-ctrl-tor-run");
    smCfg.processConfig.dataDirectory = base + QStringLiteral("/live-ctrl-tor-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("crash-after-connected"));
    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 5000));

    TorNetworkJail::Config jcfg;
    jcfg.torRunDirectory = base + QStringLiteral("/live-ctrl-jail-run");
    jcfg.torProfileDirectory = base + QStringLiteral("/live-ctrl-jail-prof");
    CHECK(ctrl.launchJailedTarget(jcfg, QStringLiteral("/usr/bin/sleep"), {QStringLiteral("30")}, &err));
    CHECK(ctrl.isJailedProcessRunning());
    CHECK(waitUntil([&] { return failClosedFired && !ctrl.isJailedProcessRunning(); }, 5000));
    CHECK(!ctrl.isTorConnected());
    std::cout << "PASS live TorGeckoController crash teardown (jailed child stopped immediately on Tor crash)" << std::endl;
  }

  // 3. Real /usr/bin/tor 0.4.9.17 Unix SOCKS5 listener verification inside empty kernel netns
  //    (CLONE_NEWUSER | CLONE_NEWNET: ZERO external interfaces, ZERO external traffic possible!).
  if (QFileInfo::exists(QStringLiteral("/usr/bin/tor"))) {
    TorProcess realTor;
    TorProcess::Config tcfg;
    tcfg.torBinaryPath = QStringLiteral("/usr/bin/tor");
    tcfg.runDirectory = base + QStringLiteral("/real-tor-socks-run");
    tcfg.dataDirectory = base + QStringLiteral("/real-tor-socks-data");
    tcfg.disableNetwork = false;           // Allow Tor to bind Unix socks.sock ONLY inside empty kernel netns!
    tcfg.sandbox = true;
    tcfg.isolateNetworkNamespace = true;   // Kernel CLONE_NEWUSER | CLONE_NEWNET -> zero external network!

    QString err;
    CHECK(realTor.start(tcfg, &err));
    const QString selfNetNs = readSymlinkTarget(QStringLiteral("/proc/self/ns/net"));
    const QString torNetNs = readSymlinkTarget(QStringLiteral("/proc/%1/ns/net").arg(realTor.pid()));
    CHECK(!selfNetNs.isEmpty() && !torNetNs.isEmpty() && selfNetNs != torNetNs);

    CHECK(waitUntil([&] {
      return QFileInfo::exists(realTor.socksSocketPath()) &&
             QFileInfo::exists(realTor.controlSocketPath()) &&
             QFileInfo::exists(realTor.cookieAuthFile());
    }, 10000));

    // Verify real Tor socks.sock is operator-owned 0600 Unix socket!
    struct stat skst {};
    CHECK(::lstat(QFile::encodeName(realTor.socksSocketPath()).constData(), &skst) == 0);
    CHECK(S_ISSOCK(skst.st_mode) && skst.st_uid == ::getuid() && (skst.st_mode & 0077) == 0);

    // Authenticate via SAFECOOKIE + confirm GETINFO net/listeners/socks reports unix:socks.sock!
    TorControlClient ctl;
    bool authed = false;
    bool gotSocks = false;
    QString socksListener;
    QObject::connect(&ctl, &TorControlClient::authenticated, &ctl, [&] { authed = true; });
    TorControlClient::ConnectConfig cc{realTor.controlSocketPath(), realTor.cookieAuthFile(), realTor.pid(), 5000};
    CHECK(ctl.connectAndAuthenticate(cc, &err));
    CHECK(waitUntil([&] { return authed; }, 5000));
    CHECK(ctl.sendCommand(QStringLiteral("GETINFO net/listeners/socks"), [&](const TorControlClient::Reply &r) {
      gotSocks = r.ok();
      socksListener = r.lines.join(QLatin1String("; "));
    }, &err));
    CHECK(waitUntil([&] { return gotSocks; }, 5000));
    CHECK(socksListener.contains(QStringLiteral("unix:%1").arg(realTor.socksSocketPath())));

    // Perform real SOCKS5 greeting (05 01 00 -> 05 00) over Unix socks.sock!
    const int sfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(sfd >= 0);
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    const QByteArray encSock = QFile::encodeName(realTor.socksSocketPath());
    CHECK(static_cast<size_t>(encSock.size()) < sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, encSock.constData(), static_cast<size_t>(encSock.size()) + 1);
    CHECK(::connect(sfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);
    const unsigned char hello[3] = {0x05, 0x01, 0x00};
    CHECK(::write(sfd, hello, 3) == 3);
    unsigned char reply[2]{0xFF, 0xFF};
    CHECK(::read(sfd, reply, 2) == 2);
    CHECK(reply[0] == 0x05 && reply[1] == 0x00);
    ::close(sfd);

    CHECK(ctl.sendShutdown(&err));
    ctl.disconnectFromControl();
    const auto rep = realTor.stop(5000);
    CHECK(!realTor.isRunning() && rep.cleanedRuntimeFiles);
    std::cout << "PASS real /usr/bin/tor 0.4.9.17 Unix SOCKS5 listener inside empty kernel netns ("
              << torNetNs.toStdString() << ", socks=" << socksListener.toStdString()
              << ", SOCKS5 greeting 05 00 verified, clean shutdown)" << std::endl;
  }

  return 0;
}

int runJailGeckoHelper(int argc, char *argv[]) {
  // Usage: --jail-gecko <socksPath> <torRunDir> <torProfDir> <normalDir> <geckoRuntimeDir>
  //                     <hostAppDir> <ipcDir> <ipcSockName> <ipcTokenName>
  //                     <displayMode:wayland|x11|headless> <displayArg> [xauthPath]
  if (argc < 13) {
    std::cerr << "FAIL: --jail-gecko requires 11..12 arguments" << std::endl;
    return 2;
  }
  TorNetworkJail::Config jcfg;
  jcfg.torSocksSocketPath = QString::fromLocal8Bit(argv[2]);
  jcfg.torRunDirectory = QString::fromLocal8Bit(argv[3]);
  jcfg.torProfileDirectory = QString::fromLocal8Bit(argv[4]);
  const QString normalDir = QString::fromLocal8Bit(argv[5]);
  if (!normalDir.isEmpty() && normalDir != QLatin1String("-")) {
    jcfg.forbiddenNormalDirectories = {normalDir};
  }
  jcfg.geckoRuntimeDirectory = QString::fromLocal8Bit(argv[6]);
  jcfg.geckoHostAppDirectory = QString::fromLocal8Bit(argv[7]);
  jcfg.geckoIpcDirectory = QString::fromLocal8Bit(argv[8]);
  jcfg.geckoIpcSocketName = QString::fromLocal8Bit(argv[9]);
  jcfg.geckoIpcTokenFileName = QString::fromLocal8Bit(argv[10]);
  const QString mode = QString::fromLocal8Bit(argv[11]);
  const QString dispArg = QString::fromLocal8Bit(argv[12]);
  if (mode == QLatin1String("wayland")) {
    jcfg.displayMode = TorNetworkJail::DisplayMode::NativeWayland;
    jcfg.waylandSocketPath = dispArg;
  } else if (mode == QLatin1String("x11")) {
    jcfg.displayMode = TorNetworkJail::DisplayMode::X11;
    jcfg.x11Display = dispArg;
    if (argc >= 14) {
      const QString xa = QString::fromLocal8Bit(argv[13]);
      if (!xa.isEmpty() && xa != QLatin1String("-")) jcfg.x11AuthorityPath = xa;
    }
  } else {
    jcfg.displayMode = TorNetworkJail::DisplayMode::Headless;
  }
  jcfg.enableGpu = false;
  jcfg.startUrl = qEnvironmentVariable("DALINIRA_F3_START_URL");
  jcfg.artifactsDirectory = qEnvironmentVariable("DALINIRA_F3_ARTIFACTS");
  jcfg.diagLabel = qEnvironmentVariable("DALINIRA_F3_DIAG_LABEL");
  jcfg.standardFontsRoot = qEnvironmentVariable("DALINIRA_F4_STANDARD_FONTS_ROOT");

  TorGeckoProfileConfig pcfg;
  pcfg.updatePolicyFile = jcfg.geckoHostAppDirectory + QStringLiteral("/distribution/policies.json");
  pcfg.disableWebRtc = true;
  pcfg.disableBundledExtensions = true;
  if (qEnvironmentVariableIntValue("DALINIRA_F4_DISABLE_HTTPS_ONLY") == 1) {
    pcfg.httpsOnlyMode = false;
  }
  pcfg.remoteSettingsPolicy = TorRemoteSettingsPolicy::TorProxiedWithBuiltInCerts;

  const QString geckoExe = jcfg.geckoRuntimeDirectory + QStringLiteral("/firefox");
  const QStringList geckoArgs = {
      QStringLiteral("-app"), jcfg.geckoHostAppDirectory + QStringLiteral("/application.ini"),
      QStringLiteral("--new-instance"), QStringLiteral("-profile"), jcfg.torProfileDirectory};

  TorNetworkJail jail;
  QString err;
  if (!jail.startTorGecko(jcfg, pcfg, geckoExe, geckoArgs, &err)) {
    std::cerr << "FAIL: startTorGecko: " << err.toStdString() << std::endl;
    return 3;
  }
  std::cout << "JAIL_PID=" << jail.pid() << std::endl;
  std::cout.flush();
  qsizetype printed = 0;
  auto flushNewOutput = [&] {
    const QByteArray out = jail.readAllOutput();
    if (out.size() > printed) {
      std::cerr.write(out.constData() + printed, out.size() - printed);
      std::cerr.flush();
      printed = out.size();
    }
  };
  while (jail.isRunning()) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    flushNewOutput();
    QThread::msleep(20);
  }
  flushNewOutput();
  return jail.lastExitCode();
}

}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--jail-gecko")) {
    return runJailGeckoHelper(argc, argv);
  }
  bool runHostJailTests = false;
  QString fakeTorBin;
  for (int i = 1; i < argc; ++i) {
    const QString arg = QString::fromLocal8Bit(argv[i]);
    if (arg == QLatin1String("--host-jail-tests")) {
      runHostJailTests = true;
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

  QTemporaryDir temp(QStringLiteral("/tmp/dng-tor-f3-XXXXXX"));
  CHECK(temp.isValid());
  const QString base = QFileInfo(temp.path()).canonicalFilePath();
  CHECK(::chmod(QFile::encodeName(base).constData(), 0700) == 0);

  const QString stagedFakeTor = base + QStringLiteral("/fake-tor");
  CHECK(QFile::copy(fakeTorBin, stagedFakeTor));
  CHECK(::chmod(QFile::encodeName(stagedFakeTor).constData(), 0700) == 0);

  if (testTorGeckoProfileIsolation(base) != 0) return 1;
  if (testTorIpcGuard() != 0) return 1;
  if (testTorNetworkJailValidation(base) != 0) return 1;
  if (testTorGeckoControllerFailClosed(base, stagedFakeTor) != 0) return 1;

  if (runHostJailTests) {
    if (testLiveHostJailAndRealTorSocks(base, stagedFakeTor) != 0) return 1;
    std::cout << "=== ALL TOR F3 ISOLATION & LIVE HOST JAIL TESTS PASSED ===" << std::endl;
  } else {
    std::cout << "=== TOR F3 UNIT TESTS PASSED (pass --host-jail-tests on real host for kernel bwrap/netns tests) ===" << std::endl;
  }
  return 0;
}
