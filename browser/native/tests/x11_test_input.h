#pragma once
// Shared guarded XTEST input. Include after require(), waitFor() and settleFor().
// Real X server input that never reaches another client: every press or
// motion is refused unless the window manager's active window
// (_NET_ACTIVE_WINDOW) is one of this process's windows (or one of its popups
// holds the grab), and a button press is refused unless the topmost window
// under the pointer is the target widget's own top-level window.
class X11TestInput {
 public:
  explicit X11TestInput(std::function<void()> guard = {}) : guard_(std::move(guard)) {
    fake_ = reinterpret_cast<FakeInput>(xtest_.resolve("xcb_test_fake_input_checked"));
    require(fake_, "XTEST library unavailable");
    auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    require(x11 && x11->connection(), "no Qt X11 connection");
    conn_ = x11->connection();
    root_ = xcb_setup_roots_iterator(xcb_get_setup(conn_)).data->root;
    auto *atom = xcb_intern_atom_reply(conn_, xcb_intern_atom(conn_, 1, 18, "_NET_ACTIVE_WINDOW"), nullptr);
    require(atom && atom->atom != XCB_ATOM_NONE, "window manager publishes no active window");
    activeAtom_ = atom->atom;
    std::free(atom);
  }
  ~X11TestInput() {
    for (auto b : buttons_) fake_(conn_, XCB_BUTTON_RELEASE, b, XCB_CURRENT_TIME, root_, 0, 0, 0);
    for (auto k : keys_) fake_(conn_, XCB_KEY_RELEASE, k, XCB_CURRENT_TIME, root_, 0, 0, 0);
    xcb_flush(conn_);
  }
  X11TestInput(const X11TestInput &) = delete;
  X11TestInput &operator=(const X11TestInput &) = delete;

  xcb_connection_t *connection() const { return conn_; }

  void moveTo(QWidget *widget, const QPoint &local) {
    if (!widget || !widget->isVisible() || !widget->rect().contains(local))
      throw std::runtime_error(QStringLiteral("input target outside its widget (%1, visible %2, %3x%4, at %5,%6)")
          .arg(widget ? QLatin1String(widget->metaObject()->className()) : QLatin1String("none"))
          .arg(widget && widget->isVisible()).arg(widget ? widget->width() : 0).arg(widget ? widget->height() : 0)
          .arg(local.x()).arg(local.y()).toStdString());
    QWidget *top = widget->window();
    target_ = xcb_window_t(top->winId());
    const QPoint inWindow = widget->mapTo(top, local);
    const qreal dpr = top->devicePixelRatioF();
    auto *where = xcb_translate_coordinates_reply(conn_, xcb_translate_coordinates(conn_,
        top->winId(), root_, qRound(inWindow.x() * dpr), qRound(inWindow.y() * dpr)), nullptr);
    require(where, "cannot locate test window on X11");
    const QPoint device(where->dst_x, where->dst_y);
    std::free(where);
    inject(XCB_MOTION_NOTIFY, 0, device.x(), device.y());
    settleFor(40);
  }
  void button(uint8_t detail, bool down) { inject(down ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE, detail); }
  void click(QWidget *widget, const QPoint &local, uint8_t detail = 1) {
    moveTo(widget, local);
    button(detail, true);
    button(detail, false);
  }
  // One key, with modifier keys (keysyms) held around it.
  void key(uint32_t sym, std::initializer_list<uint32_t> modifiers = {}) {
    QList<uint8_t> held;
    for (const auto modifier : modifiers) {
      held.prepend(keycode(modifier));
      inject(XCB_KEY_PRESS, held.first());
    }
    const auto code = keycode(sym);
    inject(XCB_KEY_PRESS, code);
    inject(XCB_KEY_RELEASE, code);
    for (const auto modifier : held) inject(XCB_KEY_RELEASE, modifier);
  }

 private:
  using FakeInput = xcb_void_cookie_t (*)(xcb_connection_t *, uint8_t, uint8_t, uint32_t,
                                          xcb_window_t, int16_t, int16_t, uint8_t);

  static QSet<xcb_window_t> ownWindows() {
    QSet<xcb_window_t> ids;
    for (auto *window : QGuiApplication::allWindows())
      if (window->handle()) ids.insert(xcb_window_t(window->winId()));
    return ids;
  }
  bool ownsActiveWindow() const {
    if (QApplication::activePopupWidget()) return true;  // our popup holds the grab
    auto *reply = xcb_get_property_reply(conn_, xcb_get_property(conn_, 0, root_, activeAtom_, XCB_ATOM_WINDOW, 0, 1), nullptr);
    xcb_window_t active = XCB_WINDOW_NONE;
    if (reply && xcb_get_property_value_length(reply) == 4) active = *static_cast<xcb_window_t *>(xcb_get_property_value(reply));
    std::free(reply);
    return active != XCB_WINDOW_NONE && ownWindows().contains(active);
  }
  // The first of our windows under the pointer must be the target's own
  // top-level window (not another client, nor a popup still unmapping).
  bool pointerOverTarget(bool report) const {
    const auto own = ownWindows();
    xcb_window_t window = root_;
    QStringList chain;
    for (int depth = 0; depth < 32; ++depth) {
      auto *reply = xcb_query_pointer_reply(conn_, xcb_query_pointer(conn_, window), nullptr);
      const xcb_window_t child = reply ? reply->child : xcb_window_t(XCB_WINDOW_NONE);
      if (reply) chain << QStringLiteral("0x%1@%2,%3").arg(child, 0, 16).arg(reply->root_x).arg(reply->root_y);
      std::free(reply);
      if (child == XCB_WINDOW_NONE) break;
      if (own.contains(child)) {
        if (child == target_) return true;
        break;
      }
      window = child;
    }
    if (!report) return false;
    QStringList ids;
    for (auto id : own) ids << QStringLiteral("0x%1").arg(id, 0, 16);
    std::cout << "NATIVE-POINTER chain=" << chain.join(' ').toStdString() << " target=0x" << std::hex << target_ << std::dec
              << " own=" << ids.join(' ').toStdString() << std::endl;
    return false;
  }
  uint8_t keycode(uint32_t sym) {
    if (!mapping_) {
      const auto *setup = xcb_get_setup(conn_);
      minKeycode_ = setup->min_keycode;
      mapping_.reset(xcb_get_keyboard_mapping_reply(conn_, xcb_get_keyboard_mapping(conn_, setup->min_keycode,
          setup->max_keycode - setup->min_keycode + 1), nullptr));
      require(bool(mapping_), "cannot read X11 keyboard mapping");
    }
    const auto *syms = xcb_get_keyboard_mapping_keysyms(mapping_.get());
    for (int i = 0; i < xcb_get_keyboard_mapping_keysyms_length(mapping_.get()); ++i)
      if (syms[i] == sym) return uint8_t(minKeycode_ + i / mapping_->keysyms_per_keycode);
    throw std::runtime_error("test key unavailable");
  }
  void inject(uint8_t type, uint8_t detail, int x = 0, int y = 0) {
    if (type != XCB_BUTTON_RELEASE && type != XCB_KEY_RELEASE) {
      require(ownsActiveWindow(), "test window is not the active window; native input stopped");
      if (guard_) guard_();
    }
    // A window that just mapped or raised can take a moment to be on top.
    if (type == XCB_BUTTON_PRESS)
      require(waitFor([&] { return pointerOverTarget(false); }, 2000) || pointerOverTarget(true),
              "pointer is not over a test window; click stopped");
    auto *error = xcb_request_check(conn_, fake_(conn_, type, detail, XCB_CURRENT_TIME, root_, x, y, 0));
    const bool ok = !error;
    std::free(error);
    require(ok, "XTEST input refused");
    if (type == XCB_BUTTON_PRESS) buttons_.insert(detail);
    if (type == XCB_BUTTON_RELEASE) buttons_.remove(detail);
    if (type == XCB_KEY_PRESS) keys_.insert(detail);
    if (type == XCB_KEY_RELEASE) keys_.remove(detail);
    xcb_flush(conn_);
  }

  QLibrary xtest_{QStringLiteral("xcb-xtest"), 0};
  FakeInput fake_ = nullptr;
  xcb_connection_t *conn_ = nullptr;
  xcb_window_t root_ = XCB_WINDOW_NONE;
  xcb_atom_t activeAtom_ = XCB_ATOM_NONE;
  xcb_window_t target_ = XCB_WINDOW_NONE;
  std::function<void()> guard_;
  std::unique_ptr<xcb_get_keyboard_mapping_reply_t, decltype(&std::free)> mapping_{nullptr, &std::free};
  uint8_t minKeycode_ = 0;
  QSet<uint8_t> buttons_, keys_;
};

