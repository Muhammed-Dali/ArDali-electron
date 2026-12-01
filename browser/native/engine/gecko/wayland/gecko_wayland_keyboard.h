#pragma once

// The private compositor's wl_seat and wl_keyboard, owned by DaliNira instead
// of QtWaylandCompositor's QWaylandSeat/QWaylandKeyboard.
//
// Why (2026-11-15, real Gecko runs real-wayland-dpr1 and -fixed): the Gecko
// host binds its OWN wl_seat and creates a second wl_keyboard next to GDK's
// (widget/gtk/nsWaylandDisplay.cpp, for the keymap and the last input
// serial). QWaylandKeyboard sends enter/leave/key/modifiers to exactly one
// wl_keyboard per client (QWaylandKeyboardPrivate::focusResource, the most
// recently bound): Gecko's private one. GDK's keyboard never got
// wl_keyboard.enter, so the GtkWindow never got focus-in, Gecko never
// activated its window and every key went to a listener that ignores it.
// A real compositor (wlroots, KWin, Mutter) sends keyboard events to every
// wl_keyboard of the focused client; so does this one.
//
// What it does:
//  - a wl_seat global (version 4, capabilities pointer + keyboard) that
//    replaces Qt's (the compositor's global filter hides Qt's): get_pointer
//    is handed to Qt's QWaylandPointer (public addClient()), get_touch gets
//    an inert wl_touch, get_keyboard is served here;
//  - one xkb keymap (configured RMLVO names, or a complete keymap text the
//    integrator supplies, e.g. the session compositor's), shared with every
//    client through one sealed read-only memfd;
//  - keyboard focus: leave to every keyboard of the old client, a fresh xkb
//    state, enter (no pressed keys) + modifiers to every keyboard of the new
//    one. Held keys and modifiers never survive a focus change, so no key
//    release that went elsewhere can leave a stale modifier: no QPA key
//    injection and no application-wide event filter are needed;
//  - keys: the evdev code from the Qt key event's native scan code (xkb
//    keycode - 8, what xcb and wayland QPA deliver), or, for an event without
//    one (synthetic), the keymap's first keycode producing the Qt key's
//    keysym. Modifier state is the xkb state of the keys forwarded in this
//    visit; the client does layouts, dead keys and compose from the keymap.
//
// Not done here (documented in README): mirroring the session's keymap and
// locked modifiers (Caps/Num Lock, layout group) live; keymap changes while
// clients are bound; IME (text-input) — Stage 3.
//
// Threading: GUI thread only, like the rest of the compositor. setFocus()
// and sendKey() may be called inside or outside a libwayland dispatch; they
// only queue events (the compositor flushes on the next event-loop turn).

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QWaylandSurface>
#include <functional>
#include <memory>
#include <vector>

struct wl_client;
struct wl_global;
struct wl_resource;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;
class QKeyEvent;
class QWaylandCompositor;

namespace dalinira::engine::wayland {

class SeatKeyboard : public QObject {
  Q_OBJECT

 public:
  struct Keymap {
    // RMLVO names; all empty = xkbcommon's defaults (XKB_DEFAULT_* of this
    // process, else evdev/pc105/us).
    QString rules, model, layout, variant, options;
    // A complete XKB_V1 keymap text; when set, the names are ignored.
    QByteArray text;
    int repeatRate = 25;    // keys per second; 0 disables client repeat
    int repeatDelay = 600;  // ms
  };

  // The keyboard state the page enters with (wl_keyboard.enter keys and the
  // modifiers event after it): what the user holds and has locked on the
  // real keyboard right now, as far as the browser window knows. Only
  // modifier keys are reported as held (never a character key pressed for
  // the chrome).
  struct FocusState {
    QList<quint32> heldEvdev;  // keys physically held (filtered to modifiers)
    quint32 latched = 0, locked = 0, group = 0;
    bool hasLockState = false;  // locked/latched/group known (else 0)
  };

  explicit SeatKeyboard(QWaylandCompositor *compositor);
  ~SeatKeyboard() override;

  bool initialize(const Keymap &keymap, QString *why);
  wl_global *global() const { return global_; }

  // Focus is a root surface of a page (or nullptr). Sends leave to the old
  // client's keyboards, resets the state, sends enter + modifiers to the new
  // client's keyboards (now, or when it binds one later).
  void setFocus(QWaylandSurface *surface, const FocusState &state);
  void setFocus(QWaylandSurface *surface) { setFocus(surface, FocusState()); }
  // Replaces the keymap (e.g. the session's changed) and sends it to every
  // bound keyboard; the focused client gets leave/enter around it so it
  // rebuilds its state. False (keymap unchanged) when it does not compile.
  bool setKeymapText(const QByteArray &text, QString *why = nullptr);
  void setRepeatInfo(int rate, int delay);
  // The keyboard state now: the live source if it has one (the session
  // keyboard while the browser has its focus), else this visit's xkb state.
  FocusState currentFocusState() const;
  void setLiveStateSource(std::function<bool(FocusState *)> source) { liveState_ = std::move(source); }
  bool isModifierKey(quint32 evdev) const;
  // Mask helpers for the X11-style state (Lock = 0x02, Mod2/NumLock = 0x10)
  // that xcb QPA reports as QKeyEvent::nativeModifiers().
  quint32 lockedFromX11State(quint32 state) const;
  QList<quint32> heldModifierKeys(Qt::KeyboardModifiers modifiers) const;
  QList<quint32> pressedKeys() const { return pressed_; }
  // Whether this event's key is held in the current visit (e.g. a modifier
  // held when the page got the keyboard): its release must reach the client.
  bool isPressed(const QKeyEvent &event);
  quint32 depressedMods() const { return depressed_; }
  quint32 lockedMods() const { return locked_; }
  QWaylandSurface *focus() const { return focus_; }
  // Forwards one press or release to every keyboard of the focused client.
  // False when there is no focus or no evdev code for the event.
  bool sendKey(const QKeyEvent &event, bool press);
  // Same, by evdev code (tests, integrator).
  bool sendEvdevKey(quint32 evdev, bool press);

  int keyboardsOf(const wl_client *client) const;
  int focusChanges() const { return focusChanges_; }
  QString keymapLayout() const { return layout_; }

 signals:
  // Synchronous: for GeckoWaylandPageWindow only (activated state in its
  // next configure). Never connect a slot that deletes objects.
  void focusChanged(QWaylandSurface *now, QWaylandSurface *before);

 private:
  struct Resource;
  static void bindSeat(wl_client *client, void *data, uint32_t version, uint32_t id);
  static void seatGetPointer(wl_client *client, wl_resource *seat, uint32_t id);
  static void seatGetKeyboard(wl_client *client, wl_resource *seat, uint32_t id);
  static void seatGetTouch(wl_client *client, wl_resource *seat, uint32_t id);
  static void seatRelease(wl_client *client, wl_resource *seat);
  static void keyboardRelease(wl_client *client, wl_resource *keyboard);
  static void keyboardDestroyed(wl_resource *keyboard);
  static void seatDestroyed(wl_resource *seat);

  void addKeyboard(wl_client *client, wl_resource *seat, uint32_t id);
  void sendEnter(wl_resource *keyboard);
  void sendModifiers(wl_resource *keyboard, quint32 serial);
  void forEachFocusedKeyboard(const std::function<void(wl_resource *)> &fn) const;
  void resetState(const FocusState &state);
  void resetState() { resetState(FocusState()); }
  bool compileKeymap(xkb_keymap *keymap, QString *why);
  quint32 evdevFor(const QKeyEvent &event);
  void focusedSurfaceDestroyed();

  QWaylandCompositor *compositor_ = nullptr;
  wl_global *global_ = nullptr;
  xkb_context *context_ = nullptr;
  xkb_keymap *keymap_ = nullptr;
  xkb_state *state_ = nullptr;
  int keymapFd_ = -1;
  quint32 keymapSize_ = 0;
  int repeatRate_ = 25, repeatDelay_ = 600;
  QString layout_;
  std::vector<wl_resource *> keyboards_;   // every live wl_keyboard
  std::vector<wl_resource *> seats_;       // every live wl_seat resource
  QPointer<QWaylandSurface> focus_;
  wl_resource *focusResource_ = nullptr;   // focus_'s wl_surface (compared, used while focus_ lives)
  const wl_client *focusClient_ = nullptr;
  quint32 depressed_ = 0, latched_ = 0, locked_ = 0, group_ = 0;
  QList<quint32> pressed_;                  // held in this visit (enter keys + forwarded presses)
  FocusState focusState_;                   // what the current visit entered with
  std::function<bool(FocusState *)> liveState_;
  QHash<int, quint32> qtKeyCodes_;         // Qt key -> evdev, for events without a scan code
  int focusChanges_ = 0;
};

}  // namespace dalinira::engine::wayland
