#include "gecko_wayland_applied_commit.h"
#include <cstring>
#include <limits>
#include <map>

namespace dalinira::engine::wayland {
struct AppliedCommitIndex::Impl {
  struct Surface {
    wl_listener destroyed;
    Impl *owner;
    wl_resource *resource;
    wl_client *client;
    quint64 clientCookie, cookie, serial = 0;
    wl_resource *pending = nullptr, *current = nullptr;
    bool attached = false;
    bool damaged = false;                          // damage/damage_buffer since the last commit
    bool lastApplyAttached = false, lastApplyDamaged = false;  // of the latest applied state
    std::optional<AppliedCommit> record;
    // Sub-surface role: -2 none, 1 synchronized, 0 desynchronized, -1 unknown.
    int syncMode = -2;
    wl_resource *parent = nullptr;
    bool cached = false, cachedAttached = false, appliedFromCache = false;
    wl_resource *cachedBuffer = nullptr;
    struct Seal { wl_resource *buffer = nullptr; quint32 width = 0, height = 0; quint64 document = 0, frame = 0; };
    std::optional<Seal> pendingSeal, cachedSeal, applyingSeal, currentSeal;
    quint64 lastSealFrame = 0;
    ~Surface() { wl_list_remove(&destroyed.link); }
  };
  struct Buffer {
    wl_listener destroyed;
    Impl *owner;
    wl_resource *resource;
    quint64 clientCookie, cookie;
    quint64 copySerial = 0;
    // One use = attach + commit until the compositor's wl_buffer.release.
    // `ambiguous` belongs to the current use (reuse while held, unknown sync,
    // content damaged under it); a release ends the use and a later attach
    // starts a fresh one. `shared` (attached to a second surface) is permanent.
    bool committed = false, copied = false, ambiguous = false;
    bool held = false, shared = false;
    wl_resource *ownerSurface = nullptr;  // the first surface that attached it
    ~Buffer() { wl_list_remove(&destroyed.link); }
  };
  std::map<wl_resource *, std::unique_ptr<Surface>> surfaceMap;
  std::map<wl_resource *, std::unique_ptr<Buffer>> bufferMap;
  quint64 cookie = 0;
  ~Impl() { surfaceMap.clear(); bufferMap.clear(); }
  quint64 next() { return cookie == std::numeric_limits<quint64>::max() ? 0 : ++cookie; }
  static void surfaceGone(wl_listener *listener, void *) {
    auto *s = reinterpret_cast<Surface *>(listener);
    for (auto &entry : s->owner->surfaceMap)
      if (entry.second->parent == s->resource) entry.second->parent = nullptr;
    s->owner->surfaceMap.erase(s->resource);
  }
  // 1 synchronized, 0 not, -1 unknown. A sub-surface is synchronized if it,
  // or any sub-surface ancestor, is in synchronized mode (wl_subsurface).
  int effectiveSync(const Surface &start) const {
    const Surface *s = &start;
    for (int depth = 0; s && depth < 64; ++depth) {
      if (s->syncMode == -2) return 0;
      if (s->syncMode == -1) return -1;
      if (s->syncMode == 1) return 1;
      auto p = surfaceMap.find(s->parent);
      s = p == surfaceMap.end() ? nullptr : p->second.get();
    }
    return s ? -1 : 0; // over-deep: fail closed
  }
  void apply(Surface &s) {
    const auto previousRecord = s.record;
    s.record.reset();
    s.lastApplyAttached = s.attached;
    s.lastApplyDamaged = s.damaged;
    if (s.serial == std::numeric_limits<quint64>::max()) { s.current = nullptr; return; }
    ++s.serial;
    if (s.attached) {
      if (s.current != s.pending || !s.pending) s.currentSeal.reset();
      s.current = s.pending;
    }
    auto found = bufferMap.find(s.current);
    if (found != bufferMap.end()) {
      auto &b = *found->second;
      if (s.attached) {
        // A new use of this buffer. Pixels the compositor may still read
        // (attached again before its release) or that another surface shows
        // can never acquire a different certificate by relabeling.
        if (b.ownerSurface && b.ownerSurface != s.resource) b.shared = true;
        if (!b.ownerSurface) b.ownerSurface = s.resource;
        if (b.held) {
          b.ambiguous = true;                     // reuse before release: this use only
        } else {
          b.ambiguous = false;                    // released before: a fresh use
          b.copied = false;
          b.copySerial = 0;
        }
        b.held = true;
        b.committed = true;
        if (!b.ambiguous && !b.shared)
          s.record = AppliedCommit{s.clientCookie, s.cookie, b.cookie, s.serial, 0,
              wl_resource_get_id(s.resource), wl_resource_get_id(b.resource)};
      } else if (s.damaged) {
        // Same buffer, new damage: its content may have changed under the
        // certificate. Nothing of this use certifies any more.
        b.ambiguous = true;
        s.currentSeal.reset();
      } else if (!b.ambiguous && !b.shared) {
        // Commit without attach and without damage (frame callback, regions,
        // scale): the pixels did not change; the applied record stays.
        s.record = previousRecord;
      }
    }
    s.damaged = false;
    const auto seal = s.applyingSeal;
    s.applyingSeal.reset();
    if (seal) {
      // Only for the buffer this commit applies, only once, frames increasing.
      if (s.record && s.attached && seal->buffer == s.current && seal->frame > s.lastSealFrame) {
        s.record->sealWidth = seal->width;
        s.record->sealHeight = seal->height;
        s.record->sealFrame = seal->frame;
        s.lastSealFrame = seal->frame;
        s.currentSeal = seal;
        ++sealsAccepted;
      } else {
        ++sealsDiscarded;
      }
    }
    s.pending = nullptr; s.attached = false;
  }
  // The state of `parent` was applied: apply the cached state of every
  // synchronized child, recursively (the child's own children follow it).
  void cascade(const Surface &parent, int depth = 0) {
    if (depth >= 64) return;
    for (auto &entry : surfaceMap) {
      Surface &c = *entry.second;
      if (c.parent != parent.resource || c.syncMode == -2 || effectiveSync(c) != 1) continue;
      if (c.cached) {
        c.attached = c.cachedAttached;
        c.pending = c.cachedBuffer;
        c.applyingSeal = c.cachedSeal;
        c.cachedSeal.reset();
        c.cached = c.cachedAttached = false;
        c.cachedBuffer = nullptr;
        apply(c);
        c.appliedFromCache = true;
      }
      cascade(c, depth + 1);
    }
  }
  int cachedCommits = 0, sealsAccepted = 0, sealsDiscarded = 0, releases = 0;
  static void bufferGone(wl_listener *listener, void *) {
    auto *b = reinterpret_cast<Buffer *>(listener);
    for (auto &entry : b->owner->surfaceMap) {
      auto &s = *entry.second;
      if (s.pending == b->resource) s.pending = nullptr;
      if (s.current == b->resource) { s.current = nullptr; s.record.reset(); }
      if (s.cachedBuffer == b->resource) s.cachedBuffer = nullptr;
      for (auto *seal : {&s.pendingSeal, &s.cachedSeal, &s.applyingSeal, &s.currentSeal})
        if (*seal && (*seal)->buffer == b->resource) seal->reset();
    }
    b->owner->bufferMap.erase(b->resource);
  }
  Buffer *buffer(wl_resource *resource, const Surface &surface) {
    if (!resource || std::strcmp(wl_resource_get_class(resource), "wl_buffer") ||
        wl_resource_get_client(resource) != surface.client) return nullptr;
    auto found = bufferMap.find(resource);
    if (found != bufferMap.end()) return found->second.get();
    if (bufferMap.size() >= 2048) return nullptr;
    int perClient = 0;
    for (const auto &entry : bufferMap) if (entry.second->clientCookie == surface.clientCookie) ++perClient;
    const auto id = next();
    if (perClient >= 128 || !id) return nullptr;
    auto b = std::make_unique<Buffer>();
    b->owner = this; b->resource = resource; b->clientCookie = surface.clientCookie; b->cookie = id;
    b->destroyed.notify = bufferGone; wl_resource_add_destroy_listener(resource, &b->destroyed);
    auto *result = b.get(); bufferMap.emplace(resource, std::move(b)); return result;
  }
};
AppliedCommitIndex::AppliedCommitIndex() : d(new Impl) {}
AppliedCommitIndex::~AppliedCommitIndex() = default;
void AppliedCommitIndex::watchSurface(wl_resource *resource, quint64 client) {
  if (!resource || !client || d->surfaceMap.count(resource) || d->surfaceMap.size() >= 1024) return;
  const auto id = d->next(); if (!id) return;
  auto s = std::make_unique<Impl::Surface>();
  s->owner = d.get(); s->resource = resource; s->client = wl_resource_get_client(resource);
  s->clientCookie = client; s->cookie = id;
  s->destroyed.notify = Impl::surfaceGone; wl_resource_add_destroy_listener(resource, &s->destroyed);
  d->surfaceMap.emplace(resource, std::move(s));
}
void AppliedCommitIndex::request(const wl_protocol_logger_message *message) {
  if (!message || !message->message) return;
  auto it = d->surfaceMap.find(message->resource); if (it == d->surfaceMap.end()) return;
  auto &s = *it->second;
  if (!std::strcmp(message->message->name, "attach")) {
    s.attached = true;
    auto *resource = reinterpret_cast<wl_resource *>(message->arguments[0].o);
    s.pending = d->buffer(resource, s) ? resource : nullptr;
  } else if (!std::strcmp(message->message->name, "damage") ||
             !std::strcmp(message->message->name, "damage_buffer")) {
    s.damaged = true;
  } else if (!std::strcmp(message->message->name, "commit")) {
    const int sync = d->effectiveSync(s);
    auto seal = s.pendingSeal;
    s.pendingSeal.reset();
    // A v2 seal_next_commit seal has no buffer yet: this commit binds it to the
    // buffer it attaches, or discards it (no new attach, null attach). From
    // here on it is an ordinary seal of that buffer (all apply() checks).
    if (seal && !seal->buffer) {
      if (s.attached && s.pending) {
        seal->buffer = s.pending;
      } else {
        ++d->sealsDiscarded;
        seal.reset();
      }
    }
    if (sync == -1) {
      if (seal) ++d->sealsDiscarded;
      s.cachedSeal.reset();
      // Unknown sub-surface synchronization: whether this commit is applied
      // now or later cannot be established. Never positive evidence.
      auto b = d->bufferMap.find(s.attached ? s.pending : s.current);
      if (b != d->bufferMap.end()) {
        b->second->ambiguous = true;              // this use; a release ends it
        if (s.attached) b->second->held = true;
      }
      s.record.reset();
      s.damaged = false;
      s.cached = s.cachedAttached = false; s.cachedBuffer = nullptr;
      if (s.attached) s.current = s.pending;
      s.pending = nullptr; s.attached = false;
      return;
    }
    if (sync == 1) {
      // Cached until the parent's state is applied; the applied state and
      // its record are unchanged until then.
      if (s.attached) {
        s.cachedAttached = true; s.cachedBuffer = s.pending;
        if (s.cachedSeal) ++d->sealsDiscarded;
        s.cachedSeal = seal;
      } else if (seal) {
        ++d->sealsDiscarded;
      }
      s.cached = true; ++d->cachedCommits;
      s.pending = nullptr; s.attached = false;
      return;
    }
    if (s.cached) {
      // Desynchronized again: the pending state is added to the cached state
      // and applied as a whole.
      if (!s.attached && s.cachedAttached) {
        s.attached = true; s.pending = s.cachedBuffer;
        if (!seal) seal = s.cachedSeal;
      }
      s.cached = s.cachedAttached = false; s.cachedBuffer = nullptr;
      s.cachedSeal.reset();
    }
    s.applyingSeal = seal;
    d->apply(s);
    d->cascade(s);
  }
}
std::optional<AppliedCommit> AppliedCommitIndex::copiedApplied(wl_resource *surface, wl_resource *buffer,
                                                            std::optional<AppliedCommit> unchanged) {
  auto s = d->surfaceMap.find(surface); auto b = d->bufferMap.find(buffer);
  if (s == d->surfaceMap.end() || b == d->bufferMap.end() || !s->second->record ||
      s->second->current != buffer || b->second->ambiguous ||
      s->second->record->buffer != b->second->cookie) return {};
  if (b->second->copied) {
    const auto &r = *s->second->record;
    if (unchanged && unchanged->copy == b->second->copySerial && unchanged->client == r.client &&
        unchanged->surface == r.surface && unchanged->buffer == r.buffer && unchanged->commit == r.commit)
      return unchanged;
    return {};
  }
  const auto id = d->next(); if (!id) return {};
  b->second->copied = true;
  b->second->copySerial = id;
  auto result = *s->second->record; result.copy = id; return result;
}
void AppliedCommitIndex::setSubsurface(wl_resource *child, wl_resource *parent, int syncMode) {
  auto it = d->surfaceMap.find(child); if (it == d->surfaceMap.end()) return;
  auto &s = *it->second;
  s.parent = parent;
  s.syncMode = syncMode == 1 || syncMode == 0 ? syncMode : -1;
  s.cached = s.cachedAttached = s.appliedFromCache = false; s.cachedBuffer = nullptr;
}
void AppliedCommitIndex::setSync(wl_resource *child, bool synchronized) {
  auto it = d->surfaceMap.find(child);
  if (it == d->surfaceMap.end() || it->second->syncMode < 0) return;
  it->second->syncMode = synchronized ? 1 : 0;
}
void AppliedCommitIndex::clearSubsurface(wl_resource *child) {
  auto it = d->surfaceMap.find(child); if (it == d->surfaceMap.end()) return;
  auto &s = *it->second;
  // No longer a sub-surface: its cached state is discarded with the role.
  s.syncMode = -2; s.parent = nullptr;
  s.cached = s.cachedAttached = s.appliedFromCache = false; s.cachedBuffer = nullptr;
}
bool AppliedCommitIndex::commitCached(wl_resource *surface) const {
  auto it = d->surfaceMap.find(surface);
  return it != d->surfaceMap.end() && it->second->cached;
}
bool AppliedCommitIndex::takeAppliedFromCache(wl_resource *surface) {
  auto it = d->surfaceMap.find(surface);
  if (it == d->surfaceMap.end() || !it->second->appliedFromCache) return false;
  it->second->appliedFromCache = false;
  return true;
}
int AppliedCommitIndex::cachedCommits() const { return d->cachedCommits; }
void AppliedCommitIndex::bufferReleased(wl_resource *buffer) {
  auto b = d->bufferMap.find(buffer);
  if (b == d->bufferMap.end()) return;
  // The compositor no longer reads it: the client may refill it, and its next
  // attach + commit is a new use (fresh record; per-use ambiguity cleared there).
  b->second->held = false;
  ++d->releases;
}
bool AppliedCommitIndex::lastApplyAttached(wl_resource *surface) const {
  auto it = d->surfaceMap.find(surface);
  return it != d->surfaceMap.end() && it->second->lastApplyAttached;
}
bool AppliedCommitIndex::lastApplyDamaged(wl_resource *surface) const {
  auto it = d->surfaceMap.find(surface);
  return it != d->surfaceMap.end() && it->second->lastApplyDamaged;
}
int AppliedCommitIndex::releases() const { return d->releases; }
void AppliedCommitIndex::seal(wl_resource *surface, wl_resource *buffer, quint32 width, quint32 height,
                              quint64 document, quint64 frame) {
  auto it = d->surfaceMap.find(surface);
  if (it == d->surfaceMap.end() || !buffer || wl_resource_get_client(buffer) != it->second->client) return;
  if (it->second->pendingSeal) ++d->sealsDiscarded;
  // Bounded like the compositor's buffer limits; anything else is unknown.
  if (width > 16384 || height > 16384) width = height = 0;
  it->second->pendingSeal = Impl::Surface::Seal{buffer, width, height, document, frame};
}
void AppliedCommitIndex::sealNextCommit(wl_resource *surface, quint32 width, quint32 height, quint64 document,
                                        quint64 frame) {
  auto it = d->surfaceMap.find(surface);
  if (it == d->surfaceMap.end()) return;
  if (it->second->pendingSeal) ++d->sealsDiscarded;
  if (width > 16384 || height > 16384) width = height = 0;
  // buffer == nullptr: bound by the next commit (see request("commit")).
  it->second->pendingSeal = Impl::Surface::Seal{nullptr, width, height, document, frame};
}
bool AppliedCommitIndex::currentSeal(wl_resource *surface, quint32 *width, quint32 *height,
                                     quint64 *document, quint64 *frame) const {
  auto it = d->surfaceMap.find(surface);
  if (it == d->surfaceMap.end() || !it->second->currentSeal || !it->second->current ||
      it->second->currentSeal->buffer != it->second->current)
    return false;
  const auto &seal = *it->second->currentSeal;
  *width = seal.width; *height = seal.height; *document = seal.document; *frame = seal.frame;
  return true;
}
int AppliedCommitIndex::sealsAccepted() const { return d->sealsAccepted; }
int AppliedCommitIndex::sealsDiscarded() const { return d->sealsDiscarded; }
int AppliedCommitIndex::surfaces() const { return int(d->surfaceMap.size()); }
int AppliedCommitIndex::buffers() const { return int(d->bufferMap.size()); }
}
