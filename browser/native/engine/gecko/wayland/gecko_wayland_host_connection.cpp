#include "gecko_wayland_host_connection.h"
#include "gecko_wayland_presentation_adapter.h"
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
#include "gecko_wayland_gpu_device.h"
#include "gecko_wayland_gpu_import_device.h"
#endif
#include "../gecko_session.h"
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <wayland-client-core.h>

namespace dalinira::engine::wayland {
#if !defined(DALINIRA_NATIVE_WAYLAND_GPU)
class GeckoWaylandGpuDevice {};
class GpuImportDevice {};
#endif
GeckoWaylandHostConnection::GeckoWaylandHostConnection(QString root, Mode mode)
    : root_(std::move(root)), mode_(mode) {}
GeckoWaylandHostConnection::GeckoWaylandHostConnection(Config config)
    : root_(std::move(config.privateRoot)),
      mode_(config.mode),
      policy_(config.policy),
      expectedExecutable_(std::move(config.expectedExecutable)),
      maxDescendantDepth_(config.maxDescendantDepth),
      brokerClipboard_(config.brokerClipboard),
      allowGpu_(config.allowGpu),
      directoryPrefix_(config.directoryPrefix.isEmpty() ? QStringLiteral("w-") : std::move(config.directoryPrefix)) {}
std::shared_ptr<GeckoWaylandHostConnection> GeckoWaylandHostConnection::createTorJailedSoftware(
    QString privateRoot, QString expectedExecutable, Mode mode, int maxDescendantDepth) {
  Config cfg;
  cfg.privateRoot = std::move(privateRoot);
  cfg.mode = mode;
  cfg.policy = AdmissionPolicy::JailedHost;
  cfg.expectedExecutable = std::move(expectedExecutable);
  cfg.maxDescendantDepth = maxDescendantDepth;
  cfg.brokerClipboard = false;  // Tor clipboard & drag-and-drop strictly isolated from normal desktop/tabs
  cfg.allowGpu = false;         // Tor mode: software WebRender + SHM Frame Seal v1 only, no GPU/DRM
  cfg.directoryPrefix = QStringLiteral("tor-wl-");
  return std::make_shared<GeckoWaylandHostConnection>(std::move(cfg));
}
GeckoWaylandHostConnection::~GeckoWaylandHostConnection() { stop(); }
bool GeckoWaylandHostConnection::platformUsable(QString *why) const {
  if (outerDisplayLost_) {
    if (why) *why = QStringLiteral("outer Wayland display connection lost");
    return false;
  }
  const QString platform = QGuiApplication::platformName();
  const bool fixture = mode_ == Mode::OffscreenSyntheticFixture && platform == QLatin1String("offscreen");
  // Measured connection (Qt's public native interface), not WAYLAND_DISPLAY
  // or XDG_SESSION_TYPE hints.
  auto *wayland = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() : nullptr;
  wl_display *display = wayland ? wayland->display() : nullptr;
  const bool connected =
      platform.startsWith(QLatin1String("wayland")) && display != nullptr && wl_display_get_error(display) == 0;
  if (fixture || connected) return true;
  if (why) *why = QStringLiteral("native Wayland connection required (offscreen accepted only by the synthetic fixture mode)");
  return false;
}
bool GeckoWaylandHostConnection::prepareLaunch(GeckoHostProcess::Config &launch, quint64 generation, QString *why) {
  const bool softwareMode = launch.display == GeckoHostProcess::Display::SoftwareWaylandPrototype;
  const bool intelGpuMode = launch.display == GeckoHostProcess::Display::IntelGpuWaylandPrototype;
  if (compositor_.isRunning() || generation == 0 || (!softwareMode && !intelGpuMode)) {
    if (why) *why = QStringLiteral("native transport is busy or the launch mode/generation is invalid");
    return false;
  }
  if (!platformUsable(why) || !GeckoWaylandCompositor::verifyPrivateDirectory(root_, why)) return false;
  if (intelGpuMode && (!allowGpu_ || policy_ == AdmissionPolicy::JailedHost)) {
    if (why) *why = QStringLiteral("GPU/dmabuf Wayland mode is forbidden on this isolated compositor");
    return false;
  }
  GeckoWaylandCompositor::Options options;
  options.policy = policy_;
  options.pidfd = PidfdRequirement::Required;
  options.brokerClipboard = brokerClipboard_;
  activeExpectedExecutable_.clear();
  if (policy_ == AdmissionPolicy::JailedHost) {
    const QString runtimeCanon =
        launch.runtime.executable.isEmpty() ? QString() : QFileInfo(launch.runtime.executable).canonicalFilePath();
    const QString pinnedCanon =
        expectedExecutable_.isEmpty() ? runtimeCanon : QFileInfo(expectedExecutable_).canonicalFilePath();
    if (pinnedCanon.isEmpty()) {
      if (why) *why = QStringLiteral("JailedHost requires a valid canonical pinned executable");
      return false;
    }
    if (!runtimeCanon.isEmpty() && runtimeCanon != pinnedCanon) {
      if (why) {
        *why = QStringLiteral("launch executable '%1' does not match pinned jailed executable '%2'")
                   .arg(runtimeCanon, pinnedCanon);
      }
      return false;
    }
    activeExpectedExecutable_ = pinnedCanon;
  }
  if (intelGpuMode) {
#if defined(DALINIRA_NATIVE_WAYLAND_GPU)
    auto gpu = std::make_unique<GeckoWaylandGpuDevice>();
    if (!gpu->initializeIntelRenderNode(why)) return false;
    auto importer = std::make_unique<GpuImportDevice>(gpu.get());
    options.policy = AdmissionPolicy::HostAndGlxtestChild;
    options.dmabuf.enabled = true;
    options.dmabuf.formats = gpu->formats();
    options.dmabuf.mainDevice = gpu->renderNodeDevice();
    gpuDevice_ = std::move(gpu);
    importDevice_ = std::move(importer);
    compositor_.setDmabufImportDevice(importDevice_.get());
#else
    if (why) *why = QStringLiteral("native Wayland GPU support is not enabled in this build");
    return false;
#endif
  }
  directory_ = std::make_unique<QTemporaryDir>(root_ + QLatin1Char('/') + directoryPrefix_ + QStringLiteral("XXXXXX"));
  if (!directory_->isValid()) {
    compositor_.setDmabufImportDevice(nullptr);
    importDevice_.reset();
    gpuDevice_.reset();
    activeExpectedExecutable_.clear();
    if (why) *why = QStringLiteral("cannot create private Wayland directory");
    return false;
  }
  options.runtimeDirectory = directory_->path();
  options.socketName = QStringLiteral("w");
  if (!compositor_.start(options, why)) {
    compositor_.setDmabufImportDevice(nullptr);
    importDevice_.reset();
    gpuDevice_.reset();
    directory_.reset();
    activeExpectedExecutable_.clear();
    return false;
  }
  generation_ = generation;
  launch.privateWaylandDisplay = compositor_.socketPath();
  return true;
}
bool GeckoWaylandHostConnection::hostStarted(qint64 pid, quint64 generation, QString *why) {
  const auto process = readProcStat(pid);
  if (!compositor_.isRunning() || pid_ || generation != generation_ || !process ||
      !compositor_.registerHost(pid, process->startTime, generation, why, activeExpectedExecutable_,
                                maxDescendantDepth_)) {
    if (why && why->isEmpty()) *why = QStringLiteral("native host registration failed");
    return false;
  }
  pid_ = pid;
  const qreal dpr = QGuiApplication::primaryScreen() ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1.0;
  if (!compositor_.createHostBootstrapOutput(pid, dpr, why)) {
    compositor_.unregisterHost(pid); pid_=0; return false;
  }
  return true;
}
void GeckoWaylandHostConnection::markOuterDisplayLost(const QString &reason) {
  if (outerDisplayLost_) return;
  outerDisplayLost_ = true;
  emit outerDisplayLost(reason);
  stop();
}
bool GeckoWaylandHostConnection::matches(qint64 pid, quint64 generation) const {
  return pid > 0 && pid == pid_ && generation == generation_ && compositor_.isRunning() &&
         compositor_.currentGeneration(pid) == generation;
}
void GeckoWaylandHostConnection::stop() {
  if (pid_) compositor_.unregisterHost(pid_);
  pid_ = 0; generation_ = 0;
  activeExpectedExecutable_.clear();
  compositor_.shutdown();
  compositor_.setDmabufImportDevice(nullptr);
  importDevice_.reset();
  gpuDevice_.reset();
  directory_.reset();
}
GeckoPresentationBackend *GeckoWaylandHostConnection::createPresentation(GeckoSession *session, QObject *owner) {
  return new GeckoWaylandPresentationAdapter(this, session, owner);
}
}
