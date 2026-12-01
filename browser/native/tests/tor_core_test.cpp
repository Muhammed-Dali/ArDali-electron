// DaliNira Tor F2 unit & offline integration tests (zero external network traffic).
// Covers:
//   - torrc_writer validation, injection rejection, atomic 0600 write, F1 prefs constant
//   - tor_control_client SAFECOOKIE/COOKIE auth, SO_PEERCRED UID/PID check, bad cookie,
//     spoofed SERVERHASH, NULL auth rejection, CRLF injection, oversized reply bound
//   - tor_process offline DisableNetwork 1 launch/shutdown, bad config/binary, SIGKILL fallback,
//     runtime artifact cleanup, plus auto-detected real /usr/bin/tor DisableNetwork 1 check
//   - tor_session_manager default-off policy, isolation fail-closed, all 6 states
//     (Disabled, Starting, Bootstrapping, Connected, Disconnecting, Failed),
//     offline DisableNetwork 1 never claims Connected, missing SOCKS socket refused,
//     process crash fail-closed, control loss fail-closed, NETWORK_LIVENESS DOWN fail-closed
#include "tor/tor_control_client.h"
#include "tor/tor_process.h"
#include "tor/tor_session_manager.h"
#include "tor/torrc_writer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QThread>

#include <csignal>
#include <fcntl.h>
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

QByteArray writeCookie32(const QString &path, mode_t mode = 0600) {
  QByteArray c(32, '\0');
  QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(c.data()), 8);
  const QByteArray enc = QFile::encodeName(path);
  ::unlink(enc.constData());
  const int fd = ::open(enc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
  if (fd < 0) return {};
  if (::write(fd, c.constData(), 32) != 32) { ::close(fd); return {}; }
  ::fchmod(fd, mode);
  ::close(fd);
  return c;
}

int testTorrcWriter(const QString &base) {
  CHECK(QString::fromLatin1(kGeckoSocks5RemoteDnsPref) == QLatin1String("network.proxy.socks5_remote_dns"));

  const QString privDir = base + QStringLiteral("/rc-priv");
  CHECK(makeDir0700(privDir));

  TorrcConfig cfg;
  cfg.dataDirectory = privDir + QStringLiteral("/data");
  cfg.socksSocketPath = privDir + QStringLiteral("/socks.sock");
  cfg.controlSocketPath = privDir + QStringLiteral("/control.sock");
  cfg.cookieAuthFile = privDir + QStringLiteral("/control.cookie");
  cfg.owningControllerPid = ::getpid();
  CHECK(cfg.disableNetwork == true);  // Fail-closed default!

  QString err;
  const auto rendered = renderTorrc(cfg, &err);
  CHECK(rendered.has_value());
  CHECK(rendered->contains("DisableNetwork 1\n"));
  CHECK(rendered->contains("ClientOnly 1\n"));
  CHECK(rendered->contains("SafeSocks 1\n"));
  CHECK(rendered->contains("CookieAuthentication 1\n"));
  CHECK(rendered->contains("IsolateSOCKSAuth\n"));
  CHECK(rendered->contains("__OwningControllerProcess "));

  // Atomic 0600 write inside 0700 dir
  const QString torrcPath = privDir + QStringLiteral("/torrc");
  CHECK(writeTorrcFile(torrcPath, cfg, &err));
  struct stat st {};
  CHECK(::lstat(QFile::encodeName(torrcPath).constData(), &st) == 0);
  CHECK(S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);

  // Reject symlink target
  const QString symPath = privDir + QStringLiteral("/torrc-link");
  CHECK(::symlink("/tmp/should-not-write", QFile::encodeName(symPath).constData()) == 0);
  CHECK(!writeTorrcFile(symPath, cfg, &err));

  // Reject non-0700 parent dir
  const QString wideDir = base + QStringLiteral("/rc-wide");
  CHECK(makeDir0700(wideDir));
  CHECK(::chmod(QFile::encodeName(wideDir).constData(), 0755) == 0);
  CHECK(!writeTorrcFile(wideDir + QStringLiteral("/torrc"), cfg, &err));

  // Reject path traversal, newline injection, whitespace, sun_path overflow, bridge injection
  {
    TorrcConfig bad = cfg;
    bad.dataDirectory = QStringLiteral("/tmp/../etc/tor");
    CHECK(!validateTorrcConfig(bad, &err));
  }
  {
    TorrcConfig bad = cfg;
    bad.dataDirectory = privDir + QStringLiteral("/data\nControlPort 9051");
    CHECK(!validateTorrcConfig(bad, &err));
  }
  {
    TorrcConfig bad = cfg;
    bad.socksSocketPath = QStringLiteral("/") + QString(120, QLatin1Char('a'));
    CHECK(!validateTorrcConfig(bad, &err));
  }
  {
    TorrcConfig bad = cfg;
    bad.owningControllerPid = 0;
    CHECK(!validateTorrcConfig(bad, &err));
  }
  {
    TorrcConfig bad = cfg;
    bad.bridgeLines = {QStringLiteral("obfs4 192.0.2.1:443 ABCDEF\nControlPort 9051")};
    CHECK(!validateTorrcConfig(bad, &err));
  }
  {
    TorrcConfig goodBridge = cfg;
    goodBridge.bridgeLines = {QStringLiteral("obfs4 192.0.2.1:443 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA cert=abc iat-mode=0")};
    const auto withBridge = renderTorrc(goodBridge, &err);
    CHECK(withBridge.has_value());
    CHECK(withBridge->contains("UseBridges 1\n"));
    CHECK(withBridge->contains("Bridge obfs4 192.0.2.1:443 "));
  }
  std::cout << "PASS torrc_writer (defaults, atomic 0600, injection & symlink refusal)" << std::endl;
  return 0;
}

int testControlClientWithFakeServer(const QString &base) {
  const QString dir = base + QStringLiteral("/ctl-test");
  CHECK(makeDir0700(dir));
  const QString sockPath = dir + QStringLiteral("/control.sock");
  const QString cookiePath = dir + QStringLiteral("/control.cookie");
  const QByteArray cookie = writeCookie32(cookiePath, 0600);
  CHECK(cookie.size() == 32);

  // In-process fake control server (same UID & PID = getpid())
  auto runServerScenario = [&](const QString &scenario, qint64 expectedPid, bool expectAuthOk,
                               bool expectProtocolErr = false) -> bool {
    ::unlink(QFile::encodeName(sockPath).constData());
    QLocalServer srv;
    srv.setSocketOptions(QLocalServer::UserAccessOption);
    if (!srv.listen(sockPath)) return false;
    ::chmod(QFile::encodeName(sockPath).constData(), 0600);

    QObject::connect(&srv, &QLocalServer::newConnection, &srv, [&] {
      QLocalSocket *c = srv.nextPendingConnection();
      auto buf = std::make_shared<QByteArray>();
      auto expectedHash = std::make_shared<QByteArray>();
      QObject::connect(c, &QLocalSocket::readyRead, c, [&, c, buf, expectedHash] {
        buf->append(c->readAll());
        while (true) {
          const qsizetype lf = buf->indexOf('\n');
          if (lf < 0) break;
          QByteArray raw = buf->left(lf);
          buf->remove(0, lf + 1);
          if (raw.endsWith('\r')) raw.chop(1);
          const QString line = QString::fromUtf8(raw);
          if (line.startsWith(QLatin1String("PROTOCOLINFO"))) {
            if (scenario == QLatin1String("null-only")) {
              c->write("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=NULL\r\n250 OK\r\n");
            } else if (scenario == QLatin1String("cookie-only")) {
              c->write("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=COOKIE\r\n250 OK\r\n");
            } else if (scenario == QLatin1String("oversized")) {
              c->write("250-" + QByteArray(TorControlClient::kMaxLineBytes + 64, 'A') + "\r\n");
            } else {
              c->write("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=SAFECOOKIE\r\n250 OK\r\n");
            }
          } else if (line.startsWith(QLatin1String("AUTHCHALLENGE SAFECOOKIE "))) {
            const QByteArray cn = QByteArray::fromHex(line.mid(25).trimmed().toLatin1());
            const QByteArray sn(32, 'S');
            QByteArray sh = TorControlClient::computeSafeCookieServerHash(cookie, cn, sn);
            if (scenario == QLatin1String("spoof-server")) sh[0] = static_cast<char>(sh[0] ^ 0xAA);
            *expectedHash = TorControlClient::computeSafeCookieClientHash(cookie, cn, sn);
            c->write("250 AUTHCHALLENGE SERVERHASH=" + sh.toHex().toUpper() + " SERVERNONCE=" + sn.toHex().toUpper() + "\r\n");
          } else if (line.startsWith(QLatin1String("AUTHENTICATE "))) {
            const QByteArray given = QByteArray::fromHex(line.mid(13).trimmed().toLatin1());
            if (scenario == QLatin1String("reject-auth")) {
              c->write("515 Authentication failed\r\n");
            } else if (given == *expectedHash || (scenario == QLatin1String("cookie-only") && given == cookie)) {
              c->write("250 OK\r\n");
            } else {
              c->write("515 Wrong secret\r\n");
            }
          } else if (line.startsWith(QLatin1String("SETEVENTS"))) {
            c->write("250 OK\r\n");
            c->write("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=50 TAG=loading SUMMARY=\"Halfway\"\r\n");
          }
          c->flush();
        }
      });
    });

    TorControlClient client;
    bool authed = false, authFailed = false, protoErr = false;
    int gotProgress = -1;
    QObject::connect(&client, &TorControlClient::authenticated, &client, [&] { authed = true; });
    QObject::connect(&client, &TorControlClient::authenticationFailed, &client, [&] { authFailed = true; });
    QObject::connect(&client, &TorControlClient::protocolError, &client, [&] { protoErr = true; });
    QObject::connect(&client, &TorControlClient::bootstrapStatusReceived, &client, [&](int p, const QString &, const QString &) { gotProgress = p; });

    TorControlClient::ConnectConfig cc;
    cc.controlSocketPath = sockPath;
    cc.cookieAuthFile = cookiePath;
    cc.expectedPeerPid = expectedPid;
    cc.authTimeoutMs = 3000;
    QString err;
    if (!client.connectAndAuthenticate(cc, &err)) return false;

    const bool settled = waitUntil([&] { return authed || authFailed || protoErr; }, 4000);
    if (!settled) return false;
    if (expectAuthOk) {
      if (!authed || client.verifiedPeerPid() != ::getpid()) return false;
      // Reject CRLF injection in commands
      QString cmdErr;
      if (client.sendCommand(QStringLiteral("GETINFO version\r\nSIGNAL SHUTDOWN"), nullptr, &cmdErr)) return false;
      if (!client.subscribeDefaultEvents(&cmdErr)) return false;
      if (!waitUntil([&] { return gotProgress == 50; }, 3000)) return false;
      client.disconnectFromControl();
      return true;
    }
    if (expectProtocolErr) return protoErr || authFailed;
    return authFailed && !authed;
  };

  CHECK(runServerScenario(QStringLiteral("safecookie"), ::getpid(), true));
  CHECK(runServerScenario(QStringLiteral("cookie-only"), ::getpid(), true));
  CHECK(runServerScenario(QStringLiteral("spoof-server"), ::getpid(), false));
  CHECK(runServerScenario(QStringLiteral("null-only"), ::getpid(), false));
  CHECK(runServerScenario(QStringLiteral("reject-auth"), ::getpid(), false));
  CHECK(runServerScenario(QStringLiteral("oversized"), ::getpid(), false, true));
  // Wrong expectedPeerPid must fail SO_PEERCRED check!
  CHECK(runServerScenario(QStringLiteral("safecookie"), ::getpid() + 1, false));

  // Insecure 0644 cookie file must be refused before connecting
  const QString badCookie = dir + QStringLiteral("/bad.cookie");
  CHECK(writeCookie32(badCookie, 0644).size() == 32);
  {
    TorControlClient client;
    TorControlClient::ConnectConfig cc{sockPath, badCookie, ::getpid(), 2000};
    QString err;
    CHECK(!client.connectAndAuthenticate(cc, &err));
  }

  std::cout << "PASS tor_control_client (SAFECOOKIE, COOKIE, SO_PEERCRED, spoof/NULL/CRLF/oversize/mode refusal)" << std::endl;
  return 0;
}

int testTorProcessLifecycle(const QString &base, const QString &fakeTorBin) {
  const QString runDir = base + QStringLiteral("/proc-run");
  const QString dataDir = base + QStringLiteral("/proc-data");

  // 1. Offline DisableNetwork 1 start + clean stop + artifact cleanup
  {
    TorProcess proc;
    TorProcess::Config cfg;
    cfg.torBinaryPath = fakeTorBin;
    cfg.runDirectory = runDir;
    cfg.dataDirectory = dataDir;
    cfg.disableNetwork = true;
    cfg.allowTestEnv = true;
    cfg.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"), QStringLiteral("offline-stay-0"));

    QString err;
    CHECK(proc.start(cfg, &err));
    CHECK(proc.isRunning() && proc.pid() > 0 && proc.isSameProcessAlive());
    CHECK(waitUntil([&] {
      return QFileInfo::exists(proc.controlSocketPath()) && QFileInfo::exists(proc.cookieAuthFile());
    }, 5000));

    const TorProcess::StopReport rep = proc.stop(1000);
    CHECK(!proc.isRunning());
    CHECK(rep.cleanedRuntimeFiles);
    CHECK(!QFileInfo::exists(proc.controlSocketPath()));
    CHECK(!QFileInfo::exists(proc.socksSocketPath()));
    CHECK(!QFileInfo::exists(proc.cookieAuthFile()));
    CHECK(!QFileInfo::exists(proc.torrcPath()));
  }

  // 2. SIGKILL escalation when process ignores SIGTERM
  {
    TorProcess proc;
    TorProcess::Config cfg;
    cfg.torBinaryPath = fakeTorBin;
    cfg.runDirectory = base + QStringLiteral("/proc-hang-run");
    cfg.dataDirectory = base + QStringLiteral("/proc-hang-data");
    cfg.disableNetwork = true;
    cfg.allowTestEnv = true;
    cfg.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"), QStringLiteral("ignore-shutdown"));

    QString err;
    CHECK(proc.start(cfg, &err));
    CHECK(waitUntil([&] { return QFileInfo::exists(proc.controlSocketPath()); }, 5000));
    const TorProcess::StopReport rep = proc.stop(100);
    CHECK(!proc.isRunning());
    CHECK(rep.how == QLatin1String("sigkill"));
    CHECK(rep.cleanedRuntimeFiles);
  }

  // 3. Reject missing binary & group-writable binary
  {
    TorProcess proc;
    TorProcess::Config cfg;
    cfg.torBinaryPath = base + QStringLiteral("/does-not-exist-tor");
    cfg.runDirectory = base + QStringLiteral("/bad-run");
    cfg.dataDirectory = base + QStringLiteral("/bad-data");
    QString err;
    CHECK(!proc.start(cfg, &err));
    CHECK(!proc.isRunning());
  }
  {
    const QString badBin = base + QStringLiteral("/writable-tor");
    QFile::copy(fakeTorBin, badBin);
    ::chmod(QFile::encodeName(badBin).constData(), 0775);
    QString err;
    CHECK(!TorProcess::validateBinaryPath(badBin, &err));
  }

  // 4. Auto-detect real system /usr/bin/tor check is handled by testRealTorOffline()
  std::cout << "PASS tor_process (DisableNetwork 1, SIGKILL escalation, binary/dir validation, cleanup)" << std::endl;
  return 0;
}

QString readSymlinkTarget(const QString &path) {
  char buf[256];
  const ssize_t n = ::readlink(QFile::encodeName(path).constData(), buf, sizeof(buf) - 1);
  if (n <= 0) return {};
  buf[n] = '\0';
  return QString::fromLocal8Bit(buf, static_cast<int>(n));
}

int testRealTorOffline(const QString &base) {
  const QString realTorBin = QStringLiteral("/usr/bin/tor");
  if (!QFileInfo::exists(realTorBin)) {
    std::cout << "NOT TESTED real /usr/bin/tor offline check (system /usr/bin/tor not installed)" << std::endl;
    return 0;
  }

  // 1. Validate official /usr/bin/tor binary (root-owned 0755, non-symlink, non-writable).
  QString err;
  if (!TorProcess::validateBinaryPath(realTorBin, &err)) {
    std::cerr << "[FAIL] validateBinaryPath(/usr/bin/tor): " << err.toStdString() << std::endl;
    return 1;
  }

  // 2. Verify torrc compatibility with `/usr/bin/tor --verify-config` (DisableNetwork 1, Sandbox 1).
  const QString verifyRun = base + QStringLiteral("/real-verify-run");
  const QString verifyData = base + QStringLiteral("/real-verify-data");
  CHECK(makeDir0700(verifyRun));
  CHECK(makeDir0700(verifyData));
  const QString verifyTorrc = verifyRun + QStringLiteral("/torrc");
  {
    TorrcConfig rc;
    rc.dataDirectory = verifyData;
    rc.socksSocketPath = verifyRun + QStringLiteral("/socks.sock");
    rc.controlSocketPath = verifyRun + QStringLiteral("/control.sock");
    rc.cookieAuthFile = verifyRun + QStringLiteral("/control.cookie");
    rc.owningControllerPid = ::getpid();
    rc.disableNetwork = true;
    rc.sandbox = true;
    CHECK(writeTorrcFile(verifyTorrc, rc, &err));

    QProcess verifyProc;
    verifyProc.setProcessChannelMode(QProcess::MergedChannels);
    verifyProc.start(realTorBin, {QStringLiteral("--verify-config"), QStringLiteral("-f"), verifyTorrc});
    CHECK(verifyProc.waitForFinished(10000));
    const QString out = QString::fromUtf8(verifyProc.readAllStandardOutput());
    if (verifyProc.exitCode() != 0 || !out.contains(QLatin1String("Configuration was valid")) ||
        out.contains(QLatin1String("[warn]")) || out.contains(QLatin1String("[err]"))) {
      std::cerr << "[FAIL] tor --verify-config exit=" << verifyProc.exitCode()
                << " output:\n" << out.toStdString() << std::endl;
      return 1;
    }
    std::cout << "PASS real /usr/bin/tor --verify-config (DisableNetwork 1, Sandbox 1, 0 warnings)" << std::endl;
  }

  // 3. Launch real /usr/bin/tor with DisableNetwork 1 inside kernel-isolated network namespace
  //    (CLONE_NEWUSER | CLONE_NEWNET), authenticate with SAFECOOKIE + SO_PEERCRED, verify
  //    control socket, cookie, SocksPort config & fail-closed behavior, shutdown & cleanup.
  {
    TorProcess realTor;
    QStringList torLogs;
    QObject::connect(&realTor, &TorProcess::logLine, &realTor, [&](const QString &l) { torLogs.append(l); });

    TorProcess::Config cfg;
    cfg.torBinaryPath = realTorBin;
    cfg.runDirectory = base + QStringLiteral("/real-tor-run");
    cfg.dataDirectory = base + QStringLiteral("/real-tor-data");
    cfg.disableNetwork = true;
    cfg.sandbox = true;
    cfg.isolateNetworkNamespace = true;  // Kernel-level network isolation!

    if (!realTor.start(cfg, &err)) {
      std::cerr << "[FAIL] realTor.start: " << err.toStdString() << std::endl;
      return 1;
    }
    CHECK(realTor.isRunning() && realTor.pid() > 0 && realTor.isSameProcessAlive());

    // Confirm kernel network namespace isolation (/proc/<tor_pid>/ns/net != /proc/self/ns/net).
    const QString selfNetNs = readSymlinkTarget(QStringLiteral("/proc/self/ns/net"));
    const QString torNetNs = readSymlinkTarget(QStringLiteral("/proc/%1/ns/net").arg(realTor.pid()));
    CHECK(!selfNetNs.isEmpty() && !torNetNs.isEmpty() && selfNetNs != torNetNs);
    std::cout << "PASS kernel netns isolation (parent=" << selfNetNs.toStdString()
              << " tor=" << torNetNs.toStdString() << ")" << std::endl;

    CHECK(waitUntil([&] {
      return QFileInfo::exists(realTor.controlSocketPath()) && QFileInfo::exists(realTor.cookieAuthFile());
    }, 10000));

    // Verify control.sock (0600 socket) and control.cookie (0600, 32 bytes, 1 link).
    struct stat sst {};
    struct stat cst {};
    CHECK(::lstat(QFile::encodeName(realTor.controlSocketPath()).constData(), &sst) == 0);
    CHECK(S_ISSOCK(sst.st_mode) && sst.st_uid == ::getuid() && (sst.st_mode & 0077) == 0);
    CHECK(::lstat(QFile::encodeName(realTor.cookieAuthFile()).constData(), &cst) == 0);
    CHECK(S_ISREG(cst.st_mode) && cst.st_uid == ::getuid() && (cst.st_mode & 0077) == 0 &&
          cst.st_nlink == 1 && cst.st_size == TorControlClient::kCookieSizeBytes);

    // Connect with SAFECOOKIE + SO_PEERCRED UID/PID check.
    TorControlClient ctl;
    bool authed = false;
    QString authFail;
    QString torVer;
    int bootProgress = -1;
    QString bootTag;
    QObject::connect(&ctl, &TorControlClient::authenticated, &ctl, [&] { authed = true; });
    QObject::connect(&ctl, &TorControlClient::authenticationFailed, &ctl, [&](const QString &r) { authFail = r; });
    QObject::connect(&ctl, &TorControlClient::torVersionReceived, &ctl, [&](const QString &v) { torVer = v; });
    QObject::connect(&ctl, &TorControlClient::bootstrapStatusReceived, &ctl,
                     [&](int p, const QString &t, const QString &) { bootProgress = p; bootTag = t; });

    TorControlClient::ConnectConfig cc{realTor.controlSocketPath(), realTor.cookieAuthFile(), realTor.pid(), 5000};
    CHECK(ctl.connectAndAuthenticate(cc, &err));
    CHECK(waitUntil([&] { return authed || !authFail.isEmpty(); }, 5000));
    if (!authed) {
      std::cerr << "[FAIL] real Tor SAFECOOKIE auth failed: " << authFail.toStdString() << std::endl;
      return 1;
    }
    CHECK(ctl.verifiedPeerPid() == realTor.pid());

    // Query version, bootstrap-phase, DisableNetwork, SocksPort, control & socks listeners.
    bool gotDisableNet = false, gotSocksConf = false, gotCtlListeners = false, gotSocksListeners = false;
    QString disableNetVal, socksConfVal, ctlListenersVal, socksListenersVal;
    CHECK(ctl.queryVersion(&err));
    CHECK(ctl.queryBootstrapPhase(&err));
    CHECK(ctl.sendCommand(QStringLiteral("GETCONF DisableNetwork"), [&](const TorControlClient::Reply &r) {
      gotDisableNet = r.ok();
      disableNetVal = r.lines.join(QLatin1String("; "));
    }, &err));
    CHECK(ctl.sendCommand(QStringLiteral("GETCONF SocksPort"), [&](const TorControlClient::Reply &r) {
      gotSocksConf = r.ok();
      socksConfVal = r.lines.join(QLatin1String("; "));
    }, &err));
    CHECK(ctl.sendCommand(QStringLiteral("GETINFO net/listeners/control"), [&](const TorControlClient::Reply &r) {
      gotCtlListeners = r.ok();
      ctlListenersVal = r.lines.join(QLatin1String("; "));
    }, &err));
    CHECK(ctl.sendCommand(QStringLiteral("GETINFO net/listeners/socks"), [&](const TorControlClient::Reply &r) {
      gotSocksListeners = r.ok();
      socksListenersVal = r.lines.join(QLatin1String("; "));
    }, &err));
    CHECK(waitUntil([&] {
      return !torVer.isEmpty() && bootProgress >= 0 && gotDisableNet && gotSocksConf &&
             gotCtlListeners && gotSocksListeners;
    }, 5000));

    CHECK(bootProgress == 0);
    CHECK(disableNetVal.contains(QLatin1String("DisableNetwork=1")));
    CHECK(socksConfVal.contains(QStringLiteral("SocksPort=unix:%1 IsolateSOCKSAuth").arg(realTor.socksSocketPath())));
    CHECK(ctlListenersVal.contains(QStringLiteral("unix:%1").arg(realTor.controlSocketPath())));
    // With DisableNetwork 1, real C Tor refuses to bind non-control listeners (fail-closed):
    const bool socksExistsOnDisk = QFileInfo::exists(realTor.socksSocketPath());
    CHECK(!socksExistsOnDisk);

    std::cout << "PASS real /usr/bin/tor SAFECOOKIE + SO_PEERCRED (version=" << torVer.toStdString()
              << ", pid=" << ctl.verifiedPeerPid()
              << ", bootstrap=" << bootProgress << "% " << bootTag.toStdString()
              << ", control=" << ctlListenersVal.toStdString()
              << ", socksConf=" << socksConfVal.toStdString()
              << ", socksListenerWhileDisableNetwork1=" << socksListenersVal.toStdString() << ")" << std::endl;

    // Graceful shutdown + full artifact cleanup.
    CHECK(ctl.sendShutdown(&err));
    ctl.disconnectFromControl();
    const auto rep = realTor.stop(5000);
    CHECK(!realTor.isRunning() && !realTor.isSameProcessAlive());
    CHECK(rep.cleanedRuntimeFiles);
    CHECK(!QFileInfo::exists(realTor.controlSocketPath()));
    CHECK(!QFileInfo::exists(realTor.socksSocketPath()));
    CHECK(!QFileInfo::exists(realTor.cookieAuthFile()));
    CHECK(!QFileInfo::exists(realTor.torrcPath()));
    std::cout << "PASS real /usr/bin/tor shutdown (" << rep.how.toStdString() << ") & runtime cleanup" << std::endl;
  }

  // 4. TorSessionManager with real /usr/bin/tor (DisableNetwork 1 + real probeLinuxNetworkIsolation)
  //    MUST reach Bootstrapping (0%), MUST NEVER report Connected, and MUST clean up on disable().
  {
    TorSessionManager mgr;
    QList<TorSessionState> history;
    QObject::connect(&mgr, &TorSessionManager::stateChanged, &mgr, [&](TorSessionState next, TorSessionState) {
      history.append(next);
    });
    TorSessionManager::Config cfg;
    cfg.processConfig.torBinaryPath = realTorBin;
    cfg.processConfig.runDirectory = base + QStringLiteral("/real-sm-run");
    cfg.processConfig.dataDirectory = base + QStringLiteral("/real-sm-data");
    cfg.processConfig.disableNetwork = true;
    cfg.processConfig.sandbox = true;
    cfg.processConfig.isolateNetworkNamespace = true;
    cfg.controlReadyTimeoutMs = 10000;
    cfg.bootstrapTimeoutMs = 15000;
    // Leave cfg.isolationProbe empty to exercise REAL probeLinuxNetworkIsolation()!

    if (!mgr.enable(cfg, &err)) {
      std::cerr << "[FAIL] TorSessionManager::enable(real tor): " << err.toStdString() << std::endl;
      return 1;
    }
    CHECK(waitUntil([&] {
      return mgr.state() == TorSessionState::Bootstrapping && !mgr.torVersion().isEmpty();
    }, 10000));
    QThread::msleep(300);
    QCoreApplication::processEvents();
    CHECK(mgr.state() == TorSessionState::Bootstrapping);
    CHECK(mgr.bootstrapProgress() == 0);
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());  // Never Connected while DisableNetwork 1!

    mgr.disable();
    CHECK(mgr.state() == TorSessionState::Disabled);
    CHECK(mgr.torPid() == 0);
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(history == QList<TorSessionState>({TorSessionState::Starting, TorSessionState::Bootstrapping,
                                             TorSessionState::Disconnecting, TorSessionState::Disabled}));
    std::cout << "PASS TorSessionManager with real /usr/bin/tor (real isolation probe, Bootstrapping 0% fail-closed, clean disable)" << std::endl;
  }

  return 0;
}

int testSessionManagerStateMachine(const QString &base, const QString &fakeTorBin) {
  // 1. Default-off policy: zero processes/sockets on init
  {
    TorSessionManager mgr;
    CHECK(TorSessionManager::enabledByDefault() == false);
    CHECK(TorSessionManager::directFallbackAllowed() == false);
    CHECK(mgr.state() == TorSessionState::Disabled);
    CHECK(mgr.torPid() == 0);
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
  }

  auto makeCfg = [&](const QString &tag, const QString &mode, bool disableNet, bool isoOk = true) {
    TorSessionManager::Config c;
    c.processConfig.torBinaryPath = fakeTorBin;
    c.processConfig.runDirectory = base + QStringLiteral("/sm-run-") + tag;
    c.processConfig.dataDirectory = base + QStringLiteral("/sm-data-") + tag;
    c.processConfig.disableNetwork = disableNet;
    c.processConfig.allowTestEnv = true;
    c.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"), mode);
    c.controlReadyTimeoutMs = 5000;
    c.bootstrapTimeoutMs = 5000;
    c.isolationProbe = [isoOk](QString *reason) {
      if (!isoOk && reason) *reason = QStringLiteral("synthetic userns disabled");
      return isoOk;
    };
    return c;
  };

  // 2. Fail-closed when OS network isolation is unavailable (Tor process MUST NOT start!)
  {
    TorSessionManager mgr;
    bool failClosedFired = false;
    QObject::connect(&mgr, &TorSessionManager::failClosedTriggered, &mgr, [&] { failClosedFired = true; });
    QString err;
    CHECK(!mgr.enable(makeCfg(QStringLiteral("no-iso"), QStringLiteral("offline-stay-0"), true, false), &err));
    CHECK(mgr.state() == TorSessionState::Failed);
    CHECK(failClosedFired);
    CHECK(mgr.torPid() == 0);
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    mgr.disable();
    CHECK(mgr.state() == TorSessionState::Disabled);
  }

  // 3. Offline DisableNetwork 1: reaches Bootstrapping (0%), NEVER claims Connected even if peer spoofs 100%!
  {
    TorSessionManager mgr;
    QList<TorSessionState> history;
    QObject::connect(&mgr, &TorSessionManager::stateChanged, &mgr, [&](TorSessionState next, TorSessionState) {
      history.append(next);
    });
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("offline-spoof"), QStringLiteral("offline-spoof-100"), true), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Bootstrapping && mgr.bootstrapProgress() == 100; }, 5000));
    QThread::msleep(150);
    QCoreApplication::processEvents();
    CHECK(mgr.state() == TorSessionState::Bootstrapping);  // MUST NOT be Connected!
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    mgr.disable();
    CHECK(mgr.state() == TorSessionState::Disabled);
    CHECK(history == QList<TorSessionState>({TorSessionState::Starting, TorSessionState::Bootstrapping,
                                             TorSessionState::Disconnecting, TorSessionState::Disabled}));
  }

  // 4. Full verified lifecycle (fake daemon, zero external network):
  //    Disabled -> Starting -> Bootstrapping -> Connected -> Disconnecting -> Disabled
  {
    TorSessionManager mgr;
    QList<TorSessionState> history;
    QObject::connect(&mgr, &TorSessionManager::stateChanged, &mgr, [&](TorSessionState next, TorSessionState) {
      history.append(next);
    });
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("full-ok"), QStringLiteral("bootstrap-complete"), false), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Connected; }, 5000));
    CHECK(mgr.bootstrapProgress() == 100);
    CHECK(mgr.bootstrapTag() == QLatin1String("done"));
    CHECK(!mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(mgr.torVersion() == QLatin1String("0.4.9.17-fake"));
    mgr.disable();
    CHECK(mgr.state() == TorSessionState::Disabled);
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(mgr.torPid() == 0);
    CHECK(history == QList<TorSessionState>({TorSessionState::Starting, TorSessionState::Bootstrapping,
                                             TorSessionState::Connected, TorSessionState::Disconnecting,
                                             TorSessionState::Disabled}));
  }

  // 5. Missing SOCKS socket when bootstrap claims 100% -> MUST fail closed (never Connected!)
  {
    TorSessionManager mgr;
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("no-socks"), QStringLiteral("no-socks-socket"), false), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Failed; }, 5000));
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(mgr.torPid() == 0);
  }

  // 6. Control connection lost while Connected -> fail-closed (Failed, empty SOCKS, no direct fallback)
  {
    TorSessionManager mgr;
    bool failClosedFired = false;
    QObject::connect(&mgr, &TorSessionManager::failClosedTriggered, &mgr, [&] { failClosedFired = true; });
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("drop-ctl"), QStringLiteral("drop-control-after-connected"), false), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Connected; }, 5000));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Failed && failClosedFired; }, 5000));
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(mgr.torPid() == 0);
  }

  // 7. Tor process crashes while Connected -> fail-closed (Failed, empty SOCKS, cleaned artifacts)
  {
    TorSessionManager mgr;
    bool failClosedFired = false;
    QObject::connect(&mgr, &TorSessionManager::failClosedTriggered, &mgr, [&] { failClosedFired = true; });
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("crash-conn"), QStringLiteral("crash-after-connected"), false), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Connected; }, 5000));
    const QString socks = mgr.verifiedSocksSocketPath();
    CHECK(!socks.isEmpty());
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Failed && failClosedFired; }, 5000));
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(!QFileInfo::exists(socks));
  }

  // 8. NETWORK_LIVENESS DOWN while Connected -> fail-closed
  {
    TorSessionManager mgr;
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("liveness-down"), QStringLiteral("liveness-down-after-connected"), false), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Connected; }, 5000));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Failed; }, 5000));
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
  }

  // 9. Bad server hash / auth failure -> Failed
  {
    TorSessionManager mgr;
    QString err;
    CHECK(mgr.enable(makeCfg(QStringLiteral("bad-hash"), QStringLiteral("bad-server-hash"), true), &err));
    CHECK(waitUntil([&] { return mgr.state() == TorSessionState::Failed; }, 5000));
    CHECK(mgr.verifiedSocksSocketPath().isEmpty());
    CHECK(mgr.torPid() == 0);
  }

  std::cout << "PASS tor_session_manager (default-off, isolation gate, 6-state machine, offline guard, crash/disconnect/liveness fail-closed)" << std::endl;
  return 0;
}

}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  bool realTorOnly = false;
  bool fakeOnly = false;
  QString fakeTorBin;
  for (int i = 1; i < argc; ++i) {
    const QString arg = QString::fromLocal8Bit(argv[i]);
    if (arg == QLatin1String("--real-tor-only")) {
      realTorOnly = true;
    } else if (arg == QLatin1String("--fake-only")) {
      fakeOnly = true;
    } else if (fakeTorBin.isEmpty()) {
      fakeTorBin = arg;
    }
  }

  QTemporaryDir temp(QStringLiteral("/tmp/dng-tor-f2-XXXXXX"));
  CHECK(temp.isValid());
  const QString base = QFileInfo(temp.path()).canonicalFilePath();
  CHECK(::chmod(QFile::encodeName(base).constData(), 0700) == 0);

  if (realTorOnly) {
    if (testRealTorOffline(base) != 0) return 1;
    std::cout << "=== REAL TOR F2 OFFLINE TEST PASSED ===" << std::endl;
    return 0;
  }

  if (fakeTorBin.isEmpty()) {
    fakeTorBin = QCoreApplication::applicationDirPath() + QStringLiteral("/dalinira-tor-fake-daemon");
  }
  if (!QFileInfo::exists(fakeTorBin)) {
    std::cerr << "FAIL: fake tor binary missing: " << fakeTorBin.toStdString() << std::endl;
    return 2;
  }

  // Stage a private 0700 copy of the fake Tor binary so tests stay resilient to
  // permissive build umasks (e.g., 0000/0002) without weakening validateBinaryPath.
  const QString stagedFakeTor = base + QStringLiteral("/fake-tor");
  CHECK(QFile::copy(fakeTorBin, stagedFakeTor));
  CHECK(::chmod(QFile::encodeName(stagedFakeTor).constData(), 0700) == 0);

  if (testTorrcWriter(base) != 0) return 1;
  if (testControlClientWithFakeServer(base) != 0) return 1;
  if (testTorProcessLifecycle(base, stagedFakeTor) != 0) return 1;
  if (!fakeOnly) {
    if (testRealTorOffline(base) != 0) return 1;
  }
  if (testSessionManagerStateMachine(base, stagedFakeTor) != 0) return 1;

  std::cout << "=== ALL TOR F2 CORE TESTS PASSED ===" << std::endl;
  return 0;
}
