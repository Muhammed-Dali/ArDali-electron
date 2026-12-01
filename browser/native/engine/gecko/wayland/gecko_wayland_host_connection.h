#pragma once
#include "../gecko_native_display_transport.h"
#include "gecko_wayland_compositor.h"
#include <QTemporaryDir>

namespace dalinira::engine::wayland {
class GeckoWaylandGpuDevice;
class GpuImportDevice;
// Explicitly constructed by an isolated harness/integrator. No product
// environment switch or default selection is installed by this class.
class GeckoWaylandHostConnection final : public QObject, public GeckoNativeDisplayTransport {
  Q_OBJECT
 public:
  enum class Mode { NativeWayland, OffscreenSyntheticFixture };
  struct Config {
    QString privateRoot;
    Mode mode = Mode::NativeWayland;
    AdmissionPolicy policy = AdmissionPolicy::HostProcessOnly;
    QString expectedExecutable;  // JailedHost: canonical pinned GRE executable
    int maxDescendantDepth = 2;  // JailedHost: depth in [1..8]
    bool brokerClipboard = true; // false for Tor: inert wl_data_device_manager
    bool allowGpu = true;        // false for Tor: software WebRender + SHM Frame Seal v1 only
    QString directoryPrefix = QStringLiteral("w-");
  };
  explicit GeckoWaylandHostConnection(QString privateRoot, Mode mode = Mode::NativeWayland);
  explicit GeckoWaylandHostConnection(Config config);
  static std::shared_ptr<GeckoWaylandHostConnection> createTorJailedSoftware(
      QString privateRoot, QString expectedExecutable, Mode mode = Mode::NativeWayland,
      int maxDescendantDepth = 2);
  ~GeckoWaylandHostConnection() override;
  bool prepareLaunch(GeckoHostProcess::Config &launch, quint64 generation, QString *why) override;
  bool hostStarted(qint64 pid, quint64 generation, QString *why) override;
  void stop() override;
  GeckoPresentationBackend *createPresentation(GeckoSession *session, QObject *owner) override;
  bool platformUsable(QString *why) const override;
  bool matches(qint64 pid, quint64 generation) const;
  // Idempotent notification when the outer Wayland display connection breaks:
  // emits outerDisplayLost(reason) synchronously so all presentation adapters
  // mark their QWindow/EGL presenters display-lost before stopping internal
  // Wayland compositor & GPU resources.
  void markOuterDisplayLost(const QString &reason);
  bool isOuterDisplayLost() const noexcept { return outerDisplayLost_; }
  GeckoWaylandCompositor *compositor() { return &compositor_; }
  GeckoWaylandGpuDevice *gpuDevice() const { return gpuDevice_.get(); }
  QString socketPath() const { return compositor_.socketPath(); }

 signals:
  void outerDisplayLost(const QString &reason);

 private:
  QString root_;
  Mode mode_;
  AdmissionPolicy policy_ = AdmissionPolicy::HostProcessOnly;
  QString expectedExecutable_;
  QString activeExpectedExecutable_;
  int maxDescendantDepth_ = 2;
  bool brokerClipboard_ = true;
  bool allowGpu_ = true;
  QString directoryPrefix_ = QStringLiteral("w-");
  std::unique_ptr<QTemporaryDir> directory_;
  std::unique_ptr<GeckoWaylandGpuDevice> gpuDevice_;
  std::unique_ptr<GpuImportDevice> importDevice_;
  GeckoWaylandCompositor compositor_;
  qint64 pid_ = 0;
  quint64 generation_ = 0;
  bool outerDisplayLost_ = false;
};
}
