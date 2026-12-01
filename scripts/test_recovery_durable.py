import errno
import hashlib
import json
import os
from pathlib import Path
import runpy
import signal
import tempfile
import time
import unittest
from unittest import mock


HERE = Path(__file__).resolve().parent
GUARD = runpy.run_path(str(HERE / "system-health-guard.py"))
BOOT = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
OLD = "12345678-1234-1234-1234-123456789abc"
STREAM = "a" * 32


def cursor(boot, number, real=1_000_000):
    return f"s={STREAM};i={number:x};b={boot.replace('-', '')};m=1;t={real:x};x=0"


def entry(boot, number, monotonic, realtime):
    return {"__CURSOR": cursor(boot, number, realtime), "_BOOT_ID": boot.replace("-", ""),
            "__MONOTONIC_TIMESTAMP": str(monotonic), "__REALTIME_TIMESTAMP": str(realtime),
            "_TRANSPORT": "kernel", "MESSAGE": "fixture boot record", "PRIORITY": "6"}


class History:
    def __init__(self, entries):
        self.entries = entries

    def boots(self):
        return [{"boot_id": self.entries[0]["_BOOT_ID"], "first_entry": 2_000_000,
                 "last_entry": int(self.entries[-1]["__REALTIME_TIMESTAMP"])}]

    def lines(self, boot, anchor=None):
        assert boot == self.entries[0]["_BOOT_ID"] and anchor is None
        yield from map(json.dumps, self.entries)
        yield "-- cursor: " + self.entries[-1]["__CURSOR"]


class DurableTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.top = Path(temp.name)
        home = self.top / "home"
        home.mkdir(mode=0o700)
        home_patch = mock.patch.dict(os.environ, {"HOME": str(home)})
        home_patch.start()
        self.addCleanup(home_patch.stop)
        self.r = runpy.run_path(str(HERE / "health_recovery.py"))
        self.globals = self.r["initialize_store"].__globals__
        self.store = home / ".local/state/dalinira/health-recovery"
        self.globals["STORE_ROOT"] = self.store
        self.store.parent.mkdir(mode=0o700, parents=True)
        # The isolated runner uses tmpfs. Test fsync and rename on this real
        # filesystem while separately testing that production refuses tmpfs.
        self.globals["PERSISTENT_FILESYSTEMS"] = {"tmpfs", "btrfs", "ext4", "overlay"}
        self.r["initialize_store"]()
        self.source = self.top / "root.json"
        self.resolution = self.top / "resolution.json"
        self.asset = self.top / "clinical.log"
        self.asset.write_bytes(b"reviewed fixture")
        self.source.write_bytes(self.r["encode"]({"boot": BOOT, "cursor": cursor(BOOT, 1), "stopped": "fixture STOP"}))
        self.write_resolution(self.asset)

    def write_resolution(self, asset):
        self.resolution.write_bytes(self.r["encode"]({"status": "PASS", "conclusion": "resolved",
            "explanation": "Reviewed synthetic STOP", "sourceStateSha256": self.sha(self.source),
            "stopSha256": hashlib.sha256(b"fixture STOP").hexdigest(),
            "files": [{"path": str(asset), "sha256": self.sha(asset)}]}))

    def sha(self, path):
        return hashlib.sha256(Path(path).read_bytes()).hexdigest()

    def reader(self, anchor):
        self.assertEqual(anchor, cursor(BOOT, 1))
        return [entry(BOOT, 2, 2, 2_000_000)], cursor(BOOT, 2, 2_000_000)

    def approve(self, path, cross=False):
        file = self.top / "approval.json"
        file.write_bytes(self.r["encode"]({"schema": self.r["SCHEMA"], "action": "approve-recovery",
            "planSha256": self.sha(path), "operator": "synthetic test", "approvedAt": 101,
            "expiresAt": 200, "statement": self.r["CROSS_APPROVAL_STATEMENT" if cross else "APPROVAL_STATEMENT"]}))
        return file

    def same(self):
        path, _ = self.r["prepare_durable"](self.source, self.resolution, reader=self.reader, boot=BOOT, now=100)
        return path, self.approve(path)

    def apply_same(self, paths):
        return Path(self.r["apply"](*paths, reader=self.reader, boot=BOOT, now=102))

    def validated(self, state):
        self.r["validate_successor"](state, self.r["document"](state.read_bytes()))

    def test_same_boot_self_contained_then_single_use(self):
        paths = self.same()
        self.resolution.unlink()
        self.asset.unlink()
        state = self.apply_same(paths)
        self.validated(state)
        plan = json.loads(paths[0].read_bytes())
        self.assertNotIn("evidencePath", plan)
        with self.assertRaisesRegex(RuntimeError, "reserved/consumed"):
            self.apply_same(paths)
        staged = self.store / "packages" / plan["id"]
        staged.rename(staged.with_suffix(".offline"))
        self.validated(state)

    def test_guard_advances_durable_checkpoint_after_live_scan(self):
        state = self.apply_same(self.same())
        start = cursor(BOOT, 2, 2_000_000)
        end = cursor(BOOT, 3, 3_000_000)

        def reader(anchor):
            self.assertEqual(anchor, start)
            return [entry(BOOT, 3, 3, 3_000_000)], end

        with mock.patch.object(runpy, "run_path", return_value=self.r):
            health = GUARD["Health"](state, reader=reader, require_existing=True, require_recovery=True)
            health.check()
        self.assertEqual(end, json.loads(state.read_bytes())["cursor"])
        self.validated(state)

    def test_cross_boot_self_contained_and_preserves_history_gap(self):
        self.source.write_bytes(self.r["encode"]({"boot": OLD, "cursor": cursor(OLD, 1), "stopped": "fixture STOP"}))
        history = History([entry(BOOT, 2, 0, 2_000_000), entry(BOOT, 3, 1, 2_000_001)])
        snapshot = Path(self.r["snapshot_files"]([self.asset], self.top / "snapshot"))
        asset = snapshot.parent / "000-clinical.log"
        self.write_resolution(asset)
        review = self.top / "review.json"
        review.write_bytes(self.r["encode"]({"schema": self.r["SCHEMA"], "kind": self.r["REVIEW_KIND"],
            "sourceStateSha256": self.sha(self.source), "records": [],
            "files": [{"path": str(asset), "sha256": self.sha(asset)}]}))
        path, _ = self.r["prepare_durable"](self.source, self.resolution, review, snapshot, history=history,
                                           boot=BOOT, now=100)
        self.assertTrue(json.loads(path.read_bytes())["unverifiableHistory"])
        for obsolete in (asset, snapshot, review, self.resolution, self.asset):
            obsolete.unlink()
        state = Path(self.r["apply"](path, self.approve(path, True), history=history, boot=BOOT, now=102))
        self.validated(state)

    def test_concurrent_apply_under_source_lock(self):
        paths = self.same()
        with self.r["source_lock"](self.source):
            with self.assertRaises(BlockingIOError):
                self.apply_same(paths)
        self.validated(self.apply_same(paths))

    def test_fsync_failure_and_staged_intent_are_fail_closed(self):
        paths = self.same()
        source_raw = self.source.read_bytes()
        with mock.patch.object(os, "fsync", side_effect=OSError(errno.EIO, "fixture fsync")):
            with self.assertRaises(OSError):
                self.apply_same(paths)
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            GUARD["resolve_recovered"](self.source)
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            self.apply_same(paths)
        self.assertEqual(source_raw, self.source.read_bytes())

    def test_publish_interrupted_after_intent(self):
        paths = self.same()
        with mock.patch.dict(self.globals, {"publish_directory": mock.Mock(side_effect=OSError("fixture"))}):
            with self.assertRaises(OSError):
                self.apply_same(paths)
        self.assertFalse(any((self.store / "sessions").iterdir()))
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            GUARD["resolve_recovered"](self.source)

    def test_crash_leaves_durable_fence_against_replay(self):
        paths = self.same()
        pid = os.fork()
        if pid == 0:
            try:
                with mock.patch.dict(self.globals, {"publish_directory":
                        lambda *args, **kwargs: os.kill(os.getpid(), signal.SIGKILL)}):
                    self.apply_same(paths)
            finally:
                os._exit(99)
        _, status = os.waitpid(pid, 0)
        self.assertEqual(os.waitstatus_to_exitcode(status), -signal.SIGKILL)
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            GUARD["resolve_recovered"](self.source)
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            self.apply_same(paths)

    def test_published_reservation_remains_blocked_without_commit(self):
        paths = self.same()
        plan = json.loads(paths[0].read_bytes())
        real_commit = self.r["commit_path"]
        def commit(path, *args, **kwargs):
            if str(path) == plan["registryPath"] + ".commit":
                raise OSError("fixture")
            return real_commit(path, *args, **kwargs)
        with mock.patch.dict(self.globals, {"commit_path": commit}):
            with self.assertRaises(OSError):
                self.apply_same(paths)
        self.assertTrue(Path(plan["registryPath"]).exists())
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            GUARD["resolve_recovered"](self.source)
        with self.assertRaisesRegex(RuntimeError, "incomplete"):
            self.validated(Path(plan["successorDirectory"]) / "state.json")

    def test_guard_rejects_rolled_back_state_even_with_valid_cursor(self):
        state = self.apply_same(self.same())
        old = state.read_bytes()
        advanced = json.loads(old)
        advanced["cursor"] = cursor(BOOT, 3, 3_000_000)
        self.r["save_guard_state"](state, self.r["encode"](advanced))
        self.validated(state)
        state.write_bytes(old)
        with self.assertRaisesRegex(RuntimeError, "rollback"):
            self.validated(state)

    def test_guard_checkpoint_fsync_failure_blocks_unchanged_state(self):
        state = self.apply_same(self.same())
        previous = state.read_bytes()
        fsync = os.fsync
        seen = False
        def sync(fd):
            nonlocal seen
            if seen:
                raise OSError(errno.EIO, "fixture fsync")
            seen = True  # allow the read-side verification of the previous checkpoint
            return fsync(fd)
        with mock.patch.object(os, "fsync", side_effect=sync):
            with self.assertRaises(OSError):
                self.r["save_guard_state"](state, previous)
        self.assertEqual(state.read_bytes(), previous)
        with self.assertRaisesRegex(RuntimeError, "incomplete guard checkpoint"):
            self.validated(state)

    def compat(self):
        plan = self.r["prepare"](self.source, self.resolution, self.top / "future", reader=self.reader,
                                  boot=BOOT, now=100)
        path = self.top / "legacy.json"
        path.write_bytes(self.r["encode"](plan))
        record = self.top / "compat.json"
        checksum = self.r["prepare_compat"](path, ["evidence"], record)
        approval = self.top / "compat-approval.json"
        now = int(time.time())
        approval.write_bytes(self.r["encode"]({"schema": self.r["SCHEMA"], "action": "approve-legacy-evidence",
            "compatSha256": checksum, "operator": "synthetic test", "statement": self.r["COMPAT_STATEMENT"],
            "approvedAt": now, "expiresAt": now + 120}))
        self.r["install_compat"](path, record, approval, {"evidence": self.resolution})
        return plan, self.sha(path)

    def test_legacy_only_falls_back_when_original_missing(self):
        plan, plan_sha = self.compat()
        original = self.resolution.read_bytes()
        self.resolution.write_bytes(b"changed")
        with self.assertRaisesRegex(RuntimeError, "hash mismatch"):
            self.r["legacy_evidence"](plan, plan_sha, "evidence")
        self.resolution.unlink()
        self.assertEqual(original, self.r["legacy_evidence"](plan, plan_sha, "evidence"))
        with self.assertRaises(FileNotFoundError):
            self.r["legacy_evidence"](plan, "0" * 64, "evidence")

    def test_legacy_rejects_altered_mapping_and_backup(self):
        plan, plan_sha = self.compat()
        self.resolution.unlink()
        target = self.store / "compat" / plan_sha / "record.json"
        target.chmod(0o600)
        target.write_bytes(target.read_bytes() + b"\n")
        target.chmod(0o400)
        with self.assertRaisesRegex(RuntimeError, "receipt changed"):
            self.r["legacy_evidence"](plan, plan_sha, "evidence")

    def test_package_detects_corruption_symlink_hardlink_and_wrong_mode(self):
        path, approval = self.same()
        plan = json.loads(path.read_bytes())
        package = self.store / "packages" / plan["id"]
        target = package / "asset-000"
        add = target.with_name("alias")
        os.link(target, add)
        with self.assertRaisesRegex(RuntimeError, "hard-linked"):
            self.apply_same((path, approval))
        add.unlink()
        target.chmod(0o666)
        with self.assertRaisesRegex(RuntimeError, "group/world"):
            self.apply_same((path, approval))
        target.write_bytes(b"corrupt")
        target.chmod(0o400)
        with self.assertRaisesRegex(RuntimeError, "(hash|size)"):
            self.apply_same((path, approval))
        target.unlink()
        target.symlink_to(self.asset)
        with self.assertRaises(OSError):
            self.apply_same((path, approval))

    def test_path_escape_wrong_owner_and_pinned_descriptors(self):
        with self.assertRaisesRegex(RuntimeError, "unsafe"):
            self.r["read_bytes"](self.top / ".." / "untrusted")
        with mock.patch.object(os, "getuid", return_value=os.getuid() + 1):
            with self.assertRaisesRegex(RuntimeError, "operator-owned"):
                self.r["read_bytes"](self.asset)
        parent = self.top / "input"
        parent.mkdir(mode=0o700)
        (parent / "value").write_text("original")
        with self.r["directory_fd"](parent) as fd:
            parent.rename(self.top / "moved")
            parent.mkdir(mode=0o700)
            (parent / "value").write_text("replacement")
            self.assertEqual(self.r["read_member"](fd, "value"), b"original")

    def test_journal_archive_and_offline_restore(self):
        state = self.apply_same(self.same())
        history = History([entry(BOOT, 4, 0, 4_000_000), entry(BOOT, 6, 1, 4_000_001)])
        archive, checksum = self.r["archive_journal"](BOOT.replace("-", ""), history=history)
        self.assertEqual(1, self.r["verify_journal_archive"](archive, checksum)["sequenceGaps"])
        backup, restored = self.top / "backup", self.top / "restore"
        backup_sha = self.r["backup_chain"](state, backup)
        self.r["stage_backup"](backup, backup_sha, restored)
        self.assertEqual((backup / "INDEX.json").read_bytes(), (restored / "INDEX.json").read_bytes())
        self.assertEqual(state.read_bytes(),
                         (restored / "original-paths" / state.relative_to("/")).read_bytes())
        with self.assertRaisesRegex(RuntimeError, "index hash mismatch"):
            self.r["stage_backup"](backup, "0" * 64, self.top / "bad")
        self.validated(state)

    def test_production_refuses_volatile_store(self):
        self.globals["PERSISTENT_FILESYSTEMS"] = self.r["PERSISTENT_FILESYSTEMS"]
        with mock.patch.dict(self.globals, {"filesystem_for_fd": lambda fd: ("tmpfs", ["rw"])}):
            with self.assertRaisesRegex(RuntimeError, "persistent filesystem"):
                with self.r["store_directory"]():
                    self.fail("volatile store unexpectedly opened")

    def test_historical_package_checks_persistent_store_parent_permissions(self):
        state = self.apply_same(self.same())
        self.store.parent.chmod(0o770)
        try:
            with self.assertRaisesRegex(RuntimeError, "artifact parent"):
                self.validated(state)
        finally:
            self.store.parent.chmod(0o700)


if __name__ == "__main__":
    unittest.main()
