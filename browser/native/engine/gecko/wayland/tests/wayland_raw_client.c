/* Stage 1 prototype test client: plain libwayland-client, no toolkit.
 *
 * For protocol sequences a toolkit never sends on its own: attaching a
 * buffer without committing it, destroying a committed buffer and its pool,
 * viewport source/destination values, several toplevels or connections,
 * destroying only a wl_subsurface. It is benign: solid-colour ARGB8888 shm
 * buffers in memfds it never truncates or shrinks; nothing here tries to
 * fault the compositor.
 *
 *   --out FILE              JSON lines (appended, flushed per line)
 *   --toplevel TITLE:COLOR  an xdg_toplevel (repeatable, up to 4)
 *   --subsurface [P@]X,Y,W,H:COLOR   a sub-surface (repeatable, up to 8) of
 *                           the first toplevel, or of earlier sub-surface P
 *   --surfaces N            N extra bare wl_surfaces at start
 *   --connections N         N connections (the extra ones only list globals)
 *   --registry-only         list globals and outputs, then idle
 *   --hold-ack              ack only the first configure (Qt's initial one);
 *                           later ones wait for the "ack" step
 *   --keyboard              bind wl_seat's keyboard and record enter (with
 *                           its pressed-keys array), leave, key, modifiers
 *
 * Reads "go" from stdin before connecting, then one step per line:
 *   attach COLOR | commit | destroy-buffer | color COLOR |
 *   commit-size W H COLOR | commit-raw W H STRIDE FORMAT COLOR |
 *   retitle INDEX TITLE | sub-size INDEX W H COLOR | destroy-subsurface |
 *   sub-dmabuf-attach INDEX W H COLOR (a dma-buf on sub-surface INDEX) |
 *   viewport-dest W H | viewport-src X Y W H | fractional-cycle | quit
 * commit-raw sends a well-formed wl_shm buffer (the pool holds stride x H
 * bytes, as wl_shm requires) with an explicit stride and an advertised
 * format (decimal wl_shm format code), for the compositor's own checks.
 * Each step ends with a roundtrip and a {"ev":"step"} record: once it is
 * written the compositor has dispatched every request of the step.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <wayland-client.h>

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "dng-frame-seal-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include <fcntl.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include "xdg-shell-client-protocol.h"

static FILE *g_out;

static void emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void emit(const char *fmt, ...) {
  if (!g_out) return;
  va_list ap;
  va_start(ap, fmt);
  fprintf(g_out, "{\"pid\":%ld,", (long)getpid());
  vfprintf(g_out, fmt, ap);
  fputs("}\n", g_out);
  fflush(g_out);
  va_end(ap);
}

static uint32_t colour(const char *name) {
  if (!strcmp(name, "red")) return 0xffff0000u;
  if (!strcmp(name, "green")) return 0xff00ff00u;
  if (!strcmp(name, "blue")) return 0xff0000ffu;
  if (!strcmp(name, "yellow")) return 0xffffff00u;
  if (!strcmp(name, "magenta")) return 0xffff00ffu;
  if (!strcmp(name, "cyan")) return 0xff00ffffu;
  if (!strcmp(name, "white")) return 0xffffffffu;
  return 0xff808080u;
}

struct buffer {
  struct wl_buffer *buffer;
  struct wl_shm_pool *pool;
  void *data;
  size_t size;
  int fd;
};

struct toplevel {
  struct wl_surface *surface;
  struct xdg_surface *xdg;
  struct xdg_toplevel *top;
  struct wp_viewport *viewport;
  char title[128];
  uint32_t argb;
  int width, height;           /* current buffer size */
  int pending_w, pending_h;    /* from xdg_toplevel.configure */
  int pending_activated;
  struct buffer committed;     /* last buffer attached and committed */
  int index;
  int acked_once;              /* --hold-ack: the first configure is acked at once */
  uint32_t held_serial;        /* --hold-ack: the configure not acked yet */
  int no_buffer;               /* toplevel-late: configures are acked, no buffer until attach-late */
};

struct conn {
  struct wl_display *display;
  struct wl_registry *registry;
  struct wl_compositor *compositor;
  struct wl_subcompositor *subcompositor;
  struct wl_shm *shm;
  struct wl_seat *seat;
  struct wl_data_device_manager *empty_manager;
  struct wl_data_device *empty_device;
  struct xdg_wm_base *wm;
  struct wp_viewporter *viewporter;
  struct wp_fractional_scale_manager_v1 *fractional;
  struct dng_frame_seal_manager_v1 *seal;
  uint32_t seal_version;
  struct zwp_linux_dmabuf_v1 *dmabuf;
  struct zwp_text_input_manager_v3 *text_input_manager;
  int globals;
  int index;
  uint32_t seat_name, seat_version, kde_name;
};

static struct conn g_conn;
static struct toplevel g_top[4];
static int g_tops;
static int g_buffer_scale = 1;
static struct wl_surface *g_child[8];
static struct wl_subsurface *g_sub[8];
static int g_subs;
static uint32_t g_mods_depressed, g_mods_latched, g_mods_locked;
static int g_hold_ack;  /* --hold-ack */

/* --- buffers ------------------------------------------------------------- */

static int make_buffer_raw(struct conn *c, int w, int h, int stride, uint32_t format, uint32_t argb,
                           struct buffer *out) {
  memset(out, 0, sizeof *out);
  out->fd = -1;
  if (w <= 0 || h <= 0 || stride <= 0) return -1;
  out->size = (size_t)stride * (size_t)h;
  out->fd = memfd_create("dng-raw-client", MFD_CLOEXEC);
  if (out->fd < 0 || ftruncate(out->fd, (off_t)out->size) != 0) return -1;
  out->data = mmap(NULL, out->size, PROT_READ | PROT_WRITE, MAP_SHARED, out->fd, 0);
  if (out->data == MAP_FAILED) {
    out->data = NULL;
    return -1;
  }
  if (format == WL_SHM_FORMAT_ARGB8888 || format == WL_SHM_FORMAT_XRGB8888) {
    uint32_t *px = out->data;
    for (size_t i = 0; i < out->size / 4; ++i) px[i] = argb;
  } else {
    /* 16-bit formats (RGB565 and the like): the same colour, 5-6-5. */
    const uint16_t v = (uint16_t)((((argb >> 19) & 0x1f) << 11) | (((argb >> 10) & 0x3f) << 5) | ((argb >> 3) & 0x1f));
    uint16_t *px = out->data;
    for (size_t i = 0; i < out->size / 2; ++i) px[i] = v;
  }
  out->pool = wl_shm_create_pool(c->shm, out->fd, (int32_t)out->size);
  out->buffer = wl_shm_pool_create_buffer(out->pool, 0, w, h, stride, format);
  return 0;
}

static int make_buffer(struct conn *c, int w, int h, uint32_t argb, struct buffer *out) {
  return make_buffer_raw(c, w, h, w * 4, WL_SHM_FORMAT_ARGB8888, argb, out);
}

static void free_buffer(struct buffer *b) {
  if (b->buffer) wl_buffer_destroy(b->buffer);
  if (b->pool) wl_shm_pool_destroy(b->pool);
  if (b->data) munmap(b->data, b->size);
  if (b->fd >= 0) close(b->fd);
  memset(b, 0, sizeof *b);
  b->fd = -1;
}

/* Attaches a new buffer; the previous committed one is kept alive (never
 * destroyed while the compositor may still read it) unless `commit`. */
/* seal W H [FRAME]: the next attached buffer carries a renderer seal
 * (dng_frame_seal_v1) for content laid out at W x H; FRAME defaults to an
 * increasing counter. */
static int g_seal_pending, g_seal_w, g_seal_h, g_seal_auto;
static uint64_t g_seal_frame, g_seal_counter, g_seal_document, g_seal_auto_document;
static void maybe_seal(struct wl_surface *surface, struct wl_buffer *buffer) {
  if (!g_seal_pending) return;
  g_seal_pending = 0;
  if (!g_conn.seal) { emit("\"ev\":\"seal-unavailable\""); return; }
  dng_frame_seal_manager_v1_seal(g_conn.seal, surface, buffer, (uint32_t)g_seal_w, (uint32_t)g_seal_h,
                                 (uint32_t)(g_seal_document >> 32), (uint32_t)g_seal_document,
                                 (uint32_t)(g_seal_frame >> 32), (uint32_t)g_seal_frame);
}

static void attach_new(struct toplevel *t, int w, int h, uint32_t argb, int commit) {
  struct buffer b;
  if (make_buffer(&g_conn, w, h, argb, &b) != 0) {
    emit("\"ev\":\"buffer-failed\"");
    return;
  }
  wl_surface_attach(t->surface, b.buffer, 0, 0);
  /* seal-auto: like Gecko, every rendered frame is sealed for its own size. */
  if (g_seal_auto && !g_seal_pending) {
    g_seal_pending = 1; g_seal_w = w; g_seal_h = h; g_seal_frame = ++g_seal_counter;
    g_seal_document = g_seal_auto_document;
  }
  maybe_seal(t->surface, b.buffer);
  wl_surface_damage_buffer(t->surface, 0, 0, w, h);
  if (commit) {
    wl_surface_commit(t->surface);
    /* The old buffer is replaced; leaking it is harmless in a test client
     * (released later by the compositor), destroying it is not needed. */
    t->committed = b;
    t->width = w;
    t->height = h;
  }
  /* An attached, uncommitted buffer stays referenced by the client only. */
}

/* --- listeners ------------------------------------------------------------- */

static void wm_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
  (void)data;
  xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener wm_listener = {wm_ping};

static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
  (void)top;
  struct toplevel *t = data;
  t->pending_w = w;
  t->pending_h = h;
  t->pending_activated = 0;
  uint32_t *s;
  wl_array_for_each(s, states) if (*s == XDG_TOPLEVEL_STATE_ACTIVATED) t->pending_activated = 1;
}
static void top_close(void *data, struct xdg_toplevel *top) {
  (void)top;
  struct toplevel *t = data;
  emit("\"ev\":\"close\",\"index\":%d", t->index);
}
static void top_bounds(void *data, struct xdg_toplevel *top, int32_t w, int32_t h) {
  (void)data, (void)top, (void)w, (void)h;
}
static void top_caps(void *data, struct xdg_toplevel *top, struct wl_array *caps) {
  (void)data, (void)top, (void)caps;
}
static const struct xdg_toplevel_listener top_listener = {top_configure, top_close, top_bounds, top_caps};

static void xdg_configure(void *data, struct xdg_surface *xdg, uint32_t serial) {
  struct toplevel *t = data;
  if (g_hold_ack && t->acked_once) {
    /* Hold every configure after the first (Qt's own initial one): the page
     * configure is acked only on the "ack" step. */
    t->held_serial = serial;
    emit("\"ev\":\"configure-held\",\"index\":%d,\"w\":%d,\"h\":%d", t->index, t->pending_w, t->pending_h);
    return;
  }
  t->acked_once = 1;
  xdg_surface_ack_configure(xdg, serial);
  const int w = t->pending_w > 0 ? t->pending_w : (t->width > 0 ? t->width : 200);
  const int h = t->pending_h > 0 ? t->pending_h : (t->height > 0 ? t->height : 150);
  emit("\"ev\":\"configure\",\"index\":%d,\"w\":%d,\"h\":%d,\"activated\":%s", t->index, w, h,
       t->pending_activated ? "true" : "false");
  if (t->no_buffer) {
    t->width = w, t->height = h;
    wl_surface_commit(t->surface);
    return;
  }
  attach_new(t, w, h, t->argb, 1);
}
static const struct xdg_surface_listener xdg_listener = {xdg_configure};

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub,
                         const char *make, const char *model, int32_t transform) {
  (void)data, (void)o, (void)x, (void)y, (void)pw, (void)ph, (void)sub, (void)transform;
  emit("\"ev\":\"output\",\"make\":\"%s\",\"model\":\"%s\"", make ? make : "", model ? model : "");
}
static void out_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r) {
  (void)data, (void)o, (void)flags, (void)w, (void)h, (void)r;
}
static void out_done(void *data, struct wl_output *o) { (void)data, (void)o; }
static void out_scale(void *data, struct wl_output *o, int32_t f) { (void)data, (void)o, (void)f; }
static void out_name(void *data, struct wl_output *o, const char *n) { (void)data, (void)o, (void)n; }
static void out_desc(void *data, struct wl_output *o, const char *n) { (void)data, (void)o, (void)n; }
static const struct wl_output_listener out_listener = {out_geometry, out_mode, out_done, out_scale, out_name, out_desc};

static void frac_preferred(void *data, struct wp_fractional_scale_v1 *f, uint32_t scale) {
  (void)data, (void)f;
  emit("\"ev\":\"preferred-scale\",\"scale\":%u", scale);
}
static const struct wp_fractional_scale_v1_listener frac_listener = {frac_preferred};

/* Keyboard: the pressed-keys array of every enter, and the modifier state
 * in force at each key event, as the client sees them. */
static void kb_keymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
  (void)data, (void)k, (void)format, (void)size;
  close(fd);
}
static struct wl_surface *g_popup_surface; /* "popup" step */
static void kb_enter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
  (void)data, (void)k, (void)serial, (void)s;
  char list[256] = "";
  size_t used = 0;
  uint32_t *key;
  wl_array_for_each(key, keys) {
    const int n = snprintf(list + used, sizeof list - used, "%s%u", used ? "," : "", *key);
    if (n < 0 || (size_t)n >= sizeof list - used) break;
    used += (size_t)n;
  }
  emit("\"ev\":\"kb-enter\",\"keys\":[%s],\"count\":%zu,\"popup\":%s", list, keys->size / sizeof(uint32_t),
       s && s == g_popup_surface ? "true" : "false");
}
static void kb_leave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
  (void)data, (void)k, (void)serial, (void)s;
  /* wl_keyboard.leave: the client must assume every key, modifiers
   * included, is lifted. */
  g_mods_depressed = g_mods_latched = 0;
  emit("\"ev\":\"kb-leave\"");
}
static void kb_key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
  (void)data, (void)k, (void)serial, (void)time;
  emit("\"ev\":\"kb-key\",\"key\":%u,\"state\":%u,\"depressed\":%u,\"latched\":%u", key, state, g_mods_depressed,
       g_mods_latched);
}
static void kb_modifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed, uint32_t latched,
                         uint32_t locked, uint32_t group) {
  (void)data, (void)k, (void)serial, (void)group;
  g_mods_depressed = depressed;
  g_mods_latched = latched;
  g_mods_locked = locked;
  emit("\"ev\":\"kb-modifiers\",\"depressed\":%u,\"latched\":%u,\"locked\":%u", depressed, latched, locked);
}
static void kb_repeat(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay) {
  (void)data, (void)k, (void)rate, (void)delay;
}
static const struct wl_keyboard_listener kb_listener = {kb_keymap, kb_enter, kb_leave, kb_key, kb_modifiers, kb_repeat};

/* The inert data-device endpoint: a source may be cancelled; an offer would
 * be a transfer path and must never appear. */
static char g_copy_text[256]; /* "copy" step: the text this client serves */
static void source_target(void *d, struct wl_data_source *s, const char *m) { (void)d, (void)s, (void)m; }
static void source_send(void *d, struct wl_data_source *s, const char *m, int32_t fd) {
  if (d == (void *)g_copy_text) { /* "copy": serve the text */
    (void)s;
    const size_t n = strlen(g_copy_text);
    if (write(fd, g_copy_text, n) != (ssize_t)n) emit("\"ev\":\"copy-write-failed\"");
    close(fd);
    emit("\"ev\":\"source-send\",\"mime\":\"%s\"", m);
    return;
  }
  (void)d, (void)s, (void)m;
  close(fd);
  emit("\"ev\":\"source-send\"");
}
static void source_cancelled(void *d, struct wl_data_source *s) {
  (void)d;
  wl_data_source_destroy(s);
  emit("\"ev\":\"source-cancelled\"");
}
/* copy TEXT / paste: the selection this client owns, and the last one
 * offered to it. */
static struct wl_data_offer *g_selection_offer;
static void offer_mime(void *d, struct wl_data_offer *o, const char *mime) {
  (void)d, (void)o;
  emit("\"ev\":\"offer-mime\",\"mime\":\"%s\"", mime);
}
static void offer_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d, (void)o, (void)a; }
static const struct wl_data_offer_listener offer_listener = {offer_mime, offer_actions, offer_actions};
static void dd_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o) {
  (void)d, (void)dd;
  wl_data_offer_add_listener(o, &offer_listener, NULL);
  emit("\"ev\":\"data-offer\"");
}
/* Drag target: accepts UTF-8 text on enter; on drop the text is read in the
 * main loop (the source may be this very client). */
static struct wl_data_offer *g_drag_offer;
static int g_drop_pending;
static char g_accept_mime[128] = "text/plain;charset=utf-8"; /* "dnd-accept MIME" */
/* Reads `mime` of `offer` (after a round trip) into text; returns bytes. */
static size_t read_offer(struct wl_display *display, struct wl_data_offer *offer, const char *mime, char *text,
                         size_t size) {
  int fds[2];
  if (pipe(fds) != 0) return 0;
  wl_data_offer_receive(offer, mime, fds[1]);
  close(fds[1]);
  wl_display_roundtrip(display);
  wl_display_roundtrip(display);
  size_t have = 0;
  struct pollfd pf = {fds[0], POLLIN, 0};
  while (have < size - 1 && poll(&pf, 1, 1000) > 0) {
    const ssize_t n = read(fds[0], text + have, size - 1 - have);
    if (n <= 0) break;
    have += (size_t)n;
  }
  text[have] = 0;
  close(fds[0]);
  return have;
}
static void dd_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s, wl_fixed_t x,
                     wl_fixed_t y, struct wl_data_offer *o) {
  (void)d, (void)dd, (void)s;
  emit("\"ev\":\"data-offer\",\"drag\":true");
  emit("\"ev\":\"dnd-enter\",\"x\":%d,\"y\":%d", wl_fixed_to_int(x), wl_fixed_to_int(y));
  g_drag_offer = o;
  if (o) wl_data_offer_accept(o, serial, g_accept_mime);
}
static void dd_leave(void *d, struct wl_data_device *dd) {
  (void)d, (void)dd;
  emit("\"ev\":\"dnd-leave\"");
  if (g_drag_offer && !g_drop_pending) wl_data_offer_destroy(g_drag_offer);
  if (!g_drop_pending) g_drag_offer = NULL;
}
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
  (void)d, (void)dd, (void)t;
  emit("\"ev\":\"dnd-motion\",\"x\":%d,\"y\":%d", wl_fixed_to_int(x), wl_fixed_to_int(y));
}
static void dd_drop(void *d, struct wl_data_device *dd) {
  (void)d, (void)dd;
  emit("\"ev\":\"dnd-drop\"");
  g_drop_pending = 1;
}
static void handle_drop(struct wl_display *display) {
  g_drop_pending = 0;
  if (!g_drag_offer) return;
  /* the source (maybe us) writes and closes during the round trips */
  char text[1024];
  read_offer(display, g_drag_offer, g_accept_mime, text, sizeof text);
  for (char *c = text; *c; ++c)
    if (*c == '\r' || *c == '\n' || *c == '"' || *c == '\\') *c = ' ';
  emit("\"ev\":\"dnd-received\",\"text\":\"%s\"", text);
  wl_data_offer_destroy(g_drag_offer);
  g_drag_offer = NULL;
}
static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o) {
  (void)d, (void)dd;
  if (g_selection_offer && g_selection_offer != o) wl_data_offer_destroy(g_selection_offer);
  g_selection_offer = o;
  if (o) emit("\"ev\":\"data-offer\",\"selection\":true");
  else emit("\"ev\":\"selection-cleared\"");
}
static const struct wl_data_device_listener device_listener = {dd_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection};
static const struct wl_data_source_listener source_listener = {source_target, source_send, source_cancelled, NULL, NULL, NULL};
static int g_want_keyboard;
/* org_kde_kwin_server_decoration(_manager), declared by hand (no XML here). */
static const struct wl_interface kde_decoration_iface;
static const struct wl_interface *kde_create_types[] = {&kde_decoration_iface, &wl_surface_interface};
static const struct wl_interface *kde_mode_types[] = {NULL};
static const struct wl_message kde_decoration_requests[] = {{"release", "", kde_mode_types}, {"request_mode", "u", kde_mode_types}};
static const struct wl_message kde_decoration_events[] = {{"mode", "u", kde_mode_types}};
static const struct wl_interface kde_decoration_iface = {"org_kde_kwin_server_decoration", 1, 2, kde_decoration_requests, 1, kde_decoration_events};
static const struct wl_message kde_manager_requests[] = {{"create", "no", kde_create_types}};
static const struct wl_message kde_manager_events[] = {{"default_mode", "u", kde_mode_types}};
static const struct wl_interface kde_manager_iface = {"org_kde_kwin_server_decoration_manager", 1, 1, kde_manager_requests, 1, kde_manager_events};
static struct wl_proxy *kde_create(struct wl_proxy *manager, struct wl_surface *surface) {
  return wl_proxy_marshal_flags(manager, 0, &kde_decoration_iface, 1, 0, NULL, surface);
}
static struct wl_keyboard *g_keyboard;
static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
  (void)data;
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_want_keyboard && !g_keyboard) {
    g_keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(g_keyboard, &kb_listener, NULL);
    emit("\"ev\":\"kb-bound\"");
  }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name) { (void)data, (void)seat, (void)name; }
static const struct wl_seat_listener seat_listener = {seat_caps, seat_name};

static void shm_format(void *data, struct wl_shm *shm, uint32_t format) {
  (void)data, (void)shm;
  emit("\"ev\":\"shm-format\",\"format\":%u", format);
}
static const struct wl_shm_listener shm_listener = {shm_format};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
  struct conn *c = data;
  ++c->globals;
  emit("\"ev\":\"global\",\"conn\":%d,\"interface\":\"%s\"", c->index, iface);
  if (!strcmp(iface, "wl_compositor")) c->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
  else if (!strcmp(iface, "wl_subcompositor"))
    c->subcompositor = wl_registry_bind(reg, name, &wl_subcompositor_interface, 1);
  else if (!strcmp(iface, "wl_shm")) {
    c->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    if (c->index == 0) wl_shm_add_listener(c->shm, &shm_listener, NULL);
  } else if (!strcmp(iface, "org_kde_kwin_server_decoration_manager")) {
    c->kde_name = name;
  } else if (!strcmp(iface, "wl_seat") && c->index == 0 && g_want_keyboard) {
    c->seat_name = name;
    c->seat_version = version;
    struct wl_seat *seat = wl_registry_bind(reg, name, &wl_seat_interface, version < 4 ? version : 4);
    c->seat = seat;
    wl_seat_add_listener(seat, &seat_listener, NULL);
  } else if (!strcmp(iface, "wl_data_device_manager")) {
    c->empty_manager = wl_registry_bind(reg, name, &wl_data_device_manager_interface, 1);
  }
  else if (!strcmp(iface, "xdg_wm_base")) {
    c->wm = wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
    xdg_wm_base_add_listener(c->wm, &wm_listener, NULL);
  } else if (!strcmp(iface, "wp_viewporter"))
    c->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
  else if (!strcmp(iface, "dng_frame_seal_manager_v1")) {
    c->seal_version = version < 2 ? version : 2;
    c->seal = wl_registry_bind(reg, name, &dng_frame_seal_manager_v1_interface, c->seal_version);
  }
  else if (!strcmp(iface, "zwp_text_input_manager_v3"))
    c->text_input_manager = wl_registry_bind(reg, name, &zwp_text_input_manager_v3_interface, 1);
  else if (!strcmp(iface, "zwp_linux_dmabuf_v1") && version >= 4)
    c->dmabuf = wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, 4);
  else if (!strcmp(iface, "wp_fractional_scale_manager_v1"))
    c->fractional = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
  else if (!strcmp(iface, "wl_output")) {
    struct wl_output *o = wl_registry_bind(reg, name, &wl_output_interface, version < 2 ? version : 2);
    wl_output_add_listener(o, &out_listener, NULL);
  }
}
static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) { (void)data, (void)reg, (void)name; }
static const struct wl_registry_listener reg_listener = {reg_global, reg_remove};

/* --- connection ------------------------------------------------------------ */

static void report_error(struct wl_display *d, int conn) {
  const struct wl_interface *iface = NULL;
  uint32_t id = 0;
  const int err = wl_display_get_error(d);
  const uint32_t code = err == EPROTO ? wl_display_get_protocol_error(d, &iface, &id) : 0;
  emit("\"ev\":\"disconnected\",\"conn\":%d,\"error\":%d,\"protocol\":%u,\"interface\":\"%s\"", conn, err, code,
       iface ? iface->name : "");
}

static int connect_one(struct conn *c, int index) {
  memset(c, 0, sizeof *c);
  c->index = index;
  c->display = wl_display_connect(NULL);
  if (!c->display) {
    emit("\"ev\":\"connect-failed\",\"conn\":%d", index);
    return -1;
  }
  c->registry = wl_display_get_registry(c->display);
  wl_registry_add_listener(c->registry, &reg_listener, c);
  if (wl_display_roundtrip(c->display) < 0 || wl_display_roundtrip(c->display) < 0) {
    emit("\"ev\":\"globals\",\"conn\":%d,\"count\":%d", index, c->globals);
    report_error(c->display, index);
    return -1;
  }
  emit("\"ev\":\"globals\",\"conn\":%d,\"count\":%d", index, c->globals);
  return 0;
}

static void make_toplevel(struct toplevel *t, const char *spec, int index) {
  memset(t, 0, sizeof *t);
  t->index = index;
  const char *colon = strrchr(spec, ':');
  size_t len = colon ? (size_t)(colon - spec) : strlen(spec);
  if (len >= sizeof t->title) len = sizeof t->title - 1;
  memcpy(t->title, spec, len);
  t->argb = colour(colon ? colon + 1 : "red");
  t->surface = wl_compositor_create_surface(g_conn.compositor);
  t->xdg = xdg_wm_base_get_xdg_surface(g_conn.wm, t->surface);
  xdg_surface_add_listener(t->xdg, &xdg_listener, t);
  t->top = xdg_surface_get_toplevel(t->xdg);
  xdg_toplevel_add_listener(t->top, &top_listener, t);
  xdg_toplevel_set_title(t->top, t->title);
  wl_surface_commit(t->surface);
}


/* popup X Y W H COLOUR [grab]: an xdg_popup of the first toplevel, anchored
 * at (X,Y) with gravity bottom-right, filled with COLOUR once configured;
 * "grab" asks for an explicit grab (menus, <select>). Events: popup-configure,
 * popup-done. popup-destroy destroys it. */
static struct xdg_surface *g_popup_xdg;
static struct xdg_popup *g_popup;
static uint32_t g_popup_argb;
static int g_popup_w, g_popup_h;
static struct buffer g_popup_buffer;
static void popup_xdg_configure(void *data, struct xdg_surface *xdg, uint32_t serial) {
  (void)data;
  xdg_surface_ack_configure(xdg, serial);
  if (g_popup_buffer.buffer) return;
  if (make_buffer(&g_conn, g_popup_w, g_popup_h, g_popup_argb, &g_popup_buffer) == 0) {
    wl_surface_attach(g_popup_surface, g_popup_buffer.buffer, 0, 0);
    wl_surface_damage_buffer(g_popup_surface, 0, 0, g_popup_w, g_popup_h);
  }
  wl_surface_commit(g_popup_surface);
}
static const struct xdg_surface_listener popup_xdg_listener = {popup_xdg_configure};
static void popup_configure(void *data, struct xdg_popup *p, int32_t x, int32_t y, int32_t w, int32_t h) {
  (void)data, (void)p;
  emit("\"ev\":\"popup-configure\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d", x, y, w, h);
}
static void popup_done(void *data, struct xdg_popup *p) {
  (void)data, (void)p;
  emit("\"ev\":\"popup-done\"");
}
static void popup_repositioned(void *data, struct xdg_popup *p, uint32_t token) { (void)data, (void)p, (void)token; }
static const struct xdg_popup_listener popup_listener = {popup_configure, popup_done, popup_repositioned};
static void destroy_popup(void) {
  if (g_popup) xdg_popup_destroy(g_popup);
  if (g_popup_xdg) xdg_surface_destroy(g_popup_xdg);
  if (g_popup_surface) wl_surface_destroy(g_popup_surface);
  if (g_popup_buffer.buffer) free_buffer(&g_popup_buffer);
  memset(&g_popup_buffer, 0, sizeof g_popup_buffer);
  g_popup = NULL, g_popup_xdg = NULL, g_popup_surface = NULL;
}
static void make_popup(struct toplevel *t, int x, int y, int w, int h, uint32_t argb, int grab) {
  destroy_popup();
  g_popup_argb = argb, g_popup_w = w, g_popup_h = h;
  g_popup_surface = wl_compositor_create_surface(g_conn.compositor);
  g_popup_xdg = xdg_wm_base_get_xdg_surface(g_conn.wm, g_popup_surface);
  xdg_surface_add_listener(g_popup_xdg, &popup_xdg_listener, NULL);
  struct xdg_positioner *pos = xdg_wm_base_create_positioner(g_conn.wm);
  xdg_positioner_set_size(pos, w, h);
  xdg_positioner_set_anchor_rect(pos, x, y, 1, 1);
  xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_LEFT);
  xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
  g_popup = xdg_surface_get_popup(g_popup_xdg, t->xdg, pos);
  xdg_positioner_destroy(pos);
  xdg_popup_add_listener(g_popup, &popup_listener, NULL);
  if (grab && g_conn.seat) xdg_popup_grab(g_popup, g_conn.seat, 0);
  wl_surface_commit(g_popup_surface);
}


/* ti-enable [PURPOSE] / ti-disable: a zwp_text_input_v3 on the seat, enabled
 * with surrounding text "Merhaba" (cursor at its end), a cursor rectangle
 * 10,20 2x18 and the given content purpose. Events: ti-enter, ti-leave,
 * ti-preedit, ti-commit, ti-delete, ti-done. */
static struct zwp_text_input_v3 *g_ti;
static void ti_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) {
  (void)d, (void)t, (void)s;
  emit("\"ev\":\"ti-enter\"");
}
static void ti_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) {
  (void)d, (void)t, (void)s;
  emit("\"ev\":\"ti-leave\"");
}
static void ti_preedit(void *d, struct zwp_text_input_v3 *t, const char *text, int32_t b, int32_t e) {
  (void)d, (void)t;
  emit("\"ev\":\"ti-preedit\",\"text\":\"%s\",\"begin\":%d,\"end\":%d", text ? text : "", b, e);
}
static void ti_commit(void *d, struct zwp_text_input_v3 *t, const char *text) {
  (void)d, (void)t;
  emit("\"ev\":\"ti-commit\",\"text\":\"%s\"", text ? text : "");
}
static void ti_delete(void *d, struct zwp_text_input_v3 *t, uint32_t before, uint32_t after) {
  (void)d, (void)t;
  emit("\"ev\":\"ti-delete\",\"before\":%u,\"after\":%u", before, after);
}
static void ti_done(void *d, struct zwp_text_input_v3 *t, uint32_t serial) {
  (void)d, (void)t;
  emit("\"ev\":\"ti-done\",\"serial\":%u", serial);
}
static void ti_action(void *d, struct zwp_text_input_v3 *t, uint32_t a, uint32_t s) { (void)d, (void)t, (void)a, (void)s; }
static void ti_language(void *d, struct zwp_text_input_v3 *t, const char *l) { (void)d, (void)t, (void)l; }
static void ti_preedit_hint(void *d, struct zwp_text_input_v3 *t, uint32_t a, uint32_t b, uint32_t c) {
  (void)d, (void)t, (void)a, (void)b, (void)c;
}
static const struct zwp_text_input_v3_listener ti_listener = {ti_enter, ti_leave, ti_preedit, ti_commit, ti_delete,
                                                              ti_done, ti_action, ti_language, ti_preedit_hint};

static double fixed_arg(const char *s) { return s ? strtod(s, NULL) : 0; }

/* dmabuf-attach: a real dma-buf (udmabuf over a sealed memfd) filled with
 * one colour, attached and committed on the first toplevel. The
 * compositor's release of it is reported ("dmabuf-release"). */
static int g_dmabuf_serial;
static void dmabuf_released(void *data, struct wl_buffer *buffer) {
  emit("\"ev\":\"dmabuf-release\",\"n\":%d", (int)(intptr_t)data);
  wl_buffer_destroy(buffer);
}
static const struct wl_buffer_listener dmabuf_buffer_listener = {dmabuf_released};
/* Attaches a w x h dma-buf to `surface` and commits it; `parent` (if set) is
 * committed after it, which applies a synchronized sub-surface's state. */
static int attach_dmabuf_to(struct wl_surface *surface, struct wl_surface *parent, int w, int h, uint32_t argb);
static int attach_dmabuf(struct toplevel *t, uint32_t argb) {
  if (t->width <= 0 || t->height <= 0) return -1;
  return attach_dmabuf_to(t->surface, NULL, t->width, t->height, argb);
}
static int attach_dmabuf_to(struct wl_surface *surface, struct wl_surface *parent, int w, int h, uint32_t argb) {
  if (!g_conn.dmabuf || !surface || w <= 0 || h <= 0) return -1;
  const int stride = w * 4;
  const size_t size = ((size_t)stride * (size_t)h + 4095) & ~(size_t)4095;
  int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  int mem = memfd_create("raw-dmabuf", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int buf = -1;
  if (dev >= 0 && mem >= 0 && ftruncate(mem, (off_t)size) == 0) {
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0);
    if (px != MAP_FAILED) {
      for (size_t i = 0; i < (size_t)w * (size_t)h; ++i) px[i] = argb;
      munmap(px, size);
      if (fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
        struct udmabuf_create c = {.memfd = (uint32_t)mem, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = 0, .size = size};
        buf = ioctl(dev, UDMABUF_CREATE, &c);
      }
    }
  }
  if (mem >= 0) close(mem);
  if (dev >= 0) close(dev);
  if (buf < 0) {
    emit("\"ev\":\"dmabuf-unavailable\"");
    return -1;
  }
  struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(g_conn.dmabuf);
  zwp_linux_buffer_params_v1_add(params, buf, 0, 0, (uint32_t)stride, 0, 0);
  struct wl_buffer *b = zwp_linux_buffer_params_v1_create_immed(params, w, h, 0x34325241 /* ARGB8888 */, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  close(buf);
  wl_buffer_add_listener(b, &dmabuf_buffer_listener, (void *)(intptr_t)++g_dmabuf_serial);
  wl_surface_attach(surface, b, 0, 0);
  maybe_seal(surface, b); /* "seal W H DOC" before: this buffer is sealed */
  wl_surface_damage_buffer(surface, 0, 0, w, h);
  wl_surface_commit(surface);
  if (parent) wl_surface_commit(parent);
  emit("\"ev\":\"dmabuf-attached\",\"n\":%d", g_dmabuf_serial);
  return 0;
}

/* A swapchain like Mesa's EGL: a small pool of dma-bufs reused for a
 * sub-surface. A buffer is free once never attached or released by the
 * compositor ("pool-release" event); "swap-sub" attaches the next free one,
 * "reattach-held-sub" attaches the last used one again (reuse before release). */
struct pooled { struct wl_buffer *buffer; int busy, index; };
static struct pooled g_pool[4];
static int g_pool_n, g_pool_last = -1, g_pool_w, g_pool_h;
static void pool_released(void *data, struct wl_buffer *buffer) {
  struct pooled *p = data;
  (void)buffer;
  p->busy = 0;
  emit("\"ev\":\"pool-release\",\"i\":%d", p->index);
}
static const struct wl_buffer_listener pool_listener = {pool_released};
static struct wl_buffer *make_dmabuf(int w, int h, uint32_t argb) {
  const int stride = w * 4;
  const size_t size = ((size_t)stride * (size_t)h + 4095) & ~(size_t)4095;
  int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  int mem = memfd_create("raw-pool", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int buf = -1;
  if (dev >= 0 && mem >= 0 && ftruncate(mem, (off_t)size) == 0) {
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0);
    if (px != MAP_FAILED) {
      for (size_t i = 0; i < (size_t)w * (size_t)h; ++i) px[i] = argb;
      munmap(px, size);
      if (fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
        struct udmabuf_create c = {.memfd = (uint32_t)mem, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = 0, .size = size};
        buf = ioctl(dev, UDMABUF_CREATE, &c);
      }
    }
  }
  if (mem >= 0) close(mem);
  if (dev >= 0) close(dev);
  if (buf < 0) return NULL;
  struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(g_conn.dmabuf);
  zwp_linux_buffer_params_v1_add(params, buf, 0, 0, (uint32_t)stride, 0, 0);
  struct wl_buffer *b = zwp_linux_buffer_params_v1_create_immed(params, w, h, 0x34325241 /* ARGB8888 */, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  close(buf);
  return b;
}
/* Commits sub-surface INDEX (optionally after attaching b) and then every
 * earlier sub-surface and the toplevel (synchronized sub-surfaces). */
static void commit_sub_chain(struct toplevel *t, int index, struct wl_buffer *b, int damage) {
  struct wl_surface *s = g_child[index];
  if (b) wl_surface_attach(s, b, 0, 0);
  if (damage) wl_surface_damage_buffer(s, 0, 0, g_pool_w > 0 ? g_pool_w : 1, g_pool_h > 0 ? g_pool_h : 1);
  wl_surface_commit(s);
  for (int k = index - 1; k >= 0; --k)
    if (g_child[k]) wl_surface_commit(g_child[k]);
  wl_surface_commit(t->surface);
}

static int step(char *line) {
  char *save = NULL;
  char *cmd = strtok_r(line, " \n", &save);
  if (!cmd) return 0;
  struct toplevel *t = g_tops > 0 ? &g_top[0] : NULL;
  char *a1 = strtok_r(NULL, " \n", &save);
  char *a2 = strtok_r(NULL, " \n", &save);
  char *a3 = strtok_r(NULL, " \n", &save);
  char *a4 = strtok_r(NULL, " \n", &save);
  if (!strcmp(cmd, "quit")) return 1;
  if (!t) {
  } else if (!strcmp(cmd, "popup") && a1 && a2 && a3 && a4) {
    char *a5p = strtok_r(NULL, " \n", &save);
    char *a6p = strtok_r(NULL, " \n", &save);
    make_popup(t, atoi(a1), atoi(a2), atoi(a3), atoi(a4), colour(a5p ? a5p : "cyan"), a6p && !strcmp(a6p, "grab"));
  } else if (!strcmp(cmd, "ti-create") && g_conn.text_input_manager && g_conn.seat) {
    if (!g_ti) {
      g_ti = zwp_text_input_manager_v3_get_text_input(g_conn.text_input_manager, g_conn.seat);
      zwp_text_input_v3_add_listener(g_ti, &ti_listener, NULL);
    }
  } else if (!strcmp(cmd, "ti-enable") && g_ti) {
    zwp_text_input_v3_enable(g_ti);
    zwp_text_input_v3_set_surrounding_text(g_ti, "Merhaba", 7, 7);
    zwp_text_input_v3_set_cursor_rectangle(g_ti, 10, 20, 2, 18);
    zwp_text_input_v3_set_content_type(g_ti, 0, a1 ? (uint32_t)atoi(a1) : 0);
    zwp_text_input_v3_commit(g_ti);
  } else if (!strcmp(cmd, "ti-disable") && g_ti) {
    zwp_text_input_v3_disable(g_ti);
    zwp_text_input_v3_commit(g_ti);
  } else if (!strcmp(cmd, "popup-destroy")) {
    destroy_popup();
  } else if (!strcmp(cmd, "dmabuf-attach") && a1) {
    attach_dmabuf(t, colour(a1));
  } else if (!strcmp(cmd, "sub-dmabuf-attach") && a1 && a2 && a3 && a4 && t) {
    /* Gecko's layout: web content as a dma-buf on a sub-surface (its
     * MozContainer) of the toplevel. */
    const int index = atoi(a1);
    if (index >= 0 && index < g_subs && g_child[index] &&
        attach_dmabuf_to(g_child[index], NULL, atoi(a2), atoi(a3), colour(a4)) == 0) {
      /* Synchronized sub-surfaces: commit every earlier sub-surface (a nested
       * one's parent is among them) and then the toplevel, so the cached state
       * is applied whatever the nesting. Commits without an attach change nothing. */
      for (int k = index - 1; k >= 0; --k)
        if (g_child[k]) wl_surface_commit(g_child[k]);
      wl_surface_commit(t->surface);
    }
  } else if (!strcmp(cmd, "attach") && a1) {
    attach_new(t, t->width, t->height, colour(a1), 0);
  } else if (!strcmp(cmd, "commit")) {
    wl_surface_commit(t->surface);
  } else if (!strcmp(cmd, "destroy-buffer")) {
    /* The committed buffer and its pool object, client memory included. */
    free_buffer(&t->committed);
  } else if (!strcmp(cmd, "empty-selection") && g_conn.empty_manager && g_conn.seat) {
    if (!g_conn.empty_device) {
      g_conn.empty_device = wl_data_device_manager_get_data_device(g_conn.empty_manager, g_conn.seat);
      wl_data_device_add_listener(g_conn.empty_device, &device_listener, NULL);
    }
    wl_data_device_set_selection(g_conn.empty_device, NULL, 0);
  } else if (!strcmp(cmd, "copy") && a1 && g_conn.empty_manager && g_conn.seat) {
    if (!g_conn.empty_device) {
      g_conn.empty_device = wl_data_device_manager_get_data_device(g_conn.empty_manager, g_conn.seat);
      wl_data_device_add_listener(g_conn.empty_device, &device_listener, NULL);
    }
    snprintf(g_copy_text, sizeof g_copy_text, "%s", a1);
    struct wl_data_source *source = wl_data_device_manager_create_data_source(g_conn.empty_manager);
    wl_data_source_add_listener(source, &source_listener, g_copy_text);
    wl_data_source_offer(source, "text/plain;charset=utf-8");
    wl_data_source_offer(source, "application/x-secret"); /* never read: not allow-listed */
    wl_data_device_set_selection(g_conn.empty_device, source, 0);
  } else if (!strcmp(cmd, "paste")) {
    /* Reads the offered selection as UTF-8 text ("pasted"), or "paste-none". */
    if (!g_selection_offer) {
      emit("\"ev\":\"paste-none\"");
    } else {
      int fds[2];
      if (pipe(fds) == 0) {
        wl_data_offer_receive(g_selection_offer, a1 ? a1 : "text/plain;charset=utf-8", fds[1]);
        close(fds[1]);
        wl_display_roundtrip(g_conn.display);
        char text[512];
        size_t have = 0;
        struct pollfd pf = {fds[0], POLLIN, 0};
        while (have < sizeof text - 1 && poll(&pf, 1, 2000) > 0) {
          const ssize_t n = read(fds[0], text + have, sizeof text - 1 - have);
          if (n <= 0) break;
          have += (size_t)n;
        }
        text[have] = 0;
        close(fds[0]);
        emit("\"ev\":\"pasted\",\"text\":\"%s\",\"bytes\":%zu", text, have);
      }
    }
  } else if (!strcmp(cmd, "data-source") && g_conn.empty_manager) {
    wl_data_device_manager_create_data_source(g_conn.empty_manager);
  } else if (!strcmp(cmd, "start-drag") && g_conn.empty_device) {
    wl_data_device_start_drag(g_conn.empty_device, NULL, t->surface, NULL, 0);
  } else if (!strcmp(cmd, "source-selection") && g_conn.empty_manager && g_conn.empty_device) {
    struct wl_data_source *source = wl_data_device_manager_create_data_source(g_conn.empty_manager);
    wl_data_source_add_listener(source, &source_listener, NULL);
    wl_data_source_offer(source, "text/plain");
    wl_data_device_set_selection(g_conn.empty_device, source, 0);
  } else if (!strcmp(cmd, "many-data-sources") && g_conn.empty_manager) {
    for (int i = 0; i < 17; ++i) wl_data_device_manager_create_data_source(g_conn.empty_manager);
  } else if (!strcmp(cmd, "ack") && t->held_serial) {
    xdg_surface_ack_configure(t->xdg, t->held_serial);
    t->held_serial = 0;
    const int w = t->pending_w > 0 ? t->pending_w : t->width, h = t->pending_h > 0 ? t->pending_h : t->height;
    attach_new(t, w, h, t->argb, 1);
  } else if (!strcmp(cmd, "spam-commits") && a1) {
    /* Commits of the current buffer, never acking the held page configure. */
    for (int i = 0; i < atoi(a1) && t->committed.buffer; ++i) {
      wl_surface_attach(t->surface, t->committed.buffer, 0, 0);
      wl_surface_damage_buffer(t->surface, 0, 0, 1, 1);
      wl_surface_commit(t->surface);
      if (i % 16 == 15) wl_display_flush(g_conn.display);
    }
  } else if (!strcmp(cmd, "many-seats") && g_conn.seat_name) {
    for (int i = 0; i < 9; ++i) wl_registry_bind(g_conn.registry, g_conn.seat_name, &wl_seat_interface, 1);
  } else if (!strcmp(cmd, "many-keyboards") && g_conn.seat) {
    for (int i = 0; i < 9; ++i) wl_seat_get_keyboard(g_conn.seat);
  } else if (!strcmp(cmd, "many-touches") && g_conn.seat) {
    for (int i = 0; i < 5; ++i) wl_seat_get_touch(g_conn.seat);
  } else if ((!strcmp(cmd, "kde-churn") || !strcmp(cmd, "kde-live") || !strcmp(cmd, "kde-twice")) && g_conn.kde_name && a1) {
    /* kde-churn N: N times surface + decoration, then the surface destroyed
     * (the decoration stays, inert); kde-live N: N live decorations, one per
     * surface; kde-twice: two decorations for one surface. */
    struct wl_proxy *manager = wl_registry_bind(g_conn.registry, g_conn.kde_name, &kde_manager_iface, 1);
    const int n = atoi(a1);
    for (int i = 0; i < n; ++i) {
      struct wl_surface *s = wl_compositor_create_surface(g_conn.compositor);
      kde_create(manager, s);
      if (!strcmp(cmd, "kde-twice")) kde_create(manager, s);
      if (!strcmp(cmd, "kde-churn")) wl_surface_destroy(s);
      if (i % 16 == 15) wl_display_flush(g_conn.display);
    }
  } else if (!strcmp(cmd, "many-kde-managers") && g_conn.kde_name) {
    for (int i = 0; i < 5; ++i) wl_registry_bind(g_conn.registry, g_conn.kde_name, &kde_manager_iface, 1);
  } else if (!strcmp(cmd, "toplevel-late") && a1 && a2 && g_tops < 4) {
    /* toplevel-late "DNG-HOST" TAG:COLOUR: one more toplevel, titled at once,
     * acking configures but attaching no buffer until "attach-late". */
    char spec[160];
    snprintf(spec, sizeof spec, "%s %s", a1, a2);
    make_toplevel(&g_top[g_tops], spec, g_tops);
    g_top[g_tops].no_buffer = 1;
    ++g_tops;
  } else if (!strcmp(cmd, "attach-late") && g_tops > 1) {
    struct toplevel *late = &g_top[g_tops - 1];
    late->no_buffer = 0;
    attach_new(late, late->width > 0 ? late->width : 200, late->height > 0 ? late->height : 150, late->argb, 1);
  } else if (!strcmp(cmd, "dnd-accept") && a1) {
    snprintf(g_accept_mime, sizeof g_accept_mime, "%s", a1);
    if (!g_conn.empty_device && g_conn.empty_manager && g_conn.seat) {
      g_conn.empty_device = wl_data_device_manager_get_data_device(g_conn.empty_manager, g_conn.seat);
      wl_data_device_add_listener(g_conn.empty_device, &device_listener, NULL);
    }
  } else if (!strcmp(cmd, "dnd-early-read")) {
    /* Tries to read the drag offer before any drop. */
    char text[256] = "";
    const size_t n = g_drag_offer ? read_offer(g_conn.display, g_drag_offer, g_accept_mime, text, sizeof text) : 0;
    emit("\"ev\":\"dnd-early\",\"bytes\":%zu", n);
  } else if (!strcmp(cmd, "drag-text") && a1 && g_conn.empty_manager && g_conn.seat) {
    /* A drag of TEXT from the first toplevel (served by this client). */
    if (!g_conn.empty_device) {
      g_conn.empty_device = wl_data_device_manager_get_data_device(g_conn.empty_manager, g_conn.seat);
      wl_data_device_add_listener(g_conn.empty_device, &device_listener, NULL);
    }
    snprintf(g_copy_text, sizeof g_copy_text, "%s", a1);
    struct wl_data_source *source = wl_data_device_manager_create_data_source(g_conn.empty_manager);
    wl_data_source_add_listener(source, &source_listener, g_copy_text);
    wl_data_source_offer(source, "text/plain;charset=utf-8");
    wl_data_source_offer(source, "application/x-secret"); /* never exported: not allow-listed */
    wl_data_device_start_drag(g_conn.empty_device, source, t->surface, NULL, 0);
  } else if (!strcmp(cmd, "drag-with-source") && g_conn.empty_manager && g_conn.empty_device) {
    struct wl_data_source *source = wl_data_device_manager_create_data_source(g_conn.empty_manager);
    wl_data_source_add_listener(source, &source_listener, NULL);
    wl_data_source_offer(source, "text/plain");
    struct wl_surface *icon = wl_compositor_create_surface(g_conn.compositor);
    wl_data_device_start_drag(g_conn.empty_device, source, t->surface, icon, 0);
  } else if (!strcmp(cmd, "many-data-devices") && g_conn.empty_manager && g_conn.seat) {
    for (int i = 0; i < 9; ++i) wl_data_device_manager_get_data_device(g_conn.empty_manager, g_conn.seat);
  } else if (!strcmp(cmd, "seal-auto") && a1) {
    /* seal-auto on DOCUMENT | off */
    g_seal_auto = !strcmp(a1, "on");
    g_seal_auto_document = a2 ? strtoull(a2, NULL, 10) : 0;
  } else if (!strcmp(cmd, "pool-sub") && a1 && a2 && a3 && g_conn.dmabuf) {
    /* pool-sub N W H: N (<=4) dma-bufs of W x H for the swapchain steps. */
    const int n = atoi(a1);
    g_pool_w = atoi(a2); g_pool_h = atoi(a3);
    for (g_pool_n = 0; g_pool_n < n && g_pool_n < 4; ++g_pool_n) {
      g_pool[g_pool_n].buffer = make_dmabuf(g_pool_w, g_pool_h, 0xffff0000u);
      g_pool[g_pool_n].busy = 0;
      g_pool[g_pool_n].index = g_pool_n;
      if (!g_pool[g_pool_n].buffer) { emit("\"ev\":\"dmabuf-unavailable\""); break; }
      wl_buffer_add_listener(g_pool[g_pool_n].buffer, &pool_listener, &g_pool[g_pool_n]);
    }
  } else if (!strcmp(cmd, "swap-sub") && a1 && t) {
    /* swap-sub INDEX: attach the next free pooled buffer (Mesa-like). */
    const int index = atoi(a1);
    int pick = -1;
    for (int k = 1; k <= g_pool_n && pick < 0; ++k) {
      const int i = (g_pool_last + k) % g_pool_n;
      if (!g_pool[i].busy) pick = i;
    }
    if (pick < 0 || index < 0 || index >= g_subs || !g_child[index]) {
      emit("\"ev\":\"swap-none-free\"");
    } else {
      g_pool[pick].busy = 1;
      g_pool_last = pick;
      commit_sub_chain(t, index, g_pool[pick].buffer, 1);
      emit("\"ev\":\"swapped\",\"i\":%d", pick);
    }
  } else if (!strcmp(cmd, "reattach-held-sub") && a1 && t) {
    /* reattach-held-sub INDEX: the last used pooled buffer again, without
     * waiting for its release (a relabel attempt). */
    const int index = atoi(a1);
    if (g_pool_last >= 0 && index >= 0 && index < g_subs && g_child[index]) {
      g_pool[g_pool_last].busy = 1;
      commit_sub_chain(t, index, g_pool[g_pool_last].buffer, 1);
      emit("\"ev\":\"reattached\",\"i\":%d", g_pool_last);
    }
  } else if (!strcmp(cmd, "recommit-sub") && a1 && a2 && t) {
    /* recommit-sub INDEX DAMAGE(0|1): commit without attach (Gecko's frame
     * callback / region commits), with or without damage. */
    const int index = atoi(a1);
    if (index >= 0 && index < g_subs && g_child[index]) commit_sub_chain(t, index, NULL, atoi(a2));
  } else if (!strcmp(cmd, "opaque-sub") && a1 && a2 && a3 && t) {
    /* opaque-sub INDEX W H: wl_surface.set_opaque_region(0,0,W,H) on
     * sub-surface INDEX, applied with the parents' commits (sync mode). */
    const int index = atoi(a1);
    if (index >= 0 && index < g_subs && g_child[index]) {
      struct wl_region *region = wl_compositor_create_region(g_conn.compositor);
      wl_region_add(region, 0, 0, atoi(a2), atoi(a3));
      wl_surface_set_opaque_region(g_child[index], region);
      wl_region_destroy(region);
      wl_surface_commit(g_child[index]);
      for (int k = index - 1; k >= 0; --k)
        if (g_child[k]) wl_surface_commit(g_child[k]);
      wl_surface_commit(t->surface);
    }
  } else if (!strcmp(cmd, "seal-next") && a1 && a2 && a3 && a4 && t) {
    /* seal-next INDEX W H DOCUMENT [FRAME]: protocol v2 seal_next_commit on
     * sub-surface INDEX (-1: the toplevel), sent now, before any attach --
     * like Gecko's EGL path, where eglSwapBuffers attaches and commits. */
    char *a5 = strtok_r(NULL, " \n", &save);
    const int index = atoi(a1);
    struct wl_surface *s = index < 0 ? t->surface : (index < g_subs ? g_child[index] : NULL);
    const uint64_t doc = strtoull(a4, NULL, 10);
    const uint64_t frame = a5 ? strtoull(a5, NULL, 10) : ++g_seal_counter;
    if (!g_conn.seal || g_conn.seal_version < 2 || !s) {
      emit("\"ev\":\"seal-next-unavailable\"");
    } else {
      dng_frame_seal_manager_v1_seal_next_commit(g_conn.seal, s, (uint32_t)atoi(a2), (uint32_t)atoi(a3),
                                                 (uint32_t)(doc >> 32), (uint32_t)doc, (uint32_t)(frame >> 32),
                                                 (uint32_t)frame);
    }
  } else if (!strcmp(cmd, "seal") && a1 && a2) {
    g_seal_pending = 1;
    g_seal_w = atoi(a1);
    g_seal_h = atoi(a2);
    /* seal W H DOCUMENT [FRAME] */
    g_seal_document = a3 ? strtoull(a3, NULL, 10) : 0;
    g_seal_frame = a4 ? strtoull(a4, NULL, 10) : ++g_seal_counter;
  } else if (!strcmp(cmd, "color") && a1) {
    t->argb = colour(a1);
    attach_new(t, t->width, t->height, t->argb, 1);
  } else if (!strcmp(cmd, "buffer-scale") && a1) {
    g_buffer_scale = atoi(a1);
    wl_surface_set_buffer_scale(t->surface, g_buffer_scale);
    wl_surface_commit(t->surface);
  } else if ((!strcmp(cmd, "damage") || !strcmp(cmd, "damage-surface")) && a1 && a2 && a3 && a4) {
    const int x = atoi(a1), y = atoi(a2), w = atoi(a3), h = atoi(a4);
    const int scale = !strcmp(cmd, "damage-surface") ? g_buffer_scale : 1;
    /* Change undamaged bytes too: they must never overwrite the owned
     * snapshot. No pool resize, truncation or invalid memory access. */
    uint32_t *px = t->committed.data;
    if (px) {
      if (g_buffer_scale == 1)
        for (size_t i = 0; i < t->committed.size / 4; ++i) px[i] = colour("blue");
      for (int row = y < 0 ? 0 : y * scale; row < (y + h) * scale && row < t->height; ++row)
        for (int col = x < 0 ? 0 : x * scale; col < (x + w) * scale && col < t->width; ++col)
          px[row * t->width + col] = colour("green");
      if (!strcmp(cmd, "damage")) wl_surface_damage_buffer(t->surface, x, y, w, h);
      else wl_surface_damage(t->surface, x, y, w, h);
      wl_surface_commit(t->surface);
    }
  } else if ((!strcmp(cmd, "cropped-init") || !strcmp(cmd, "old-scene")) && a1 && a2 && a3 && a4) {
    const int w=atoi(a1),h=atoi(a2),cw=atoi(a3),ch=atoi(a4);
    struct buffer b;
    if(w>0 && h>0 && cw>0 && ch>0 && cw<=w && ch<=h &&
       make_buffer(&g_conn,w,h,colour("white"),&b)==0) {
      uint32_t *px=b.data;
      for(int y=0;y<ch;y++)for(int x=0;x<cw;x++)px[y*w+x]=colour("red");
      if(!t->viewport)t->viewport=wp_viewporter_get_viewport(g_conn.viewporter,t->surface);
      if(!strcmp(cmd,"old-scene")) {
        wp_viewport_set_source(t->viewport,wl_fixed_from_int(-1),wl_fixed_from_int(-1),wl_fixed_from_int(-1),wl_fixed_from_int(-1));
        wp_viewport_set_destination(t->viewport,-1,-1);
      } else {
        wp_viewport_set_source(t->viewport,0,0,wl_fixed_from_int(cw),wl_fixed_from_int(ch));
        wp_viewport_set_destination(t->viewport,cw,ch);
      }
      wl_surface_attach(t->surface,b.buffer,0,0);wl_surface_damage_buffer(t->surface,0,0,w,h);wl_surface_commit(t->surface);
      t->committed=b;t->width=w;t->height=h;
    }
  } else if (!strcmp(cmd, "cropped-outside") && a1 && a2) {
    const int cw=atoi(a1),ch=atoi(a2),w=t->width,h=t->height;
    struct buffer b;
    if(cw>0 && ch>0 && cw<w && ch<h && make_buffer(&g_conn,w,h,colour("red"),&b)==0) {
      wl_surface_attach(t->surface,b.buffer,0,0);
      wl_surface_damage_buffer(t->surface,cw,0,w-cw,h);
      wl_surface_damage_buffer(t->surface,0,ch,cw,h-ch);
      wl_surface_commit(t->surface);t->committed=b;
    }
  } else if (!strcmp(cmd, "commit-size") && a1 && a2 && a3) {
    attach_new(t, atoi(a1), atoi(a2), colour(a3), 1);
  } else if (!strcmp(cmd, "commit-raw") && a1 && a2 && a3 && a4) {
    char *a5 = strtok_r(NULL, " \n", &save);
    struct buffer b;
    const int w = atoi(a1), h = atoi(a2), stride = atoi(a3);
    if (a5 && make_buffer_raw(&g_conn, w, h, stride, (uint32_t)strtoul(a4, NULL, 10), colour(a5), &b) == 0) {
      wl_surface_attach(t->surface, b.buffer, 0, 0);
      wl_surface_damage_buffer(t->surface, 0, 0, w, h);
      wl_surface_commit(t->surface);
    }
  } else if (!strcmp(cmd, "retitle") && a1 && a2) {
    const int i = atoi(a1);
    if (i >= 0 && i < g_tops) xdg_toplevel_set_title(g_top[i].top, a2);
  } else if ((!strcmp(cmd, "sub-size") || !strcmp(cmd, "sub-cached-size")) && a1 && a2 && a3 && a4) {
    const int index = atoi(a1), w = atoi(a2), h = atoi(a3);
    struct buffer b;
    if (index >= 0 && index < g_subs && g_child[index] && w > 0 && h > 0 &&
        make_buffer(&g_conn, w, h, colour(a4), &b) == 0) {
      wl_surface_attach(g_child[index], b.buffer, 0, 0);
      maybe_seal(g_child[index], b.buffer);
      wl_surface_damage_buffer(g_child[index], 0, 0, w, h);
      wl_surface_commit(g_child[index]);
      if (!strcmp(cmd, "sub-size")) wl_surface_commit(t->surface);
    }
  } else if (!strcmp(cmd, "destroy-subsurface")) {
    if (g_subs > 0 && g_sub[0]) wl_subsurface_destroy(g_sub[0]);
    if (g_subs > 0) g_sub[0] = NULL;
    wl_surface_commit(t->surface);
  } else if (!strcmp(cmd, "viewport-dest") && a1 && a2) {
    if (!t->viewport && g_conn.viewporter) t->viewport = wp_viewporter_get_viewport(g_conn.viewporter, t->surface);
    if (t->viewport) wp_viewport_set_destination(t->viewport, atoi(a1), atoi(a2));
    wl_surface_commit(t->surface);
  } else if (!strcmp(cmd, "viewport-src") && a1 && a2 && a3 && a4) {
    if (!t->viewport && g_conn.viewporter) t->viewport = wp_viewporter_get_viewport(g_conn.viewporter, t->surface);
    if (t->viewport)
      wp_viewport_set_source(t->viewport, wl_fixed_from_double(fixed_arg(a1)), wl_fixed_from_double(fixed_arg(a2)),
                             wl_fixed_from_double(fixed_arg(a3)), wl_fixed_from_double(fixed_arg(a4)));
    wl_surface_commit(t->surface);
  } else if (!strcmp(cmd, "fractional-cycle") && g_conn.fractional) {
    /* A surface dies before its fractional-scale object; a new surface
     * then gets its own object (no "already exists" error). */
    struct wl_surface *s1 = wl_compositor_create_surface(g_conn.compositor);
    struct wp_fractional_scale_v1 *f1 = wp_fractional_scale_manager_v1_get_fractional_scale(g_conn.fractional, s1);
    wp_fractional_scale_v1_add_listener(f1, &frac_listener, NULL);
    wl_display_roundtrip(g_conn.display);
    wl_surface_destroy(s1);
    struct wl_surface *s2 = wl_compositor_create_surface(g_conn.compositor);
    struct wp_fractional_scale_v1 *f2 = wp_fractional_scale_manager_v1_get_fractional_scale(g_conn.fractional, s2);
    wp_fractional_scale_v1_add_listener(f2, &frac_listener, NULL);
    wl_display_roundtrip(g_conn.display);
    wp_fractional_scale_v1_destroy(f1);
    wp_fractional_scale_v1_destroy(f2);
    wl_surface_destroy(s2);
  }
  const int rc = wl_display_roundtrip(g_conn.display);
  emit("\"ev\":\"step\",\"name\":\"%s\",\"ok\":%s", cmd, rc >= 0 ? "true" : "false");
  return rc < 0 ? -1 : 0;
}

int main(int argc, char **argv) {
  const struct rlimit no_core = {0, 0};
  setrlimit(RLIMIT_CORE, &no_core); /* a test client never writes a core file */
  const char *out = NULL;
  const char *tops[4];
  int ntops = 0, surfaces = 0, connections = 1, registry_only = 0;
  const char *sub_specs[8];
  int nsubs = 0;
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    else if (!strcmp(argv[i], "--toplevel") && i + 1 < argc && ntops < 4) tops[ntops++] = argv[++i];
    else if (!strcmp(argv[i], "--subsurface") && i + 1 < argc && nsubs < 8) sub_specs[nsubs++] = argv[++i];
    else if (!strcmp(argv[i], "--keyboard")) g_want_keyboard = 1;
    else if (!strcmp(argv[i], "--hold-ack")) g_hold_ack = 1;
    else if (!strcmp(argv[i], "--surfaces") && i + 1 < argc) surfaces = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--connections") && i + 1 < argc) connections = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--registry-only")) registry_only = 1;
  }
  if (out) g_out = fopen(out, "a");
  char line[256];
  if (!fgets(line, sizeof line, stdin)) return 3; /* "go" */
  emit("\"ev\":\"start\",\"ppid\":%ld", (long)getppid());

  if (connect_one(&g_conn, 0) != 0) return 0;
  for (int k = 1; k < connections; ++k) {
    struct conn *extra = calloc(1, sizeof *extra);
    if (extra) connect_one(extra, k); /* kept open (or already refused) */
  }
  if (!registry_only) {
    if (!g_conn.compositor || !g_conn.shm || !g_conn.wm) {
      emit("\"ev\":\"missing-globals\"");
    } else {
      for (int i = 0; i < surfaces; ++i) wl_compositor_create_surface(g_conn.compositor);
      for (int i = 0; i < ntops; ++i) make_toplevel(&g_top[i], tops[i], i);
      g_tops = ntops;
      for (int k = 0; k < nsubs && g_tops > 0 && g_conn.subcompositor; ++k) {
        int parent = -1, x = 0, y = 0, w = 0, h = 0;
        char name[32] = "magenta";
        const char *spec = sub_specs[k];
        const char *at = strchr(spec, '@');
        if (at) {
          parent = atoi(spec);
          spec = at + 1;
        }
        sscanf(spec, "%d,%d,%d,%d:%31s", &x, &y, &w, &h, name);
        struct wl_surface *parent_surface =
            parent >= 0 && parent < k && g_child[parent] ? g_child[parent] : g_top[0].surface;
        g_child[k] = wl_compositor_create_surface(g_conn.compositor);
        g_sub[k] = wl_subcompositor_get_subsurface(g_conn.subcompositor, g_child[k], parent_surface);
        wl_subsurface_set_position(g_sub[k], x, y);
        struct buffer b;
        if (make_buffer(&g_conn, w, h, colour(name), &b) == 0) {
          wl_surface_attach(g_child[k], b.buffer, 0, 0);
          wl_surface_damage_buffer(g_child[k], 0, 0, w, h);
          wl_surface_commit(g_child[k]); /* cached until the parent commits */
        }
        g_subs = k + 1;
      }
      /* Nested sub-surfaces: commit the inner parents too (sync mode). */
      for (int k = 0; k < g_subs; ++k) wl_surface_commit(g_child[k]);
    }
  }
  if (wl_display_roundtrip(g_conn.display) < 0) {
    report_error(g_conn.display, 0);
    return 0;
  }
  emit("\"ev\":\"ready\"");

  struct wl_display *d = g_conn.display;
  char buf[1024];
  size_t have = 0;
  for (;;) {
    while (wl_display_prepare_read(d) != 0)
      if (wl_display_dispatch_pending(d) < 0) goto broken;
    if (wl_display_flush(d) < 0 && errno != EAGAIN) {
      wl_display_cancel_read(d);
      goto broken;
    }
    struct pollfd fds[2] = {{wl_display_get_fd(d), POLLIN, 0}, {0, POLLIN, 0}};
    if (poll(fds, 2, -1) < 0) {
      wl_display_cancel_read(d);
      if (errno == EINTR) continue;
      goto broken;
    }
    if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      if (wl_display_read_events(d) < 0) goto broken;
    } else {
      wl_display_cancel_read(d);
    }
    if (wl_display_dispatch_pending(d) < 0) goto broken;
    if (g_drop_pending) handle_drop(d);
    if (fds[1].revents & (POLLIN | POLLHUP)) {
      const ssize_t n = read(0, buf + have, sizeof buf - 1 - have);
      if (n <= 0) break; /* the test closed stdin: done */
      have += (size_t)n;
      buf[have] = 0;
      char *nl;
      while ((nl = memchr(buf, '\n', have))) {
        *nl = 0;
        char cmd[sizeof buf];
        memcpy(cmd, buf, (size_t)(nl - buf) + 1);
        const size_t used = (size_t)(nl - buf) + 1;
        memmove(buf, nl + 1, have - used);
        have -= used;
        const int r = step(cmd);
        if (r > 0) goto done;
        if (r < 0) goto broken;
      }
    }
  }
done:
  emit("\"ev\":\"exit\"");
  wl_display_disconnect(d);
  return 0;
broken:
  report_error(d, 0);
  return 0;
}
