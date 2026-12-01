#include "gecko_wayland_linux_dmabuf.h"

#include "linux-dmabuf-v1-server-protocol.h"

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <QHash>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>

namespace dalinira::engine::wayland {

struct LinuxDmabufServer::State {
  Config config;
  wl_global *global = nullptr;
  // The global's user data; deleted only after the global is gone.
  std::unique_ptr<std::weak_ptr<State>> globalHolder;
  int formatTable = -1;
  quint32 formatTableBytes = 0;
  QHash<wl_client *, int> buffersPerClient;
  int liveBuffers = 0;
  void removeGlobal() {
    if (global) wl_global_destroy(global);
    global = nullptr;
  }
  ~State() {
    removeGlobal();
    if (formatTable >= 0) close(formatTable);
  }
};

namespace {
using State = LinuxDmabufServer::State;
constexpr int kMaxPlanes = 4;

struct BufferBox {
  std::shared_ptr<State> state;
  wl_client *client = nullptr;
  std::shared_ptr<const DmaBufBuffer> buffer;
};

struct Params {
  std::shared_ptr<State> state;
  int fd[kMaxPlanes] = {-1, -1, -1, -1};
  quint32 offset[kMaxPlanes] = {};
  quint32 stride[kMaxPlanes] = {};
  quint64 modifier[kMaxPlanes] = {};
  bool used = false;
  ~Params() {
    for (int f : fd)
      if (f >= 0) close(f);
  }
};

void bufferDestroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct wl_buffer_interface kBufferImpl = {bufferDestroy};

void bufferResourceDestroyed(wl_resource *resource) {
  auto *box = static_cast<BufferBox *>(wl_resource_get_user_data(resource));
  if (!box) return;
  if (box->state) {
    --box->state->liveBuffers;
    auto it = box->state->buffersPerClient.find(box->client);
    if (it != box->state->buffersPerClient.end() && --it.value() <= 0) box->state->buffersPerClient.erase(it);
  }
  delete box;
}

void paramsResourceDestroyed(wl_resource *resource) {
  delete static_cast<Params *>(wl_resource_get_user_data(resource));
}

void paramsDestroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }

void paramsAdd(wl_client *, wl_resource *resource, int32_t fd, uint32_t planeIdx, uint32_t offset, uint32_t stride,
               uint32_t modifierHi, uint32_t modifierLo) {
  auto *p = static_cast<Params *>(wl_resource_get_user_data(resource));
  if (p->used) {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED, "params already used");
    return;
  }
  if (planeIdx >= uint32_t(kMaxPlanes)) {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX, "plane index out of bounds");
    return;
  }
  if (p->fd[planeIdx] >= 0) {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET, "plane already set");
    return;
  }
  p->fd[planeIdx] = fd;
  p->offset[planeIdx] = offset;
  p->stride[planeIdx] = stride;
  p->modifier[planeIdx] = (quint64(modifierHi) << 32) | modifierLo;
}

// Returns the new wl_buffer resource, or nullptr after a failure was
// reported (failed event for create, protocol error for create_immed).
wl_resource *createBuffer(wl_client *client, wl_resource *paramsResource, uint32_t bufferId, int32_t width,
                          int32_t height, uint32_t format, uint32_t flags, bool immediate) {
  auto *p = static_cast<Params *>(wl_resource_get_user_data(paramsResource));
  const auto fail = [&](const char *why) -> wl_resource * {
    if (immediate)
      wl_resource_post_error(paramsResource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER, "%s", why);
    else
      zwp_linux_buffer_params_v1_send_failed(paramsResource);
    return nullptr;
  };
  if (p->used) {
    wl_resource_post_error(paramsResource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED, "params already used");
    return nullptr;
  }
  p->used = true;
  int planes = 0;
  while (planes < kMaxPlanes && p->fd[planes] >= 0) ++planes;
  for (int i = planes; i < kMaxPlanes; ++i) {
    if (p->fd[i] >= 0) {
      wl_resource_post_error(paramsResource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE, "plane gap");
      return nullptr;
    }
  }
  if (planes == 0) {
    wl_resource_post_error(paramsResource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE, "no planes");
    return nullptr;
  }
  if (width <= 0 || height <= 0) {
    wl_resource_post_error(paramsResource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS, "invalid size");
    return nullptr;
  }
  const auto &state = p->state;
  if (!state) return fail("dmabuf server gone");
  // y_invert/interlaced/bottom_first are not supported by the importer.
  if (flags != 0) return fail("unsupported buffer flags");
  DmaBufLayout layout;
  layout.pixels = QSize(width, height);
  layout.format = format;
  for (int i = 0; i < planes; ++i) layout.planes.append({p->fd[i], p->offset[i], p->stride[i], p->modifier[i]});
  QString why;
  auto owned = OwnedDmaBufDescriptors::duplicate(layout, state->config.formats, state->config.maxPlaneBytes, &why);
  if (!owned) return fail("layout refused by dmabuf admission");
  if (state->buffersPerClient.value(client) >= state->config.maxBuffersPerClient)
    return fail("too many dmabuf buffers for this client");
  wl_resource *buffer = wl_resource_create(client, &wl_buffer_interface, 1, bufferId);
  if (!buffer) {
    wl_client_post_no_memory(client);
    return nullptr;
  }
  auto *box = new BufferBox{state, client, std::make_shared<DmaBufBuffer>(DmaBufBuffer{std::move(*owned)})};
  wl_resource_set_implementation(buffer, &kBufferImpl, box, bufferResourceDestroyed);
  ++state->liveBuffers;
  ++state->buffersPerClient[client];
  // The originals are no longer needed: the buffer owns its duplicates.
  for (int &f : p->fd)
    if (f >= 0) {
      close(f);
      f = -1;
    }
  if (state->config.bufferCreated && !state->config.bufferCreated(buffer, *box->buffer)) {
    wl_resource_destroy(buffer);  // bufferResourceDestroyed: counters and descriptors
    return fail("buffer registration failed");
  }
  return buffer;
}

void paramsCreate(wl_client *client, wl_resource *resource, int32_t width, int32_t height, uint32_t format,
                  uint32_t flags) {
  if (wl_resource *buffer = createBuffer(client, resource, 0, width, height, format, flags, false))
    zwp_linux_buffer_params_v1_send_created(resource, buffer);
}

void paramsCreateImmed(wl_client *client, wl_resource *resource, uint32_t bufferId, int32_t width, int32_t height,
                       uint32_t format, uint32_t flags) {
  createBuffer(client, resource, bufferId, width, height, format, flags, true);
}

const struct zwp_linux_buffer_params_v1_interface kParamsImpl = {paramsDestroy, paramsAdd, paramsCreate,
                                                                  paramsCreateImmed,
                                                                  nullptr};  // v5+ only; global is v4

void feedbackDestroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct zwp_linux_dmabuf_feedback_v1_interface kFeedbackImpl = {feedbackDestroy};

void sendFeedback(wl_resource *feedback, const State &state) {
  zwp_linux_dmabuf_feedback_v1_send_format_table(feedback, state.formatTable, state.formatTableBytes);
  wl_array device;
  wl_array_init(&device);
  const dev_t dev = dev_t(state.config.mainDevice);
  if (void *slot = wl_array_add(&device, sizeof dev)) std::memcpy(slot, &dev, sizeof dev);
  zwp_linux_dmabuf_feedback_v1_send_main_device(feedback, &device);
  zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(feedback, &device);
  wl_array indices;
  wl_array_init(&indices);
  for (int i = 0; i < state.config.formats.size(); ++i)
    if (auto *slot = static_cast<uint16_t *>(wl_array_add(&indices, sizeof(uint16_t)))) *slot = uint16_t(i);
  zwp_linux_dmabuf_feedback_v1_send_tranche_formats(feedback, &indices);
  zwp_linux_dmabuf_feedback_v1_send_tranche_flags(feedback, 0);
  zwp_linux_dmabuf_feedback_v1_send_tranche_done(feedback);
  zwp_linux_dmabuf_feedback_v1_send_done(feedback);
  wl_array_release(&indices);
  wl_array_release(&device);
}

State *stateOf(wl_resource *resource) {
  auto *holder = static_cast<std::weak_ptr<State> *>(wl_resource_get_user_data(resource));
  auto locked = holder ? holder->lock() : nullptr;
  return locked.get();
}

void dmabufDestroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }

void dmabufCreateParams(wl_client *client, wl_resource *resource, uint32_t id) {
  auto *holder = static_cast<std::weak_ptr<State> *>(wl_resource_get_user_data(resource));
  wl_resource *params = wl_resource_create(client, &zwp_linux_buffer_params_v1_interface,
                                           wl_resource_get_version(resource), id);
  if (!params) {
    wl_client_post_no_memory(client);
    return;
  }
  auto *p = new Params;
  p->state = holder ? holder->lock() : nullptr;
  wl_resource_set_implementation(params, &kParamsImpl, p, paramsResourceDestroyed);
}

void dmabufFeedback(wl_client *client, wl_resource *resource, uint32_t id) {
  State *state = stateOf(resource);
  wl_resource *feedback = wl_resource_create(client, &zwp_linux_dmabuf_feedback_v1_interface,
                                             wl_resource_get_version(resource), id);
  if (!feedback) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(feedback, &kFeedbackImpl, nullptr, nullptr);
  if (state) sendFeedback(feedback, *state);
}

void dmabufSurfaceFeedback(wl_client *client, wl_resource *resource, uint32_t id, wl_resource *) {
  dmabufFeedback(client, resource, id);  // one device, one tranche
}

const struct zwp_linux_dmabuf_v1_interface kDmabufImpl = {dmabufDestroy, dmabufCreateParams, dmabufFeedback,
                                                          dmabufSurfaceFeedback};

void dmabufResourceDestroyed(wl_resource *resource) {
  delete static_cast<std::weak_ptr<State> *>(wl_resource_get_user_data(resource));
}

void bindDmabuf(wl_client *client, void *data, uint32_t version, uint32_t id) {
  auto *holder = static_cast<std::weak_ptr<State> *>(data);
  auto state = holder->lock();
  if (!state || !state->config.admitted || !state->config.admitted(client)) {
    wl_client_post_implementation_error(client, "zwp_linux_dmabuf_v1 is not available to this client");
    return;
  }
  const uint32_t boundVersion = qMin<uint32_t>(version, 4);
  wl_resource *resource = wl_resource_create(client, &zwp_linux_dmabuf_v1_interface, boundVersion, id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, &kDmabufImpl, new std::weak_ptr<State>(state), dmabufResourceDestroyed);
  if (boundVersion < 4) {
    for (const auto &f : state->config.formats) {
      zwp_linux_dmabuf_v1_send_format(resource, f.format);
      if (boundVersion >= 3) {
        zwp_linux_dmabuf_v1_send_modifier(resource, f.format, uint32_t(f.modifier >> 32),
                                          uint32_t(f.modifier & 0xffffffff));
      }
    }
  }
}
}  // namespace

LinuxDmabufServer::LinuxDmabufServer() = default;
LinuxDmabufServer::~LinuxDmabufServer() { destroy(); }

bool LinuxDmabufServer::create(wl_display *display, Config config, QString *why) {
  const auto fail = [why](const char *s) {
    if (why) *why = QString::fromLatin1(s);
    return false;
  };
  if (state_) return fail("dmabuf server already created");
  if (!display || config.formats.isEmpty() || config.formats.size() > 4096 || !config.admitted ||
      config.mainDevice == 0 || config.maxBuffersPerClient <= 0)
    return fail("invalid dmabuf server configuration");
  for (const auto &f : config.formats)
    if (f.externalOnly) return fail("external-only formats cannot be advertised");
  auto state = std::make_shared<State>();
  state->config = std::move(config);
  // Format table: { u32 format, u32 padding, u64 modifier } per entry,
  // sealed read-only so a client mapping cannot change it.
  state->formatTable = memfd_create("dng-dmabuf-format-table", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (state->formatTable < 0) return fail("format table memfd failed");
  QByteArray table;
  for (const auto &f : state->config.formats) {
    struct Entry { uint32_t format; uint32_t padding; uint64_t modifier; } e{f.format, 0, f.modifier};
    table.append(reinterpret_cast<const char *>(&e), sizeof e);
  }
  if (write(state->formatTable, table.constData(), size_t(table.size())) != table.size() ||
      fcntl(state->formatTable, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) != 0)
    return fail("format table sealing failed");
  state->formatTableBytes = quint32(table.size());
  // The global's data must outlive it without owning the state.
  state->globalHolder = std::make_unique<std::weak_ptr<State>>(state);
  state->global = wl_global_create(display, &zwp_linux_dmabuf_v1_interface, 4, state->globalHolder.get(), bindDmabuf);
  if (!state->global) return fail("dmabuf global creation failed");
  state_ = std::move(state);
  return true;
}

void LinuxDmabufServer::destroy() {
  // Call before the wl_display is destroyed. The global goes now; bound
  // resources keep weak references, and buffers keep their own reference to
  // the state and stay valid until the client destroys them.
  if (state_) state_->removeGlobal();
  state_.reset();
}

bool LinuxDmabufServer::isCreated() const { return bool(state_); }

const wl_global *LinuxDmabufServer::global() const { return state_ ? state_->global : nullptr; }

int LinuxDmabufServer::liveBuffers() const { return state_ ? state_->liveBuffers : 0; }

std::shared_ptr<const DmaBufBuffer> LinuxDmabufServer::buffer(wl_resource *wlBuffer) {
  if (!wlBuffer || !wl_resource_instance_of(wlBuffer, &wl_buffer_interface, &kBufferImpl)) return nullptr;
  auto *box = static_cast<BufferBox *>(wl_resource_get_user_data(wlBuffer));
  return box ? box->buffer : nullptr;
}

}  // namespace dalinira::engine::wayland
