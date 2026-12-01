#include "gecko_wayland_dmabuf_importer.h"

namespace dalinira::engine::wayland {

DmabufCommitImporter::DmabufCommitImporter(Device *device, FenceExporter exporter, int maxCopiesInFlight)
    : device_(device),
      exporter_(exporter ? std::move(exporter) : FenceExporter(&exportAcquireFence)),
      maxCopies_(qMax(1, maxCopiesInFlight)) {}

DmabufCommitImporter::~DmabufCommitImporter() { drain(); }

bool DmabufCommitImporter::submit(quint64 serial, const DmaBufLayout &layout, std::shared_ptr<GpuSourceLease> lease,
                                  QString *why) {
  const auto refuse = [why](int &counter, const QString &text) {
    ++counter;
    if (why) *why = text;
    return false;
  };
  if (lost_ || !device_) return refuse(counters_.refusedLost, QStringLiteral("GPU import unavailable"));
  if (!lease) return refuse(counters_.copyRejected, QStringLiteral("no source lease"));
  if (serial <= lastSerial_) return refuse(counters_.copyRejected, QStringLiteral("commit serial not increasing"));
  ExportedAcquireFence fence = exporter_(layout);
  if (fence.status != AcquireExportStatus::Exported || !fence.fence.valid())
    return refuse(counters_.refusedNoFence, QStringLiteral("no acquire fence: %1").arg(fence.why));
  if (copies_.size() >= maxCopies_)
    return refuse(counters_.refusedBusy, QStringLiteral("too many GPU copies in flight"));
  lastSerial_ = serial;
  // Not yet read by anything: the newer commit replaces it.
  if (waiting_) ++counters_.superseded;
  waiting_ = Waiting{serial, layout, std::move(fence.fence), std::move(lease)};
  tryCopyWaiting();
  return true;
}

void DmabufCommitImporter::tryCopyWaiting() {
  if (!waiting_ || lost_) return;
  if (copies_.size() >= maxCopies_) return;  // waits for a slot
  quint64 image = 0;
  QString why;
  const CopyStatus status = device_->copy(waiting_->layout, waiting_->fence.get(), waiting_->lease, &image, &why);
  switch (status) {
    case CopyStatus::AcquirePending:
      return;  // the client's GPU is still writing; retried on poll()
    case CopyStatus::Rejected:
      ++counters_.copyRejected;
      if (counters_.firstCopyRejection.isEmpty())
        counters_.firstCopyRejection = why.left(160);
      waiting_.reset();  // nothing was submitted: the lease goes now
      return;
    case CopyStatus::Submitted:
      // The device owns the lease until its copy completes.
      copies_.append({waiting_->serial, image});
      waiting_.reset();
      return;
  }
}

bool DmabufCommitImporter::poll() {
  if (lost_) {
    retryReleases();
    return false;
  }
  bool changed = false;
  // Newest ready copy wins; everything older is released.
  int newestReady = -1;
  for (int i = 0; i < copies_.size(); ++i) {
    const ImageStatus s = device_->poll(copies_[i].image);
    if (s == ImageStatus::Ready) newestReady = i;
    if (s == ImageStatus::Failed || s == ImageStatus::Unknown) {
      ++counters_.copyFailed;
      deviceLost(QStringLiteral("GPU copy failed"));
      return true;
    }
  }
  if (newestReady >= 0) {
    // Update the state first, release afterwards: a failed release ends in
    // deviceLost(), which must find a consistent state.
    QVector<quint64> toRelease;
    const Copy ready = copies_[newestReady];
    if (current_ && current_->serial > ready.serial) {
      ++counters_.presentedOutOfOrderPrevented;  // cannot happen with ordered serials; kept fail closed
      toRelease.append(ready.image);
    } else {
      if (current_) toRelease.append(current_->image);
      current_ = Current{ready.serial, ready.image};
      changed = true;
    }
    // Older copies can never become current any more.
    for (int i = 0; i < newestReady; ++i) toRelease.append(copies_[i].image);
    copies_.remove(0, newestReady + 1);
    for (quint64 image : std::as_const(toRelease)) releaseImage(image);
    if (lost_) return true;
  }
  // Pending releases complete once their copy has finished.
  retryReleases();
  tryCopyWaiting();  // once per poll, after copies may have freed a slot
  return changed;
}

void DmabufCommitImporter::releaseImage(quint64 image) {
  if (!device_) return;
  noteRelease(image, device_->release(image), false);
}

void DmabufCommitImporter::noteRelease(quint64 image, ReleaseStatus status, bool tracked) {
  if (status == ReleaseStatus::Pending) {
    if (!tracked) releasing_.append(image);
    return;
  }
  if (tracked) releasing_.removeAll(image);
  if (status == ReleaseStatus::Failed) {
    // The device keeps the image forever (its copy cannot be observed):
    // stop importing rather than accumulate retained GPU memory.
    ++counters_.releaseFailed;
    deviceLost(QStringLiteral("GPU image release failed"));
  }
}

void DmabufCommitImporter::retryReleases() {
  const QVector<quint64> pending = releasing_;
  for (quint64 image : pending) noteRelease(image, device_->release(image), true);
}

std::optional<DmabufCommitImporter::Current> DmabufCommitImporter::current() const { return current_; }

std::optional<OwnedDmaBufDescriptors> DmabufCommitImporter::exportCurrent() {
  if (!current_ || lost_ || !device_) return {};
  return device_->exportReady(current_->image);
}

void DmabufCommitImporter::releaseAll() {
  // Take the state out first: a failed release re-enters deviceLost().
  waiting_.reset();
  QVector<quint64> images;
  for (const Copy &c : std::as_const(copies_)) images.append(c.image);
  copies_.clear();
  if (current_) images.append(current_->image);
  current_.reset();
  for (quint64 image : std::as_const(images)) releaseImage(image);
}

void DmabufCommitImporter::deviceLost(const QString &) {
  if (lost_) return;
  lost_ = true;
  releaseAll();
}

bool DmabufCommitImporter::drain() {
  if (!device_) return true;
  releaseAll();
  retryReleases();
  return releasing_.isEmpty();
}

int DmabufCommitImporter::copiesInFlight() const { return copies_.size(); }

int DmabufCommitImporter::imagesHeld() const {
  return copies_.size() + (current_ ? 1 : 0) + releasing_.size();
}

}  // namespace dalinira::engine::wayland
