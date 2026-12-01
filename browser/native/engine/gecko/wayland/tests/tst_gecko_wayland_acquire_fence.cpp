// exportAcquireFence(): implicit-sync acquire fences of dma-buf planes.
// Real dma-bufs come from /dev/udmabuf (CPU memory, no GPU, no writers, so
// every exported fence is already signalled); memfds stand in for impostors.
// Kernel fence plumbing only: not GPU, import or presentation evidence.
#include "gecko_wayland_acquire_fence.h"

#include <QtTest>

#include <dirent.h>
#include <fcntl.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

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

constexpr qint64 kBytes = 64 * 1024;

int memfdOf(qint64 bytes, unsigned flags = MFD_CLOEXEC) {
  const int fd = memfd_create("fence-test", flags);
  if (fd >= 0 && ftruncate(fd, bytes) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

// A real dma-buf (udmabuf over a sealed memfd), or -1 with `why`.
int udmabufOf(qint64 bytes, QString *why) {
  const int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  if (dev < 0) {
    *why = QStringLiteral("/dev/udmabuf: %1").arg(QString::fromLocal8Bit(strerror(errno)));
    return -1;
  }
  const int mem = memfdOf(bytes, MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int buf = -1;
  if (mem >= 0 && fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
    udmabuf_create create{};
    create.memfd = uint32_t(mem);
    create.flags = UDMABUF_FLAGS_CLOEXEC;
    create.offset = 0;
    create.size = uint64_t(bytes);
    buf = ioctl(dev, UDMABUF_CREATE, &create);
    if (buf < 0) *why = QStringLiteral("UDMABUF_CREATE: %1").arg(QString::fromLocal8Bit(strerror(errno)));
  } else {
    *why = QStringLiteral("sealed memfd failed");
  }
  if (mem >= 0) close(mem);
  close(dev);
  return buf;
}

DmaBufLayout layoutOf(std::initializer_list<int> fds) {
  DmaBufLayout l;
  l.pixels = QSize(64, 64);
  l.format = DmaBufArgb8888;
  for (int fd : fds) l.planes.append({fd, 0, 256, 0});
  return l;
}
}  // namespace

class TestAcquireFence : public QObject {
  Q_OBJECT
  int fdsAtStart_ = 0;

  int requireUdmabuf() {
    QString why;
    const int fd = udmabufOf(kBytes, &why);
    if (fd < 0) qWarning().noquote() << "no real dma-buf available:" << why;
    return fd;
  }

 private slots:
  void init() { fdsAtStart_ = openFds(); }
  void cleanup() { QCOMPARE(openFds(), fdsAtStart_); }

  void memfdIsNotADmaBuf() {
    const int fd = memfdOf(kBytes);
    auto r = exportAcquireFence(layoutOf({fd}));
    QCOMPARE(r.status, AcquireExportStatus::NotDmaBuf);
    QVERIFY(!r.fence.valid());
    QVERIFY(!r.why.isEmpty());
    close(fd);
  }

  void invalidDescriptorsFail() {
    QCOMPARE(exportAcquireFence(layoutOf({})).status, AcquireExportStatus::Failed);
    QCOMPARE(exportAcquireFence(layoutOf({-1})).status, AcquireExportStatus::Failed);
    const int fd = memfdOf(kBytes);
    close(fd);  // now a closed number
    QCOMPARE(exportAcquireFence(layoutOf({fd})).status, AcquireExportStatus::Failed);
  }

  void dmabufPlaneYieldsAFence() {
    const int buf = requireUdmabuf();
    QVERIFY2(buf >= 0, "udmabuf required (a SKIP would not be evidence)");
    auto r = exportAcquireFence(layoutOf({buf}));
    QCOMPARE(r.status, AcquireExportStatus::Exported);
    QVERIFY(r.fence.valid());
    QVERIFY(fcntl(r.fence.get(), F_GETFD) & FD_CLOEXEC);
    // No writer ever touched it: the fence exists and has signalled.
    QCOMPARE(inspectAcquireFence(r.fence.get()), AcquireFenceStatus::Signaled);
    // The plane descriptor is borrowed: still open, still a dma-buf.
    QVERIFY(fcntl(buf, F_GETFD) >= 0);
    QCOMPARE(exportAcquireFence(layoutOf({buf})).status, AcquireExportStatus::Exported);
    r.fence.reset();
    close(buf);
  }

  void planesAreMergedIntoOneFence() {
    const int a = requireUdmabuf(), b = requireUdmabuf();
    QVERIFY(a >= 0 && b >= 0);
    auto r = exportAcquireFence(layoutOf({a, b, a}));
    QCOMPARE(r.status, AcquireExportStatus::Exported);
    QCOMPARE(inspectAcquireFence(r.fence.get()), AcquireFenceStatus::Signaled);
    r.fence.reset();
    close(a);
    close(b);
  }

  // One impostor plane refuses the whole buffer, and the fences already
  // exported for the earlier planes are closed.
  void anImpostorPlaneRefusesTheBuffer() {
    const int a = requireUdmabuf();
    QVERIFY(a >= 0);
    const int m = memfdOf(kBytes);
    auto r = exportAcquireFence(layoutOf({a, m}));
    QCOMPARE(r.status, AcquireExportStatus::NotDmaBuf);
    QVERIFY(!r.fence.valid());
    close(a);
    close(m);
  }

  void ownedFdMovesAndCloses() {
    const int fd = memfdOf(kBytes);
    {
      OwnedFd a(fd);
      OwnedFd b(std::move(a));
      QVERIFY(!a.valid());
      QCOMPARE(b.get(), fd);
      OwnedFd c;
      c = std::move(b);
      QCOMPARE(c.get(), fd);
    }
    QVERIFY(fcntl(fd, F_GETFD) < 0);  // closed exactly once
  }
};

QTEST_GUILESS_MAIN(TestAcquireFence)
#include "tst_gecko_wayland_acquire_fence.moc"
