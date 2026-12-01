#include "gecko_wayland_dmabuf.h"
#include <QtTest>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>
#include <limits>
using namespace dalinira::engine::wayland;
namespace {
DmaBufLayout image(int fd=0) { return {QSize(64,32),DmaBufArgb8888,{{fd,0,256,0}}}; }
QVector<DmaBufFormat> formats() { return {{DmaBufArgb8888,0,false},{DmaBufXrgb8888,0,false}}; }
}
class TestDmaBuf : public QObject {
  Q_OBJECT
 private slots:
  void validPackedLayout_data() {
    QTest::addColumn<quint32>("format");
    QTest::newRow("argb") << DmaBufArgb8888;
    QTest::newRow("xrgb") << DmaBufXrgb8888;
  }
  void validPackedLayout() {
    QFETCH(quint32,format); auto l=image();l.format=format;
    auto bytes=validateDmaBufLayout(l,formats(),8192);
    QVERIFY(bytes);QCOMPARE(*bytes,quint64(8192));
  }
  void invalidLayouts_data() {
    QTest::addColumn<int>("mutation");
    for(int i=0;i<13;++i)QTest::newRow(qPrintable(QString::number(i)))<<i;
  }
  void invalidLayouts() {
    QFETCH(int,mutation);auto l=image();auto n=formats();quint64 limit=8192;
    switch(mutation){
      case 0:l.pixels={0,32};break;case 1:l.pixels={16385,32};break;
      case 2:l.planes[0].stride=255;break;case 3:l.planes[0].stride=260;break;
      case 4:l.planes[0].offset=std::numeric_limits<quint32>::max();break;
      case 5:l.planes[0].fd=-1;break;case 6:l.planes.append(l.planes[0]);break;
      case 7:l.planes[0].modifier=7;break;case 8:l.format=0;break;
      case 9:n[0].externalOnly=true;break;case 10:limit=8191;break;
      case 11:n.append(n[0]);break;
      case 12:l.planes[0].stride=0x7ffffffc;limit=std::numeric_limits<quint64>::max();break;
    }
    QString why;QVERIFY(!validateDmaBufLayout(l,n,limit,&why));QVERIFY(!why.isEmpty());
  }
  void descriptorOwnership() {
    const int original=memfd_create("descriptor-test-only-not-a-dmabuf",MFD_CLOEXEC);
    QVERIFY(original>=0);int owned=-1;
    {
      auto lease=OwnedDmaBufDescriptors::duplicate(image(original),formats(),8192);
      QVERIFY(lease);owned=lease->layout().planes[0].fd;
      QVERIFY(owned!=original);QVERIFY(fcntl(owned,F_GETFD)&FD_CLOEXEC);
      auto moved=std::move(*lease);QCOMPARE(moved.spanBytes(),quint64(8192));
      close(original);QVERIFY(fcntl(owned,F_GETFD)>=0);
      // Metadata/FD ownership is deliberately not dma-buf or GPU evidence.
      QCOMPARE(inspectAcquireFence(owned),AcquireFenceStatus::Invalid);
    }
    QCOMPARE(fcntl(owned,F_GETFD),-1);
  }
  void fakeAcquireFenceRejected() {
    int pipeFds[2];QVERIFY(pipe2(pipeFds,O_CLOEXEC)==0);
    const int event=eventfd(1,EFD_CLOEXEC);QVERIFY(event>=0);
    QCOMPARE(inspectAcquireFence(-1),AcquireFenceStatus::Invalid);
    QCOMPARE(inspectAcquireFence(pipeFds[0]),AcquireFenceStatus::Invalid);
    QCOMPARE(inspectAcquireFence(event),AcquireFenceStatus::Invalid);
    close(pipeFds[0]);close(pipeFds[1]);close(event);
  }
  void paddingAndOffsetAreBudgeted() {
    auto l=image();l.planes[0].stride=260;l.planes[0].offset=64;
    const auto bytes=validateDmaBufLayout(l,formats(),8384);
    QVERIFY(bytes);QCOMPARE(*bytes,quint64(8384));
    QVERIFY(!validateDmaBufLayout(l,formats(),8383));
    l.planes[0].offset=2;QVERIFY(!validateDmaBufLayout(l,formats(),8384));
    l.planes[0].offset=0;l.planes[0].stride=258;
    QVERIFY(!validateDmaBufLayout(l,formats(),8384));
  }
  void moveAssignmentClosesOldLeaseOnly() {
    const int original=memfd_create("descriptor-move-test",MFD_CLOEXEC);QVERIFY(original>=0);
    auto a=OwnedDmaBufDescriptors::duplicate(image(original),formats(),8192);
    auto b=OwnedDmaBufDescriptors::duplicate(image(original),formats(),8192);
    QVERIFY(a);QVERIFY(b);
    const int old=b->layout().planes[0].fd,transferred=a->layout().planes[0].fd;
    *b=std::move(*a);
    QCOMPARE(fcntl(old,F_GETFD),-1);QVERIFY(fcntl(transferred,F_GETFD)>=0);
    QVERIFY(a->layout().planes.isEmpty());
    b.reset();QCOMPARE(fcntl(transferred,F_GETFD),-1);
    QVERIFY(fcntl(original,F_GETFD)>=0);close(original);
  }
  void closedDescriptorFailsWithoutTakingOwnership() {
    int fds[2];QVERIFY(pipe2(fds,O_CLOEXEC)==0);
    const int closed=fds[0];close(closed);
    QString why;
    QVERIFY(!OwnedDmaBufDescriptors::duplicate(image(closed),formats(),8192,&why));
    QVERIFY(!why.isEmpty());QVERIFY(fcntl(fds[1],F_GETFD)>=0);close(fds[1]);
  }
};
QTEST_APPLESS_MAIN(TestDmaBuf)
#include "tst_gecko_wayland_dmabuf.moc"
