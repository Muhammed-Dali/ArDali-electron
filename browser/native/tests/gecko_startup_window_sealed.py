#!/usr/bin/env python3
"""Startup map sequence on a private X server; no desktop, GPU or egress.

Usage: gecko_startup_window_sealed.py BINARY EVIDENCE [options]
  --x11-fixture      engine-free native stand-in only (no Gecko)
  --observer-fixture engine-free: BINARY is dalinira-x11-window-timeline; its
                     passive, redacted observer must never write another
                     application's window title, class, process or geometry
  --kwin             a private nested KWin (virtual output, rootless XWayland,
                     private D-Bus/runtime/kwinrc) instead of a bare Xvfb
  --test-wm          Xvfb (GLX at its default) with the reparenting, centring
                     test window manager of x11_window_timeline (--wm)
  --product-binary   BINARY is build/dalinira-browser itself: three starts
                     (cold, restored, repeated) with one temporary profile,
                     each closed by WM_DELETE_WINDOW (guarded shutdown)
  --timeline         record every window of every client (x11_window_timeline)
  --baseline         expected to fail the transient-window assertion
Other options are passed to the test binary (--product-order, --display-x11,
--window-grab). Real Gecko requires DALINIRA_GECKO_HOST_TESTS=1.

gecko_startup_window_sealed.py --desktop-timeline FILE.jsonl
  lists the visible top-levels of a timeline the passive observer
  (dalinira-x11-window-timeline FILE --passive --redact-other) recorded.
"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from developer_picker_gui_supervisor import socket_directories

OWN = {"--qt-scale","--x11-fixture", "--observer-fixture", "--kwin", "--test-wm", "--product-binary", "--timeline", "--baseline"}
QT_PATTERN = "%{time yyyy-MM-ddThh:mm:ss.zzz} %{category} %{message}"
QT_RULES = "dalinira.gecko.startup.info=true;dalinira.gecko.surface.info=true"

# Inside the root, before any X/Wayland server of ours exists: none of the
# operator's session endpoints may be reachable (env, sockets, abstract X).
CONTAINMENT_CHECK = r'''
test -z "${WAYLAND_DISPLAY:-}" && test -z "${DISPLAY:-}" && test "$DBUS_SESSION_BUS_ADDRESS" = "disabled:"
test ! -e /run/user && test ! -e /dev/dri
test -z "$(ls -A /tmp/.X11-unix)"
for d in 0 1 2; do if xdpyinfo -display :$d >/dev/null 2>&1; then echo "CONTAINMENT: X display :$d reachable"; exit 3; fi; done
if WAYLAND_DISPLAY=wayland-0 wayland-info >/dev/null 2>&1; then echo "CONTAINMENT: wayland-0 reachable"; exit 3; fi
echo "CONTAINMENT: no host X11/Wayland/D-Bus endpoint reachable"
'''

# Inside the nested KWin session: its endpoints must be our private ones.
SESSION_CHECK = r'''
set -e
case "$DBUS_SESSION_BUS_ADDRESS" in unix:path=/tmp/*|unix:abstract=*|unix:dir=/tmp*|unix:tmpdir=/tmp*) ;; *) echo "SESSION: bus $DBUS_SESSION_BUS_ADDRESS"; exit 3;; esac
test "$WAYLAND_DISPLAY" = wayland-dng
test "$(ls /tmp/.X11-unix | wc -l)" = 1
i=0; until xdpyinfo >/dev/null 2>&1; do i=$((i+1)); test $i -lt 100 || { echo "SESSION: no XWayland"; exit 3; }; sleep 0.1; done
echo "SESSION: private KWin $WAYLAND_DISPLAY, XWayland $DISPLAY, bus $DBUS_SESSION_BUS_ADDRESS"
xdpyinfo | grep -E "^(vendor string|vendor release|  dimensions)" || true
xdpyinfo -queryExtensions | grep -E "XWAYLAND|GLX|DAMAGE|X-Resource" | tr -s ' ' || true
set +e
'''


def start_monitor(name, extra=""):
    return (f'"$TIMELINE" /evidence/{name}.jsonl {extra} > /evidence/{name}.log 2>&1 & MON=$!\n'
            f'i=0; until grep -q TIMELINE-READY /evidence/{name}.log; do i=$((i+1)); test $i -lt 100 || exit 4; sleep 0.05; done\n')


def session_script(binary, product, timeline, test_args):
    lines = ["set -u", "export QT_MESSAGE_PATTERN QT_LOGGING_RULES"]
    if product:
        lines += [
            "unset QT_QPA_PLATFORM GDK_BACKEND DALINIRA_GUI_TESTS DALINIRA_SEALED_STARTUP DALINIRA_GECKO_HOST_TESTS",
            "export XDG_SESSION_TYPE=${DNG_SESSION_TYPE}",
            "mkdir -p /tmp/home/.config/DaliNira",
            "printf '[onboarding]\\ncompleted=true\\nversion=1\\n\\n[browser]\\ndefaultBrowserPromptDisabled=true\\n' > /tmp/home/.config/DaliNira/DaliNiraBrowser.conf",
            "rc=0",
            "for r in 0 1 2; do",
            "  " + start_monitor("timeline-$r", "--close-after 15000 --close-comm dalinira-browse").replace("\n", "\n  "),
            '  echo "LAUNCH $r $(date +%s%3N)" >> /evidence/marks.log',
            f'  timeout -s TERM 45 "{binary}" > /evidence/app-$r.log 2>&1; code=$?',
            '  echo "EXIT $r $code $(date +%s%3N)" >> /evidence/marks.log',
            '  test $code = 0 || rc=1',
            '  sleep 0.5; kill $MON; wait $MON',
            '  cp /tmp/home/.local/share/DaliNira/DaliNiraBrowser/gecko/host-output.log /evidence/host-$r.log 2>/dev/null || true',
            "done",
            "echo $rc > /evidence/session-rc",
        ]
    else:
        lines += ["rc=0"]
        if timeline:
            lines.append(start_monitor("timeline"))
        lines += [f'"{binary}" {test_args} > /evidence/app.log 2>&1 || rc=$?']
        if timeline:
            lines += ["sleep 0.3; kill $MON; wait $MON"]
        lines += ["echo $rc > /evidence/session-rc", "cat /evidence/app.log"]
    return "\n".join(lines) + "\n"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


# ---- analysis ---------------------------------------------------------------

def load_jsonl(path):
    """Timeline events; another client's windows (redacted, "o":N) become
    string ids "oN" so they take part in the window tree without identity."""
    out = []
    for line in Path(path).read_text(errors="replace").splitlines():
        try:
            e = json.loads(line)
        except ValueError:
            continue
        for key, opaque in (("w", "o"), ("p", "po"), ("from", "fromo")):
            if opaque in e:
                e[key] = "o%d" % e.pop(opaque)
        out.append(e)
    return out


def episodes(events):
    """Viewable intervals of every top-level (root child) and who owns what
    is visible in it (its own client, or the client a WM frame holds)."""
    root = next((e["root"] for e in events if e["ev"] == "start"), 0)
    selfpid = next((e["selfPid"] for e in events if e["ev"] == "start"), 0)
    parent, mapped, info, geom = {root: 0}, {root: True}, {}, {}
    open_eps, done = {}, []

    def top(w):
        seen = 0
        while w and parent.get(w, 0) not in (root, 0) and seen < 32:
            w, seen = parent.get(w, 0), seen + 1
        return w if parent.get(w) == root else None

    def viewable(w):
        seen = 0
        while w and w != root and seen < 32:
            if not mapped.get(w):
                return False
            w, seen = parent.get(w, 0), seen + 1
        return w == root

    def clients(t):
        """Non-WM windows visible inside top-level t (t itself if not a WM's)."""
        wm = ("kwin_wayland", "test-wm")
        # A redacted window (another client's, no info) is treated like a WM's.
        is_wm = lambda w: w not in info or info[w].get("comm", "") in wm
        if not is_wm(t):
            return [t]
        # The client: a non-WM window held directly by a WM window (frame or
        # wrapper) of this top-level, not the client's own children.
        return [w for w in parent if w != t and top(w) == t and viewable(w)
                and w in info and info[w].get("comm", "") not in wm + ("",)
                and is_wm(parent.get(w, 0))
                and not info.get(w, {}).get("inputOnly")]

    def describe(w):
        i = info.get(w, {})
        g = geom.get(w, {})
        return {"window": w, "pid": i.get("pid"), "comm": i.get("comm"), "name": i.get("name"),
                "class": i.get("class"), "or": i.get("or"), "inputOnly": i.get("inputOnly"),
                "geometry": [g.get("x"), g.get("y"), g.get("wd"), g.get("h")]}

    def refresh(t_ms):
        tops = {w for w in parent if parent.get(w) == root}
        for t in list(tops) + list(open_eps):
            vis = viewable(t) if t in tops else False
            content = tuple(sorted(clients(t))) if vis else ()
            ep = open_eps.get(t)
            if ep and (not vis or not content or content[0] != ep["client"]):
                ep["end"] = t_ms
                ep["ms"] = t_ms - ep["start"]
                done.append(ep)
                del open_eps[t]
                ep = None
            if vis and content and not ep:
                open_eps[t] = {"top": t, "client": content[0], "start": t_ms, "frame": describe(t),
                               "content": describe(content[0])}

    for e in events:
        ev, t_ms, w = e["ev"], e["t"], e.get("w")
        if ev == "info":
            info[w] = e
            geom[w] = {k: e.get(k) for k in ("x", "y", "wd", "h")}
            for ep in open_eps.values():
                if ep["client"] == w:
                    ep["content"] = describe(w)
                if ep["top"] == w:
                    ep["frame"] = describe(w)
            continue
        if ev in ("create", "existing"):
            parent[w] = e["p"]
            mapped[w] = e.get("mapped", False)
            geom[w] = {k: e.get(k) for k in ("x", "y", "wd", "h")}
        elif ev == "map":
            mapped[w] = True
        elif ev == "state":
            mapped[w] = e["mapped"]
            parent.setdefault(w, e.get("p", 0))
        elif ev == "unmap":
            mapped[w] = False
        elif ev == "reparent":
            parent[w] = e["p"]
        elif ev == "destroy":
            mapped[w] = False
            parent.pop(w, None)
        elif ev == "configure":
            geom[w] = {k: e.get(k) for k in ("x", "y", "wd", "h")}
            for ep in open_eps.values():
                if ep["top"] == w:
                    ep.setdefault("frameMoves", []).append([t_ms, e["x"], e["y"], e["wd"], e["h"]])
        else:
            continue
        refresh(t_ms)
    end = events[-1]["t"] if events else 0
    for ep in open_eps.values():
        ep["end"], ep["ms"], ep["open"] = end, end - ep["start"], True
        done.append(ep)
    done.sort(key=lambda ep: ep["start"])
    return done, info, selfpid


def damage_times(events, window):
    return [e["t"] for e in events if e["ev"] == "damage" and e.get("w") == window]


def analyse_run(events, host_pids, qt_pid_comm="dalinira-browse"):
    eps, info, selfpid = episodes(events)
    visible = [ep for ep in eps if ep["ms"] > 0 and ep["content"]["pid"] not in (None, selfpid)]
    main = [ep for ep in visible if not ep["content"]["or"] and
            (ep["content"]["comm"] or "").startswith(("dalinira-browse", "dalinira-brows", "lt-dalinira"))]
    main_window = max(main, key=lambda ep: ep["ms"])["client"] if main else None
    transient = []
    for ep in visible:
        c = ep["content"]
        is_host = c["pid"] in host_pids
        if ep["client"] == main_window and ep is max(main, key=lambda x: x["ms"]):
            continue
        if c["or"] and not is_host:
            continue  # popups/tooltips are reported separately
        transient.append(ep)
    host_windows = sorted({w for w, i in info.items() if i.get("pid") in host_pids and not i.get("inputOnly")})
    return {"episodes": visible, "mainWindow": main_window, "transient": transient,
            "hostWindows": host_windows,
            "overrideRedirect": [ep for ep in visible if ep["content"]["or"]]}


def host_size_report(events, hosts, start):
    """The host's embedded display from the moment it first becomes viewable:
    at every event, its size against its slot in the Qt window that holds it
    (a display larger than that slot is shown at a wrong size, e.g.
    display.xhtml's 1280x800 in a smaller page area). One metric for every
    run, before and after a fix: excess > 4px (the 2px load-progress line is
    reported separately as the largest excess), within the first 1000 ms.
    Returns a dict; "evidence" is False when the display was never seen
    viewable inside a Qt window (then nothing was measured)."""
    root = next((e["root"] for e in events if e["ev"] == "start"), 0)
    parent, mapped, geom, owner, comm = {root: 0}, {root: True}, {}, {}, {}
    wm = ("test-wm", "kwin_wayland")
    def viewable(w):
        for _ in range(32):
            if w == root:
                return True
            if not mapped.get(w):
                return False
            w = parent.get(w, 0)
        return False
    def qt_window(w):
        return w not in (None, 0, root) and owner.get(w) not in hosts and owner.get(w, -1) > 0 and \
            comm.get(w, "") not in wm
    report = {"evidence": False, "firstViewableMs": None, "firstSize": None, "firstSlot": None, "samples": 0,
              "oversizeMs": 0, "oversizeConfigures": 0, "maxExcess": 0, "sizes": [],
              "wrongSizeMs": 0, "wrongSizeConfigures": 0, "undersizeConfigures": 0,
              "maxDeviation": 0, "maxDeficit": 0}
    oversize_since, first_viewable = None, None
    wrong_since = None
    for e in events:
        ev, w = e["ev"], e.get("w")
        if ev == "info":
            if e.get("pid", -1) > 0:
                owner[w] = e["pid"]
                comm[w] = e.get("comm", "")
            if e.get("wd"):
                geom[w] = (e.get("x", 0), e.get("y", 0), e["wd"], e["h"])
        elif ev in ("create", "existing"):
            if ev == "create":  # a reused X id: forget the previous window's identity
                owner.pop(w, None)
                comm.pop(w, None)
            parent[w] = e.get("p", 0)
            mapped[w] = e.get("mapped", False)
            if e.get("wd"):
                geom[w] = (e["x"], e["y"], e["wd"], e["h"])
        elif ev == "map":
            mapped[w] = True
        elif ev == "unmap":
            mapped[w] = False
        elif ev == "state":
            mapped[w] = e["mapped"]
        elif ev == "reparent":
            parent[w] = e["p"]
        elif ev == "configure" and "wd" in e:
            geom[w] = (e["x"], e["y"], e["wd"], e["h"])
        elif ev == "destroy":
            for state in (parent, mapped, geom, owner, comm):
                state.pop(w, None)
        else:
            continue
        if first_viewable is not None and e["t"] - first_viewable > 1000:
            break
        over = False
        wrong = False
        for hw in [x for x, pid in owner.items() if pid in hosts]:
            par = parent.get(hw)
            # Only the display itself: a host window held directly by a Qt
            # window (GTK's own inner windows follow it and are clipped by it).
            if not qt_window(par) or hw not in geom or par not in geom or not viewable(hw):
                continue
            x, y, wd, h = geom[hw]
            if first_viewable is None:
                first_viewable = e["t"]
                report.update(evidence=True, firstViewableMs=(e["t"] - start) if start else 0,
                              firstSize=[wd, h], firstSlot=[geom[par][2] - x, geom[par][3] - y])
            report["samples"] += 1
            if ev == "configure" and w == hw:
                report["sizes"].append((e["t"] - first_viewable, wd, h))
            excess = max(x + wd - geom[par][2], y + h - geom[par][3])
            report["maxExcess"] = max(report["maxExcess"], excess)
            deficit = max(geom[par][2] - x - wd, geom[par][3] - y - h)
            # A page can be parented directly to the Qt top-level below its
            # chrome: positive x/y offsets are legitimate, not size errors.
            deviation = max(-x, -y, abs(x + wd - geom[par][2]), abs(y + h - geom[par][3]))
            report["maxDeficit"] = max(report["maxDeficit"], deficit)
            report["maxDeviation"] = max(report["maxDeviation"], deviation)
            if deviation > 4:
                wrong = True
                if ev == "configure" and w == hw:
                    report["wrongSizeConfigures"] += 1
                    if deficit > 4:
                        report["undersizeConfigures"] += 1
            if excess > 4:
                over = True
                if ev == "configure" and w == hw:
                    report["oversizeConfigures"] += 1
        if over and oversize_since is None:
            oversize_since = e["t"]
        elif not over and oversize_since is not None:
            report["oversizeMs"] += e["t"] - oversize_since
            oversize_since = None
        if wrong and wrong_since is None:
            wrong_since = e["t"]
        elif not wrong and wrong_since is not None:
            report["wrongSizeMs"] += e["t"] - wrong_since
            wrong_since = None
    if oversize_since is not None and first_viewable is not None:
        report["oversizeMs"] += min(events[-1]["t"], first_viewable + 1000) - oversize_since
    if wrong_since is not None and first_viewable is not None:
        report["wrongSizeMs"] += min(events[-1]["t"], first_viewable + 1000) - wrong_since
    return report


def parse_marks(text):
    """DNG-T marks from test stdout and from Qt log lines."""
    marks = []
    for line in text.splitlines():
        if "DNG-T " not in line:
            continue
        parts = line.split("DNG-T ", 1)[1].replace('"', "").split()
        if len(parts) >= 2 and parts[0] == "host-pid":
            marks.append(("host-pid", 0, parts[1:]))
        elif len(parts) >= 2 and parts[1].isdigit():
            marks.append((parts[0], int(parts[1]), parts[2:]))
    return marks


def host_events(path):
    out = []
    if not Path(path).exists():
        return out
    for line in Path(path).read_text(errors="replace").splitlines():
        if line.startswith("DNG-EVENT "):
            try:
                e = json.loads(line[len("DNG-EVENT "):])
            except ValueError:
                continue
            if e.get("ev") in ("startup", "session-controller", "ipc-connecting", "ipc-welcome"):
                out.append(("host-" + e["ev"], int(e["t"]), []))
            elif e.get("ev") == "state" and "newtab" in str(e.get("uri", "")) and not any(
                    m[0] == "host-state-newtab" for m in out):
                out.append(("host-state-newtab", int(e["t"]), []))
    return out


def barrier_table(launch, marks, run, events):
    rows = []
    def add(name, t):
        if t is not None:
            rows.append((name, t, t - launch))
    for name, t, _ in marks:
        if t:
            add(name, t)
    hosts = set()
    for name, t, rest in marks:
        if name in ("host-started",) and rest:
            hosts.add(int(rest[0]))
        if name == "host-pid" and rest:
            hosts.add(int(rest[0]))
    info = {}
    for e in events:
        if e["ev"] == "info":
            info.setdefault(e["w"], e)
    first = {}
    for e in events:
        w = e.get("w")
        i = info.get(w, {})
        if e["ev"] == "create" and i.get("pid") in hosts and "host-window-created" not in first and not i.get("inputOnly", False):
            first["host-window-created"] = e["t"]
        if e["ev"] == "map" and i.get("pid") in hosts and "host-window-first-map" not in first:
            first["host-window-first-map"] = e["t"]
        if e["ev"] == "info" and e.get("pid") in hosts and str(e.get("name", "")).startswith("DNG-HOST"):
            first.setdefault("host-tagged-title-seen", e["t"])
        if (e["ev"] == "map" or (e["ev"] == "state" and e.get("mapped"))) and run["mainWindow"] and w == run["mainWindow"]:
            first.setdefault("qt-window-mapped", e["t"])
        if e["ev"] == "damage" and i.get("pid") in hosts and e.get("wd", 0) * e.get("h", 0) > 10000:
            first.setdefault("host-first-large-damage", e["t"])
    for name, t in first.items():
        add(name, t)
    rows.sort(key=lambda r: r[1])
    return rows


def analyse(evidence, product, baseline, layout_mode=False):
    report = {"runs": []}
    marks_log = (evidence / "marks.log").read_text().splitlines() if (evidence / "marks.log").exists() else []
    if product:
        launches = {int(l.split()[1]): int(l.split()[2]) for l in marks_log if l.startswith("LAUNCH")}
        runs = [(r, evidence / f"timeline-{r}.jsonl", evidence / f"app-{r}.log", evidence / f"host-{r}.log", launches.get(r))
                for r in range(3)]
    else:
        events_all = load_jsonl(evidence / "timeline.jsonl") if (evidence / "timeline.jsonl").exists() else []
        app = (evidence / "app.log").read_text(errors="replace") if (evidence / "app.log").exists() else ""
        marks = parse_marks(app)
        starts = [t for name, t, _ in marks if name == "child-start"]
        runs = []
        for r, start in enumerate(starts):
            stop = starts[r + 1] if r + 1 < len(starts) else None
            runs.append((r, (start, stop), None, evidence / f"host-{r}.log", start))
    failures = 0
    if not runs:
        print("HOST-SIZE NO EVIDENCE: no startup launch marks or display samples — FAIL")
        failures += 1
    for r, source, app_log, host_log, launch in runs:
        if product:
            if not Path(source).exists():
                report["runs"].append({"round": r, "error": "no timeline"})
                failures += 1
                continue
            events = load_jsonl(source)
            marks = parse_marks(Path(app_log).read_text(errors="replace")) if Path(app_log).exists() else []
        else:
            start, stop = source
            events = [e for e in events_all if e["ev"] == "start" or (e["t"] >= start - 5 and (stop is None or e["t"] < stop))]
            marks = [m for m in parse_marks(app) if m[0] != "host-pid" and m[1] >= start and (stop is None or m[1] < stop)]
            # host-pid lines carry no time: keep the one inside this child
            hp = [m for m in parse_marks(app) if m[0] == "host-pid"]
            marks += [hp[r]] if r < len(hp) else []
        hosts = {int(m[2][0]) for m in marks if m[0] in ("host-started", "host-pid") and m[2]}
        result = analyse_run(events, hosts)
        marks = marks + host_events(host_log)
        table = barrier_table(launch or (events[0]["t"] if events else 0), marks, result, events)
        entry = {"round": r, "hostPids": sorted(hosts), "launch": launch,
                 "transientCount": len(result["transient"]),
                 "transient": result["transient"], "overrideRedirect": result["overrideRedirect"],
                 "mainWindow": result["mainWindow"], "episodes": result["episodes"],
                 "barriers": [{"barrier": n, "t": t, "ms": ms} for n, t, ms in table]}
        report["runs"].append(entry)
        print(f"ROUND {r}: transient top-levels visible = {len(result['transient'])}; host pids {sorted(hosts)}")
        for ep in result["transient"]:
            c, f = ep["content"], ep["frame"]
            print(f"  TRANSIENT {ep['ms']} ms from +{ep['start'] - (launch or ep['start'])} ms: window {c['window']} "
                  f"pid {c['pid']} ({c['comm']}) name={c['name']!r} class={c['class']!r} or={c['or']} geometry={c['geometry']}"
                  f" in top-level {f['window']} ({f['comm']}) geometry={f['geometry']}")
        key = ("qapplication", "host-spawn-begin", "host-started", "qt-window-mapped", "window-shown", "host-window-created",
               "session-ready", "attached", "present-window-done", "host-first-large-damage", "pixels-ok")
        seen = set()
        for name, t, ms in table:
            if name in key and name not in seen:
                seen.add(name)
                print(f"  BARRIER {name:28s} +{ms:6d} ms")
        # --layout-steps opens a second browser window on purpose.
        if result["transient"] and not layout_mode:
            failures += 1
        size = host_size_report(events, hosts, launch)
        entry["hostSize"] = size
        if not size["evidence"]:
            print("  HOST-SIZE NO EVIDENCE: the host display was never seen viewable inside a Qt window — FAIL")
            failures += 1
        else:
            print(f"  HOST-SIZE first viewable at +{size['firstViewableMs']} ms with {size['firstSize'][0]}x{size['firstSize'][1]}"
                  f" in a {size['firstSlot'][0]}x{size['firstSlot'][1]} slot; {size['samples']} samples; wrong size (>4px)"
                  f" {size['wrongSizeMs']} ms over {size['wrongSizeConfigures']} configure(s); largest deviation {size['maxDeviation']}px;"
                  " configures: " + ", ".join(f"+{t}ms {w}x{h}" for t, w, h in size["sizes"][:8]))
            if size["wrongSizeMs"] or size["wrongSizeConfigures"]:
                failures += 1
    (evidence / "analysis.json").write_text(json.dumps(report, indent=1, default=str))
    return failures


def print_desktop_timeline(path):
    """Operator-side: every top-level that became visible in a timeline the
    passive observer wrote on the real desktop (no Gecko is started here)."""
    events = load_jsonl(path)
    capture = events[0] if events else {}
    if capture.get("ev") != "start" or capture.get("passive") is not True or capture.get("redacted") is not True:
        print("desktop timeline requires a passive, redacted capture")
        return 3
    eps, _info, selfpid = episodes(events)
    start = events[0]["t"] if events else 0
    if not _info or any(e.get("ev") == "warning" and e.get("noOwnWindows") for e in events):
        print("no DaliNira window observed — result is not evidence (check --app and --runtime-dir)")
        return 3
    root = next((e["root"] for e in events if e["ev"] == "start"), 0)
    # Another client's top-levels: only an opaque index and their timing.
    shown = {}
    for e in events:
        w = e.get("w")
        if not (isinstance(w, str) and (e.get("p") == root or (e["ev"] == "reparent" and e.get("from") == root))):
            continue
        if e["ev"] in ("map", "existing", "state") and e.get("mapped", True) and w not in shown:
            shown[w] = e["t"]
        elif e["ev"] in ("unmap", "reparent") or (e["ev"] == "state" and not e.get("mapped")):
            if w in shown:
                print(f"+{shown[w] - start:6d} ms visible {e['t'] - shown.pop(w):6d} ms: another application's top-level {w}")
    for ep in eps:
        c, f = ep["content"], ep["frame"]
        if ep["ms"] <= 0 or c["pid"] == selfpid:
            continue
        title = "DNG-HOST" if c["name"] == "DNG-HOST" else "<redacted>"
        print(f"+{ep['start'] - start:6d} ms visible {ep['ms']:6d} ms: window {c['window']} pid {c['pid']} ({c['comm']}) "
              f"name={title!r} class={c['class']!r} or={c['or']} geometry={c['geometry']} "
              f"top-level {f['window']} ({f['comm']}) {f['geometry']}{' (still open)' if ep.get('open') else ''}")
    return 0


def check_observer(evidence):
    """Redacted output: the stand-in browser's own window and its Gecko-host
    child are DaliNira's (no page title, only the DNG-HOST marker); the
    application it launched is an opaque index with timing only. The control
    run names everything; a wrong --app warns; output files are exclusive."""
    fixtures = {}
    for mode in ("redacted", "control", "wrongapp"):
        for line in (evidence / f"fixture-{mode}.log").read_text().splitlines():
            if line.startswith("FIXTURE-WINDOW"):
                fields = dict(item.split("=", 1) for item in line.split()[1:])
                fixtures[(mode, fields["class"])] = int(fields["pid"])
    problems = []
    raw = (evidence / "observer-redacted.jsonl").read_text()
    events = load_jsonl(evidence / "observer-redacted.jsonl")
    fixture_markers = ("Private Page Title 42", "tagsecret-77", "Mail Draft Secret 9", "MailClass", "xdg-open-like")
    if any(marker in raw for marker in fixture_markers):
        problems.append("a synthetic fixture marker was present in the redacted capture")
    other = fixtures[("redacted", "MailClass")]
    for e in events:
        for key, value in e.items():
            if key not in ("t", "m", "xtime") and value == other:
                problems.append("another application's PID was present in the redacted capture")
            if key in ("x", "y", "wd", "h") and isinstance(e.get("w"), str):
                problems.append("geometry of another application's window")
    infos = [e for e in events if e["ev"] == "info"]
    app_info = [e for e in infos if e.get("pid") == fixtures[("redacted", "DaliNiraBrowser")]]
    host_info = [e for e in infos if e.get("pid") == fixtures[("redacted", "HostClass")]]
    if not app_info or any(e.get("name") not in ("<redacted>", "") for e in app_info) or \
            not any(e.get("nameLength") == len("Private Page Title 42") for e in app_info):
        problems.append("browser window not own or title not redacted")
    if not host_info or any(e.get("name") not in ("DNG-HOST", "") for e in host_info) or \
            not any(e.get("name") == "DNG-HOST" for e in host_info):
        problems.append("Gecko-host-like child not own or tag not reduced to the marker")
    if not [e for e in events if e["ev"] == "map" and isinstance(e.get("w"), str)]:
        problems.append("launched application's window missing as opaque entry")
    if any(e.get("ev") == "warning" for e in events):
        problems.append("unexpected no-own-window warning")
    control = (evidence / "observer-control.jsonl").read_text()
    if "Mail Draft Secret 9" not in control or "Private Page Title 42" not in control:
        problems.append("control run does not name the windows")
    wrong = (evidence / "observer-wrongapp.jsonl").read_text()
    wrong_log = (evidence / "observer-wrongapp.log").read_text()
    if '"noOwnWindows":true' not in wrong or "WARNING: no DaliNira window" not in wrong_log:
        problems.append("wrong --app gave no warning")
    checks = dict(line.split(" ", 1) for line in (evidence / "file-checks.log").read_text().splitlines())
    expected = {"existing": "3 0", "symlink": "3 absent", "fresh": "0 600", "passive-no-app": "2", "passive-no-runtime": "2"}
    for key, value in expected.items():
        if checks.get(key) != value:
            problems.append(f"file rule failed: {key}")
    desktop = subprocess.run([sys.executable, "-I", __file__, "--desktop-timeline", str(evidence / "observer-wrongapp.jsonl")],
                             capture_output=True, text=True)
    if "no DaliNira window observed" not in desktop.stdout or desktop.returncode == 0:
        problems.append("analysis of a run without DaliNira windows did not say it is not evidence")
    desktop_control = subprocess.run(
        [sys.executable, "-I", __file__, "--desktop-timeline", str(evidence / "observer-control.jsonl")],
        capture_output=True, text=True)
    if desktop_control.returncode != 3 or "requires a passive, redacted capture" not in desktop_control.stdout or \
            any(marker in desktop_control.stdout + desktop_control.stderr for marker in fixture_markers):
        problems.append("desktop summary did not reject the unredacted control capture safely")
    if problems:
        print("FAIL observer redaction: " + "; ".join(problems))
        return 1
    print("PASS passive observer: the browser and its Gecko-host child are own (page title redacted to a length, "
          "host tag to the DNG-HOST marker); the application it launched is an opaque index with timing only; "
          "a wrong --app warns and is reported as no evidence; output files are exclusive, never through a symlink, 0600")
    return 0


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--desktop-timeline":
        return print_desktop_timeline(sys.argv[2])
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    options = sys.argv[3:]
    observer_fixture = "--observer-fixture" in options
    engine_free = "--x11-fixture" in options or observer_fixture
    kwin = "--kwin" in options
    test_wm = "--test-wm" in options
    product = "--product-binary" in options
    timeline = "--timeline" in options or product
    baseline = "--baseline" in options
    qt_scale = None
    if "--qt-scale" in options:
        i = options.index("--qt-scale")
        qt_scale = options[i + 1]
        if not qt_scale.replace(".", "", 1).isdigit():
            print("FAIL: --qt-scale needs a number")
            return 2
        options = options[:i] + options[i + 2:]
    test_args = [o for o in options if o not in OWN]
    if not engine_free and os.environ.get("DALINIRA_GECKO_HOST_TESTS") != "1":
        print("SKIP: real Gecko checks are opt-in")
        return 77
    binary = Path(sys.argv[1]).resolve()
    evidence = Path(sys.argv[2]).resolve()
    repo = Path(__file__).resolve().parents[3]
    monitor = binary.parent / "dalinira-x11-window-timeline"
    if not shutil.which("bwrap") or not shutil.which("xvfb-run"):
        print("SKIP: bubblewrap and Xvfb are required")
        return 77
    if kwin and (not shutil.which("kwin_wayland") or not shutil.which("dbus-run-session")):
        print("SKIP: kwin_wayland and dbus-run-session are required for --kwin")
        return 77
    if timeline and not monitor.exists():
        print("FAIL: " + str(monitor) + " is not built")
        return 1
    evidence.mkdir(parents=True, exist_ok=True, mode=0o700)
    for stale in ["observer-redacted.jsonl", "observer-control.jsonl", "observer-wrongapp.jsonl", "exists.jsonl",
                  "link.jsonl", "fresh.jsonl", "noapp.jsonl", "noruntime.jsonl", "file-checks.log", "xvfb.log", "marks.log", "session-rc", "analysis.json", "session.sh", "kwin.log", "app.log",
                  "timeline.jsonl", "timeline.log"] + [f"{kind}-{r}.{ext}" for r in range(3)
                  for kind, ext in [("host", "log"), ("maps", "json"), ("startup", "png"), ("app", "log"),
                                    ("timeline", "jsonl"), ("timeline", "log")]]:
        (evidence / stale).unlink(missing_ok=True)
    if timeline or product or kwin or test_wm:
        hashes = {str(p): sha256(p) for p in [binary, monitor if timeline else binary,
                                             repo / "build/gecko-host/omni.ja",
                                             repo / "browser/resources/gecko-host/chrome/content/display.js"] if p.exists()}
        (evidence / "artifacts.json").write_text(json.dumps(hashes, indent=1))
        test_arg_text = " ".join(test_args) if test_args else "--verify"
        (evidence / "session.sh").write_text(session_script(binary, product, timeline, test_arg_text))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    args = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--tmpfs", "/"]
    for name in sorted(os.listdir("/")):
        if os.path.islink("/" + name):
            args += ["--symlink", os.readlink("/" + name), "/" + name]
    readonly = ["/usr", "/etc", "/sys", str(repo)]
    for path in readonly:
        args += ["--ro-bind", path, path]
    args += ["--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", "--tmpfs", "/run",
             "--tmpfs", "/var", "--dir", "/var/tmp", "--symlink", "../run", "/var/run",
             "--bind", str(evidence), "/evidence"]
    # No host pathname sockets, including any socket beneath a read-only bind.
    for directory in socket_directories([p for p in readonly if p != "/sys"], [str(evidence)]):
        args += ["--tmpfs", directory]
    args += ["--clearenv", "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "LANG", "C.UTF-8",
             "--setenv", "HOME", "/tmp/home", "--setenv", "XDG_RUNTIME_DIR", "/tmp/runtime",
             "--setenv", "QT_QPA_PLATFORM", "xcb", "--setenv", "GDK_BACKEND", "x11",
             "--setenv", "DBUS_SESSION_BUS_ADDRESS", "disabled:", "--setenv", "NO_AT_BRIDGE", "1",
             "--setenv", "DALINIRA_GUI_TESTS", "1", "--setenv", "DALINIRA_SEALED_STARTUP", "1", "--setenv", "DALINIRA_FAKE_HOST_TESTS" if engine_free else "DALINIRA_GECKO_HOST_TESTS", "1",
             "--setenv", "DALINIRA_GECKO_GUI_ROOT", "/evidence", "--chdir", "/evidence"]
    if timeline or product or kwin or test_wm:
        args += ["--setenv", "TZ", "UTC", "--setenv", "QT_MESSAGE_PATTERN", QT_PATTERN,
                 "--setenv", "QT_LOGGING_RULES", QT_RULES + "".join(
                     ";" + r for r in os.environ.get("DALINIRA_STARTUP_QT_RULES", "").split(";") if r), "--setenv", "QT_FORCE_STDERR_LOGGING", "1", "--setenv", "TIMELINE", str(monitor),
                 "--setenv", "DNG_SESSION_TYPE", "wayland" if kwin else "x11"]
    if qt_scale:
        # Qt's own high-DPI scaling, as a desktop's QT_SCALE_FACTOR sets it
        # (the host is not given any scale: as in the product, X11 pixels).
        args[args.index("--chdir"):args.index("--chdir")] = ["--setenv", "QT_SCALE_FACTOR", qt_scale]
    if kwin:
        # No GPU device in the root: KWin's software (QPainter) compositor.
        args += ["--setenv", "KWIN_COMPOSE", "Q"]
    prologue = ('ulimit -c 0; test ! -e /dev/dri; mkdir -m 700 /tmp/home /tmp/runtime; '
                'mkdir -m 1777 /tmp/.X11-unix; ')
    if observer_fixture:
        # A stand-in browser (/tmp/appdir/dalinira-app) with its own window, a
        # Gecko-host-like child under the runtime directory (/tmp/rt) and an
        # application it launches (/tmp/other, like xdg-open), observed by the
        # passive redacted observer; a non-redacted control run; a run with a
        # wrong --app; and the output-file rules (exclusive, no symlink, 0600).
        run = ('B="$1"; mkdir -p /tmp/appdir /tmp/rt /tmp/other; cp "$B" /tmp/appdir/dalinira-app; '
               'cp "$B" /tmp/rt/host; cp "$B" /tmp/other/xdg-open-like; '
               'for mode in redacted control wrongapp; do '
               'case $mode in redacted) OPTS="--passive --app /tmp/appdir/dalinira-app --runtime-dir /tmp/rt";; '
               'control) OPTS="";; wrongapp) OPTS="--passive --app /usr/bin/true --runtime-dir /tmp/rt";; esac; '
               '"$B" /evidence/observer-$mode.jsonl $OPTS --duration 2500 > /evidence/observer-$mode.log 2>&1 & M=$!; '
               'i=0; until grep -q TIMELINE-READY /evidence/observer-$mode.log; do i=$((i+1)); test $i -lt 100 || exit 4; sleep 0.05; done; '
               '/tmp/appdir/dalinira-app --fixture-app /tmp/rt/host /tmp/other/xdg-open-like 1200 > /evidence/fixture-$mode.log; '
               'wait $M; done; '
               ': > /evidence/exists.jsonl; set +e; '
               '"$B" /evidence/exists.jsonl --duration 100; echo "existing $? $(stat -c %s /evidence/exists.jsonl)" > /evidence/file-checks.log; '
               'ln -s /evidence/symlink-target /evidence/link.jsonl; "$B" /evidence/link.jsonl --duration 100; '
               'echo "symlink $? $(test -e /evidence/symlink-target && echo created || echo absent)" >> /evidence/file-checks.log; '
               '"$B" /evidence/fresh.jsonl --duration 100 > /dev/null; echo "fresh $? $(stat -c %a /evidence/fresh.jsonl)" >> /evidence/file-checks.log; '
               '"$B" /evidence/noapp.jsonl --passive --duration 100; echo "passive-no-app $?" >> /evidence/file-checks.log; '
               '"$B" /evidence/noruntime.jsonl --passive --app /tmp/appdir/dalinira-app --duration 100; echo "passive-no-runtime $?" >> /evidence/file-checks.log')
        args += ["--", "/bin/sh", "-ec", prologue +
                 'exec xvfb-run -a -e /evidence/xvfb.log -s "-screen 0 1280x900x24 -nolisten tcp -extension GLX" /bin/sh -ec \'' + run + '\' sh "$1"',
                 "sh", str(binary)]
    elif kwin:
        script = (prologue + CONTAINMENT_CHECK +
                  'mkdir -p /tmp/home/.config; printf "[Windows]\\nPlacement=Centered\\n\\n[Compositing]\\nEnabled=true\\n" > /tmp/home/.config/kwinrc\n'
                  'printf "%s\\n%s" "$1" "$(cat /evidence/session.sh)" > /tmp/session.sh\n'
                  'exec dbus-run-session -- kwin_wayland --virtual --xwayland --no-lockscreen --no-global-shortcuts '
                  '--socket wayland-dng --width 1920 --height 1080 --exit-with-session "/bin/sh /tmp/session.sh" '
                  '> /evidence/kwin.log 2>&1')
        args += ["--", "/bin/sh", "-ec", script, "sh", SESSION_CHECK]
    elif test_wm:
        # No GPU device exists in the root: the NVIDIA EGL vendor would crash
        # the X server's software GLX. Mesa only (llvmpipe), for X and Gecko.
        args[args.index("--chdir"):args.index("--chdir")] = [
            "--setenv", "__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/50_mesa.json",
            "--setenv", "__GLX_VENDOR_LIBRARY_NAME", "mesa"]
        # GLX stays at Xvfb's default (Mesa software); the WM runs as "test-wm".
        wm = ('cp "$TIMELINE" /tmp/test-wm; /tmp/test-wm --wm > /evidence/test-wm.log 2>&1 & WM=$!; '
              'i=0; until grep -q TEST-WM-READY /evidence/test-wm.log; do i=$((i+1)); test $i -lt 100 || exit 5; sleep 0.05; done; '
              'echo "TEST-WM: $(xdpyinfo -queryExtensions | grep -c GLX) GLX extension line(s)"; '
              'sh /evidence/session.sh; kill $WM')
        script = (prologue + CONTAINMENT_CHECK +
                  'exec xvfb-run -a -e /evidence/xvfb.log -s "-screen 0 1920x1080x24 -nolisten tcp" /bin/sh -c \'' + wm + '\'')
        args += ["--", "/bin/sh", "-ec", script]
    elif timeline or product:
        script = (prologue + CONTAINMENT_CHECK +
                  'exec xvfb-run -a -e /evidence/xvfb.log -s "-screen 0 1280x900x24 -nolisten tcp -extension GLX" /bin/sh /evidence/session.sh')
        args += ["--", "/bin/sh", "-ec", script]
    else:
        args += ["--", "/bin/sh", "-ec", prologue +
                 'exec xvfb-run -a -e /evidence/xvfb.log -s "-screen 0 1280x900x24 -nolisten tcp -extension GLX" "$1" "$2"',
                 "sh", str(binary), sys.argv[3] if len(sys.argv) > 3 else "--verify"]
    try:
        print("SEALED: " + ("engine-free X11; " if engine_free else "") +
              ("private nested KWin + XWayland; " if kwin else "") +
              ("Xvfb + reparenting test WM, GLX default; " if test_wm else "") +
              "private PID/network/mount/X11; no GPU devices" + ("" if kwin or test_wm else "; GLX disabled"), flush=True)
        code = subprocess.run(args, timeout=400 if product else 220).returncode
    except subprocess.TimeoutExpired:
        print("FAIL: sealed startup test timed out")
        return 1
    if observer_fixture:
        return check_observer(evidence) if code == 0 else 1
    if not (timeline or product or kwin or test_wm):
        return code
    for log in ["kwin.log"]:
        p = evidence / log
        if p.exists() and kwin:
            text = p.read_text(errors="replace")
            for line in text.splitlines():
                if line.startswith(("CONTAINMENT", "SESSION", "vendor", "  dimensions")) or "XWAYLAND" in line or "GLX" in line:
                    print(line)
    rc_file = evidence / "session-rc"
    session_rc = int(rc_file.read_text().strip() or 1) if rc_file.exists() else None
    print(f"SESSION-RC {session_rc} (sandbox exit {code})")
    failures = analyse(evidence, product, baseline, "--layout-steps" in test_args or "--clock-matrix" in test_args) if timeline else 0
    if session_rc != 0:
        return 1
    if baseline:
        return 0 if failures else 1
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
