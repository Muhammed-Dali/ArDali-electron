#include "gecko_wayland_fractional_scale.h"

#include <QWaylandSurface>

#include <wayland-server-core.h>

#include "fractional-scale-v1-server-protocol.h"

namespace dalinira::engine::wayland {

struct FractionalScaleManager::SurfaceState {
  wl_listener surfaceDestroyed;  // first member: the listener pointer is the state
  FractionalScaleManager *owner = nullptr;
  wl_resource *surfaceResource = nullptr;  // live while this state exists
  wl_resource *scaleObject = nullptr;      // wp_fractional_scale_v1, if any
  int wanted = 0;                          // 0: the manager's default
  int sent = 0;
};

namespace {

void destroyRequest(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }

const struct wp_fractional_scale_v1_interface kScaleImpl = {destroyRequest};

void onSurfaceResourceDestroyed(wl_listener *listener, void *) {
  auto *state = reinterpret_cast<FractionalScaleManager::SurfaceState *>(listener);
  // Removed here, inside the surface's own destroy path: nothing keeps or
  // compares this surface resource pointer afterwards.
  state->owner->forgetForDestroyedSurface(state);
}

}  // namespace

static const struct wp_fractional_scale_manager_v1_interface kManagerImpl = {
    destroyRequest,
    [](wl_client *client, wl_resource *manager, uint32_t id, wl_resource *surface) {
      FractionalScaleManager::getFractionalScale(client, manager, id, surface);
    },
};

FractionalScaleManager::FractionalScaleManager(wl_display *display) {
  global_ = wl_global_create(display, &wp_fractional_scale_manager_v1_interface, 1, this, &FractionalScaleManager::bind);
}

FractionalScaleManager::~FractionalScaleManager() {
  // Resources die with their clients (wl_display_destroy_clients runs before
  // the display), which already emptied surfaces_; detach whatever is left.
  for (auto &[resource, state] : surfaces_) {
    wl_list_remove(&state->surfaceDestroyed.link);
    if (state->scaleObject) wl_resource_set_user_data(state->scaleObject, nullptr);
  }
  surfaces_.clear();
  if (global_) wl_global_destroy(global_);
}

FractionalScaleManager::SurfaceState *FractionalScaleManager::stateFor(wl_resource *surfaceResource, bool create) {
  const auto it = surfaces_.find(surfaceResource);
  if (it != surfaces_.end()) return it->second.get();
  if (!create) return nullptr;
  auto state = std::make_unique<SurfaceState>();
  state->owner = this;
  state->surfaceResource = surfaceResource;
  state->surfaceDestroyed.notify = &onSurfaceResourceDestroyed;
  wl_resource_add_destroy_listener(surfaceResource, &state->surfaceDestroyed);
  SurfaceState *raw = state.get();
  surfaces_.emplace(surfaceResource, std::move(state));
  return raw;
}

void FractionalScaleManager::forgetForDestroyedSurface(SurfaceState *state) {
  wl_list_remove(&state->surfaceDestroyed.link);
  // The scale object outlives its surface: inert from now on.
  if (state->scaleObject) wl_resource_set_user_data(state->scaleObject, nullptr);
  surfaces_.erase(state->surfaceResource);  // frees state
}

void FractionalScaleManager::bind(wl_client *client, void *data, uint32_t version, uint32_t id) {
  wl_resource *resource = wl_resource_create(client, &wp_fractional_scale_manager_v1_interface, int(version), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, &kManagerImpl, data, nullptr);
}

void FractionalScaleManager::getFractionalScale(wl_client *client, wl_resource *manager, uint32_t id,
                                                wl_resource *surfaceResource) {
  auto *self = static_cast<FractionalScaleManager *>(wl_resource_get_user_data(manager));
  if (!self || !surfaceResource) return;
  // surfaceResource is a live wl_surface here (libwayland resolved the
  // object id of this request); a state for it is a state of this surface.
  SurfaceState *state = self->stateFor(surfaceResource, true);
  if (state->scaleObject) {
    wl_resource_post_error(manager, WP_FRACTIONAL_SCALE_MANAGER_V1_ERROR_FRACTIONAL_SCALE_EXISTS,
                           "the surface already has a fractional scale object");
    return;
  }
  wl_resource *resource = wl_resource_create(client, &wp_fractional_scale_v1_interface,
                                             wl_resource_get_version(manager), id);
  if (!resource) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(resource, &kScaleImpl, state, &FractionalScaleManager::destroyScaleResource);
  state->scaleObject = resource;
  const int scale = state->wanted > 0 ? state->wanted : self->defaultScale_;
  wp_fractional_scale_v1_send_preferred_scale(resource, uint32_t(scale));
  state->sent = scale;
}

void FractionalScaleManager::destroyScaleResource(wl_resource *resource) {
  // nullptr when the surface died first (the object was inert).
  auto *state = static_cast<SurfaceState *>(wl_resource_get_user_data(resource));
  if (state && state->scaleObject == resource) {
    state->scaleObject = nullptr;
    state->sent = 0;
  }
}

void FractionalScaleManager::setPreferredScale(QWaylandSurface *surface, int scale120) {
  if (!surface || !surface->resource()) return;
  SurfaceState *state = stateFor(surface->resource(), true);
  state->wanted = scale120;
  if (state->scaleObject && state->sent != scale120) {
    wp_fractional_scale_v1_send_preferred_scale(state->scaleObject, uint32_t(scale120));
    state->sent = scale120;
  }
}

int FractionalScaleManager::scaleSentTo(QWaylandSurface *surface) const {
  if (!surface || !surface->resource()) return 0;
  const auto it = surfaces_.find(surface->resource());
  return it == surfaces_.end() ? 0 : it->second->sent;
}

}  // namespace dalinira::engine::wayland
