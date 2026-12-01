#include "gecko_wayland_gpu_import_device.h"
#include "gecko_wayland_gpu_device.h"

namespace dalinira::engine::wayland {
using Importer = DmabufCommitImporter;

Importer::CopyStatus GpuImportDevice::copy(const DmaBufLayout &layout, int acquireSyncFile,
                                           std::shared_ptr<GpuSourceLease> lease, quint64 *image, QString *why) {
  if (!device_) {
    if (why) *why = QStringLiteral("no GPU device");
    return Importer::CopyStatus::Rejected;
  }
  const auto r = device_->copy(layout, acquireSyncFile, std::move(lease), why);
  switch (r.status) {
    case GeckoWaylandGpuDevice::CopyStatus::Submitted:
      if (image) *image = r.image;
      return Importer::CopyStatus::Submitted;
    case GeckoWaylandGpuDevice::CopyStatus::AcquirePending:
      return Importer::CopyStatus::AcquirePending;
    case GeckoWaylandGpuDevice::CopyStatus::Rejected:
      break;
  }
  return Importer::CopyStatus::Rejected;
}

Importer::ImageStatus GpuImportDevice::poll(quint64 image) {
  if (!device_) return Importer::ImageStatus::Unknown;
  switch (device_->poll(image)) {
    case AcquireFenceStatus::Signaled: return Importer::ImageStatus::Ready;
    case AcquireFenceStatus::Pending: return Importer::ImageStatus::Pending;
    case AcquireFenceStatus::Failed: return Importer::ImageStatus::Failed;
    case AcquireFenceStatus::Invalid: break;
  }
  return Importer::ImageStatus::Unknown;
}

Importer::ReleaseStatus GpuImportDevice::release(quint64 image) {
  if (!device_) return Importer::ReleaseStatus::Unknown;
  switch (device_->releaseImage(image)) {
    case GeckoWaylandGpuDevice::ReleaseStatus::Released: return Importer::ReleaseStatus::Released;
    case GeckoWaylandGpuDevice::ReleaseStatus::Pending: return Importer::ReleaseStatus::Pending;
    case GeckoWaylandGpuDevice::ReleaseStatus::Failed: return Importer::ReleaseStatus::Failed;
    case GeckoWaylandGpuDevice::ReleaseStatus::Unknown: break;
  }
  return Importer::ReleaseStatus::Unknown;
}

std::optional<OwnedDmaBufDescriptors> GpuImportDevice::exportReady(quint64 image) {
  if (!device_) return {};
  return device_->exportReadyImage(image);
}

}  // namespace dalinira::engine::wayland
