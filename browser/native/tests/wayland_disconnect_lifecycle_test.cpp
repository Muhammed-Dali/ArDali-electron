#include "engine/gecko/wayland/gecko_wayland_display_watchdog.h"
#include "engine/gecko/wayland/gecko_wayland_host_connection.h"
#include "engine/gecko/wayland/gecko_wayland_page_window.h"
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
#include "engine/gecko/wayland/gecko_wayland_gl_presenter.h"
#endif
#include "tor/tor_browser_service.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPointer>
#include <QStringList>
#include <QTemporaryDir>
#include <QWidget>

#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void check(bool cond, const char *name, const QString &detail = {}) {
  if (cond) {
    std::cout << "[PASS] " << name << "\n";
  } else {
    ++g_failures;
    std::cerr << "[FAIL] " << name;
    if (!detail.isEmpty()) std::cerr << " :: " << detail.toStdString();
    std::cerr << "\n";
  }
}

bool waitFor(const std::function<bool()> &pred, int timeoutMs = 8000) {
  QElapsedTimer t;
  t.start();
  while (t.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    if (pred()) return true;
    usleep(10000);
  }
  QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  return pred();
}

void testReconnectPolicy() {
  using namespace dalinira::engine::wayland;

  // 1. Inherited Plasma QT_WAYLAND_RECONNECT=1 must be unset completely.
  qputenv("QT_WAYLAND_RECONNECT", "1");
  const auto r1 = disableUnsafeQtWaylandReconnect();
  check(r1.wasSet && r1.previousValue == QStringLiteral("1") && r1.unsetApplied &&
            !qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT"),
        "wayland.reconnect_policy.unsets_value_1");

  // 2. Even QT_WAYLAND_RECONNECT=0 (which Qt 6.12.1 treats as ENABLED via
  //    qEnvironmentVariableIsSet!) must be unset completely.
  qputenv("QT_WAYLAND_RECONNECT", "0");
  const auto r0 = disableUnsafeQtWaylandReconnect();
  check(r0.wasSet && r0.previousValue == QStringLiteral("0") && r0.unsetApplied &&
            !qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT"),
        "wayland.reconnect_policy.unsets_value_0_qt612_presence_semantics");

  // 3. Already unset is a clean no-op.
  const auto rNone = disableUnsafeQtWaylandReconnect();
  check(!rNone.wasSet && !rNone.unsetApplied && !qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT"),
        "wayland.reconnect_policy.noop_when_already_unset");
}

void testWatchdogAndMonitorUnplug() {
  using namespace dalinira::engine::wayland;

  // 1. Healthy display + screenRemoved (monitor unplug) MUST NOT trigger disconnect!
  {
    bool alive = true;
    int wlErr = 0;
    short revents = 0;
    WaylandDisplayWatchdog dog;
    int lostCount = 0;
    QString lastReason;
    QObject::connect(&dog, &WaylandDisplayWatchdog::displayLost, &dog, [&](const QString &r) {
      ++lostCount;
      lastReason = r;
    });
    dog.attachProbe({[&] { return alive; }, [&] { return wlErr; }, [&] { return revents; }});

    check(!dog.checkNow() && !dog.isDisplayLost() && lostCount == 0,
          "wayland.watchdog.healthy_display_no_disconnect");

    // Simulate multiple monitor unplugs / display switches: wl_display stays healthy!
    dog.onScreenRemoved();
    dog.onScreenRemoved();
    check(!dog.isDisplayLost() && lostCount == 0,
          "wayland.watchdog.screen_removed_does_not_trigger_disconnect");

    // Now simulate real Wayland compositor death (wl_display_get_error == EPIPE)
    wlErr = EPIPE;
    check(dog.checkNow() && dog.isDisplayLost() && lostCount == 1 &&
              lastReason.contains(QStringLiteral("wl_display_get_error=32")),
          "wayland.watchdog.real_epipe_triggers_once", lastReason);

    // Repeated / reentrant calls stay strictly idempotent
    dog.checkNow();
    dog.onScreenRemoved();
    check(lostCount == 1, "wayland.watchdog.duplicate_checks_idempotent");
  }

  // 2. Socket POLLHUP triggers disconnect once.
  {
    WaylandDisplayWatchdog dog;
    int lostCount = 0;
    QObject::connect(&dog, &WaylandDisplayWatchdog::displayLost, &dog, [&] { ++lostCount; });
    dog.attachProbe({[] { return true; }, [] { return 0; }, [] { return short(POLLHUP); }});
    check(dog.checkNow() && lostCount == 1 && dog.lossReason().contains(QStringLiteral("hangup")),
          "wayland.watchdog.pollhup_triggers_once", dog.lossReason());
  }

  // 3. Null wl_display handle triggers disconnect once.
  {
    WaylandDisplayWatchdog dog;
    int lostCount = 0;
    QObject::connect(&dog, &WaylandDisplayWatchdog::displayLost, &dog, [&] { ++lostCount; });
    dog.attachProbe({[] { return false; }, [] { return 0; }, [] { return short(0); }});
    check(dog.checkNow() && lostCount == 1 && dog.lossReason().contains(QStringLiteral("null")),
          "wayland.watchdog.null_display_triggers_once", dog.lossReason());
  }
}

void testGlPresenterDisplayLostAndDmabufFdOwnership() {
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
  using namespace dalinira::engine::wayland;

  // Create a real CLOEXEC file descriptor to exercise OwnedDmaBufDescriptors FD ownership.
  QTemporaryDir fdDir;
  const QString fdPath = fdDir.path() + QStringLiteral("/dmabuf-sim.bin");
  {
    QFile f(fdPath);
    check(f.open(QIODevice::WriteOnly) && f.resize(64 * 256), "wayland.gl.create_test_fd");
  }
  const int rawFd = ::open(QFile::encodeName(fdPath).constData(), O_RDONLY | O_CLOEXEC);
  check(rawFd >= 0, "wayland.gl.open_test_fd");
  if (rawFd < 0) return;

  DmaBufLayout layout;
  layout.pixels = QSize(64, 64);
  layout.format = DmaBufArgb8888;
  DmaBufPlane plane;
  plane.fd = rawFd;
  plane.offset = 0;
  plane.stride = 256;
  plane.modifier = 0;
  layout.planes.append(plane);

  QVector<DmaBufFormat> negotiated{{DmaBufArgb8888, 0}};
  QString dupErr;
  auto owned = OwnedDmaBufDescriptors::duplicate(layout, negotiated, 64 * 256, &dupErr);
  // Close original FD; ONLY `owned` holds the duplicated CLOEXEC descriptor now!
  ::close(rawFd);
  check(owned.has_value() && owned->layout().planes.size() == 1, "wayland.gl.dup_dmabuf_fd", dupErr);
  if (!owned.has_value()) return;
  const int dupFd = owned->layout().planes.first().fd;
  check(::fcntl(dupFd, F_GETFD) != -1, "wayland.gl.dup_fd_initially_open");

  {
    GeckoWaylandGlPresenter presenter;
    presenter.retainDmaBufForTesting(std::move(*owned));
    check(presenter.heldFrameCountForTesting() == 1, "wayland.gl.held_frame_retained");

    // Mark outer Wayland/EGL display lost: MUST close held DMA-BUF FD without
    // calling makeCurrent() on a dead surface, and refuse all subsequent presents.
    presenter.markDisplayLost();
    check(presenter.isDisplayLost() && !presenter.isValid() && presenter.heldFrameCountForTesting() == 0,
          "wayland.gl.mark_display_lost_state");
    errno = 0;
    const int fdState = ::fcntl(dupFd, F_GETFD);
    check(fdState == -1 && errno == EBADF, "wayland.gl.dmabuf_fd_closed_cleanly_no_leak");

    QString why;
    QImage dummy(16, 16, QImage::Format_ARGB32_Premultiplied);
    dummy.fill(Qt::black);
    check(!presenter.presentImage(dummy, &why) && why.contains(QStringLiteral("lost")),
          "wayland.gl.present_image_refused_after_display_lost", why);

    // Repeated markDisplayLost() and destructor must remain crash-free & idempotent.
    presenter.markDisplayLost();
  }
  check(true, "wayland.gl.destructor_safe_after_display_lost");
#else
  check(true, "wayland.gl.skipped_non_gpu_build");
#endif
}

void testHostConnectionPageWindowOwnershipAndDisconnect() {
  using namespace dalinira::engine::wayland;

  QTemporaryDir root;
  check(root.isValid(), "wayland.ownership.temp_dir");
  ::chmod(QFile::encodeName(root.path()).constData(), 0700);

  GeckoWaylandHostConnection conn(root.path(), GeckoWaylandHostConnection::Mode::OffscreenSyntheticFixture);
  QString why;
  check(conn.platformUsable(&why), "wayland.ownership.offscreen_fixture_usable", why);

  dalinira::engine::GeckoHostProcess::Config launchCfg;
  launchCfg.display = dalinira::engine::GeckoHostProcess::Display::SoftwareWaylandPrototype;
  check(conn.prepareLaunch(launchCfg, 1, &why), "wayland.ownership.prepare_launch", why);
  check(conn.hostStarted(::getpid(), 1, &why), "wayland.ownership.host_started", why);

  SurfaceBinding binding;
  binding.hostPid = ::getpid();
  binding.tag = QStringLiteral("f6-lifecycle-tag-01");
  binding.generation = 1;
  binding.windowId = QStringLiteral("primary-1");

  QPointer<GeckoWaylandPageWindow> page = conn.compositor()->expectSurface(binding, &why);
  check(page != nullptr, "wayland.ownership.page_window_created", why);

  // Embed `page` in QWidget::createWindowContainer to exercise real QWindow/container ownership.
  auto parentWidget = std::make_unique<QWidget>();
  QPointer<QWidget> container = QWidget::createWindowContainer(page, parentWidget.get());
  check(container != nullptr, "wayland.ownership.window_container_created");

  int lostSignals = 0;
  QObject::connect(&conn, &GeckoWaylandHostConnection::outerDisplayLost, &conn, [&](const QString &reason) {
    ++lostSignals;
    if (page) page->markOuterDisplayLost(reason);
  });

  // Trigger outer display loss twice -> must be idempotent, stop compositor, mark page stale/lost.
  conn.markOuterDisplayLost(QStringLiteral("simulated EPIPE"));
  conn.markOuterDisplayLost(QStringLiteral("duplicate EPIPE"));
  check(lostSignals == 1 && conn.isOuterDisplayLost() && !conn.platformUsable(&why) &&
            !conn.compositor()->isRunning(),
        "wayland.ownership.outer_display_lost_idempotent_stops_compositor");
  check(page && page->isOuterDisplayLost() && page->isStale(),
        "wayland.ownership.page_window_marked_lost_and_stale");

  // Re-triggering markOuterDisplayLost on page and tearing down container must not double-free/UAF.
  if (page) page->markOuterDisplayLost(QStringLiteral("duplicate"));
  parentWidget.reset();
  QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  check(page.isNull() && container.isNull(), "wayland.ownership.container_teardown_clean_no_double_free");
}

void testFailClosedShutdownCoordinatorWithTorCleanup(const QString &fakeTorPath) {
  using namespace dalinira::engine::wayland;
  using namespace dalinira::tor;

  QTemporaryDir ephParent;
  check(ephParent.isValid(), "wayland.shutdown.temp_dir");
  const QString ephRoot = ephParent.path() + QStringLiteral("/tor-runtime");
  const QString stagedFake = ephParent.path() + QStringLiteral("/fake-tor");
  check(QFile::copy(QFileInfo(fakeTorPath).absoluteFilePath(), stagedFake) &&
            QFile::setPermissions(stagedFake, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                  QFileDevice::ExeOwner),
        "wayland.shutdown.stage_fake_tor");

  TorBrowserService torSvc;
  TorBrowserService::EnableOptions opts;
  opts.binaryOptions.explicitBinaryPath = stagedFake;
  opts.binaryOptions.allowSystemFallback = false;
  opts.binaryOptions.requireBundledManifest = false;
  opts.ephemeralRootDirectory = ephRoot;
  opts.disableNetwork = false;
  opts.allowTestEnv = true;
  opts.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"), QStringLiteral("bootstrap-100"));
  opts.isolationProbe = [](QString *) { return true; };

  QString err;
  check(torSvc.enableTor(opts, &err) && waitFor([&] { return torSvc.isConnected(); }, 8000),
        "wayland.shutdown.tor_connected_before_disconnect", err);

  QStringList order;
  int exitCodeSeen = -1;
  WaylandFailClosedShutdownHooks hooks;
  hooks.markDisplayLost = [&](const QString &) { order << QStringLiteral("markDisplayLost"); };
  hooks.saveNormalSessions = [&] { order << QStringLiteral("saveNormalSessions"); };
  hooks.disableTorSessions = [&] {
    order << QStringLiteral("disableTorSessions");
    torSvc.disableTor();
  };
  hooks.shutdownGeckoAndTransport = [&] { order << QStringLiteral("shutdownGeckoAndTransport"); };
  hooks.requestAppExit = [&](int code) {
    exitCodeSeen = code;
    order << QStringLiteral("requestAppExit");
  };

  WaylandFailClosedShutdownCoordinator coord(std::move(hooks));
  const bool first = coord.trigger(QStringLiteral("wl_display_get_error=32"));
  const bool second = coord.trigger(QStringLiteral("reentrant-duplicate"));

  const QStringList expected = {
      QStringLiteral("markDisplayLost"),
      QStringLiteral("saveNormalSessions"),
      QStringLiteral("disableTorSessions"),
      QStringLiteral("shutdownGeckoAndTransport"),
      QStringLiteral("requestAppExit"),
  };
  check(first && !second && coord.wasTriggered() && order == expected && exitCodeSeen == 1,
        "wayland.shutdown.ordered_idempotent_fail_closed_sequence");
  check(torSvc.state() == TorSessionState::Disabled && !torSvc.isEnabled() &&
            !QDir(ephRoot + QStringLiteral("/tor-run")).exists() &&
            !QDir(ephRoot + QStringLiteral("/tor-data")).exists() &&
            !QDir(ephRoot + QStringLiteral("/identities")).exists(),
        "wayland.shutdown.tor_process_and_ephemeral_dirs_cleaned");
}

}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  if (argc < 2) {
    std::cerr << "Usage: " << argv[0] << " <path-to-dalinira-tor-fake-daemon>\n";
    return 2;
  }
  const QString fakeTorPath = QString::fromLocal8Bit(argv[1]);

  testReconnectPolicy();
  testWatchdogAndMonitorUnplug();
  testGlPresenterDisplayLostAndDmabufFdOwnership();
  testHostConnectionPageWindowOwnershipAndDisconnect();
  testFailClosedShutdownCoordinatorWithTorCleanup(fakeTorPath);

  std::cout << "Wayland disconnect lifecycle summary: failures=" << g_failures << "\n";
  return g_failures == 0 ? 0 : 1;
}
