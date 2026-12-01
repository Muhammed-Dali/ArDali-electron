#!/usr/bin/env python3
"""Sealed epoch checkpoints: a healthy chain is sealed, the next epoch gets a full link
budget, and every attempt to drop, change or fork sealed history fails closed.
Real durable recoveries in a temporary store only (no live state is touched)."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import stat
import tempfile
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent
GUARD = runpy.run_path(str(HERE / "system-health-guard.py"))
BOOT = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
STREAM = "a" * 32
LIMIT = GUARD["RECOVERY_CHAIN_LINKS_MAX"]


def cursor(number, real=None):
    real = 1_000_000 + number if real is None else real
    return f"s={STREAM};i={number:x};b={BOOT.replace('-', '')};m=1;t={real:x};x=0"


def entry(number):
    return {"__CURSOR": cursor(number), "_BOOT_ID": BOOT.replace("-", ""), "__MONOTONIC_TIMESTAMP": str(number),
            "__REALTIME_TIMESTAMP": str(1_000_000 + number), "_TRANSPORT": "kernel",
            "MESSAGE": "fixture record", "PRIORITY": "6"}


class EpochTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.top = Path(temp.name)
        home = self.top / "home"
        home.mkdir(mode=0o700)
        patch = mock.patch.dict(os.environ, {"HOME": str(home)})
        patch.start()
        self.addCleanup(patch.stop)
        self.r = runpy.run_path(str(HERE / "health_recovery.py"))
        self.g = self.r["initialize_store"].__globals__
        self.store = home / ".local/state/dalinira/health-recovery"
        self.g["STORE_ROOT"] = self.store
        self.store.parent.mkdir(mode=0o700, parents=True)
        self.g["PERSISTENT_FILESYSTEMS"] = {"tmpfs", "btrfs", "ext4", "overlay"}
        self.r["initialize_store"]()
        self.work = self.top / "work"
        self.work.mkdir(mode=0o700)
        self.root = self.work / "system-health-guard.json"
        self.root.write_bytes(self.r["encode"]({"boot": BOOT, "cursor": cursor(1), "stopped": "root STOP"}))
        self.seq = 1
        self.clock = 1000
        # Isolation: the real journal must never be read. Any code path that falls back to
        # the guard's journalctl reader fails the test loudly instead.
        load_guard = self.g["guard_module"]
        self.g["guard_module"] = lambda: {**load_guard(), "journal": self.forbidden_journal}
        # Deterministic epoch-gate journal: records after the head's cursor (default none).
        self.pending = []
        self.gate_calls = []

    # -- isolated journal fixtures -------------------------------------------
    def forbidden_journal(self, *args, **kwargs):
        raise AssertionError("test reached the real journal reader")

    def gate_reader(self, anchor):
        """Returns `self.pending` (built relative to the anchor) as the interval after it."""
        self.gate_calls.append(anchor)
        entries = [e(anchor) if callable(e) else e for e in self.pending]
        return entries, (entries[-1].get("__CURSOR") if entries else anchor)

    @staticmethod
    def seq_of(anchor):
        return int(anchor.split(";i=")[1].split(";")[0], 16)

    def gate(self):
        return {"reader": self.gate_reader, "classify": GUARD["problem"]}

    # -- helpers ------------------------------------------------------------
    def sha(self, path):
        return hashlib.sha256(Path(path).read_bytes()).hexdigest()

    def tick(self, step=2):
        self.clock += step
        return self.clock

    def recover(self, source):
        """One real durable same-boot recovery of the latched `source`."""
        source = Path(source)
        stop = json.loads(source.read_bytes())["stopped"]
        asset = self.work / ("asset-%d.log" % self.seq)
        asset.write_bytes(b"evidence %d" % self.seq)
        resolution = self.work / ("resolution-%d.json" % self.seq)
        resolution.write_bytes(self.r["encode"]({
            "status": "PASS", "conclusion": "resolved", "explanation": "synthetic STOP %d" % self.seq,
            "sourceStateSha256": self.sha(source), "stopSha256": hashlib.sha256(stop.encode()).hexdigest(),
            "files": [{"path": str(asset), "sha256": self.sha(asset)}]}))
        start = json.loads(source.read_bytes())["cursor"]
        self.seq += 1
        end_seq = self.seq

        def reader(anchor):
            self.assertEqual(anchor, start)
            return [entry(end_seq)], cursor(end_seq)

        prepared = self.tick()
        plan, _ = self.r["prepare_durable"](source, resolution, reader=reader, boot=BOOT, now=prepared)
        approval = self.work / ("approval-%d.json" % self.seq)
        approval.write_bytes(self.r["encode"]({
            "schema": self.r["SCHEMA"], "action": "approve-recovery", "planSha256": self.sha(plan),
            "operator": "synthetic test", "approvedAt": self.tick(1), "expiresAt": self.clock + 600,
            "statement": self.r["APPROVAL_STATEMENT"]}))
        return Path(self.r["apply"](plan, approval, reader=reader, boot=BOOT, now=self.tick(1)))

    def latch(self, state_path, reason="latched"):
        state = json.loads(Path(state_path).read_bytes())
        state["stopped"] = reason
        self.r["save_guard_state"](state_path, self.r["encode"](state))

    def chain(self, links, source=None):
        state = self.recover(source or self.root)
        for _ in range(links - 1):
            self.latch(state, "latched %d" % self.seq)
            state = self.recover(state)
        return state

    def seal(self, head, approve=True, **approval):
        backup = self.work / ("backup-%d" % self.tick(1))
        backup_sha = self.r["backup_chain"](head, backup)
        proposal, sha = self.r["prepare_epoch"](head, self.root, backup, backup_sha, now=self.tick(), **self.gate())
        if not approve:
            return proposal, sha
        file = self.write_epoch_approval(sha, **approval)
        return self.apply(proposal, file), proposal

    def apply(self, proposal, approval):
        return self.r["apply_epoch"](proposal, approval, now=self.tick(1), **self.gate())

    def write_epoch_approval(self, sha, **override):
        file = self.work / ("epoch-approval-%d.json" % self.tick(0))
        doc = {"schema": self.r["SCHEMA"], "action": "approve-epoch-checkpoint", "checkpointSha256": sha,
               "operator": "synthetic test", "statement": self.r["EPOCH_STATEMENT"],
               "approvedAt": self.tick(1), "expiresAt": self.clock + 600}
        doc.update(override)
        file.write_bytes(self.r["encode"](doc))
        return file

    def resolve(self):
        with mock.patch.object(runpy, "run_path", return_value=self.r):
            return GUARD["resolve_recovered"](self.root)

    def validate(self, state):
        self.r["validate_successor"](state, self.r["document"](Path(state).read_bytes()))

    def writable(self, path):
        os.chmod(path, stat.S_IMODE(os.lstat(path).st_mode) | 0o200)
        os.chmod(Path(path).parent, stat.S_IMODE(os.lstat(Path(path).parent).st_mode) | 0o200)

    # -- behaviour ----------------------------------------------------------
    def test_guard_resumes_at_sealed_head(self):
        head = self.chain(3)
        self.seal(head)
        active, followed = self.resolve()
        self.assertTrue(followed)
        self.assertEqual(Path(active), head)
        self.validate(head)

    def test_without_checkpoint_32nd_link_is_refused(self):
        head = self.chain(LIMIT)
        self.latch(head, "would be link %d" % (LIMIT + 1))
        with self.assertRaisesRegex(RuntimeError, "exceed the health guard's limit"):
            self.recover(head)  # unchanged behaviour when no epoch is sealed

    def test_31_links_sealed_then_32nd_link_validates(self):
        head = self.chain(LIMIT)
        self.seal(head)
        self.latch(head, "after sealing")
        new = self.recover(head)
        self.assertEqual(self.r["chain_links"](json.loads(new.read_bytes())), 2)
        self.validate(new)
        active, followed = self.resolve()
        self.assertEqual(Path(active), new)
        self.assertTrue(followed)

    def test_guard_health_check_on_sealed_head(self):
        head = self.chain(2)
        self.seal(head)
        start = json.loads(head.read_bytes())["cursor"]
        nxt = self.seq + 1

        def reader(anchor):
            self.assertEqual(anchor, start)
            return [entry(nxt)], cursor(nxt)

        with mock.patch.object(runpy, "run_path", return_value=self.r):
            health = GUARD["Health"](head, reader=reader, require_existing=True, require_recovery=True)
            health.check()
        self.assertEqual(json.loads(head.read_bytes())["cursor"], cursor(nxt))

    def test_second_epoch_chains_to_first(self):
        head = self.chain(2)
        self.seal(head)
        self.latch(head, "epoch 2 link")
        head2 = self.chain(2, source=head)
        marker, _ = self.seal(head2)
        self.assertIn(".epoch-2-", marker)
        self.assertEqual(Path(self.resolve()[0]), head2)
        index = self.r["_compute_sealed_index"]()
        epochs = index["roots"][str(self.root)]
        self.assertEqual(epochs[1]["record"]["previous"], epochs[0]["sha"])

    # -- fail closed ----------------------------------------------------------
    def sealed_file(self, head, name="approval.json"):
        first = json.loads((Path(json.loads(head.read_bytes())["recovery"]["directory"]) / "plan.json").read_bytes())
        return Path(first["sourcePath"]).parent / name

    def test_changed_sealed_byte_fails_closed(self):
        head = self.chain(3)
        self.seal(head)
        target = self.sealed_file(head)
        self.writable(target)
        target.write_bytes(target.read_bytes() + b" ")
        with self.assertRaisesRegex(RuntimeError, "sealed recovery history changed"):
            self.resolve()
        with self.assertRaisesRegex(RuntimeError, "sealed recovery history changed"):
            self.validate(head)

    def test_deleted_old_stop_fails_closed(self):
        head = self.chain(3)
        self.seal(head)
        target = self.sealed_file(head, "state.json")
        self.writable(target)
        target.unlink()
        with self.assertRaisesRegex(RuntimeError, "sealed recovery history changed or missing"):
            self.resolve()

    def test_extra_file_in_sealed_directory_fails_closed(self):
        head = self.chain(3)
        self.seal(head)
        target = self.sealed_file(head, "planted.json")
        self.writable(target.parent / "plan.json")
        target.write_bytes(b"{}")
        with self.assertRaisesRegex(RuntimeError, "gained or lost files"):
            self.resolve()

    def test_changed_root_fails_closed(self):
        head = self.chain(2)
        self.seal(head)
        self.root.write_bytes(self.root.read_bytes() + b" ")
        with self.assertRaisesRegex(RuntimeError, "sealed recovery history changed|root STOP changed"):
            self.resolve()

    def test_unexpected_marker_beside_root_fails_closed(self):
        head = self.chain(2)
        self.seal(head)
        forged = self.root.with_name(self.root.name + ".epoch-2-" + self.sha(self.root) + ".json")
        forged.write_bytes(b"{}")
        with self.assertRaisesRegex(RuntimeError, "unexpected epoch marker"):
            self.resolve()

    def test_marker_without_store_record_fails_closed(self):
        head = self.chain(2)
        self.seal(head)
        epochs = self.store / "epochs"
        for child in epochs.iterdir():
            for f in child.iterdir():
                os.chmod(f, 0o600)
                f.unlink()
            os.chmod(child, 0o700)
            child.rmdir()
        with self.assertRaisesRegex(RuntimeError, "unexpected epoch marker"):
            self.resolve()

    def test_incomplete_publication_blocks(self):
        head = self.chain(2)
        marker, _ = self.seal(head)
        commit = Path(marker + ".commit")
        os.chmod(commit, 0o600)
        commit.unlink()
        with self.assertRaises(self.r["PublicationError"]) as caught:
            self.resolve()
        self.assertEqual(caught.exception.publication_status, self.r["INCOMPLETE"])

    def test_stopped_head_cannot_be_sealed(self):
        head = self.chain(2)
        self.latch(head)
        backup = self.work / "backup-stopped"
        with self.assertRaisesRegex(RuntimeError, "healthy recovered head|latched|exceed|not stopped"):
            self.r["prepare_epoch"](head, self.root, backup, "0" * 64, now=self.tick())

    def test_cursor_rollback_refused_at_apply(self):
        head = self.chain(2)
        self.latch(head, "x")  # make a later epoch: seal must start from a healthy head
        head = self.recover(head)
        proposal, sha = self.seal(head, approve=False)
        state = json.loads(head.read_bytes())
        state["cursor"] = cursor(1)
        self.r["save_guard_state"](head, self.r["encode"](state))
        with self.assertRaisesRegex(RuntimeError, "rolled back|changed outside|predates"):
            self.apply(proposal, self.write_epoch_approval(sha))

    def test_approval_must_match_and_be_current(self):
        head = self.chain(2)
        proposal, sha = self.seal(head, approve=False)
        for override, message in (({"checkpointSha256": "0" * 64}, "different epoch"),
                                  ({"statement": "yes"}, "explicit epoch statement"),
                                  ({"action": "approve-recovery"}, "explicit operator epoch"),
                                  ({"expiresAt": 1}, "expired")):
            with self.assertRaisesRegex(RuntimeError, message):
                self.apply(proposal, self.write_epoch_approval(sha, **override))
        self.assertIsNone(self.r["epoch_base"](self.root))

    def test_single_use(self):
        head = self.chain(2)
        proposal, sha = self.seal(head, approve=False)
        self.apply(proposal, self.write_epoch_approval(sha))
        with self.assertRaisesRegex(RuntimeError, "not the next epoch|already"):
            self.apply(proposal, self.write_epoch_approval(sha))

    def test_no_epoch_keeps_todays_behaviour(self):
        head = self.chain(2)
        self.assertIsNone(self.r["epoch_base"](self.root))
        self.assertEqual(Path(self.resolve()[0]), head)

    # -- journal health gate ----------------------------------------------------
    def snapshot(self):
        """Every file byte and every path in the temporary store and work tree."""
        out = {}
        for top, dirs, files in os.walk(self.top):
            for name in dirs:
                out[os.path.join(top, name)] = "dir"
            for name in files:
                out[os.path.join(top, name)] = self.sha(os.path.join(top, name))
        return out

    def kernel_warning(self, anchor, step=1):
        record = entry(self.seq_of(anchor) + step)
        record.update(PRIORITY="4", MESSAGE="overlayfs: upper fs does not support file handles")
        return record

    def ok(self, step=1):
        return lambda anchor: entry(self.seq_of(anchor) + step)

    def assert_prepare_refused(self, message, error=RuntimeError):
        head = self.chain(2)
        backup = self.work / "backup-refused"
        backup_sha = self.r["backup_chain"](head, backup)
        before = self.snapshot()
        with self.assertRaisesRegex(error, message):
            self.r["prepare_epoch"](head, self.root, backup, backup_sha, now=self.tick(), **self.gate())
        self.assertEqual(self.snapshot(), before)  # no proposal, no STOP/chain byte changed
        self.assertIsNone(json.loads(head.read_bytes())["stopped"])  # nothing latched
        self.assertIsNone(self.r["epoch_base"](self.root))
        self.validate(head)
        self.assertEqual(Path(self.resolve()[0]), head)
        return head

    def test_clean_journal_seals_and_records_review(self):
        head = self.chain(2)
        anchor = json.loads(head.read_bytes())["cursor"]
        self.pending = [self.ok(1), self.ok(2)]
        marker, proposal = self.seal(head)
        record = json.loads(Path(proposal).read_bytes())
        self.assertEqual(record["journalReviewedEntries"], 2)
        self.assertEqual(record["journalReviewedThrough"], cursor(self.seq_of(anchor) + 2))
        self.assertEqual(self.gate_calls, [anchor, anchor])  # prepare and apply, from the head
        self.assertEqual(self.r["epoch_base"](self.root), str(head))
        self.r["verify_epoch_record"](record)

    def test_empty_interval_seals(self):
        head = self.chain(2)
        marker, proposal = self.seal(head)
        record = json.loads(Path(proposal).read_bytes())
        self.assertEqual(record["journalReviewedEntries"], 0)
        self.assertEqual(record["journalReviewedThrough"], json.loads(head.read_bytes())["cursor"])

    def test_pending_kernel_warning_refuses_prepare(self):
        self.pending = [self.ok(1), lambda anchor: self.kernel_warning(anchor, 2)]
        self.assert_prepare_refused("journal not healthy.*new health problem")

    def test_problem_after_prepare_refuses_apply(self):
        head = self.chain(2)
        proposal, sha = self.seal(head, approve=False)
        approval = self.write_epoch_approval(sha)
        self.pending = [self.ok(1), lambda anchor: self.kernel_warning(anchor, 2)]
        before = self.snapshot()
        with self.assertRaisesRegex(RuntimeError, "journal not healthy.*new health problem"):
            self.apply(proposal, approval)
        after = self.snapshot()
        # The only new path is the guard's own empty source lock (taken before the re-check);
        # no intent, marker, epoch directory, proposal, chain or STOP byte changed.
        lock = str(head) + ".lock"
        self.assertEqual({k: v for k, v in after.items() if k != lock},
                         {k: v for k, v in before.items() if k != lock})
        self.assertEqual(after[lock], hashlib.sha256(b"").hexdigest())
        self.assertIsNone(self.r["epoch_base"](self.root))
        self.assertEqual(Path(self.resolve()[0]), head)
        self.validate(head)

    def test_journal_gap_refused(self):
        self.pending = [self.ok(2)]
        self.assert_prepare_refused("journal not healthy.*gap")

    def test_boot_change_refused(self):
        def other_boot(anchor):
            record = entry(self.seq_of(anchor) + 1)
            record["_BOOT_ID"] = "f" * 32
            return record
        self.pending = [other_boot]
        self.assert_prepare_refused("journal not healthy.*boot missing or changed")

    def test_cursor_from_another_boot_refused(self):
        def foreign(anchor):
            record = entry(self.seq_of(anchor) + 1)
            record["__CURSOR"] = record["__CURSOR"].replace(";b=" + BOOT.replace("-", ""), ";b=" + "e" * 32)
            return record
        self.pending = [foreign]
        self.assert_prepare_refused("journal not healthy.*stream changed")

    def test_missing_cursor_refused(self):
        def missing(anchor):
            record = entry(self.seq_of(anchor) + 1)
            del record["__CURSOR"]
            return record
        self.pending = [missing]
        self.assert_prepare_refused("journal not healthy.*invalid journal cursor")

    def test_invalid_cursor_refused(self):
        def garbage(anchor):
            record = entry(self.seq_of(anchor) + 1)
            record["__CURSOR"] = "not-a-cursor"
            return record
        self.pending = [garbage]
        self.assert_prepare_refused("journal not healthy.*invalid journal cursor")

    def test_repeated_anchor_cursor_refused(self):
        def repeat(anchor):
            record = entry(self.seq_of(anchor))
            return record
        self.pending = [repeat]
        self.assert_prepare_refused("journal not healthy.*invalid journal cursor")

    def test_tail_mismatch_refused(self):
        def reader(anchor):
            return [entry(self.seq_of(anchor) + 1)], cursor(self.seq_of(anchor) + 2)
        self.gate_reader = reader
        self.assert_prepare_refused("journal not healthy.*tail mismatch")

    def test_reader_error_fails_closed(self):
        def broken(anchor):
            raise OSError("journalctl failed")
        self.gate_reader = broken
        self.assert_prepare_refused("journalctl failed", OSError)

    def test_reader_malformed_output_fails_closed(self):
        self.gate_reader = lambda anchor: ("not a list", anchor)
        self.assert_prepare_refused("journal not healthy.*bounded journal interval")

    def test_default_reader_is_the_guard_journal(self):
        # Without an injected reader the gate uses the guard's strict journal reader; in
        # this suite that reader is replaced by one that fails, so the real journal is
        # provably never read by any test.
        head = self.chain(2)
        with self.assertRaisesRegex(AssertionError, "real journal"):
            self.r["epoch_journal_gate"](json.loads(head.read_bytes()))

    def test_record_without_journal_review_is_invalid(self):
        head = self.chain(2)
        proposal, _ = self.seal(head, approve=False)
        record = json.loads(Path(proposal).read_bytes())
        for field, value in (("journalReviewedThrough", ""), ("journalReviewedEntries", -1),
                             ("journalReviewedEntries", True)):
            changed = dict(record, **{field: value})
            with self.assertRaisesRegex(RuntimeError, "invalid epoch journal review"):
                self.r["verify_epoch_record"](changed)
        missing = dict(record)
        del missing["journalReviewedEntries"]
        with self.assertRaises(RuntimeError):
            self.r["verify_epoch_record"](missing)

    def test_31_links_sealed_with_reviewed_journal(self):
        head = self.chain(LIMIT)
        self.pending = [self.ok(1)]
        self.assertEqual(self.r["chain_links"](json.loads(head.read_bytes())), LIMIT)  # full chain
        marker, proposal = self.seal(head)
        self.assertEqual(json.loads(Path(proposal).read_bytes())["journalReviewedEntries"], 1)
        self.assertEqual(self.r["chain_links"](json.loads(head.read_bytes())), 1)  # new epoch budget
        self.assertEqual(Path(self.resolve()[0]), head)

    def test_31_links_refused_seal_keeps_chain(self):
        head = self.chain(LIMIT)
        backup = self.work / "backup-31"
        backup_sha = self.r["backup_chain"](head, backup)
        self.pending = [self.kernel_warning]
        before = self.snapshot()
        with self.assertRaisesRegex(RuntimeError, "journal not healthy"):
            self.r["prepare_epoch"](head, self.root, backup, backup_sha, now=self.tick(), **self.gate())
        self.assertEqual(self.snapshot(), before)
        self.latch(head, "would be link %d" % (LIMIT + 1))
        with self.assertRaisesRegex(RuntimeError, "exceed the health guard's limit"):
            self.recover(head)  # a refused seal grants no extra link budget

    def test_limits_unchanged(self):
        self.assertEqual(self.r["MAX_CHAIN"], 31)
        self.assertEqual(LIMIT, 31)
        self.assertEqual(self.r["MAX_EPOCHS"], 8)


if __name__ == "__main__":
    unittest.main()
