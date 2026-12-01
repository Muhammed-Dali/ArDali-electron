#include "gecko_wayland_keyboard.h"

#include <QKeyEvent>
#include <QWaylandClient>
#include <QWaylandCompositor>
#include <QWaylandPointer>
#include <QWaylandSeat>
#include <QWaylandSurface>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace dalinira::engine::wayland {

namespace {

constexpr uint32_t kSeatVersion = 4;  // Qt's QWaylandPointer resources: same version as Qt's own seat
// Per client: GDK and the Gecko host each bind one seat and one keyboard.
// Every keyboard gets the keymap fd, so the number is bounded.
constexpr int kMaxSeatsPerClient = 8;
constexpr int kMaxKeyboardsPerClient = 8;
constexpr int kMaxTouchesPerClient = 4;

SeatKeyboard *self(wl_resource *resource) { return static_cast<SeatKeyboard *>(wl_resource_get_user_data(resource)); }

void touchRelease(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct wl_touch_interface kTouchImpl = {touchRelease};

// Qt key -> keysym for events that carry no native scan code (QTest,
// synthesized events). Letters map to their lower-case keysym (level 1 of
// the key), everything else either here or through the event text.
xkb_keysym_t keysymForQtKey(int key, const QString &text) {
  if (key >= Qt::Key_A && key <= Qt::Key_Z) return XKB_KEY_a + (key - Qt::Key_A);
  if (key >= Qt::Key_0 && key <= Qt::Key_9) return XKB_KEY_0 + (key - Qt::Key_0);
  if (key >= Qt::Key_F1 && key <= Qt::Key_F12) return XKB_KEY_F1 + (key - Qt::Key_F1);
  switch (key) {
    case Qt::Key_Space: return XKB_KEY_space;
    case Qt::Key_Return: return XKB_KEY_Return;
    case Qt::Key_Enter: return XKB_KEY_KP_Enter;
    case Qt::Key_Escape: return XKB_KEY_Escape;
    case Qt::Key_Tab: return XKB_KEY_Tab;
    case Qt::Key_Backtab: return XKB_KEY_ISO_Left_Tab;
    case Qt::Key_Backspace: return XKB_KEY_BackSpace;
    case Qt::Key_Delete: return XKB_KEY_Delete;
    case Qt::Key_Insert: return XKB_KEY_Insert;
    case Qt::Key_Home: return XKB_KEY_Home;
    case Qt::Key_End: return XKB_KEY_End;
    case Qt::Key_PageUp: return XKB_KEY_Prior;
    case Qt::Key_PageDown: return XKB_KEY_Next;
    case Qt::Key_Left: return XKB_KEY_Left;
    case Qt::Key_Right: return XKB_KEY_Right;
    case Qt::Key_Up: return XKB_KEY_Up;
    case Qt::Key_Down: return XKB_KEY_Down;
    case Qt::Key_Shift: return XKB_KEY_Shift_L;
    case Qt::Key_Control: return XKB_KEY_Control_L;
    case Qt::Key_Alt: return XKB_KEY_Alt_L;
    case Qt::Key_Meta: return XKB_KEY_Super_L;
    case Qt::Key_AltGr: return XKB_KEY_ISO_Level3_Shift;
    case Qt::Key_CapsLock: return XKB_KEY_Caps_Lock;
    default: break;
  }
  const QList<uint> ucs = text.toUcs4();
  if (ucs.size() == 1 && ucs.front() >= 0x20) return xkb_utf32_to_keysym(ucs.front());
  return XKB_KEY_NoSymbol;
}

}  // namespace

SeatKeyboard::SeatKeyboard(QWaylandCompositor *compositor) : compositor_(compositor) {}

SeatKeyboard::~SeatKeyboard() {
  // The display may outlive this object for a moment (shutdown destroys it
  // right after): orphan every resource so a later destroy callback or
  // request finds no owner.
  for (wl_resource *r : keyboards_) wl_resource_set_user_data(r, nullptr);
  for (wl_resource *r : seats_) wl_resource_set_user_data(r, nullptr);
  keyboards_.clear();
  seats_.clear();
  if (global_) wl_global_destroy(global_);
  if (state_) xkb_state_unref(state_);
  if (keymap_) xkb_keymap_unref(keymap_);
  if (context_) xkb_context_unref(context_);
  if (keymapFd_ >= 0) close(keymapFd_);
}

bool SeatKeyboard::initialize(const Keymap &keymap, QString *why) {
  auto fail = [why](const QString &text) {
    if (why) *why = text;
    return false;
  };
  if (!compositor_ || !compositor_->display() || !compositor_->defaultSeat()) return fail(QStringLiteral("no compositor seat"));
  context_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!context_) return fail(QStringLiteral("xkb_context_new failed"));
  if (!keymap.text.isEmpty()) {
    keymap_ = xkb_keymap_new_from_string(context_, keymap.text.constData(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                         XKB_KEYMAP_COMPILE_NO_FLAGS);
  } else {
    const QByteArray r = keymap.rules.toUtf8(), m = keymap.model.toUtf8(), l = keymap.layout.toUtf8(),
                     v = keymap.variant.toUtf8(), o = keymap.options.toUtf8();
    const xkb_rule_names names{r.isEmpty() ? nullptr : r.constData(), m.isEmpty() ? nullptr : m.constData(),
                               l.isEmpty() ? nullptr : l.constData(), v.isEmpty() ? nullptr : v.constData(),
                               o.isEmpty() ? nullptr : o.constData()};
    keymap_ = xkb_keymap_new_from_names(context_, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  }
  if (!keymap_) return fail(QStringLiteral("the keyboard layout could not be compiled"));
  {
    xkb_keymap *compiled = keymap_;
    keymap_ = nullptr;
    if (!compileKeymap(compiled, why)) return false;
  }
  repeatRate_ = qBound(0, keymap.repeatRate, 1000);
  repeatDelay_ = qBound(0, keymap.repeatDelay, 10000);
  resetState();
  if (!state_) return fail(QStringLiteral("xkb_state_new failed"));
  global_ = wl_global_create(compositor_->display(), &wl_seat_interface, kSeatVersion, this, &SeatKeyboard::bindSeat);
  if (!global_) return fail(QStringLiteral("could not create the seat"));
  return true;
}

// Takes ownership of `keymap`: serializes it into a new sealed memfd and
// makes it current (the old keymap and file are released).
bool SeatKeyboard::compileKeymap(xkb_keymap *keymap, QString *why) {
  auto fail = [&](const QString &text) {
    xkb_keymap_unref(keymap);
    if (why) *why = text;
    return false;
  };
  char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  if (!text) return fail(QStringLiteral("the keymap could not be serialized"));
  const size_t size = std::strlen(text) + 1;  // with the terminating NUL, as clients expect
  // One sealed, read-only memfd shared by every client: no client can change
  // what another one reads, and none gets a writable mapping.
  const int fd = memfd_create("dng-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  bool ok = fd >= 0;
  for (size_t done = 0; ok && done < size;) {
    const ssize_t n = write(fd, text + done, size - done);
    if (n < 0 && errno == EINTR) continue;
    ok = n > 0;
    if (ok) done += size_t(n);
  }
  std::free(text);
  ok = ok && fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
  if (!ok) {
    if (fd >= 0) close(fd);
    return fail(QStringLiteral("the keymap file could not be created"));
  }
  if (keymap_) xkb_keymap_unref(keymap_);
  if (keymapFd_ >= 0) close(keymapFd_);
  keymap_ = keymap;
  keymapFd_ = fd;
  keymapSize_ = quint32(size);
  layout_ = xkb_keymap_num_layouts(keymap_) ? QString::fromUtf8(xkb_keymap_layout_get_name(keymap_, 0)) : QString();
  qtKeyCodes_.clear();
  return true;
}

bool SeatKeyboard::setKeymapText(const QByteArray &text, QString *why) {
  if (!context_ || text.isEmpty()) {
    if (why) *why = QStringLiteral("no keymap");
    return false;
  }
  // constData() is NUL-terminated; a keymap file's own trailing NUL ends it too.
  xkb_keymap *keymap = xkb_keymap_new_from_string(context_, text.constData(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                  XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!keymap) {
    if (why) *why = QStringLiteral("the keymap text does not compile");
    return false;
  }
  // The state to re-enter with is the CURRENT one (taken before the old
  // keymap goes): the session's if it has the browser's focus, else this
  // visit's own xkb state — keys released since the enter stay released, a
  // lock toggled during the visit stays toggled.
  const FocusState current = currentFocusState();
  if (!compileKeymap(keymap, why)) return false;
  // Every keyboard gets the new keymap; the focused client re-enters, so it
  // rebuilds its xkb state from the new keymap.
  const quint32 serial = compositor_->nextSerial();
  if (focus_ && focusResource_) forEachFocusedKeyboard([&](wl_resource *r) { wl_keyboard_send_leave(r, serial, focusResource_); });
  for (wl_resource *r : std::vector<wl_resource *>(keyboards_))
    wl_keyboard_send_keymap(r, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keymapFd_, keymapSize_);
  focusState_ = focus_ ? current : FocusState{};
  resetState(focusState_);
  if (focus_ && focusResource_) forEachFocusedKeyboard([this](wl_resource *r) { sendEnter(r); });
  return true;
}

SeatKeyboard::FocusState SeatKeyboard::currentFocusState() const {
  FocusState state;
  if (liveState_ && liveState_(&state)) return state;
  state.heldEvdev = pressed_;
  state.latched = latched_;
  state.locked = locked_;
  state.group = group_;
  state.hasLockState = true;
  return state;
}

void SeatKeyboard::setRepeatInfo(int rate, int delay) {
  repeatRate_ = qBound(0, rate, 1000);
  repeatDelay_ = qBound(0, delay, 10000);
  for (wl_resource *r : std::vector<wl_resource *>(keyboards_))
    if (wl_resource_get_version(r) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
      wl_keyboard_send_repeat_info(r, repeatRate_, repeatDelay_);
}

bool SeatKeyboard::isModifierKey(quint32 evdev) const {
  if (!keymap_ || evdev == 0 || evdev > 0xffff) return false;
  xkb_state *probe = xkb_state_new(keymap_);
  if (!probe) return false;
  const xkb_state_component changed = xkb_state_update_key(probe, evdev + 8, XKB_KEY_DOWN);
  xkb_state_unref(probe);
  return changed & (XKB_STATE_MODS_DEPRESSED | XKB_STATE_MODS_LATCHED | XKB_STATE_MODS_LOCKED |
                    XKB_STATE_LAYOUT_DEPRESSED | XKB_STATE_LAYOUT_LATCHED | XKB_STATE_LAYOUT_LOCKED);
}

quint32 SeatKeyboard::lockedFromX11State(quint32 state) const {
  if (!keymap_) return 0;
  quint32 locked = 0;
  const xkb_mod_index_t caps = xkb_keymap_mod_get_index(keymap_, XKB_MOD_NAME_CAPS),
                        num = xkb_keymap_mod_get_index(keymap_, XKB_MOD_NAME_NUM);
  if ((state & 0x02) && caps != XKB_MOD_INVALID && caps < 32) locked |= 1u << caps;
  if ((state & 0x10) && num != XKB_MOD_INVALID && num < 32) locked |= 1u << num;
  return locked;
}

QList<quint32> SeatKeyboard::heldModifierKeys(Qt::KeyboardModifiers modifiers) const {
  // The left-hand key of each held Qt modifier, as the keymap defines it.
  auto codeFor = [this](xkb_keysym_t wanted) -> quint32 {
    if (!keymap_) return 0;
    const xkb_keycode_t min = xkb_keymap_min_keycode(keymap_), max = xkb_keymap_max_keycode(keymap_);
    for (xkb_keycode_t code = min; code <= max; ++code) {
      const xkb_keysym_t *syms = nullptr;
      const int n = xkb_keymap_key_get_syms_by_level(keymap_, code, 0, 0, &syms);
      for (int i = 0; i < n; ++i)
        if (syms[i] == wanted && code >= 8) return code - 8;
    }
    return 0;
  };
  QList<quint32> keys;
  const struct {
    Qt::KeyboardModifier modifier;
    xkb_keysym_t sym;
  } map[] = {{Qt::ShiftModifier, XKB_KEY_Shift_L}, {Qt::ControlModifier, XKB_KEY_Control_L},
             {Qt::AltModifier, XKB_KEY_Alt_L}, {Qt::MetaModifier, XKB_KEY_Super_L}};
  for (const auto &m : map)
    if (modifiers & m.modifier)
      if (const quint32 code = codeFor(m.sym)) keys.append(code);
  return keys;
}

// --- wl_seat ------------------------------------------------------------------

void SeatKeyboard::bindSeat(wl_client *client, void *data, uint32_t version, uint32_t id) {
  static const struct wl_seat_interface impl = {&SeatKeyboard::seatGetPointer, &SeatKeyboard::seatGetKeyboard,
                                                &SeatKeyboard::seatGetTouch, &SeatKeyboard::seatRelease};
  auto *kb = static_cast<SeatKeyboard *>(data);
  const int seats = int(std::count_if(kb->seats_.begin(), kb->seats_.end(),
                                      [client](wl_resource *r) { return wl_resource_get_client(r) == client; }));
  if (seats >= kMaxSeatsPerClient) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource *seat = wl_resource_create(client, &wl_seat_interface, int(version), id);
  if (!seat) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(seat, &impl, kb, &SeatKeyboard::seatDestroyed);
  kb->seats_.push_back(seat);
  wl_seat_send_capabilities(seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
  if (version >= WL_SEAT_NAME_SINCE_VERSION) wl_seat_send_name(seat, "dng-seat");
}

void SeatKeyboard::seatDestroyed(wl_resource *seat) {
  if (SeatKeyboard *kb = self(seat)) kb->seats_.erase(std::remove(kb->seats_.begin(), kb->seats_.end(), seat), kb->seats_.end());
}

void SeatKeyboard::seatRelease(wl_client *, wl_resource *seat) { wl_resource_destroy(seat); }

void SeatKeyboard::seatGetPointer(wl_client *client, wl_resource *seat, uint32_t id) {
  SeatKeyboard *kb = self(seat);
  QWaylandSeat *qtSeat = kb && kb->compositor_ ? kb->compositor_->defaultSeat() : nullptr;
  QWaylandClient *qtClient = qtSeat ? QWaylandClient::fromWlClient(kb->compositor_, client) : nullptr;
  if (!qtSeat || !qtSeat->pointer() || !qtClient) {
    wl_resource_post_no_memory(seat);
    return;
  }
  // Qt's pointer implementation (enter/motion/button/axis/frame, set_cursor).
  qtSeat->pointer()->addClient(qtClient, id, uint32_t(wl_resource_get_version(seat)));
}

void SeatKeyboard::seatGetTouch(wl_client *client, wl_resource *seat, uint32_t id) {
  // No touch capability is advertised; a client asking anyway gets an inert
  // object that never receives an event.
  struct Count {
    int n = 0;
  } count;
  wl_client_for_each_resource(
      client,
      [](wl_resource *r, void *data) {
        if (wl_resource_instance_of(r, &wl_touch_interface, &kTouchImpl)) ++static_cast<Count *>(data)->n;
        return WL_ITERATOR_CONTINUE;
      },
      &count);
  if (count.n >= kMaxTouchesPerClient) {  // fatal by design: see README "Caps"
    wl_resource_post_no_memory(seat);
    return;
  }
  wl_resource *touch = wl_resource_create(client, &wl_touch_interface, wl_resource_get_version(seat), id);
  if (!touch) {
    wl_resource_post_no_memory(seat);
    return;
  }
  wl_resource_set_implementation(touch, &kTouchImpl, nullptr, nullptr);
}

void SeatKeyboard::seatGetKeyboard(wl_client *client, wl_resource *seat, uint32_t id) {
  if (SeatKeyboard *kb = self(seat)) {
    kb->addKeyboard(client, seat, id);
    return;
  }
  static const struct wl_keyboard_interface inert = {&SeatKeyboard::keyboardRelease};
  wl_resource *keyboard = wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(seat), id);
  if (keyboard) wl_resource_set_implementation(keyboard, &inert, nullptr, nullptr);
  else wl_resource_post_no_memory(seat);
}

// --- wl_keyboard --------------------------------------------------------------

void SeatKeyboard::keyboardRelease(wl_client *, wl_resource *keyboard) { wl_resource_destroy(keyboard); }

void SeatKeyboard::keyboardDestroyed(wl_resource *keyboard) {
  if (SeatKeyboard *kb = self(keyboard))
    kb->keyboards_.erase(std::remove(kb->keyboards_.begin(), kb->keyboards_.end(), keyboard), kb->keyboards_.end());
}

void SeatKeyboard::addKeyboard(wl_client *client, wl_resource *seat, uint32_t id) {
  static const struct wl_keyboard_interface impl = {&SeatKeyboard::keyboardRelease};
  if (keyboardsOf(client) >= kMaxKeyboardsPerClient) {
    wl_resource_post_no_memory(seat);
    return;
  }
  wl_resource *keyboard = wl_resource_create(client, &wl_keyboard_interface, wl_resource_get_version(seat), id);
  if (!keyboard) {
    wl_resource_post_no_memory(seat);
    return;
  }
  wl_resource_set_implementation(keyboard, &impl, this, &SeatKeyboard::keyboardDestroyed);
  keyboards_.push_back(keyboard);
  wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keymapFd_, keymapSize_);
  if (wl_resource_get_version(keyboard) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
    wl_keyboard_send_repeat_info(keyboard, repeatRate_, repeatDelay_);
  // Bound while its client already holds the focus (GDK binds early, Gecko's
  // own keyboard comes later): this keyboard enters too.
  if (focus_ && focusResource_ && client == focusClient_) sendEnter(keyboard);
}

int SeatKeyboard::keyboardsOf(const wl_client *client) const {
  return int(std::count_if(keyboards_.begin(), keyboards_.end(),
                           [client](wl_resource *r) { return wl_resource_get_client(r) == client; }));
}

void SeatKeyboard::forEachFocusedKeyboard(const std::function<void(wl_resource *)> &fn) const {
  if (!focusClient_) return;
  // Copy: a send never destroys a resource, but stay safe against reentry.
  const std::vector<wl_resource *> all = keyboards_;
  for (wl_resource *r : all)
    if (wl_resource_get_client(r) == focusClient_) fn(r);
}

void SeatKeyboard::resetState(const FocusState &focusState) {
  if (state_) xkb_state_unref(state_);
  state_ = keymap_ ? xkb_state_new(keymap_) : nullptr;
  depressed_ = latched_ = locked_ = group_ = 0;
  pressed_.clear();
  if (!state_) return;
  // The visit starts from the real keyboard: held modifier keys go down in
  // the state (and are the enter keys), locks/latches/group are applied.
  for (const quint32 evdev : focusState.heldEvdev) {
    if (pressed_.contains(evdev) || !isModifierKey(evdev)) continue;
    xkb_state_update_key(state_, evdev + 8, XKB_KEY_DOWN);
    pressed_.append(evdev);
  }
  if (focusState.hasLockState) {
    const quint32 depressed = xkb_state_serialize_mods(state_, XKB_STATE_MODS_DEPRESSED);
    xkb_state_update_mask(state_, depressed, focusState.latched, focusState.locked, 0, 0, focusState.group);
  }
  depressed_ = xkb_state_serialize_mods(state_, XKB_STATE_MODS_DEPRESSED);
  latched_ = xkb_state_serialize_mods(state_, XKB_STATE_MODS_LATCHED);
  locked_ = xkb_state_serialize_mods(state_, XKB_STATE_MODS_LOCKED);
  group_ = xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE);
}

void SeatKeyboard::sendEnter(wl_resource *keyboard) {
  const quint32 serial = compositor_->nextSerial();
  // Held keys: the modifier keys held when this visit began plus the keys
  // forwarded since and not released, the same for a keyboard bound late.
  wl_array keys;
  wl_array_init(&keys);
  for (const quint32 evdev : pressed_)
    if (auto *slot = static_cast<uint32_t *>(wl_array_add(&keys, sizeof(uint32_t)))) *slot = evdev;
  wl_keyboard_send_enter(keyboard, serial, focusResource_, &keys);
  wl_array_release(&keys);
  sendModifiers(keyboard, serial);  // the protocol requires modifiers after enter
}

void SeatKeyboard::sendModifiers(wl_resource *keyboard, quint32 serial) {
  wl_keyboard_send_modifiers(keyboard, serial, depressed_, latched_, locked_, group_);
}

void SeatKeyboard::setFocus(QWaylandSurface *surface, const FocusState &state) {
  if (surface && (!surface->resource() || surface->isCursorSurface())) surface = nullptr;
  QWaylandSurface *before = focus_;
  if (before == surface && surface) return;
  if (before && focusResource_) {
    const quint32 serial = compositor_->nextSerial();
    forEachFocusedKeyboard([&](wl_resource *r) { wl_keyboard_send_leave(r, serial, focusResource_); });
  }
  if (before) disconnect(before, &QWaylandSurface::surfaceDestroyed, this, nullptr);
  focusState_ = surface ? state : FocusState{};
  resetState(focusState_);
  focus_ = surface;
  focusResource_ = surface ? surface->resource() : nullptr;
  focusClient_ = focusResource_ ? wl_resource_get_client(focusResource_) : nullptr;
  if (surface) {
    connect(surface, &QWaylandSurface::surfaceDestroyed, this, &SeatKeyboard::focusedSurfaceDestroyed);
    forEachFocusedKeyboard([this](wl_resource *r) { sendEnter(r); });
  }
  if (before != surface) {
    ++focusChanges_;
    emit focusChanged(surface, before);
  }
}

void SeatKeyboard::focusedSurfaceDestroyed() {
  // The client destroyed the surface itself: no leave (the object is gone).
  QWaylandSurface *before = focus_;
  if (before) disconnect(before, &QWaylandSurface::surfaceDestroyed, this, nullptr);
  focus_ = nullptr;
  focusResource_ = nullptr;
  focusClient_ = nullptr;
  focusState_ = {};
  resetState();
  ++focusChanges_;
  emit focusChanged(nullptr, before);
}

quint32 SeatKeyboard::evdevFor(const QKeyEvent &event) {
  // xcb and wayland QPA: the native scan code is the xkb keycode (evdev + 8).
  if (event.nativeScanCode() >= 8 && event.nativeScanCode() < 0x10000) return event.nativeScanCode() - 8;
  const int qtKey = event.key();
  const auto cached = qtKeyCodes_.constFind(qtKey);
  if (cached != qtKeyCodes_.cend()) return *cached;
  const xkb_keysym_t wanted = keysymForQtKey(qtKey, event.text());
  quint32 found = 0;
  if (wanted != XKB_KEY_NoSymbol) {
    const xkb_keycode_t min = xkb_keymap_min_keycode(keymap_), max = xkb_keymap_max_keycode(keymap_);
    for (xkb_keycode_t code = min; code <= max && !found; ++code) {
      for (xkb_level_index_t level = 0; level < 2 && !found; ++level) {
        const xkb_keysym_t *syms = nullptr;
        const int n = xkb_keymap_key_get_syms_by_level(keymap_, code, 0, level, &syms);
        for (int i = 0; i < n; ++i)
          if (syms[i] == wanted && code >= 8) found = code - 8;
      }
    }
  }
  if (found && event.text().isEmpty()) qtKeyCodes_.insert(qtKey, found);  // text-dependent ones stay uncached
  return found;
}

bool SeatKeyboard::isPressed(const QKeyEvent &event) {
  const quint32 evdev = evdevFor(event);
  return evdev && pressed_.contains(evdev);
}

bool SeatKeyboard::sendKey(const QKeyEvent &event, bool press) {
  if (!focus_ || !focusResource_) return false;
  const quint32 evdev = evdevFor(event);
  return evdev && sendEvdevKey(evdev, press);
}

bool SeatKeyboard::sendEvdevKey(quint32 evdev, bool press) {
  if (!focus_ || !focusResource_ || !state_ || evdev == 0 || evdev > 0xffff) return false;
  const quint32 serial = compositor_->nextSerial();
  const quint32 time = compositor_->currentTimeMsecs();
  const uint32_t state = press ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
  forEachFocusedKeyboard([&](wl_resource *r) { wl_keyboard_send_key(r, serial, time, evdev, state); });
  if (press && !pressed_.contains(evdev)) pressed_.append(evdev);
  if (!press) pressed_.removeAll(evdev);
  xkb_state_update_key(state_, evdev + 8, press ? XKB_KEY_DOWN : XKB_KEY_UP);
  const quint32 depressed = xkb_state_serialize_mods(state_, XKB_STATE_MODS_DEPRESSED),
                latched = xkb_state_serialize_mods(state_, XKB_STATE_MODS_LATCHED),
                locked = xkb_state_serialize_mods(state_, XKB_STATE_MODS_LOCKED),
                group = xkb_state_serialize_layout(state_, XKB_STATE_LAYOUT_EFFECTIVE);
  if (depressed != depressed_ || latched != latched_ || locked != locked_ || group != group_) {
    depressed_ = depressed;
    latched_ = latched;
    locked_ = locked;
    group_ = group;
    const quint32 modSerial = compositor_->nextSerial();
    forEachFocusedKeyboard([&](wl_resource *r) { sendModifiers(r, modSerial); });
  }
  return true;
}

}  // namespace dalinira::engine::wayland
