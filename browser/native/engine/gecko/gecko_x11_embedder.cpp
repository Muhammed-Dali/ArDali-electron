#include "engine/gecko/gecko_x11_embedder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QGuiApplication>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QWidget>
#include <QWindow>

#include <xcb/res.h>

#include <cstdlib>
#include <cstring>
#include <memory>

Q_LOGGING_CATEGORY(lcGeckoX11, "dalinira.gecko.x11")

namespace dalinira::engine {

namespace {

template <typename T>
using XcbReply = std::unique_ptr<T, decltype(&std::free)>;

template <typename T>
XcbReply<T> reply(T *ptr) {
  return XcbReply<T>(ptr, &std::free);
}

QString hexWindow(xcb_window_t window) {
  return QStringLiteral("0x%1").arg(window, 0, 16);
}

}  // namespace

GeckoX11Embedder::GeckoX11Embedder(QObject *parent) : GeckoPresentationBackend(parent) {
  // Other platforms (offscreen, Wayland) may still answer the X11 interface,
  // without a connection.
  auto *x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
  if (QGuiApplication::platformName() == QLatin1String("xcb") && x11 && x11->connection()) {
    conn_ = x11->connection();
    root_ = xcb_setup_roots_iterator(xcb_get_setup(conn_)).data->root;
  }
  if (QCoreApplication::instance()) QCoreApplication::instance()->installNativeEventFilter(this);
}

GeckoX11Embedder::~GeckoX11Embedder() {
  if (QCoreApplication::instance()) {
    QCoreApplication::instance()->removeNativeEventFilter(this);
  }
}

QWidget *GeckoX11Embedder::attach(qint64 pid, const QString &tag, QWidget *parent, QString *why) {
  const auto found = findHostWindow(pid, tag, why);
  if (!found) return nullptr;
  return embed(*found, parent);
}

bool GeckoX11Embedder::isUsable(QString *why) const {
  if (!conn_) {
    *why = QStringLiteral("Qt is not running on xcb");
    return false;
  }
  const xcb_query_extension_reply_t *res = xcb_get_extension_data(conn_, &xcb_res_id);
  if (!res || !res->present) {
    *why = QStringLiteral("X server lacks the X-Resource extension (window ownership check)");
    return false;
  }
  return true;
}

xcb_atom_t GeckoX11Embedder::atom(const char *name) const {
  auto r = reply(xcb_intern_atom_reply(conn_, xcb_intern_atom(conn_, 0, std::strlen(name), name), nullptr));
  return r ? r->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
}

QByteArray GeckoX11Embedder::property(xcb_window_t window, xcb_atom_t prop, xcb_atom_t type) const {
  auto r = reply(xcb_get_property_reply(
      conn_, xcb_get_property(conn_, 0, window, prop, type, 0, 4096), nullptr));
  if (!r || r->type == XCB_ATOM_NONE) {
    return {};
  }
  return QByteArray(static_cast<const char *>(xcb_get_property_value(r.get())),
                    xcb_get_property_value_length(r.get()));
}

QList<xcb_window_t> GeckoX11Embedder::clientList() const {
  const QByteArray data = property(root_, atom("_NET_CLIENT_LIST"), XCB_ATOM_WINDOW);
  QList<xcb_window_t> windows;
  const auto *ids = reinterpret_cast<const xcb_window_t *>(data.constData());
  for (qsizetype i = 0; i < data.size() / qsizetype(sizeof(xcb_window_t)); ++i) {
    windows.append(ids[i]);
  }
  return windows;
}

QList<xcb_window_t> GeckoX11Embedder::topLevelCandidates() const {
  // Managed windows may live under WM frames. A display awaiting adoption
  // is deliberately never mapped, so a WM will not list it as a client.
  // Include root children too; identity, uniqueness and server PID checks
  // below apply equally to these candidates. Discovery must not require
  // briefly displaying the host as a standalone desktop window.
  QList<xcb_window_t> windows = hasWindowManager() ? clientList() : QList<xcb_window_t>{};
  auto tree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, root_), nullptr));
  if (tree) {
    const xcb_window_t *children = xcb_query_tree_children(tree.get());
    for (int i = 0; i < xcb_query_tree_children_length(tree.get()); ++i) {
      if (!windows.contains(children[i])) windows.append(children[i]);
    }
  }
  return windows;
}

bool GeckoX11Embedder::hasWindowManager() const {
  return !property(root_, atom("_NET_SUPPORTING_WM_CHECK"), XCB_ATOM_WINDOW).isEmpty();
}

qint64 GeckoX11Embedder::serverPidOf(xcb_window_t window) const {
  auto version = reply(xcb_res_query_version_reply(conn_, xcb_res_query_version(conn_, 1, 2), nullptr));
  if (!version) {
    return -1;
  }
  xcb_res_client_id_spec_t spec{window, XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID};
  auto r = reply(xcb_res_query_client_ids_reply(conn_, xcb_res_query_client_ids(conn_, 1, &spec), nullptr));
  if (!r) {
    return -1;
  }
  for (auto it = xcb_res_query_client_ids_ids_iterator(r.get()); it.rem; xcb_res_client_id_value_next(&it)) {
    if ((it.data->spec.mask & XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID) &&
        xcb_res_client_id_value_value_length(it.data) >= 1) {
      return xcb_res_client_id_value_value(it.data)[0];
    }
  }
  return -1;
}

std::optional<GeckoX11Embedder::HostWindow> GeckoX11Embedder::findHostWindow(qint64 pid, const QString &name,
                                                                   QString *why) const {
  if (!isUsable(why)) return std::nullopt;
  const xcb_atom_t pidAtom = atom("_NET_WM_PID");
  const xcb_atom_t nameAtom = atom("_NET_WM_NAME");
  const xcb_atom_t utf8 = atom("UTF8_STRING");
  QList<HostWindow> matches;
  int forPid = 0;
  for (xcb_window_t window : topLevelCandidates()) {
    const QByteArray pidData = property(window, pidAtom, XCB_ATOM_CARDINAL);
    if (pidData.size() != 4 || *reinterpret_cast<const quint32 *>(pidData.constData()) != pid) {
      continue;
    }
    ++forPid;
    const QString windowName = QString::fromUtf8(property(window, nameAtom, utf8));
    if (windowName == name) {
      matches.append({window, pid, 0, windowName, 0});
    }
  }
  if (matches.size() != 1) {
    *why = QStringLiteral("%1 windows match pid %2 and the window tag (%3 windows for that pid)")
               .arg(matches.size())
               .arg(pid)
               .arg(forPid);
    return std::nullopt;
  }
  HostWindow found = matches.first();
  found.candidatesForPid = forPid;
  found.serverPid = serverPidOf(found.window);
  if (found.serverPid != pid) {
    *why = QStringLiteral("X server reports owner pid %1 for %2, expected %3")
               .arg(found.serverPid)
               .arg(hexWindow(found.window))
               .arg(pid);
    return std::nullopt;
  }
  auto attrs = reply(xcb_get_window_attributes_reply(
      conn_, xcb_get_window_attributes(conn_, found.window), nullptr));
  if (!attrs || attrs->override_redirect) {
    *why = QStringLiteral("candidate window is override-redirect or gone");
    return std::nullopt;
  }
  return found;
}

QWidget *GeckoX11Embedder::embed(const HostWindow &host, QWidget *parent) {
  if (!conn_ || !host.window || !parent) return nullptr;
  window_ = host.window;
  topLevel_ = parent->window();
  // Observe the window's lifecycle on our own connection without disturbing
  // whatever event mask Qt itself selected on it.
  auto attrs = reply(xcb_get_window_attributes_reply(
      conn_, xcb_get_window_attributes(conn_, window_), nullptr));
  const uint32_t mask = (attrs ? attrs->your_event_mask : 0) | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                        XCB_EVENT_MASK_FOCUS_CHANGE;
  xcb_change_window_attributes(conn_, window_, XCB_CW_EVENT_MASK, &mask);

  QWindow *foreign = QWindow::fromWinId(window_);
  foreign->setObjectName(QStringLiteral("gecko-host-window"));
  QWidget *container = QWidget::createWindowContainer(foreign, parent);
  container->setObjectName(QStringLiteral("gecko-container"));
  container_ = container;
  reassertedFor_ = {};
  reasserts_ = 0;
  reassertPending_ = false;
  geometryRefused_ = false;
  correctionLanded_.invalidate();
  container->setFocusPolicy(Qt::StrongFocus);
  container->setMinimumSize(200, 150);

  grabbed_ = false;
  if (clickFocus_) {
    // Click-to-focus as X11 window managers do it: a synchronous passive
    // button grab lets us move X input focus to the embedded window, after
    // which ReplayPointer delivers the original click to it unchanged.
    xcb_void_cookie_t cookie = xcb_grab_button_checked(
        conn_, 0, window_, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_SYNC, XCB_GRAB_MODE_ASYNC,
        XCB_NONE, XCB_NONE, XCB_BUTTON_INDEX_ANY, XCB_MOD_MASK_ANY);
    std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(conn_, cookie),
                                                                    &std::free);
    grabbed_ = !error;
  }
  xcb_flush(conn_);
  qCDebug(lcGeckoX11) << "embedded" << hexWindow(window_) << "owner" << host.serverPid
                    << "windows for pid" << host.candidatesForPid << "click focus grab" << grabbed_;
  return container;
}

void GeckoX11Embedder::reassertContainerSize(uint16_t width, uint16_t height) {
  if (!conn_ || !window_ || !container_ || !container_->isVisible() || container_->width() <= 0 ||
      container_->height() <= 0) return;
  const QSize expected = hostNativeSize(container_);
  {
    // ConfigureNotify is historical, including notifications from Qt's own
    // resize connection. A burst of old sizes must not consume the client's
    // correction budget once the server already has the current size. This
    // reply also orders our preceding corrections on the same connection.
    const auto live = reply(xcb_get_geometry_reply(conn_, xcb_get_geometry(conn_, window_), nullptr));
    if (!live) return;
    width = live->width;
    height = live->height;
  }
  constexpr qint64 kFightWindowMs = 250;
  if (expected == QSize(width, height)) {
    // Count server-observed corrections, not queued notifications. Duplicate
    // matching notifications must not reset a genuine fight's budget either.
    if (reassertPending_) { reassertPending_ = false; correctionLanded_.start(); }
    return;
  }
  // A new container size, or a self-resize long after our last correction
  // landed: a new episode, corrected again (a measurement of event arrival,
  // not a timer).
  // Once refused, only an explicit presentation retry or a new container
  // size starts over: ordinary reconciliation cannot replenish the budget.
  if (expected != reassertedFor_ ||
      (!reassertPending_ && !geometryRefused_ &&
       (!correctionLanded_.isValid() || correctionLanded_.elapsed() > kFightWindowMs))) {
    reassertedFor_ = expected;
    reasserts_ = 0;
    geometryRefused_ = false;
  }
  if (++reasserts_ > 4) {
    // A client that fights every correction: stop, and say so (the surface
    // shows it instead of a page silently left at the wrong size).
    if (!geometryRefused_) {
      geometryRefused_ = true;
      qCWarning(lcGeckoX11) << "the embedded window keeps resizing itself to" << width << "x" << height
                            << "instead of" << expected;
      emit embeddedGeometryRefused(QStringLiteral("%1x%2 instead of %3x%4").arg(width).arg(height)
                                       .arg(expected.width()).arg(expected.height()));
    }
    return;
  }
  const uint32_t values[] = {uint32_t(expected.width()), uint32_t(expected.height())};
  xcb_configure_window(conn_, window_, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
  xcb_flush(conn_);
  reassertPending_ = true;
  qCDebug(lcGeckoX11) << "embedded window resized to" << width << "x" << height << "by another client; restored"
                      << expected;
}

void GeckoX11Embedder::retryGeometry() {
  reassertedFor_ = {};
  reasserts_ = 0;
  reassertPending_ = false;
  geometryRefused_ = false;
  correctionLanded_.invalidate();
  // A refused client may still have the same wrong size and emit no further
  // ConfigureNotify. Reconcile it when this retry's container becomes visible.
}

bool GeckoX11Embedder::needsOverlayRestack(const QList<xcb_window_t> &order,
                                              xcb_window_t page, xcb_window_t overlay) {
  const int pageIndex = order.indexOf(page), overlayIndex = order.indexOf(overlay);
  return page && overlay && page != overlay && pageIndex >= 0 && overlayIndex >= 0 && pageIndex > overlayIndex;
}

void GeckoX11Embedder::synchronizePresentation(QWidget *container) {
  if (!conn_ || !window_ || !topLevel_ || !topLevel_->isVisible() || !container ||
      !container->isVisible() || container->window() != topLevel_) return;
  auto tree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, window_), nullptr));
  // Never map the host as a standalone window while it is being detached.
  if (!tree || tree->parent == root_) return;
  reassertContainerSize(0, 0);
  xcb_map_window(conn_, window_);
  const uint32_t above = XCB_STACK_MODE_ABOVE;
  xcb_configure_window(conn_, window_, XCB_CONFIG_WINDOW_STACK_MODE, &above);
  xcb_flush(conn_);
}

bool GeckoX11Embedder::keepBelowOverlay(QWidget *overlay) {
  if (!conn_ || !window_ || !topLevel_ || !overlay || overlay->window() != topLevel_ ||
      !overlay->isVisible() || !overlay->internalWinId() ||
      !overlay->property("daliniraNativeOverlay").toBool()) return false;
  const auto id = static_cast<xcb_window_t>(overlay->internalWinId());
  const auto owner = static_cast<xcb_window_t>(topLevel_->internalWinId());
  auto pageTree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, window_), nullptr));
  auto overlayTree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, id), nullptr));
  if (!owner || !pageTree || !overlayTree || pageTree->parent != owner || overlayTree->parent != owner)
    return false;
  auto siblings = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, owner), nullptr));
  if (!siblings) return false;
  QList<xcb_window_t> order;
  const auto *children = xcb_query_tree_children(siblings.get());
  for (int i = 0; i < xcb_query_tree_children_length(siblings.get()); ++i) order.append(children[i]);
  if (!needsOverlayRestack(order, window_, id)) return true;
  // Lift the overlay above Gecko. Lowering Gecko below the overlay can also
  // put it beneath an opaque Qt content/backing sibling between the two,
  // leaving both websites and New Tab showing only the dark Qt background.
  // QWidget::raise() can be a no-op here because its cached order does not
  // include stacking changes made by the foreign window.
  // Move the registered overlays above this one together, bottom to top,
  // so a sidebar cannot overtake a popup that was above it. Update Qt's
  // sibling order too: otherwise its backing-store clipping can still treat
  // the overlay as obscured by the opaque Qt sibling we just lifted it over.
  xcb_window_t below = window_;
  for (int i = order.indexOf(id); i < order.size(); ++i) {
    const auto candidate = order.at(i);
    QWidget *widget = QWidget::find(candidate);
    if (candidate != id && (!widget || widget->window() != topLevel_ || !widget->isVisible() ||
                           !widget->property("daliniraNativeOverlay").toBool())) continue;
    if (widget) widget->raise();
    const uint32_t values[] = { below, XCB_STACK_MODE_ABOVE };
    auto error = reply(xcb_request_check(conn_, xcb_configure_window_checked(
        conn_, candidate, XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, values)));
    if (error) return false;
    below = candidate;
  }
  xcb_flush(conn_);
  return true;
}

void GeckoX11Embedder::forget() {
  if (window_ && grabbed_) {
    xcb_ungrab_button(conn_, XCB_BUTTON_INDEX_ANY, window_, XCB_MOD_MASK_ANY);
    xcb_flush(conn_);
  }
  window_ = 0;
  topLevel_.clear();
  container_.clear();
  grabbed_ = false;
  returningToQt_ = false;
}

xcb_window_t GeckoX11Embedder::inputFocus() const {
  if (!conn_) return 0;
  auto r = reply(xcb_get_input_focus_reply(conn_, xcb_get_input_focus(conn_), nullptr));
  return r ? r->focus : 0;
}

xcb_window_t GeckoX11Embedder::focusWithinEmbedded() const {
  const xcb_window_t focus = inputFocus();
  xcb_window_t current = focus;
  for (int depth = 0; current && current != XCB_INPUT_FOCUS_POINTER_ROOT && current != root_ && depth < 16; ++depth) {
    if (current == window_) return window_;
    auto tree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, current), nullptr));
    if (!tree) break;
    current = tree->parent;
  }
  return focus;
}

bool GeckoX11Embedder::isFocusMoveIntoEmbedded(const xcb_focus_out_event_t &event, xcb_window_t topLevel,
                                               xcb_window_t embedded, xcb_window_t focus) {
  // Leaving for another application or the window manager is NotifyNonlinear*
  // (or NotifyAncestor/Virtual); only NotifyInferior stays inside the window.
  return topLevel && embedded && event.event == topLevel && event.detail == XCB_NOTIFY_DETAIL_INFERIOR &&
         focus == embedded;
}

bool GeckoX11Embedder::isFocusReturnToTopLevel(const xcb_focus_out_event_t &event, xcb_window_t embedded,
                                               xcb_window_t topLevel, xcb_window_t focus) {
  // NotifyAncestor: to a window the page is inside of; only Qt's top-level
  // itself counts (not the root, another window or application). Grab and
  // ungrab FocusOuts (menus, the window manager's own grabs) never do.
  return embedded && topLevel && event.event == embedded && event.detail == XCB_NOTIFY_DETAIL_ANCESTOR &&
         event.mode == XCB_NOTIFY_MODE_NORMAL && focus == topLevel;
}

bool GeckoX11Embedder::topLevelHasKeyboard() const {
  return window_ && topLevel_ && topLevel_->internalWinId() &&
         inputFocus() == static_cast<xcb_window_t>(topLevel_->internalWinId());
}

bool GeckoX11Embedder::keyboardInTopLevel() const {
  // The X server's input focus now (Qt's xcb integration reports a FocusOut
  // to another application only after a delay): our top level or a window
  // inside it, never PointerRoot, None or another client's window.
  if (!conn_ || !topLevel_ || !topLevel_->internalWinId()) return false;
  const auto top = static_cast<xcb_window_t>(topLevel_->internalWinId());
  xcb_window_t current = inputFocus();
  for (int depth = 0; current && current != XCB_INPUT_FOCUS_POINTER_ROOT && current != root_ && depth < 32; ++depth) {
    if (current == top) return true;
    auto tree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, current), nullptr));
    if (!tree) break;
    current = tree->parent;
  }
  return false;
}

bool GeckoX11Embedder::focusEmbedded() {
  if (!window_) return false;
  // Qt's connection: the container's pending map goes first.
  auto attrs = reply(xcb_get_window_attributes_reply(conn_, xcb_get_window_attributes(conn_, window_), nullptr));
  if (!attrs || attrs->map_state != XCB_MAP_STATE_VIEWABLE) return false;
  // CurrentTime: the focus moves only between windows of this top level (the
  // caller checked that the X focus is in it, keyboardInTopLevel), so no
  // other client's newer focus can be overridden. Qt exposes no public last
  // server timestamp, and a timestamp older than the window manager's last
  // focus change would make the server ignore the request. Revert-to-parent:
  // when GTK withdraws or the view hides the page, the keyboard falls back
  // to DaliNira's own window, not to PointerRoot/None.
  xcb_set_input_focus(conn_, XCB_INPUT_FOCUS_PARENT, window_, XCB_CURRENT_TIME);
  xcb_flush(conn_);
  returningToQt_ = false;
  return true;
}

void GeckoX11Embedder::focusQt(QWidget *topLevel) {
  if (!conn_ || !topLevel) return;
  xcb_set_input_focus(conn_, XCB_INPUT_FOCUS_PARENT, static_cast<xcb_window_t>(topLevel->winId()),
                      XCB_CURRENT_TIME);
  xcb_flush(conn_);
  returningToQt_ = true;
}

QJsonObject GeckoX11Embedder::inspect(QWidget *topLevel, QWidget *container) const {
  QJsonObject out;
  if (!window_) {
    return out;
  }
  out.insert(QStringLiteral("window"), hexWindow(window_));
  const xcb_window_t qtTop = topLevel ? static_cast<xcb_window_t>(topLevel->winId()) : 0;
  const xcb_window_t containerNative =
      container && container->internalWinId() ? static_cast<xcb_window_t>(container->internalWinId()) : 0;
  QJsonArray chain;
  bool insideQtTopLevel = false;
  xcb_window_t current = window_;
  for (int depth = 0; depth < 16; ++depth) {
    auto tree = reply(xcb_query_tree_reply(conn_, xcb_query_tree(conn_, current), nullptr));
    if (!tree) {
      break;
    }
    const xcb_window_t parent = tree->parent;
    QString label = hexWindow(parent);
    if (parent == qtTop) {
      label += QStringLiteral(" (Qt top-level)");
      insideQtTopLevel = true;
    } else if (parent == containerNative) {
      label += QStringLiteral(" (container)");
    } else if (parent == root_) {
      label += QStringLiteral(" (root)");
    }
    chain.append(label);
    if (parent == root_ || parent == 0) {
      break;
    }
    current = parent;
  }
  out.insert(QStringLiteral("parentChain"), chain);
  out.insert(QStringLiteral("insideQtTopLevel"), insideQtTopLevel);

  auto geometry = reply(xcb_get_geometry_reply(conn_, xcb_get_geometry(conn_, window_), nullptr));
  auto translated = reply(xcb_translate_coordinates_reply(
      conn_, xcb_translate_coordinates(conn_, window_, root_, 0, 0), nullptr));
  if (geometry && translated) {
    out.insert(QStringLiteral("geometry"), QJsonObject{{"x", translated->dst_x},
                                                       {"y", translated->dst_y},
                                                       {"width", geometry->width},
                                                       {"height", geometry->height}});
  }
  auto attrs = reply(xcb_get_window_attributes_reply(
      conn_, xcb_get_window_attributes(conn_, window_), nullptr));
  if (attrs) {
    out.insert(QStringLiteral("viewable"), attrs->map_state == XCB_MAP_STATE_VIEWABLE);
    out.insert(QStringLiteral("overrideRedirect"), bool(attrs->override_redirect));
  }
  out.insert(QStringLiteral("windowManagerPresent"), hasWindowManager());
  out.insert(QStringLiteral("managedByWindowManager"), clientList().contains(window_));
  const xcb_window_t focus = inputFocus();
  out.insert(QStringLiteral("inputFocus"), hexWindow(focus));
  out.insert(QStringLiteral("inputFocusOnEmbedded"), focus == window_);
  return out;
}

bool GeckoX11Embedder::nativeEventFilter(const QByteArray &eventType, void *message, qintptr *) {
  if (!window_ || eventType != "xcb_generic_event_t") {
    return false;
  }
  auto *event = static_cast<xcb_generic_event_t *>(message);
  switch (event->response_type & ~0x80) {
    case XCB_CONFIGURE_NOTIFY: {
      const auto *configure = reinterpret_cast<xcb_configure_notify_event_t *>(event);
      if (configure->window == window_) {
        reassertContainerSize(configure->width, configure->height);
        emit embeddedStackingChanged();
      }
      break;
    }
    case XCB_BUTTON_PRESS: {
      auto *press = reinterpret_cast<xcb_button_press_event_t *>(event);
      if (grabbed_ && press->event == window_) {
        xcb_set_input_focus(conn_, XCB_INPUT_FOCUS_PARENT, window_, press->time);
        returningToQt_ = false;
        xcb_allow_events(conn_, XCB_ALLOW_REPLAY_POINTER, press->time);
        xcb_flush(conn_);
        emit embeddedClicked();
        return true;
      }
      break;
    }
    case XCB_FOCUS_OUT: {
      auto *out = reinterpret_cast<xcb_focus_out_event_t *>(event);
      const auto top = topLevel_ ? static_cast<xcb_window_t>(topLevel_->internalWinId()) : xcb_window_t(0);
      // (Only a move inside the window costs a round trip to the X server.)
      if (top && out->event == top && out->detail == XCB_NOTIFY_DETAIL_INFERIOR &&
          isFocusMoveIntoEmbedded(*out, top, window_, focusWithinEmbedded())) {
        qCDebug(lcGeckoX11) << "the page took the keyboard: the window stays active";
        return true;
      }
      if (window_ && out->event == window_ && out->detail == XCB_NOTIFY_DETAIL_ANCESTOR) {
        if (returningToQt_) {
          returningToQt_ = false;  // DaliNira gave Qt the keyboard back
        } else if (isFocusReturnToTopLevel(*out, window_, top, inputFocus())) {
          qCDebug(lcGeckoX11) << "the page lost the keyboard to its own top level" << hexWindow(top)
                              << QDateTime::currentMSecsSinceEpoch();
          emit embeddedFocusReturnedToTopLevel(topLevel_.data());
        }
      }
      [[fallthrough]];
    }
    case XCB_FOCUS_IN: {
      auto *focus = reinterpret_cast<xcb_focus_in_event_t *>(event);
      if (focus->event == window_) {
        qCDebug(lcGeckoX11) << "focus" << ((event->response_type & ~0x80) == XCB_FOCUS_IN ? "in" : "out")
                          << focus->detail << focus->mode;
      }
      break;
    }
    case XCB_REPARENT_NOTIFY: {
      auto *rep = reinterpret_cast<xcb_reparent_notify_event_t *>(event);
      if (rep->window == window_) {
        qCDebug(lcGeckoX11) << "reparented to" << hexWindow(rep->parent);
        emit embeddedStackingChanged();
      }
      break;
    }
    case XCB_UNMAP_NOTIFY: {
      auto *unmap = reinterpret_cast<xcb_unmap_notify_event_t *>(event);
      if (unmap->window == window_) {
        qCDebug(lcGeckoX11) << "unmapped";
      }
      break;
    }
    case XCB_MAP_NOTIFY: {
      auto *map = reinterpret_cast<xcb_map_notify_event_t *>(event);
      const auto top = topLevel_ ? static_cast<xcb_window_t>(topLevel_->internalWinId()) : xcb_window_t(0);
      if (map->window == window_) {
        qCDebug(lcGeckoX11) << "mapped";
        emit embeddedStackingChanged();
      }
      // The page window, the top level, or any of DaliNira's native windows in
      // that top level (the container's or an intermediate native ancestor's,
      // which Qt may map last).
      const QWidget *mapped = QWidget::find(static_cast<WId>(map->window));
      if (window_ && (map->window == window_ || (top && map->window == top) ||
                      (mapped && topLevel_ && mapped->window() == topLevel_.data()))) {
        // Qt maps native children asynchronously and GTK may withdraw and
        // re-map its window: only a window that is viewable now (all of its
        // ancestors mapped) can take the keyboard.
        auto attrs = reply(xcb_get_window_attributes_reply(
            conn_, xcb_get_window_attributes(conn_, window_), nullptr));
        if (attrs && attrs->map_state == XCB_MAP_STATE_VIEWABLE) emit embeddedViewable();
      }
      break;
    }
    case XCB_DESTROY_NOTIFY: {
      auto *destroy = reinterpret_cast<xcb_destroy_notify_event_t *>(event);
      if (destroy->window == window_) {
        window_ = 0;
        topLevel_.clear();
        grabbed_ = false;
        emit embeddedGone(QStringLiteral("embedded window destroyed"));
      }
      break;
    }
  }
  return false;
}

}  // namespace dalinira::engine
