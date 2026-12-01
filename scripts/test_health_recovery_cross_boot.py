#!/usr/bin/env python3
"""Cross-boot recovery fault injection: temporary fixtures and fake journals only.

No real journal, STOP state, cursor, GPU or desktop is touched. Approvals here
are synthetic fixtures, never real operator approvals.
"""
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import time
import unittest

recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
guard = runpy.run_path(str(Path(__file__).with_name("system-health-guard.py")))
REAL = Path("/proc/sys/kernel/random/boot_id").read_text().strip().replace("-", "")
SRC, PRIOR, OTHER = "1" * 32, "2" * 32, "3" * 32
STREAM = "a" * 32
SEC = 1_000_000


def uuid(boot):
    return "-".join((boot[:8], boot[8:12], boot[12:16], boot[16:20], boot[20:]))


def cursor(i, boot, t):
    return "s=%s;i=%x;b=%s;m=1;t=%x;x=0" % (STREAM, i, boot, t)


def entry(i, boot, t, message="ordinary", mono=None, priority="6", transport="kernel", **extra):
    e = {"__CURSOR": cursor(i, boot, t), "MESSAGE": message, "_BOOT_ID": boot, "_TRANSPORT": transport,
         "PRIORITY": priority, "__MONOTONIC_TIMESTAMP": str(mono if mono is not None else (t % 1000) * SEC),
         "__REALTIME_TIMESTAMP": str(t)}
    e.update(extra)
    return e


class FakeHistory:
    def __init__(self, boots):
        self.data = boots  # list of (boot_id, [entries])

    def boots(self):
        return [{"boot_id": b, "first_entry": int(es[0]["__REALTIME_TIMESTAMP"]),
                 "last_entry": int(es[-1]["__REALTIME_TIMESTAMP"])} for b, es in self.data if es]

    def lines(self, boot, anchor=None):
        entries = dict(self.data)[boot]
        if anchor is not None:
            positions = [e["__CURSOR"] for e in entries]
            entries = entries[positions.index(anchor):] if anchor in positions else entries
        for e in entries:
            yield json.dumps(e)
        if entries:
            yield "-- cursor: " + entries[-1]["__CURSOR"]


class CrossBootTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.root.chmod(0o700)
        self.source = self.root / "original.json"
        self.stop_cursor = cursor(10, SRC, 1000 * SEC)
        self.source.write_bytes(recovery["encode"]({"boot": uuid(SRC), "cursor": self.stop_cursor,
                                                    "stopped": "fixture SIGSEGV in old boot"}))
        self.original = self.source.read_bytes()
        self.log = self.root / "regression.log"
        self.log.write_text("fixture harness corrected; regression PASS\n")
        self.gpu = self.root / "gpu-review.json"
        self.gpu.write_text('{"fixture": "gpu assessment"}\n')
        # Bound evidence lives in an immutable private snapshot, not the sources.
        self.snapshot = Path(recovery["snapshot_files"]([self.log, self.gpu], self.root / "snapshot", now=50))
        files = json.loads(self.snapshot.read_bytes())["files"]
        self.slog, self.sgpu = Path(files[0]["path"]), Path(files[1]["path"])
        self.evidence, self.review = self.root / "evidence.json", self.root / "review.json"
        self.target = self.root / "successor"
        self.plan_path, self.approval_path = self.root / "plan.json", self.root / "approval.json"
        self.prior = [entry(20, PRIOR, 2000 * SEC, "Linux version fixture", mono=0),
                      entry(21, PRIOR, 2001 * SEC, "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A",
                            mono=1800 * SEC, priority="3"),
                      entry(22, PRIOR, 2002 * SEC, mono=1900 * SEC)]
        self.current = [entry(23, REAL, 3000 * SEC, "Linux version fixture", mono=0),
                        entry(24, REAL, 3001 * SEC, "NVRM: nvAssertOkFailedNoLog: Assertion failed: Invalid data passed "
                              "[NV_ERR_INVALID_DATA]", mono=5 * SEC, priority="3"),
                        entry(25, REAL, 3002 * SEC, mono=30 * SEC)]
        self.write_evidence()

    def tearDown(self):
        self.temp.cleanup()

    # --- fixtures -------------------------------------------------------
    def history(self):
        return FakeHistory([(PRIOR, self.prior), (REAL, self.current)])

    def write_evidence(self):
        self.evidence.write_bytes(recovery["encode"]({
            "status": "PASS", "conclusion": "resolved", "explanation": "fixture harness correction reviewed",
            "sourceStateSha256": recovery["digest"](self.source.read_bytes()),
            "stopSha256": recovery["digest"](recovery["document"](self.source.read_bytes())["stopped"].encode()),
            "files": [{"path": str(self.slog), "sha256": recovery["digest"](self.slog.read_bytes())}]}))

    def tamper(self, path, data=b"tampered"):
        """Rewrite a snapshot file but restore 0400, so only the hash differs."""
        path.chmod(0o600); path.write_bytes(data); path.chmod(0o400)

    def findings(self, source=None, history=None, boot=REAL):
        source = source or recovery["document"](self.source.read_bytes())
        summaries, _ = recovery["history_review"](source, boot, guard["problem"], history or self.history())
        return [f for s in summaries for f in s["findings"]]

    def write_review(self, records=None, source_path=None, **kw):
        source_path = source_path or self.source
        if records is None:
            records = [{"boot": f["boot"], "cursor": f["cursor"], "messageSha256": f["messageSha256"],
                        "assessment": "fixture assessment of " + f["excerpt"][:30]}
                       for f in self.findings(recovery["document"](source_path.read_bytes()), **kw)]
        self.review.write_bytes(recovery["encode"]({
            "schema": recovery["SCHEMA"], "kind": recovery["REVIEW_KIND"],
            "sourceStateSha256": recovery["digest"](source_path.read_bytes()), "records": records,
            "files": [{"path": str(self.sgpu), "sha256": recovery["digest"](self.sgpu.read_bytes())}]}))

    def prepare(self, history=None, boot=REAL, source=None, target=None):
        plan = recovery["prepare_cross_boot"](source or self.source, self.evidence, self.review,
                                              target or self.target, self.snapshot, history=history or self.history(),
                                              classify=guard["problem"], boot=uuid(boot), now=100)
        self.plan_path.write_bytes(recovery["encode"](plan))
        return plan

    def approve(self, statement=None, **extra):
        approval = {"schema": recovery["SCHEMA"], "action": "approve-recovery",
                    "planSha256": recovery["digest"](self.plan_path.read_bytes()),
                    "operator": "unit-test fixture operator (not a real approval)",
                    "statement": statement or recovery["CROSS_APPROVAL_STATEMENT"],
                    "approvedAt": 101, "expiresAt": 200}
        approval.update(extra)
        self.approval_path.write_bytes(recovery["encode"](approval))

    def apply(self, history=None, boot=REAL):
        return Path(recovery["apply"](self.plan_path, self.approval_path, classify=guard["problem"],
                                      boot=uuid(boot), now=102, history=history or self.history()))

    def full(self):
        self.write_review(); self.prepare(); self.approve()
        return self.apply()

    def refused(self, action, text=None):
        with self.assertRaises((RuntimeError, OSError, ValueError, KeyError, TypeError)) as caught:
            action()
        if text:
            self.assertIn(text, str(caught.exception))
        self.assertFalse((self.target / "state.json").exists())
        self.assertEqual(self.source.read_bytes(), self.original)

    # --- positive path ---------------------------------------------------
    def test_positive_cross_boot_keeps_stop_and_records_gap(self):
        state_path = self.full()
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertEqual((self.target / "original-stop.json").read_bytes(), self.original)
        plan = recovery["document"](self.plan_path.read_bytes())
        self.assertTrue(plan["unverifiableHistory"])
        self.assertEqual([g["kind"] for g in plan["history"]["gaps"]], ["source-boot-not-retained"])
        receipt = recovery["document"]((self.target / "receipt.json").read_bytes())
        self.assertEqual(receipt["mode"], "cross-boot")
        state = recovery["document"](state_path.read_bytes())
        self.assertEqual(state["cursor"], self.current[-1]["__CURSOR"])
        self.assertIsNone(state["stopped"])
        recovery["validate_successor"](state_path, state)
        health = guard["Health"](state_path, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        health.check()
        self.assertIsNone(recovery["document"](state_path.read_bytes())["stopped"])

    def test_prepare_never_writes_state_or_reservation(self):
        self.write_review(); self.prepare()
        self.assertFalse(self.target.exists())
        self.assertFalse(Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original))).exists())
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_retained_linked_source_boot_has_no_gap(self):
        src = [entry(10, SRC, 1000 * SEC, "fixture SIGSEGV in old boot", mono=50 * SEC),
               entry(11, SRC, 1001 * SEC, mono=60 * SEC)]
        self.prior[0] = entry(12, PRIOR, 2000 * SEC, "Linux version fixture", mono=0)
        for n, e in enumerate(self.prior[1:], 13):
            e["__CURSOR"] = cursor(n, PRIOR, int(e["__REALTIME_TIMESTAMP"]))
        for n, e in enumerate(self.current, 15):
            e["__CURSOR"] = cursor(n, REAL, int(e["__REALTIME_TIMESTAMP"]))
        history = FakeHistory([(SRC, src), (PRIOR, self.prior), (REAL, self.current)])
        self.write_review(history=history)
        plan = self.prepare(history=history)
        self.assertFalse(plan["unverifiableHistory"])
        self.assertEqual(plan["history"]["gaps"], [])

    # --- negative: v1 boundaries remain ----------------------------------
    def test_same_boot_path_still_refuses_cross_boot(self):
        self.refused(lambda: recovery["prepare"](self.source, self.evidence, self.target,
                     reader=lambda c: ([], c), boot=uuid(REAL), now=100), "same-boot")

    def test_same_boot_source_refused_by_cross_path(self):
        state = recovery["document"](self.original); state["boot"] = uuid(REAL)
        state["cursor"] = cursor(10, REAL, 1000 * SEC)
        self.source.write_bytes(recovery["encode"](state)); self.original = self.source.read_bytes()
        self.write_evidence()
        self.refused(lambda: self.write_review(), "same boot")

    def test_v1_statement_cannot_approve_cross_boot(self):
        self.write_review(); self.prepare()
        self.approve(statement=recovery["APPROVAL_STATEMENT"])
        self.refused(self.apply, "explicit approval statement")

    def test_no_or_wrong_or_expired_approval(self):
        self.write_review(); self.prepare()
        self.refused(self.apply)
        for extra in ({"planSha256": "0" * 64}, {"operator": " "}, {"expiresAt": 102}, {"approvedAt": 99}):
            with self.subTest(extra=extra):
                self.approve(**extra); self.refused(self.apply)

    # --- negative: review must be exact, not a whitelist ------------------
    def test_review_missing_record(self):
        findings = self.findings()
        self.write_review(records=[{"boot": f["boot"], "cursor": f["cursor"], "messageSha256": f["messageSha256"],
                                    "assessment": "fixture assessment"} for f in findings[1:]])
        self.refused(self.prepare, "missing 1")

    def test_review_extra_or_pattern_record(self):
        findings = self.findings()
        records = [{"boot": f["boot"], "cursor": f["cursor"], "messageSha256": f["messageSha256"],
                    "assessment": "fixture assessment"} for f in findings]
        records.append({"boot": PRIOR, "cursor": "*", "messageSha256": "i915.*", "assessment": "pattern waiver attempt"})
        self.write_review(records=records)
        self.refused(self.prepare, "extra 1")

    def test_review_needs_assessment_and_exact_message(self):
        findings = self.findings()
        for change in ({"assessment": "ok"}, {"messageSha256": "0" * 64}):
            with self.subTest(change=change):
                records = [{"boot": f["boot"], "cursor": f["cursor"], "messageSha256": f["messageSha256"],
                            "assessment": "fixture assessment"} for f in findings]
                records[0].update(change)
                self.write_review(records=records)
                self.refused(self.prepare)

    def test_review_or_its_evidence_changed_after_prepare(self):
        self.write_review(); self.prepare(); self.approve()
        self.tamper(self.sgpu)
        self.refused(self.apply, "snapshot evidence changed")

    def test_resolution_evidence_required(self):
        self.write_review()
        self.tamper(self.slog)
        self.refused(self.prepare, "snapshot evidence changed")

    # --- negative: current boot must be complete and runtime-clean ---------
    def test_runtime_gpu_error_in_current_boot_is_not_acknowledgeable(self):
        self.current.append(entry(26, REAL, 3003 * SEC, "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure",
                                  mono=300 * SEC, priority="3"))
        self.refused(self.write_review, "runtime driver/GPU/crash")

    def test_coredump_in_current_boot_is_not_acknowledgeable(self):
        self.current.append(entry(26, REAL, 3003 * SEC, "Process 1 (x) dumped core", mono=200 * SEC,
                                  transport="journal", SYSLOG_IDENTIFIER="systemd-coredump"))
        self.refused(self.write_review, "runtime driver/GPU/crash")

    def test_current_boot_must_start_at_boot(self):
        self.current[0]["__MONOTONIC_TIMESTAMP"] = str(50 * SEC)
        self.refused(self.write_review, "does not start at boot")

    def test_current_boot_sequence_gap(self):
        self.current[2]["__CURSOR"] = cursor(40, REAL, 3002 * SEC)
        self.refused(self.write_review, "contiguous")

    def test_current_boot_must_be_newest(self):
        history = FakeHistory([(PRIOR, self.prior), (REAL, self.current),
                               (OTHER, [entry(30, OTHER, 4000 * SEC, mono=0)])])
        self.refused(lambda: self.findings(history=history), "newest")

    def test_entry_boot_mismatch_and_bad_cursor(self):
        self.current[1]["_BOOT_ID"] = OTHER
        self.refused(self.write_review, "boot missing or changed")

    def test_retained_source_boot_rotated_anchor_is_recorded_gap(self):
        # journald rotated the source boot's start away: every retained
        # record is newer than the STOP. The lost interval is unverifiable,
        # never clean, and the retained rest is still scanned in full.
        src = [entry(11, SRC, 1001 * SEC, mono=60 * SEC),
               entry(12, SRC, 1002 * SEC, "Process 7 (dalinira) terminated abnormally", mono=61 * SEC,
                     priority="2", transport="journal", SYSLOG_IDENTIFIER="systemd-coredump")]
        history = FakeHistory([(SRC, src), (PRIOR, self.prior), (REAL, self.current)])
        source = recovery["document"](self.source.read_bytes())
        summaries, gaps = recovery["history_review"](source, REAL, guard["problem"], history)
        kinds = [g["kind"] for g in gaps]
        self.assertIn("source-anchor-not-retained", kinds)
        self.assertNotIn("anchor-not-linked", kinds)
        self.assertNotIn("prior-boot-start-not-retained", [g["kind"] for g in gaps if g.get("boot") == SRC])
        lost = next(g for g in gaps if g["kind"] == "source-anchor-not-retained")
        self.assertEqual((lost["boot"], lost["fromRealtimeUs"], lost["toRealtimeUs"]), (SRC, 1000 * SEC, 1001 * SEC))
        source_summary = next(s for s in summaries if s["boot"] == SRC)
        self.assertEqual(source_summary["entries"], 2)
        # A retained record after the lost interval is a mandatory finding.
        self.assertTrue(any("terminated abnormally" in f["excerpt"] for f in source_summary["findings"]))
        # The whole cross-boot path accepts it only as unverifiable history.
        self.write_review(history=history)
        plan = self.prepare(history=history)
        self.assertTrue(plan["unverifiableHistory"])
        self.assertIn("source-anchor-not-retained", [g["kind"] for g in plan["history"]["gaps"]])

    def test_retained_source_boot_missing_anchor_with_older_records(self):
        # Older records of the source boot are still there, the anchor is
        # not: a skipped or forged anchor, never rotation. Refused.
        src = [entry(9, SRC, 999 * SEC, mono=58 * SEC), entry(11, SRC, 1001 * SEC, mono=60 * SEC)]
        history = FakeHistory([(SRC, src), (PRIOR, self.prior), (REAL, self.current)])
        self.refused(lambda: self.findings(history=history), "skip gap")

    def test_stop_time_inside_other_boot_is_inconsistent(self):
        history = FakeHistory([(OTHER, [entry(1, OTHER, 900 * SEC, mono=0), entry(2, OTHER, 1100 * SEC, mono=SEC)]),
                               (PRIOR, self.prior), (REAL, self.current)])
        self.refused(lambda: self.findings(history=history), "inconsistent")

    def test_oversized_prior_record_is_mandatory_finding(self):
        big = "x" * (guard["JOURNAL_FIELD_MAX_BYTES"] + 1)
        self.prior[2] = entry(22, PRIOR, 2002 * SEC, "Process 1 (dalinira) terminated abnormally",
                              mono=1900 * SEC, transport="journal", SYSLOG_IDENTIFIER="systemd-coredump",
                              COREDUMP_PROC_MAPS=big)
        found = [f for f in self.findings() if f.get("oversizeFields")]
        self.assertEqual(len(found), 1)
        self.assertTrue(found[0]["critical"])
        # It cannot be omitted from the review.
        self.write_review(records=[{"boot": f["boot"], "cursor": f["cursor"], "messageSha256": f["messageSha256"],
                                    "assessment": "fixture assessment"} for f in self.findings()
                                   if not f.get("oversizeFields")])
        self.refused(self.prepare, "missing 1")

    def test_oversized_benign_looking_record_in_current_boot_refused(self):
        self.current.append(entry(26, REAL, 3003 * SEC, "ordinary", mono=300 * SEC, BLOB="y" * 70000))
        self.refused(self.write_review, "runtime driver/GPU/crash")

    def test_prior_boot_completeness_gaps_are_recorded(self):
        for e in self.prior:
            e["_TRANSPORT"] = "journal"
        self.prior[0]["__MONOTONIC_TIMESTAMP"] = str(600 * SEC)
        self.prior[2]["MESSAGE"] = "/dev/kmsg buffer overrun, some messages lost."
        self.write_review(); plan = self.prepare()
        kinds = {g["kind"] for g in plan["history"]["gaps"]}
        self.assertTrue({"prior-boot-start-not-retained", "no-kernel-records", "kernel-messages-lost"} <= kinds)
        self.assertTrue(plan["unverifiableHistory"])

    def test_current_boot_kernel_loss_refuses(self):
        self.current.append(entry(26, REAL, 3003 * SEC, "/dev/kmsg buffer overrun, some messages lost.",
                                  mono=40 * SEC, transport="journal", SYSLOG_IDENTIFIER="systemd-journald"))
        self.refused(self.write_review, "kernel messages lost")

    def test_current_boot_without_kernel_records_refuses(self):
        for e in self.current:
            e["_TRANSPORT"] = "journal"
        self.refused(self.write_review, "no kernel records")

    def test_prior_in_boot_gap_is_recorded_not_hidden(self):
        self.prior[2]["__CURSOR"] = cursor(19, PRIOR, 2002 * SEC)
        self.write_review(); plan = self.prepare()
        kinds = [g["kind"] for g in plan["history"]["gaps"]]
        self.assertIn("in-boot-sequence-gap", kinds)
        self.assertIn("unlinked-boot-boundary", kinds)

    # --- negative: changes between review and apply ------------------------
    def test_new_problem_after_review_refuses(self):
        self.write_review(); self.prepare(); self.approve()
        self.current.append(entry(26, REAL, 3003 * SEC, "kernel: some ACPI Error", mono=60 * SEC, priority="3"))
        self.refused(self.apply, "new health problem")

    def test_clean_tail_after_review_extends_cursor(self):
        self.write_review(); self.prepare(); self.approve()
        self.current.append(entry(26, REAL, 3003 * SEC, mono=400 * SEC))
        state = recovery["document"](self.apply().read_bytes())
        self.assertEqual(state["cursor"], self.current[-1]["__CURSOR"])

    def test_prefix_changed_after_review(self):
        self.write_review(); self.prepare(); self.approve()
        self.current[2]["MESSAGE"] = "different ordinary text"
        self.refused(self.apply, "prefix")

    def test_prior_history_changed_after_review(self):
        self.write_review(); self.prepare(); self.approve()
        self.prior.pop()
        self.refused(self.apply)

    def test_original_stop_changed(self):
        self.write_review(); self.prepare(); self.approve()
        self.source.write_bytes(self.original.replace(b"fixture", b"altered"))
        with self.assertRaises(RuntimeError):
            self.apply()
        self.assertFalse(self.target.exists())

    def test_replay_and_existing_target_refused(self):
        state_path = self.full(); frozen = state_path.read_bytes()
        with self.assertRaisesRegex(RuntimeError, "reserved/consumed"):
            self.apply()
        self.assertEqual(state_path.read_bytes(), frozen)
        with self.assertRaises(RuntimeError):
            self.prepare(target=self.root / "other")

    def test_audit_tamper_stops_successor_in_guard(self):
        state_path = self.full()
        (self.target / "plan.json").chmod(0o600)
        (self.target / "plan.json").write_text("{}")
        health = guard["Health"](state_path, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_new_error_in_successor_latches(self):
        state_path = self.full()
        bad = entry(26, REAL, 3003 * SEC, "i915 GPU HANG", mono=500 * SEC)
        health = guard["Health"](state_path, reader=lambda _: ([bad], bad["__CURSOR"]), require_existing=True,
                                 require_recovery=True)
        with self.assertRaisesRegex(RuntimeError, "GPU HANG"):
            health.check()
        self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])

    def test_reviewed_record_text_still_latches_successor(self):
        # Acknowledging a prior-boot i915/crash record never exempts a later one.
        for message in ("i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=1 end=2)",
                        "dalinira-browse[1]: segfault at 1921 ip 0 sp 0 error 4 in dalinira-browser-gecko-startup"):
            with self.subTest(message=message):
                self.tearDown(); self.setUp()
                state_path = self.full()
                bad = entry(26, REAL, 3003 * SEC, message, mono=900 * SEC, priority="3")
                health = guard["Health"](state_path, reader=lambda _: ([bad], bad["__CURSOR"]),
                                         require_existing=True, require_recovery=True)
                with self.assertRaises(RuntimeError):
                    health.check()
                self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])
                self.assertEqual(self.source.read_bytes(), self.original)

    def test_bound_evidence_edit_after_apply_latches_successor(self):
        state_path = self.full()
        self.tamper(self.sgpu, b"edited after recovery")  # a bound snapshot file
        health = guard["Health"](state_path, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_interrupted_publication_after_reservation_fails_closed(self):
        self.write_review(); self.prepare(); self.approve()
        real_write = recovery["write_new"]
        def crash_on_state(path, data, mode=0o400):
            if Path(path).name == "state.json":
                raise OSError("simulated crash before state publication")
            return real_write(path, data, mode)
        recovery["apply"].__globals__["write_new"] = crash_on_state
        try:
            with self.assertRaises(OSError):
                self.apply()
        finally:
            recovery["apply"].__globals__["write_new"] = real_write
        marker = Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original)))
        self.assertTrue(marker.exists())
        self.assertFalse((self.target / "state.json").exists())
        active, followed = guard["resolve_recovered"](self.source)
        self.assertTrue(followed)
        with self.assertRaisesRegex(RuntimeError, "pre-seeded health state required"):
            guard["Health"](active, require_existing=True, require_recovery=True)
        # The consumed reservation also blocks a second attempt for this STOP.
        with self.assertRaises(RuntimeError):
            self.prepare(target=self.root / "retry")
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_refused_apply_writes_nothing(self):
        self.write_review(); self.prepare(); self.approve()
        self.current.append(entry(26, REAL, 3003 * SEC, "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure",
                                  mono=900 * SEC, priority="3"))
        self.refused(self.apply)
        self.assertFalse(self.target.exists())
        self.assertFalse(Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original))).exists())

    # --- evidence snapshots ---------------------------------------------------
    def test_snapshot_is_private_read_only_and_complete(self):
        directory = self.snapshot.parent
        self.assertEqual(os.stat(directory).st_mode & 0o777, 0o700)
        manifest = json.loads(self.snapshot.read_bytes())
        self.assertEqual([f["source"] for f in manifest["files"]], [str(self.log), str(self.gpu)])
        for item in manifest["files"] + [{"path": str(self.snapshot)}]:
            self.assertEqual(os.stat(item["path"]).st_mode & 0o777, 0o400)
        self.assertEqual(self.slog.read_bytes(), self.log.read_bytes())
        digest_, entries = recovery["snapshot_manifest"](self.snapshot)
        self.assertEqual(entries[str(self.sgpu)], recovery["digest"](self.gpu.read_bytes()))

    def test_source_edits_after_apply_keep_successor_valid(self):
        state_path = self.full()
        self.log.write_text("source rewritten later (e.g. a C6 fix)")
        self.gpu.write_text("source rewritten later")
        health = guard["Health"](state_path, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        health.check()
        self.assertIsNone(recovery["document"](state_path.read_bytes())["stopped"])
        recovery["snapshot_manifest"](self.snapshot)  # history evidence still verifiable

    def test_snapshot_creation_refusals(self):
        with self.assertRaisesRegex(RuntimeError, "must be new"):
            recovery["snapshot_files"]([self.log], self.snapshot.parent)
        link = self.root / "link.log"; link.symlink_to(self.log)
        with self.assertRaisesRegex(RuntimeError, "symlink"):
            recovery["snapshot_files"]([link], self.root / "s-link")
        self.assertFalse((self.root / "s-link").exists())
        writable = self.root / "w.log"; writable.write_text("x"); writable.chmod(0o666)
        with self.assertRaisesRegex(RuntimeError, "group/world"):
            recovery["snapshot_files"]([writable], self.root / "s-w")
        with self.assertRaisesRegex(RuntimeError, "duplicate"):
            recovery["snapshot_files"]([self.log, self.log], self.root / "s-dup")
        parent = self.root / "open"; parent.mkdir(); parent.chmod(0o777)
        with self.assertRaisesRegex(RuntimeError, "artifact parent"):
            recovery["snapshot_files"]([self.log], parent / "s")
        dirlink = self.root / "dirlink"; dirlink.symlink_to(self.root, target_is_directory=True)
        with self.assertRaises(RuntimeError):
            recovery["snapshot_files"]([self.log], dirlink)

    def test_writable_snapshot_file_refused(self):
        self.write_review()
        self.sgpu.chmod(0o600)
        self.refused(self.prepare, "0400")

    def test_snapshot_member_replaced_by_symlink_refused(self):
        self.write_review(); self.prepare(); self.approve()
        self.sgpu.unlink(); self.sgpu.symlink_to(self.gpu)  # same bytes, but a symlink
        self.refused(self.apply, "regular")

    def test_hardlinked_snapshot_file_refused(self):
        self.write_review()
        os.link(self.sgpu, self.root / "alias")
        self.refused(self.prepare, "single-link")

    def test_snapshot_directory_mode_and_extra_files_refused(self):
        self.write_review(); self.prepare(); self.approve()
        self.snapshot.parent.chmod(0o750)
        self.refused(self.apply, "0700")
        self.snapshot.parent.chmod(0o700)
        extra = self.snapshot.parent / "extra.log"; extra.write_text("x"); extra.chmod(0o400)
        self.refused(self.apply, "unexpected")

    def test_snapshot_manifest_rewrite_refused_and_latches_successor(self):
        state_path = self.full()
        manifest = json.loads(self.snapshot.read_bytes())
        self.tamper(self.sgpu, b"forged evidence")
        manifest["files"][1]["sha256"] = recovery["digest"](b"forged evidence")
        manifest["files"][1]["size"] = len(b"forged evidence")
        self.tamper(self.snapshot, recovery["encode"](manifest))  # self-consistent forged snapshot
        recovery["snapshot_manifest"](self.snapshot)  # internally consistent ...
        health = guard["Health"](state_path, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()  # ... but not the snapshot the plan bound
        self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])

    def test_evidence_outside_snapshot_refused(self):
        self.write_review()
        raw = json.loads(self.evidence.read_bytes())
        raw["files"] = [{"path": str(self.log), "sha256": recovery["digest"](self.log.read_bytes())}]
        self.evidence.write_bytes(recovery["encode"](raw))
        self.refused(self.prepare, "not in the bound snapshot")
        self.write_evidence()
        review = json.loads(self.review.read_bytes())
        review["files"] = [{"path": str(self.gpu), "sha256": recovery["digest"](self.gpu.read_bytes())}]
        self.review.write_bytes(recovery["encode"](review))
        self.refused(self.prepare, "not in the bound snapshot")

    def test_missing_or_wrong_snapshot_path_refused(self):
        self.write_review()
        self.refused(lambda: recovery["prepare_cross_boot"](self.source, self.evidence, self.review, self.target,
                     self.slog, history=self.history(), classify=guard["problem"], boot=uuid(REAL), now=100),
                     "snapshot manifest required")
        link = self.root / "snaplink"; link.symlink_to(self.snapshot.parent, target_is_directory=True)
        self.refused(lambda: recovery["prepare_cross_boot"](self.source, self.evidence, self.review, self.target,
                     link / "SNAPSHOT.json", history=self.history(), classify=guard["problem"], boot=uuid(REAL),
                     now=100))

    def test_gpu_crash_and_journal_problems_still_stop_with_snapshot(self):
        for bad_reader in (lambda _: ([entry(26, REAL, 3003 * SEC, "NVRM: Xid (PCI:0000:01:00): 79", mono=900 * SEC)],
                                      cursor(26, REAL, 3003 * SEC)),
                           lambda _: ([entry(40, REAL, 3003 * SEC, mono=900 * SEC)], cursor(40, REAL, 3003 * SEC))):
            with self.subTest():
                self.tearDown(); self.setUp()
                state_path = self.full()
                health = guard["Health"](state_path, reader=bad_reader, require_existing=True, require_recovery=True)
                with self.assertRaises(RuntimeError):
                    health.check()
                self.assertTrue(recovery["document"](state_path.read_bytes())["stopped"])

    def test_cli_snapshot(self):
        out = self.root / "cli-snap"
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).with_name("health_recovery.py")),
                                 "snapshot", "--out", str(out), str(self.log), str(self.gpu)],
                                text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("SNAPSHOT ONLY", result.stdout)
        recovery["snapshot_manifest"](out / "SNAPSHOT.json")
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).with_name("health_recovery.py")),
                                 "snapshot", "--out", str(out), str(self.log)], text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 2)

    # --- guard resolution --------------------------------------------------
    def test_guard_follows_only_reserved_successor(self):
        self.assertEqual(guard["resolve_recovered"](self.source), (self.source, False))
        state_path = self.full()
        self.assertEqual(guard["resolve_recovered"](self.source), (state_path, True))

    def test_forged_reservation_to_bare_state_stops(self):
        bare = self.root / "forged"; bare.mkdir(mode=0o700)
        (bare / "state.json").write_text(json.dumps({"boot": uuid(REAL), "cursor": self.current[-1]["__CURSOR"],
                                                     "stopped": None}))
        marker = Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original)))
        marker.write_text(json.dumps({"directory": str(bare), "receiptSha256": "0" * 64}))
        active, followed = guard["resolve_recovered"](self.source)
        health = guard["Health"](active, reader=lambda c: ([], c), require_existing=True, require_recovery=followed)
        with self.assertRaisesRegex(RuntimeError, "without an audit chain"):
            health.check()
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_forged_reservation_with_copied_audit_stops(self):
        self.full()
        copy = self.root / "copy"; copy.mkdir(mode=0o700)
        for name in ("original-stop.json", "plan.json", "approval.json", "receipt.json", "state.json"):
            (copy / name).write_bytes((self.target / name).read_bytes())
        marker = Path(recovery["registry_path"](str(self.source), recovery["digest"](self.original)))
        marker.chmod(0o600); marker.write_text(json.dumps({"directory": str(copy)}))
        active, followed = guard["resolve_recovered"](self.source)
        health = guard["Health"](active, reader=lambda c: ([], c), require_existing=True, require_recovery=followed)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()

    def test_guard_cli_uses_audited_successor_and_keeps_stop(self):
        state_path = self.full()
        fake_bin = self.root / "bin"; fake_bin.mkdir()
        last = self.current[-1]
        wire = json.dumps(last) + "\n-- cursor: " + last["__CURSOR"] + "\n"
        journal = fake_bin / "journalctl"
        journal.write_text("#!/usr/bin/python3\nprint(" + repr(wire) + ",end='')\n"); journal.chmod(0o700)
        env = dict(os.environ, PATH=str(fake_bin) + ":" + os.environ["PATH"], PYTHONDONTWRITEBYTECODE="1")
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).with_name("system-health-guard.py")),
                                 "--state", str(self.source), "--timeout", "20", "--", "true"],
                                env=env, text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("original STOP retained", result.stdout)
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertIsNone(recovery["document"](state_path.read_bytes())["stopped"])

    def test_guard_cli_without_reservation_still_latched(self):
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).with_name("system-health-guard.py")),
                                 "--state", str(self.source), "--timeout", "20", "--", "true"],
                                text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 2)
        self.assertIn("latched STOP", result.stderr)
        self.assertEqual(self.source.read_bytes(), self.original)

    # --- chained recovery ----------------------------------------------------
    def chained_setup(self):
        """First recovery into fake boot PRIOR, which later stops on a reboot."""
        self.current, self.prior_current = [], None
        mid = [entry(20, PRIOR, 2000 * SEC, "Linux version fixture", mono=0), entry(21, PRIOR, 2001 * SEC, mono=10 * SEC)]
        first_history = FakeHistory([(PRIOR, mid)])
        self.write_review(history=first_history, boot=PRIOR)
        self.prepare(history=first_history, boot=PRIOR); self.approve()
        first = Path(recovery["apply"](self.plan_path, self.approval_path, classify=guard["problem"],
                                       boot=uuid(PRIOR), now=102, history=first_history))
        h = guard["Health"](first, reader=lambda c: ([], c), require_existing=True)
        with self.assertRaises(RuntimeError):
            h.stop("boot changed; review health before a new monitoring session")
        mid.append(entry(22, PRIOR, 2002 * SEC, mono=20 * SEC))
        current = [entry(23, REAL, 3000 * SEC, "Linux version fixture", mono=0), entry(24, REAL, 3001 * SEC, mono=SEC)]
        return first, FakeHistory([(PRIOR, mid), (REAL, current)])

    def chained_files(self, first):
        stopped = recovery["document"](first.read_bytes())
        # The first link's evidence/review stay bound to it; the new link
        # needs its own files.
        self.evidence, self.review = self.root / "evidence-2.json", self.root / "review-2.json"
        self.evidence.write_bytes(recovery["encode"]({
            "status": "PASS", "conclusion": "resolved", "explanation": "fixture reboot reviewed",
            "sourceStateSha256": recovery["digest"](first.read_bytes()),
            "stopSha256": recovery["digest"](stopped["stopped"].encode()),
            "files": [{"path": str(self.slog), "sha256": recovery["digest"](self.slog.read_bytes())}]}))

    def test_chained_recovery_preserves_prior_audit(self):
        first, history = self.chained_setup()
        self.chained_files(first)
        self.write_review(source_path=first, history=history)
        second_target = self.root / "successor-2"
        plan = recovery["prepare_cross_boot"](first, self.evidence, self.review, second_target, self.snapshot,
                                              history=history,
                                              classify=guard["problem"], boot=uuid(REAL), now=100)
        self.plan_path.write_bytes(recovery["encode"](plan)); self.approve()
        second = Path(recovery["apply"](self.plan_path, self.approval_path, classify=guard["problem"],
                                        boot=uuid(REAL), now=102, history=history))
        self.assertEqual(guard["resolve_recovered"](self.source), (second, True))
        health = guard["Health"](second, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        health.check()
        self.assertEqual(self.source.read_bytes(), self.original)
        # Tampering with the FIRST link invalidates the second successor.
        (self.target / "approval.json").chmod(0o600); (self.target / "approval.json").write_text("{}")
        health = guard["Health"](second, reader=lambda c: ([], c), require_existing=True, require_recovery=True)
        with self.assertRaisesRegex(RuntimeError, "recovery audit validation failed"):
            health.check()

    def test_chain_from_tampered_predecessor_refused(self):
        first, history = self.chained_setup()
        self.chained_files(first)
        self.write_review(source_path=first, history=history)
        (self.target / "receipt.json").chmod(0o600); (self.target / "receipt.json").write_text("{}")
        with self.assertRaises((RuntimeError, OSError, KeyError)):
            recovery["prepare_cross_boot"](first, self.evidence, self.review, self.root / "s2", self.snapshot,
                                           history=history,
                                           classify=guard["problem"], boot=uuid(REAL), now=100)

    def test_cli_history_and_prepare_never_apply(self):
        out = self.root / "draft.json"
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).with_name("health_recovery.py")),
                                 "inspect", "--source", str(self.source)], text=True, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 2)
        self.assertIn("cross-boot only", result.stdout)
        self.assertFalse(out.exists())
        self.assertEqual(self.source.read_bytes(), self.original)


if __name__ == "__main__":
    unittest.main()
