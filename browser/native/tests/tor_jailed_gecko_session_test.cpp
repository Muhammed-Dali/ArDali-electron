// Tor Gecko tab T1: a GeckoSession whose host runs inside TorNetworkJail.
// Headless, offline: the host is gecko_fake_host laid out as a GRE's
// `firefox`, the Tor SOCKS5 socket is a local listener nobody answers, and
// no Tor daemon or network is involved. Real bwrap and kernel namespaces.
#include "engine/gecko/gecko_ipc_server.h"
#include "engine/gecko/gecko_runtime.h"
#include "engine/gecko/gecko_session.h"
#include "tor/tor_gecko_controller.h"
#include "tor/tor_jailed_gecko_host.h"
#include "tor/tor_session_manager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QThread>
#include <QUrl>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

using dalinira::engine::GeckoHostProcess;
using dalinira::engine::GeckoIpcServer;
using dalinira::engine::GeckoRequest;
using dalinira::engine::GeckoRuntime;
using dalinira::engine::GeckoSession;
using dalinira::tor::TorGeckoController;
using dalinira::tor::TorGeckoProfileConfig;
using dalinira::tor::TorJailedGeckoHost;
using dalinira::tor::TorNetworkJail;
using dalinira::tor::TorSessionManager;

namespace {

bool waitUntil(const std::function<bool()> &condition, int timeoutMs = 15000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeoutMs) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return true;
}

constexpr QFile::Permissions kFileMode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
constexpr QFile::Permissions kExecMode = kFileMode | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;

bool writeFile(const QString &path, const QByteArray &content, QFile::Permissions permissions) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.setPermissions(permissions);
}

QString privateDir(const QString &path) {
  CHECK(QDir().mkpath(path));
  CHECK(::chmod(QFile::encodeName(path).constData(), 0700) == 0);
  return path;
}

// gecko_fake_host laid out like Gecko's dist/bin (as gecko_adapter_test does).
QString makeFakeRuntime(const QString &dir) {
  CHECK(QDir().mkpath(dir + QStringLiteral("/modules")));
  CHECK(::chmod(QFile::encodeName(dir).constData(), 0755) == 0);
  CHECK(QFile::copy(QStringLiteral(DALINIRA_GECKO_FAKE_HOST), dir + QStringLiteral("/firefox")));
  CHECK(QFile(dir + QStringLiteral("/firefox")).setPermissions(kExecMode));
  CHECK(writeFile(dir + QStringLiteral("/libxul.so"), {}, kFileMode));
  CHECK(writeFile(dir + QStringLiteral("/plugin-container"), {}, kExecMode));
  CHECK(writeFile(dir + QStringLiteral("/platform.ini"), "[Build]\nMilestone=160.0a1\n", kFileMode));
  CHECK(writeFile(dir + QStringLiteral("/modules/AppConstants.sys.mjs"), "  NIGHTLY_BUILD: true,\n", kFileMode));
  return QFileInfo(dir).canonicalFilePath();
}

QString exeOf(qint64 pid) { return QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(pid)); }

QByteArray readProc(qint64 pid, const QString &relative) {
  QFile file(QStringLiteral("/proc/%1/%2").arg(pid).arg(relative));
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Verifies that /home inside the jail is an isolated tmpfs exposing zero host
// user files. If an allowed read-only mount (e.g. gecko-host in a dev build
// tree under /home/<user>/...) sits beneath /home, bwrap creates only empty
// single-component mountpoint stubs along that exact path; every intermediate
// directory (including hidden entries) must hold strictly those stubs and
// nothing else.
void verifyJailedHomeIsolation(qint64 geckoPid, const QStringList &allowedMounts) {
  QHash<QString, QStringList> expectedChildren;
  for (const QString &raw : allowedMounts) {
    const QString canonical = QFileInfo(raw).canonicalFilePath();
    const QString path = canonical.isEmpty() ? QDir::cleanPath(raw) : canonical;
    if (!path.startsWith(QLatin1String("/home/"))) continue;
    const QStringList parts = path.mid(6).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString prefix = QStringLiteral("/home");
    for (const QString &part : parts) {
      QStringList &kids = expectedChildren[prefix];
      if (!kids.contains(part)) kids.append(part);
      prefix += QLatin1Char('/') + part;
    }
  }
  const QDir::Filters allReal = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
  const QString rootPrefix = QStringLiteral("/proc/%1/root").arg(geckoPid);
  if (expectedChildren.isEmpty()) {
    CHECK(QDir(rootPrefix + QStringLiteral("/home")).entryList(allReal).isEmpty());
  } else {
    for (auto it = expectedChildren.cbegin(); it != expectedChildren.cend(); ++it) {
      QStringList actual = QDir(rootPrefix + it.key()).entryList(allReal);
      QStringList expected = it.value();
      actual.sort();
      expected.sort();
      if (actual != expected) {
        std::cout << "jailed home mismatch at " << it.key().toStdString()
                  << ": actual=" << actual.join(',').toStdString()
                  << " expected=" << expected.join(',').toStdString() << std::endl;
      }
      CHECK(actual == expected);
    }
  }
  const QString hostHome = QDir::cleanPath(QDir::homePath());
  for (const QString &sensitive : {QStringLiteral("/.config"), QStringLiteral("/.local"), QStringLiteral("/.ssh"),
                                   QStringLiteral("/.config/DaliNira"), QStringLiteral("/.local/share/DaliNira")}) {
    CHECK(!QFileInfo::exists(rootPrefix + hostHome + sensitive));
  }
}

struct Fixture {
  QString base;
  QString gre;  // canonical
  QString runtimeRoot;
  QString ipcRoot;
  QString normal;  // stands for the normal DaliNira profile/data directory
  QString socksDir;
  QLocalServer socks;  // never answers: no Tor, no network
};

void setUp(Fixture &f) {
  char templ[] = "/tmp/dng-t1-XXXXXX";  // short: host.sock paths are limited to 103 bytes
  CHECK(::mkdtemp(templ));
  f.base = QString::fromLocal8Bit(templ);
  f.gre = makeFakeRuntime(f.base + QStringLiteral("/gre"));
  f.runtimeRoot = privateDir(f.base + QStringLiteral("/r"));
  f.ipcRoot = privateDir(f.base + QStringLiteral("/i"));
  f.normal = privateDir(f.base + QStringLiteral("/normal"));
  f.socksDir = privateDir(f.base + QStringLiteral("/s"));
  f.socks.setSocketOptions(QLocalServer::UserAccessOption);
  CHECK(f.socks.listen(f.socksDir + QStringLiteral("/socks.sock")));
  CHECK(::chmod(QFile::encodeName(f.socksDir + QStringLiteral("/socks.sock")).constData(), 0600) == 0);
}

TorJailedGeckoHost::JailSettings jailSettings(const Fixture &f) {
  TorJailedGeckoHost::JailSettings settings;
  settings.torSocksSocketPath = f.socksDir + QStringLiteral("/socks.sock");
  settings.forbiddenNormalDirectories = {f.normal};
  return settings;
}

GeckoSession::Config sessionConfig(const Fixture &f, TorJailedGeckoHost **created) {
  GeckoSession::Config config;
  config.runtime = {f.gre, QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR)};
  config.runtimeRoot = f.runtimeRoot;
  config.ipcRoot = f.ipcRoot;
  config.display = GeckoHostProcess::Display::Headless;
  const auto settings = jailSettings(f);
  config.hostFactory = [settings, created](QObject *parent) -> GeckoHostProcess * {
    auto *host = new TorJailedGeckoHost(settings, parent);
    if (created) *created = host;
    return host;
  };
  return config;
}

// 1. The jailed session authenticates over /run/dng-ipc; the host has only
//    loopback, an empty resolv.conf and no /home; the stop leaves nothing.
void checkJailedSessionReady(Fixture &f) {
  GeckoSession session;
  TorJailedGeckoHost *host = nullptr;
  QString error;
  const bool started = session.start(sessionConfig(f, &host), &error);
  if (!started) std::cout << "start: " << error.toStdString() << std::endl;
  CHECK(started && host);
  const bool ready = waitUntil([&] { return session.state() == GeckoSession::State::Ready; });
  if (!ready) std::cout << host->output().toStdString() << std::endl;
  CHECK(ready);

  const qint64 launcher = session.hostPid();
  CHECK(launcher > 0 && exeOf(launcher) == QStringLiteral("/usr/bin/bwrap"));
  const QString firefox = f.gre + QStringLiteral("/firefox");
  qint64 gecko = 0;
  const auto tree = session.hostProcesses();
  for (const auto &id : tree)
    if (exeOf(id.pid) == firefox && !gecko) gecko = id.pid;
  CHECK(gecko > 0 && gecko != launcher);
  std::cout << "PASS jailed session Ready: launcher bwrap " << launcher << ", authenticated GRE peer " << gecko
            << std::endl;

  // Network: the host's namespace has only lo and no routes.
  const QList<QByteArray> devLines = readProc(gecko, QStringLiteral("net/dev")).split('\n');
  QStringList interfaces;
  for (const QByteArray &line : devLines)
    if (line.contains(':')) interfaces << QString::fromLatin1(line.left(line.indexOf(':')).trimmed());
  CHECK(interfaces == QStringList{QStringLiteral("lo")});
  const QList<QByteArray> routeLines = readProc(gecko, QStringLiteral("net/route")).trimmed().split('\n');
  CHECK(routeLines.size() <= 1);  // header only, zero routes
  const QByteArray resolv = readProc(gecko, QStringLiteral("root/etc/resolv.conf"));
  CHECK(resolv.contains("direct OS DNS disabled") && !resolv.contains("nameserver"));
  verifyJailedHomeIsolation(gecko, {QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR)});
  CHECK(!QFileInfo::exists(QStringLiteral("/proc/%1/root%2").arg(gecko).arg(f.normal)));
  const QList<QByteArray> envEntries = readProc(gecko, QStringLiteral("environ")).split('\0');
  CHECK(envEntries.contains("DNG_IPC_SOCKET=/run/dng-ipc/host.sock"));
  CHECK(envEntries.contains("DNG_TOR_JAILED=1"));
  CHECK(envEntries.contains("MOZ_HEADLESS=1"));
  CHECK(envEntries.contains("MOZ_AVOID_OPENGL_ALTOGETHER=1"));
  for (const QByteArray &entry : envEntries) {
    CHECK(!entry.startsWith("DBUS_SESSION_BUS_ADDRESS="));
    CHECK(!entry.startsWith("MOZ_DISABLE_CONTENT_SANDBOX="));
    CHECK(!entry.startsWith("http_proxy=") && !entry.startsWith("https_proxy=") && !entry.startsWith("all_proxy="));
  }
  const QString runDir = session.runDirectory();
  QFile userJs(runDir + QStringLiteral("/tor-profile/user.js"));
  CHECK(userJs.open(QIODevice::ReadOnly));
  const QByteArray prefs = userJs.readAll();
  CHECK(prefs.contains("\"dalinira.tor.mode\", true"));
  CHECK(prefs.contains("file:///run/tor-socks/socks.sock"));
  CHECK(prefs.contains("\"network.proxy.socks5_remote_dns\", true"));
  CHECK(prefs.contains("\"network.proxy.allow_bypass\", false"));
  CHECK(prefs.contains("\"network.proxy.failover_direct\", false"));
  CHECK(prefs.contains("\"network.dns.disabled\", true"));
  CHECK(prefs.contains("\"media.peerconnection.enabled\", false"));
  CHECK(prefs.contains("\"dalinira.tor.disableBundledExtensions\", true"));
  CHECK(prefs.contains("\"security.sandbox.content.level\", 6"));
  CHECK(prefs.contains("\"security.sandbox.content.write_path_whitelist\", \"\""));
  CHECK(prefs.contains("\"security.sandbox.content.read_path_whitelist\", \"\""));
  CHECK(prefs.contains("\"security.sandbox.content.syscall_whitelist\", \"\""));
  CHECK(prefs.contains("\"security.sandbox.socket.process.level\", 2"));
  std::cout << "PASS jailed host: only lo, zero routes, empty resolv.conf, no /home or normal profile, Sandbox Level 6 + Tor user.js"
            << std::endl;

  GeckoRequest *shutdown = session.shutdown();
  CHECK(shutdown && waitUntil([&] { return shutdown->isFinished(); }));
  const QJsonObject stop = session.stopHost(5000);
  CHECK(stop.value(QStringLiteral("jailed")).toBool());
  CHECK(!QFileInfo::exists(runDir));
  CHECK(waitUntil([&] {
    for (const auto &id : tree)
      if (GeckoHostProcess::isSameProcess(id)) return false;
    return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(launcher)) || exeOf(launcher) != QStringLiteral("/usr/bin/bwrap");
  }));
  std::cout << "PASS jailed stop: launcher and every descendant gone (" << stop.value("how").toString().toStdString()
            << ")" << std::endl;
}

// 2. The descendant admission refuses missing SO_PEERPIDFD, PID reuse, wrong
//    executable, -contentproc children, non-descendants, depth violations and
//    second peers, while preserving exact-pid auth for direct hosts.
bool fakeHostAdmitted(const Fixture &f, const QString &name,
                      const std::function<void(GeckoIpcServer &, qint64 self, qint64 stranger, qint64 fakePid)> &admit,
                      const QStringList &extraArgs = {},
                      bool *secondPeerRejectedOut = nullptr) {
  GeckoIpcServer server;
  server.setHelloTimeout(3000);
  QString error;
  CHECK(server.listen(f.ipcRoot + QStringLiteral("/") + name, &error));
  QProcess stranger;  // a sibling of the fake host, not its ancestor
  stranger.start(QStringLiteral("/usr/bin/sleep"), {QStringLiteral("30")});
  CHECK(stranger.waitForStarted());
  QProcess fake;
  QProcessEnvironment env;
  env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin"));
  env.insert(QStringLiteral("DNG_IPC_SOCKET"), server.socketPath());
  env.insert(QStringLiteral("DNG_IPC_TOKEN_FILE"), server.tokenFilePath());
  env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
  fake.setProcessEnvironment(env);
  const QString profile = privateDir(f.base + QStringLiteral("/p-") + name);
  QStringList args{QStringLiteral("-profile"), profile};
  args.append(extraArgs);
  fake.start(f.gre + QStringLiteral("/firefox"), args);
  CHECK(fake.waitForStarted());
  admit(server, QCoreApplication::applicationPid(), stranger.processId(), fake.processId());
  const bool admitted = waitUntil([&] { return server.isAuthenticated(); }, 4000);
  if (admitted && secondPeerRejectedOut) {
    bool rejected = false;
    QObject::connect(&server, &GeckoIpcServer::connectionRejected, &server, [&](const QString &) { rejected = true; });
    QLocalSocket intruder;
    intruder.connectToServer(server.socketPath());
    waitUntil([&] { return rejected; }, 2000);
    *secondPeerRejectedOut = rejected;
    intruder.abort();
  }
  server.shutdown();
  fake.kill();
  fake.waitForFinished(3000);
  stranger.kill();
  stranger.waitForFinished(3000);
  return admitted;
}

void checkDescendantAdmission(const Fixture &f) {
  const QString selfExe = exeOf(QCoreApplication::applicationPid());
  const qint64 selfPid = QCoreApplication::applicationPid();
  const qint64 parentPid = ::getppid();
  const quint64 parentStart = GeckoIpcServer::processStartTime(parentPid);
  CHECK(!selfExe.isEmpty() && parentStart > 0);

  // 2a. Fail-closed when SO_PEERPIDFD is unavailable (non-socket fd and -1).
  {
    int pfd[2]{-1, -1};
    CHECK(::pipe(pfd) == 0);
    QString why;
    CHECK(!GeckoIpcServer::verifyJailedPeer(pfd[0], selfPid, parentPid, parentStart, selfExe, 2, &why));
    CHECK(why.contains(QStringLiteral("SO_PEERPIDFD")));
    why.clear();
    CHECK(!GeckoIpcServer::verifyJailedPeer(-1, selfPid, parentPid, parentStart, selfExe, 2, &why));
    CHECK(why.contains(QStringLiteral("SO_PEERPIDFD")));
    ::close(pfd[0]);
    ::close(pfd[1]);
  }

  // 2b. Real AF_UNIX socketpair: pinned start-time succeeds; mismatched
  //     ancestor start-time (PID reuse) and depth bounds fail closed.
  {
    int sv[2]{-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    QString why;
    CHECK(GeckoIpcServer::verifyJailedPeer(sv[0], selfPid, parentPid, parentStart, selfExe, 1, &why));
    why.clear();
    CHECK(!GeckoIpcServer::verifyJailedPeer(sv[0], selfPid, parentPid, parentStart + 1, selfExe, 1, &why));
    CHECK(why.contains(QStringLiteral("pid reused")));
    why.clear();
    CHECK(!GeckoIpcServer::verifyJailedPeer(sv[0], selfPid, parentPid, 0, selfExe, 1, &why));
    why.clear();
    CHECK(!GeckoIpcServer::verifyJailedPeer(sv[0], selfPid, parentPid, parentStart, selfExe, 0, &why));
    why.clear();
    CHECK(!GeckoIpcServer::verifyJailedPeer(sv[0], selfPid, parentPid, parentStart, selfExe, 99, &why));
    ::close(sv[0]);
    ::close(sv[1]);
  }

  // 2c. Exited/reaped peer whose SO_PEERPIDFD refers to a dead child fails closed.
  {
    const QString sockPath = f.ipcRoot + QStringLiteral("/reaped-peer.sock");
    const QByteArray enc = QFile::encodeName(sockPath);
    ::unlink(enc.constData());
    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(listenFd >= 0);
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    CHECK(static_cast<size_t>(enc.size()) < sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, enc.constData(), static_cast<size_t>(enc.size()) + 1);
    CHECK(::bind(listenFd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(listenFd, 2) == 0);

    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
      ::close(listenFd);
      const int cfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      if (cfd >= 0) {
        (void)::connect(cfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
        ::close(cfd);
      }
      ::_exit(0);
    }
    const int acceptedFd = ::accept(listenFd, nullptr, nullptr);
    CHECK(acceptedFd >= 0);
    int st = 0;
    CHECK(::waitpid(child, &st, 0) == child);
    QString why;
    CHECK(!GeckoIpcServer::verifyJailedPeer(acceptedFd, child, selfPid, GeckoIpcServer::processStartTime(selfPid),
                                            selfExe, 1, &why));
    ::close(acceptedFd);
    ::close(listenFd);
    ::unlink(enc.constData());
  }
  std::cout << "PASS IPC pidfd guards: missing SO_PEERPIDFD, ancestor PID reuse, and exited peer all refused fail-closed"
            << std::endl;

  const QString firefox = f.gre + QStringLiteral("/firefox");
  bool secondRejected = false;
  CHECK(fakeHostAdmitted(
      f, QStringLiteral("ok"),
      [&](GeckoIpcServer &s, qint64 self, qint64, qint64) { s.setExpectedPeerDescendant(self, firefox, 1); }, {},
      &secondRejected));
  CHECK(secondRejected);
  CHECK(!fakeHostAdmitted(f, QStringLiteral("exe"), [&](GeckoIpcServer &s, qint64 self, qint64, qint64) {
    s.setExpectedPeerDescendant(self, QStringLiteral("/usr/bin/sleep"), 2);
  }));
  CHECK(!fakeHostAdmitted(f, QStringLiteral("anc"), [&](GeckoIpcServer &s, qint64, qint64 stranger, qint64) {
    s.setExpectedPeerDescendant(stranger, firefox, 2);
  }));
  CHECK(!fakeHostAdmitted(f, QStringLiteral("dep"), [&](GeckoIpcServer &s, qint64 self, qint64, qint64) {
    s.setExpectedPeerDescendant(self, firefox, 0);
  }));
  CHECK(!fakeHostAdmitted(
      f, QStringLiteral("cproc"),
      [&](GeckoIpcServer &s, qint64 self, qint64, qint64) { s.setExpectedPeerDescendant(self, firefox, 2); },
      {QStringLiteral("-contentproc")}));
  // Direct host exact-pid rule is preserved unchanged (wrong pid refused, exact pid accepted).
  CHECK(!fakeHostAdmitted(f, QStringLiteral("pid-bad"), [&](GeckoIpcServer &s, qint64 self, qint64, qint64) {
    s.setExpectedPeerPid(self);
  }));
  CHECK(fakeHostAdmitted(f, QStringLiteral("pid-ok"), [&](GeckoIpcServer &s, qint64, qint64, qint64 fakePid) {
    s.setExpectedPeerPid(fakePid);
  }));
  std::cout << "PASS IPC admission: pinned GRE descendant only (wrong exe, non-descendant, depth 0, -contentproc, second peer refused; direct exact-pid preserved)"
            << std::endl;
}

// 3. Launch refusals: Tor not connected, a profile or run dir inside a normal
//    directory, non-headless displays, test input, test extension, missing SOCKS.
void checkRefusals(Fixture &f) {
  TorGeckoController controller;
  TorJailedGeckoHost::JailSettings settings;
  QString error;
  CHECK(!TorJailedGeckoHost::settingsFromController(controller, {f.normal}, &settings, &error));
  CHECK(error.contains(QStringLiteral("not connected")));

  {
    GeckoSession session;
    GeckoSession::Config cfg = sessionConfig(f, nullptr);
    cfg.hostFactory = {};
    TorJailedGeckoHost::SessionOptions opts;
    opts.forbiddenNormalDirectories = {f.normal};
    QString why;
    CHECK(!TorJailedGeckoHost::startSession(controller, session, cfg, opts, &why));
    CHECK(why.contains(QStringLiteral("not connected")));
    CHECK(session.hostPid() == 0 && !session.hostIsRunning());
  }

  auto refused = [&](const std::function<void(GeckoSession::Config &)> &change, const char *fragment) {
    GeckoSession session;
    GeckoSession::Config config = sessionConfig(f, nullptr);
    change(config);
    QString why;
    const bool ok = session.start(config, &why);
    if (ok || !why.contains(QString::fromLatin1(fragment))) std::cout << "refusal: " << why.toStdString() << std::endl;
    CHECK(!ok && why.contains(QString::fromLatin1(fragment)));
    CHECK(session.hostPid() == 0 && !session.hostIsRunning());
  };
  refused([&](GeckoSession::Config &c) { c.profileDirectory = f.normal + QStringLiteral("/tor"); }, "overlap");
  refused([&](GeckoSession::Config &c) { c.runtimeRoot = f.normal; }, "overlap");
  refused([&](GeckoSession::Config &c) { c.testInput = true; }, "no test input");
  refused([&](GeckoSession::Config &c) { c.testExtensionXpi = f.base + QStringLiteral("/ext.xpi"); }, "no test input");
  std::cout << "PASS refusals: Tor not connected, profile/run overlap with normal dir, test input, test extension" << std::endl;

  for (const auto disp : {GeckoHostProcess::Display::X11, GeckoHostProcess::Display::SoftwareX11,
                          GeckoHostProcess::Display::IntelGpuWaylandPrototype}) {
    GeckoHostProcess::Config launch;
    launch.runtime.executable = f.gre + QStringLiteral("/firefox");
    launch.display = disp;
    error.clear();
    CHECK(!TorJailedGeckoHost::jailConfigFor(launch, jailSettings(f), nullptr, nullptr, nullptr, &error));
    CHECK(error.contains(QStringLiteral("headless or private software Wayland")));
  }
  {
    GeckoHostProcess::Config launch;
    launch.runtime.executable = f.gre + QStringLiteral("/firefox");
    launch.display = GeckoHostProcess::Display::SoftwareWaylandPrototype;
    error.clear();
    CHECK(!TorJailedGeckoHost::jailConfigFor(launch, jailSettings(f), nullptr, nullptr, nullptr, &error));
    CHECK(error.contains(QStringLiteral("private Wayland socket")));
  }

  {
    GeckoHostProcess::Config launch;
    launch.runtime.executable = f.gre + QStringLiteral("/firefox");
    launch.runtime.greDirectory = f.gre;
    launch.runtime.hostApplicationDirectory = QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR);
    launch.display = GeckoHostProcess::Display::Headless;
    launch.runDirectory = f.runtimeRoot + QStringLiteral("/valid-run");
    launch.socketPath = f.ipcRoot + QStringLiteral("/host.sock");
    launch.tokenFile = f.ipcRoot + QStringLiteral("/token");

    TorJailedGeckoHost::JailSettings emptySocks = jailSettings(f);
    emptySocks.torSocksSocketPath.clear();
    error.clear();
    CHECK(!TorJailedGeckoHost::jailConfigFor(launch, emptySocks, nullptr, nullptr, nullptr, &error));
    CHECK(error.contains(QStringLiteral("SOCKS5")));

    GeckoHostProcess::Config badIpc = launch;
    badIpc.tokenFile = f.runtimeRoot + QStringLiteral("/token");
    error.clear();
    CHECK(!TorJailedGeckoHost::jailConfigFor(badIpc, jailSettings(f), nullptr, nullptr, nullptr, &error));
    CHECK(error.contains(QStringLiteral("one private directory")));

    TorNetworkJail::Config jailCfg;
    CHECK(TorJailedGeckoHost::jailConfigFor(launch, jailSettings(f), &jailCfg, nullptr, nullptr, &error));
    CHECK(jailCfg.displayMode == TorNetworkJail::DisplayMode::Headless);
    CHECK(jailCfg.enableGpu == false);
  }
  std::cout << "PASS refusals: only headless + software WebRender in T1, SOCKS5 & IPC dir validated" << std::endl;
}

// 4. TorGeckoController lifecycle: Tor crash -> immediate fail-closed teardown
//    (zero surviving processes, ephemeral dir removed, normal profile untouched);
//    controller disable and New Identity also tear down the jailed GeckoSession.
void checkControllerTorLossAndLifecycle(Fixture &f, const QString &fakeTorBin) {
  const QString stagedFakeTor = f.base + QStringLiteral("/fake-tor");
  CHECK(QFile::copy(fakeTorBin, stagedFakeTor));
  CHECK(::chmod(QFile::encodeName(stagedFakeTor).constData(), 0700) == 0);

  const QString normalVault = f.normal + QStringLiteral("/lang-vault.db");
  const QString normalCookies = f.normal + QStringLiteral("/cookies.sqlite");
  CHECK(writeFile(normalVault, "NORMAL_LANG_VAULT_T1", kFileMode));
  CHECK(writeFile(normalCookies, "NORMAL_COOKIES_T1", kFileMode));

  auto baseSessionCfg = [&]() {
    GeckoSession::Config cfg;
    cfg.runtime = {f.gre, QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR)};
    cfg.runtimeRoot = f.runtimeRoot;
    cfg.ipcRoot = f.ipcRoot;
    cfg.display = GeckoHostProcess::Display::Headless;
    return cfg;
  };

  // 4A. Fake Tor crashes after Connected -> jailed GeckoSession torn down fail-closed!
  {
    TorGeckoController ctrl;
    bool failClosedFired = false;
    QObject::connect(&ctrl, &TorGeckoController::torGeckoFailClosed, &ctrl, [&](const QString &) {
      failClosedFired = true;
    });

    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = stagedFakeTor;
    smCfg.processConfig.runDirectory = f.base + QStringLiteral("/tor-crash-run");
    smCfg.processConfig.dataDirectory = f.base + QStringLiteral("/tor-crash-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("bootstrap-complete"));
    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 8000));

    GeckoSession session;
    bool sessionDisconnected = false;
    QObject::connect(&session, &GeckoSession::disconnected, &session, [&](const QString &) {
      sessionDisconnected = true;
    });
    TorJailedGeckoHost::SessionOptions opts;
    opts.forbiddenNormalDirectories = {f.normal};
    TorJailedGeckoHost *host = nullptr;
    CHECK(TorJailedGeckoHost::startSession(ctrl, session, baseSessionCfg(), opts, &err, &host));
    CHECK(host != nullptr);
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 10000));
    CHECK(ctrl.isJailedProcessRunning());

    const qint64 launcherPid = session.hostPid();
    const auto tree = session.hostProcesses();
    const QString runDir = session.runDirectory();
    const qint64 torPid = ctrl.sessionManager()->torPid();
    CHECK(launcherPid > 0 && !tree.isEmpty() && !runDir.isEmpty() && torPid > 0);

    // Refuse launching a second jailed session while one is already active.
    GeckoSession second;
    QString dupErr;
    CHECK(!TorJailedGeckoHost::startSession(ctrl, second, baseSessionCfg(), opts, &dupErr));
    CHECK(dupErr.contains(QStringLiteral("already running")));

    // Deterministically crash the fake Tor daemon while the jailed GeckoSession is Ready.
    CHECK(::kill(static_cast<pid_t>(torPid), SIGKILL) == 0);

    CHECK(waitUntil([&] {
      return failClosedFired && ctrl.wasFailClosedTripped() && session.state() == GeckoSession::State::Stopped;
    }, 10000));
    CHECK(sessionDisconnected);
    CHECK(!ctrl.isTorConnected());
    CHECK(!ctrl.isJailedProcessRunning());
    CHECK(!session.hostIsRunning() && session.hostPid() == 0);
    CHECK(!QFileInfo::exists(runDir));
    CHECK(waitUntil([&] {
      for (const auto &id : tree)
        if (GeckoHostProcess::isSameProcess(id)) return false;
      return ::kill(static_cast<pid_t>(launcherPid), 0) == -1 && errno == ESRCH;
    }, 5000));
    std::cout << "PASS controller Tor-crash fail-closed: jailed session stopped, zero leftovers, run dir wiped"
              << std::endl;
  }

  // 4B. Controller shutdownAll() (Tor disable) while jailed session is Ready.
  {
    TorGeckoController ctrl;
    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = stagedFakeTor;
    smCfg.processConfig.runDirectory = f.base + QStringLiteral("/tor-disable-run");
    smCfg.processConfig.dataDirectory = f.base + QStringLiteral("/tor-disable-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("bootstrap-complete"));
    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 8000));

    GeckoSession session;
    TorJailedGeckoHost::SessionOptions opts;
    opts.forbiddenNormalDirectories = {f.normal};
    CHECK(TorJailedGeckoHost::startSession(ctrl, session, baseSessionCfg(), opts, &err));
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 10000));
    const qint64 launcherPid = session.hostPid();
    const auto tree = session.hostProcesses();
    const QString runDir = session.runDirectory();

    ctrl.shutdownAll();
    CHECK(!ctrl.isTorConnected());
    CHECK(!ctrl.isJailedProcessRunning());
    CHECK(session.state() == GeckoSession::State::Stopped && !session.hostIsRunning());
    CHECK(!QFileInfo::exists(runDir));
    CHECK(waitUntil([&] {
      for (const auto &id : tree)
        if (GeckoHostProcess::isSameProcess(id)) return false;
      return ::kill(static_cast<pid_t>(launcherPid), 0) == -1 && errno == ESRCH;
    }, 5000));
    std::cout << "PASS controller disable: jailed session torn down cleanly, zero leftovers" << std::endl;
  }

  // 4C. Controller requestNewIdentity() while jailed session is Ready.
  {
    TorGeckoController ctrl;
    TorSessionManager::Config smCfg;
    smCfg.processConfig.torBinaryPath = stagedFakeTor;
    smCfg.processConfig.runDirectory = f.base + QStringLiteral("/tor-newnym-run");
    smCfg.processConfig.dataDirectory = f.base + QStringLiteral("/tor-newnym-data");
    smCfg.processConfig.disableNetwork = false;
    smCfg.processConfig.allowTestEnv = true;
    smCfg.processConfig.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"),
                                               QStringLiteral("bootstrap-complete"));
    QString err;
    CHECK(ctrl.sessionManager()->enable(smCfg, &err));
    CHECK(waitUntil([&] { return ctrl.isTorConnected(); }, 8000));

    const QString identityRoot = privateDir(f.base + QStringLiteral("/ids"));
    const QString initialProfile = privateDir(identityRoot + QStringLiteral("/id-0"));
    GeckoSession session;
    GeckoSession::Config cfg = baseSessionCfg();
    cfg.profileDirectory = initialProfile;
    TorJailedGeckoHost::SessionOptions opts;
    opts.forbiddenNormalDirectories = {f.normal};
    CHECK(TorJailedGeckoHost::startSession(ctrl, session, cfg, opts, &err));
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 10000));
    const auto tree = session.hostProcesses();
    CHECK(writeFile(initialProfile + QStringLiteral("/cookies.sqlite"), "TOR_EPHEMERAL_COOKIE", kFileMode));

    TorNetworkJail::Config jcfg;
    jcfg.forbiddenNormalDirectories = {f.normal};
    TorGeckoProfileConfig pcfg;
    const auto res = ctrl.requestNewIdentity(jcfg, pcfg, QString(), {}, identityRoot, false, false);
    if (!res.ok) std::cout << "requestNewIdentity error: " << res.error.toStdString() << std::endl;
    CHECK(res.ok);
    CHECK(res.oldProcessTerminated && res.oldProcessVerifiedGone);
    CHECK(res.oldProfileWiped && !QFileInfo::exists(initialProfile));
    CHECK(res.signalNewNymSent);
    CHECK(session.state() == GeckoSession::State::Stopped && !session.hostIsRunning());
    CHECK(waitUntil([&] {
      for (const auto &id : tree)
        if (GeckoHostProcess::isSameProcess(id)) return false;
      return true;
    }, 5000));
    ctrl.shutdownAll();
    std::cout << "PASS controller New Identity: old jailed session terminated & wiped, SIGNAL NEWNYM sent"
              << std::endl;
  }

  // Normal DaliNira files remain 100% untouched.
  QFile vf(normalVault);
  QFile cf(normalCookies);
  CHECK(vf.open(QIODevice::ReadOnly) && vf.readAll() == "NORMAL_LANG_VAULT_T1");
  CHECK(cf.open(QIODevice::ReadOnly) && cf.readAll() == "NORMAL_COOKIES_T1");
}

// Opt-in real GRE headless verification (--real-gecko): confirms real Gecko
// authenticates inside TorNetworkJail over /run/dng-ipc and reports
// sandboxedChildren (Sandbox Level 6 preserved inside bwrap userns, never lowered).
int runRealGeckoSandboxCheck() {
  QStringList problems;
  const auto validated = GeckoRuntime::validate(GeckoRuntime::developmentPaths(), &problems);
  if (!validated.isValid()) {
    std::cout << "[FAIL] real Gecko runtime invalid: " << problems.join(QStringLiteral("; ")).toStdString()
              << std::endl;
    return 1;
  }
  char templ[] = "/tmp/dng-t1r-XXXXXX";
  CHECK(::mkdtemp(templ));
  const QString base = QString::fromLocal8Bit(templ);
  const QString runtimeRoot = privateDir(base + QStringLiteral("/r"));
  const QString ipcRoot = privateDir(base + QStringLiteral("/i"));
  const QString normal = privateDir(base + QStringLiteral("/normal"));
  const QString socksDir = privateDir(base + QStringLiteral("/s"));
  QLocalServer socks;
  socks.setSocketOptions(QLocalServer::UserAccessOption);
  const QString socksPath = socksDir + QStringLiteral("/socks.sock");
  CHECK(socks.listen(socksPath));
  CHECK(::chmod(QFile::encodeName(socksPath).constData(), 0600) == 0);

  // Offline SOCKS5 fixture responder (zero real network): verifies remote DNS
  // (ATYP=0x03) over the jailed Unix SOCKS socket and serves one local HTML
  // page so real Gecko loads a web-isolated Level 6 content process.
  int socksConnections = 0;
  bool socksAuthUsed = false;
  QString socksRemoteHost;
  struct SocksConn {
    QByteArray buf;
    int stage = 0;  // 0=greeting, 1=rfc1929-auth, 2=connect, 3=http
  };
  QObject::connect(&socks, &QLocalServer::newConnection, &socks, [&] {
    while (QLocalSocket *client = socks.nextPendingConnection()) {
      ++socksConnections;
      auto *state = new SocksConn();
      QObject::connect(client, &QObject::destroyed, [state] { delete state; });
      QObject::connect(client, &QLocalSocket::readyRead, client, [client, state, &socksAuthUsed, &socksRemoteHost] {
        state->buf.append(client->readAll());
        for (;;) {
          if (state->stage == 0) {
            if (state->buf.size() < 2) return;
            const int nmethods = static_cast<unsigned char>(state->buf.at(1));
            if (state->buf.size() < 2 + nmethods) return;
            const QByteArray methods = state->buf.mid(2, nmethods);
            state->buf.remove(0, 2 + nmethods);
            if (methods.contains('\x02')) {
              socksAuthUsed = true;
              client->write("\x05\x02", 2);
              client->flush();
              state->stage = 1;
            } else {
              client->write("\x05\x00", 2);
              client->flush();
              state->stage = 2;
            }
          } else if (state->stage == 1) {
            if (state->buf.size() < 2) return;
            const int ulen = static_cast<unsigned char>(state->buf.at(1));
            if (state->buf.size() < 2 + ulen + 1) return;
            const int plen = static_cast<unsigned char>(state->buf.at(2 + ulen));
            if (state->buf.size() < 2 + ulen + 1 + plen) return;
            state->buf.remove(0, 2 + ulen + 1 + plen);
            client->write("\x01\x00", 2);
            client->flush();
            state->stage = 2;
          } else if (state->stage == 2) {
            if (state->buf.size() < 5) return;
            const unsigned char atyp = static_cast<unsigned char>(state->buf.at(3));
            if (atyp != 0x03) {
              client->write("\x05\x08\x00\x01\x00\x00\x00\x00\x00\x00", 10);
              client->disconnectFromServer();
              return;
            }
            const int hlen = static_cast<unsigned char>(state->buf.at(4));
            if (state->buf.size() < 5 + hlen + 2) return;
            const QString host = QString::fromLatin1(state->buf.mid(5, hlen));
            state->buf.remove(0, 5 + hlen + 2);
            if (host != QLatin1String("tor-t1.invalid")) {
              client->write("\x05\x02\x00\x01\x00\x00\x00\x00\x00\x00", 10);
              client->disconnectFromServer();
              return;
            }
            socksRemoteHost = host;
            client->write("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10);
            client->flush();
            state->stage = 3;
          } else {
            if (!state->buf.contains("\r\n\r\n")) return;
            const QByteArray body = "<!doctype html><title>tor-t1-sandbox6</title><h1>OK</h1>";
            const QByteArray resp =
                "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            client->write(resp);
            client->flush();
            client->disconnectFromServer();
            return;
          }
        }
      });
      QObject::connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
    }
  });

  TorJailedGeckoHost::JailSettings settings;
  settings.torSocksSocketPath = socksPath;
  settings.forbiddenNormalDirectories = {normal};
  settings.profile.httpsOnlyMode = false;  // offline plain-HTTP fixture only
  settings.profile.remoteSettingsPolicy = dalinira::tor::TorRemoteSettingsPolicy::LocalDumpOnly;

  GeckoSession::Config cfg;
  cfg.runtime = {validated.greDirectory, validated.hostApplicationDirectory};
  cfg.runtimeRoot = runtimeRoot;
  cfg.ipcRoot = ipcRoot;
  cfg.display = GeckoHostProcess::Display::Headless;
  cfg.helloTimeoutMs = 30000;
  TorJailedGeckoHost *host = nullptr;
  cfg.hostFactory = [settings, &host](QObject *parent) -> GeckoHostProcess * {
    host = new TorJailedGeckoHost(settings, parent);
    return host;
  };

  GeckoSession session;
  QString error;
  const bool started = session.start(cfg, &error);
  if (!started) std::cout << "real start error: " << error.toStdString() << std::endl;
  CHECK(started && host);
  const bool ready = waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 30000);
  if (!ready) std::cout << host->output().toStdString() << std::endl;
  CHECK(ready);

  const qint64 launcher = session.hostPid();
  CHECK(launcher > 0 && exeOf(launcher) == QStringLiteral("/usr/bin/bwrap"));
  qint64 gecko = 0;
  for (const auto &id : session.hostProcesses()) {
    if (exeOf(id.pid) == validated.executable && !readProc(id.pid, QStringLiteral("cmdline")).contains("-contentproc")) {
      gecko = id.pid;
      break;
    }
  }
  CHECK(gecko > 0 && gecko != launcher);

  // Verify lo-only network namespace and shadowed resolv.conf on real Gecko.
  const QList<QByteArray> devLines = readProc(gecko, QStringLiteral("net/dev")).split('\n');
  QStringList interfaces;
  for (const QByteArray &line : devLines)
    if (line.contains(':')) interfaces << QString::fromLatin1(line.left(line.indexOf(':')).trimmed());
  CHECK(interfaces == QStringList{QStringLiteral("lo")});
  CHECK(readProc(gecko, QStringLiteral("root/etc/resolv.conf")).contains("direct OS DNS disabled"));
  verifyJailedHomeIsolation(gecko, {validated.greDirectory, validated.hostApplicationDirectory});

  // Open an offline data: tab so Gecko spawns a sandboxed content child.
  // Verify Gecko Linux Sandbox Level 6 against SandboxLaunch.cpp invariants:
  // nested CLONE_NEWUSER, nested CLONE_NEWNET, chroot(/proc/self/fdinfo) hiding
  // /etc & runDir, NoNewPrivs=1, Seccomp=2, Seccomp_filters > host, CapEff=0.
  auto statusInt = [](const QByteArray &status, const char *key) -> int {
    const QByteArray prefix = QByteArray(key) + ":\t";
    for (const QByteArray &line : status.split('\n')) {
      if (line.startsWith(prefix)) return line.mid(prefix.size()).trimmed().toInt();
    }
    return -1;
  };
  auto readRawLink = [](const QString &path) -> QString {
    char buf[512];
    const ssize_t n = ::readlink(path.toLocal8Bit().constData(), buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return QString::fromLocal8Bit(buf, static_cast<int>(n));
  };
  auto isInaccessible = [](const QString &path) -> bool {
    return ::access(path.toLocal8Bit().constData(), F_OK) == -1;
  };
  auto isFdinfoChroot = [&](qint64 pid, const QString &rootLink) -> bool {
    return rootLink.startsWith(QLatin1String("/proc/")) &&
           rootLink.endsWith(QLatin1String("/fdinfo")) &&
           isInaccessible(QStringLiteral("/proc/%1/root/etc/passwd").arg(pid)) &&
           isInaccessible(QStringLiteral("/proc/%1/root%2").arg(pid).arg(session.runDirectory()));
  };
  const QString hostUserNs = readRawLink(QStringLiteral("/proc/%1/ns/user").arg(gecko));
  const QString hostNetNs = readRawLink(QStringLiteral("/proc/%1/ns/net").arg(gecko));
  const int hostSeccompFilters = statusInt(readProc(gecko, QStringLiteral("status")), "Seccomp_filters");
  CHECK(!hostUserNs.isEmpty() && !hostNetNs.isEmpty());

  GeckoRequest *created = session.createView(QUrl(QStringLiteral("http://tor-t1.invalid/")), true);
  CHECK(created && waitUntil([&] { return created->isFinished(); }, 15000));
  if (created->status() != QLatin1String("completed")) {
    std::cout << "createView status=" << created->status().toStdString() << std::endl;
  }
  CHECK(created->status() == QLatin1String("completed"));
  const QString tabId = created->result().value(QStringLiteral("tabId")).toString();
  CHECK(!tabId.isEmpty() && session.view(tabId));
  CHECK(waitUntil([&] {
    auto *v = session.view(tabId);
    return v && v->title() == QLatin1String("tor-t1-sandbox6") && v->contentProcessId() > 0;
  }, 20000));
  const qint64 tabContentPid = session.view(tabId)->contentProcessId();
  CHECK(socksConnections >= 1 && socksRemoteHost == QLatin1String("tor-t1.invalid"));
  std::cout << "PASS real jailed Gecko offline SOCKS5 page load: title=tor-t1-sandbox6 contentPid=" << tabContentPid
            << " remoteHost=" << socksRemoteHost.toStdString() << " socksAuth=" << socksAuthUsed << std::endl;

  int sandboxedChildren = 0;
  bool tabLevel6Verified = false;
  bool tabOwnedByJail = false;
  waitUntil([&] {
    sandboxedChildren = 0;
    tabLevel6Verified = false;
    tabOwnedByJail = false;
    for (const auto &id : session.hostProcesses()) {
      if (id.pid == gecko) continue;
      if (id.pid == tabContentPid) tabOwnedByJail = true;
      const QByteArray st = readProc(id.pid, QStringLiteral("status"));
      const bool seccompOk = st.contains("NoNewPrivs:\t1\n") && st.contains("Seccomp:\t2\n") &&
                             st.contains("CapEff:\t0000000000000000\n") &&
                             statusInt(st, "Seccomp_filters") > qMax(0, hostSeccompFilters);
      const QString childUserNs = readRawLink(QStringLiteral("/proc/%1/ns/user").arg(id.pid));
      const QString childNetNs = readRawLink(QStringLiteral("/proc/%1/ns/net").arg(id.pid));
      const QString childRoot = readRawLink(QStringLiteral("/proc/%1/root").arg(id.pid));
      const bool userNsNested = !childUserNs.isEmpty() && childUserNs != hostUserNs;
      const bool netNsNested = !childNetNs.isEmpty() && childNetNs != hostNetNs;
      const bool chrooted = isFdinfoChroot(id.pid, childRoot);
      if (seccompOk) ++sandboxedChildren;
      if (id.pid == tabContentPid && seccompOk && userNsNested && netNsNested && chrooted) {
        tabLevel6Verified = true;
      }
    }
    return tabOwnedByJail && tabLevel6Verified;
  }, 15000);
  for (const auto &id : session.hostProcesses()) {
    if (id.pid == gecko) continue;
    const QByteArray comm = readProc(id.pid, QStringLiteral("comm")).trimmed();
    const QByteArray st = readProc(id.pid, QStringLiteral("status"));
    const QString childUserNs = readRawLink(QStringLiteral("/proc/%1/ns/user").arg(id.pid));
    const QString childNetNs = readRawLink(QStringLiteral("/proc/%1/ns/net").arg(id.pid));
    const QString childRoot = readRawLink(QStringLiteral("/proc/%1/root").arg(id.pid));
    std::cout << "INFO child pid=" << id.pid << " comm=" << comm.constData()
              << " isTab=" << (id.pid == tabContentPid)
              << " seccomp=" << statusInt(st, "Seccomp")
              << " filters=" << statusInt(st, "Seccomp_filters")
              << " nnp=" << statusInt(st, "NoNewPrivs")
              << " capEffZero=" << st.contains("CapEff:\t0000000000000000\n")
              << " userNs=" << childUserNs.toStdString()
              << " netNs=" << childNetNs.toStdString()
              << " root=" << childRoot.toStdString()
              << " userNsNested=" << (!childUserNs.isEmpty() && childUserNs != hostUserNs)
              << " netNsNested=" << (!childNetNs.isEmpty() && childNetNs != hostNetNs)
              << " chrooted=" << isFdinfoChroot(id.pid, childRoot)
              << std::endl;
  }
  std::cout << "INFO real jailed Gecko: launcher=" << launcher << " host=" << gecko
            << " hostUserNs=" << hostUserNs.toStdString()
            << " hostNetNs=" << hostNetNs.toStdString()
            << " tabContentPid=" << tabContentPid
            << " hostSeccompFilters=" << hostSeccompFilters
            << " sandboxedChildren=" << sandboxedChildren
            << " tabOwnedByJail=" << tabOwnedByJail
            << " tabLevel6Verified=" << tabLevel6Verified << std::endl;
  CHECK(sandboxedChildren > 0 && tabOwnedByJail && tabLevel6Verified);

  const auto tree = session.hostProcesses();
  GeckoRequest *shutdown = session.shutdown(true, session.documentSnapshot());
  if (shutdown) waitUntil([&] { return shutdown->isFinished(); }, 10000);
  session.forceStopHost(QStringLiteral("real-gecko-check-done"), 3000);
  CHECK(waitUntil([&] {
    for (const auto &id : tree)
      if (GeckoHostProcess::isSameProcess(id)) return false;
    return ::kill(static_cast<pid_t>(launcher), 0) == -1 && errno == ESRCH;
  }, 10000));
  socks.close();
  QDir(base).removeRecursively();
  std::cout << "PASS real jailed Gecko Sandbox Level 6 (sandboxedChildren=" << sandboxedChildren << ")" << std::endl;
  return 0;
}

}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  QString fakeTorBin;
  bool runHostJailTests = false;
  bool realGecko = false;
  for (int i = 1; i < argc; ++i) {
    const QString arg = QString::fromLocal8Bit(argv[i]);
    if (arg == QLatin1String("--host-jail-tests")) {
      runHostJailTests = true;
    } else if (arg == QLatin1String("--real-gecko")) {
      realGecko = true;
    } else if (fakeTorBin.isEmpty()) {
      fakeTorBin = arg;
    }
  }
  if (realGecko) return runRealGeckoSandboxCheck();
  if (fakeTorBin.isEmpty()) {
    fakeTorBin = QCoreApplication::applicationDirPath() + QStringLiteral("/dalinira-tor-fake-daemon");
  }
  CHECK(QFileInfo::exists(fakeTorBin));

  Fixture f;
  setUp(f);
  checkDescendantAdmission(f);
  checkRefusals(f);
  if (runHostJailTests) {
    checkJailedSessionReady(f);
    checkControllerTorLossAndLifecycle(f, fakeTorBin);
    f.socks.close();
    QDir(f.base).removeRecursively();
    std::cout << "ALL PASS tor-jailed-gecko-session (unit + live host-jail bwrap/netns/Tor-loss/New-Identity)"
              << std::endl;
  } else {
    f.socks.close();
    QDir(f.base).removeRecursively();
    std::cout << "PASS tor-jailed-gecko-session unit tests (host-jail bwrap/netns/Tor-loss tests NOT RUN under "
                 "Landlock; pass --host-jail-tests on real host under Guard)"
              << std::endl;
  }
  return 0;
}
