#pragma once
#include "gecko_wayland_dmabuf.h"
#include <QObject>
#include <memory>

namespace dalinira::engine::wayland {
// GUI-thread-only native device. Initialization requires a render FD supplied
// by an authorized real run; this class never opens a render node or falls
// back to software. Initialization is not hardware acceptance evidence.
class GpuSourceLease {
 public:
  virtual ~GpuSourceLease() = default;
  // Trusted synchronous compositor disconnect acknowledgement. Must not delete
  // the device. Callers must disconnect producers before device teardown;
  // a false acknowledgement blocks recovery and retains all native resources.
  virtual bool revokeProducer() noexcept = 0;
};
// Retirement only: true permits dropping source references, never wl_buffer
// release or presentation success. A failed revocation leaves the lease intact.
bool retireGpuSourceLease(AcquireFenceStatus, std::shared_ptr<GpuSourceLease> &);

class GeckoWaylandGpuDevice final : public QObject {
  Q_OBJECT
 public:
  explicit GeckoWaylandGpuDevice(QObject *parent=nullptr);
  ~GeckoWaylandGpuDevice() override;
  static int openIntelRenderNode(QString *why=nullptr);
  bool initializeFromRenderFd(int borrowedFd, QString *why=nullptr);
  bool initializeIntelRenderNode(QString *why=nullptr);
  bool isInitialized() const;
  quint64 renderNodeDevice() const;
  QString rendererName() const;
  QVector<DmaBufFormat> formats() const;
  enum class CopyStatus { Rejected, AcquirePending, Submitted };
  struct CopyResult { CopyStatus status=CopyStatus::Rejected; quint64 image=0; };
  // sourceLease keeps the applied Qt/Wayland buffer reference alive. The
  // returned image cannot be exported before its GPU-copy fence signals.
  CopyResult copy(const DmaBufLayout &, int acquireSyncFile,
                  std::shared_ptr<GpuSourceLease> sourceLease, QString *why=nullptr);
  // Also completes releases requested earlier whose copies have finished.
  AcquireFenceStatus poll(quint64 image);
  // Caller-owned CLOEXEC duplicates of a ready image's descriptors (the
  // device keeps and closes its own); empty unless the copy has completed.
  std::optional<OwnedDmaBufDescriptors> exportReadyImage(quint64 image) const;
  // Released: native objects destroyed. Pending: the GPU copy is still
  // running; the release completes in a later poll(). Failed: the copy's
  // completion cannot be observed, so nothing is destroyed. Unknown: no image.
  enum class ReleaseStatus { Released, Pending, Failed, Unknown };
  ReleaseStatus releaseImage(quint64 image);
  quint64 allocatedBytes() const;
 signals:
  // At most once per device, only after successful initialization.
  void contextLost(const QString &why);
 private:
  void invalidate(const char *why);
  struct Impl;
  std::unique_ptr<Impl> d;
};
}
