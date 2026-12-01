// readLinearDmaBuf() on real dma-bufs from /dev/udmabuf (CPU memory filled
// with a known pattern): pixels, stride/offset, sync brackets, refusals.
// Not GPU evidence: udmabuf has no GPU behind it.
#include "gecko_wayland_dmabuf_readback.h"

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

constexpr qint64 kPage = 4096;

// A memfd of `bytes` (rounded up to pages) holding `fill(offset)` bytes.
int filledMemfd(qint64 bytes, const QByteArray &content, unsigned flags) {
  const qint64 size = (bytes + kPage - 1) / kPage * kPage;
  const int fd = memfd_create("readback-test", flags);
  if (fd < 0 || ftruncate(fd, size) != 0 || pwrite(fd, content.constData(), size_t(content.size()), 0) != content.size()) {
    if (fd >= 0) close(fd);
    return -1;
  }
  return fd;
}

int udmabufWith(qint64 bytes, const QByteArray &content) {
  const int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  if (dev < 0) return -1;
  const qint64 size = (bytes + kPage - 1) / kPage * kPage;
  const int mem = filledMemfd(bytes, content, MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int buf = -1;
  if (mem >= 0 && fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
    udmabuf_create c{};
    c.memfd = uint32_t(mem);
    c.flags = UDMABUF_FLAGS_CLOEXEC;
    c.size = uint64_t(size);
    buf = ioctl(dev, UDMABUF_CREATE, &c);
  }
  if (mem >= 0) close(mem);
  close(dev);
  return buf;
}

// Row y, pixel x = 0xAARRGGBB with A=0xff, R=x, G=y, B=0x5a (little endian
// in memory), rows `stride` bytes apart starting at `offset`.
QByteArray pattern(int w, int h, int stride, int offset) {
  QByteArray b(offset + stride * h, char(0x77));
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const quint32 px = 0xff000000u | (quint32(x & 0xff) << 16) | (quint32(y & 0xff) << 8) | 0x5au;
      std::memcpy(b.data() + offset + stride * y + x * 4, &px, 4);
    }
  return b;
}

DmaBufLayout layoutOf(int fd, int w, int h, int stride, int offset = 0, quint32 format = DmaBufArgb8888,
                      quint64 modifier = 0) {
  DmaBufLayout l;
  l.pixels = QSize(w, h);
  l.format = format;
  l.planes = {{fd, quint32(offset), quint32(stride), modifier}};
  return l;
}
}  // namespace

class TestDmabufReadback : public QObject {
  Q_OBJECT
  int fdsAtStart_ = 0;
 private slots:
  void init() { fdsAtStart_ = openFds(); }
  void cleanup() { QCOMPARE(openFds(), fdsAtStart_); }

  void readsPixelsWithStrideAndOffset_data() {
    QTest::addColumn<int>("w");
    QTest::addColumn<int>("h");
    QTest::addColumn<int>("stride");
    QTest::addColumn<int>("offset");
    QTest::newRow("tight") << 64 << 32 << 256 << 0;
    QTest::newRow("padded-stride") << 50 << 20 << 256 << 0;
    QTest::newRow("offset") << 16 << 16 << 64 << 512;
  }
  void readsPixelsWithStrideAndOffset() {
    QFETCH(int, w);
    QFETCH(int, h);
    QFETCH(int, stride);
    QFETCH(int, offset);
    const QByteArray content = pattern(w, h, stride, offset);
    const int fd = udmabufWith(content.size(), content);
    QVERIFY2(fd >= 0, "udmabuf required (a SKIP would not be evidence)");
    QString why;
    const QImage image = readLinearDmaBuf(layoutOf(fd, w, h, stride, offset), &why);
    QVERIFY2(!image.isNull(), qPrintable(why));
    QCOMPARE(image.size(), QSize(w, h));
    QCOMPARE(image.format(), QImage::Format_ARGB32_Premultiplied);
    for (int y : {0, h / 2, h - 1})
      for (int x : {0, w / 2, w - 1})
        QCOMPARE(image.pixel(x, y), QRgb(0xff000000u | (quint32(x) << 16) | (quint32(y) << 8) | 0x5au));
    close(fd);
  }

  void xrgbIsOpaque() {
    const QByteArray content = pattern(8, 8, 32, 0);
    const int fd = udmabufWith(content.size(), content);
    QVERIFY(fd >= 0);
    const QImage image = readLinearDmaBuf(layoutOf(fd, 8, 8, 32, 0, DmaBufXrgb8888));
    QCOMPARE(image.format(), QImage::Format_RGB32);
    QCOMPARE(qAlpha(image.pixel(3, 3)), 255);
    close(fd);
  }

  // A memfd maps fine but is not a dma-buf: without the sync brackets the
  // read is refused (no unsynchronized readback).
  void nonDmaBufIsRefusedAtSync() {
    const QByteArray content = pattern(8, 8, 32, 0);
    const int fd = filledMemfd(content.size(), content, MFD_CLOEXEC);
    QString why;
    QVERIFY(readLinearDmaBuf(layoutOf(fd, 8, 8, 32), &why).isNull());
    QVERIFY2(why.contains(QLatin1String("SYNC")), qPrintable(why));
    close(fd);
  }

  void unsupportedLayoutsAreRefused_data() {
    QTest::addColumn<int>("defect");
    QTest::newRow("two-planes") << 0;
    QTest::newRow("tiled-modifier") << 1;
    QTest::newRow("nv12") << 2;
    QTest::newRow("stride-too-small") << 3;
    QTest::newRow("span-beyond-buffer") << 4;
    QTest::newRow("zero-size") << 5;
    QTest::newRow("bad-fd") << 6;
  }
  void unsupportedLayoutsAreRefused() {
    QFETCH(int, defect);
    const QByteArray content = pattern(64, 16, 256, 0);  // 4096 bytes: one page
    const int fd = udmabufWith(content.size(), content);
    QVERIFY(fd >= 0);
    DmaBufLayout l = layoutOf(fd, 64, 16, 256);
    if (defect == 0) l.planes.append(l.planes.first());
    if (defect == 1) l.planes[0].modifier = 0x0100000000000001ULL;
    if (defect == 2) l.format = 0x3231564e;
    if (defect == 3) l.planes[0].stride = 128;
    if (defect == 4) l.pixels = QSize(64, 17);
    if (defect == 5) l.pixels = QSize(0, 16);
    if (defect == 6) l.planes[0].fd = -1;
    QString why;
    QVERIFY(readLinearDmaBuf(l, &why).isNull());
    QVERIFY(!why.isEmpty());
    close(fd);
  }
};

QTEST_GUILESS_MAIN(TestDmabufReadback)
#include "tst_gecko_wayland_dmabuf_readback.moc"
