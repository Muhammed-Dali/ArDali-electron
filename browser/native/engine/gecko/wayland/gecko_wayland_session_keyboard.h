#pragma once

// The session's keyboard as the browser window sees it, when Qt runs as a
// Wayland client (QT_QPA_PLATFORM=wayland): our own wl_keyboard on the
// session seat Qt exposes through its public native interface
// (QNativeInterface::QWaylandApplication::seat()). It is a second keyboard
// of DaliNira's own connection, exactly what the Gecko host does with its
// own seat: the session compositor sends it the session keymap (and every
// change of it), the repeat settings, and — while a DaliNira window holds
// the session keyboard focus — the keys held and the modifier, lock and
// layout-group state.
//
// GeckoWaylandCompositor uses it for
//  - the keymap its clients get (the user's real layout, e.g. Turkish Q:
//    ğ ş ı İ ö ç ü), re-sent to every client when the session's changes;
//  - the keyboard state a page enters with (Ctrl held across a click into
//    the page, Caps/Num Lock, the active layout group);
//  - the repeat rate/delay.
// Under X11 or offscreen QPA it is not available (create() says why) and
// the compositor falls back to the configured RMLVO names (Options::keymap,
// else xkbcommon's XKB_DEFAULT_* environment) plus Qt's public modifier
// state (QGuiApplication::queryKeyboardModifiers, QKeyEvent::nativeModifiers).
//
// Nothing here sees a key of another application: the session compositor
// sends key events only while a DaliNira window has its keyboard focus, as
// it does to Qt's own wl_keyboard.

#include <QByteArray>
#include <QList>
#include <QObject>
#include <memory>

struct wl_array;
struct wl_keyboard;
struct wl_surface;

namespace dalinira::engine::wayland {

class SessionKeyboard : public QObject {
  Q_OBJECT

 public:
  static std::unique_ptr<SessionKeyboard> create(QString *why);
  ~SessionKeyboard() override;

  QByteArray keymapText() const { return keymap_; }
  bool focused() const { return focused_; }
  QList<quint32> heldKeys() const { return held_; }  // evdev codes
  quint32 latched() const { return latched_; }
  quint32 locked() const { return locked_; }
  quint32 group() const { return group_; }
  bool hasModifiers() const { return hasModifiers_; }

 signals:
  // Queued (never from inside Qt's Wayland event dispatch).
  void keymapChanged(const QByteArray &text);
  void repeatChanged(int rate, int delay);

 private:
  SessionKeyboard() = default;
  static void onKeymap(void *data, wl_keyboard *keyboard, uint32_t format, int32_t fd, uint32_t size);
  static void onEnter(void *data, wl_keyboard *keyboard, uint32_t serial, wl_surface *surface, wl_array *keys);
  static void onLeave(void *data, wl_keyboard *keyboard, uint32_t serial, wl_surface *surface);
  static void onKey(void *data, wl_keyboard *keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state);
  static void onModifiers(void *data, wl_keyboard *keyboard, uint32_t serial, uint32_t depressed, uint32_t latched,
                          uint32_t locked, uint32_t group);
  static void onRepeat(void *data, wl_keyboard *keyboard, int32_t rate, int32_t delay);

  wl_keyboard *keyboard_ = nullptr;
  QByteArray keymap_;
  bool focused_ = false;
  bool hasModifiers_ = false;
  QList<quint32> held_;
  quint32 latched_ = 0, locked_ = 0, group_ = 0;
};

}  // namespace dalinira::engine::wayland
