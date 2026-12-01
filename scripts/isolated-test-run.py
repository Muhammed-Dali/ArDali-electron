#!/usr/bin/env python3
"""Runs a test command (ctest, scripts/safe-gui-test.sh, a test binary) so it
cannot read or change the user's home: a Landlock ruleset grants every
top-level directory except /home and /root, and under the user's home only
this repository (read-write) and a configured Gecko development runtime
(read-only). Everything the command starts inherits the ruleset; it cannot be
lifted. HOME and the XDG directories point at a private temporary directory,
removed afterwards.

CMake already gives every test its own private HOME/XDG directories; this
also stops code that ignores them (a hard-coded path, getpwuid()). Landlock
needs no namespace, so file ownership stays as it is (the Gecko runtime's
ownership checks see the real owners) and display, D-Bus and audio sockets
under /tmp and $XDG_RUNTIME_DIR stay reachable.

Every CTest test already runs through it (CMake's TEST_LAUNCHER for test
executables, scripts/gui-test-gate.sh for the GUI tier), except the tests
that build their own namespace sandbox (security_netns_run.sh, the contained
Gecko supervisor): Landlock forbids the mount changes those need, and they
contain themselves. By hand, for any other command:

  scripts/isolated-test-run.py ./build/some-test-binary

Refuses to run the command without Landlock (no weaker fallback).
"""
import ctypes
import os
import pwd
import re
import shutil
import subprocess
import sys
import tempfile

SYS_CREATE_RULESET, SYS_ADD_RULE, SYS_RESTRICT_SELF = 444, 445, 446
PR_SET_NO_NEW_PRIVS = 38
RULE_PATH_BENEATH = 1
O_PATH = 0o10000000
# Filesystem rights by Landlock ABI (RESOLVE_UNIX is left unhandled: Unix
# sockets keep working wherever they are).
FS_RIGHTS = {1: (1 << 13) - 1,          # execute ... make_sym
             2: (1 << 14) - 1,          # + refer
             3: (1 << 15) - 1,          # + truncate
             5: (1 << 16) - 1}          # + ioctl_dev
READ_EXEC = (1 << 0) | (1 << 2) | (1 << 3)  # execute, read_file, read_dir

libc = ctypes.CDLL(None, use_errno=True)


class RulesetAttr(ctypes.Structure):
    _fields_ = [("handled_access_fs", ctypes.c_uint64)]


class PathBeneathAttr(ctypes.Structure):
    _pack_ = 1
    _layout_ = "ms"
    _fields_ = [("allowed_access", ctypes.c_uint64), ("parent_fd", ctypes.c_int32)]


def die(message, code=1):
    print("isolated-test-run: " + message, file=sys.stderr)
    sys.exit(code)


def handled_rights():
    abi = libc.syscall(SYS_CREATE_RULESET, None, ctypes.c_size_t(0), 1)
    if abi < 1:
        die("Landlock is not available; refusing to run the tests without it")
    return FS_RIGHTS[max(k for k in FS_RIGHTS if k <= abi)]


def gecko_runtime_roots(repo, home):
    roots = set()
    for name in os.listdir(repo):
        cache = os.path.join(repo, name, "CMakeCache.txt")
        if not os.path.isfile(cache):
            continue
        with open(cache, errors="replace") as f:
            for line in f:
                m = re.match(r"DALINIRA_GECKO_DEVELOPMENT_RUNTIME:PATH=(.+)", line.strip())
                if m and m.group(1).startswith(home + "/"):
                    top = os.path.join(home, m.group(1)[len(home) + 1:].split("/")[0])
                    if os.path.isdir(top) and top != repo:
                        roots.add(top)
    return sorted(roots)


def restrict(repo, home, rights):
    if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
        die("no_new_privs failed")
    attr = RulesetAttr(rights)
    fd = libc.syscall(SYS_CREATE_RULESET, ctypes.byref(attr), ctypes.c_size_t(ctypes.sizeof(attr)), 0)
    if fd < 0:
        die("cannot create the Landlock ruleset")

    def allow(path, access):
        target = os.open(path, O_PATH | os.O_CLOEXEC)
        rule = PathBeneathAttr(access & rights, target)
        ok = libc.syscall(SYS_ADD_RULE, fd, RULE_PATH_BENEATH, ctypes.byref(rule), 0) == 0
        os.close(target)
        if not ok:
            die(f"cannot grant {path}")

    strict = os.environ.get("DALINIRA_TEST_STRICT_FILESYSTEM") == "1"
    home_top = "/" + home.strip("/").split("/")[0]       # /home
    if strict:
        # The test namespace has private /tmp and /run and hidden GPU
        # devices. Everything else outside this allow-list (including
        # mounted personal volumes) stays denied. /proc remains usable by
        # the engine's own nested sandbox; do not disable that sandbox.
        for path in ("/usr", "/etc", "/sys", "/lib", "/lib64", "/bin", "/sbin"):
            if os.path.isdir(path):
                allow(os.path.realpath(path), READ_EXEC)
        for path in ("/proc", "/dev", "/tmp", "/run"):
            allow(path, rights)
    else:
        for name in os.listdir("/"):
            path = "/" + name
            if path in (home_top, "/root") or not os.path.isdir(path) or os.path.islink(path):
                continue
            allow(path, rights)
    allow(repo, rights)
    if not strict:
        for runtime in gecko_runtime_roots(repo, home):
            allow(runtime, READ_EXEC)
    if libc.syscall(SYS_RESTRICT_SELF, fd, 0) != 0:
        die("cannot apply the Landlock ruleset")
    os.close(fd)
    if strict:
        print("isolated-test-run: strict filesystem Landlock applied; personal volumes denied", flush=True)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    if os.environ.get("DALINIRA_ISOLATED_TEST_RUN") == "1":   # already inside
        os.execvp(argv[1], argv[1:])
    repo = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    home = os.path.realpath(pwd.getpwuid(os.getuid()).pw_dir)
    rights = handled_rights()
    # Landlock-only (DALINIRA_LANDLOCK_ONLY=1): the last step of a test
    # sandbox that set up its own namespaces and private environment
    # (security_netns_run.sh, the developer picker supervisor's phases):
    # restrict and run, environment unchanged.
    if os.environ.get("DALINIRA_LANDLOCK_ONLY") == "1":
        os.environ["DALINIRA_ISOLATED_TEST_RUN"] = "1"
        restrict(repo, home, rights)
        os.execvp(argv[1], argv[1:])
    # As a CTest launcher (CMake's TEST_LAUNCHER, scripts/gui-test-gate.sh):
    # the test already has its private HOME/XDG directories; restrict and run.
    private_root = os.environ.get("DALINIRA_TEST_ISOLATION_ROOT", "")
    if private_root:
        if not os.path.realpath(private_root).startswith(repo + "/"):
            die(f"unexpected private test directory {private_root}")
        os.environ["DALINIRA_ISOLATED_TEST_RUN"] = "1"
        restrict(repo, home, rights)
        os.execvp(argv[1], argv[1:])
    private = tempfile.mkdtemp(prefix="dalinira-test-home.")
    if private.startswith(home + "/") and not private.startswith(repo + "/"):
        die("the private test home would be inside the user's home")
    env = dict(os.environ)
    for var, sub in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"),
                     ("XDG_CACHE_HOME", "cache"), ("XDG_STATE_HOME", "state")):
        os.makedirs(os.path.join(private, sub), mode=0o700)
        env[var] = os.path.join(private, sub)
    env["DALINIRA_ISOLATED_TEST_RUN"] = "1"
    pid = os.fork()
    if pid == 0:
        restrict(repo, home, rights)
        try:
            os.execvpe(argv[1], argv[1:], env)
        except OSError as e:
            print(f"isolated-test-run: {argv[1]}: {e}", file=sys.stderr)
            os._exit(127)
    try:
        _, status = os.waitpid(pid, 0)
    except KeyboardInterrupt:
        os.kill(pid, 15)
        _, status = os.waitpid(pid, 0)
    shutil.rmtree(private, ignore_errors=True)
    return os.waitstatus_to_exitcode(status) if status else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
