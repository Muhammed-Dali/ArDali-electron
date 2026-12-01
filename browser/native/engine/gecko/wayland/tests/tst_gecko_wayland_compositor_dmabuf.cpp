// GeckoWaylandCompositor's zwp_linux_dmabuf_v1 wiring (Options::dmabuf):
// default off, admitted clients only, fail-closed configuration, teardown
// without descriptor leaks, a dmabuf wl_buffer on a surface neither crashes
// nor disconnects. In-process libwayland client on the pre-connected fd;
// memfds stand in for dma-bufs: protocol/ownership evidence only, never
// GPU, import or presentation evidence.
#include "gecko_wayland_compositor.h"
#include "gecko_wayland_gpu_device.h"
#include "gecko_wayland_linux_dmabuf.h"
#include "linux-dmabuf-v1-client-protocol.h"

#include <QApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <wayland-client.h>

#include <dirent.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysmacros.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>

using namespace dalinira::engine::wayland;

namespace {
int openFds() {
  int n = 0;
  if (DIR *d = opendir("/proc/self/fd")) {
    while (readdir(d)) ++n;
    closedir(d);
  }
  return n;
}

QStringList fdTargets() {
  QStringList out;
  const QDir d(QStringLiteral("/proc/self/fd"));
  for (const QString &name : d.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System))
    out.append(name + QStringLiteral(" -> ") + QFile::symLinkTarget(d.filePath(name)));
  return out;
}

int memfdOf(qint64 bytes) {
  const int fd = memfd_create("dmabuf-stand-in", MFD_CLOEXEC);
  if (fd >= 0 && ftruncate(fd, bytes) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

quint64 ownStartTime() {
  QFile f(QStringLiteral("/proc/self/stat"));
  if (!f.open(QIODevice::ReadOnly)) return 0;
  const QByteArray s = f.readAll();
  const int close = s.lastIndexOf(')');
  const QList<QByteArray> fields = s.mid(close + 2).split(' ');
  return fields.size() > 19 ? fields[19].toULongLong() : 0;  // field 22
}

// A libwayland client in this process, pumped from the Qt event loop.
struct Client {
  wl_display *display = nullptr;
  wl_registry *registry = nullptr;
  QStringList interfaces;
  zwp_linux_dmabuf_v1 *dmabuf = nullptr;
  wl_compositor *compositor = nullptr;
  uint32_t dmabufVersion = 0;
  static void global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    auto *c = static_cast<Client *>(data);
    c->interfaces.append(QString::fromLatin1(interface));
    if (std::strcmp(interface, zwp_linux_dmabuf_v1_interface.name) == 0) {
      c->dmabufVersion = version;
      c->dmabuf = static_cast<zwp_linux_dmabuf_v1 *>(
          wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, qMin<uint32_t>(version, 4)));
    } else if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      c->compositor = static_cast<wl_compositor *>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    }
  }
  static void globalRemove(void *, wl_registry *, uint32_t) {}
  bool connect(int fd) {
    display = wl_display_connect_to_fd(fd);
    if (!display) return false;
    registry = wl_display_get_registry(display);
    static const wl_registry_listener listener = {global, globalRemove};
    wl_registry_add_listener(registry, &listener, this);
    pump();
    return true;
  }
  int error() const { return display ? wl_display_get_error(display) : -1; }
  void pump(int ms = 150) {
    QElapsedTimer t;
    t.start();
    while (display && t.elapsed() < ms) {
      wl_display_flush(display);
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
      if (wl_display_get_error(display)) return;
      while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
      pollfd pfd{wl_display_get_fd(display), POLLIN, 0};
      if (poll(&pfd, 1, 0) > 0)
        wl_display_read_events(display);
      else
        wl_display_cancel_read(display);
      wl_display_dispatch_pending(display);
      QTest::qWait(2);
    }
  }
  void disconnect() {
    if (display) wl_display_disconnect(display);
    display = nullptr;
    dmabuf = nullptr;
    compositor = nullptr;
    registry = nullptr;
  }
  ~Client() { disconnect(); }
};

wl_buffer *immediateBuffer(Client &c) {
  const int fd = memfdOf(256 * 32);
  auto *params = zwp_linux_dmabuf_v1_create_params(c.dmabuf);
  zwp_linux_buffer_params_v1_add(params, fd, 0, 0, 256, 0, 0);
  wl_buffer *buffer = zwp_linux_buffer_params_v1_create_immed(params, 64, 32, DmaBufArgb8888, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  close(fd);
  return buffer;
}

GeckoWaylandCompositor::Options::Dmabuf dmabufOn() {
  GeckoWaylandCompositor::Options::Dmabuf d;
  d.enabled = true;
  d.formats = {{DmaBufArgb8888, 0, false}, {DmaBufXrgb8888, 0, false}};
  d.mainDevice = makedev(226, 128);
  return d;
}
}  // namespace

class TestCompositorDmabuf : public QObject {
  Q_OBJECT
  QTemporaryDir dir_;
  int fdsAtStart_ = 0;
  int sessions_ = 0;
  QStringList fdTargetsAtStart_;

  bool start(GeckoWaylandCompositor &c, const GeckoWaylandCompositor::Options::Dmabuf &dmabuf, QString *why) {
    GeckoWaylandCompositor::Options o;
    o.runtimeDirectory = dir_.path();
    o.socketName = QStringLiteral("d%1").arg(++sessions_);
    o.dmabuf = dmabuf;
    return c.start(o, why);
  }
  int admittedClient(GeckoWaylandCompositor &c, QString *why) {
    if (!c.registerHost(getpid(), ownStartTime(), 1, why)) return -1;
    return c.createPreconnectedClient(getpid(), why);
  }

 private slots:
  void initTestCase() {
    QVERIFY(dir_.isValid());
    QVERIFY(ownStartTime() > 0);
  }
  void init() {
    fdsAtStart_ = openFds();
    fdTargetsAtStart_ = fdTargets();
  }
  void cleanup() {  // compositor + buffers leave nothing open
    if (openFds() != fdsAtStart_)
      for (const QString &t : fdTargets())
        if (!fdTargetsAtStart_.contains(t)) qWarning().noquote() << "left open:" << t;
    QCOMPARE(openFds(), fdsAtStart_);
  }

  void defaultOptionsOfferNoDmabuf() {
    QCOMPARE(GeckoWaylandCompositor::Options().dmabuf.enabled, false);
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, {}, &why), qPrintable(why));
    Client client;
    const int fd = admittedClient(compositor, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(client.connect(fd));
    QVERIFY(client.interfaces.contains(QStringLiteral("wl_compositor")));  // admitted: it sees the shell
    QVERIFY(!client.interfaces.contains(QStringLiteral("zwp_linux_dmabuf_v1")));
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufOffered")).toBool(), false);
    client.disconnect();
    compositor.shutdown();
  }

  void enabledOffersVersion4ToTheAdmittedHost() {
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, dmabufOn(), &why), qPrintable(why));
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufOffered")).toBool(), true);
    Client client;
    const int fd = admittedClient(compositor, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(client.connect(fd));
    QCOMPARE(client.interfaces.count(QStringLiteral("zwp_linux_dmabuf_v1")), 1);
    QCOMPARE(client.dmabufVersion, 4u);
    QVERIFY(client.dmabuf);
    wl_buffer *buffer = immediateBuffer(client);
    client.pump();
    QCOMPARE(client.error(), 0);
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt(), 1);
    wl_buffer_destroy(buffer);
    client.pump();
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt(), 0);
    client.disconnect();
    compositor.shutdown();
  }

  void unadmittedClientSeesNoDmabuf() {
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, dmabufOn(), &why), qPrintable(why));
    compositor.setRefusalGraceForTesting(400);  // watch the filter, then the refusal
    // A socket connection from an unregistered process: refused.
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    QVERIFY(fd >= 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const QByteArray path = QFile::encodeName(compositor.socketPath());
    std::memcpy(addr.sun_path, path.constData(), size_t(path.size()));
    QCOMPARE(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr), 0);
    Client client;
    QVERIFY(client.connect(fd));
    QVERIFY(!client.interfaces.contains(QStringLiteral("zwp_linux_dmabuf_v1")));
    QVERIFY(client.interfaces.isEmpty());
    QCOMPARE(compositor.counters().value(QStringLiteral("globalsShownUnadmitted")).toInt(), 0);
    client.pump(700);  // the grace period ends: destroyed
    client.disconnect();
    compositor.shutdown();
  }

  void invalidDmabufConfigurationRefusesStart_data() {
    QTest::addColumn<int>("defect");
    QTest::newRow("no-formats") << 0;
    QTest::newRow("no-device") << 1;
    QTest::newRow("external-only") << 2;
  }
  void invalidDmabufConfigurationRefusesStart() {
    QFETCH(int, defect);
    auto d = dmabufOn();
    if (defect == 0) d.formats.clear();
    if (defect == 1) d.mainDevice = 0;
    if (defect == 2) d.formats = {{DmaBufArgb8888, 0, true}};
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY(!start(compositor, d, &why));
    QVERIFY2(why.startsWith(QLatin1String("dmabuf:")), qPrintable(why));
    QVERIFY(!compositor.isRunning());
    // A failed start leaves no endpoint behind.
    QVERIFY(!QFileInfo::exists(dir_.path() + QStringLiteral("/d%1").arg(sessions_)));
    QVERIFY(!QFileInfo::exists(dir_.path() + QStringLiteral("/d%1.lock").arg(sessions_)));
  }

  // Shutdown with a connected client still holding dmabuf buffers: clients
  // first, then the server; every duplicate descriptor is closed.
  void shutdownWithLiveBuffersLeaksNothing() {
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, dmabufOn(), &why), qPrintable(why));
    Client client;
    const int fd = admittedClient(compositor, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(client.connect(fd));
    QVERIFY(client.dmabuf);
    immediateBuffer(client);
    immediateBuffer(client);
    client.pump();
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt(), 2);
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufQtBuffers")).toInt(), 2);
    compositor.shutdown();
    QVERIFY(!compositor.isRunning());
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufQtBuffers")).toInt(), 0);
    client.disconnect();
  }

  void unregisteringTheHostReleasesItsBuffers() {
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, dmabufOn(), &why), qPrintable(why));
    Client client;
    const int fd = admittedClient(compositor, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(client.connect(fd));
    immediateBuffer(client);
    client.pump();
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt(), 1);
    compositor.unregisterHost(getpid());
    QVERIFY(QTest::qWaitFor([&] {
      client.pump(20);
      return compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt() == 0;
    }, 3000));
    client.disconnect();
    compositor.shutdown();
  }

  // Not presented (no GPU path yet): attaching and committing a dmabuf
  // buffer on a plain wl_surface must neither crash nor disconnect.
  void dmabufBufferOnASurfaceIsHarmless() {
    GeckoWaylandCompositor compositor;
    QString why;
    QVERIFY2(start(compositor, dmabufOn(), &why), qPrintable(why));
    Client client;
    const int fd = admittedClient(compositor, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(client.connect(fd));
    QVERIFY(client.compositor);
    wl_surface *surface = wl_compositor_create_surface(client.compositor);
    wl_buffer *buffer = immediateBuffer(client);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage(surface, 0, 0, 64, 32);
    wl_surface_commit(surface);
    client.pump(300);
    QCOMPARE(client.error(), 0);
    QVERIFY(compositor.isRunning());
    // Qt found our record (no integration was asked); it is the surface's buffer now.
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufQtBuffers")).toInt(), 1);
    // A second commit with the same buffer and a detach: still harmless.
    wl_surface_commit(surface);
    wl_surface_attach(surface, nullptr, 0, 0);
    wl_surface_commit(surface);
    client.pump(200);
    QCOMPARE(client.error(), 0);
    wl_surface_destroy(surface);
    wl_buffer_destroy(buffer);
    client.pump();
    QCOMPARE(compositor.counters().value(QStringLiteral("dmabufBuffers")).toInt(), 0);
    // Qt deleted its record once the resource and every reference were gone.
    QVERIFY(QTest::qWaitFor([&] {
      client.pump(20);
      return compositor.counters().value(QStringLiteral("dmabufQtBuffers")).toInt() == 0;
    }, 2000));
    client.disconnect();
    compositor.shutdown();
  }

  void stage1IntelGpuDmabufAndGlxtestSubprocessAdmission() {
    QString why;
    GeckoWaylandGpuDevice gpu;
    if (!gpu.initializeIntelRenderNode(&why))
      QSKIP(qPrintable(QStringLiteral("Intel i915 render node unavailable: %1").arg(why)));
    QVERIFY(gpu.isInitialized());
    QVERIFY(gpu.renderNodeDevice() != 0);

    const QString repoRoot = QFileInfo(QStringLiteral(QT_TESTCASE_SOURCEDIR) + QStringLiteral("/../../../../..")).canonicalFilePath();
    QString realGlxtest;
    for (const QString &candidate : {
             repoRoot + QStringLiteral("/scratch/gecko-esr-native-20261117/obj/dist/bin/glxtest"),
             repoRoot + QStringLiteral("/scratch/gecko-esr-20261110/build-a/runtime/glxtest")}) {
      if (QFileInfo(candidate).isExecutable()) {
        realGlxtest = candidate;
        break;
      }
    }
    if (realGlxtest.isEmpty()) QSKIP("Gecko glxtest binary not found in workspace");

    const QString siblingGlxtest = QCoreApplication::applicationDirPath() + QStringLiteral("/glxtest");
    QFile::remove(siblingGlxtest);
    QVERIFY(QFile::copy(realGlxtest, siblingGlxtest));
    QVERIFY(QFile::setPermissions(siblingGlxtest,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                                      QFileDevice::ReadGroup | QFileDevice::ExeGroup));
    const auto removeSibling = qScopeGuard([&] { QFile::remove(siblingGlxtest); });

    auto makeProcessEnv = [](const QString &waylandSocket) {
      QProcessEnvironment env;
      env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
      env.insert(QStringLiteral("WAYLAND_DISPLAY"), waylandSocket);
      env.insert(QStringLiteral("GDK_BACKEND"), QStringLiteral("wayland"));
      env.insert(QStringLiteral("EGL_PLATFORM"), QStringLiteral("wayland"));
      env.insert(QStringLiteral("MOZ_ENABLE_WAYLAND"), QStringLiteral("1"));
      env.insert(QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES"),
                 QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json"));
      return env;
    };

    // 1. Under default HostProcessOnly policy, the glxtest child process is refused.
    {
      GeckoWaylandCompositor compositor;
      GeckoWaylandCompositor::Options o;
      o.runtimeDirectory = dir_.path();
      o.socketName = QStringLiteral("d%1").arg(++sessions_);
      o.policy = AdmissionPolicy::HostProcessOnly;
      o.dmabuf.enabled = true;
      o.dmabuf.formats = gpu.formats();
      o.dmabuf.mainDevice = gpu.renderNodeDevice();
      QVERIFY2(compositor.start(o, &why), qPrintable(why));
      QVERIFY2(compositor.registerHost(getpid(), ownStartTime(), 1, &why), qPrintable(why));

      QProcess proc;
      proc.setProcessEnvironment(makeProcessEnv(compositor.socketPath()));
      proc.start(siblingGlxtest, {QStringLiteral("-f"), QStringLiteral("1"), QStringLiteral("-w")});
      QVERIFY(proc.waitForStarted(3000));
      QVERIFY(QTest::qWaitFor([&] { return proc.state() == QProcess::NotRunning; }, 5000));
      QCOMPARE(compositor.counters().value(QStringLiteral("glxtestAdmitted")).toInt(), 0);
      QCOMPARE(compositor.counters().value(QStringLiteral("refused")).toInt(), 1);
      compositor.shutdown();
    }

    // 2. Under HostAndGlxtestChild policy, the sibling glxtest -w child is admitted,
    //    receives Intel i915 zwp_linux_dmabuf_v1 feedback, and reports Intel Mesa EGL.
    {
      GeckoWaylandCompositor compositor;
      GeckoWaylandCompositor::Options o;
      o.runtimeDirectory = dir_.path();
      o.socketName = QStringLiteral("d%1").arg(++sessions_);
      o.policy = AdmissionPolicy::HostAndGlxtestChild;
      o.dmabuf.enabled = true;
      o.dmabuf.formats = gpu.formats();
      o.dmabuf.mainDevice = gpu.renderNodeDevice();
      QVERIFY2(compositor.start(o, &why), qPrintable(why));
      QVERIFY2(compositor.registerHost(getpid(), ownStartTime(), 1, &why), qPrintable(why));

      QProcess proc;
      proc.setProcessEnvironment(makeProcessEnv(compositor.socketPath()));
      proc.start(siblingGlxtest, {QStringLiteral("-f"), QStringLiteral("1"), QStringLiteral("-w")});
      QVERIFY(proc.waitForStarted(3000));
      QVERIFY(QTest::qWaitFor([&] { return proc.state() == QProcess::NotRunning; }, 5000));
      QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
      QCOMPARE(proc.exitCode(), 0);
      const QByteArray out = proc.readAllStandardOutput();
      QVERIFY2(out.contains("TEST_TYPE\nEGL\n"), out.constData());
      QVERIFY2(out.contains("VENDOR\nIntel\n"), out.constData());
      QVERIFY2(out.contains("RENDERER\nMesa Intel(R) UHD Graphics 630"), out.constData());
      QVERIFY2(out.contains("DRI_DRIVER\niris\n"), out.constData());
      QVERIFY2(out.contains("DRM_RENDERDEVICE\n/dev/dri/renderD128\n"), out.constData());
      QVERIFY2(out.contains("MESA_VENDOR_ID\n0x8086\n"), out.constData());
      QVERIFY2(!out.contains("ERROR\n"), out.constData());
      QVERIFY2(!out.contains("NVIDIA"), out.constData());
      QCOMPARE(compositor.counters().value(QStringLiteral("glxtestAdmitted")).toInt(), 1);
      QCOMPARE(compositor.counters().value(QStringLiteral("refused")).toInt(), 0);

      // 3. A glxtest child in another directory (not sibling of host executable) is refused.
      QProcess foreignGlxtest;
      foreignGlxtest.setProcessEnvironment(makeProcessEnv(compositor.socketPath()));
      foreignGlxtest.start(realGlxtest, {QStringLiteral("-f"), QStringLiteral("1"), QStringLiteral("-w")});
      QVERIFY(foreignGlxtest.waitForStarted(3000));
      QVERIFY(QTest::qWaitFor([&] { return foreignGlxtest.state() == QProcess::NotRunning; }, 5000));
      QCOMPARE(compositor.counters().value(QStringLiteral("glxtestAdmitted")).toInt(), 1);
      QCOMPARE(compositor.counters().value(QStringLiteral("refused")).toInt(), 1);
      QVERIFY2(compositor.counters().value(QStringLiteral("lastRefusal")).toString().contains(QLatin1String("HostAndGlxtestChild")),
               qPrintable(compositor.counters().value(QStringLiteral("lastRefusal")).toString()));

      // 4. A non-glxtest child executable in the host directory is refused.
      const QString fakeChild = QCoreApplication::applicationDirPath() + QStringLiteral("/not-glxtest");
      QFile::remove(fakeChild);
      QVERIFY(QFile::copy(siblingGlxtest, fakeChild));
      QVERIFY(QFile::setPermissions(fakeChild,
                                    QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
      const auto removeFake = qScopeGuard([&] { QFile::remove(fakeChild); });
      QProcess wrongName;
      wrongName.setProcessEnvironment(makeProcessEnv(compositor.socketPath()));
      wrongName.start(fakeChild, {QStringLiteral("-f"), QStringLiteral("1"), QStringLiteral("-w")});
      QVERIFY(wrongName.waitForStarted(3000));
      QVERIFY(QTest::qWaitFor([&] { return wrongName.state() == QProcess::NotRunning; }, 5000));
      QCOMPARE(compositor.counters().value(QStringLiteral("glxtestAdmitted")).toInt(), 1);
      QCOMPARE(compositor.counters().value(QStringLiteral("refused")).toInt(), 2);

      compositor.shutdown();
    }
  }
};

int main(int argc, char **argv) {
  const rlimit noCore{0, 0};
  setrlimit(RLIMIT_CORE, &noCore);
  // Never reach the operator's session (non-zero exit, no abort).
  if (qgetenv("QT_QPA_PLATFORM") != "offscreen" || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") ||
      !qEnvironmentVariableIsEmpty("DISPLAY")) {
    fprintf(stderr, "QT_QPA_PLATFORM=offscreen required; WAYLAND_DISPLAY/DISPLAY must be unset\n");
    return 2;
  }
  QApplication app(argc, argv);
  TestCompositorDmabuf test;
  return QTest::qExec(&test, argc, argv);
}

#include "tst_gecko_wayland_compositor_dmabuf.moc"
