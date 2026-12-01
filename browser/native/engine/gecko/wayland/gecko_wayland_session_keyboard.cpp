#include "gecko_wayland_session_keyboard.h"

#include <QGuiApplication>

#include <wayland-client-protocol.h>

#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace dalinira::engine::wayland {

namespace {
constexpr uint32_t kMaxKeymapBytes = 4u << 20;  // a real keymap is ~60 KiB
constexpr int kMaxHeldKeys = 32;
}  // namespace

std::unique_ptr<SessionKeyboard> SessionKeyboard::create(QString *why) {
  auto *app = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() : nullptr;
  if (!app) {
    if (why) *why = QStringLiteral("Qt is not a Wayland client here (no QWaylandApplication native interface)");
    return nullptr;
  }
  wl_seat *seat = app->seat();
  if (!seat) {
    if (why) *why = QStringLiteral("the session offers no seat to this application");
    return nullptr;
  }
  std::unique_ptr<SessionKeyboard> session(new SessionKeyboard);
  // A new proxy of Qt's seat: its events are dispatched by Qt, on the GUI
  // thread, from the seat's queue.
  session->keyboard_ = wl_seat_get_keyboard(seat);
  if (!session->keyboard_) {
    if (why) *why = QStringLiteral("wl_seat.get_keyboard failed");
    return nullptr;
  }
  static const wl_keyboard_listener listener = {&SessionKeyboard::onKeymap, &SessionKeyboard::onEnter,
                                                &SessionKeyboard::onLeave,  &SessionKeyboard::onKey,
                                                &SessionKeyboard::onModifiers, &SessionKeyboard::onRepeat};
  wl_keyboard_add_listener(session->keyboard_, &listener, session.get());
  if (wl_display *display = app->display()) wl_display_flush(display);
  return session;
}

SessionKeyboard::~SessionKeyboard() {
  if (!keyboard_) return;
  if (wl_keyboard_get_version(keyboard_) >= WL_KEYBOARD_RELEASE_SINCE_VERSION) wl_keyboard_release(keyboard_);
  else wl_keyboard_destroy(keyboard_);
  keyboard_ = nullptr;
}

void SessionKeyboard::onKeymap(void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
  auto *self = static_cast<SessionKeyboard *>(data);
  QByteArray text;
  if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 1 && size <= kMaxKeymapBytes) {
    // MAP_PRIVATE: required from wl_keyboard v7 on, and a private mapping
    // whatever the version (the file may be shared and sealed).
    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map != MAP_FAILED) {
      const auto *chars = static_cast<const char *>(map);
      text = QByteArray(chars, int(strnlen(chars, size)));
      munmap(map, size);
    }
  }
  close(fd);
  if (text.isEmpty() || text == self->keymap_) return;
  self->keymap_ = text;
  QMetaObject::invokeMethod(self, [self, text] { emit self->keymapChanged(text); }, Qt::QueuedConnection);
}

void SessionKeyboard::onEnter(void *data, wl_keyboard *, uint32_t, wl_surface *, wl_array *keys) {
  auto *self = static_cast<SessionKeyboard *>(data);
  self->focused_ = true;
  self->held_.clear();
  const auto *key = static_cast<const uint32_t *>(keys->data);
  for (size_t i = 0; i < keys->size / sizeof(uint32_t) && self->held_.size() < kMaxHeldKeys; ++i)
    self->held_.append(key[i]);
}

void SessionKeyboard::onLeave(void *data, wl_keyboard *, uint32_t, wl_surface *) {
  // Whatever happens on the keyboard from now on is another window's: no key
  // is known to be held when the browser gets the focus back (its enter says).
  auto *self = static_cast<SessionKeyboard *>(data);
  self->focused_ = false;
  self->held_.clear();
}

void SessionKeyboard::onKey(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
  auto *self = static_cast<SessionKeyboard *>(data);
  if (!self->focused_) return;
  if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
    if (!self->held_.contains(key) && self->held_.size() < kMaxHeldKeys) self->held_.append(key);
  } else {
    self->held_.removeAll(key);
  }
}

void SessionKeyboard::onModifiers(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t latched, uint32_t locked,
                                  uint32_t group) {
  auto *self = static_cast<SessionKeyboard *>(data);
  self->latched_ = latched;
  self->locked_ = locked;
  self->group_ = group;
  self->hasModifiers_ = true;
}

void SessionKeyboard::onRepeat(void *data, wl_keyboard *, int32_t rate, int32_t delay) {
  auto *self = static_cast<SessionKeyboard *>(data);
  QMetaObject::invokeMethod(self, [self, rate, delay] { emit self->repeatChanged(rate, delay); }, Qt::QueuedConnection);
}

}  // namespace dalinira::engine::wayland
