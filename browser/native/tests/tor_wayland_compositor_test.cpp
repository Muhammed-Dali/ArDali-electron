// Tor Gecko tab T2: independent Tor nested Wayland compositor, JailedHost
// admission policy, SHM Frame Seal v1 certification, clipboard/GPU isolation,
// and positive/negative security verification.
//
// Default (CTest under Landlock): runs unit tests for AdmissionPolicy::JailedHost,
// GeckoWaylandCompositor fail-closed invariants, GeckoWaylandHostConnection
// Tor configuration, and TorJailedGeckoHost SoftwareWaylandPrototype mapping.
//
// --host-jail-tests (real host under Guard): runs live bwrap + nested Tor
// Wayland compositor positive/negative admission tests, concurrent normal vs
// Tor compositor isolation, zero-DRM verification, and SHM Frame Seal v1
// unsealed-refused / sealed-certified proof.

#include "engine/gecko/wayland/gecko_wayland_admission.h"
#include "engine/gecko/wayland/gecko_wayland_compositor.h"
#include "engine/gecko/wayland/gecko_wayland_host_connection.h"
#include "engine/gecko/wayland/gecko_wayland_page_window.h"
#include "tor/tor_jailed_gecko_host.h"
#include "tor/tor_network_jail.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QWidget>

#include <wayland-client.h>
#include "dng-frame-seal-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

namespace {

using namespace dalinira::engine;
using namespace dalinira::engine::wayland;
using namespace dalinira::tor;

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 10000) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    if (predicate()) return true;
    QThread::msleep(10);
  }
  QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  return predicate();
}

int openPidfd(pid_t pid) {
  return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0U));
}

QString mkDir0700(const QString &path) {
  QDir().mkpath(path);
  ::chmod(QFile::encodeName(path).constData(), 0700);
  return path;
}

// ============================================================================
// Self-re-exec Wayland probe client (used by --host-jail-tests inside & outside
// bwrap so we can test pinned exe, wrong exe, -contentproc, grandchild, and
// SHM Frame Seal v1 certification against a real GeckoWaylandCompositor).
// ============================================================================
struct ProbeState {
  QSet<QString> globals;
  wl_compositor *compositor = nullptr;
  wl_shm *shm = nullptr;
  xdg_wm_base *wmBase = nullptr;
  dng_frame_seal_manager_v1 *sealMgr = nullptr;
  bool configured = false;
  uint32_t lastConfigureSerial = 0;
  int32_t configureW = 320;
  int32_t configureH = 200;
};

void registryGlobal(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
  auto *s = static_cast<ProbeState *>(data);
  s->globals.insert(QString::fromLatin1(iface));
  if (std::strcmp(iface, wl_compositor_interface.name) == 0 && !s->compositor) {
    s->compositor = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, qMin<uint32_t>(version, 4)));
  } else if (std::strcmp(iface, wl_shm_interface.name) == 0 && !s->shm) {
    s->shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
  } else if (std::strcmp(iface, xdg_wm_base_interface.name) == 0 && !s->wmBase) {
    s->wmBase = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, 1));
  } else if (std::strcmp(iface, dng_frame_seal_manager_v1_interface.name) == 0 && !s->sealMgr) {
    s->sealMgr = static_cast<dng_frame_seal_manager_v1 *>(
        wl_registry_bind(reg, name, &dng_frame_seal_manager_v1_interface, qMin<uint32_t>(version, 2)));
  }
}

void registryGlobalRemove(void *, wl_registry *, uint32_t) {}

const wl_registry_listener kRegistryListener = {registryGlobal, registryGlobalRemove};

void wmBasePing(void *, xdg_wm_base *base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
const xdg_wm_base_listener kWmBaseListener = {wmBasePing};

void xdgSurfaceConfigure(void *data, xdg_surface *surf, uint32_t serial) {
  auto *s = static_cast<ProbeState *>(data);
  s->lastConfigureSerial = serial;
  s->configured = true;
  xdg_surface_ack_configure(surf, serial);
}
const xdg_surface_listener kXdgSurfaceListener = {xdgSurfaceConfigure};

void xdgToplevelConfigure(void *data, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
  auto *s = static_cast<ProbeState *>(data);
  if (w > 0 && h > 0) {
    s->configureW = w;
    s->configureH = h;
  }
}
void xdgToplevelClose(void *, xdg_toplevel *) {}
const xdg_toplevel_listener kXdgToplevelListener = {xdgToplevelConfigure, xdgToplevelClose, nullptr, nullptr};

wl_buffer *createShmBuffer(wl_shm *shm, int w, int h, uint32_t argbPixel) {
  const int stride = w * 4;
  const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(h);
  const int fd = ::memfd_create("tor-wl-probe", MFD_CLOEXEC);
  if (fd < 0) return nullptr;
  if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
    ::close(fd);
    return nullptr;
  }
  void *mem = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (mem == MAP_FAILED) {
    ::close(fd);
    return nullptr;
  }
  auto *px = static_cast<uint32_t *>(mem);
  for (int i = 0; i < w * h; ++i) px[i] = argbPixel;
  ::munmap(mem, size);
  wl_shm_pool *pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(size));
  ::close(fd);
  if (!pool) return nullptr;
  wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  return buf;
}

int runProbeClient(int argc, char *argv[]) {
  ::signal(SIGPIPE, SIG_IGN);
  bool spawnChild = false;
  QString sealTag;
  quint64 sealDocId = 0;
  QString gateFile;
  QByteArray normalSocket;
  bool expectNormalConnection = false;
  for (int i = 1; i < argc; ++i) {
    const QString a = QString::fromLocal8Bit(argv[i]);
    if (a == QLatin1String("--probe-spawn-grandchild")) {
      spawnChild = true;
    } else if (a == QLatin1String("--probe-seal-tag") && i + 1 < argc) {
      sealTag = QString::fromLocal8Bit(argv[++i]);
    } else if (a == QLatin1String("--probe-seal-doc") && i + 1 < argc) {
      sealDocId = QString::fromLocal8Bit(argv[++i]).toULongLong();
    } else if (a == QLatin1String("--probe-gate-file") && i + 1 < argc) {
      gateFile = QString::fromLocal8Bit(argv[++i]);
    } else if (a == QLatin1String("--probe-normal-socket") && i + 1 < argc) {
      normalSocket = argv[++i];
    } else if (a == QLatin1String("--probe-expect-normal")) {
      expectNormalConnection = true;
    }
  }
  if (spawnChild) {
    // Re-exec self as a child process (so intermediate ancestor already runs
    // the pinned executable) — JailedHost MUST refuse the grandchild!
    const pid_t child = ::fork();
    if (child == 0) {
      char exePath[4096];
      const ssize_t n = ::readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
      if (n <= 0) ::_exit(98);
      exePath[n] = '\0';
      char arg0[] = "tor-wl-grandchild";
      char arg1[] = "--wayland-probe-client";
      char *childArgv[] = {arg0, arg1, nullptr};
      ::execv(exePath, childArgv);
      ::_exit(99);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 97;
  }

  // Report jail environment facts (network + DRM absence).
  QStringList ifaces;
  {
    QFile f(QStringLiteral("/proc/net/dev"));
    if (f.open(QIODevice::ReadOnly)) {
      for (const QByteArray &line : f.readAll().split('\n').mid(2)) {
        if (line.contains(':')) ifaces << QString::fromLatin1(line.left(line.indexOf(':')).trimmed());
      }
    }
  }
  const bool loOnly = (ifaces == QStringList{QStringLiteral("lo")});
  const bool noDrm = !QFileInfo::exists(QStringLiteral("/dev/dri"));
  std::cout << "PROBE_ENV loOnly=" << (loOnly ? 1 : 0) << " noDrm=" << (noDrm ? 1 : 0) << std::endl;

  if (!normalSocket.isEmpty()) {
    wl_display *normalDisplay = wl_display_connect(normalSocket.constData());
    if (expectNormalConnection) {
      if (!normalDisplay) return 20;
      const int result = wl_display_roundtrip(normalDisplay);
      wl_display_disconnect(normalDisplay);
      if (result < 0) return 21;
    } else {
      if (normalDisplay) {
        wl_display_disconnect(normalDisplay);
        return 22;
      }
      std::cout << "PROBE_NORMAL_SOCKET_UNREACHABLE" << std::endl;
      const QDir socksMount(QString::fromLatin1(TorNetworkJail::kJailedSocksMountDir));
      if (socksMount.exists(QStringLiteral("control.sock")) ||
          socksMount.exists(QStringLiteral("control.cookie"))) return 23;
      QLocalSocket socks;
      socks.connectToServer(socksMount.filePath(QStringLiteral("socks.sock")));
      if (!socks.waitForConnected(2000)) return 24;
      socks.disconnectFromServer();
      std::cout << "PROBE_TOR_CONTROL_NOT_MOUNTED" << std::endl;
    }
  }

  wl_display *display = wl_display_connect(nullptr);
  if (!display) {
    std::cout << "PROBE_CONNECT_FAILED" << std::endl;
    return 10;
  }
  ProbeState st;
  wl_registry *reg = wl_display_get_registry(display);
  wl_registry_add_listener(reg, &kRegistryListener, &st);
  const int rr = wl_display_roundtrip(display);
  const int err = wl_display_get_error(display);
  QStringList sortedGlobals = st.globals.values();
  sortedGlobals.sort();
  std::cout << "PROBE_ROUNDTRIP rc=" << rr << " err=" << err << " globals=" << sortedGlobals.join(',').toStdString()
            << std::endl;
  if (rr < 0 || err != 0 || st.globals.isEmpty()) {
    wl_registry_destroy(reg);
    wl_display_disconnect(display);
    return 11;
  }

  if (!sealTag.isEmpty()) {
    if (!st.compositor || !st.shm || !st.wmBase || !st.sealMgr) {
      std::cout << "PROBE_MISSING_GLOBALS" << std::endl;
      wl_registry_destroy(reg);
      wl_display_disconnect(display);
      return 12;
    }
    xdg_wm_base_add_listener(st.wmBase, &kWmBaseListener, nullptr);
    wl_surface *surface = wl_compositor_create_surface(st.compositor);
    xdg_surface *xdgSurf = xdg_wm_base_get_xdg_surface(st.wmBase, surface);
    xdg_surface_add_listener(xdgSurf, &kXdgSurfaceListener, &st);
    xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdgSurf);
    xdg_toplevel_add_listener(toplevel, &kXdgToplevelListener, &st);
    const QByteArray title = (QStringLiteral("DNG-HOST ") + sealTag).toUtf8();
    xdg_toplevel_set_title(toplevel, title.constData());
    wl_surface_commit(surface);
    wl_display_flush(display);

    // Wait for configure from DaliNira compositor.
    for (int i = 0; i < 200 && !st.configured; ++i) {
      if (wl_display_roundtrip(display) < 0) break;
      QThread::msleep(10);
    }
    if (!st.configured) {
      std::cout << "PROBE_NO_CONFIGURE" << std::endl;
      return 13;
    }
    const int w = qMax(64, st.configureW);
    const int h = qMax(64, st.configureH);

    // 1. Commit an UNSEALED SHM buffer first: document fence MUST stay armed.
    wl_buffer *unsealed = createShmBuffer(st.shm, w, h, 0xFFCC2222u);
    if (!unsealed) return 14;
    wl_surface_attach(surface, unsealed, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, w, h);
    wl_surface_commit(surface);
    wl_display_roundtrip(display);
    std::cout << "PROBE_UNSEALED_COMMITTED w=" << w << " h=" << h << std::endl;

    // Wait until parent signals via gateFile that it verified fence stayed armed.
    for (int i = 0; i < 300; ++i) {
      if (!gateFile.isEmpty() && QFileInfo::exists(gateFile)) break;
      wl_display_dispatch_pending(display);
      QThread::msleep(15);
    }

    // 2. Commit a SEALED SHM buffer via dng_frame_seal_manager_v1 (SHM Frame Seal v1).
    wl_buffer *sealed = createShmBuffer(st.shm, w, h, 0xFF22AA44u);
    if (!sealed) return 15;
    dng_frame_seal_manager_v1_seal(st.sealMgr, surface, sealed, static_cast<uint32_t>(w), static_cast<uint32_t>(h),
                                   static_cast<uint32_t>(sealDocId >> 32),
                                   static_cast<uint32_t>(sealDocId & 0xFFFFFFFFULL), 0u, 1u);
    wl_surface_attach(surface, sealed, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, w, h);
    wl_surface_commit(surface);
    wl_display_roundtrip(display);
    std::cout << "PROBE_SEALED_COMMITTED doc=" << sealDocId << std::endl;

    // Keep connection alive briefly while parent verifies certification & teardown.
    for (int i = 0; i < 150; ++i) {
      if (wl_display_roundtrip(display) < 0) break;
      QThread::msleep(20);
    }
    wl_buffer_destroy(unsealed);
    wl_buffer_destroy(sealed);
    xdg_toplevel_destroy(toplevel);
    xdg_surface_destroy(xdgSurf);
    wl_surface_destroy(surface);
  }

  if (st.sealMgr) dng_frame_seal_manager_v1_destroy(st.sealMgr);
  if (st.wmBase) xdg_wm_base_destroy(st.wmBase);
  if (st.shm) wl_shm_destroy(st.shm);
  if (st.compositor) wl_compositor_destroy(st.compositor);
  wl_registry_destroy(reg);
  wl_display_disconnect(display);
  return 0;
}

// ============================================================================
// Unit tests (run inside Landlock under CTest).
// ============================================================================
void runUnitTests(const QString &selfExe) {
  const QString selfCanon = QFileInfo(selfExe).canonicalFilePath();
  CHECK(!selfCanon.isEmpty());
  const auto selfStat = readProcStat(::getpid());
  CHECK(selfStat.has_value());

  // 1. Spawn a real direct child (`sleep 30`) and a self-exec child (`self --sleep-child`)
  //    to test JailedHost admission decisions with real kernel SO_PEERPIDFD/pidfd.
  QProcess sleepChild;
  sleepChild.start(QStringLiteral("/bin/sleep"), {QStringLiteral("30")});
  CHECK(sleepChild.waitForStarted(5000));
  const pid_t sleepPid = static_cast<pid_t>(sleepChild.processId());
  const int sleepPidfd = openPidfd(sleepPid);
  CHECK(sleepPidfd >= 0);

  QProcess selfChild;
  selfChild.start(selfCanon, {QStringLiteral("--unit-sleep-child")});
  CHECK(selfChild.waitForStarted(5000));
  const pid_t selfChildPid = static_cast<pid_t>(selfChild.processId());
  const int selfChildPidfd = openPidfd(selfChildPid);
  CHECK(selfChildPidfd >= 0);

  QProcess contentChild;
  contentChild.start(selfCanon, {QStringLiteral("--unit-sleep-child"), QStringLiteral("-contentproc")});
  CHECK(contentChild.waitForStarted(5000));
  const pid_t contentPid = static_cast<pid_t>(contentChild.processId());
  const int contentPidfd = openPidfd(contentPid);
  CHECK(contentPidfd >= 0);

  // Spawn a grandchild via self -> self (intermediate ancestor already runs selfCanon!).
  QProcess nestedHost;
  nestedHost.start(selfCanon, {QStringLiteral("--unit-spawn-grandchild")});
  CHECK(nestedHost.waitForStarted(5000));
  CHECK(waitUntil([&] { return nestedHost.canReadLine() || nestedHost.bytesAvailable() > 0; }, 5000));
  const qint64 grandPid = nestedHost.readLine().trimmed().toLongLong();
  CHECK(grandPid > 0);
  const int grandPidfd = openPidfd(static_cast<pid_t>(grandPid));
  CHECK(grandPidfd >= 0);

  const qint64 ourUid = static_cast<qint64>(::getuid());
  const QList<RegisteredHost> hosts = {{::getpid(), selfStat->startTime, selfCanon, 2}};

  // 1A. Missing SO_PEERPIDFD refused EVEN with AllowWeakerWithoutPidfd!
  {
    PeerCredentials noPidfd{selfChildPid, ourUid, -1};
    const auto r = decideAdmission(noPidfd, ourUid, hosts, AdmissionPolicy::JailedHost,
                                   PidfdRequirement::AllowWeakerWithoutPidfd);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("SO_PEERPIDFD")));
  }

  // 1B. depth == 0 (the launcher itself) MUST be refused under JailedHost!
  {
    const int selfPidfd = openPidfd(::getpid());
    CHECK(selfPidfd >= 0);
    PeerCredentials selfPeer{::getpid(), ourUid, selfPidfd};
    const auto r = decideAdmission(selfPeer, ourUid, hosts, AdmissionPolicy::JailedHost);
    ::close(selfPidfd);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("depth")));
  }

  // 1C. Wrong executable (/bin/sleep) descending from launcher -> REFUSED!
  {
    PeerCredentials peer{sleepPid, ourUid, sleepPidfd};
    const auto r = decideAdmission(peer, ourUid, hosts, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("does not match pinned")));
  }

  // 1D. Pinned executable WITH -contentproc argument -> REFUSED!
  {
    PeerCredentials peer{contentPid, ourUid, contentPidfd};
    const auto r = decideAdmission(peer, ourUid, hosts, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("-contentproc")));
  }

  // 1E. Grandchild spawned by an already-jailed host running pinned exe -> REFUSED!
  {
    PeerCredentials peer{grandPid, ourUid, grandPidfd};
    const auto r = decideAdmission(peer, ourUid, hosts, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("already-jailed host")));
  }

  // 1F. PID reuse (wrong launcher startTime) -> REFUSED!
  {
    const QList<RegisteredHost> wrongStart = {{::getpid(), selfStat->startTime + 1, selfCanon, 2}};
    PeerCredentials peer{selfChildPid, ourUid, selfChildPidfd};
    const auto r = decideAdmission(peer, ourUid, wrongStart, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted && r.why.contains(QStringLiteral("pid reused")));
  }

  // 1G. Empty or non-canonical expectedExecutable -> REFUSED!
  {
    const QList<RegisteredHost> emptyExe = {{::getpid(), selfStat->startTime, QString(), 2}};
    PeerCredentials peer{selfChildPid, ourUid, selfChildPidfd};
    const auto r = decideAdmission(peer, ourUid, emptyExe, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted);
  }

  // 1H. Legitimate direct jailed child with pinned exe + valid SO_PEERPIDFD -> ADMITTED!
  {
    PeerCredentials peer{selfChildPid, ourUid, selfChildPidfd};
    const auto r = decideAdmission(peer, ourUid, hosts, AdmissionPolicy::JailedHost);
    CHECK(r.admitted && r.hostPid == ::getpid() && r.depth == 1 && r.pidfdChecked && !r.glxtestProbe);
  }

  // 1I. Exited peer (dead pidfd) -> REFUSED!
  ::kill(static_cast<pid_t>(grandPid), SIGKILL);
  nestedHost.kill();
  nestedHost.waitForFinished(3000);
  contentChild.kill();
  contentChild.waitForFinished(3000);
  sleepChild.kill();
  sleepChild.waitForFinished(3000);
  selfChild.kill();
  selfChild.waitForFinished(3000);
  {
    PeerCredentials deadPeer{selfChildPid, ourUid, selfChildPidfd};
    const auto r = decideAdmission(deadPeer, ourUid, hosts, AdmissionPolicy::JailedHost);
    CHECK(!r.admitted);
  }
  ::close(grandPidfd);
  ::close(contentPidfd);
  ::close(sleepPidfd);
  ::close(selfChildPidfd);
  std::cout << "PASS unit JailedHost admission policy matrix (9/9 positive & negative checks)" << std::endl;

  // 2. GeckoWaylandCompositor JailedHost invariants + 0600 socket + zero dmabuf/clipboard.
  const QString base = mkDir0700(QStringLiteral("/tmp/dng-t2-unit-%1").arg(::getpid()));
  const QString wlRoot = mkDir0700(base + QStringLiteral("/tor-wl"));
  const QString normalDir = mkDir0700(base + QStringLiteral("/normal"));

  {
    GeckoWaylandCompositor comp;
    GeckoWaylandCompositor::Options badPidfd;
    badPidfd.runtimeDirectory = wlRoot;
    badPidfd.policy = AdmissionPolicy::JailedHost;
    badPidfd.pidfd = PidfdRequirement::AllowWeakerWithoutPidfd;
    QString why;
    CHECK(!comp.start(badPidfd, &why) && why.contains(QStringLiteral("SO_PEERPIDFD")));

    GeckoWaylandCompositor::Options badDmabuf;
    badDmabuf.runtimeDirectory = wlRoot;
    badDmabuf.policy = AdmissionPolicy::JailedHost;
    badDmabuf.dmabuf.enabled = true;
    why.clear();
    CHECK(!comp.start(badDmabuf, &why) && why.contains(QStringLiteral("dmabuf")));

    GeckoWaylandCompositor::Options good;
    good.runtimeDirectory = wlRoot;
    good.socketName = QStringLiteral("tor-unit");
    good.policy = AdmissionPolicy::JailedHost;
    good.pidfd = PidfdRequirement::Required;
    good.brokerClipboard = false;
    good.dmabuf.enabled = false;
    why.clear();
    CHECK(comp.start(good, &why));

    // Socket MUST be operator-owned 0600 (satisfies TorNetworkJail::verifyOwnedPrivateUnixSocket).
    struct stat sst {};
    CHECK(::lstat(QFile::encodeName(comp.socketPath()).constData(), &sst) == 0);
    CHECK(S_ISSOCK(sst.st_mode) && sst.st_uid == ::getuid() && (sst.st_mode & 0077) == 0);

    // registerHost under JailedHost refuses missing / non-canonical / out-of-range depth.
    why.clear();
    CHECK(!comp.registerHost(::getpid(), selfStat->startTime, 1, &why, QString(), 2));
    why.clear();
    CHECK(!comp.registerHost(::getpid(), selfStat->startTime, 1, &why, selfCanon, 0));
    why.clear();
    CHECK(!comp.registerHost(::getpid(), selfStat->startTime, 1, &why, selfCanon, 9));
    why.clear();
    CHECK(comp.registerHost(::getpid(), selfStat->startTime, 1, &why, selfCanon, 2));
    comp.shutdown();
    CHECK(!QFileInfo::exists(comp.socketPath()));
  }
  std::cout << "PASS unit GeckoWaylandCompositor JailedHost invariants & 0600 socket" << std::endl;

  // 3. GeckoWaylandHostConnection::createTorJailedSoftware + TorJailedGeckoHost::jailConfigFor.
  {
    auto conn = GeckoWaylandHostConnection::createTorJailedSoftware(
        wlRoot, selfCanon, GeckoWaylandHostConnection::Mode::OffscreenSyntheticFixture, 2);
    CHECK(conn != nullptr);
    GeckoHostProcess::Config gpuLaunch;
    gpuLaunch.display = GeckoHostProcess::Display::IntelGpuWaylandPrototype;
    gpuLaunch.runtime.executable = selfCanon;
    QString why;
    CHECK(!conn->prepareLaunch(gpuLaunch, 1, &why) && why.contains(QStringLiteral("GPU")));

    GeckoHostProcess::Config swLaunch;
    swLaunch.display = GeckoHostProcess::Display::SoftwareWaylandPrototype;
    swLaunch.runtime.executable = selfCanon;
    swLaunch.runtime.greDirectory = QFileInfo(selfCanon).absolutePath();
    swLaunch.runtime.hostApplicationDirectory = QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR);
    swLaunch.runDirectory = mkDir0700(base + QStringLiteral("/run"));
    const QString ipcDir = mkDir0700(base + QStringLiteral("/ipc"));
    swLaunch.socketPath = ipcDir + QStringLiteral("/host.sock");
    swLaunch.tokenFile = ipcDir + QStringLiteral("/host.token");
    why.clear();
    CHECK(conn->prepareLaunch(swLaunch, 1, &why));
    CHECK(!swLaunch.privateWaylandDisplay.isEmpty());
    CHECK(conn->compositor()->options().policy == AdmissionPolicy::JailedHost);
    CHECK(!conn->compositor()->options().brokerClipboard);
    CHECK(!conn->compositor()->options().dmabuf.enabled);
    CHECK(conn->gpuDevice() == nullptr);

    // Map onto TorJailedGeckoHost::jailConfigFor: must produce NativeWayland + enableGpu=false.
    const QString socksDir = mkDir0700(base + QStringLiteral("/socks"));
    QLocalServer fakeSocks;
    fakeSocks.setSocketOptions(QLocalServer::UserAccessOption);
    const QString socksPath = socksDir + QStringLiteral("/socks.sock");
    CHECK(fakeSocks.listen(socksPath));
    ::chmod(QFile::encodeName(socksPath).constData(), 0600);

    TorJailedGeckoHost::JailSettings js;
    js.torSocksSocketPath = socksPath;
    js.forbiddenNormalDirectories = {normalDir};
    js.isolationProbe = [](QString *) { return true; };

    TorNetworkJail::Config jailCfg;
    why.clear();
    CHECK(TorJailedGeckoHost::jailConfigFor(swLaunch, js, &jailCfg, nullptr, nullptr, &why));
    CHECK(jailCfg.displayMode == TorNetworkJail::DisplayMode::NativeWayland);
    CHECK(jailCfg.waylandSocketPath == swLaunch.privateWaylandDisplay);
    CHECK(!jailCfg.enableGpu);

    // Verify bwrap args bind ONLY the Tor Wayland socket, set MOZ_AVOID_OPENGL_ALTOGETHER=1,
    // and NEVER touch /dev/dri.
    const QString resolv = base + QStringLiteral("/empty-resolv.conf");
    QFile rf(resolv);
    CHECK(rf.open(QIODevice::WriteOnly));
    rf.write("# empty\n");
    rf.close();
    QStringList bwrapArgs;
    why.clear();
    CHECK(TorNetworkJail::buildBwrapArguments(jailCfg, selfCanon, {}, resolv, &bwrapArgs, nullptr, &why));
    CHECK(bwrapArgs.contains(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")));
    CHECK(!bwrapArgs.contains(QStringLiteral("/dev/dri")));
    CHECK(bwrapArgs.contains(QString::fromLatin1(TorNetworkJail::kJailedWaylandSocketPath)));

    // Overlap check: Wayland socket inside forbiddenNormalDirectories MUST be refused!
    GeckoHostProcess::Config overlapLaunch = swLaunch;
    overlapLaunch.privateWaylandDisplay = normalDir + QStringLiteral("/w");
    why.clear();
    CHECK(!TorJailedGeckoHost::jailConfigFor(overlapLaunch, js, nullptr, nullptr, nullptr, &why));
    CHECK(why.contains(QStringLiteral("overlap")));

    fakeSocks.close();
    conn->stop();
  }
  QDir(base).removeRecursively();
  std::cout << "PASS unit Tor GeckoWaylandHostConnection & TorJailedGeckoHost SoftwareWaylandPrototype mapping"
            << std::endl;
}

// ============================================================================
// Live host-jail tests (run on real host under Guard with --host-jail-tests).
// ============================================================================
void runHostJailTests(const QString &selfExe) {
  const QString selfCanon = QFileInfo(selfExe).canonicalFilePath();
  CHECK(!selfCanon.isEmpty());
  const QString base = mkDir0700(QStringLiteral("/tmp/dng-t2-jail-%1").arg(::getpid()));
  const QString torWlRoot = mkDir0700(base + QStringLiteral("/tor-wl"));
  const QString normalWlRoot = mkDir0700(base + QStringLiteral("/normal-wl"));
  const QString socksDir = mkDir0700(base + QStringLiteral("/socks"));
  const QString normalDir = mkDir0700(base + QStringLiteral("/normal-profile"));
  const QString binDir = mkDir0700(base + QStringLiteral("/gre-bin"));

  // Copy self into a private directory as both pinned `firefox` and an imposter `other-bin`.
  const QString pinnedBin = binDir + QStringLiteral("/firefox");
  const QString wrongBin = binDir + QStringLiteral("/other-bin");
  CHECK(QFile::copy(selfCanon, pinnedBin));
  CHECK(QFile::copy(selfCanon, wrongBin));
  ::chmod(QFile::encodeName(pinnedBin).constData(), 0755);
  ::chmod(QFile::encodeName(wrongBin).constData(), 0755);
  const QString pinnedCanon = QFileInfo(pinnedBin).canonicalFilePath();
  CHECK(!pinnedCanon.isEmpty());

  QLocalServer fakeSocks;
  fakeSocks.setSocketOptions(QLocalServer::UserAccessOption);
  const QString socksPath = socksDir + QStringLiteral("/socks.sock");
  CHECK(fakeSocks.listen(socksPath));
  ::chmod(QFile::encodeName(socksPath).constData(), 0600);
  QLocalServer fakeControl;
  fakeControl.setSocketOptions(QLocalServer::UserAccessOption);
  CHECK(fakeControl.listen(socksDir + QStringLiteral("/control.sock")));
  QFile controlCookie(socksDir + QStringLiteral("/control.cookie"));
  CHECK(controlCookie.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  controlCookie.close();

  // Start TWO completely separate compositors concurrently:
  // 1. Normal compositor (HostProcessOnly, clipboard broker on).
  // 2. Tor compositor (JailedHost, clipboard broker OFF / inert, dmabuf OFF).
  GeckoWaylandCompositor normalComp;
  {
    GeckoWaylandCompositor::Options opt;
    opt.runtimeDirectory = normalWlRoot;
    opt.socketName = QStringLiteral("normal-w");
    opt.policy = AdmissionPolicy::HostProcessOnly;
    opt.brokerClipboard = true;
    opt.dmabuf.enabled = false;
    QString why;
    CHECK(normalComp.start(opt, &why));
  }

  GeckoWaylandCompositor torComp;
  {
    GeckoWaylandCompositor::Options opt;
    opt.runtimeDirectory = torWlRoot;
    opt.socketName = QStringLiteral("tor-w");
    opt.policy = AdmissionPolicy::JailedHost;
    opt.pidfd = PidfdRequirement::Required;
    opt.brokerClipboard = false;
    opt.dmabuf.enabled = false;
    QString why;
    CHECK(torComp.start(opt, &why));
  }
  CHECK(torComp.socketPath() != normalComp.socketPath());

  int torAdmitted = 0;
  int torRefused = 0;
  QString lastTorRefusal;
  QObject::connect(&torComp, &GeckoWaylandCompositor::clientAdmitted, [&](qint64, qint64) { ++torAdmitted; });
  QObject::connect(&torComp, &GeckoWaylandCompositor::clientRefused, [&](qint64, const QString &why) {
    ++torRefused;
    lastTorRefusal = why;
  });

  // A registered normal client running the pinned binary can use its own
  // compositor but must be refused by Tor's independent admission policy.
  {
    QProcess ext;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("WAYLAND_DISPLAY"), torComp.socketPath());
    ext.setProcessEnvironment(env);
    ext.start(pinnedCanon, {QStringLiteral("--wayland-probe-client"),
                            QStringLiteral("--probe-normal-socket"), normalComp.socketPath(),
                            QStringLiteral("--probe-expect-normal")});
    CHECK(ext.waitForStarted(5000));
    const qint64 normalPid = ext.processId();
    const auto stat = readProcStat(normalPid);
    CHECK(stat.has_value());
    QString why;
    CHECK(normalComp.registerHost(normalPid, stat->startTime, 1, &why));
    CHECK(waitUntil([&] { return ext.state() == QProcess::NotRunning && torRefused >= 1; }, 8000));
    CHECK(torAdmitted == 0);
    CHECK(ext.exitCode() != 0);
    CHECK(normalComp.counters().value(QStringLiteral("admitted")).toInt() == 1);
    normalComp.unregisterHost(normalPid);
    std::cout << "PASS live negative 1: admitted normal client refused by Tor compositor ("
              << lastTorRefusal.toStdString() << ")" << std::endl;
  }

  auto makeJailCfg = [&](const QString &runName) {
    TorNetworkJail::Config cfg;
    cfg.torSocksSocketPath = socksPath;
    cfg.torRunDirectory = mkDir0700(base + QStringLiteral("/") + runName);
    cfg.torProfileDirectory = mkDir0700(cfg.torRunDirectory + QStringLiteral("/profile"));
    cfg.forbiddenNormalDirectories = {normalDir, normalWlRoot};
    cfg.geckoRuntimeDirectory = binDir;
    cfg.displayMode = TorNetworkJail::DisplayMode::NativeWayland;
    cfg.waylandSocketPath = torComp.socketPath();
    cfg.enableGpu = false;
    return cfg;
  };

  // Helper: launch a command inside TorNetworkJail, register its bwrap PID on torComp
  // with pinnedCanon, and wait for it to finish.
  quint64 gen = 1;
  auto runJailedProbe = [&](const QString &runName, const QString &exe,
                            const QStringList &args) -> std::pair<int, QByteArray> {
    TorNetworkJail jail;
    TorNetworkJail::Config cfg = makeJailCfg(runName);
    QString err;
    CHECK(jail.startCommand(cfg, exe, args, nullptr, &err));
    const qint64 bwrapPid = jail.pid();
    CHECK(bwrapPid > 0);
    const auto st = readProcStat(bwrapPid);
    CHECK(st.has_value());
    QString regWhy;
    CHECK(torComp.registerHost(bwrapPid, st->startTime, ++gen, &regWhy, pinnedCanon, 2));
    CHECK(waitUntil([&] { return !jail.isRunning(); }, 10000));
    const QByteArray out = jail.readAllOutput();
    const int rc = jail.lastExitCode();
    torComp.unregisterHost(bwrapPid);
    return {rc, out};
  };

  // Negative 2: Jailed child running a DIFFERENT executable (wrongBin) -> REFUSED!
  {
    const int refBefore = torRefused;
    const auto [rc, out] = runJailedProbe(QStringLiteral("neg-wrong-exe"), wrongBin,
                                          {QStringLiteral("--wayland-probe-client")});
    CHECK(rc != 0);
    CHECK(waitUntil([&] { return torRefused > refBefore; }, 3000));
    CHECK(torAdmitted == 0);
    std::cout << "PASS live negative 2: jailed wrong-executable refused (" << lastTorRefusal.toStdString() << ")"
              << std::endl;
  }

  // Negative 3: Jailed child running pinned executable with -contentproc -> REFUSED!
  {
    const int refBefore = torRefused;
    const auto [rc, out] = runJailedProbe(QStringLiteral("neg-contentproc"), pinnedCanon,
                                          {QStringLiteral("--wayland-probe-client"), QStringLiteral("-contentproc")});
    CHECK(rc != 0);
    CHECK(waitUntil([&] { return torRefused > refBefore; }, 3000));
    CHECK(torAdmitted == 0);
    std::cout << "PASS live negative 3: jailed -contentproc child refused (" << lastTorRefusal.toStdString() << ")"
              << std::endl;
  }

  // Negative 4: Grandchild spawned by pinned executable inside bwrap -> REFUSED!
  {
    const int refBefore = torRefused;
    const auto [rc, out] = runJailedProbe(QStringLiteral("neg-grandchild"), pinnedCanon,
                                          {QStringLiteral("--wayland-probe-client"),
                                           QStringLiteral("--probe-spawn-grandchild")});
    CHECK(rc != 0);
    CHECK(waitUntil([&] { return torRefused > refBefore; }, 3000));
    CHECK(torAdmitted == 0);
    std::cout << "PASS live negative 4: jailed grandchild refused (" << lastTorRefusal.toStdString() << ")"
              << std::endl;
  }

  // Positive: Legitimate jailed pinned executable inside bwrap connects to Tor compositor,
  // is admitted via SO_PEERPIDFD, sees NO zwp_linux_dmabuf_v1, NO /dev/dri, ONLY lo netns,
  // commits an UNSEALED SHM frame (fence stays armed!), then commits a SEALED SHM frame
  // via dng_frame_seal_manager_v1 (SHM Frame Seal v1 certified -> fence lifts!).
  {
    TorNetworkJail jail;
    TorNetworkJail::Config cfg = makeJailCfg(QStringLiteral("pos-sealed"));
    const QString gateFile = cfg.torRunDirectory + QStringLiteral("/allow-seal");
    const QString tag = QStringLiteral("tor-t2-seal-tag-01");
    const quint64 docId = 77742ULL;
    QString err;
    CHECK(jail.startCommand(cfg, pinnedCanon,
                            {QStringLiteral("--wayland-probe-client"), QStringLiteral("--probe-seal-tag"), tag,
                             QStringLiteral("--probe-seal-doc"), QString::number(docId),
                             QStringLiteral("--probe-gate-file"), gateFile,
                             QStringLiteral("--probe-normal-socket"), normalComp.socketPath()},
                            nullptr, &err));
    const qint64 bwrapPid = jail.pid();
    CHECK(bwrapPid > 0);
    const auto st = readProcStat(bwrapPid);
    CHECK(st.has_value());
    QString regWhy;
    const quint64 posGen = ++gen;
    CHECK(torComp.registerHost(bwrapPid, st->startTime, posGen, &regWhy, pinnedCanon, 2));
    CHECK(torComp.createHostBootstrapOutput(bwrapPid, 1.0, &regWhy));

    // Create page window and arm document fence for docId before client maps/commits.
    GeckoWaylandPageWindow *page =
        torComp.expectSurface({bwrapPid, tag, posGen, QStringLiteral("tor-win-1")}, &regWhy);
    CHECK(page != nullptr);
    page->resize(320, 200);
    page->show();
    page->armDocumentFence(QString::number(docId));
    page->setDocumentSettled(true);
    CHECK(page->isAwaitingContentReady());

    // Wait for admission and unsealed commit.
    QByteArray accOut;
    CHECK(waitUntil([&] {
      accOut += jail.readAllOutput();
      return torAdmitted >= 1 && accOut.contains("PROBE_UNSEALED_COMMITTED") && page->commits() >= 1;
    }, 10000));

    // Verify jail environment & Wayland globals: loOnly=1, noDrm=1, NO zwp_linux_dmabuf_v1!
    CHECK(accOut.contains("PROBE_ENV loOnly=1 noDrm=1"));
    CHECK(accOut.contains("PROBE_NORMAL_SOCKET_UNREACHABLE"));
    CHECK(accOut.contains("PROBE_TOR_CONTROL_NOT_MOUNTED"));
    CHECK(accOut.contains("wl_shm"));
    CHECK(accOut.contains("dng_frame_seal_manager_v1"));
    CHECK(accOut.contains("wl_data_device_manager"));
    CHECK(!accOut.contains("zwp_linux_dmabuf_v1"));

    // CRITICAL: Unsealed SHM frame MUST NOT lift the document fence!
    CHECK(page->isAwaitingContentReady());
    const QJsonObject cBefore = torComp.counters();
    CHECK(cBefore.value(QStringLiteral("shmCommits")).toInt() >= 1);
    CHECK(cBefore.value(QStringLiteral("dmabufCommits")).toInt() == 0);
    std::cout << "PASS live positive 1: jailed host admitted via SO_PEERPIDFD, loOnly=1, noDrm=1, "
                 "no dmabuf global, unsealed SHM frame blocked by fence"
              << std::endl;

    // Release gate so jailed host commits the SEALED SHM frame (SHM Frame Seal v1).
    {
      QFile gf(gateFile);
      CHECK(gf.open(QIODevice::WriteOnly));
      gf.write("go\n");
    }
    CHECK(waitUntil([&] {
      accOut += jail.readAllOutput();
      return accOut.contains("PROBE_SEALED_COMMITTED") && !page->isAwaitingContentReady();
    }, 10000));

    const QJsonObject cAfter = torComp.counters();
    CHECK(cAfter.value(QStringLiteral("shmCommits")).toInt() >= 2);
    CHECK(cAfter.value(QStringLiteral("dmabufCommits")).toInt() == 0);
    CHECK(!page->isAwaitingContentReady());
    CHECK(normalComp.counters().value(QStringLiteral("admitted")).toInt() == 1);
    std::cout << "PASS live positive 2: SHM Frame Seal v1 certified (fence lifted, shmCommits="
              << cAfter.value(QStringLiteral("shmCommits")).toInt() << ", dmabufCommits=0)"
              << std::endl;
    std::cout << "PASS live isolation: normal Wayland socket unreachable inside Tor jail" << std::endl;
    std::cout << "PASS live isolation: Tor control socket and cookie absent from SOCKS mount" << std::endl;

    // Clean teardown: unregister host disconnects jailed client and leaves zero leftovers.
    delete page;
    torComp.unregisterHost(bwrapPid);
    jail.stop(2000);
    CHECK(!jail.isRunning());
    CHECK(::kill(static_cast<pid_t>(bwrapPid), 0) == -1 && errno == ESRCH);
  }

  const QString torSock = torComp.socketPath();
  const QString normalSock = normalComp.socketPath();
  torComp.shutdown();
  normalComp.shutdown();
  CHECK(!QFileInfo::exists(torSock) && !QFileInfo::exists(torSock + QStringLiteral(".lock")));
  CHECK(!QFileInfo::exists(normalSock) && !QFileInfo::exists(normalSock + QStringLiteral(".lock")));
  fakeSocks.close();
  fakeControl.close();
  QDir(base).removeRecursively();
  std::cout << "ALL PASS tor-wayland-compositor (unit + live bwrap JailedHost + SHM Frame Seal v1 + isolation)"
            << std::endl;
}

}  // namespace

int main(int argc, char *argv[]) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--wayland-probe-client") == 0) {
      return runProbeClient(argc, argv);
    }
    if (std::strcmp(argv[i], "--unit-sleep-child") == 0) {
      ::pause();
      return 0;
    }
    if (std::strcmp(argv[i], "--unit-spawn-grandchild") == 0) {
      const pid_t child = ::fork();
      if (child == 0) {
        char exePath[4096];
        const ssize_t n = ::readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
        if (n <= 0) ::_exit(98);
        exePath[n] = '\0';
        char a0[] = "unit-grandchild";
        char a1[] = "--unit-sleep-child";
        char *cargv[] = {a0, a1, nullptr};
        ::execv(exePath, cargv);
        ::_exit(99);
      }
      std::printf("%lld\n", static_cast<long long>(child));
      std::fflush(stdout);
      ::pause();
      return 0;
    }
  }

  QApplication app(argc, argv);
  bool hostJail = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--host-jail-tests") == 0) hostJail = true;
  }
  const QString selfExe = QCoreApplication::applicationFilePath();
  runUnitTests(selfExe);
  if (hostJail) {
    runHostJailTests(selfExe);
  } else {
    std::cout << "PASS tor-wayland-compositor unit tests (live bwrap JailedHost + SHM Frame Seal v1 tests NOT RUN "
                 "under Landlock; pass --host-jail-tests on real host under Guard)"
              << std::endl;
  }
  return 0;
}
