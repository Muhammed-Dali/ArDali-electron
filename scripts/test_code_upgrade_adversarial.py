#!/usr/bin/env python3
"""Independent adversarial tests for the code-upgrade lineage. Temp dirs only."""
import json
import os
from pathlib import Path
import runpy
import shutil
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from test_code_upgrade import Base, ChainIntegrationTests, NAMES, BOOT, ERRORS  # noqa: E402


def forge(case, old, new, *, upgrade_edit=None, name="forged", approval_extra=None, activated=1002, prepared=1000):
    """Hand-build a fully self-consistent upgrade dir (what a user-level writer could do)."""
    m = case.version(new)
    case.version(old)
    directory = case.root / name
    directory.mkdir(mode=0o700)
    (directory / "archive").mkdir(mode=0o700)
    for n in NAMES:
        (directory / "archive" / n).write_bytes((case.dirs[old] / n).read_bytes())
        os.chmod(directory / "archive" / n, 0o400)
    diff = b"forged diff\n"
    (directory / "diff.txt").write_bytes(diff)
    before, to = m["code_hashes"].__globals__["code_hashes"](), None
    fr = case.version(old)["code_hashes"]()
    to = case.version(new)["code_hashes"]()
    upgrade = {"schema": m["SCHEMA"], "action": "code-upgrade", "id": "ab" * 16, "preparedAt": prepared,
               "from": fr, "to": to, "archiveSha256": dict(fr), "diffSha256": m["digest"](diff), "reviewSha256": None}
    if upgrade_edit:
        upgrade_edit(upgrade)
    raw = m["encode"](upgrade)
    (directory / "upgrade.json").write_bytes(raw)
    approval = {"schema": m["SCHEMA"], "action": "approve-code-upgrade", "upgradeSha256": m["digest"](raw),
                "operator": "forger", "statement": m["CODE_UPGRADE_STATEMENT"], "approvedAt": 1001, "expiresAt": 2000}
    approval.update(approval_extra or {})
    araw = m["encode"](approval)
    (directory / "approval.json").write_bytes(araw)
    receipt = {"schema": m["SCHEMA"], "upgradeSha256": m["digest"](raw), "approvalSha256": m["digest"](araw),
               "activatedAt": activated, "from": upgrade["from"], "to": upgrade["to"]}
    (directory / "receipt.json").write_bytes(m["encode"](receipt))
    for n in ("diff.txt", "upgrade.json", "approval.json", "receipt.json"):
        os.chmod(directory / n, 0o400)
    return directory


class ForgeSanity(Base):
    def test_forge_helper_produces_a_valid_link(self):
        forge(self, 0, 1)
        self.assertTrue(self.ok(1, 0))  # KNOWN LIMIT: a user-level writer can forge a consistent chain


class ApprovalAttacks(Base):
    def test_statement_whitespace_variants(self):
        module = self.version(1)
        good = module["CODE_UPGRADE_STATEMENT"]
        for variant in (good + " ", " " + good, good + "\n", good.replace("; ", ";  "), good.upper(),
                        good.replace("this one", "this  one"), good + "​", good.replace("a", "а", 1)):
            with self.subTest(variant=repr(variant[-8:])):
                directory, _ = self.prepare(0, 1)
                self.refused(lambda: self.activate(directory, 1, statement=variant))
                self.assertFalse((directory / "receipt.json").exists())
                shutil.rmtree(directory)

    def test_approved_before_prepared(self):
        directory, _ = self.prepare(0, 1, now=1000)
        self.refused(lambda: self.activate(directory, 1, approvedAt=999, expiresAt=1500), "stale")

    def test_non_int_times(self):
        for extra in ({"approvedAt": 1001.0}, {"expiresAt": 2000.0}, {"approvedAt": "1001"}, {"expiresAt": None},
                      {"approvedAt": [1001]}, {"expiresAt": True}, {"approvedAt": 1e3}):
            with self.subTest(extra=extra):
                directory, _ = self.prepare(0, 1)
                self.refused(lambda: self.activate(directory, 1, **extra))
                shutil.rmtree(directory)

    def test_float_now_refused(self):
        directory, _ = self.prepare(0, 1)
        module = self.version(1)
        upgrade = json.loads((directory / "upgrade.json").read_bytes())
        approval = json.loads(self.approve(directory).read_bytes())
        self.refused(lambda: module["code_upgrade_approval_check"](approval, upgrade, module["digest"](
            (directory / "upgrade.json").read_bytes()), 1002.5))

    def test_boundaries(self):
        d1, _ = self.prepare(0, 1)
        self.refused(lambda: self.activate(d1, 1, now=2000))            # when == expiresAt
        d2, _ = self.prepare(0, 2)
        self.refused(lambda: self.activate(d2, 2, now=1000))            # before approvedAt
        d3, _ = self.prepare(0, 3)
        self.activate(d3, 3, now=1001, approvedAt=1001, expiresAt=1002)  # when == approvedAt, tight window ok

    def test_duplicate_json_keys_in_approval(self):
        directory, _ = self.prepare(0, 1)
        module = self.version(1)
        sha = module["digest"]((directory / "upgrade.json").read_bytes())
        raw = ('{"schema":"%s","action":"approve-code-upgrade","upgradeSha256":"%s","operator":"x","statement":"%s",'
               '"approvedAt":1001,"approvedAt":1001,"expiresAt":2000}' % (module["SCHEMA"], sha, module["CODE_UPGRADE_STATEMENT"])).encode()
        path = self.top / "dup.json"
        path.write_bytes(raw)
        self.refused(lambda: module["activate_code_upgrade"](directory, path, now=1002), "duplicate")

    def test_duplicate_json_keys_in_upgrade_json(self):
        directory = self.step(0, 1)
        self.tamper(directory / "upgrade.json", lambda b: b[:-2] + b',"preparedAt":1000}\n')
        self.assertFalse(self.ok(1, 0))

    def test_approval_group_world_writable_or_in_bad_dir(self):
        for mode in (0o620, 0o602, 0o666):
            directory, _ = self.prepare(0, 1 + mode)
            path = self.approve(directory)
            os.chmod(path, mode)
            self.refused(lambda: self.version(1 + mode)["activate_code_upgrade"](directory, path, now=1002))
        directory, _ = self.prepare(0, 40)
        path = self.approve(directory)
        evil = self.top / "gw"
        evil.mkdir()
        os.chmod(evil, 0o770)
        shutil.copy(path, evil / "a.json")
        self.refused(lambda: self.version(40)["activate_code_upgrade"](directory, evil / "a.json", now=1002))

    def test_approval_symlink_refused(self):
        directory, _ = self.prepare(0, 1)
        path = self.approve(directory)
        link = self.top / "link.json"
        os.symlink(path, link)
        self.refused(lambda: self.version(1)["activate_code_upgrade"](directory, link, now=1002))

    def test_approval_huge_or_garbage(self):
        directory, _ = self.prepare(0, 1)
        for payload in (b"x" * (9 * 1024 * 1024), b"\xff\xfe", b"[]", b"[" * 100000, b""):
            path = self.top / "g.json"
            if path.exists():
                os.chmod(path, 0o600)
            path.write_bytes(payload)
            self.refused(lambda: self.version(1)["activate_code_upgrade"](directory, path, now=1002))
        self.assertFalse((directory / "receipt.json").exists())

    def test_approval_for_other_upgrade_reused(self):
        a, _ = self.prepare(0, 1)
        b, _ = self.prepare(0, 2)
        path = self.approve(a)
        self.refused(lambda: self.version(2)["activate_code_upgrade"](b, path, now=1002), "different")


class RecordAttacks(Base):
    def test_receipt_edited_after_activation(self):
        d = self.step(0, 1)
        self.assertTrue(self.ok(1, 0))
        for old, new in ((b'"upgradeSha256":"', b'"upgradeSha256":"0'), (b'"approvalSha256":"', b'"approvalSha256":"0'),
                         (b'"activatedAt":1002', b'"activatedAt":1001.0')):
            with self.subTest(old=old):
                original = (d / "receipt.json").read_bytes()
                self.tamper(d / "receipt.json", lambda b: b.replace(old, new))
                self.assertFalse(self.ok(1, 0))
                self.tamper(d / "receipt.json", lambda b: original)
        self.assertTrue(self.ok(1, 0))

    def test_receipt_swapped_from_other_upgrade(self):
        d1 = self.step(0, 1)
        d2 = self.step(1, 2)
        r1, r2 = (d1 / "receipt.json").read_bytes(), (d2 / "receipt.json").read_bytes()
        self.tamper(d1 / "receipt.json", lambda b: r2)
        self.assertFalse(self.ok(2, 0))
        self.tamper(d1 / "receipt.json", lambda b: r1)
        self.tamper(d2 / "receipt.json", lambda b: r1)
        self.assertFalse(self.ok(2, 1))

    def test_archive_replaced_by_symlink_to_real_file(self):
        d = self.step(0, 1)
        target = self.top / "real-copy.py"
        shutil.copy(d / "archive" / "health_recovery.py", target)
        os.chmod(target, 0o400)
        os.chmod(d / "archive", 0o700)
        (d / "archive" / "health_recovery.py").unlink()
        os.symlink(target, d / "archive" / "health_recovery.py")
        self.assertFalse(self.ok(1, 0))
        os.chmod(d / "archive", 0o700)

    def test_archive_dir_is_symlink(self):
        d = self.step(0, 1)
        copy = self.top / "archive-copy"
        shutil.copytree(d / "archive", copy)
        os.chmod(copy, 0o700)
        shutil.rmtree(d / "archive")
        os.symlink(copy, d / "archive")
        self.assertFalse(self.ok(1, 0))

    def test_upgrade_dir_itself_symlink_or_stray_root_entries(self):
        d = self.step(0, 1)
        away = self.top / "away"
        shutil.move(str(d), str(away))
        os.symlink(away, d)
        self.assertFalse(self.ok(1, 0))  # a symlinked directory supplies no link
        os.unlink(d)
        shutil.move(str(away), str(d))
        (self.root / "stray.txt").write_text("x")
        os.symlink(self.top, self.root / "stray-dir-link")
        self.assertTrue(self.ok(1, 0))   # stray entries are ignored, never create a link

    def test_hard_linked_archive_and_approval(self):
        d = self.step(0, 1)
        os.link(d / "archive" / "system-health-guard.py", self.top / "alias1")
        self.assertFalse(self.ok(1, 0))
        os.unlink(self.top / "alias1")
        self.assertTrue(self.ok(1, 0))
        os.link(d / "approval.json", self.top / "alias2")
        self.assertFalse(self.ok(1, 0))

    def test_dir_modes(self):
        d = self.step(0, 1)
        for path in (d, d / "archive"):
            os.chmod(path, 0o750)
            self.assertFalse(self.ok(1, 0))
            os.chmod(path, 0o700)
        os.chmod(d / "archive", 0o500)
        self.assertFalse(self.ok(1, 0))
        os.chmod(d / "archive", 0o700)
        self.assertTrue(self.ok(1, 0))

    def test_huge_diff(self):
        d = self.step(0, 1)
        self.tamper(d / "diff.txt", lambda b: b + b"x" * (9 * 1024 * 1024))
        self.assertFalse(self.ok(1, 0))

    def test_deeply_nested_and_garbage_json(self):
        d = self.step(0, 1)
        for payload in (b"[" * 200000, b"\xff\xfe\x00", b"null", b"{}", b'{"a":' * 5000):
            original = (d / "upgrade.json").read_bytes()
            self.tamper(d / "upgrade.json", lambda b: payload)
            self.assertFalse(self.ok(1, 0))
            self.tamper(d / "upgrade.json", lambda b: original)
        self.assertTrue(self.ok(1, 0))

    def test_extra_or_missing_fields_and_types(self):
        for edit in (lambda u: u.update(extra=1), lambda u: u.pop("reviewSha256"), lambda u: u.update(id="zz"),
                     lambda u: u.update(id="AB" * 16), lambda u: u.update(preparedAt=1000.0),
                     lambda u: u.update(preparedAt=True), lambda u: u.update(schema="x"),
                     lambda u: u.update(action="approve-code-upgrade"), lambda u: u.update(reviewSha256="abc"),
                     lambda u: u.update(diffSha256=u["diffSha256"].upper())):
            with self.subTest():
                case_dir = forge(self, 0, 1, upgrade_edit=edit, name="f%d" % self.counter)
                self.counter += 1
                self.assertFalse(self.ok(1, 0))
                shutil.rmtree(case_dir)

    def test_to_equals_from(self):
        forge(self, 0, 1, upgrade_edit=lambda u: u.update({"to": dict(u["from"])}))
        self.assertFalse(self.ok(1, 0))

    def test_to_hashes_of_nonexistent_files(self):
        fake = {n: "f" * 64 for n in NAMES}
        forge(self, 0, 1, upgrade_edit=lambda u: u.update({"to": fake}))
        self.assertFalse(self.ok(1, 0))
        self.assertTrue(self.ok(1, 1))  # running code needs no lineage

    def test_to_hash_of_other_real_version_midchain(self):
        forge(self, 0, 1, name="a")
        self.assertFalse(self.ok(2, 0))    # chain ends at 1, running 2
        self.assertTrue(self.ok(1, 0))

    def test_invalid_sibling_cannot_create_a_link(self):
        d, _ = self.prepare(0, 1)                         # prepared only: no approval, no receipt
        self.assertFalse(self.ok(1, 0))
        forge(self, 0, 1, approval_extra={"statement": "bad"}, name="badapproval")
        self.assertFalse(self.ok(1, 0))
        forge(self, 0, 1, activated=99999, name="late")
        self.assertFalse(self.ok(1, 0))

    def test_invalid_sibling_does_not_block_or_add(self):
        good = self.step(0, 1)
        forge(self, 0, 1, approval_extra={"statement": "bad"}, name="badsibling")
        self.assertTrue(self.ok(1, 0))   # invalid ignored: the single valid link still works
        os.chmod(self.root / "badsibling", 0o755)
        self.assertTrue(self.ok(1, 0))
        # but a second VALID sibling must kill it
        forge(self, 0, 1, name="validsibling")
        self.assertFalse(self.ok(1, 0))
        self.assertTrue(good.exists())

    def test_copied_activated_dir_is_two_matches(self):
        d = self.step(0, 1)
        shutil.copytree(d, self.root / "copy")
        os.chmod(self.root / "copy", 0o700)
        self.assertFalse(self.ok(1, 0))

    def test_root_is_symlink(self):
        self.step(0, 1)
        real = self.top / "realroot"
        self.root.rename(real)
        os.symlink(real, self.root)
        self.assertFalse(self.ok(1, 0))
        d, _ = (None, None)
        self.refused(lambda: self.version(2)["prepare_code_upgrade"](self.dirs[1], self.root / "n", now=1000))

    def test_root_permissions(self):
        self.step(0, 1)
        os.chmod(self.root, 0o770)
        self.assertFalse(self.ok(1, 0))
        os.chmod(self.root, 0o700)
        self.assertTrue(self.ok(1, 0))

    def test_root_missing(self):
        self.version(1)
        shutil.rmtree(self.root)
        self.assertFalse(self.ok(1, 0))

    def test_ok_does_not_accept_garbage_hashes(self):
        self.step(0, 1)
        module = self.version(1)
        for value in (None, {}, [], "x", {n: "f" * 64 for n in NAMES[:1]}, {n: "F" * 64 for n in NAMES},
                      {**module["code_hashes"](), "extra": "f" * 64}, {n: 5 for n in NAMES}):
            self.assertFalse(module["code_lineage_ok"](value), value)

    def test_prepare_rejects_symlinked_sources(self):
        self.version(1)
        d = self.top / "fromsym"
        d.mkdir(mode=0o700)
        shutil.copy(self.dirs[0 if 0 in self.dirs else 1] / NAMES[0], d / NAMES[0])
        self.version(0)
        shutil.copy(self.dirs[0] / NAMES[0], d / NAMES[0])
        os.symlink(self.dirs[0] / NAMES[1], d / NAMES[1])
        self.refused(lambda: self.version(1)["prepare_code_upgrade"](d, self.root / "p", now=1000))
        self.assertFalse((self.root / "p").exists())
        link = self.top / "fromlink"
        os.symlink(self.dirs[0], link)
        self.refused(lambda: self.version(1)["prepare_code_upgrade"](link, self.root / "p2", now=1000))

    def test_prepare_does_not_leave_partial_dir_on_missing_review(self):
        self.version(0)
        self.refused(lambda: self.version(1)["prepare_code_upgrade"](self.dirs[0], self.root / "pr", self.top / "none.md", now=1000))

    def test_cli_refusal_exit_code(self):
        module = self.version(1)
        self.version(0)
        module["main"].__globals__["CODE_UPGRADE_ROOT"] = self.root
        argv = sys.argv
        try:
            sys.argv = ["x", "activate-code-upgrade", "--upgrade", str(self.root / "nonexistent"), "--approval", "/nonexistent"]
            self.assertEqual(module["main"](), 2)
            sys.argv = ["x", "prepare-code-upgrade", "--from-dir", str(self.dirs[1]), "--out", str(self.root / "same")]
            self.assertEqual(module["main"](), 2)  # from == to
        finally:
            sys.argv = argv


class StrictAndChain(ChainIntegrationTests):
    def test_check_plan_modes(self):
        old, new = self.version(0), self.version(1)
        self.step(0, 1)
        plan = {"schema": new["SCHEMA"], "codeHashes": old["code_hashes"](), "mode": "bogus"}
        self.refused(lambda: new["check_plan"](plan, BOOT, strict=True), "code/schema changed")
        self.refused(lambda: new["check_plan"](plan, BOOT), "unknown recovery mode")  # got past the code gate
        self.refused(lambda: new["check_plan"](dict(plan, codeHashes={"x": 1}), BOOT), "code/schema changed")
        self.refused(lambda: new["check_plan"](dict(plan, schema="y", codeHashes=new["code_hashes"]()), BOOT), "code/schema changed")

    def test_new_plan_prepared_by_new_code_applies_and_validates_after_second_upgrade(self):
        self.step(0, 1)
        new, newer = self.version(1), self.version(2)
        self.fixture(new)
        plan_path, approval_path, classify = self.plan_and_approval(new, self.top / "succ-new")
        state_path = Path(new["apply"](plan_path, approval_path, reader=self.reader, classify=classify, boot=BOOT, now=102))
        state = new["document"](state_path.read_bytes())
        new["validate_successor"](state_path, state)
        self.refused(lambda: newer["validate_successor"](state_path, state), "code/schema changed")
        self.step(1, 2)
        newer["validate_successor"](state_path, state)
        self.version(0)["code_hashes"]()  # old code untouched

    def test_downgrade_never_validates(self):
        old = self.version(0)
        self.step(0, 1)
        self.fixture(self.version(1))
        plan_path, approval_path, classify = self.plan_and_approval(self.version(1), self.top / "succ-dg")
        state_path = Path(self.version(1)["apply"](plan_path, approval_path, reader=self.reader, classify=classify,
                                                   boot=BOOT, now=102))
        state = old["document"](state_path.read_bytes())
        self.refused(lambda: old["validate_successor"](state_path, state), "code/schema changed")

    def test_historic_plan_after_receipt_removed(self):
        old, new = self.version(0), self.version(1)
        self.fixture(old)
        plan_path, approval_path, classify = self.plan_and_approval(old, self.top / "succ-rm")
        state_path = Path(old["apply"](plan_path, approval_path, reader=self.reader, classify=classify, boot=BOOT, now=102))
        state = old["document"](state_path.read_bytes())
        d = self.step(0, 1)
        new["validate_successor"](state_path, state)
        os.chmod(d, 0o700)
        os.unlink(d / "receipt.json")
        self.refused(lambda: new["validate_successor"](state_path, state), "code/schema changed")


class GpuRuleNotWeakened(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.guard = runpy.run_path(str(HERE / "system-health-guard.py"))

    def entry(self, message, priority="3", transport="kernel", **extra):
        e = {"MESSAGE": message, "PRIORITY": priority, "_TRANSPORT": transport, "__CURSOR": "c"}
        e.update(extra)
        return e

    TIMING = ("i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=100 end=101) "
              "time 400 us, min 2000, max 2100, scanline start 10, end 20")

    def test_exact_timing_is_not_a_problem(self):
        self.assertIsNone(self.guard["problem"](self.entry(self.TIMING)))

    def test_hard_failures_still_stop(self):
        for message in ("i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85fffffc, in Xorg [1234]",
                        "i915 0000:00:02.0: [drm] *ERROR* Resetting rcs0 for hang on rcs0",
                        "i915 0000:00:02.0: [drm] *ERROR* GPU HANG: ecode 9:0:0",
                        "Xorg[1234]: segfault at 0 ip 0000 sp 0000 error 4 in libc.so",
                        "Out of memory: Killed process 4242 (firefox)",
                        "traps: foo[1] general protection fault ip:1 sp:2 error:0",
                        "NVRM: Xid (PCI:0000:01:00): 79, GPU has fallen off the bus",
                        "amdgpu 0000:03:00.0: amdgpu: ring gfx timeout",
                        "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=100 end=102) "
                        "time 400 us, min 2000, max 2100, scanline start 10, end 20",       # two frames late
                        self.TIMING.replace("time 400", "time 20001"),                       # over bound
                        self.TIMING.replace("0000:00:02.0", "0000:00:03.0"),                 # other device
                        self.TIMING.replace("min 2000, max 2100", "min 0, max 0"),
                        self.TIMING + " GPU HANG",
                        self.TIMING + "\nGPU HANG: ecode",
                        "x" + self.TIMING,
                        self.TIMING.replace("*ERROR*", "*WARNING*")):
            with self.subTest(message=message[:70]):
                self.assertTrue(self.guard["problem"](self.entry(message)), message)

    def test_timing_text_from_wrong_source_or_priority_stops(self):
        self.assertTrue(self.guard["problem"](self.entry(self.TIMING, priority="4")))
        self.assertTrue(self.guard["problem"](self.entry(self.TIMING, priority="2")))
        # Non-kernel transport: problem() never judged userspace text as a kernel problem (unchanged baseline);
        # the timing exemption must not change that either way.
        self.assertEqual(self.guard["problem"](self.entry(self.TIMING, transport="journal")),
                         self.guard["problem"](self.entry("plain text", transport="journal")))

    def test_coredump_and_compositor_still_stop(self):
        self.assertTrue(self.guard["problem"](self.entry("Process 1 (x) of user 1000 dumped core", priority="6",
                                                          transport="journal", SYSLOG_IDENTIFIER="systemd-coredump")))

    def run_check(self, entries, **kw):
        import tempfile
        with tempfile.TemporaryDirectory() as t:
            path = Path(t) / "s.json"
            path.write_text(json.dumps({"cursor": "c0", "stopped": None,
                                        "boot": Path("/proc/sys/kernel/random/boot_id").read_text().strip()}))
            health = self.guard["Health"](path, reader=lambda cursor=None: (entries, "c9"))
            try:
                health.check()
                return None, json.loads(path.read_text())
            except RuntimeError as error:
                return str(error), json.loads(path.read_text())

    def test_health_check_stops_on_hang_batch_even_with_timing(self):
        for hard in ("i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:0", "Out of memory: Killed process 1 (x)",
                     "foo[1]: segfault at 0 ip 0 sp 0 error 4 in x"):
            stop, state = self.run_check([self.entry(self.TIMING), self.entry(hard, __CURSOR="d")])
            self.assertTrue(stop, hard)
            self.assertTrue(state["stopped"])

    def test_health_check_records_two_but_stops_on_third(self):
        base = 1_700_000_000_000_000
        mk = lambda n: self.entry(self.TIMING, __CURSOR="c%d" % n, __REALTIME_TIMESTAMP=str(base + n * 100_000_000))
        self.assertIsNone(self.run_check([mk(0), mk(1)])[0])
        stop, _ = self.run_check([mk(0), mk(1), mk(2)])
        self.assertIn("repeated i915", stop)
        stop, _ = self.run_check([mk(0), mk(1), mk(5)])   # 0 and 100 s and 500 s: still inside 600 s window
        self.assertIn("repeated i915", stop)

    def test_health_check_stops_when_timestamp_missing_or_forged_text(self):
        three = [self.entry(self.TIMING, __CURSOR="c%d" % i) for i in range(3)]  # no timestamp -> all 'now'
        self.assertIn("repeated i915", self.run_check(three)[0])
        bad = [self.entry(self.TIMING, __CURSOR="c%d" % i, __REALTIME_TIMESTAMP="x") for i in range(3)]
        self.assertIn("repeated i915", self.run_check(bad)[0])

    def test_unicode_digits_are_not_a_timing_record(self):
        # Fable fix: the form is ASCII-only ([0-9], re.ASCII); exotic digits are not the kernel's form and STOP.
        message = self.TIMING.replace("start=100 end=101", "start=١٠٠ end=١٠١")
        self.assertIsNone(self.guard["display_timing_event"](self.entry(message)))
        self.assertEqual(self.guard["problem"](self.entry(message)), message)


if __name__ == "__main__":
    unittest.main()
