#pragma once
// GPU image bookkeeping without EGL/GL, so every lifecycle rule has an
// engine-free test. GeckoWaylandGpuDevice owns the native objects; this class
// decides when they may be destroyed and when a source lease may be dropped.
//
// Rules:
// - A source lease is dropped only after the GPU copy completed (fence
//   signaled or signaled-with-error) or the producer acknowledged revocation.
// - Native resources are destroyed only after the GPU copy completed. A copy
//   whose completion is unknown (invalid fence) is never destroyed; teardown
//   then reports failure and the device retains everything.
// - release() reports the truth (Released/Pending/Failed/Unknown); a pending
//   release completes automatically in drain() once the fence signals.
// - During teardown every public call returns Busy and changes nothing, so a
//   lease callback re-entering the device cannot mutate the iterated state.
#include "gecko_wayland_dmabuf.h"
#include "gecko_wayland_gpu_device.h"
#include <QMap>
#include <functional>
#include <memory>

namespace dalinira::engine::wayland {

class GpuImageLifecycle {
 public:
  using FenceProbe = std::function<AcquireFenceStatus(int fd)>;
  // Destroys the device-side native objects of an image; false when not
  // possible now (e.g. no current context): the entry is kept.
  using DestroyNative = std::function<bool(quint64 id)>;
  using CloseFd = std::function<void(int fd)>;
  enum class Result { Ready, Released, Pending, Failed, Unknown, Busy };

  GpuImageLifecycle(FenceProbe, DestroyNative, CloseFd);
  ~GpuImageLifecycle();
  GpuImageLifecycle(const GpuImageLifecycle &) = delete;
  GpuImageLifecycle &operator=(const GpuImageLifecycle &) = delete;

  // Takes ownership of copyFence (closed when the entry goes away).
  bool add(quint64 id, quint64 bytes, int copyFence, std::shared_ptr<GpuSourceLease> lease);
  Result poll(quint64 id);
  Result release(quint64 id);
  // Completes requested releases whose copies have finished.
  void drain();
  // Teardown: true when every entry was retired and destroyed. A copy still
  // running needs its producer's revocation AND waitGpuIdle() (all submitted
  // GPU work finished) before its native objects go. false keeps every
  // remaining entry (and its lease) untouched for process lifetime.
  bool retireAll(const std::function<bool()> &waitGpuIdle);

  bool contains(quint64 id) const { return entries_.contains(id); }
  bool isReady(quint64 id) const;
  bool completionUnknown(quint64 id) const;
  quint64 allocatedBytes() const { return allocated_; }
  int size() const { return int(entries_.size()); }
  bool tearingDown() const { return tearingDown_; }

 private:
  struct Entry {
    quint64 bytes = 0;
    int fence = -1;
    std::shared_ptr<GpuSourceLease> lease;
    bool ready = false, completed = false, failed = false, unknown = false, releaseRequested = false;
  };
  AcquireFenceStatus observe(Entry &);
  bool destroy(quint64 id);
  FenceProbe probe_;
  DestroyNative destroyNative_;
  CloseFd closeFd_;
  QMap<quint64, Entry> entries_;
  quint64 allocated_ = 0;
  bool tearingDown_ = false;
};

}  // namespace dalinira::engine::wayland
