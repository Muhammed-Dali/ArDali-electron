#pragma once
// Commit-side import of dma-buf surface commits (one page surface).
//
//   commit ─▶ acquire fence (implicit sync, fail closed)
//          ─▶ waiting for acquire ─▶ GPU copy submitted ─▶ ready ─▶ presented
//
// Rules (each has a test):
//  * No acquire fence (not a dma-buf, old kernel, error): the commit is
//    refused; the buffer is never read unsynchronized.
//  * A newer commit supersedes an older one that has not reached the GPU:
//    the older lease is dropped at once (nothing reads it).
//  * At most one commit waits for its acquire fence and at most
//    maxCopiesInFlight copies run; beyond that a commit is refused.
//  * Images become current strictly in commit order; once a newer image is
//    current, every older image is released (never presented later).
//  * The source lease (the client's wl_buffer reference) is the device's
//    until the GPU copy completes; this class never drops it earlier.
//  * A device failure (contextLost, failed copy, a release the device cannot
//    complete) drops everything and refuses later commits.
//  * Teardown releases every image; images whose release is still pending
//    stay tracked until drain() reports none left.
//
// No EGL, GL or Qt here; GeckoWaylandGpuDevice is reached through Device.
// Being ready is not presentation, and nothing here is hardware evidence.
#include "gecko_wayland_acquire_fence.h"
#include <QString>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>

namespace dalinira::engine::wayland {

class GpuSourceLease;

class DmabufCommitImporter {
 public:
  enum class CopyStatus { Rejected, AcquirePending, Submitted };
  enum class ImageStatus { Pending, Ready, Failed, Unknown };
  enum class ReleaseStatus { Released, Pending, Failed, Unknown };
  struct Device {
    virtual ~Device() = default;
    virtual CopyStatus copy(const DmaBufLayout &, int acquireSyncFile, std::shared_ptr<GpuSourceLease> lease,
                            quint64 *image, QString *why) = 0;
    virtual ImageStatus poll(quint64 image) = 0;
    virtual ReleaseStatus release(quint64 image) = 0;
    // Caller-owned duplicates of a ready image's descriptors; empty unless ready.
    virtual std::optional<OwnedDmaBufDescriptors> exportReady(quint64 image) = 0;
  };
  using FenceExporter = std::function<ExportedAcquireFence(const DmaBufLayout &)>;

  // `device` must outlive this object. The exporter defaults to
  // exportAcquireFence() (tests inject one).
  explicit DmabufCommitImporter(Device *device, FenceExporter exporter = {}, int maxCopiesInFlight = 2);
  ~DmabufCommitImporter();
  DmabufCommitImporter(const DmabufCommitImporter &) = delete;
  DmabufCommitImporter &operator=(const DmabufCommitImporter &) = delete;

  // `layout`'s descriptors are borrowed and must stay valid while `lease`
  // lives, including if the client destroys its wl_buffer. Serials must increase.
  bool submit(quint64 serial, const DmaBufLayout &layout, std::shared_ptr<GpuSourceLease> lease,
              QString *why = nullptr);
  // Advances waiting commits and copies. Returns true when current() changed.
  bool poll();
  struct Current {
    quint64 serial = 0;
    quint64 image = 0;
  };
  // The newest ready image (to present), if any.
  std::optional<Current> current() const;
  // Descriptors of current() (empty when none or the device refuses).
  std::optional<OwnedDmaBufDescriptors> exportCurrent();
  // A commit waits for its acquire fence or a copy is running: poll() again.
  bool busy() const { return waiting_.has_value() || !copies_.isEmpty() || !releasing_.isEmpty(); }
  // A device failure: everything dropped, later commits refused.
  void deviceLost(const QString &why);
  bool isLost() const { return lost_; }
  // Releases every image. Returns true when none is left; call again
  // (after polling) while it returns false.
  bool drain();

  struct Counters {
    int refusedNoFence = 0, refusedBusy = 0, refusedLost = 0, superseded = 0, copyRejected = 0,
        copyFailed = 0, releaseFailed = 0, presentedOutOfOrderPrevented = 0;
    QString firstCopyRejection;
  };
  const Counters &counters() const { return counters_; }
  int copiesInFlight() const;
  int imagesHeld() const;  // copies in flight + current + releases pending

 private:
  struct Waiting {
    quint64 serial = 0;
    DmaBufLayout layout;
    OwnedFd fence;
    std::shared_ptr<GpuSourceLease> lease;
  };
  struct Copy {
    quint64 serial = 0;
    quint64 image = 0;
  };
  void releaseImage(quint64 image);
  void noteRelease(quint64 image, ReleaseStatus status, bool tracked);
  void retryReleases();
  void releaseAll();
  void tryCopyWaiting();

  Device *device_;
  FenceExporter exporter_;
  int maxCopies_;
  bool lost_ = false;
  quint64 lastSerial_ = 0;
  std::optional<Waiting> waiting_;
  QVector<Copy> copies_;          // submitted, in serial order
  std::optional<Current> current_;
  QVector<quint64> releasing_;    // release returned Pending
  Counters counters_;
};

}  // namespace dalinira::engine::wayland
