#pragma once
// The acquire fence of a committed dma-buf wl_buffer under implicit sync.
//
// The private compositor offers no explicit-sync protocol, so a client's
// pending GPU writes live in each dma-buf's reservation object. Before the
// native importer may read the buffer, the compositor takes a sync_file of
// those writes (DMA_BUF_IOCTL_EXPORT_SYNC_FILE with DMA_BUF_SYNC_READ: wait
// for writers only) from every plane and merges them (SYNC_IOC_MERGE).
//
// Fail closed: anything that is not a dma-buf, or a kernel without the
// ioctl, yields no fence, and the caller must refuse the commit rather than
// read the buffer unsynchronized. A fence is not presentation or hardware
// evidence, and an exported fence that is already signalled says nothing
// about the GPU.
#include "gecko_wayland_dmabuf.h"

namespace dalinira::engine::wayland {

class OwnedFd {
 public:
  OwnedFd() = default;
  explicit OwnedFd(int fd) : fd_(fd) {}
  ~OwnedFd() { reset(); }
  OwnedFd(const OwnedFd &) = delete;
  OwnedFd &operator=(const OwnedFd &) = delete;
  OwnedFd(OwnedFd &&o) noexcept : fd_(o.release()) {}
  OwnedFd &operator=(OwnedFd &&o) noexcept {
    if (this != &o) reset(o.release());
    return *this;
  }
  int get() const { return fd_; }
  bool valid() const { return fd_ >= 0; }
  int release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
  }
  void reset(int fd = -1);

 private:
  int fd_ = -1;
};

enum class AcquireExportStatus {
  Exported,   // fence: the merged sync_file (CLOEXEC), caller-owned
  NotDmaBuf,  // a plane is not a dma-buf, or the kernel lacks the ioctl
  Failed,     // invalid descriptor or any other kernel error
};
struct ExportedAcquireFence {
  AcquireExportStatus status = AcquireExportStatus::Failed;
  OwnedFd fence;
  QString why;
};

// Plane descriptors are borrowed; none is closed or changed.
ExportedAcquireFence exportAcquireFence(const DmaBufLayout &layout);

}  // namespace dalinira::engine::wayland
