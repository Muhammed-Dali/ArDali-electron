#include "gecko_wayland_dmabuf_readback.h"

#include <cerrno>
#include <cstring>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::engine::wayland {
namespace {
bool syncRead(int fd, bool start) {
  dma_buf_sync sync{};
  sync.flags = DMA_BUF_SYNC_READ | (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END);
  int rc;
  do rc = ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
  while (rc < 0 && (errno == EINTR || errno == EAGAIN));
  return rc == 0;
}
}  // namespace

QImage readLinearDmaBuf(const DmaBufLayout &l, QString *why) {
  const auto refuse = [why](const QString &text) {
    if (why) *why = text;
    return QImage();
  };
  if (l.planes.size() != 1) return refuse(QStringLiteral("readback: one plane required"));
  const DmaBufPlane &p = l.planes.first();
  if (p.modifier != 0) return refuse(QStringLiteral("readback: linear modifier required"));
  QImage::Format format = QImage::Format_Invalid;
  if (l.format == DmaBufArgb8888) format = QImage::Format_ARGB32_Premultiplied;
  if (l.format == DmaBufXrgb8888) format = QImage::Format_RGB32;
  if (format == QImage::Format_Invalid) return refuse(QStringLiteral("readback: unsupported format"));
  const qint64 w = l.pixels.width(), h = l.pixels.height();
  if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || w * h > qint64(8192) * 8192)
    return refuse(QStringLiteral("readback: invalid size"));
  if (qint64(p.stride) < w * 4) return refuse(QStringLiteral("readback: stride below width x 4"));
  const qint64 span = qint64(p.offset) + qint64(p.stride) * (h - 1) + w * 4;
  if (p.fd < 0) return refuse(QStringLiteral("readback: invalid descriptor"));
  // dma-buf files report their size through lseek(SEEK_END).
  const off_t size = ::lseek(p.fd, 0, SEEK_END);
  ::lseek(p.fd, 0, SEEK_SET);
  if (size < 0 || span > qint64(size)) return refuse(QStringLiteral("readback: plane span exceeds the buffer"));
  void *map = ::mmap(nullptr, size_t(span), PROT_READ, MAP_SHARED, p.fd, 0);
  if (map == MAP_FAILED)
    return refuse(QStringLiteral("readback: mmap: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
  QImage image(int(w), int(h), format);
  bool ok = !image.isNull() && syncRead(p.fd, true);
  if (ok) {
    const auto *src = static_cast<const uchar *>(map) + p.offset;
    for (int y = 0; y < int(h); ++y) std::memcpy(image.scanLine(y), src + qint64(p.stride) * y, size_t(w * 4));
    ok = syncRead(p.fd, false);
  }
  ::munmap(map, size_t(span));
  if (!ok) return refuse(QStringLiteral("readback: DMA_BUF_IOCTL_SYNC failed"));
  return image;
}

}  // namespace dalinira::engine::wayland
