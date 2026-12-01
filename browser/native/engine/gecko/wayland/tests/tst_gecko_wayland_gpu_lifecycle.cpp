// GPU-image lifecycle rules with fake fences, leases and native objects.
// No EGL/GL device, no render node, no real file descriptors: the fence
// "descriptors" are plain integers and closing them is only recorded.
// Not hardware evidence.
#include "gecko_wayland_gpu_image_lifecycle.h"
#include <QtTest>
#include <functional>
using namespace dalinira::engine::wayland;
using Result = GpuImageLifecycle::Result;
namespace {
struct World {
  QMap<int, AcquireFenceStatus> fences;
  QList<quint64> destroyed;
  QList<int> closed;
  QStringList events;
  bool nativeDestroyWorks = true;
  GpuImageLifecycle lifecycle{
      [this](int fd) { return fences.value(fd, AcquireFenceStatus::Invalid); },
      [this](quint64 id) {
        if (!nativeDestroyWorks) return false;
        destroyed.append(id);
        return true;
      },
      [this](int fd) { closed.append(fd); }};
};
class Lease final : public GpuSourceLease {
 public:
  Lease(QStringList &events, QString name, bool ack, std::function<void()> onRevoke = {})
      : events_(events), name_(std::move(name)), ack_(ack), onRevoke_(std::move(onRevoke)) {}
  ~Lease() override { events_.append(name_ + ":destroy"); }
  bool revokeProducer() noexcept override {
    events_.append(name_ + ":revoke");
    if (onRevoke_) onRevoke_();
    return ack_;
  }
 private:
  QStringList &events_;
  QString name_;
  bool ack_;
  std::function<void()> onRevoke_;
};
constexpr quint64 MiB64 = 64ULL * 1024 * 1024;
}  // namespace

class TestGpuImageLifecycle : public QObject {
  Q_OBJECT
 private slots:
  // Defect 3: a release requested while the copy runs must be reported as
  // Pending (not silently ignored) and must complete once the fence signals.
  void pendingReleaseIsReportedAndCompletesLater() {
    World w;
    w.fences[10] = AcquireFenceStatus::Pending;
    QVERIFY(w.lifecycle.add(1, MiB64, 10, std::make_shared<Lease>(w.events, "a", true)));
    QCOMPARE(w.lifecycle.poll(1), Result::Pending);
    QCOMPARE(w.lifecycle.release(1), Result::Pending);
    QVERIFY(w.destroyed.isEmpty());
    QVERIFY(w.events.isEmpty());  // source still referenced while the GPU reads
    QCOMPARE(w.lifecycle.allocatedBytes(), MiB64);
    w.fences[10] = AcquireFenceStatus::Signaled;
    w.lifecycle.drain();
    QCOMPARE(w.destroyed, QList<quint64>({1}));
    QCOMPARE(w.closed, QList<int>({10}));
    QCOMPARE(w.events, QStringList({"a:destroy"}));  // dropped, never revoked
    QCOMPARE(w.lifecycle.allocatedBytes(), quint64(0));
    QVERIFY(!w.lifecycle.contains(1));
  }
  void signaledCopyIsReadyThenReleased() {
    World w;
    w.fences[11] = AcquireFenceStatus::Signaled;
    QVERIFY(w.lifecycle.add(2, MiB64, 11, std::make_shared<Lease>(w.events, "b", false)));
    QCOMPARE(w.lifecycle.poll(2), Result::Ready);
    QVERIFY(w.lifecycle.isReady(2));
    QCOMPARE(w.events, QStringList({"b:destroy"}));  // source done after the copy
    QCOMPARE(w.lifecycle.release(2), Result::Released);
    QCOMPARE(w.destroyed, QList<quint64>({2}));
  }
  // Defect 3: a copy that finished with an error is complete (the GPU no
  // longer reads), so it is not ready but is released, never stuck.
  void failedCopyIsCompletedNotStuck() {
    World w;
    w.fences[12] = AcquireFenceStatus::Failed;
    QVERIFY(w.lifecycle.add(3, MiB64, 12, std::make_shared<Lease>(w.events, "c", false)));
    QCOMPARE(w.lifecycle.poll(3), Result::Failed);
    QVERIFY(!w.lifecycle.isReady(3));
    QCOMPARE(w.lifecycle.release(3), Result::Released);
    QCOMPARE(w.destroyed, QList<quint64>({3}));
    QCOMPARE(w.lifecycle.allocatedBytes(), quint64(0));
  }
  // An unobservable completion (invalid fence) is never destroyed and its
  // lease is never dropped; teardown refuses.
  void unobservableCompletionIsRetained() {
    World w;
    w.fences[13] = AcquireFenceStatus::Invalid;
    QVERIFY(w.lifecycle.add(4, MiB64, 13, std::make_shared<Lease>(w.events, "d", true)));
    QCOMPARE(w.lifecycle.release(4), Result::Failed);
    QVERIFY(w.lifecycle.completionUnknown(4));
    QVERIFY(w.destroyed.isEmpty());
    QVERIFY(w.events.isEmpty());
    QVERIFY(!w.lifecycle.retireAll([] { return true; }));
    QVERIFY(w.destroyed.isEmpty());
    QVERIFY(w.events.isEmpty());  // not even revoked: the GPU may still read
    QCOMPARE(w.lifecycle.allocatedBytes(), MiB64);
  }
  // Teardown of a running copy: producer revocation, then GPU idle, then
  // destruction, in that order.
  void teardownRunningCopyRevokesWaitsThenDestroys() {
    World w;
    w.fences[14] = AcquireFenceStatus::Pending;
    QVERIFY(w.lifecycle.add(5, MiB64, 14, std::make_shared<Lease>(w.events, "e", true)));
    QStringList order;
    const bool ok = w.lifecycle.retireAll([&] {
      order = w.events;
      order.append("idle");
      return true;
    });
    QVERIFY(ok);
    QCOMPARE(order, QStringList({"e:revoke", "e:destroy", "idle"}));
    QCOMPARE(w.destroyed, QList<quint64>({5}));
    QCOMPARE(w.closed, QList<int>({14}));
    QCOMPARE(w.lifecycle.allocatedBytes(), quint64(0));
  }
  void teardownRefusedRevocationRetainsEverything() {
    World w;
    w.fences[15] = AcquireFenceStatus::Pending;
    auto lease = std::make_shared<Lease>(w.events, "f", false);
    const std::weak_ptr<GpuSourceLease> weak = lease;
    QVERIFY(w.lifecycle.add(6, MiB64, 15, std::move(lease)));
    bool idleCalled = false;
    QVERIFY(!w.lifecycle.retireAll([&] { idleCalled = true; return true; }));
    QVERIFY(!idleCalled);
    QVERIFY(w.destroyed.isEmpty());
    QVERIFY(!weak.expired());
    QCOMPARE(w.events, QStringList({"f:revoke"}));
  }
  void teardownWithoutGpuIdleDestroysNothing() {
    World w;
    w.fences[16] = AcquireFenceStatus::Pending;
    QVERIFY(w.lifecycle.add(7, MiB64, 16, std::make_shared<Lease>(w.events, "g", true)));
    QVERIFY(!w.lifecycle.retireAll([] { return false; }));
    QVERIFY(w.destroyed.isEmpty());
    QVERIFY(w.closed.isEmpty());
  }
  // Defect 1: a lease callback that re-enters during teardown must not
  // mutate the entries being iterated; every call reports Busy.
  void reentrantCallbacksDuringTeardownAreBusy() {
    World w;
    w.fences[17] = AcquireFenceStatus::Pending;
    w.fences[18] = AcquireFenceStatus::Pending;
    QList<Result> seen;
    bool added = true;
    auto reenter = [&] {
      seen.append(w.lifecycle.release(9));
      seen.append(w.lifecycle.poll(9));
      w.lifecycle.drain();
      added = w.lifecycle.add(99, MiB64, -1, std::make_shared<Lease>(w.events, "z", true));
      seen.append(w.lifecycle.release(8));
    };
    QVERIFY(w.lifecycle.add(8, MiB64, 17, std::make_shared<Lease>(w.events, "h", true, reenter)));
    QVERIFY(w.lifecycle.add(9, MiB64, 18, std::make_shared<Lease>(w.events, "i", true)));
    QVERIFY(w.lifecycle.retireAll([] { return true; }));
    QCOMPARE(seen, QList<Result>({Result::Busy, Result::Busy, Result::Busy}));
    QVERIFY(!added);
    QCOMPARE(w.destroyed, QList<quint64>({8, 9}));
    QCOMPARE(w.lifecycle.size(), 0);
    QVERIFY(!w.lifecycle.retireAll([] { return true; }));  // single-use
  }
  void nativeDestroyFailureKeepsTheEntry() {
    World w;
    w.fences[19] = AcquireFenceStatus::Signaled;
    QVERIFY(w.lifecycle.add(10, MiB64, 19, std::make_shared<Lease>(w.events, "j", true)));
    w.nativeDestroyWorks = false;
    QCOMPARE(w.lifecycle.release(10), Result::Pending);
    QVERIFY(w.lifecycle.contains(10));
    QVERIFY(w.closed.isEmpty());
    QCOMPARE(w.lifecycle.allocatedBytes(), MiB64);
    w.nativeDestroyWorks = true;
    QCOMPARE(w.lifecycle.release(10), Result::Released);
    QCOMPARE(w.closed, QList<int>({19}));
  }
  void addRefusalsCloseTheFenceAndKeepAccounting() {
    World w;
    QVERIFY(!w.lifecycle.add(11, MiB64, 20, nullptr));
    QVERIFY(w.lifecycle.add(12, MiB64, 21, std::make_shared<Lease>(w.events, "k", true)));
    QVERIFY(!w.lifecycle.add(12, MiB64, 22, std::make_shared<Lease>(w.events, "l", true)));
    QVERIFY(!w.lifecycle.add(0, MiB64, 23, std::make_shared<Lease>(w.events, "m", true)));
    QCOMPARE(w.closed, QList<int>({20, 22, 23}));
    QCOMPARE(w.lifecycle.size(), 1);
    QCOMPARE(w.lifecycle.allocatedBytes(), MiB64);
  }
  void unknownImagesAreReportedAsUnknown() {
    World w;
    QCOMPARE(w.lifecycle.poll(42), Result::Unknown);
    QCOMPARE(w.lifecycle.release(42), Result::Unknown);
    QVERIFY(w.lifecycle.retireAll({}));  // nothing to retire
  }
};
QTEST_GUILESS_MAIN(TestGpuImageLifecycle)
#include "tst_gecko_wayland_gpu_lifecycle.moc"
