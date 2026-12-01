#!/usr/bin/env python3
"""Real first-frame pixels on a private X server; no desktop, GPU or egress."""
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from developer_picker_gui_supervisor import socket_directories


def main():
    if os.environ.get("DALINIRA_GECKO_HOST_TESTS") != "1":
        print("SKIP: real Gecko checks are opt-in")
        return 77
    binary = Path(sys.argv[1]).resolve()
    evidence = Path(sys.argv[2]).resolve()
    repo = Path(__file__).resolve().parents[3]
    if not shutil.which("bwrap") or not shutil.which("xvfb-run"):
        print("SKIP: bubblewrap and Xvfb are required")
        return 77
    evidence.mkdir(parents=True, exist_ok=True, mode=0o700)
    (evidence / "xvfb.log").unlink(missing_ok=True)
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
             "--setenv", "DALINIRA_GUI_TESTS", "1", "--setenv", "DALINIRA_SEALED_FIRST_PRESENTATION", "1",
             "--setenv", "DALINIRA_GECKO_GUI_ROOT", "/evidence", "--chdir", "/evidence", "--",
             "/bin/sh", "-ec", 'ulimit -c 0; test ! -e /dev/dri; mkdir -m 700 /tmp/home /tmp/runtime; '
             'mkdir -m 1777 /tmp/.X11-unix; '
             'exec xvfb-run -a -e /evidence/xvfb.log -s "-screen 0 1280x900x24 -nolisten tcp -extension GLX" "$1" --first-presentation-x11',
             "sh", str(binary)]
    try:
        print("SEALED: private PID/network/mount/X11; no GPU devices; GLX disabled", flush=True)
        return subprocess.run(args, timeout=150).returncode
    except subprocess.TimeoutExpired:
        print("FAIL: sealed first-presentation test timed out")
        return 1


if __name__ == "__main__":
    sys.exit(main())
