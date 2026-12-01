#include "gecko_wayland_gpu_image_lifecycle.h"

namespace dalinira::engine::wayland {

GpuImageLifecycle::GpuImageLifecycle(FenceProbe probe, DestroyNative destroy, CloseFd close)
    : probe_(std::move(probe)), destroyNative_(std::move(destroy)), closeFd_(std::move(close)) {}

GpuImageLifecycle::~GpuImageLifecycle() = default;

bool GpuImageLifecycle::add(quint64 id, quint64 bytes, int copyFence, std::shared_ptr<GpuSourceLease> lease) {
  if (tearingDown_ || id == 0 || entries_.contains(id) || !lease) {
    if (copyFence >= 0) closeFd_(copyFence);
    return false;
  }
  Entry e;
  e.bytes = bytes;
  e.fence = copyFence;
  e.lease = std::move(lease);
  entries_.insert(id, std::move(e));
  allocated_ += bytes;
  return true;
}

AcquireFenceStatus GpuImageLifecycle::observe(Entry &e) {
  if (e.completed) return e.failed ? AcquireFenceStatus::Failed : AcquireFenceStatus::Signaled;
  if (e.unknown) return AcquireFenceStatus::Invalid;
  const AcquireFenceStatus status = probe_(e.fence);
  if (status == AcquireFenceStatus::Signaled || status == AcquireFenceStatus::Failed) {
    // The GPU finished reading the source (with or without error).
    e.completed = true;
    e.failed = status == AcquireFenceStatus::Failed;
    e.ready = !e.failed;
    e.lease.reset();
  } else if (status == AcquireFenceStatus::Invalid) {
    // Completion can no longer be observed: never destroy, never drop the lease.
    e.unknown = true;
  }
  return status;
}

bool GpuImageLifecycle::destroy(quint64 id) {
  auto it = entries_.find(id);
  if (it == entries_.end() || !it->completed) return false;
  if (!destroyNative_(id)) return false;
  if (it->fence >= 0) closeFd_(it->fence);
  allocated_ -= it->bytes;
  entries_.erase(it);
  return true;
}

GpuImageLifecycle::Result GpuImageLifecycle::poll(quint64 id) {
  if (tearingDown_) return Result::Busy;
  auto it = entries_.find(id);
  if (it == entries_.end()) return Result::Unknown;
  switch (observe(*it)) {
    case AcquireFenceStatus::Signaled: return Result::Ready;
    case AcquireFenceStatus::Pending: return Result::Pending;
    default: return Result::Failed;
  }
}

GpuImageLifecycle::Result GpuImageLifecycle::release(quint64 id) {
  if (tearingDown_) return Result::Busy;
  auto it = entries_.find(id);
  if (it == entries_.end()) return Result::Unknown;
  observe(*it);
  if (it->unknown) return Result::Failed;  // retained: completion unobservable
  if (!it->completed) {
    it->releaseRequested = true;            // completed by drain()
    return Result::Pending;
  }
  return destroy(id) ? Result::Released : Result::Pending;
}

void GpuImageLifecycle::drain() {
  if (tearingDown_) return;
  const auto ids = entries_.keys();
  for (quint64 id : ids) {
    auto it = entries_.find(id);
    if (it == entries_.end() || !it->releaseRequested) continue;
    observe(*it);
    if (it->completed) destroy(id);
  }
}

bool GpuImageLifecycle::retireAll(const std::function<bool()> &waitGpuIdle) {
  if (tearingDown_) return false;
  tearingDown_ = true;
  bool all = true, running = false;
  const auto ids = entries_.keys();  // callbacks cannot change entries_ (Busy)
  for (quint64 id : ids) {
    auto it = entries_.find(id);
    if (it == entries_.end()) continue;
    const AcquireFenceStatus status = observe(*it);
    if (it->unknown) { all = false; continue; }  // GPU may still read: keep all
    if (it->completed) continue;
    running = true;
    // Still running: the producer must disconnect before the source may go.
    it = entries_.find(id);
    if (!retireGpuSourceLease(status, it->lease)) { all = false; continue; }
  }
  if (!all) return false;  // nothing destroyed; caller retains the device
  // Native objects of a copy still running are destroyed only after the GPU
  // finished all submitted work (the device's glFinish on its context).
  if (running && (!waitGpuIdle || !waitGpuIdle())) return false;
  for (quint64 id : ids) {
    auto it = entries_.find(id);
    if (it == entries_.end()) continue;
    it->completed = true;
    if (!destroy(id)) all = false;
  }
  return all;
}

bool GpuImageLifecycle::isReady(quint64 id) const {
  auto it = entries_.constFind(id);
  return it != entries_.cend() && it->ready;
}

bool GpuImageLifecycle::completionUnknown(quint64 id) const {
  auto it = entries_.constFind(id);
  return it != entries_.cend() && it->unknown;
}

}  // namespace dalinira::engine::wayland
