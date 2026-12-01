#!/usr/bin/env python3
"""Recovery fault injection: temporary fixtures only; no real journal/state/GPU."""
import fcntl
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
guard = runpy.run_path(str(Path(__file__).with_name("system-health-guard.py")))
BOOT = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
STREAM = "a" * 32


def cursor(number):
    return "s=" + STREAM + ";i=" + format(number, "x") + ";b=" + BOOT.replace("-", "")


C0, C1, C2 = cursor(0), cursor(1), cursor(2)


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.source = self.root / "original.json"
        self.source.write_bytes(recovery["encode"]({"boot": BOOT, "cursor": C0, "stopped": "fixture SIGSEGV"}))
        self.original = self.source.read_bytes()
        self.log = self.root / "regression.log"
        self.log.write_text("fixture corrected; regression PASS\n")
        self.evidence = self.root / "evidence.json"
        self.write_evidence()
        self.target = self.root / "successor"
        self.plan_path, self.approval_path = self.root / "plan.json", self.root / "approval.json"
        self.entries = [self.entry(C1)]

    def tearDown(self):
        self.temp.cleanup()

    def entry(self, cursor, message="ordinary"):
        return {"__CURSOR": cursor, "MESSAGE": message, "_BOOT_ID": BOOT.replace("-", ""), "_TRANSPORT": "kernel", "PRIORITY": "6"}

    def write_evidence(self, **extra):
        evidence = {"status": "PASS", "conclusion": "resolved", "explanation": "fixture correction reviewed",
                    "sourceStateSha256": recovery["digest"](self.original),
                    "stopSha256": recovery["digest"](b"fixture SIGSEGV"),
                    "files": [{"path": str(self.log), "sha256": recovery["digest"](self.log.read_bytes())}]}
        evidence.update(extra)
        self.evidence.write_bytes(recovery["encode"](evidence))

    def reader(self, cursor):
        self.assertEqual(cursor, C0)
        return self.entries, self.entries[-1]["__CURSOR"] if self.entries else cursor

    def prepare(self, **kw):
        plan = recovery["prepare"](self.source, self.evidence, self.target, reader=self.reader,
                                    classify=guard["problem"], boot=BOOT, now=100, **kw)
        self.plan_path.write_bytes(recovery["encode"](plan))
        return plan

    def approve(self, **extra):
        approval = {"schema": recovery["SCHEMA"], "action": "approve-recovery",
                    "planSha256": recovery["digest"](self.plan_path.read_bytes()),
                    "operator": "unit-test fixture operator (not a real approval)",
                    "statement": recovery["APPROVAL_STATEMENT"], "approvedAt": 101, "expiresAt": 200}
        approval.update(extra)
        self.approval_path.write_bytes(recovery["encode"](approval))

    def apply(self, **kw):
        return Path(recovery["apply"](self.plan_path, self.approval_path, reader=self.reader,
                                      classify=guard["problem"], boot=BOOT, now=102, **kw))

    def assert_refused(self, action, text=None):
        with self.assertRaises((RuntimeError, OSError, ValueError, KeyError, TypeError)) as caught:
            action()
        if text:
            self.assertIn(text, str(caught.exception))
        self.assertFalse((self.target / "state.json").exists())

    def test_prepare_only_never_creates_state_or_changes_stop(self):
        self.prepare()
        self.assertFalse(self.target.exists())
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertFalse(Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original))).exists())

    def test_success_keeps_original_stop_and_binds_audit(self):
        self.prepare(); self.approve()
        state_path = self.apply()
        state = recovery["document"](state_path.read_bytes())
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertEqual((self.target / "original-stop.json").read_bytes(), self.original)
        self.assertEqual(state["cursor"], C1)
        self.assertIsNone(state["stopped"])
        recovery["validate_successor"](state_path, state)

    def test_no_approval(self):
        self.prepare()
        self.assert_refused(self.apply)

    def test_wrong_missing_or_implicit_approval(self):
        self.prepare()
        for extra in ({"planSha256": "0"*64}, {"operator": ""}, {"statement": "yes"},
                      {"action": "prepare"}, {"schema": "old"}):
            with self.subTest(extra=extra):
                self.approve(**extra)
                self.assert_refused(self.apply)

    def test_approval_time_and_expiry(self):
        self.prepare()
        for extra in ({"expiresAt": 102}, {"approvedAt": 103}, {"approvedAt": 99},
                      {"expiresAt": 9999}, {"approvedAt": True}):
            with self.subTest(extra=extra):
                self.approve(**extra); self.assert_refused(self.apply)

    def test_resolution_must_match_exact_stop(self):
        for extra in ({"status": "FAIL"}, {"conclusion": "waived"}, {"files": []},
                      {"sourceStateSha256": "0"*64}, {"stopSha256": "0"*64}, {"explanation": ""}):
            with self.subTest(extra=extra):
                self.write_evidence(**extra)
                self.assert_refused(self.prepare)

    def test_changed_evidence_or_manifest(self):
        self.prepare(); self.approve()
        self.log.write_text("changed after approval")
        self.assert_refused(self.apply, "evidence changed")
        self.log.write_text("fixture corrected; regression PASS\n")
        self.write_evidence(explanation="different review")
        self.assert_refused(self.apply, "manifest changed")

    def test_changed_original_state(self):
        self.prepare(); self.approve()
        self.source.write_text(self.original.decode().replace("fixture SIGSEGV", "another STOP"))
        self.assert_refused(self.apply, "original STOP state changed")

    def test_boot_change_cannot_be_recovered(self):
        raw = recovery["document"](self.original); raw["boot"] = "another-boot"
        self.source.write_bytes(recovery["encode"](raw))
        self.assert_refused(self.prepare, "same-boot")

    def test_boot_change_between_prepare_and_apply(self):
        self.prepare(); self.approve()
        with patch.dict(recovery["apply"].__globals__, {"current_boot": lambda: "new-boot"}):
            # Explicit API boot value models a reboot without altering /proc.
            self.assert_refused(lambda: recovery["apply"](self.plan_path, self.approval_path,
                                reader=self.reader, classify=guard["problem"], boot="new-boot", now=102), "same-boot")

    def test_missing_journal_anchor_or_read_error(self):
        def missing(_):
            raise RuntimeError("saved journal cursor unavailable; refusing to skip gap")
        self.assert_refused(lambda: recovery["prepare"](self.source, self.evidence, self.target,
                            reader=missing, boot=BOOT, now=100), "skip gap")
        self.prepare(); self.approve()
        self.assert_refused(lambda: recovery["apply"](self.plan_path, self.approval_path,
                            reader=missing, boot=BOOT, now=102), "skip gap")

    def test_any_unresolved_event_after_stop_blocks_prepare(self):
        for message in ("i915 [drm] *ERROR* Atomic update failure", "NVRM Xid 31", "GPU HANG",
                        "dalinira: segfault at 20", "amdgpu timeout"):
            with self.subTest(message=message):
                self.entries = [self.entry(C1, message)]
                self.assert_refused(self.prepare, "health problem")

    def test_new_error_after_approval_cannot_be_waived(self):
        self.prepare(); self.approve()
        self.entries.append(self.entry(C2, "i915 [drm] *ERROR* Atomic update failure"))
        self.assert_refused(self.apply, "health problem")

    def test_clean_tail_does_not_skip_interval(self):
        self.prepare(); self.approve(); self.entries.append(self.entry(C2))
        state = recovery["document"](self.apply().read_bytes())
        self.assertEqual(state["cursor"], C2)

    def test_approved_prefix_changed_or_removed(self):
        self.prepare(); self.approve()
        for entries in ([self.entry(C1, "changed ordinary message")], []):
            with self.subTest(entries=entries):
                self.entries = entries
                self.assert_refused(self.apply, "prefix")

    def test_journal_boot_cursor_and_tail_checks(self):
        for bad in (self.entry(C0), self.entry("bad cursor"), {"__CURSOR": C1, "MESSAGE": "x"},
                    {**self.entry(C1), "_BOOT_ID": "wrong"}):
            with self.subTest(entry=bad):
                self.entries = [bad]; self.assert_refused(self.prepare)
        self.entries = [self.entry(C1), self.entry(C1)]
        self.assert_refused(self.prepare)

    def test_plan_and_code_are_bound_to_approval(self):
        self.prepare(); self.approve()
        plan = recovery["document"](self.plan_path.read_bytes())
        plan["successorDirectory"] = str(self.root / "different")
        self.plan_path.write_bytes(recovery["encode"](plan))
        self.assert_refused(self.apply, "different plan")

    def test_changed_code_after_review_refuses_even_with_reapproval(self):
        self.prepare()
        plan = recovery["document"](self.plan_path.read_bytes()); plan["codeHashes"] = {}
        self.plan_path.write_bytes(recovery["encode"](plan)); self.approve()
        self.assert_refused(self.apply, "code/schema")

    def test_existing_target_or_replay_never_overwrites(self):
        self.prepare(); self.approve(); state = self.apply(); frozen = state.read_bytes()
        with self.assertRaisesRegex(RuntimeError, "reserved/consumed"):
            self.apply()
        self.assertEqual(state.read_bytes(), frozen)
        with self.assertRaises(RuntimeError):
            self.prepare()

    def test_symlink_source_and_untrusted_file_mode(self):
        link = self.root / "link"; link.symlink_to(self.source)
        self.assert_refused(lambda: recovery["prepare"](link, self.evidence, self.target,
                            reader=self.reader, boot=BOOT, now=100))
        self.evidence.chmod(0o666)
        self.assert_refused(self.prepare, "operator-owned")

    def test_duplicate_json_and_large_evidence_refused(self):
        self.evidence.write_text('{"status":"PASS","status":"FAIL"}')
        self.assert_refused(self.prepare, "duplicate")
        self.log.write_bytes(b"x" * (recovery["MAX_FILE"] + 1)); self.write_evidence()
        self.assert_refused(self.prepare, "bound")

    def test_partial_publication_is_not_retried(self):
        self.prepare(); self.approve()
        self.target.mkdir()
        self.assert_refused(self.apply)

    def test_missing_reservation_invalidates_successor(self):
        self.prepare(); self.approve(); state_path = self.apply()
        state = recovery["document"](state_path.read_bytes())
        Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original))).unlink()
        with self.assertRaises(OSError):
            recovery["validate_successor"](state_path, state)

    def test_normal_guard_rejects_audit_corruption(self):
        self.prepare(); self.approve(); state_path = self.apply()
        (self.target / "approval.json").chmod(0o600)
        (self.target / "approval.json").write_text("{}")
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()
        self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_normal_guard_new_error_still_latches_successor(self):
        self.prepare(); self.approve(); state_path = self.apply()
        health = guard["Health"](state_path, reader=lambda _: ([self.entry(C2, "i915 GPU HANG")], C2), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "GPU HANG"):
            health.check()
        frozen = state_path.read_bytes()
        with self.assertRaisesRegex(RuntimeError, "latched STOP"):
            health.check()
        self.assertEqual(state_path.read_bytes(), frozen)
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_removed_recovery_reference_is_not_silently_ignored(self):
        self.prepare(); self.approve(); state_path = self.apply()
        state = recovery["document"](state_path.read_bytes()); del state["recovery"]
        state_path.write_bytes(recovery["encode"](state))
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()

    def test_successor_clean_journal_passes_normal_guard(self):
        self.prepare(); self.approve(); state_path = self.apply()
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        health.check()
        self.assertIsNone(recovery["document"](state_path.read_bytes())["stopped"])
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_receipt_or_source_snapshot_tampering_stops_guard(self):
        self.prepare(); self.approve(); state_path = self.apply()
        (self.target / "original-stop.json").chmod(0o600)
        (self.target / "original-stop.json").write_text("{}")
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()

    def test_journal_read_failure_after_recovery_still_latches(self):
        self.prepare(); self.approve(); state_path = self.apply()
        def missing(_):
            raise RuntimeError("saved journal cursor unavailable")
        health = guard["Health"](state_path, reader=missing, require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "journal monitoring failed"):
            health.check()
        self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])

    def test_original_lock_blocks_concurrent_apply(self):
        self.prepare(); self.approve()
        with self.source.with_suffix(".json.lock").open("w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assert_refused(self.apply)
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_chained_recovery_cannot_discard_prior_history(self):
        state = recovery["document"](self.original)
        state["recovery"] = {"directory": "missing-prior-audit"}
        self.source.write_bytes(recovery["encode"](state))
        self.assert_refused(self.prepare, "invalid recovery reference")

    # --- same-boot chained recovery (2026-11-22) ------------------------------
    def latched_successor(self, stop="fixture test failure", at=C2):
        """Link 1 applied, then latched later in the same boot (the guard's own write)."""
        self.prepare(); self.approve(); state_path = self.apply()
        state = recovery["document"](state_path.read_bytes())
        state["stopped"], state["cursor"] = stop, at
        state_path.write_bytes(recovery["encode"](state))
        return state_path

    def link2(self, state_path, stop="fixture test failure", entries=None, boot=BOOT):
        raw = state_path.read_bytes()
        evidence = self.root / "evidence-2.json"
        evidence.write_bytes(recovery["encode"]({
            "status": "PASS", "conclusion": "resolved", "explanation": "link 2 test defect corrected",
            "sourceStateSha256": recovery["digest"](raw), "stopSha256": recovery["digest"](stop.encode()),
            "files": [{"path": str(self.log), "sha256": recovery["digest"](self.log.read_bytes())}]}))
        start = recovery["document"](raw)["cursor"]
        tail = entries if entries is not None else [self.entry(cursor(3))]
        def reader(at):
            self.assertEqual(at, start)
            return tail, tail[-1]["__CURSOR"] if tail else at
        target2, plan2, approval2 = self.root / "successor-2", self.root / "plan-2.json", self.root / "approval-2.json"
        prepare = lambda: recovery["prepare"](state_path, evidence, target2, reader=reader,
                                              classify=guard["problem"], boot=boot, now=110)
        def run():
            plan2.write_bytes(recovery["encode"](prepare()))
            approval2.write_bytes(recovery["encode"]({
                "schema": recovery["SCHEMA"], "action": "approve-recovery",
                "planSha256": recovery["digest"](plan2.read_bytes()),
                "operator": "unit-test fixture operator (not a real approval)",
                "statement": recovery["APPROVAL_STATEMENT"], "approvedAt": 111, "expiresAt": 200}))
            return Path(recovery["apply"](plan2, approval2, reader=reader, classify=guard["problem"],
                                          boot=boot, now=112))
        return run, target2

    def test_same_boot_chained_recovery_keeps_full_audit(self):
        first = self.latched_successor()
        frozen_first = first.read_bytes()
        run, target2 = self.link2(first)
        second = run()
        state = recovery["document"](second.read_bytes())
        self.assertIsNone(state["stopped"])
        self.assertEqual(state["cursor"], cursor(3))
        recovery["validate_successor"](second, state)  # revalidates link 1 and the original too
        self.assertEqual(first.read_bytes(), frozen_first)
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertEqual((target2 / "original-stop.json").read_bytes(), frozen_first)
        # The normal guard follows original -> link 1 -> link 2 and accepts a clean journal.
        health = guard["Health"](second, reader=lambda c: ([], c), require_existing=True)
        health.check()
        self.assertIsNone(recovery["document"](second.read_bytes())["stopped"])

    def test_same_boot_chain_refuses_new_problem_since_latch(self):
        first = self.latched_successor()
        run, target2 = self.link2(first, entries=[self.entry(cursor(3), "i915 [drm] *ERROR* GPU HANG")])
        with self.assertRaisesRegex(RuntimeError, "health problem"):
            run()
        self.assertFalse(target2.exists())

    def test_same_boot_chain_refuses_tampered_prior_link(self):
        first = self.latched_successor()
        (self.target / "approval.json").chmod(0o600)
        (self.target / "approval.json").write_text("{}")
        run, target2 = self.link2(first)
        with self.assertRaises((RuntimeError, KeyError, TypeError)):
            run()
        self.assertFalse(target2.exists())

    def test_same_boot_chain_refuses_removed_prior_reservation(self):
        first = self.latched_successor()
        Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original))).unlink()
        run, target2 = self.link2(first)
        with self.assertRaises((RuntimeError, OSError)):
            run()
        self.assertFalse(target2.exists())

    def test_same_boot_chain_refuses_other_boot(self):
        first = self.latched_successor()
        run, target2 = self.link2(first, boot="another-boot")
        with self.assertRaises(RuntimeError):
            run()
        self.assertFalse(target2.exists())

    def test_same_boot_chain_refuses_journal_gap_after_latch(self):
        first = self.latched_successor()
        run, target2 = self.link2(first, entries=[self.entry(cursor(4))])
        with self.assertRaisesRegex(RuntimeError, "gap"):
            run()
        self.assertFalse(target2.exists())

    def test_same_boot_chain_link_is_single_use(self):
        first = self.latched_successor()
        run, target2 = self.link2(first)
        run()
        with self.assertRaises(RuntimeError):
            run()

    def test_same_boot_chain_new_error_latches_second_link(self):
        first = self.latched_successor()
        run, _ = self.link2(first)
        second = run()
        health = guard["Health"](second, reader=lambda _: ([self.entry(cursor(4), "i915 GPU HANG")], cursor(4)),
                                 require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "GPU HANG"):
            health.check()
        self.assertTrue(recovery["document"](second.read_bytes())["stopped"])
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_real_parser_missing_anchor_cannot_be_substituted(self):
        text = json.dumps(self.entry(C1)) + "\n-- cursor: " + C1 + "\n"
        def reader(cursor):
            return guard["_parse_journal"](text, cursor)
        self.assert_refused(lambda: recovery["prepare"](self.source, self.evidence, self.target,
                            reader=reader, boot=BOOT, now=100), "skip gap")

    def test_missing_receipt_cannot_fall_back_to_legacy_guard(self):
        self.prepare(); self.approve(); state_path = self.apply()
        (self.target / "receipt.json").unlink()
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()

    def test_changed_boot_after_recovery_still_latches(self):
        self.prepare(); self.approve(); state_path = self.apply()
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        # A deliberately wrong state boot cannot inherit an old receipt.
        health.state["boot"] = "another-boot"
        with self.assertRaises(RuntimeError):
            health.check()
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_legacy_plan_cli_apply_is_refused_even_with_approval(self):
        # Only this test's fake journal is visible to both CLI subprocesses.
        fake_bin = self.root / "bin"; fake_bin.mkdir()
        wire = "".join(json.dumps(e) + "\n" for e in [self.entry(C0), self.entry(C1)]) + "-- cursor: " + C1 + "\n"
        journal = fake_bin / "journalctl"
        journal.write_text("#!/usr/bin/python3\nprint(" + repr(wire) + ",end='')\n")
        journal.chmod(0o700)
        env = dict(os.environ, PATH=str(fake_bin) + ":" + os.environ["PATH"], PYTHONDONTWRITEBYTECODE="1")
        cli = [sys.executable, "-I", str(Path(__file__).with_name("health_recovery.py"))]
        def run(*args):
            return subprocess.run(cli + list(args), env=env, text=True, capture_output=True, timeout=10)
        plan = recovery["prepare"](self.source, self.evidence, self.target, reader=self.reader,
                                   classify=guard["problem"], boot=BOOT)
        self.plan_path.write_bytes(recovery["encode"](plan))
        self.assertFalse(self.target.exists())
        result = run("apply", "--plan", str(self.plan_path), "--approval", str(self.approval_path))
        self.assertEqual(result.returncode, 2)
        self.assertFalse(self.target.exists())
        now = int(time.time()); self.approve(approvedAt=now, expiresAt=now+60)
        result = run("apply", "--plan", str(self.plan_path), "--approval", str(self.approval_path))
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn("legacy records are audit-only", result.stdout)
        self.assertFalse((self.target / "state.json").exists())
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_middle_journal_gap_is_refused_not_just_missing_anchor(self):
        self.entries = [self.entry(C1), self.entry(cursor(3))]
        self.assert_refused(self.prepare, "sequence gap")
        self.entries = [self.entry(C1)]; self.prepare(); self.approve()
        self.entries.append(self.entry(cursor(3)))
        self.assert_refused(self.apply, "sequence gap")

    def test_multiple_journal_streams_are_not_assumed_complete(self):
        changed = C1.replace(STREAM, "b" * 32)
        self.entries = [self.entry(changed)]
        self.assert_refused(self.prepare, "stream changed")

    def test_opaque_cursor_or_cursor_boot_mismatch_is_refused(self):
        source = recovery["document"](self.original)
        for value in ("opaque", C0.replace(BOOT.replace("-", ""), "b" * 32)):
            source["cursor"] = value; self.source.write_bytes(recovery["encode"](source))
            self.original = self.source.read_bytes(); self.write_evidence()
            self.assert_refused(self.prepare)

    def test_successor_cursor_rewind_invalidates_audit(self):
        self.prepare(); self.approve(); state_path = self.apply()
        state = recovery["document"](state_path.read_bytes()); state["cursor"] = C0
        state_path.write_bytes(recovery["encode"](state))
        with self.assertRaisesRegex(RuntimeError, "predates"):
            recovery["validate_successor"](state_path, state)

    def test_middle_journal_gap_after_activation_still_latches(self):
        self.prepare(); self.approve(); state_path = self.apply()
        health = guard["Health"](state_path, reader=lambda _: ([self.entry(cursor(3))], cursor(3)), require_existing=True)
        with self.assertRaisesRegex(RuntimeError, "journal sequence gap"):
            health.check()
        self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])

    def test_hardlink_alias_cannot_bypass_single_use_reservation(self):
        os.link(self.source, self.root / "alias.json")
        self.assert_refused(self.prepare, "hard-linked")

    def test_untrusted_artifact_parent_refuses_before_publication(self):
        self.prepare(); self.approve()
        self.root.chmod(0o777)
        try:
            self.assert_refused(self.apply, "artifact parent")
        finally:
            self.root.chmod(0o700)

    def test_symlink_artifact_parent_is_refused(self):
        link = self.root / "parent-link"; link.symlink_to(self.root, target_is_directory=True)
        self.assert_refused(lambda: recovery["prepare"](link / self.source.name, self.evidence,
                            self.target, reader=self.reader, boot=BOOT, now=100), "artifact parent")

    def test_group_writable_successor_state_cannot_skip_events(self):
        self.prepare(); self.approve(); state_path = self.apply()
        state_path.chmod(0o666)
        original = state_path.read_bytes()
        with self.assertRaisesRegex(RuntimeError, "group/world writable"):
            guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        self.assertEqual(original, state_path.read_bytes())

    def test_external_successor_edit_cannot_replace_active_cursor(self):
        self.prepare(); self.approve(); state_path = self.apply()
        health = guard["Health"](state_path, reader=lambda cursor: ([], cursor), require_existing=True)
        changed = recovery["document"](state_path.read_bytes()); changed["cursor"] = cursor(99)
        state_path.write_bytes(recovery["encode"](changed))
        with self.assertRaisesRegex(RuntimeError, "state changed outside active guard"):
            health.check()


if __name__ == "__main__":
    unittest.main()
