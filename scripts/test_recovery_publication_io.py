"""Independently restart Guard after failures at the publication boundary."""
from contextlib import ExitStack
import errno
import hashlib
import json
import os
from pathlib import Path
import runpy
import signal
import stat
import subprocess
import sys
import time
import unittest
from unittest import mock

from test_recovery_durable import BOOT, GUARD, HERE, cursor
import test_recovery_durable as fixtures


READER = r"""
from pathlib import Path
import runpy
import sys

recovery_path, guard_path, store, legacy, state, sentinel = sys.argv[1:]
load = runpy.run_path
recovery = load(recovery_path)
settings = recovery["initialize_store"].__globals__
settings["STORE_ROOT"] = Path(store)
settings["CODE_UPGRADE_ROOT"] = Path(legacy)
settings["PERSISTENT_FILESYSTEMS"] = {"tmpfs", "btrfs", "ext4", "overlay"}
guard = load(guard_path)
real_run_path = runpy.run_path
def use_fixture(name, *args, **kwargs):
    if Path(name).resolve() == Path(recovery_path):
        return recovery
    return real_run_path(name, *args, **kwargs)
runpy.run_path = use_fixture
sys.argv = [guard_path, "--state", state, "--timeout", "8", "--",
            sys.executable, "-I", "-c", "from pathlib import Path; Path(" + repr(sentinel) + ").touch()"]
sys.exit(guard["main"]())
"""


class PublicationIOTests(unittest.TestCase):
    setUp = fixtures.DurableTests.setUp
    sha = fixtures.DurableTests.sha
    reader = fixtures.DurableTests.reader
    write_resolution = fixtures.DurableTests.write_resolution
    approve = fixtures.DurableTests.approve
    same = fixtures.DurableTests.same
    apply_same = fixtures.DurableTests.apply_same

    def run_guard(self):
        fake_bin = self.top / "bin"
        fake_bin.mkdir(exist_ok=True)
        fake = fake_bin / "journalctl"
        fake.write_text("#!/usr/bin/python3\n"
                        "import sys,json\n"
                        "c=sys.argv[sys.argv.index('--cursor')+1]\n"
                        "print(json.dumps({'__CURSOR':c,'MESSAGE':'fixture'}))\n"
                        "print('-- cursor: '+c)\n")
        fake.chmod(0o700)
        marker = self.top / "guard-child-started"
        result = subprocess.run(
            [sys.executable, "-I", "-c", READER, str(HERE / "health_recovery.py"),
             str(HERE / "system-health-guard.py"), str(self.store), str(self.top / "legacy-upgrades"),
             str(self.source), str(marker)],
            env=dict(os.environ, PATH=str(fake_bin) + ":" + os.environ["PATH"]),
            capture_output=True, text=True, timeout=12,
        )
        return result, marker

    def assert_guard_refused(self):
        result, marker = self.run_guard()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertFalse(marker.exists(), result.stdout + result.stderr)
        return result

    def legacy_session(self, hashes=None):
        with ExitStack() as stack:
            if hashes is not None:
                stack.enter_context(mock.patch.dict(self.globals, {"code_hashes": lambda: hashes}))
            path = self.top / "legacy-plan.json"
            proposal = self.r["prepare"](self.source, self.resolution, self.top / "legacy-session",
                                         reader=self.reader, boot=BOOT, now=100)
            path.write_bytes(self.r["encode"](proposal))
            self.apply_same((path, self.approve(path)))
        return path

    def terminal_fault(self, old_name, commit_name, operation):
        original_unlink = os.unlink
        original_fsync = os.fsync
        original_member = self.globals["write_member"]
        seen = {"unlink": False, "fsync": False, "recreate": False}
        fixed = "commit_publication" in self.globals

        def unlink(path, *args, **kwargs):
            result = original_unlink(path, *args, **kwargs)
            if Path(path).name == old_name:
                seen["unlink"] = True
            return result

        def fsync(fd):
            if not seen["fsync"] and (
                (not fixed and seen["unlink"]) or
                (fixed and stat.S_ISDIR(os.fstat(fd).st_mode)
                 and any(n.startswith(".pending-" + commit_name + "-") for n in os.listdir(fd)))
            ):
                seen["fsync"] = True
                raise OSError(errno.EIO, "terminal publication fsync")
            return original_fsync(fd)

        def member(fd, name, data, mode=0o400):
            if name == old_name and seen["unlink"]:
                seen["recreate"] = True
                raise OSError(errno.EIO, "cannot recreate removed fence")
            return original_member(fd, name, data, mode)

        with mock.patch.object(os, "unlink", side_effect=unlink), \
             mock.patch.object(os, "fsync", side_effect=fsync), \
             mock.patch.dict(self.globals, {"write_member": member}):
            with self.assertRaisesRegex(OSError, "terminal publication"):
                operation()
        self.assertTrue(seen["fsync"])
        self.assertEqual(seen["unlink"], not fixed, seen)
        self.assertEqual(seen["recreate"], not fixed, seen)
        print(f"fault injected at {commit_name}: {seen}", flush=True)

    def prepare_compat_fixture(self):
        path = self.legacy_session()
        plan_sha = self.sha(path)
        record = self.top / "binding.json"
        checksum = self.r["prepare_compat"](path, ["evidence"], record)
        approval = self.top / "binding-approval.json"
        now = int(time.time())
        approval.write_bytes(self.r["encode"]({
            "schema": self.r["SCHEMA"], "action": "approve-legacy-evidence", "compatSha256": checksum,
            "operator": "isolated fixture", "statement": self.r["COMPAT_STATEMENT"],
            "approvedAt": now, "expiresAt": now + 120,
        }))
        backup = self.top / "backup.json"
        backup.write_bytes(self.resolution.read_bytes())
        self.resolution.unlink()
        return path, plan_sha, record, approval, backup

    def test_compat_parent_fsync_eio(self):
        path, plan_sha, record, approval, backup = self.prepare_compat_fixture()
        original = os.fsync
        hit = False

        def fsync(fd):
            nonlocal hit
            if not hit and stat.S_ISDIR(os.fstat(fd).st_mode) and plan_sha in os.listdir(fd):
                hit = True
                raise OSError(errno.EIO, "compat parent fsync")
            return original(fd)

        with mock.patch.object(os, "fsync", side_effect=fsync):
            with self.assertRaisesRegex(OSError, "compat parent"):
                self.r["install_compat"](path, record, approval, {"evidence": backup})
        self.assertTrue(hit)
        print("fault injected after compatibility directory became visible", flush=True)
        self.assert_guard_refused()

    def test_recovery_terminal_eio(self):
        paths = self.same()
        name = Path(json.loads(paths[0].read_bytes())["registryPath"]).name
        self.terminal_fault(name + ".pending", name + ".commit", lambda: self.apply_same(paths))
        self.assert_guard_refused()

    def test_checkpoint_terminal_eio(self):
        state = self.apply_same(self.same())
        changed = json.loads(state.read_bytes())
        changed["cursor"] = cursor(BOOT, 3, 3_000_000)
        self.terminal_fault("checkpoint.pending", "checkpoint.commit",
                            lambda: self.r["save_guard_state"](state, self.r["encode"](changed)))
        self.assert_guard_refused()

    def test_first_checkpoint_on_legacy_session_terminal_eio(self):
        self.legacy_session()
        state = self.top / "legacy-session/state.json"
        changed = json.loads(state.read_bytes())
        changed["cursor"] = cursor(BOOT, 3, 3_000_000)
        self.terminal_fault("checkpoint.pending", "checkpoint.commit",
                            lambda: self.r["save_guard_state"](state, self.r["encode"](changed)))
        self.assert_guard_refused()

    def test_crash_at_recovery_commit_boundary(self):
        paths = self.same()
        destination = Path(json.loads(paths[0].read_bytes())["registryPath"]).name + ".commit"
        real_rename = self.globals["rename_exclusive"]
        pid = os.fork()
        if pid == 0:
            try:
                def crash(parent, previous, next_name):
                    if next_name == destination:
                        os.kill(os.getpid(), signal.SIGKILL)
                    real_rename(parent, previous, next_name)

                with mock.patch.dict(self.globals, {"rename_exclusive": crash}):
                    self.apply_same(paths)
            finally:
                os._exit(99)
        _, status = os.waitpid(pid, 0)
        self.assertEqual(os.waitstatus_to_exitcode(status), -signal.SIGKILL)
        self.assert_guard_refused()

    def test_missing_commit_after_successful_publication_stays_stopped(self):
        paths = self.same()
        self.apply_same(paths)
        marker = Path(json.loads(paths[0].read_bytes())["registryPath"])
        commit = Path(str(marker) + ".commit")
        # Model the possible loss of the final rename on power loss. Losing
        # it cannot expose the durable payload as a completed operation.
        commit.rename(commit.with_suffix(".unobserved"))
        self.assert_guard_refused()

    def test_unexpected_monitor_failure_preserves_stop_under_lock(self):
        state = {"boot": BOOT, "cursor": cursor(BOOT, 1), "stopped": None}
        self.source.write_bytes(self.r["encode"](state))
        real_save = self.r["save_guard_state"]
        real_health = GUARD["Health"]
        guarded_stop = []

        def save(path, data):
            if json.loads(data)["stopped"]:
                with self.assertRaises(BlockingIOError):
                    with self.r["source_lock"](path):
                        self.fail("STOP write ran without its Guard lock")
                guarded_stop.append(True)
            real_save(path, data)

        original_signals = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM)}
        try:
            with mock.patch.dict(self.r, {"save_guard_state": save}), \
                 mock.patch.object(runpy, "run_path", return_value=self.r), \
                 mock.patch.dict(GUARD["main"].__globals__, {
                     "Health": lambda p, **kw: real_health(p, reader=lambda c: ([], c), **kw),
                     "watch_command": mock.Mock(side_effect=RuntimeError("synthetic monitor failure")),
                 }), mock.patch.object(sys, "argv", ["guard", "--state", str(self.source), "--", "/usr/bin/true"]):
                self.assertEqual(GUARD["main"](), 2)
        finally:
            for sig, handler in original_signals.items():
                signal.signal(sig, handler)
        self.assertEqual(guarded_stop, [True])
        self.assertEqual(json.loads(self.source.read_bytes())["stopped"], "synthetic monitor failure")

    def make_upgrade(self, start):
        out = self.store / "upgrades" / "fixture-target"
        _, sha = self.r["prepare_code_upgrade"](start, out)
        now = int(time.time())
        approval = self.top / "upgrade-approval.json"
        approval.write_bytes(self.r["encode"]({
            "schema": self.r["SCHEMA"], "action": "approve-code-upgrade", "upgradeSha256": sha,
            "operator": "isolated fixture", "statement": self.r["CODE_UPGRADE_STATEMENT"],
            "approvedAt": now, "expiresAt": now + 120,
        }))
        return out, approval

    def make_prior_code(self):
        start = self.top / "prior"
        start.mkdir(mode=0o700)
        for name in self.r["CODE_FILES"]:
            (start / name).write_bytes((HERE / name).read_bytes() + b"\n# isolated earlier version\n")
        return start

    def test_upgrade_terminal_eio(self):
        start = self.make_prior_code()
        self.legacy_session({name: self.sha(start / name) for name in self.r["CODE_FILES"]})
        target, approval = self.make_upgrade(start)
        self.terminal_fault(".activation-intent", ".activation-commit",
                            lambda: self.r["activate_code_upgrade"](target, approval))
        self.assert_guard_refused()

    def test_upgrade_receipt_path(self):
        target, approval = self.make_upgrade(self.make_prior_code())
        result = Path(self.r["activate_code_upgrade"](target, approval))
        self.assertEqual(target / "activation/receipt.json", result)
        self.assertTrue(result.is_file())

    def fail_final_directory_sync(self, name, operation):
        real_rename = self.globals["rename_exclusive"]
        real_replace, real_fsync = os.replace, os.fsync
        used = {}

        def rename(parent, previous, target):
            real_rename(parent, previous, target)
            if target == name:
                used["parent"] = parent

        def replace(previous, target, **options):
            real_replace(previous, target, **options)
            if target == name:
                self.assertEqual(options["src_dir_fd"], options["dst_dir_fd"])
                used["parent"] = options["dst_dir_fd"]

        def fsync(fd):
            if fd == used.get("parent"):
                used["failed"] = True
                raise OSError(errno.EIO, "injected EIO after final rename")
            return real_fsync(fd)

        with mock.patch.dict(self.globals, {"rename_exclusive": rename}), \
             mock.patch.object(os, "replace", side_effect=replace), \
             mock.patch.object(os, "fsync", side_effect=fsync):
            with self.assertRaisesRegex(OSError, "after final rename"):
                operation()
        self.assertTrue(used.get("failed"), used)

    def test_recovery_eio_after_visible_rename_remains_indeterminate_after_resync(self):
        paths = self.same()
        commit = Path(json.loads(paths[0].read_bytes())["registryPath"] + ".commit")
        self.fail_final_directory_sync(commit.name, lambda: self.apply_same(paths))
        self.assertTrue(commit.is_file())
        with self.r["directory_fd"](commit.parent) as fd:
            os.fsync(fd)
        self.assertEqual("INDETERMINATE", self.r["describe_publication"](commit)["status"])
        result = self.assert_guard_refused()
        self.assertIn("INDETERMINATE", result.stderr)
        with self.assertRaisesRegex(RuntimeError, "reserved/consumed"):
            self.apply_same(paths)

    def test_checkpoint_eio_after_visible_rename_refuses_old_observation(self):
        state = self.apply_same(self.same())
        changed = json.loads(state.read_bytes())
        changed["cursor"] = cursor(BOOT, 3, 3_000_000)
        self.fail_final_directory_sync("checkpoint.commit",
                                       lambda: self.r["save_guard_state"](state, self.r["encode"](changed)))
        self.assertIn("INDETERMINATE", self.assert_guard_refused().stderr)

    def test_upgrade_eio_after_visible_rename_is_indeterminate(self):
        start = self.make_prior_code()
        self.legacy_session({name: self.sha(start / name) for name in self.r["CODE_FILES"]})
        target, approval = self.make_upgrade(start)
        self.fail_final_directory_sync(".activation-commit", lambda: self.r["activate_code_upgrade"](target, approval))
        self.assertIn("INDETERMINATE", self.assert_guard_refused().stderr)

    def test_compat_eio_after_visible_token_is_indeterminate(self):
        path, plan_sha, record, approval, backup = self.prepare_compat_fixture()
        self.fail_final_directory_sync(plan_sha + ".commit", lambda: self.r["install_compat"](
            path, record, approval, {"evidence": backup}))
        self.assertIn("INDETERMINATE", self.assert_guard_refused().stderr)

    def test_sigkill_after_durable_rename_before_observation(self):
        paths = self.same()
        commit = Path(json.loads(paths[0].read_bytes())["registryPath"] + ".commit")
        original = self.globals["rename_publication"]
        pid = os.fork()
        if pid == 0:
            try:
                def crash(parent, name, raw, **options):
                    original(parent, name, raw, **options)
                    if name == commit.name:
                        os.kill(os.getpid(), signal.SIGKILL)

                with mock.patch.dict(self.globals, {"rename_publication": crash}):
                    self.apply_same(paths)
            finally:
                os._exit(99)
        _, status = os.waitpid(pid, 0)
        self.assertEqual(os.waitstatus_to_exitcode(status), -signal.SIGKILL)
        self.assertTrue(commit.is_file())
        self.assertIn("INDETERMINATE", self.assert_guard_refused().stderr)

    def test_storage_observation_can_be_verified_without_inferring_cli_exit(self):
        paths = self.same()
        commit = Path(json.loads(paths[0].read_bytes())["registryPath"] + ".commit")
        pid = os.fork()
        if pid == 0:
            try:
                self.apply_same(paths)
                os.kill(os.getpid(), signal.SIGKILL)
            finally:
                os._exit(99)
        _, status = os.waitpid(pid, 0)
        self.assertEqual(os.waitstatus_to_exitcode(status), -signal.SIGKILL)
        observation = json.loads(commit.with_name(commit.name + ".observed").read_bytes())
        self.assertEqual(observation["kind"], "rename-and-directory-fsync-returned")
        self.assertNotIn("processExit", observation)
        self.assertEqual("COMMITTED", self.r["describe_publication"](commit)["status"])

    def test_guard_refuses_intent_changed_during_readback(self):
        state = self.apply_same(self.same())
        intent = state.with_name("checkpoint.intent")
        token = state.with_name("checkpoint.commit")
        fsync = os.fsync

        def change_intent(fd):
            fsync(fd)
            newer = self.r["new_checkpoint_intent"](self.sha(state), state.read_bytes())
            intent.chmod(0o600)
            intent.write_bytes(newer)
            intent.chmod(0o400)

        with mock.patch.object(os, "fsync", side_effect=change_intent):
            self.assertEqual("INDETERMINATE", self.r["describe_publication"](token)["status"])
        self.assert_guard_refused()

    def test_separate_operator_result_is_bound_and_does_not_replay(self):
        paths = self.same()
        plan = json.loads(paths[0].read_bytes())
        commit = Path(plan["registryPath"] + ".commit")
        self.fail_final_directory_sync(commit.name, lambda: self.apply_same(paths))
        proof = self.r["describe_publication"](commit)
        self.assertEqual("INDETERMINATE", proof.pop("status"))
        self.assert_guard_refused()
        source_files = (self.source, Path(plan["registryPath"]), commit,
                        *(Path(plan["successorDirectory"]) / n for n in ("approval.json", "receipt.json", "state.json")))
        before = {path: path.read_bytes() for path in source_files}
        evidence = self.top / "operator-evidence.json"
        evidence.write_bytes(self.r["encode"]({**proof, "method": "independent-persisted-readback",
            "assessment": "Synthetic fixture standing in for independently verified persisted readback."}))
        result = self.top / "operator-result.json"
        record = {"schema": self.r["SCHEMA"], "action": "resolve-indeterminate-publication",
                  **proof, "operator": "isolated fixture", "statement": self.r["OPERATOR_RESULT_STATEMENT"],
                  "evidenceSha256": self.sha(evidence)}
        result.write_bytes(self.r["encode"]({**record, "operationId": "0" * 64}))
        with self.assertRaisesRegex(RuntimeError, "binding mismatch"):
            self.r["record_operator_result"](commit, result, evidence)
        result.write_bytes(self.r["encode"](record))
        path = self.r["record_operator_result"](commit, result, evidence)
        self.assertTrue(path.is_file())
        self.assertEqual("COMMITTED", self.r["describe_publication"](commit)["status"])
        self.assertEqual(before, {p: p.read_bytes() for p in before})
        with self.assertRaisesRegex(RuntimeError, "indeterminate"):
            self.r["record_operator_result"](commit, result, evidence)
        accepted, started = self.run_guard()
        self.assertEqual(accepted.returncode, 0, accepted.stdout + accepted.stderr)
        self.assertTrue(started.exists())


if __name__ == "__main__":
    unittest.main()
