#include "gecko_wayland_acquire_fence.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace dalinira::engine::wayland {

void OwnedFd::reset(int fd) {
  if (fd_ >= 0 && fd_ != fd) ::close(fd_);
  fd_ = fd;
}

namespace {
int retryIoctl(int fd, unsigned long request, void *arg) {
  int rc;
  do rc = ::ioctl(fd, request, arg);
  while (rc < 0 && errno == EINTR);
  return rc;
}

ExportedAcquireFence refuse(AcquireExportStatus status, const QString &why) {
  ExportedAcquireFence out;
  out.status = status;
  out.why = why;
  return out;
}
}  // namespace

ExportedAcquireFence exportAcquireFence(const DmaBufLayout &layout) {
  if (layout.planes.isEmpty()) return refuse(AcquireExportStatus::Failed, QStringLiteral("no planes"));
  OwnedFd merged;
  for (int i = 0; i < layout.planes.size(); ++i) {
    const int planeFd = layout.planes[i].fd;
    if (planeFd < 0 || ::fcntl(planeFd, F_GETFD) < 0)
      return refuse(AcquireExportStatus::Failed, QStringLiteral("plane %1: invalid descriptor").arg(i));
    dma_buf_export_sync_file request{};
    request.flags = DMA_BUF_SYNC_READ;  // the importer reads: wait for writers
    request.fd = -1;
    if (retryIoctl(planeFd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) < 0) {
      const int err = errno;
      // ENOTTY: not a dma-buf (memfd, pipe, ...) or no such ioctl (< 5.20).
      const auto status = err == ENOTTY ? AcquireExportStatus::NotDmaBuf : AcquireExportStatus::Failed;
      return refuse(status, QStringLiteral("plane %1: export sync file: %2").arg(i).arg(QString::fromLocal8Bit(std::strerror(err))));
    }
    OwnedFd planeFence(request.fd);
    if (!planeFence.valid() || inspectAcquireFence(planeFence.get()) == AcquireFenceStatus::Invalid)
      return refuse(AcquireExportStatus::Failed, QStringLiteral("plane %1: the kernel returned no sync file").arg(i));
    if (::fcntl(planeFence.get(), F_SETFD, FD_CLOEXEC) < 0)
      return refuse(AcquireExportStatus::Failed, QStringLiteral("plane %1: CLOEXEC").arg(i));
    if (!merged.valid()) {
      merged = std::move(planeFence);
      continue;
    }
    sync_merge_data merge{};
    std::strncpy(merge.name, "dng-acquire", sizeof merge.name - 1);
    merge.fd2 = planeFence.get();
    if (retryIoctl(merged.get(), SYNC_IOC_MERGE, &merge) < 0)
      return refuse(AcquireExportStatus::Failed, QStringLiteral("plane %1: merge: %2").arg(i).arg(QString::fromLocal8Bit(std::strerror(errno))));
    OwnedFd next(merge.fence);
    if (::fcntl(next.get(), F_SETFD, FD_CLOEXEC) < 0)
      return refuse(AcquireExportStatus::Failed, QStringLiteral("plane %1: CLOEXEC").arg(i));
    merged = std::move(next);
  }
  ExportedAcquireFence out;
  out.status = AcquireExportStatus::Exported;
  out.fence = std::move(merged);
  return out;
}

}  // namespace dalinira::engine::wayland
