#pragma once

// Native import admission and FD ownership only. This is NOT an EGL importer,
// a renderer certificate, a presentation receipt or hardware-acceleration
// evidence. Keep the dmabuf global disabled until the missing adapters exist.
#include <QSize>
#include <QString>
#include <QVector>
#include <QtGlobal>
#include <optional>

namespace dalinira::engine::wayland {
constexpr quint32 DmaBufArgb8888 = 0x34325241; // DRM_FORMAT_ARGB8888
constexpr quint32 DmaBufXrgb8888 = 0x34325258; // DRM_FORMAT_XRGB8888
constexpr quint64 DmaBufMaxSpanBytes = 512ULL * 1024 * 1024;
struct DmaBufPlane {
  int fd = -1; // borrowed; never closed by validation
  quint32 offset = 0, stride = 0;
  quint64 modifier = 0;
};
struct DmaBufLayout {
  QSize pixels;
  quint32 format = 0;
  QVector<DmaBufPlane> planes;
};
struct DmaBufFormat {
  quint32 format = 0;
  quint64 modifier = 0;
  bool externalOnly = false;
};
// The descriptor capability does not establish format support. The caller
// must supply the exact native importer negotiation, never client hints.
// Initial packed RGB path only: reject unknown/multiplanar layouts rather
// than guessing plane extents. byteLimit includes the plane offset and cannot
// enlarge the absolute per-plane span limit.
std::optional<quint64> validateDmaBufLayout(const DmaBufLayout &,
    const QVector<DmaBufFormat> &negotiated, quint64 byteLimit, QString *why = nullptr);

class OwnedDmaBufDescriptors {
 public:
  OwnedDmaBufDescriptors() = default;
  ~OwnedDmaBufDescriptors();
  OwnedDmaBufDescriptors(const OwnedDmaBufDescriptors &) = delete;
  OwnedDmaBufDescriptors &operator=(const OwnedDmaBufDescriptors &) = delete;
  OwnedDmaBufDescriptors(OwnedDmaBufDescriptors &&) noexcept;
  OwnedDmaBufDescriptors &operator=(OwnedDmaBufDescriptors &&) noexcept;
  // Duplicates each FD with CLOEXEC, preserving caller ownership. This does
  // not certify that an FD is a dma-buf; only a real importer can do that.
  static std::optional<OwnedDmaBufDescriptors> duplicate(const DmaBufLayout &,
      const QVector<DmaBufFormat> &, quint64 byteLimit, QString *why = nullptr);
  const DmaBufLayout &layout() const { return layout_; }
  quint64 spanBytes() const { return bytes_; }
 private:
  void clear();
  DmaBufLayout layout_;
  quint64 bytes_ = 0;
};

enum class AcquireFenceStatus { Invalid, Pending, Signaled, Failed };
// A regular FD/pipe/eventfd is never a fence. No GPU or EGL initialization,
// no blocking wait, no ownership transfer; tests can safely reject impostors.
AcquireFenceStatus inspectAcquireFence(int fd);
}
