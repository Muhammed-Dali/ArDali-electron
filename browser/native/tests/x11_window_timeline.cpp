// X11 window timeline for the sealed startup measurement, and a passive
// observer for a real desktop.
//
// Records, with millisecond wall-clock times, every window creation, map,
// unmap, reparent, configure and destruction on the X server from ANY client.
// For DaliNira's own windows it also records the owning process (X-Resource
// client PID, /proc comm), title/class/state changes, override-redirect,
// geometry and (when built with xcb-damage, outside --passive) XDamage
// activity. It never redirects, maps, moves or focuses anything. With
// --close-after it sends WM_DELETE_WINDOW once to the managed top-levels of
// one process (the harness's guarded shutdown request, what a WM sends).
//
// Usage: dalinira-x11-window-timeline OUT.jsonl [--duration MS]
//            [--close-after MS --close-comm COMM]
//            [--passive] [--redact-other --app /path/to/dalinira-browser]
//        dalinira-x11-window-timeline --wm   (the sealed run's test window manager)
//        dalinira-x11-window-timeline --fixture-window TITLE CLASS MS   (tests)
//
// --passive: read-only observer. No XDamage objects, no close request, no
//   atom is created (only existing atoms are looked up), and only the event
//   masks the timeline needs: SubstructureNotify on every window (to see
//   maps inside window-manager frames) and PropertyChange only on the root
//   and on DaliNira's own windows.
// --redact-other: a window is DaliNira's own only when its owning process's
//   resolved executable is exactly --app (the browser binary) or that process
//   descends from a process whose executable is --app (its Gecko host and
//   children). Every other window is written only as an opaque per-run index
//   ("o":N) with event timing: never its id, process, title, class, state or
//   geometry. Its properties are never read.
#include <xcb/xcb.h>
#if DALINIRA_TIMELINE_DAMAGE
#include <xcb/damage.h>
#endif
#include <xcb/res.h>

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

volatile sig_atomic_t gStop = 0;
void onSignal(int) { gStop = 1; }

long long nowMs(clockid_t clock) {
  timespec ts{};
  clock_gettime(clock, &ts);
  return static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::string jsonString(const std::string &in) {
  std::string out = "\"";
  for (unsigned char ch : in) {
    if (ch == '"' || ch == '\\') { out += '\\'; out += static_cast<char>(ch); }
    else if (ch < 0x20) { char buf[8]; std::snprintf(buf, sizeof buf, "\\u%04x", ch); out += buf; }
    else out += static_cast<char>(ch);
  }
  return out + "\"";
}

std::string resolvedExe(long long pid) {
  char buf[PATH_MAX] = {};
  const ssize_t n = readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), buf, sizeof buf - 1);
  return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

// The process's start time (clock ticks since boot, /proc/<pid>/stat field
// 22): with the pid it identifies one process, a reused pid gets a new one.
long long startTime(long long pid) {
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  std::string stat;
  std::getline(in, stat);
  const auto close = stat.rfind(')');
  if (close == std::string::npos) return -1;
  std::istringstream fields(stat.substr(close + 2));
  std::string field;
  for (int index = 3; fields >> field; ++index)
    if (index == 22) return std::atoll(field.c_str());
  return -1;
}

long long parentPid(long long pid) {
  std::ifstream in("/proc/" + std::to_string(pid) + "/status");
  std::string line;
  while (std::getline(in, line))
    if (line.rfind("PPid:", 0) == 0) return std::atoll(line.c_str() + 5);
  return 0;
}

struct Window {
  xcb_window_t parent = 0;
  long long pid = -1;
  std::string comm;
  int ours = -1;      // 1 DaliNira's own, 0 another client's, -1 not decided
  int opaque = 0;     // per-run index of another client's window
  bool selected = false;
  int mapped = -1;    // last logged map state (-1 unknown)
#if DALINIRA_TIMELINE_DAMAGE
  bool damaged = false;
  xcb_damage_damage_t damage = 0;
#endif
  int damageEvents = 0;
  long long lastDamageLog = 0;
};

class Timeline {
 public:
  // `fd`: the output file, created exclusively (owner-only) by the caller.
  Timeline(xcb_connection_t *c, int fd, bool passive, bool redact, const std::string &app, const std::string &runtime)
      : c_(c), fd_(fd), passive_(passive), redact_(redact), app_(app), runtime_(runtime) {
    root_ = xcb_setup_roots_iterator(xcb_get_setup(c_)).data->root;
    const char *names[] = {"_NET_WM_PID", "_NET_WM_NAME", "WM_NAME", "WM_CLASS", "WM_STATE", "_NET_WM_STATE",
                           "_NET_CLIENT_LIST", "_NET_ACTIVE_WINDOW", "UTF8_STRING", "WM_PROTOCOLS",
                           "WM_DELETE_WINDOW", "_NET_WM_WINDOW_TYPE"};
    for (const char *name : names) atoms_[name] = intern(name);
#if DALINIRA_TIMELINE_DAMAGE
    if (!passive_) {
      const auto *damage = xcb_get_extension_data(c_, &xcb_damage_id);
      if (damage && damage->present) {
        damageBase_ = damage->first_event;
        auto *v = xcb_damage_query_version_reply(c_, xcb_damage_query_version(c_, 1, 1), nullptr);
        damageOk_ = v != nullptr;
        std::free(v);
      }
    }
#endif
    const auto *res = xcb_get_extension_data(c_, &xcb_res_id);
    resOk_ = res && res->present;
    if (resOk_) {
      auto *v = xcb_res_query_version_reply(c_, xcb_res_query_version(c_, 1, 2), nullptr);
      resOk_ = v != nullptr;
      std::free(v);
    }
    std::ostringstream line;
    line << "\"ev\":\"start\",\"root\":" << root_ << ",\"damage\":" << (damageOk_ ? "true" : "false")
         << ",\"xres\":" << (resOk_ ? "true" : "false") << ",\"passive\":" << (passive_ ? "true" : "false")
         << ",\"redacted\":" << (redact_ ? "true" : "false") << ",\"selfPid\":" << (redact_ ? 0 : getpid());
    write(line.str());
    Window &root = windows_[root_];
    root.selected = true;
    root.ours = 1;  // the root is no client's window
    select(root_, XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE);
    adoptChildren(root_);
    xcb_flush(c_);
  }

  void run(long long durationMs, long long closeAfterMs, const std::string &closeComm) {
    const long long start = nowMs(CLOCK_MONOTONIC);
    bool closed = false;
    pollfd fd{xcb_get_file_descriptor(c_), POLLIN, 0};
    while (!gStop) {
      const long long elapsed = nowMs(CLOCK_MONOTONIC) - start;
      if (durationMs > 0 && elapsed >= durationMs) break;
      if (!closed && !passive_ && closeAfterMs > 0 && elapsed >= closeAfterMs) {
        closeClients(closeComm);
        closed = true;
      }
      while (xcb_generic_event_t *event = xcb_poll_for_event(c_)) {
        handle(event);
        std::free(event);
      }
      if (xcb_connection_has_error(c_)) {
        write("\"ev\":\"connection-lost\"");
        break;
      }
      xcb_flush(c_);
      poll(&fd, 1, 10);
    }
    if (redact_ && ownWindows_ == 0) {
      write("\"ev\":\"warning\",\"noOwnWindows\":true");
      std::fprintf(stderr, "x11-window-timeline: WARNING: no DaliNira window was observed (check --app and "
                           "--runtime-dir): this file is not evidence about DaliNira's windows\n");
    }
    write("\"ev\":\"stop\"");
  }

 private:
  xcb_atom_t intern(const char *name) {
    // Passive: look up only, never create an atom on the user's X server.
    auto *r = xcb_intern_atom_reply(c_, xcb_intern_atom(c_, passive_ ? 1 : 0, std::strlen(name), name), nullptr);
    const xcb_atom_t atom = r ? r->atom : XCB_ATOM_NONE;
    std::free(r);
    return atom;
  }

  void write(const std::string &body) {
    const std::string line = "{\"t\":" + std::to_string(nowMs(CLOCK_REALTIME)) + ",\"m\":" +
                             std::to_string(nowMs(CLOCK_MONOTONIC)) + "," + body + "}\n";
    for (size_t done = 0; done < line.size();) {
      const ssize_t n = ::write(fd_, line.data() + done, line.size() - done);
      if (n <= 0) { if (n < 0 && errno == EINTR) continue; gStop = 1; return; }
      done += size_t(n);
    }
  }

  void select(xcb_window_t window, uint32_t mask) {
    xcb_change_window_attributes(c_, window, XCB_CW_EVENT_MASK, &mask);
  }

  std::string property(xcb_window_t window, xcb_atom_t prop, xcb_atom_t type) {
    if (prop == XCB_ATOM_NONE) return {};
    auto *r = xcb_get_property_reply(c_, xcb_get_property(c_, 0, window, prop, type, 0, 1024), nullptr);
    std::string value;
    if (r && r->type != XCB_ATOM_NONE)
      value.assign(static_cast<const char *>(xcb_get_property_value(r)), xcb_get_property_value_length(r));
    std::free(r);
    return value;
  }

  long long ownerPid(xcb_window_t window) {
    if (!resOk_) return -1;
    xcb_res_client_id_spec_t spec{window, XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID};
    auto *r = xcb_res_query_client_ids_reply(c_, xcb_res_query_client_ids(c_, 1, &spec), nullptr);
    long long pid = -1;
    if (r) {
      for (auto it = xcb_res_query_client_ids_ids_iterator(r); it.rem; xcb_res_client_id_value_next(&it)) {
        if ((it.data->spec.mask & XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID) &&
            xcb_res_client_id_value_value_length(it.data) >= 1)
          pid = xcb_res_client_id_value_value(it.data)[0];
      }
    }
    std::free(r);
    return pid;
  }

  static std::string commOf(long long pid) {
    if (pid <= 0) return {};
    std::ifstream in("/proc/" + std::to_string(pid) + "/comm");
    std::string comm;
    std::getline(in, comm);
    return comm;
  }

  // DaliNira's own process: the --app executable itself or a descendant of it.
  // DaliNira's own process: the --app executable itself, or a process whose
  // executable lies under --runtime-dir (the Gecko host tree) and descends
  // from an --app process. Anything else the browser starts (xdg-open, file
  // managers, mail clients) is another application. Unknown: not own.
  bool ownProcess(long long pid) {
    if (pid <= 0 || app_.empty()) return false;
    const std::pair<long long, long long> key{pid, startTime(pid)};
    if (key.second < 0) return false;
    auto cached = ownPids_.find(key);
    if (cached != ownPids_.end()) return cached->second;
    const std::string exe = resolvedExe(pid);
    bool own = exe == app_;
    if (!own && !runtime_.empty() && exe.rfind(runtime_ + "/", 0) == 0) {
      for (long long p = parentPid(pid), depth = 0; p > 1 && depth < 64; p = parentPid(p), ++depth) {
        if (resolvedExe(p) == app_) { own = true; break; }
      }
    }
    ownPids_[key] = own;
    return own;
  }

  // Decides once, at first sight, whose window this is.
  Window &classify(xcb_window_t window) {
    Window &w = windows_[window];
    if (w.ours >= 0) return w;
    const long long pid = ownerPid(window);
    if (!redact_ || ownProcess(pid)) {
      if (redact_) ++ownWindows_;
      w.ours = 1;
      w.pid = pid;
      w.comm = commOf(pid);
    } else {
      w.ours = 0;
      w.opaque = ++opaqueCount_;
    }
    return w;
  }

  // The window as written: its id for DaliNira's own, else an opaque index.
  std::string ref(xcb_window_t window, const char *idKey = "w", const char *opaqueKey = "o") {
    if (window == 0 || window == root_) return std::string("\"") + idKey + "\":" + std::to_string(window);
    Window &w = classify(window);
    return w.ours ? std::string("\"") + idKey + "\":" + std::to_string(window)
                  : std::string("\"") + opaqueKey + "\":" + std::to_string(w.opaque);
  }
  bool ours(xcb_window_t window) { return window == root_ || classify(window).ours == 1; }

  std::string geometryOf(int x, int y, int w, int h) {
    std::ostringstream s;
    s << ",\"x\":" << x << ",\"y\":" << y << ",\"wd\":" << w << ",\"h\":" << h;
    return s.str();
  }

  // Identity of DaliNira's own window as seen now (never for another client).
  void info(xcb_window_t window, const char *why) {
    Window &w = classify(window);
    if (!w.ours) return;
    auto *attrs = xcb_get_window_attributes_reply(c_, xcb_get_window_attributes(c_, window), nullptr);
    auto *geometry = xcb_get_geometry_reply(c_, xcb_get_geometry(c_, window), nullptr);
    auto *onRoot = xcb_translate_coordinates_reply(c_, xcb_translate_coordinates(c_, window, root_, 0, 0), nullptr);
    std::string netPid = property(window, atoms_["_NET_WM_PID"], XCB_ATOM_CARDINAL);
    std::string wmClass = property(window, atoms_["WM_CLASS"], XCB_ATOM_STRING);
    for (char &ch : wmClass) if (ch == '\0') ch = '.';
    std::string name = property(window, atoms_["_NET_WM_NAME"], atoms_["UTF8_STRING"]);
    if (name.empty()) name = property(window, atoms_["WM_NAME"], XCB_ATOM_STRING);
    std::ostringstream line;
    line << "\"ev\":\"info\",\"why\":\"" << why << "\",\"w\":" << window << ",\"pid\":" << w.pid
         << ",\"comm\":" << jsonString(w.comm)
         << ",\"netPid\":" << (netPid.size() == 4 ? *reinterpret_cast<const uint32_t *>(netPid.data()) : 0)
         << ",\"class\":" << jsonString(wmClass);
    if (!redact_) {
      line << ",\"name\":" << jsonString(name.substr(0, 120));
    } else if (name.empty() || name.rfind("DNG-HOST ", 0) == 0) {
      // The host display's tag never; page and browser titles never.
      line << ",\"name\":" << jsonString(name.empty() ? std::string() : std::string("DNG-HOST"));
    } else {
      line << ",\"name\":\"<redacted>\",\"nameLength\":" << name.size();
    }
    if (attrs) {
      line << ",\"or\":" << (attrs->override_redirect ? "true" : "false") << ",\"mapState\":" << int(attrs->map_state)
           << ",\"inputOnly\":" << (attrs->_class == XCB_WINDOW_CLASS_INPUT_ONLY ? "true" : "false");
    }
    if (geometry) line << geometryOf(geometry->x, geometry->y, geometry->width, geometry->height);
    if (onRoot) line << ",\"rootX\":" << onRoot->dst_x << ",\"rootY\":" << onRoot->dst_y;
    write(line.str());
    if (attrs && attrs->_class != XCB_WINDOW_CLASS_INPUT_ONLY) maybeDamage(window, w);
    std::free(attrs);
    std::free(geometry);
    std::free(onRoot);
  }

  void maybeDamage(xcb_window_t window, Window &w) {
#if DALINIRA_TIMELINE_DAMAGE
    if (passive_ || !damageOk_ || w.damaged || window == root_) return;
    if (w.comm == "kwin_wayland" || w.comm == "Xwayland" || w.comm == "Xvfb" || w.comm == "test-wm" || w.pid <= 0) return;
    w.damaged = true;
    w.damage = xcb_generate_id(c_);
    xcb_damage_create(c_, w.damage, window, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
#else
    (void)window;
    (void)w;
#endif
  }

  // Selects the events the timeline needs on a window seen for the first
  // time and adopts children created before the selection took effect.
  void track(xcb_window_t window, xcb_window_t parent, const char *why) {
    Window &w = classify(window);
    w.parent = parent;
    if (w.selected) return;
    w.selected = true;
    // Maps inside any window (a WM frame holds DaliNira's client) need
    // SubstructureNotify; properties are watched on DaliNira's windows only.
    select(window, XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | (w.ours ? XCB_EVENT_MASK_PROPERTY_CHANGE : 0));
    info(window, why);
    adoptChildren(window);
  }

  void adoptChildren(xcb_window_t window) {
    auto *tree = xcb_query_tree_reply(c_, xcb_query_tree(c_, window), nullptr);
    if (!tree) return;
    const xcb_window_t *children = xcb_query_tree_children(tree);
    std::vector<xcb_window_t> list(children, children + xcb_query_tree_children_length(tree));
    std::free(tree);
    for (xcb_window_t child : list) {
      if (windows_.count(child) && windows_[child].selected) continue;
      auto *attrs = xcb_get_window_attributes_reply(c_, xcb_get_window_attributes(c_, child), nullptr);
      std::ostringstream line;
      line << "\"ev\":\"existing\"," << ref(child) << "," << ref(window, "p", "po")
           << ",\"mapped\":" << (attrs && attrs->map_state != XCB_MAP_STATE_UNMAPPED ? "true" : "false");
      if (ours(child)) {
        auto *geometry = xcb_get_geometry_reply(c_, xcb_get_geometry(c_, child), nullptr);
        if (geometry) line << geometryOf(geometry->x, geometry->y, geometry->width, geometry->height);
        std::free(geometry);
      }
      write(line.str());
      std::free(attrs);
      track(child, window, "existing");
    }
  }

  // Map state queried now: events of a window reparented or mapped before
  // this client selected on its new parent are otherwise missed (a WM frames
  // and maps a client before the frame's CreateNotify reaches us).
  void sync(xcb_window_t window, int depth) {
    auto *attrs = xcb_get_window_attributes_reply(c_, xcb_get_window_attributes(c_, window), nullptr);
    if (!attrs) return;
    const int mapped = attrs->map_state != XCB_MAP_STATE_UNMAPPED;
    std::free(attrs);
    Window &w = windows_[window];
    if (w.mapped != mapped) {
      w.mapped = mapped;
      write("\"ev\":\"state\"," + ref(window) + "," + ref(w.parent, "p", "po") + ",\"mapped\":" + (mapped ? "true" : "false"));
    }
    if (depth <= 0) return;
    auto *tree = xcb_query_tree_reply(c_, xcb_query_tree(c_, window), nullptr);
    if (!tree) return;
    const xcb_window_t *children = xcb_query_tree_children(tree);
    std::vector<xcb_window_t> list(children, children + xcb_query_tree_children_length(tree));
    std::free(tree);
    for (xcb_window_t child : list) {
      if (!windows_[child].selected) track(child, window, "sync");
      windows_[child].parent = window;
      sync(child, depth - 1);
    }
  }

  bool duplicate(const std::string &key) {
    // Substructure events reach both the old and new parent (reparent) and
    // are selected on every level: log each distinct event once.
    if (key == lastKey_) return true;
    lastKey_ = key;
    return false;
  }

  void handle(xcb_generic_event_t *event) {
    const uint8_t type = event->response_type & 0x7f;
    if (type == 0) return;  // errors for windows that vanished: expected
#if DALINIRA_TIMELINE_DAMAGE
    if (damageOk_ && type == damageBase_ + XCB_DAMAGE_NOTIFY) {
      auto *d = reinterpret_cast<xcb_damage_notify_event_t *>(event);
      Window &w = windows_[d->drawable];
      xcb_damage_subtract(c_, d->damage, XCB_NONE, XCB_NONE);
      const long long now = nowMs(CLOCK_MONOTONIC);
      ++w.damageEvents;
      if (w.damageEvents <= 5 || (w.damageEvents <= 400 && now - w.lastDamageLog >= 100)) {
        w.lastDamageLog = now;
        std::ostringstream line;
        line << "\"ev\":\"damage\",\"w\":" << d->drawable << ",\"n\":" << w.damageEvents
             << geometryOf(d->area.x, d->area.y, d->area.width, d->area.height);
        write(line.str());
      }
      return;
    }
#endif
    switch (type) {
      case XCB_CREATE_NOTIFY: {
        auto *e = reinterpret_cast<xcb_create_notify_event_t *>(event);
        // A new window: X ids are reused by later clients (a destroyed
        // window's DestroyNotify can be missed when its parent went first),
        // so nothing cached for this id may carry over.
        windows_.erase(e->window);
        std::string line = "\"ev\":\"create\"," + ref(e->window) + "," + ref(e->parent, "p", "po");
        if (ours(e->window))
          line += geometryOf(e->x, e->y, e->width, e->height) + ",\"or\":" + (e->override_redirect ? "true" : "false");
        if (duplicate(line)) return;
        write(line);
        track(e->window, e->parent, "create");
        return;
      }
      case XCB_DESTROY_NOTIFY: {
        auto *e = reinterpret_cast<xcb_destroy_notify_event_t *>(event);
        const std::string line = "\"ev\":\"destroy\"," + ref(e->window);
        if (duplicate(line)) return;
        write(line);
        windows_.erase(e->window);
        return;
      }
      case XCB_MAP_NOTIFY: {
        auto *e = reinterpret_cast<xcb_map_notify_event_t *>(event);
        std::string line = "\"ev\":\"map\"," + ref(e->window) + "," + ref(windows_[e->window].parent, "p", "po");
        if (ours(e->window)) line += std::string(",\"or\":") + (e->override_redirect ? "true" : "false");
        if (duplicate(line)) return;
        write(line);
        windows_[e->window].mapped = 1;
        info(e->window, "map");
        sync(e->window, 2);
        return;
      }
      case XCB_UNMAP_NOTIFY: {
        auto *e = reinterpret_cast<xcb_unmap_notify_event_t *>(event);
        const std::string line = "\"ev\":\"unmap\"," + ref(e->window) + "," + ref(windows_[e->window].parent, "p", "po");
        if (duplicate(line)) return;
        write(line);
        windows_[e->window].mapped = 0;
        return;
      }
      case XCB_REPARENT_NOTIFY: {
        auto *e = reinterpret_cast<xcb_reparent_notify_event_t *>(event);
        const xcb_window_t old = windows_[e->window].parent;
        std::string line = "\"ev\":\"reparent\"," + ref(e->window) + "," + ref(old, "from", "fromo") + "," +
                           ref(e->parent, "p", "po");
        if (ours(e->window)) line += ",\"x\":" + std::to_string(e->x) + ",\"y\":" + std::to_string(e->y);
        if (old == e->parent || duplicate(line)) return;
        write(line);
        windows_[e->window].parent = e->parent;
        if (!windows_[e->window].selected) track(e->window, e->parent, "reparent");
        if (!windows_[e->parent].selected) track(e->parent, 0, "reparent-parent");
        sync(e->window, 1);
        return;
      }
      case XCB_CONFIGURE_NOTIFY: {
        auto *e = reinterpret_cast<xcb_configure_notify_event_t *>(event);
        if (e->event == e->window) return;  // only the parent's (substructure) copy
        std::string line = "\"ev\":\"configure\"," + ref(e->window);
        if (ours(e->window)) line += geometryOf(e->x, e->y, e->width, e->height);
        if (duplicate(line)) return;
        write(line);
        return;
      }
      case XCB_PROPERTY_NOTIFY: {
        auto *e = reinterpret_cast<xcb_property_notify_event_t *>(event);
        if (!ours(e->window)) return;  // never selected on others; also never logged
        std::string which;
        for (const auto &[name, atom] : atoms_) if (atom != XCB_ATOM_NONE && atom == e->atom) which = name;
        if (which.empty() || which == "UTF8_STRING" || which == "WM_PROTOCOLS" || which == "WM_DELETE_WINDOW") return;
        std::ostringstream line;
        line << "\"ev\":\"property\",\"w\":" << e->window << ",\"atom\":\"" << which << "\",\"xtime\":" << e->time
             << ",\"deleted\":" << (e->state == XCB_PROPERTY_DELETE ? "true" : "false");
        if (which == "_NET_CLIENT_LIST" && e->window == root_) {
          const std::string list = property(root_, atoms_["_NET_CLIENT_LIST"], XCB_ATOM_WINDOW);
          line << ",\"clients\":[";
          for (size_t i = 0; i + 4 <= list.size(); i += 4) {
            const xcb_window_t client = *reinterpret_cast<const uint32_t *>(list.data() + i);
            line << (i ? "," : "") << (ours(client) ? std::to_string(client)
                                                    : "\"o" + std::to_string(classify(client).opaque) + "\"");
          }
          line << "]";
        } else if (which == "_NET_ACTIVE_WINDOW" && e->window == root_) {
          const std::string active = property(root_, atoms_["_NET_ACTIVE_WINDOW"], XCB_ATOM_WINDOW);
          if (active.size() == 4) {
            const xcb_window_t window = *reinterpret_cast<const uint32_t *>(active.data());
            line << "," << ref(window, "active", "activeo");
          }
        }
        write(line.str());
        if (e->window != root_ && (which == "_NET_WM_NAME" || which == "WM_NAME" || which == "WM_CLASS" ||
                                   which == "_NET_WM_PID"))
          info(e->window, "property");
        return;
      }
      default:
        return;
    }
  }

  // WM_DELETE_WINDOW to the viewable managed top-levels of one process.
  void closeClients(const std::string &comm) {
    int sent = 0;
    for (auto &[window, w] : windows_) {
      if (window == root_ || !w.ours || w.comm != comm) continue;
      auto *attrs = xcb_get_window_attributes_reply(c_, xcb_get_window_attributes(c_, window), nullptr);
      const bool candidate = attrs && !attrs->override_redirect && attrs->map_state == XCB_MAP_STATE_VIEWABLE;
      std::free(attrs);
      if (!candidate) continue;
      const std::string protocols = property(window, atoms_["WM_PROTOCOLS"], XCB_ATOM_ATOM);
      bool deletable = false;
      for (size_t i = 0; i + 4 <= protocols.size(); i += 4)
        deletable |= *reinterpret_cast<const uint32_t *>(protocols.data() + i) == atoms_["WM_DELETE_WINDOW"];
      if (!deletable) continue;
      xcb_client_message_event_t message{};
      message.response_type = XCB_CLIENT_MESSAGE;
      message.format = 32;
      message.window = window;
      message.type = atoms_["WM_PROTOCOLS"];
      message.data.data32[0] = atoms_["WM_DELETE_WINDOW"];
      message.data.data32[1] = XCB_CURRENT_TIME;
      xcb_send_event(c_, 0, window, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char *>(&message));
      ++sent;
      write("\"ev\":\"close-sent\",\"w\":" + std::to_string(window));
    }
    if (!sent) write("\"ev\":\"close-none\"");
    xcb_flush(c_);
  }

  xcb_connection_t *c_;
  int fd_ = -1;
  xcb_window_t root_ = 0;
  std::map<std::string, xcb_atom_t> atoms_;
  std::map<xcb_window_t, Window> windows_;
  std::map<std::pair<long long, long long>, bool> ownPids_;
  int ownWindows_ = 0;
  std::string runtime_;
  std::string lastKey_;
  bool damageOk_ = false;
  bool resOk_ = false;
  bool passive_ = false;
  bool redact_ = false;
  std::string app_;
  int opaqueCount_ = 0;
#if DALINIRA_TIMELINE_DAMAGE
  uint8_t damageBase_ = 0;
#endif
};

// --wm: a small reparenting, KWin-like window manager for the sealed run (no
// window manager that runs without a GPU device is installed). It frames
// every managed window, places windows without a requested position in the
// centre of the screen (KWin's "Centered" placement), activates new windows,
// keeps _NET_CLIENT_LIST, owns _NET_WM_CM_S0 like a compositing manager and
// releases a client that another client reparents away (as KWin does).
class TestWindowManager {
 public:
  explicit TestWindowManager(xcb_connection_t *c) : c_(c) {
    screen_ = xcb_setup_roots_iterator(xcb_get_setup(c_)).data;
    root_ = screen_->root;
    for (const char *name : {"_NET_SUPPORTING_WM_CHECK", "_NET_CLIENT_LIST", "_NET_WM_NAME", "UTF8_STRING",
                             "_NET_SUPPORTED", "_NET_ACTIVE_WINDOW", "WM_STATE", "WM_S0", "_NET_WM_CM_S0",
                             "_NET_FRAME_EXTENTS", "WM_PROTOCOLS", "WM_TAKE_FOCUS", "_NET_WM_STATE"})
      atoms_[name] = intern(name);
  }
  bool start() {
    const uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
    auto *error = xcb_request_check(c_, xcb_change_window_attributes_checked(c_, root_, XCB_CW_EVENT_MASK, &mask));
    if (error) { std::free(error); std::fprintf(stderr, "test-wm: another window manager runs\n"); return false; }
    check_ = xcb_generate_id(c_);
    xcb_create_window(c_, XCB_COPY_FROM_PARENT, check_, root_, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, 0, nullptr);
    const char name[] = "test-wm";
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, check_, atoms_["_NET_WM_NAME"], atoms_["UTF8_STRING"], 8,
                        sizeof name - 1, name);
    for (xcb_window_t w : {root_, check_})
      xcb_change_property(c_, XCB_PROP_MODE_REPLACE, w, atoms_["_NET_SUPPORTING_WM_CHECK"], XCB_ATOM_WINDOW, 32, 1, &check_);
    const xcb_atom_t supported[] = {atoms_["_NET_SUPPORTING_WM_CHECK"], atoms_["_NET_CLIENT_LIST"],
                                    atoms_["_NET_ACTIVE_WINDOW"], atoms_["_NET_WM_NAME"], atoms_["_NET_FRAME_EXTENTS"]};
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, root_, atoms_["_NET_SUPPORTED"], XCB_ATOM_ATOM, 32,
                        sizeof supported / sizeof supported[0], supported);
    xcb_set_selection_owner(c_, check_, atoms_["WM_S0"], XCB_CURRENT_TIME);
    xcb_set_selection_owner(c_, check_, atoms_["_NET_WM_CM_S0"], XCB_CURRENT_TIME);
    publishClients();
    xcb_flush(c_);
    return true;
  }
  void run() {
    pollfd fd{xcb_get_file_descriptor(c_), POLLIN, 0};
    while (!gStop && !xcb_connection_has_error(c_)) {
      while (!deferred_.empty() || (pending_ = xcb_poll_for_event(c_))) {
        xcb_generic_event_t *event = pending_;
        if (!deferred_.empty()) { event = deferred_.front(); deferred_.erase(deferred_.begin()); }
        else pending_ = nullptr;
        handle(event);
        std::free(event);
      }
      xcb_flush(c_);
      poll(&fd, 1, 10);
    }
  }

 private:
  static constexpr int kBorder = 4, kTitle = 24;
  struct Client { xcb_window_t frame = 0; int ignoreUnmaps = 0; };

  xcb_atom_t intern(const char *name) {
    auto *r = xcb_intern_atom_reply(c_, xcb_intern_atom(c_, 0, std::strlen(name), name), nullptr);
    const xcb_atom_t atom = r ? r->atom : XCB_ATOM_NONE;
    std::free(r);
    return atom;
  }
  void publishClients() {
    std::vector<xcb_window_t> list;
    for (const auto &[client, data] : clients_) list.push_back(client);
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, root_, atoms_["_NET_CLIENT_LIST"], XCB_ATOM_WINDOW, 32,
                        list.size(), list.data());
  }
  void setWmState(xcb_window_t w, uint32_t state) {
    const uint32_t data[] = {state, XCB_NONE};
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, w, atoms_["WM_STATE"], atoms_["WM_STATE"], 32, 2, data);
  }
  void sendConfigure(xcb_window_t client, int x, int y, int w, int h) {
    xcb_configure_notify_event_t e{};
    e.response_type = XCB_CONFIGURE_NOTIFY;
    e.event = client; e.window = client; e.x = x; e.y = y; e.width = w; e.height = h;
    xcb_send_event(c_, 0, client, XCB_EVENT_MASK_STRUCTURE_NOTIFY, reinterpret_cast<const char *>(&e));
  }
  // A real server timestamp (ICCCM: focus changes must not use CurrentTime):
  // a zero-length append on the WM's own check window, read from its
  // PropertyNotify.
  xcb_timestamp_t serverTime() {
    const uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(c_, check_, XCB_CW_EVENT_MASK, &mask);
    xcb_change_property(c_, XCB_PROP_MODE_APPEND, check_, atoms_["_NET_WM_NAME"], atoms_["UTF8_STRING"], 8, 0, "");
    xcb_flush(c_);
    while (xcb_generic_event_t *event = xcb_wait_for_event(c_)) {
      if ((event->response_type & 0x7f) == XCB_PROPERTY_NOTIFY &&
          reinterpret_cast<xcb_property_notify_event_t *>(event)->window == check_) {
        const xcb_timestamp_t time = reinterpret_cast<xcb_property_notify_event_t *>(event)->time;
        std::free(event);
        return time;
      }
      deferred_.push_back(event);  // handled after this activation
    }
    return XCB_CURRENT_TIME;
  }
  // Activation as KWin does it for a client: the input hint decides whether
  // the WM sets the X focus itself (Passive/Locally Active), WM_TAKE_FOCUS is
  // sent when the client lists it (Locally/Globally Active), with a real time.
  void activate(xcb_window_t client) {
    const xcb_timestamp_t time = serverTime();
    auto *hints = xcb_get_property_reply(c_, xcb_get_property(c_, 0, client, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 0, 9), nullptr);
    bool input = true;  // ICCCM default when WM_HINTS lacks InputHint
    if (hints && xcb_get_property_value_length(hints) >= 8) {
      const auto *v = static_cast<const uint32_t *>(xcb_get_property_value(hints));
      if (v[0] & 1u) input = v[1] != 0;
    }
    std::free(hints);
    auto *protocols = xcb_get_property_reply(c_, xcb_get_property(c_, 0, client, atoms_["WM_PROTOCOLS"], XCB_ATOM_ATOM, 0, 32), nullptr);
    bool takeFocus = false;
    if (protocols) {
      const auto *v = static_cast<const xcb_atom_t *>(xcb_get_property_value(protocols));
      for (int i = 0; i < xcb_get_property_value_length(protocols) / 4; ++i) takeFocus |= v[i] == atoms_["WM_TAKE_FOCUS"];
    }
    std::free(protocols);
    if (input) xcb_set_input_focus(c_, XCB_INPUT_FOCUS_POINTER_ROOT, client, time);
    if (takeFocus) {
      xcb_client_message_event_t message{};
      message.response_type = XCB_CLIENT_MESSAGE;
      message.format = 32;
      message.window = client;
      message.type = atoms_["WM_PROTOCOLS"];
      message.data.data32[0] = atoms_["WM_TAKE_FOCUS"];
      message.data.data32[1] = time;
      xcb_send_event(c_, 0, client, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char *>(&message));
    }
    if (clients_.count(client)) {
      const uint32_t above = XCB_STACK_MODE_ABOVE;
      xcb_configure_window(c_, clients_[client].frame, XCB_CONFIG_WINDOW_STACK_MODE, &above);
    }
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, root_, atoms_["_NET_ACTIVE_WINDOW"], XCB_ATOM_WINDOW, 32, 1, &client);
  }

  void manage(xcb_window_t client) {
    auto *attrs = xcb_get_window_attributes_reply(c_, xcb_get_window_attributes(c_, client), nullptr);
    const bool overrideRedirect = attrs && attrs->override_redirect;
    std::free(attrs);
    if (overrideRedirect) { xcb_map_window(c_, client); return; }
    auto *geometry = xcb_get_geometry_reply(c_, xcb_get_geometry(c_, client), nullptr);
    if (!geometry) return;
    int x = geometry->x, y = geometry->y;
    const int w = geometry->width, h = geometry->height;
    std::free(geometry);
    auto *hints = xcb_get_property_reply(c_, xcb_get_property(c_, 0, client, XCB_ATOM_WM_NORMAL_HINTS,
                                                              XCB_ATOM_WM_SIZE_HINTS, 0, 18), nullptr);
    const uint32_t flags = hints && xcb_get_property_value_length(hints) >= 4
                               ? *static_cast<uint32_t *>(xcb_get_property_value(hints)) : 0;
    std::free(hints);
    if (!(flags & (1u | 4u))) {  // neither USPosition nor PPosition: centred
      x = (screen_->width_in_pixels - w) / 2 - kBorder;
      y = (screen_->height_in_pixels - h) / 2 - kTitle;
    } else {
      x -= kBorder; y -= kTitle;
    }
    const xcb_window_t frame = xcb_generate_id(c_);
    const uint32_t values[] = {0x303840, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY};
    xcb_create_window(c_, XCB_COPY_FROM_PARENT, frame, root_, x, y, w + 2 * kBorder, h + kTitle + kBorder, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
    xcb_change_save_set(c_, XCB_SET_MODE_INSERT, client);
    const uint32_t clientMask = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_STRUCTURE_NOTIFY;
    xcb_change_window_attributes(c_, client, XCB_CW_EVENT_MASK, &clientMask);
    xcb_reparent_window(c_, client, frame, kBorder, kTitle);
    Client &data = clients_[client];
    data.frame = frame;
    data.ignoreUnmaps = 0;  // a MapRequest client is unmapped: no reparent unmap
    const uint32_t extents[] = {kBorder, kBorder, kTitle, kBorder};
    xcb_change_property(c_, XCB_PROP_MODE_REPLACE, client, atoms_["_NET_FRAME_EXTENTS"], XCB_ATOM_CARDINAL, 32, 4, extents);
    xcb_map_window(c_, client);
    xcb_map_window(c_, frame);
    setWmState(client, 1);
    sendConfigure(client, x + kBorder, y + kTitle, w, h);
    publishClients();
    activate(client);
  }
  void release(xcb_window_t client, bool backToRoot) {
    auto it = clients_.find(client);
    if (it == clients_.end()) return;
    const xcb_window_t frame = it->second.frame;
    clients_.erase(it);
    if (backToRoot) {
      xcb_unmap_window(c_, client);
      xcb_reparent_window(c_, client, root_, 0, 0);
      setWmState(client, 0);
    }
    xcb_change_save_set(c_, XCB_SET_MODE_DELETE, client);
    xcb_destroy_window(c_, frame);
    publishClients();
  }
  void handle(xcb_generic_event_t *event) {
    switch (event->response_type & 0x7f) {
      case XCB_MAP_REQUEST: {
        auto *e = reinterpret_cast<xcb_map_request_event_t *>(event);
        if (clients_.count(e->window)) { xcb_map_window(c_, e->window); xcb_map_window(c_, clients_[e->window].frame); }
        else manage(e->window);
        return;
      }
      case XCB_CONFIGURE_REQUEST: {
        auto *e = reinterpret_cast<xcb_configure_request_event_t *>(event);
        auto it = clients_.find(e->window);
        if (it == clients_.end() || e->parent != it->second.frame) {
          // Unmanaged: as requested.
          uint32_t values[7]; int n = 0;
          uint16_t mask = e->value_mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                                           XCB_CONFIG_WINDOW_HEIGHT | XCB_CONFIG_WINDOW_BORDER_WIDTH |
                                           XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE);
          if (mask & XCB_CONFIG_WINDOW_X) values[n++] = uint32_t(e->x);
          if (mask & XCB_CONFIG_WINDOW_Y) values[n++] = uint32_t(e->y);
          if (mask & XCB_CONFIG_WINDOW_WIDTH) values[n++] = e->width;
          if (mask & XCB_CONFIG_WINDOW_HEIGHT) values[n++] = e->height;
          if (mask & XCB_CONFIG_WINDOW_BORDER_WIDTH) values[n++] = e->border_width;
          if (mask & XCB_CONFIG_WINDOW_SIBLING) values[n++] = e->sibling;
          if (mask & XCB_CONFIG_WINDOW_STACK_MODE) values[n++] = e->stack_mode;
          xcb_configure_window(c_, e->window, mask, values);
          return;
        }
        auto *frameGeometry = xcb_get_geometry_reply(c_, xcb_get_geometry(c_, it->second.frame), nullptr);
        auto *clientGeometry = xcb_get_geometry_reply(c_, xcb_get_geometry(c_, e->window), nullptr);
        if (!frameGeometry || !clientGeometry) { std::free(frameGeometry); std::free(clientGeometry); return; }
        int x = frameGeometry->x + kBorder, y = frameGeometry->y + kTitle;
        int w = clientGeometry->width, h = clientGeometry->height;
        std::free(frameGeometry); std::free(clientGeometry);
        if (e->value_mask & XCB_CONFIG_WINDOW_X) x = e->x;
        if (e->value_mask & XCB_CONFIG_WINDOW_Y) y = e->y;
        if (e->value_mask & XCB_CONFIG_WINDOW_WIDTH) w = e->width;
        if (e->value_mask & XCB_CONFIG_WINDOW_HEIGHT) h = e->height;
        const uint32_t frameValues[] = {uint32_t(x - kBorder), uint32_t(y - kTitle), uint32_t(w + 2 * kBorder),
                                        uint32_t(h + kTitle + kBorder)};
        xcb_configure_window(c_, it->second.frame, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, frameValues);
        const uint32_t clientValues[] = {uint32_t(w), uint32_t(h)};
        xcb_configure_window(c_, e->window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, clientValues);
        sendConfigure(e->window, x, y, w, h);
        return;
      }
      case XCB_UNMAP_NOTIFY: {
        auto *e = reinterpret_cast<xcb_unmap_notify_event_t *>(event);
        auto it = clients_.find(e->window);
        if (it == clients_.end() || e->event != it->second.frame) return;
        if (it->second.ignoreUnmaps > 0) { --it->second.ignoreUnmaps; return; }
        release(e->window, true);  // the client withdrew its window
        return;
      }
      case XCB_REPARENT_NOTIFY: {
        auto *e = reinterpret_cast<xcb_reparent_notify_event_t *>(event);
        auto it = clients_.find(e->window);
        if (it != clients_.end() && e->parent != it->second.frame) release(e->window, false);  // taken by a client
        return;
      }
      case XCB_DESTROY_NOTIFY: {
        auto *e = reinterpret_cast<xcb_destroy_notify_event_t *>(event);
        release(e->window, false);
        return;
      }
      case XCB_CLIENT_MESSAGE: {
        auto *e = reinterpret_cast<xcb_client_message_event_t *>(event);
        if (e->type == atoms_["_NET_ACTIVE_WINDOW"] && clients_.count(e->window)) activate(e->window);
        return;
      }
      default:
        return;
    }
  }

  xcb_connection_t *c_;
  xcb_screen_t *screen_ = nullptr;
  xcb_window_t root_ = 0, check_ = 0;
  std::map<std::string, xcb_atom_t> atoms_;
  std::map<xcb_window_t, Client> clients_;
  std::vector<xcb_generic_event_t *> deferred_;
  xcb_generic_event_t *pending_ = nullptr;
};

// --fixture-window: a client of another application for the redaction test:
// one mapped top-level with a known title, class and geometry.
int fixtureWindow(const char *title, const char *wmClass, long long ms) {
  xcb_connection_t *c = xcb_connect(nullptr, nullptr);
  if (!c || xcb_connection_has_error(c)) return 1;
  const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
  const xcb_window_t window = xcb_generate_id(c);
  xcb_create_window(c, XCB_COPY_FROM_PARENT, window, root, 111, 77, 333, 222, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                    XCB_COPY_FROM_PARENT, 0, nullptr);
  auto atom = [&](const char *name) {
    auto *r = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, std::strlen(name), name), nullptr);
    const xcb_atom_t a = r ? r->atom : XCB_ATOM_NONE;
    std::free(r);
    return a;
  };
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, std::strlen(title), title);
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, atom("_NET_WM_NAME"), atom("UTF8_STRING"), 8,
                      std::strlen(title), title);
  std::string classValue = std::string(wmClass) + '\0' + wmClass + '\0';
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, classValue.size(),
                      classValue.data());
  const uint32_t pid = getpid();
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, window, atom("_NET_WM_PID"), XCB_ATOM_CARDINAL, 32, 1, &pid);
  xcb_map_window(c, window);
  xcb_flush(c);
  std::printf("FIXTURE-WINDOW pid=%u class=%s\n", pid, wmClass);
  std::fflush(stdout);
  usleep(static_cast<useconds_t>(ms) * 1000);
  xcb_disconnect(c);
  return 0;
}

// --fixture-app HOST OTHER MS: a stand-in browser for the redaction tests. It
// maps its own window (a page-like title), starts HOST (expected under
// --runtime-dir: the Gecko host) with a "DNG-HOST <tag>" window and OTHER (an
// application the browser launches, e.g. xdg-open) with its own window.
int fixtureApp(const char *host, const char *other, long long ms) {
  std::vector<pid_t> children;
  const auto spawn = [&](const char *exe, const char *title, const char *wmClass) {
    const pid_t child = fork();
    if (child == 0) {
      const std::string duration = std::to_string(ms);
      execl(exe, exe, "--fixture-window", title, wmClass, duration.c_str(), static_cast<char *>(nullptr));
      _exit(127);
    }
    if (child > 0) children.push_back(child);
  };
  spawn(host, "DNG-HOST tagsecret-77", "HostClass");
  spawn(other, "Mail Draft Secret 9", "MailClass");
  const int own = fixtureWindow("Private Page Title 42", "DaliNiraBrowser", ms);
  int status = own;
  for (pid_t child : children) {
    int code = 0;
    if (waitpid(child, &code, 0) != child || !WIFEXITED(code) || WEXITSTATUS(code) != 0) status = 1;
  }
  return status;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc >= 2 && std::string(argv[1]) == "--wm") {
    signal(SIGTERM, onSignal);
    signal(SIGINT, onSignal);
    xcb_connection_t *c = xcb_connect(nullptr, nullptr);
    if (!c || xcb_connection_has_error(c)) return 1;
    TestWindowManager wm(c);
    if (!wm.start()) return 1;
    std::printf("TEST-WM-READY\n");
    std::fflush(stdout);
    wm.run();
    xcb_disconnect(c);
    return 0;
  }
  if (argc == 5 && std::string(argv[1]) == "--fixture-window") return fixtureWindow(argv[2], argv[3], std::atoll(argv[4]));
  if (argc == 5 && std::string(argv[1]) == "--fixture-app") return fixtureApp(argv[2], argv[3], std::atoll(argv[4]));
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s OUT.jsonl [--duration MS] [--close-after MS --close-comm COMM]\n"
                         "          [--passive --app BROWSER --runtime-dir GECKO_RUNTIME]\n", argv[0]);
    return 2;
  }
  long long duration = 0, closeAfter = 0;
  std::string closeComm, app, runtime;
  bool passive = false, redact = false;
  const auto resolve = [](const char *path, std::string *out) {
    char resolved[PATH_MAX] = {};
    if (!realpath(path, resolved)) return false;
    *out = resolved;
    return true;
  };
  for (int i = 2; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "--passive") passive = true;
    else if (option == "--redact-other") redact = true;
    else if (i + 1 < argc && option == "--duration") duration = std::atoll(argv[++i]);
    else if (i + 1 < argc && option == "--close-after") closeAfter = std::atoll(argv[++i]);
    else if (i + 1 < argc && option == "--close-comm") closeComm = argv[++i];
    else if (i + 1 < argc && option == "--app") {
      if (!resolve(argv[++i], &app)) { std::fprintf(stderr, "--app %s: not found\n", argv[i]); return 2; }
    } else if (i + 1 < argc && option == "--runtime-dir") {
      if (!resolve(argv[++i], &runtime)) { std::fprintf(stderr, "--runtime-dir %s: not found\n", argv[i]); return 2; }
    } else { std::fprintf(stderr, "unknown option %s\n", option.c_str()); return 2; }
  }
  // A passive observer (a real desktop) always redacts other applications.
  if (passive) redact = true;
  if (redact && app.empty()) {
    std::fprintf(stderr, "--passive/--redact-other need --app (the DaliNira browser executable)\n");
    return 2;
  }
  if (passive && runtime.empty()) {
    std::fprintf(stderr, "--passive needs --runtime-dir (the Gecko runtime directory the browser starts)\n");
    return 2;
  }
  // Never an existing file, never through a symlink, never truncated; owner-only.
  const int fd = ::open(argv[1], O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    std::fprintf(stderr, "x11-window-timeline: cannot create %s: %s (it must not exist yet)\n", argv[1], std::strerror(errno));
    return 3;
  }
  signal(SIGTERM, onSignal);
  signal(SIGINT, onSignal);
  int screen = 0;
  xcb_connection_t *c = xcb_connect(nullptr, &screen);
  if (!c || xcb_connection_has_error(c)) {
    std::fprintf(stderr, "x11-window-timeline: cannot connect to the X server\n");
    ::close(fd);
    return 1;
  }
  Timeline timeline(c, fd, passive, redact, app, runtime);
  std::printf("TIMELINE-READY\n");
  std::fflush(stdout);
  timeline.run(duration, closeAfter, closeComm);
  xcb_disconnect(c);
  ::close(fd);
  return 0;
}
