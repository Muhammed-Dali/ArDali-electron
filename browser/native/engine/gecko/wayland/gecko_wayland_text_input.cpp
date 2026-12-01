#include "gecko_wayland_text_input.h"

#include "text-input-unstable-v3-server-protocol.h"

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <algorithm>

namespace dalinira::engine::wayland {

namespace {
constexpr int kMaxInputsPerClient = 8;
constexpr int kMaxSurroundingBytes = 4000;
}  // namespace

struct TextInputServer::Input {
  TextInputServer *server;
  wl_resource *resource;
  wl_client *client;
  State pending, current;
  quint32 commits = 0;   // commit requests seen: the done serial
  bool entered = false;  // enter sent for the focused surface
};

struct TextInputServer::FocusWatch {
  wl_listener listener;
  TextInputServer *server;
};

namespace {
using Server = TextInputServer;
Server::Input *inputOf(wl_resource *r) { return static_cast<Server::Input *>(wl_resource_get_user_data(r)); }

void tiDestroy(wl_client *, wl_resource *r) { wl_resource_destroy(r); }
void tiEnable(wl_client *, wl_resource *r) {
  if (auto *i = inputOf(r)) {
    // "enable" resets the pending state (protocol).
    i->pending = Server::State();
    i->pending.enabled = true;
  }
}
void tiDisable(wl_client *, wl_resource *r) {
  if (auto *i = inputOf(r)) i->pending.enabled = false;
}
void tiSurrounding(wl_client *, wl_resource *r, const char *text, int32_t cursor, int32_t anchor) {
  auto *i = inputOf(r);
  if (!i || !text) return;
  const QByteArray bytes(text);
  if (bytes.size() > kMaxSurroundingBytes || cursor < 0 || anchor < 0 || cursor > bytes.size() ||
      anchor > bytes.size()) {
    wl_resource_post_error(r, 0, "invalid surrounding text");
    return;
  }
  i->pending.surrounding = QString::fromUtf8(bytes);
  i->pending.cursorByte = cursor;
  i->pending.anchorByte = anchor;
}
void tiCause(wl_client *, wl_resource *, uint32_t) {}
void tiContentType(wl_client *, wl_resource *r, uint32_t hint, uint32_t purpose) {
  if (auto *i = inputOf(r)) {
    i->pending.hint = hint;
    i->pending.purpose = purpose;
  }
}
void tiCursorRect(wl_client *, wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
  auto *i = inputOf(r);
  if (!i) return;
  // Bounded like buffers; anything else is ignored (no rectangle).
  if (w < 0 || h < 0 || qAbs(x) > 65536 || qAbs(y) > 65536 || w > 65536 || h > 65536) return;
  i->pending.cursorRectangle = QRect(x, y, w, h);
  i->pending.hasCursorRectangle = true;
}
void tiCommit(wl_client *, wl_resource *r) {
  if (auto *i = inputOf(r)) i->server->inputCommitted(i);
}
const struct zwp_text_input_v3_interface kInput = {tiDestroy,      tiEnable,     tiDisable, tiSurrounding, tiCause,
                                                   tiContentType, tiCursorRect, tiCommit,  nullptr,       nullptr,
                                                   nullptr};
void inputGone(wl_resource *r) {
  auto *i = inputOf(r);
  if (!i) return;
  i->server->inputDestroyed(i);
  delete i;
}

void managerDestroy(wl_client *, wl_resource *r) { wl_resource_destroy(r); }
void managerGetInput(wl_client *client, wl_resource *r, uint32_t id, wl_resource *) {
  static_cast<Server *>(wl_resource_get_user_data(r))->inputCreated(client, r, id);
}
const struct zwp_text_input_manager_v3_interface kManager = {managerDestroy, managerGetInput};

void bindManager(wl_client *client, void *data, uint32_t, uint32_t id) {
  wl_resource *r = wl_resource_create(client, &zwp_text_input_manager_v3_interface, 1, id);
  if (!r) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(r, &kManager, data, nullptr);
}

QByteArray clampUtf8(const QString &s) {
  QByteArray b = s.toUtf8();
  if (b.size() > kMaxSurroundingBytes) {
    // Cut at a character boundary.
    int n = kMaxSurroundingBytes;
    while (n > 0 && (uchar(b[n]) & 0xc0) == 0x80) --n;
    b.truncate(n);
  }
  return b;
}
}  // namespace

TextInputServer::TextInputServer(wl_display *display, std::function<bool(wl_client *)> admitted, QObject *parent)
    : QObject(parent), admitted_(std::move(admitted)) {
  global_ = wl_global_create(display, &zwp_text_input_manager_v3_interface, 1, this, bindManager);
}

TextInputServer::~TextInputServer() {
  for (Input *i : inputs_) {
    wl_resource_set_user_data(i->resource, nullptr);
    delete i;
  }
  inputs_.clear();
  if (watch_) {
    wl_list_remove(&watch_->listener.link);
    delete watch_;
  }
  if (global_) wl_global_destroy(global_);
}

void TextInputServer::inputCreated(wl_client *client, wl_resource *manager, uint32_t id) {
  const int n = int(std::count_if(inputs_.begin(), inputs_.end(), [client](Input *i) { return i->client == client; }));
  if (n >= kMaxInputsPerClient) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *r = wl_resource_create(client, &zwp_text_input_v3_interface, 1, id);
  if (!r) {
    wl_resource_post_no_memory(manager);
    return;
  }
  auto *i = new Input{this, r, client, {}, {}, 0, false};
  wl_resource_set_implementation(r, &kInput, i, inputGone);
  inputs_.push_back(i);
  if (focus_ && client == focusClient_) {
    zwp_text_input_v3_send_enter(r, focus_);
    i->entered = true;
  }
}

void TextInputServer::inputCommitted(Input *i) {
  ++i->commits;
  const bool wasEnabled = i->current.enabled;
  i->current = i->pending;
  if (i->current.enabled && !wasEnabled) ++counters_.enables;
  ++counters_.commits;
  if (i->client == focusClient_) emit stateChanged();
}

void TextInputServer::inputDestroyed(Input *i) {
  inputs_.erase(std::remove(inputs_.begin(), inputs_.end(), i), inputs_.end());
  if (i->client == focusClient_) emit stateChanged();
}

void TextInputServer::setFocus(wl_resource *surface) {
  if (surface == focus_) return;
  if (watch_) {
    wl_list_remove(&watch_->listener.link);
    delete watch_;
    watch_ = nullptr;
  }
  for (Input *i : inputs_)
    if (i->entered && focus_) {
      zwp_text_input_v3_send_leave(i->resource, focus_);
      i->entered = false;
      // A text input that loses focus is disabled until enabled again.
      i->current.enabled = i->pending.enabled = false;
    }
  focus_ = surface;
  focusClient_ = surface ? wl_resource_get_client(surface) : nullptr;
  if (surface && (!admitted_ || !admitted_(focusClient_))) {
    focus_ = nullptr;
    focusClient_ = nullptr;
  }
  if (focus_) {
    watch_ = new FocusWatch{{}, this};
    watch_->listener.notify = [](wl_listener *l, void *) {
      reinterpret_cast<FocusWatch *>(l)->server->surfaceGone();
    };
    wl_resource_add_destroy_listener(focus_, &watch_->listener);
    for (Input *i : inputs_)
      if (i->client == focusClient_) {
        zwp_text_input_v3_send_enter(i->resource, focus_);
        i->entered = true;
      }
  }
  emit stateChanged();
}

void TextInputServer::surfaceGone() {
  // The focused surface is being destroyed: no leave for it (the object is
  // going), just forget it.
  if (watch_) {
    wl_list_remove(&watch_->listener.link);
    delete watch_;
    watch_ = nullptr;
  }
  for (Input *i : inputs_)
    if (i->entered) {
      i->entered = false;
      i->current.enabled = i->pending.enabled = false;
    }
  focus_ = nullptr;
  focusClient_ = nullptr;
  emit stateChanged();
}

const TextInputServer::State *TextInputServer::active() const {
  if (!focus_) return nullptr;
  for (auto it = inputs_.rbegin(); it != inputs_.rend(); ++it)
    if ((*it)->client == focusClient_ && (*it)->entered && (*it)->current.enabled) return &(*it)->current;
  return nullptr;
}

bool TextInputServer::sendInputMethod(const QString &preedit, int cursorBegin, int cursorEnd, const QString &commit,
                                      quint32 deleteBefore, quint32 deleteAfter) {
  Input *target = nullptr;
  if (focus_)
    for (auto it = inputs_.rbegin(); it != inputs_.rend() && !target; ++it)
      if ((*it)->client == focusClient_ && (*it)->entered && (*it)->current.enabled) target = *it;
  if (!target) {
    ++counters_.refusedUnfocused;
    return false;
  }
  if (deleteBefore || deleteAfter) zwp_text_input_v3_send_delete_surrounding_text(target->resource, deleteBefore, deleteAfter);
  if (!commit.isEmpty()) zwp_text_input_v3_send_commit_string(target->resource, clampUtf8(commit).constData());
  const QByteArray pre = clampUtf8(preedit);
  zwp_text_input_v3_send_preedit_string(target->resource, pre.isEmpty() ? nullptr : pre.constData(),
                                        qBound(-1, cursorBegin, int(pre.size())), qBound(-1, cursorEnd, int(pre.size())));
  zwp_text_input_v3_send_done(target->resource, target->commits);
  ++counters_.eventsSent;
  return true;
}

}  // namespace dalinira::engine::wayland
