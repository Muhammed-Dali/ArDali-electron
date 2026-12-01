#pragma once

// Stage 1 prototype: wp_fractional_scale_manager_v1 (staging), which
// QtWaylandCompositor 6.12 does not provide. Together with wp_viewporter it
// lets a client render at a non-integer scale (Qt clients and, per its
// source history, GTK 3/Firefox's own Wayland code use it when offered).
//
// State is kept per live wl_surface resource: a wl_listener on the surface
// resource's destruction removes the entry synchronously, inside libwayland's
// own destroy path, so no entry ever refers to a dead surface and no surface
// pointer is compared after the surface died (a new surface may reuse the
// address). A wp_fractional_scale_v1 object that outlives its surface becomes
// inert (its user data is cleared; only its destroy request remains).

#include <cstdint>
#include <memory>
#include <unordered_map>

struct wl_client;
struct wl_display;
struct wl_global;
struct wl_resource;

class QWaylandSurface;

namespace dalinira::engine::wayland {

class FractionalScaleManager {
 public:
  explicit FractionalScaleManager(wl_display *display);
  ~FractionalScaleManager();
  FractionalScaleManager(const FractionalScaleManager &) = delete;
  FractionalScaleManager &operator=(const FractionalScaleManager &) = delete;

  // Scale in 1/120 units (120 = 1.0) sent to a surface's object, now and
  // whenever it changes; surfaces with no value use the default.
  void setPreferredScale(QWaylandSurface *surface, int scale120);
  void setDefaultScale(int scale120) { defaultScale_ = scale120; }
  int scaleSentTo(QWaylandSurface *surface) const;
  // Live surfaces with state here (tests: shrinks when surfaces die).
  int trackedSurfaces() const { return int(surfaces_.size()); }

  // libwayland callbacks
  static void bind(wl_client *client, void *data, uint32_t version, uint32_t id);
  static void getFractionalScale(wl_client *client, wl_resource *manager, uint32_t id, wl_resource *surface);
  static void destroyScaleResource(wl_resource *resource);

  struct SurfaceState;
  // The surface resource's destroy listener (internal).
  void forgetForDestroyedSurface(SurfaceState *state);

 private:
  SurfaceState *stateFor(wl_resource *surfaceResource, bool create);

  wl_global *global_ = nullptr;
  int defaultScale_ = 120;
  std::unordered_map<wl_resource *, std::unique_ptr<SurfaceState>> surfaces_;  // live wl_surface -> state
};

}  // namespace dalinira::engine::wayland
