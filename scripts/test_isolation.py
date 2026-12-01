#!/usr/bin/env python3
"""DaliNira test isolation: no test may read or change the user's own data.

CMake gives every registered test a private HOME and XDG_{CONFIG,DATA,CACHE,
STATE}_HOME under <build>/test-isolation/<test>/ (see the end of
CMakeLists.txt). This script backs that up:

  setup  ROOT TESTS_FILE   fixture setup: recreate every test's private
                           directories; record the user's real DaliNira data
                           (file sizes and modification times, never contents)
  verify ROOT              fixture cleanup: the user's real data is unchanged
                           (exit 1), or could have been changed by a DaliNira
                           browser the user had running (exit 77, reported);
                           then remove the private directories
  check-env                a test's own view: it runs inside its private
                           directories, not in the user's home
  coverage BUILD           every registered test has the isolation
  selftest                 the checks above catch a changed (fake) user file
                           and a leaked XDG directory

The user's real home comes from the password database, never from $HOME.
"""
import json
import os
import pwd
import re
import shutil
import subprocess
import sys

SKIP = 77
DIRS = ("home", "config", "data", "cache", "state")
VARS = {"HOME": "home", "XDG_CONFIG_HOME": "config", "XDG_DATA_HOME": "data",
        "XDG_CACHE_HOME": "cache", "XDG_STATE_HOME": "state"}
# Tests that build their own namespace sandbox (Landlock forbids the mount
# changes they need; they keep the user's home out of reach themselves).
SELF_CONTAINED = ("--contained-check", "security_netns_run.sh", "gui-netns-exec.sh")
# These Gecko runners use a private bubblewrap root before executing a test.
BWRAP_RUNNERS = (
    "browser/native/tests/gecko_startup_window_sealed.py",
    "browser/native/tests/gecko_first_presentation_sealed.py",
    "browser/native/tests/gecko_fake_lifecycle_sealed.py",
)
BWRAP_REQUIRED = (
    '["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--tmpfs", "/"]',
    'readonly = ["/usr", "/etc", "/sys", str(repo)]',
    '["--ro-bind", path, path]',
    '"--tmpfs", "/tmp", "--tmpfs", "/run"',
    'socket_directories([p for p in readonly if p != "/sys"], [str(evidence)])',
    '["--tmpfs", directory]',
    '"--clearenv"',
    '"--setenv", "HOME", "/tmp/home"',
    'subprocess.run(args,',
)
# Large, constantly rewritten caches inside the user's DaliNira profiles are
# not personal data a test could damage; everything else is compared.
CACHE_DIR = re.compile(r"^(cache|cache2|Cache|Code Cache|GPUCache|GrShaderCache|ShaderCache|DawnCache|"
                       r"DawnGraphiteCache|DawnWebGPUCache|CacheStorage|ScriptCache|startupCache|"
                       r"shader-cache|thumbnails|newtab_favicons)$")


def real_home():
    # Only the self-test points this at a fake home of its own.
    return os.environ.get("DALINIRA_TEST_ISOLATION_FAKE_REAL_HOME") or pwd.getpwuid(os.getuid()).pw_dir


def user_data_roots():
    home = real_home()
    return [os.path.join(home, ".config", "DaliNira"),
            os.path.join(home, ".local", "share", "DaliNira"),
            os.path.join(home, ".config", "kioslaverc")]


def fingerprint():
    files = {}
    for root in user_data_roots():
        if os.path.isfile(root):
            st = os.stat(root)
            files[root] = [st.st_size, st.st_mtime_ns]
            continue
        for directory, subdirs, names in os.walk(root):
            subdirs[:] = [d for d in subdirs if not CACHE_DIR.match(d)]
            for name in names:
                path = os.path.join(directory, name)
                try:
                    st = os.lstat(path)
                except OSError:
                    continue
                files[path] = [st.st_size, st.st_mtime_ns]
    return files


def user_browser_running():
    """A DaliNira browser the user runs: its HOME is the user's real home."""
    home = real_home().encode()
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open(f"/proc/{pid}/comm", "rb") as f:
                comm = f.read().strip()
            if not comm.startswith(b"dalinira-brows"):
                continue
            with open(f"/proc/{pid}/environ", "rb") as f:
                env = dict(v.split(b"=", 1) for v in f.read().split(b"\0") if b"=" in v)
        except OSError:
            continue
        if env.get(b"HOME") == home:
            return True
    return False


def setup(root, tests_file):
    root = os.path.abspath(root)
    if root == real_home() or not root.endswith("/test-isolation"):
        sys.exit(f"refusing to manage {root}")
    if os.path.isdir(root):
        shutil.rmtree(root)
    with open(tests_file) as f:
        tests = [line.strip() for line in f if line.strip()]
    for test in tests:
        for d in DIRS:
            os.makedirs(os.path.join(root, test, d), mode=0o700)
    with open(os.path.join(root, ".real-user-data.json"), "w") as f:
        json.dump({"files": fingerprint(), "browserRunning": user_browser_running()}, f)
    print(f"test isolation: {len(tests)} private homes under {root}")


def verify(root):
    root = os.path.abspath(root)
    try:
        with open(os.path.join(root, ".real-user-data.json")) as f:
            before = json.load(f)
    except OSError:
        print("test isolation: no record from the setup step")
        return 1
    after = fingerprint()
    old = before["files"]
    changed = sorted(p for p in set(old) | set(after) if old.get(p) != after.get(p))
    running = before["browserRunning"] or user_browser_running()
    if os.environ.get("DALINIRA_KEEP_TEST_HOMES") != "1":
        shutil.rmtree(root, ignore_errors=True)
    if not changed:
        if not after and os.environ.get("DALINIRA_ISOLATED_TEST_RUN") == "1":
            print("test isolation: sandboxed run - the user's home was not visible to any test")
        else:
            print(f"test isolation: the user's DaliNira data is unchanged ({len(after)} files)")
        return 0
    for path in changed[:50]:
        print(f"  changed: {path}")
    if running:
        print("test isolation: user data changed while the user's own DaliNira browser was running; "
              "the change cannot be attributed to a test (reported, not failed)")
        return SKIP
    print("test isolation: FAIL - a test changed the user's real DaliNira data")
    return 1


def check_env():
    home = real_home()
    root = os.environ.get("DALINIRA_TEST_ISOLATION_ROOT", "")
    problems = []
    if not root or root.startswith(os.path.join(home, ".")):
        problems.append(f"no private isolation root ({root!r})")
    for var, sub in VARS.items():
        value = os.path.realpath(os.environ.get(var, ""))
        if value != os.path.realpath(os.path.join(root, sub)):
            problems.append(f"{var}={value!r} is not the private {sub} directory")
        if value == home or value.startswith(os.path.join(home, ".")):
            problems.append(f"{var} points into the user's home")
    if os.path.expanduser("~") == home:
        problems.append("~ resolves to the user's home")
    for p in problems:
        print("  " + p)
    print("test isolation: canary " + ("FAILED" if problems else "ok: HOME and XDG directories are private"))
    return 1 if problems else 0


def coverage(build):
    out = subprocess.run(["ctest", "--show-only=json-v1"], cwd=build, capture_output=True, text=True, check=True)
    missing, kinds = [], {}
    repo = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    sealed_runners = set()
    for relative in BWRAP_RUNNERS:
        path = os.path.join(repo, relative)
        with open(path, encoding="utf-8") as f:
            source = f.read()
        if all(marker in source for marker in BWRAP_REQUIRED):
            sealed_runners.add(path)
        else:
            missing.append(f"{relative} (private bubblewrap setup changed)")
    tests = json.loads(out.stdout)["tests"]
    for test in tests:
        props = {p["name"]: p["value"] for p in test.get("properties", [])}
        mods = props.get("ENVIRONMENT_MODIFICATION", [])
        mods = mods if isinstance(mods, list) else [mods]
        isolated = {m.split("=", 1)[0] for m in mods if "=set:" in m and "/test-isolation/" in m}
        fixtures = props.get("FIXTURES_REQUIRED", props.get("FIXTURES_SETUP", props.get("FIXTURES_CLEANUP", [])))
        fixtures = fixtures if isinstance(fixtures, list) else [fixtures]
        if not set(VARS) <= isolated or "dalinira-isolated-home" not in fixtures:
            missing.append(test["name"] + " (no private HOME/XDG directories)")
            continue
        # And out of reach of the user's home: Landlock, or a sandbox of its own.
        argv = test.get("command") or []
        command = " ".join(argv)
        sealed = len(argv) > 2 and argv[1] == "-I" and argv[2] in sealed_runners
        kind = ("self-contained" if sealed or any(m in command for m in SELF_CONTAINED) else
                "landlock" if "isolated-test-run.py" in command or "gui-test-gate.sh" in command else
                "tooling" if "test_isolation.py" in command else None)
        if kind is None:
            missing.append(test["name"] + " (not run under Landlock or a sandbox of its own)")
        else:
            kinds[kind] = kinds.get(kind, 0) + 1
    # These namespace runners apply Landlock after setting up their namespaces.
    for relative, marker in (("browser/native/tests/security_netns_run.sh", "DALINIRA_LANDLOCK_ONLY=1 python3 -I"),
                             ("scripts/gui-netns-exec.sh", "DALINIRA_LANDLOCK_ONLY=1 python3 -I"),
                             ("browser/native/tests/developer_picker_gui_supervisor.py", 'DALINIRA_LANDLOCK_ONLY="1"')):
        with open(os.path.join(repo, relative)) as f:
            if marker not in f.read():
                missing.append(f"{relative} (its sandbox no longer applies Landlock)")
    for name in missing:
        print("  not isolated: " + name)
    print(f"test isolation: {len(tests)}/{len(tests)} tests checked, {len(missing)} problems {kinds}")
    return 1 if missing else 0


def selftest():
    """The guard catches a change to (a fake) user data and a leaked HOME."""
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        fake = os.path.join(tmp, "fakehome")
        conf = os.path.join(fake, ".config", "DaliNira")
        os.makedirs(conf)
        history = os.path.join(conf, "SongFinderHistory.conf")
        with open(history, "w") as f:
            f.write("[history]\n")
        os.environ["DALINIRA_TEST_ISOLATION_FAKE_REAL_HOME"] = fake
        root = os.path.join(tmp, "build", "test-isolation")
        tests = os.path.join(tmp, "tests.txt")
        with open(tests, "w") as f:
            f.write("a\n")
        results = []
        setup(root, tests)
        results.append(("unchanged data passes", verify(root) == 0))
        setup(root, tests)
        with open(history, "a") as f:
            f.write("1\\title=Song 0\n")
        os.utime(history, ns=(1, 1))
        results.append(("a changed file fails", verify(root) == 1))
        setup(root, tests)
        os.remove(history)
        results.append(("a removed file fails", verify(root) == 1))
        private = os.path.join(root, "a")
        os.makedirs(private, exist_ok=True)
        env = {"DALINIRA_TEST_ISOLATION_ROOT": private}
        env.update({var: os.path.join(private, sub) for var, sub in VARS.items()})
        saved = {k: os.environ.get(k) for k in env}
        os.environ.update(env)
        results.append(("private directories pass the canary", check_env() == 0))
        os.environ["XDG_CONFIG_HOME"] = os.path.join(fake, ".config")
        results.append(("a leaked XDG_CONFIG_HOME fails the canary", check_env() == 1))
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        del os.environ["DALINIRA_TEST_ISOLATION_FAKE_REAL_HOME"]
    for name, ok in results:
        print(("  ok   " if ok else "  FAIL ") + name)
    return 0 if all(ok for _, ok in results) else 1


def main(argv):
    if len(argv) == 4 and argv[1] == "setup":
        setup(argv[2], argv[3])
        return 0
    if len(argv) == 3 and argv[1] == "verify":
        return verify(argv[2])
    if len(argv) == 2 and argv[1] == "check-env":
        return check_env()
    if len(argv) == 3 and argv[1] == "coverage":
        return coverage(argv[2])
    if len(argv) == 2 and argv[1] == "selftest":
        return selftest()
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
