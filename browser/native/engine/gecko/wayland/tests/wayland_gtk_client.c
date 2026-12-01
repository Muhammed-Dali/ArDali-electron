/* Engine-free GTK3 stand-in for the Gecko host's display window.
 *
 * Connects only to the endpoint in WAYLAND_DISPLAY (the private compositor
 * of the suite), after the parent registered its PID ("go" on stdin). No
 * Gecko, network, portal or personal profile access; the clipboard text it
 * may set is a fixed marker that must never leave this client.
 *
 * What it mimics of the Gecko host (widget/gtk, Firefox 153 ESR):
 *   - a GtkWindow with a 1280x800 default size (display.xhtml), decorated
 *     (Gecko decides CSD with gdk_wayland_display_prefers_ssd()), whose
 *     title becomes "DNG-HOST <tag>" only after it was shown (--late-title);
 *   - --gecko-seat: nsWaylandDisplay binds its OWN wl_seat (version up to 8)
 *     and creates its own wl_pointer and wl_keyboard next to GDK's, for the
 *     keymap, key-repeat state and the last input serial;
 *   - --clipboard-on-key: Ctrl+C-like: sets the CLIPBOARD selection from a
 *     key press (GTK creates a wl_data_source and calls set_selection);
 *   - --cursor: a non-default cursor on the content (wl_pointer.set_cursor);
 *   - --animate: redraws every frame-clock tick (frame-callback driven);
 *   - --quit-on-key: q destroys the window and the client exits normally.
 *
 * Records one JSON object per line in --out: configure, size, scale, state,
 * active, focus, paint, key, button, motion, scroll, gecko-kbd-*,
 * gecko-ptr-*, clipboard. */
#include <gdk/gdkwayland.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

static FILE *out;
static int paints;
static GtkWidget *window, *area;
static const char *final_title;
static int clipboard_on_key, quit_on_key;

#define EMIT(...)                   \
  do {                              \
    fprintf(out, __VA_ARGS__);      \
    fputc('\n', out);               \
    fflush(out);                    \
  } while (0)

static gboolean draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
  (void)data;
  const int w = gtk_widget_get_allocated_width(widget), h = gtk_widget_get_allocated_height(widget);
  cairo_set_source_rgb(cr, 1, 0, 0); cairo_paint(cr);
  cairo_set_source_rgb(cr, 0, 1, 0); cairo_rectangle(cr, w / 2, 0, w - w / 2, h / 2); cairo_fill(cr);
  cairo_set_source_rgb(cr, 0, 0, 1); cairo_rectangle(cr, 0, h / 2, w / 2, h - h / 2); cairo_fill(cr);
  cairo_set_source_rgb(cr, 1, 1, 0); cairo_rectangle(cr, w / 2, h / 2, w - w / 2, h - h / 2); cairo_fill(cr);
  EMIT("{\"ev\":\"paint\",\"n\":%d,\"w\":%d,\"h\":%d,\"scale\":%d}", ++paints, w, h,
       gtk_widget_get_scale_factor(widget));
  return FALSE;
}

static gboolean tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
  (void)clock; (void)data;
  gtk_widget_queue_draw(widget);
  return G_SOURCE_CONTINUE;
}

static gboolean on_configure(GtkWidget *widget, GdkEventConfigure *event, gpointer data) {
  (void)widget; (void)data;
  EMIT("{\"ev\":\"configure\",\"w\":%d,\"h\":%d}", event->width, event->height);
  return FALSE;
}

static void on_size(GtkWidget *widget, GdkRectangle *allocation, gpointer data) {
  (void)widget; (void)data;
  EMIT("{\"ev\":\"size\",\"w\":%d,\"h\":%d}", allocation->width, allocation->height);
}

static void on_scale(GObject *object, GParamSpec *spec, gpointer data) {
  (void)spec; (void)data;
  EMIT("{\"ev\":\"scale\",\"scale\":%d}", gtk_widget_get_scale_factor(GTK_WIDGET(object)));
}

static void on_active(GObject *object, GParamSpec *spec, gpointer data) {
  (void)spec; (void)data;
  EMIT("{\"ev\":\"active\",\"active\":%s}", gtk_window_is_active(GTK_WINDOW(object)) ? "true" : "false");
}

static gboolean on_state(GtkWidget *widget, GdkEventWindowState *event, gpointer data) {
  (void)widget; (void)data;
  const GdkWindowState s = event->new_window_state;
  EMIT("{\"ev\":\"state\",\"maximized\":%s,\"focused\":%s,\"tiled\":%s,\"fullscreen\":%s}",
       (s & GDK_WINDOW_STATE_MAXIMIZED) ? "true" : "false", (s & GDK_WINDOW_STATE_FOCUSED) ? "true" : "false",
       (s & GDK_WINDOW_STATE_TILED) ? "true" : "false", (s & GDK_WINDOW_STATE_FULLSCREEN) ? "true" : "false");
  return FALSE;
}

static gboolean on_key(GtkWidget *widget, GdkEventKey *event, gpointer data) {
  (void)widget; (void)data;
  const int press = event->type == GDK_KEY_PRESS;
  EMIT("{\"ev\":\"key\",\"key\":%u,\"type\":\"%s\",\"state\":%u,\"code\":%u}", event->keyval,
       press ? "press" : "release", event->state, event->hardware_keycode);
  if (press && clipboard_on_key && event->keyval == GDK_KEY_c) {
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), "dng-clipboard-marker", -1);
    EMIT("{\"ev\":\"clipboard\",\"set\":true}");
  }
  if (press && quit_on_key && event->keyval == GDK_KEY_q) gtk_widget_destroy(window);  /* the window closes itself */
  return TRUE;
}

static gboolean on_focus(GtkWidget *widget, GdkEventFocus *event, gpointer data) {
  (void)widget;
  EMIT("{\"ev\":\"focus\",\"target\":\"%s\",\"in\":%s}", (const char *)data, event->in ? "true" : "false");
  return FALSE;
}

static gboolean on_button(GtkWidget *widget, GdkEventButton *event, gpointer data) {
  (void)widget; (void)data;
  if (event->type != GDK_BUTTON_PRESS && event->type != GDK_BUTTON_RELEASE) return FALSE;
  EMIT("{\"ev\":\"button\",\"type\":\"%s\",\"button\":%u,\"x\":%.2f,\"y\":%.2f}",
       event->type == GDK_BUTTON_PRESS ? "press" : "release", event->button, event->x, event->y);
  return TRUE;
}

static gboolean on_motion(GtkWidget *widget, GdkEventMotion *event, gpointer data) {
  (void)widget; (void)data;
  EMIT("{\"ev\":\"motion\",\"x\":%.2f,\"y\":%.2f}", event->x, event->y);
  return TRUE;
}

static gboolean on_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer data) {
  (void)widget; (void)data;
  double dx = 0, dy = 0;
  if (event->direction == GDK_SCROLL_SMOOTH) gdk_event_get_scroll_deltas((GdkEvent *)event, &dx, &dy);
  else if (event->direction == GDK_SCROLL_UP) dy = -1;
  else if (event->direction == GDK_SCROLL_DOWN) dy = 1;
  else if (event->direction == GDK_SCROLL_LEFT) dx = -1;
  else if (event->direction == GDK_SCROLL_RIGHT) dx = 1;
  EMIT("{\"ev\":\"scroll\",\"dx\":%.3f,\"dy\":%.3f,\"x\":%.2f,\"y\":%.2f}", dx, dy, event->x, event->y);
  return TRUE;
}

static gboolean set_final_title(gpointer data) {
  (void)data;
  gtk_window_set_title(GTK_WINDOW(window), final_title);
  EMIT("{\"ev\":\"title\",\"late\":true}");
  return G_SOURCE_REMOVE;
}

/* --- the Gecko-like second seat binding (nsWaylandDisplay) --------------- */
static void gk_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
  (void)d; (void)k;
  close(fd);
  EMIT("{\"ev\":\"gecko-kbd-keymap\",\"format\":%u,\"size\":%u}", format, size);
}
static void gk_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
  (void)d; (void)k; (void)serial; (void)s;
  EMIT("{\"ev\":\"gecko-kbd-enter\",\"count\":%zu}", keys->size / sizeof(uint32_t));
}
static void gk_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
  (void)d; (void)k; (void)serial; (void)s;
  EMIT("{\"ev\":\"gecko-kbd-leave\"}");
}
static void gk_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
  (void)d; (void)k; (void)serial; (void)time;
  EMIT("{\"ev\":\"gecko-kbd-key\",\"key\":%u,\"state\":%u}", key, state);
}
static void gk_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock,
                    uint32_t group) {
  (void)d; (void)k; (void)serial;
  EMIT("{\"ev\":\"gecko-kbd-modifiers\",\"depressed\":%u,\"latched\":%u,\"locked\":%u,\"group\":%u}", dep, lat,
       lock, group);
}
static void gk_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {
  (void)d; (void)k;
  EMIT("{\"ev\":\"gecko-kbd-repeat\",\"rate\":%d,\"delay\":%d}", rate, delay);
}
static const struct wl_keyboard_listener gk_listener = {gk_keymap, gk_enter, gk_leave, gk_key, gk_mods, gk_repeat};

static void gp_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
  (void)d; (void)p; (void)serial; (void)s;
  EMIT("{\"ev\":\"gecko-ptr-enter\",\"x\":%.2f,\"y\":%.2f}", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void gp_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
  (void)d; (void)p; (void)serial; (void)s;
  EMIT("{\"ev\":\"gecko-ptr-leave\"}");
}
static void gp_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
  (void)d; (void)p; (void)t; (void)x; (void)y;
}
static void gp_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
  (void)d; (void)p; (void)serial; (void)t;
  EMIT("{\"ev\":\"gecko-ptr-button\",\"button\":%u,\"state\":%u}", button, state);
}
static void gp_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
  (void)d; (void)p; (void)t; (void)axis; (void)v;
}
static void gp_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void gp_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void gp_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void gp_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void gp_axis_value120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void gp_axis_relative(void *d, struct wl_pointer *p, uint32_t a, uint32_t r) { (void)d; (void)p; (void)a; (void)r; }
static void gp_warp(void *d, struct wl_pointer *p, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)x; (void)y; }
/* Positional on purpose: wl_pointer_listener grows with libwayland. */
static const struct wl_pointer_listener gp_listener = {gp_enter,       gp_leave,      gp_motion,
                                                      gp_button,      gp_axis,       gp_frame,
                                                      gp_axis_source, gp_axis_stop,  gp_axis_discrete,
                                                      gp_axis_value120, gp_axis_relative, gp_warp};

static struct wl_keyboard *gecko_keyboard;
static struct wl_pointer *gecko_pointer;
static void gs_caps(void *d, struct wl_seat *seat, uint32_t caps) {
  (void)d;
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !gecko_pointer) {
    gecko_pointer = wl_seat_get_pointer(seat);
    wl_pointer_add_listener(gecko_pointer, &gp_listener, NULL);
  }
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !gecko_keyboard) {
    gecko_keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(gecko_keyboard, &gk_listener, NULL);
  }
  EMIT("{\"ev\":\"gecko-seat-caps\",\"caps\":%u,\"version\":%u}", caps, wl_proxy_get_version((struct wl_proxy *)seat));
}
static void gs_name(void *d, struct wl_seat *seat, const char *name) { (void)d; (void)seat; (void)name; }
static const struct wl_seat_listener gs_listener = {gs_caps, gs_name};
static void gr_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
  (void)d;
  if (!strcmp(iface, "wl_seat") && version >= 3 && !gecko_keyboard) {
    struct wl_seat *seat = wl_registry_bind(reg, name, &wl_seat_interface, version < 8 ? version : 8);
    wl_seat_add_listener(seat, &gs_listener, NULL);
  }
}
static void gr_remove(void *d, struct wl_registry *reg, uint32_t name) { (void)d; (void)reg; (void)name; }
static const struct wl_registry_listener gr_listener = {gr_global, gr_remove};

int main(int argc, char **argv) {
  const char *path = NULL;
  int width = 1280, height = 800, late_title = 0, gecko_seat = 0, cursor = 0, animate = 0, no_titlebar_icons = 0;
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--title") && i + 1 < argc) final_title = argv[++i];
    else if (!strcmp(argv[i], "--out") && i + 1 < argc) path = argv[++i];
    else if (!strcmp(argv[i], "--default") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &width, &height);
    else if (!strcmp(argv[i], "--late-title")) late_title = 1;
    else if (!strcmp(argv[i], "--gecko-seat")) gecko_seat = 1;
    else if (!strcmp(argv[i], "--clipboard-on-key")) clipboard_on_key = 1;
    else if (!strcmp(argv[i], "--quit-on-key")) quit_on_key = 1;
    else if (!strcmp(argv[i], "--no-titlebar-icons")) no_titlebar_icons = 1;
    else if (!strcmp(argv[i], "--gtk-csd-0")) setenv("GTK_CSD", "0", 1);  /* what the Phase 2b launcher sets */
    else if (!strcmp(argv[i], "--cursor")) cursor = 1;
    else if (!strcmp(argv[i], "--animate")) animate = 1;
  }
  if (!final_title || !path) return 2;
  out = fopen(path, "a");
  if (!out) return 3;
  char line[32];
  if (!fgets(line, sizeof line, stdin)) return 4;
  if (!gtk_init_check(NULL, NULL)) return 5;
  GdkDisplay *display = gdk_display_get_default();
  if (no_titlebar_icons) g_object_set(gtk_settings_get_default(), "gtk-decoration-layout", ":", NULL);
  if (!GDK_IS_WAYLAND_DISPLAY(display)) return 6;
  if (gecko_seat) {
    struct wl_display *wl = gdk_wayland_display_get_wl_display(display);
    struct wl_registry *registry = wl_display_get_registry(wl);
    wl_registry_add_listener(registry, &gr_listener, NULL);
    wl_display_roundtrip(wl);
    wl_display_roundtrip(wl);
  }
  window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window), late_title ? "DaliNira Gecko Host" : final_title);
  gtk_window_set_default_size(GTK_WINDOW(window), width, height);
  gtk_widget_add_events(window, GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK | GDK_FOCUS_CHANGE_MASK |
                                    GDK_STRUCTURE_MASK);
  area = gtk_drawing_area_new();
  gtk_widget_set_can_focus(area, TRUE);
  gtk_widget_add_events(area, GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK | GDK_FOCUS_CHANGE_MASK |
                                  GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                  GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
  gtk_container_add(GTK_CONTAINER(window), area);
  gtk_widget_grab_focus(area);
  g_signal_connect(area, "draw", G_CALLBACK(draw), NULL);
  g_signal_connect(area, "size-allocate", G_CALLBACK(on_size), NULL);
  g_signal_connect(area, "focus-in-event", G_CALLBACK(on_focus), (gpointer) "area");
  g_signal_connect(area, "focus-out-event", G_CALLBACK(on_focus), (gpointer) "area");
  g_signal_connect(area, "button-press-event", G_CALLBACK(on_button), NULL);
  g_signal_connect(area, "button-release-event", G_CALLBACK(on_button), NULL);
  g_signal_connect(area, "motion-notify-event", G_CALLBACK(on_motion), NULL);
  g_signal_connect(area, "scroll-event", G_CALLBACK(on_scroll), NULL);
  g_signal_connect(window, "focus-in-event", G_CALLBACK(on_focus), (gpointer) "window");
  g_signal_connect(window, "focus-out-event", G_CALLBACK(on_focus), (gpointer) "window");
  g_signal_connect(window, "key-press-event", G_CALLBACK(on_key), NULL);
  g_signal_connect(window, "key-release-event", G_CALLBACK(on_key), NULL);
  g_signal_connect(window, "configure-event", G_CALLBACK(on_configure), NULL);
  g_signal_connect(window, "window-state-event", G_CALLBACK(on_state), NULL);
  g_signal_connect(window, "notify::is-active", G_CALLBACK(on_active), NULL);
  g_signal_connect(window, "notify::scale-factor", G_CALLBACK(on_scale), NULL);
  g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
  if (animate) gtk_widget_add_tick_callback(area, tick, NULL, NULL);
  gtk_widget_show_all(window);
  if (cursor) {
    GdkCursor *c = gdk_cursor_new_for_display(display, GDK_CROSSHAIR);
    gdk_window_set_cursor(gtk_widget_get_window(area), c);
    g_object_unref(c);
  }
  if (late_title) g_timeout_add(200, set_final_title, NULL);
  gtk_main();
  EMIT("{\"ev\":\"exit\"}");
  fclose(out);
  return 0;
}
