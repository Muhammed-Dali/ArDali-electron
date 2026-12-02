#!/usr/bin/env python3
"""Engine-free lifecycle tests: fake host only, private files/PID/network, offscreen Qt."""
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from developer_picker_gui_supervisor import socket_directories


def main():
    repo = Path(__file__).resolve().parents[3]
    binary, mode, evidence = Path(sys.argv[1]).resolve(), sys.argv[2], Path(sys.argv[3]).resolve()
    build_root = Path(os.environ.get("DALINIRA_BUILD_DIR", repo)).resolve()
    # These modes select makeFakeRuntime, never developmentPaths/real Gecko.
    allowed = {
        "dalinira-browser-gecko-window-test": {"--focus-handoff", "--startup-cancellation"},
        # The adapter's default suite always starts makeFakeRuntime; this
        # single extra argument selects none of its special helper branches.
        "dalinira-browser-gecko-adapter-test": {"--fake-host-suite"},
    }
    in_checkout = binary.is_relative_to(repo)
    in_build_root = binary.is_relative_to(build_root)
    if not (in_checkout or in_build_root) or mode not in allowed.get(binary.name, set()):
        raise SystemExit("REFUSED: only reviewed engine-free fake-host test modes are allowed")
    external_build = not in_checkout
    if external_build:
        root_stat = build_root.stat()
        if repo.is_relative_to(build_root) or root_stat.st_uid != os.geteuid() or root_stat.st_mode & 0o022:
            raise SystemExit("REFUSED: external test build directory is not private to this user")
    if not shutil.which("bwrap"):
        if os.environ.get("DALINIRA_REQUIRE_SEALED_TESTS") == "1":
            print("FAIL: required sealed test could not find bubblewrap")
            return 1
        print("SKIP: bubblewrap is required for fake-host test isolation")
        return 77
    evidence.mkdir(parents=True, exist_ok=True, mode=0o700)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    args = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--tmpfs", "/"]
    for name in sorted(os.listdir("/")):
        if os.path.islink("/" + name):
            args += ["--symlink", os.readlink("/" + name), "/" + name]
    readonly = ["/usr", "/etc", "/sys", str(repo)]
    for path in readonly:
        args += ["--ro-bind", path, path]
    args += ["--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", "--tmpfs", "/run",
             "--tmpfs", "/var", "--dir", "/var/tmp", "--symlink", "../run", "/var/run"]
    if external_build:
        # The test binary references its fake Gecko host by the absolute build path.
        readonly.append(str(build_root))
        args += ["--ro-bind", str(build_root), str(build_root)]
    args += ["--bind", str(evidence), "/evidence"]
    for directory in socket_directories([p for p in readonly if p != "/sys"], [str(evidence)]):
        args += ["--tmpfs", directory]
    args += ["--clearenv", "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "LANG", "C.UTF-8",
             "--setenv", "HOME", "/tmp/home", "--setenv", "XDG_RUNTIME_DIR", "/tmp/runtime",
             "--setenv", "QT_QPA_PLATFORM", "offscreen", "--setenv", "NO_AT_BRIDGE", "1",
             "--setenv", "DBUS_SESSION_BUS_ADDRESS", "disabled:", "--chdir", "/evidence", "--",
             "/bin/sh", "-ec", 'test ! -e /dev/dri; mkdir -m 700 /tmp/home /tmp/runtime; exec "$1" "$2"',
             "sh", str(binary), mode]
    print("SEALED: fake host only; offscreen Qt; private PID/network/mount; no display/GPU/real-Gecko opt-in", flush=True)
    try:
        result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
    except subprocess.TimeoutExpired as error:
        output = error.stdout or b""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
        (evidence / "run.log").write_text(output + "\nFAIL: fake lifecycle test timed out\n")
        print("FAIL: fake lifecycle test timed out")
        return 1
    (evidence / "run.log").write_text(result.stdout)
    print(result.stdout, end="")
    output = result.stdout.lower()
    if result.returncode != 0 and "bwrap: loopback: failed rtm_newaddr: operation not permitted" in output:
        print("FAIL: bubblewrap could not configure loopback in the private network namespace")
        return 1
    namespace_unavailable = (
        "no permissions to create a new namespace" in output
        or "does not allow non-privileged user namespaces" in output
    )
    if result.returncode != 0 and namespace_unavailable:
        print("FAIL: the environment did not allow bubblewrap to create private Linux namespaces")
        return 1
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
