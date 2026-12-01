#!/usr/bin/env python3
"""Runs dalinira-browser-gecko-bookmark-bar-test with no network at all.

The containment is the developer picker supervisor's Gecko-phase one, reused
as is (developer_picker_gui_supervisor.deny_network): no_new_privs, Landlock
denying every TCP and UDP bind/connect/send and every Unix socket made outside
the test's process tree except the X display's socket file, plus its seccomp
filter. No user namespace: the Gecko runtime's ownership checks need the real
owners. Private HOME/XDG/runtime/tmp directories; the X display is reached by
its socket path (DISPLAY in path form, its cookie copied as display 0).

Before the test, a probe under the same containment must fail to connect to
an outside address; otherwise the run is refused.

Usage: gecko_bookmark_bar_contained.py TEST_BINARY
Exit: the test's code (77 = skipped), 2 = containment refused."""
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import developer_picker_gui_supervisor as supervisor  # noqa: E402


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    binary = argv[1]
    display = os.environ.get("DISPLAY", "")
    if not display.startswith(":"):
        print(f"SKIP: needs a local X display (:N), got {display!r}")
        return 77
    number = display[1:].split(".")[0]
    x_socket = f"/tmp/.X11-unix/X{number}"
    xauthority = os.environ.get("XAUTHORITY", "")
    if not os.path.exists(x_socket) or not xauthority or not os.access(xauthority, os.R_OK):
        print("SKIP: no X socket or X authority")
        return 77
    if supervisor.landlock_abi() < supervisor.LANDLOCK_NETWORK_ABI:
        print(f"SKIP (BLOCKED): Landlock ABI {supervisor.landlock_abi()} has no UDP rules; no weaker containment")
        return 77

    root = pathlib.Path(tempfile.mkdtemp(prefix="dng-gecko-bar-"))
    try:
        os.chmod(root, 0o700)
        for sub in ("home/.config", "home/.cache", "home/.local/share", "home/.local/state", "runtime", "tmp"):
            (root / sub).mkdir(parents=True, exist_ok=True)
        os.chmod(root / "runtime", 0o700)
        supervisor.path_display_xauthority(xauthority, root / "runtime/Xauthority", number)
        dead = "http://127.0.0.1:9"
        env = {
            "PATH": "/usr/bin:/bin", "LANG": os.environ.get("LANG", "C.UTF-8"),
            "HOME": str(root / "home"), "XDG_CONFIG_HOME": str(root / "home/.config"),
            "XDG_CACHE_HOME": str(root / "home/.cache"), "XDG_DATA_HOME": str(root / "home/.local/share"),
            "XDG_STATE_HOME": str(root / "home/.local/state"), "XDG_RUNTIME_DIR": str(root / "runtime"),
            "TMPDIR": str(root / "tmp"), "DISPLAY": x_socket, "XAUTHORITY": str(root / "runtime/Xauthority"),
            "DBUS_SESSION_BUS_ADDRESS": "disabled:", "NO_AT_BRIDGE": "1",
            "QT_QPA_PLATFORM": "xcb", "GDK_BACKEND": "x11",
            "http_proxy": dead, "https_proxy": dead, "all_proxy": dead,
            "HTTP_PROXY": dead, "HTTPS_PROXY": dead, "ALL_PROXY": dead,
        }
        for key in ("DALINIRA_GECKO_RUNTIME", "DALINIRA_GECKO_HOST_APP", "DALINIRA_UI_LANGUAGE"):
            if os.environ.get(key):
                env[key] = os.environ[key]
        contain = lambda: supervisor.deny_network([x_socket])  # noqa: E731

        # The containment must hold: an outside TCP connection is refused.
        probe = subprocess.run(
            [sys.executable, "-I", "-c",
             "import socket,sys\n"
             "s=socket.socket(); s.settimeout(3)\n"
             "try:\n s.connect(('1.1.1.1',443)); print('CONNECTED'); sys.exit(1)\n"
             "except PermissionError as e:\n print('REFUSED', e.errno); sys.exit(0)\n"
             "except OSError as e:\n print('OSERROR', e.errno); sys.exit(1)\n"],
            env=env, preexec_fn=contain, capture_output=True, text=True, timeout=20)
        if probe.returncode != 0:
            print(f"CONTAINMENT-REFUSED: probe {probe.stdout.strip()} {probe.stderr.strip()[-200:]}")
            return 2
        print(f"CONTAINMENT-OK: outside TCP connect {probe.stdout.strip()} (Landlock ABI {supervisor.landlock_abi()})",
              flush=True)
        child = subprocess.run([binary], env=env, preexec_fn=contain, cwd=str(root))
        return child.returncode
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
