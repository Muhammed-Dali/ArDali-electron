#pragma once
#include <QtGlobal>
#include <memory>
#include <optional>
#include <wayland-server-core.h>

namespace dalinira::engine::wayland {
// Native transport facts only; NOT a document/render certificate. A trusted
// producer seal is still required before these can authorize any ledger input.
struct AppliedCommit {
  quint64 client = 0, surface = 0, buffer = 0, commit = 0, copy = 0;
  quint32 surfaceObject = 0, bufferObject = 0; // diagnostics, never authority
  // dng_frame_seal_v1 from the admitted host's renderer for exactly this
  // applied buffer; 0x0 when unsealed or the content size is unknown.
  quint32 sealWidth = 0, sealHeight = 0;
  quint64 sealFrame = 0;
};
class AppliedCommitIndex {
 public:
  AppliedCommitIndex();
  ~AppliedCommitIndex();
  AppliedCommitIndex(const AppliedCommitIndex &) = delete;
  AppliedCommitIndex &operator=(const AppliedCommitIndex &) = delete;
  void watchSurface(wl_resource *, quint64 admittedClientInstance);
  void request(const wl_protocol_logger_message *);
  // Call only AFTER an accepted SHM copy and geometry snapshot, using the
  // buffer from Qt's APPLIED QWaylandView state, not the latest attach request.
  // A sealed commit needs a fresh USE of its wl_buffer: attached while the
  // compositor does not hold it (never attached, or released since its last
  // use), on its single owner surface. Reuse before release, a second surface,
  // unknown sub-surface sync, or new damage without a new attach make that use
  // ambiguous: no positive evidence. A commit without attach and without
  // damage keeps the applied record (the pixels did not change).
  // An unchanged previous owned snapshot may be reused only if no SHM bytes
  // were reread and no geometry/mapping changed. Its copy key must match.
  std::optional<AppliedCommit> copiedApplied(wl_resource *surface, wl_resource *appliedBuffer,
                                            std::optional<AppliedCommit> unchanged = {});
  // wl_subsurface synchronization (QtWaylandCompositor 6.12 applies every
  // commit immediately; the protocol caches the commit of a sub-surface in
  // effectively synchronized mode until its parent's state is applied).
  // syncMode: 1 synchronized, 0 desynchronized, -1 unknown (the wl_subsurface
  // could not be identified: its commits never yield positive evidence).
  void setSubsurface(wl_resource *child, wl_resource *parent, int syncMode);
  void setSync(wl_resource *child, bool synchronized);
  void clearSubsurface(wl_resource *child);
  // The latest commit of `surface` is cached and NOT applied yet.
  bool commitCached(wl_resource *surface) const;
  // Consumes the "applied from cache by a parent commit" mark.
  bool takeAppliedFromCache(wl_resource *surface);
  int cachedCommits() const;
  // A seal for the next commit of `surface` that applies `buffer`.
  void seal(wl_resource *surface, wl_resource *buffer, quint32 width, quint32 height, quint64 document,
            quint64 frame);
  // Protocol v2: a seal for whatever buffer the very next commit of `surface`
  // attaches (EGL renderers never see their wl_buffer). Bound at that commit;
  // a commit without a new attach discards it. Once bound it is a seal() seal.
  void sealNextCommit(wl_resource *surface, quint32 width, quint32 height, quint64 document, quint64 frame);
  // The seal of the buffer the surface currently shows (kept across commits
  // that attach nothing; dropped when another buffer is applied).
  bool currentSeal(wl_resource *surface, quint32 *width, quint32 *height, quint64 *document,
                   quint64 *frame) const;
  int sealsAccepted() const;
  int sealsDiscarded() const;
  // The compositor sent wl_buffer.release for `buffer` (protocol logger event).
  void bufferReleased(wl_resource *buffer);
  // Whether the surface's latest applied state attached a buffer / carried damage.
  bool lastApplyAttached(wl_resource *surface) const;
  bool lastApplyDamaged(wl_resource *surface) const;
  int releases() const;
  int surfaces() const;
  int buffers() const;
 private:
  struct Impl;
  std::unique_ptr<Impl> d;
};
}
