#pragma once
// zwp_text_input_v3 server for the private compositor (input methods:
// IBus/Fcitx composition, dead keys, Turkish and any other script).
//
// Qt's QWaylandTextInputManagerV3 is bound to Qt's own seat, which this
// compositor hides (SeatKeyboard is the seat clients see), so the protocol
// is served here. Only the client that has the seat keyboard gets `enter`;
// only its enabled text input receives preedit/commit/delete events. The
// page window bridges it to Qt's input method (QInputMethodEvent in,
// inputMethodQuery out).
#include <QObject>
#include <QRect>
#include <QString>
#include <functional>
#include <vector>

struct wl_client;
struct wl_display;
struct wl_global;
struct wl_resource;

namespace dalinira::engine::wayland {

class TextInputServer : public QObject {
  Q_OBJECT
 public:
  struct State {
    bool enabled = false;
    QString surrounding;  // at most 4000 bytes of UTF-8 (protocol bound)
    int cursorByte = 0, anchorByte = 0;
    quint32 hint = 0, purpose = 0;  // zwp_text_input_v3 content hint/purpose
    QRect cursorRectangle;          // surface-local
    bool hasCursorRectangle = false;
  };

  TextInputServer(wl_display *display, std::function<bool(wl_client *)> admitted, QObject *parent = nullptr);
  ~TextInputServer() override;
  const wl_global *global() const { return global_; }

  // The surface with the seat keyboard (nullptr: none): enter/leave.
  void setFocus(wl_resource *surface);
  // The focused client's enabled text input, if any (its committed state).
  const State *active() const;

  // Input method results for the active text input, in protocol order
  // (delete_surrounding_text, commit_string, preedit_string, done). UTF-8
  // byte offsets; false when nothing is active.
  bool sendInputMethod(const QString &preedit, int cursorBegin, int cursorEnd, const QString &commit,
                       quint32 deleteBefore, quint32 deleteAfter);

  struct Counters {
    int enables = 0, commits = 0, eventsSent = 0, refusedUnfocused = 0;
  };
  const Counters &counters() const { return counters_; }

  struct Input;
  // libwayland callbacks (internal).
  void inputCreated(wl_client *client, wl_resource *manager, uint32_t id);
  void inputCommitted(Input *input);
  void inputDestroyed(Input *input);

 signals:
  // The active text input's state changed (enable, disable, commit, focus).
  void stateChanged();

 private:
  wl_global *global_ = nullptr;
  std::function<bool(wl_client *)> admitted_;
  wl_resource *focus_ = nullptr;     // surface
  wl_client *focusClient_ = nullptr;
  std::vector<Input *> inputs_;
  Counters counters_;
  void surfaceGone();
  struct FocusWatch;
  FocusWatch *watch_ = nullptr;
};

}  // namespace dalinira::engine::wayland
