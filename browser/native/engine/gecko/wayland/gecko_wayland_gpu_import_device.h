#pragma once
// DmabufCommitImporter::Device over the real GeckoWaylandGpuDevice.
// Mapping (fail closed): a copy fence the device cannot observe (Invalid)
// is reported as Unknown, which the importer treats as a device failure.
#include "gecko_wayland_dmabuf_importer.h"

namespace dalinira::engine::wayland {

class GeckoWaylandGpuDevice;

class GpuImportDevice final : public DmabufCommitImporter::Device {
 public:
  explicit GpuImportDevice(GeckoWaylandGpuDevice *device) : device_(device) {}
  DmabufCommitImporter::CopyStatus copy(const DmaBufLayout &layout, int acquireSyncFile,
                                        std::shared_ptr<GpuSourceLease> lease, quint64 *image,
                                        QString *why) override;
  DmabufCommitImporter::ImageStatus poll(quint64 image) override;
  DmabufCommitImporter::ReleaseStatus release(quint64 image) override;
  std::optional<OwnedDmaBufDescriptors> exportReady(quint64 image) override;

 private:
  GeckoWaylandGpuDevice *device_;
};

}  // namespace dalinira::engine::wayland
