// DmabufCommitImporter rules with a fake device and fake fences: ordering,
// supersession, lease lifetime, fail-closed paths, teardown. No EGL/GL,
// no GPU: state-machine evidence only.
#include "gecko_wayland_dmabuf_importer.h"
#include "gecko_wayland_gpu_device.h"  // GpuSourceLease
#include "gecko_wayland_gpu_import_device.h"

#include <QMap>
#include <QtTest>

#include <dirent.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace dalinira::engine::wayland;
using Importer = DmabufCommitImporter;

namespace {
int openFds() {
  int n = 0;
  if (DIR *d = opendir("/proc/self/fd")) {
    while (readdir(d)) ++n;
    closedir(d);
  }
  return n;
}

// Stands for the client's wl_buffer reference: destroyed = buffer released.
struct Lease final : GpuSourceLease {
  int *alive;
  explicit Lease(int *counter) : alive(counter) { ++*alive; }
  ~Lease() override { --*alive; }
  bool revokeProducer() noexcept override { return true; }
};

// Like GeckoWaylandGpuDevice: holds the lease until the copy completes; a
// release of a running copy is Pending and completes after the copy.
struct FakeDevice final : Importer::Device {
  struct Image {
    std::shared_ptr<GpuSourceLease> lease;
    bool done = false, failed = false, releaseRequested = false, releaseFails = false;
  };
  QMap<quint64, Image> images;
  QList<quint64> released;
  quint64 next = 0;
  int copies = 0;
  int acquirePendingCalls = 0;  // return AcquirePending this many times
  bool rejectNext = false;
  QString rejectionReason;
  bool nextReleaseFails = false;
  Importer::CopyStatus copy(const DmaBufLayout &, int acquire, std::shared_ptr<GpuSourceLease> lease, quint64 *image,
                            QString *why) override {
    ++copies;
    if (acquire < 0) return Importer::CopyStatus::Rejected;
    if (acquirePendingCalls > 0) {
      --acquirePendingCalls;
      return Importer::CopyStatus::AcquirePending;
    }
    if (rejectNext) {
      rejectNext = false;
      if (why) *why = rejectionReason;
      return Importer::CopyStatus::Rejected;
    }
    *image = ++next;
    Image img;
    img.lease = std::move(lease);
    img.releaseFails = nextReleaseFails;
    images.insert(*image, img);
    return Importer::CopyStatus::Submitted;
  }
  void complete(quint64 id, bool failed = false) {
    auto &img = images[id];
    img.done = true;
    img.failed = failed;
    img.lease.reset();  // copy finished: the source is no longer read
  }
  Importer::ImageStatus poll(quint64 id) override {
    if (!images.contains(id)) return Importer::ImageStatus::Unknown;
    const auto &img = images[id];
    if (!img.done) return Importer::ImageStatus::Pending;
    return img.failed ? Importer::ImageStatus::Failed : Importer::ImageStatus::Ready;
  }
  std::optional<OwnedDmaBufDescriptors> exportReady(quint64) override { return {}; }
  Importer::ReleaseStatus release(quint64 id) override {
    if (!images.contains(id)) return Importer::ReleaseStatus::Unknown;
    auto &img = images[id];
    if (img.releaseFails) return Importer::ReleaseStatus::Failed;
    if (!img.done) {
      img.releaseRequested = true;
      return Importer::ReleaseStatus::Pending;
    }
    images.remove(id);
    released.append(id);
    return Importer::ReleaseStatus::Released;
  }
};

// A real descriptor stands in for the sync file (ownership is what matters).
Importer::FenceExporter fakeFences(bool *available) {
  return [available](const DmaBufLayout &) {
    ExportedAcquireFence f;
    if (!*available) {
      f.status = AcquireExportStatus::NotDmaBuf;
      f.why = QStringLiteral("fake: not a dma-buf");
      return f;
    }
    f.status = AcquireExportStatus::Exported;
    f.fence = OwnedFd(memfd_create("fake-fence", MFD_CLOEXEC));
    return f;
  };
}

DmaBufLayout layout() {
  DmaBufLayout l;
  l.pixels = QSize(64, 64);
  l.format = DmaBufArgb8888;
  l.planes = {{3, 0, 256, 0}};  // never dereferenced by the importer
  return l;
}
}  // namespace

class TestDmabufImporter : public QObject {
  Q_OBJECT
  int fdsAtStart_ = 0;
  int leases_ = 0;
  bool fences_ = true;
  std::shared_ptr<GpuSourceLease> lease() { return std::make_shared<Lease>(&leases_); }

 private slots:
  void init() {
    fdsAtStart_ = openFds();
    leases_ = 0;
    fences_ = true;
  }
  void cleanup() {
    QCOMPARE(leases_, 0);  // every client buffer reference was given back
    QCOMPARE(openFds(), fdsAtStart_);  // every acquire fence was closed
  }

  void noAcquireFenceIsRefusedAndNeverRead() {
    FakeDevice dev;
    fences_ = false;
    Importer imp(&dev, fakeFences(&fences_));
    QString why;
    QVERIFY(!imp.submit(1, layout(), lease(), &why));
    QVERIFY(why.contains(QLatin1String("no acquire fence")));
    QCOMPARE(dev.copies, 0);
    QCOMPARE(imp.counters().refusedNoFence, 1);
  }

  void copyBecomesCurrentAndLeaseLivesUntilCopyDone() {
    FakeDevice dev;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QCOMPARE(imp.copiesInFlight(), 1);
    QCOMPARE(leases_, 1);  // held by the device while the GPU reads
    QVERIFY(!imp.poll());
    QVERIFY(!imp.current());
    dev.complete(1);
    QCOMPARE(leases_, 0);
    QVERIFY(imp.poll());
    QCOMPARE(imp.current()->serial, quint64(1));
    QCOMPARE(imp.current()->image, quint64(1));
    QVERIFY(imp.drain());
    QCOMPARE(dev.released, QList<quint64>({1}));
  }

  void pendingAcquireIsRetriedOnPoll() {
    FakeDevice dev;
    dev.acquirePendingCalls = 2;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QCOMPARE(imp.copiesInFlight(), 0);
    QCOMPARE(leases_, 1);  // waiting: the importer holds it
    imp.poll();            // second AcquirePending (submit used the first)
    QCOMPARE(imp.copiesInFlight(), 0);
    imp.poll();            // submitted now
    QCOMPARE(imp.copiesInFlight(), 1);
    dev.complete(1);
    QVERIFY(imp.poll());
    QVERIFY(imp.drain());
  }

  void newerCommitSupersedesOneNotYetRead() {
    FakeDevice dev;
    dev.acquirePendingCalls = 100;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QCOMPARE(leases_, 1);
    QVERIFY(imp.submit(2, layout(), lease()));
    QCOMPARE(leases_, 1);  // commit 1 released at once: nothing read it
    QCOMPARE(imp.counters().superseded, 1);
    dev.acquirePendingCalls = 0;
    imp.poll();
    dev.complete(1);  // image 1 is commit 2's copy
    QVERIFY(imp.poll());
    QCOMPARE(imp.current()->serial, quint64(2));
    QVERIFY(imp.drain());
  }

  // Commit 2 finishes before commit 1: 2 is current, 1 is never presented
  // and is released once its copy completes.
  void imagesBecomeCurrentInCommitOrderOnly() {
    FakeDevice dev;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QVERIFY(imp.submit(2, layout(), lease()));
    QCOMPARE(imp.copiesInFlight(), 2);
    dev.complete(2);
    QVERIFY(imp.poll());
    QCOMPARE(imp.current()->serial, quint64(2));
    QVERIFY(dev.images[1].releaseRequested);  // still running: Pending
    QCOMPARE(imp.imagesHeld(), 2);
    dev.complete(1);
    QVERIFY(!imp.poll());                      // 1 never becomes current
    QCOMPARE(imp.current()->serial, quint64(2));
    QCOMPARE(dev.released, QList<quint64>({1}));
    QCOMPARE(imp.imagesHeld(), 1);
    // A newer frame releases the previous current one.
    QVERIFY(imp.submit(3, layout(), lease()));
    dev.complete(3);
    QVERIFY(imp.poll());
    QCOMPARE(imp.current()->serial, quint64(3));
    QCOMPARE(dev.released, QList<quint64>({1, 2}));
    QVERIFY(imp.drain());
  }

  void tooManyCopiesAreRefused() {
    FakeDevice dev;
    Importer imp(&dev, fakeFences(&fences_), 2);
    QVERIFY(imp.submit(1, layout(), lease()));
    QVERIFY(imp.submit(2, layout(), lease()));
    QString why;
    QVERIFY(!imp.submit(3, layout(), lease(), &why));
    QCOMPARE(imp.counters().refusedBusy, 1);
    QCOMPARE(leases_, 2);
    dev.complete(1);
    dev.complete(2);
    imp.poll();
    QVERIFY(imp.drain());
  }

  void rejectedCopyDropsTheLease() {
    FakeDevice dev;
    dev.rejectNext = true;
    dev.rejectionReason = QStringLiteral("framebuffer import failed");
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QCOMPARE(imp.counters().copyRejected, 1);
    QCOMPARE(imp.copiesInFlight(), 0);
    QCOMPARE(leases_, 0);
    dev.rejectNext = true;
    dev.rejectionReason = QStringLiteral("device unavailable");
    QVERIFY(imp.submit(2, layout(), lease()));
    QCOMPARE(imp.counters().copyRejected, 2);
    QCOMPARE(imp.counters().firstCopyRejection, QStringLiteral("framebuffer import failed"));
  }

  void serialsMustIncrease() {
    FakeDevice dev;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(5, layout(), lease()));
    QVERIFY(!imp.submit(5, layout(), lease()));
    QVERIFY(!imp.submit(4, layout(), lease()));
    dev.complete(1);
    imp.poll();
    QVERIFY(imp.drain());
  }

  void failedCopyLosesTheDevice() {
    FakeDevice dev;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    QVERIFY(imp.submit(2, layout(), lease()));
    dev.complete(1, /*failed=*/true);
    QVERIFY(imp.poll());
    QVERIFY(imp.isLost());
    QVERIFY(!imp.current());
    QString why;
    QVERIFY(!imp.submit(3, layout(), lease(), &why));
    QCOMPARE(imp.counters().refusedLost, 1);
    dev.complete(2);  // still running at loss: its release completes later
    QVERIFY(imp.drain());
  }

  void failedReleaseLosesTheDevice() {
    FakeDevice dev;
    dev.nextReleaseFails = true;
    Importer imp(&dev, fakeFences(&fences_));
    QVERIFY(imp.submit(1, layout(), lease()));
    dev.nextReleaseFails = false;
    QVERIFY(imp.submit(2, layout(), lease()));
    dev.complete(1);
    dev.complete(2);
    QVERIFY(imp.poll());  // 2 current; releasing 1 fails
    QVERIFY(imp.isLost());
    QCOMPARE(imp.counters().releaseFailed, 1);
    QVERIFY(!imp.current());
    QVERIFY(imp.drain());  // 2 released; 1 is the device's (retained, not tracked)
    QCOMPARE(dev.released, QList<quint64>({2}));
  }

  // The adapter over a device that was never initialized (no render node in
  // this test): every request is refused, never a fake success.
  void uninitializedRealDeviceRefusesEverything() {
    GeckoWaylandGpuDevice device;
    GpuImportDevice adapter(&device);
    Importer imp(&adapter, fakeFences(&fences_));
    QString why;
    QVERIFY(imp.submit(1, layout(), lease(), &why));  // accepted for import ...
    QCOMPARE(imp.counters().copyRejected, 1);         // ... and refused by the device
    QCOMPARE(imp.copiesInFlight(), 0);
    QCOMPARE(adapter.poll(42), Importer::ImageStatus::Unknown);
    QCOMPARE(adapter.release(42), Importer::ReleaseStatus::Unknown);
    GpuImportDevice none(nullptr);
    quint64 image = 0;
    QCOMPARE(none.copy(layout(), -1, lease(), &image, &why), Importer::CopyStatus::Rejected);
    QVERIFY(imp.drain());
  }

  void drainWaitsForRunningCopies() {
    FakeDevice dev;
    {
      Importer imp(&dev, fakeFences(&fences_));
      QVERIFY(imp.submit(1, layout(), lease()));
      QVERIFY(!imp.drain());  // the GPU still reads: release pending
      QCOMPARE(leases_, 1);
      dev.complete(1);
      QVERIFY(imp.drain());
    }
    QCOMPARE(dev.released, QList<quint64>({1}));
  }
};

QTEST_GUILESS_MAIN(TestDmabufImporter)
#include "tst_gecko_wayland_dmabuf_importer.moc"
