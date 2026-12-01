#!/usr/bin/env python3
"""Authorized safe-gui-test.sh only; no display probe or launch during preparation."""
import json, os, pathlib, resource, subprocess, sys
if os.environ.get("DALINIRA_GUI_TESTS") != "1":
    print("SKIP: explicit GUI authorization and safe-gui-test.sh required")
    sys.exit(77)
if len(sys.argv) != 3 or sys.argv[2] not in ("picker", "cosmetics", "overlays", "multiwindow"):
    raise SystemExit("unknown fixed GUI fixture")
if not os.environ.get("DISPLAY") or os.environ.get("QT_QPA_PLATFORM") != "xcb":
    raise SystemExit("native X11 display required")
def private_root(key):
    p = pathlib.Path(os.environ.get(key, ""))
    if not p.is_absolute() or not p.is_dir() or p.is_symlink() or p.stat().st_uid != os.getuid() or p.stat().st_mode & 0o077:
        raise SystemExit("private authorized root required: " + key)
    return p
case = sys.argv[2]
evidence = private_root("DALINIRA_GECKO_GUI_ROOT") / case
evidence.mkdir(mode=0o700)  # One execution only; never reuse prior evidence.
private = private_root("DALINIRA_GECKO_GUI_PRIVATE_ROOT") / case
private.mkdir(mode=0o700)
for key, name in {"HOME":"home", "XDG_CONFIG_HOME":"config", "XDG_CACHE_HOME":"cache", "XDG_DATA_HOME":"data",
                  "XDG_STATE_HOME":"state", "TMPDIR":"tmp", "XDG_RUNTIME_DIR":"runtime"}.items():
    p = private / name; p.mkdir(mode=0o700); os.environ[key] = str(p)
os.environ["DALINIRA_GECKO_GUI_ROOT"] = str(evidence)
os.environ["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=" + str(private / "no-bus")
os.environ["NO_AT_BRIDGE"] = "1"
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
args = [sys.argv[1]] + ([] if case == "overlays" else ["--multi-window"] if case == "multiwindow" else ["--" + case + "-x11"])
(evidence / "isolation.json").write_text(json.dumps({"command":args, "privateRoot":str(private),
    "coreLimits":resource.getrlimit(resource.RLIMIT_CORE), "display":os.environ["DISPLAY"]}, indent=2))
# Child shares the safety runner's process session, timeout and resource monitor.
with (evidence / "output.log").open("xb") as log:
    child = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for line in iter(child.stdout.readline, b""):
        log.write(line); log.flush()
        sys.stdout.buffer.write(line); sys.stdout.buffer.flush()
    rc = child.wait()
(evidence / "exit.json").write_text(json.dumps({"exitCode":rc}))
# A CTest skip is a failed authorized execution, never a GUI PASS.
sys.exit(rc if rc >= 0 and rc != 77 else 1)
