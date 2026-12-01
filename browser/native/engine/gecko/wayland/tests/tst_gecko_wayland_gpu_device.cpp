#include "gecko_wayland_gpu_device.h"
#include <QtTest>
#include <QThread>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
using namespace dalinira::engine::wayland;
namespace {
class FakeSourceLease final:public GpuSourceLease {
 public:
  FakeSourceLease(QStringList &events,bool acknowledged):events(events),acknowledged(acknowledged){}
  ~FakeSourceLease() override {events.append("destroy");}
  bool revokeProducer() noexcept override {events.append("revoke");return acknowledged;}
 private:
  QStringList &events;
  bool acknowledged;
};
}
class TestGpuDeviceRefusals:public QObject {
  Q_OBJECT
 private slots:
  void signaledRetirementDoesNotRevoke() {
    QStringList events;
    std::shared_ptr<GpuSourceLease> lease=std::make_shared<FakeSourceLease>(events,false);
    QVERIFY(retireGpuSourceLease(AcquireFenceStatus::Signaled,lease));
    QVERIFY(!lease);QCOMPARE(events,QStringList({"destroy"}));
  }
  void unfinishedRetirementRevokesBeforeDestruction_data() {
    QTest::addColumn<int>("status");
    QTest::newRow("pending") << int(AcquireFenceStatus::Pending);
    QTest::newRow("failed") << int(AcquireFenceStatus::Failed);
    QTest::newRow("invalid") << int(AcquireFenceStatus::Invalid);
  }
  void unfinishedRetirementRevokesBeforeDestruction() {
    QFETCH(int,status);
    QStringList events;
    std::shared_ptr<GpuSourceLease> lease=std::make_shared<FakeSourceLease>(events,true);
    QVERIFY(retireGpuSourceLease(AcquireFenceStatus(status),lease));
    QVERIFY(!lease);QCOMPARE(events,QStringList({"revoke","destroy"}));
  }
  void failedRevocationRetainsLease_data() {unfinishedRetirementRevokesBeforeDestruction_data();}
  void failedRevocationRetainsLease() {
    QFETCH(int,status);
    QStringList events;
    std::shared_ptr<GpuSourceLease> lease=std::make_shared<FakeSourceLease>(events,false);
    const std::weak_ptr<GpuSourceLease> retained=lease;
    QVERIFY(!retireGpuSourceLease(AcquireFenceStatus(status),lease));
    QVERIFY(lease);QVERIFY(!retained.expired());
    QCOMPARE(events,QStringList({"revoke"}));
    // Test cleanup only; production retains the entire device on false ack.
    lease.reset();QCOMPARE(events,QStringList({"revoke","destroy"}));
  }
  void nonRenderDescriptorsNeverInitialize() {
    GeckoWaylandGpuDevice device;QString why;
    QVERIFY(!device.initializeFromRenderFd(-1,&why));QVERIFY(!why.isEmpty());
    int pipeFds[2];QVERIFY(pipe2(pipeFds,O_CLOEXEC)==0);
    const int mem=memfd_create("not-a-render-node",MFD_CLOEXEC);
    const int event=eventfd(1,EFD_CLOEXEC),null=open("/dev/null",O_RDONLY|O_CLOEXEC);
    QVERIFY(mem>=0 && event>=0 && null>=0);
    for(int fd:{pipeFds[0],mem,event,null}){
      QVERIFY(!device.initializeFromRenderFd(fd,&why));QVERIFY(!why.isEmpty());
      QVERIFY(fcntl(fd,F_GETFD)>=0);QVERIFY(!device.isInitialized());
    }
    close(pipeFds[0]);close(pipeFds[1]);close(mem);close(event);close(null);
    QCOMPARE(device.allocatedBytes(),quint64(0));QVERIFY(device.formats().isEmpty());
  }
  void uninitializedDeviceCannotExportOrCopy() {
    GeckoWaylandGpuDevice device;QString why;
    DmaBufLayout source{QSize(64,32),DmaBufArgb8888,{{0,0,256,0}}};
    QStringList events;
    const auto result=device.copy(source,-1,std::make_shared<FakeSourceLease>(events,true),&why);
    QCOMPARE(result.status,GeckoWaylandGpuDevice::CopyStatus::Rejected);
    QCOMPARE(result.image,quint64(0));QVERIFY(!why.isEmpty());
    QCOMPARE(device.poll(1),AcquireFenceStatus::Invalid);
    QVERIFY(!device.exportReadyImage(1));device.releaseImage(1);
    QCOMPARE(device.allocatedBytes(),quint64(0));
  }
  void wrongThreadCannotInitialize() {
    GeckoWaylandGpuDevice device;bool accepted=true;
    auto *worker=QThread::create([&]{accepted=device.initializeFromRenderFd(-1);});
    worker->start();QVERIFY(worker->wait(5000));delete worker;
    QVERIFY(!accepted);QVERIFY(!device.isInitialized());
  }
  void intelRenderNodeInitializesGbmEglAndLinearFormats() {
    QString why;
    const int probeFd = GeckoWaylandGpuDevice::openIntelRenderNode(&why);
    if (probeFd < 0) QSKIP("No verified Intel i915 render node available in this environment");
    struct stat st{};
    QCOMPARE(fstat(probeFd, &st), 0);
    QVERIFY(S_ISCHR(st.st_mode));
    QCOMPARE(major(st.st_rdev), 226u);
    QVERIFY(minor(st.st_rdev) >= 128u);
    close(probeFd);

    {
      GeckoWaylandGpuDevice device;
      QVERIFY2(device.initializeIntelRenderNode(&why), qPrintable(why));
      QVERIFY(device.isInitialized());
      QCOMPARE(device.renderNodeDevice(), quint64(st.st_rdev));
      QVERIFY2(device.rendererName().contains(QLatin1String("Intel"), Qt::CaseInsensitive),
               qPrintable(device.rendererName()));
      QVERIFY(!device.rendererName().contains(QLatin1String("NVIDIA"), Qt::CaseInsensitive));
      QVERIFY(!device.rendererName().contains(QLatin1String("llvmpipe"), Qt::CaseInsensitive));
      const auto formats = device.formats();
      const auto hasLinearFormat = [&](quint32 fourcc) {
        for (const auto &f : formats)
          if (f.format == fourcc && f.modifier == 0 && !f.externalOnly) return true;
        return false;
      };
      QVERIFY(hasLinearFormat(DmaBufArgb8888));
      QVERIFY(hasLinearFormat(DmaBufXrgb8888));

      // Only one native device may hold the process slot at a time.
      GeckoWaylandGpuDevice second;
      QString secondWhy;
      QVERIFY(!second.initializeIntelRenderNode(&secondWhy));
      QVERIFY2(secondWhy.contains(QLatin1String("already in use")), qPrintable(secondWhy));
    }
    // Destruction releases the process slot cleanly.
    GeckoWaylandGpuDevice after;
    QVERIFY2(after.initializeIntelRenderNode(&why), qPrintable(why));
    QVERIFY(after.isInitialized());
  }
};
QTEST_GUILESS_MAIN(TestGpuDeviceRefusals)
#include "tst_gecko_wayland_gpu_device.moc"
