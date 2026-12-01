#!/usr/bin/env python3
"""Code-upgrade lineage tests: temporary directories only; no real journal/state/GPU.

Each "code version" is a private copy of the two scripts with a trailing comment,
loaded with runpy, so code_hashes()/lineage run against genuinely different bytes.
"""
import os
from pathlib import Path
import runpy
import shutil
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
NAMES = ("system-health-guard.py", "health_recovery.py")
BOOT = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
STREAM = "a" * 32
ERRORS = (RuntimeError, OSError, ValueError, KeyError, TypeError)


def cursor(number):
    return "s=" + STREAM + ";i=" + format(number, "x") + ";b=" + BOOT.replace("-", "")


class Base(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.top = Path(self.temp.name)
        self.root = self.top / "upgrades"
        self.root.mkdir(mode=0o700)
        self.modules, self.dirs = {}, {}
        self.counter = 0

    def tearDown(self):
        self.temp.cleanup()

    def version(self, number):
        if number not in self.modules:
            directory = self.top / ("v%d" % number)
            directory.mkdir(mode=0o700)
            for name in NAMES:
                data = (HERE / name).read_bytes()
                if name == "health_recovery.py":
                    data += ("\n# code version %d\n" % number).encode()
                (directory / name).write_bytes(data)
            module = runpy.run_path(str(directory / "health_recovery.py"))
            module["code_lineage_ok"].__globals__["CODE_UPGRADE_ROOT"] = self.root
            # Since the 2026-11-27 durable store, lineage also scans STORE_ROOT/upgrades
            # (getpwuid home). Point it at a private, absent store so these synthetic
            # versions never see (or, under Landlock, try to open) the operator's store.
            module["code_lineage_ok"].__globals__["STORE_ROOT"] = self.top / "no-operator-store"
            self.dirs[number], self.modules[number] = directory, module
        return self.modules[number]

    def prepare(self, old, new, review=None, now=1000, name=None):
        self.counter += 1
        out = self.root / (name or "u%d" % self.counter)
        self.version(old)
        directory, sha = self.version(new)["prepare_code_upgrade"](self.dirs[old], out, review, now=now)
        return Path(directory), sha

    def approve(self, directory, **extra):
        module = next(iter(self.modules.values()))
        approval = {"schema": module["SCHEMA"], "action": "approve-code-upgrade",
                    "upgradeSha256": module["digest"]((Path(directory) / "upgrade.json").read_bytes()),
                    "operator": "unit-test fixture operator (not a real approval)",
                    "statement": module["CODE_UPGRADE_STATEMENT"], "approvedAt": 1001, "expiresAt": 2000}
        approval.update(extra)
        path = self.top / ("approval-%d.json" % self.counter)
        self.counter += 1
        path.write_bytes(module["encode"](approval))
        return path

    def activate(self, directory, running, now=1002, **extra):
        return self.version(running)["activate_code_upgrade"](directory, self.approve(directory, **extra), now=now)

    def step(self, old, new, **kw):
        directory, _ = self.prepare(old, new)
        self.activate(directory, new, **kw)
        return directory

    def ok(self, running, hashes_of):
        return self.version(running)["code_lineage_ok"](self.version(hashes_of)["code_hashes"]())

    def refused(self, action, text=None):
        with self.assertRaises(ERRORS) as caught:
            action()
        if text:
            self.assertIn(text, str(caught.exception))

    @staticmethod
    def tamper(path, change):
        os.chmod(path, 0o600)
        Path(path).write_bytes(change(Path(path).read_bytes()))
        os.chmod(path, 0o400)


class LineageTests(Base):
    def test_current_code_needs_no_upgrade(self):
        self.assertTrue(self.ok(0, 0))

    def test_no_upgrade_means_old_hashes_rejected(self):
        self.assertFalse(self.ok(1, 0))

    def test_one_step(self):
        directory = self.step(0, 1)
        self.assertTrue(self.ok(1, 0))
        self.assertTrue(self.ok(1, 1))
        self.assertFalse(self.ok(0, 1))  # no downgrade path
        for name in ("upgrade.json", "approval.json", "receipt.json", "diff.txt", "archive/health_recovery.py"):
            self.assertEqual((directory / name).stat().st_mode & 0o777, 0o400, name)
        self.assertIn("code version 1", (directory / "diff.txt").read_text())

    def test_two_steps(self):
        self.step(0, 1)
        self.step(1, 2)
        self.assertTrue(self.ok(2, 0))
        self.assertTrue(self.ok(2, 1))

    def test_eight_steps_ok_nine_fail(self):
        for number in range(8):
            self.step(number, number + 1)
        self.assertTrue(self.ok(8, 0))
        self.step(8, 9)
        self.assertFalse(self.ok(9, 0))
        self.assertTrue(self.ok(9, 1))

    def test_review_copy_bound(self):
        review = self.top / "review.md"
        review.write_text("operator review\n")
        directory, _ = self.prepare(0, 1, review=review)
        self.activate(directory, 1)
        self.assertTrue(self.ok(1, 0))
        self.tamper(directory / "review.md", lambda b: b + b"x")
        self.assertFalse(self.ok(1, 0))

    def test_prepare_never_writes_approval_or_receipt(self):
        directory, _ = self.prepare(0, 1)
        self.assertEqual({p.name for p in directory.iterdir()}, {"archive", "diff.txt", "upgrade.json"})
        self.assertFalse(self.ok(1, 0))

    def test_lineage_validation_never_writes(self):
        self.step(0, 1)
        before = sorted((str(p), p.stat().st_mtime_ns) for p in self.root.rglob("*"))
        self.assertTrue(self.ok(1, 0))
        self.assertFalse(self.ok(1, 5))
        self.assertEqual(before, sorted((str(p), p.stat().st_mtime_ns) for p in self.root.rglob("*")))


class NegativeTests(Base):
    def setUp(self):
        super().setUp()
        self.directory = self.step(0, 1)
        self.assertTrue(self.ok(1, 0))

    def test_tampered_archive(self):
        self.tamper(self.directory / "archive" / "health_recovery.py", lambda b: b + b"\n")
        self.assertFalse(self.ok(1, 0))

    def test_tampered_diff(self):
        self.tamper(self.directory / "diff.txt", lambda b: b + b"\n")
        self.assertFalse(self.ok(1, 0))

    def test_tampered_upgrade_json(self):
        self.tamper(self.directory / "upgrade.json", lambda b: b.replace(b'"preparedAt":1000', b'"preparedAt":999'))
        self.assertFalse(self.ok(1, 0))

    def test_tampered_receipt_or_approval(self):
        self.tamper(self.directory / "receipt.json", lambda b: b.replace(b'"activatedAt":1002', b'"activatedAt":9999'))
        self.assertFalse(self.ok(1, 0))  # outside the approval window
        self.tamper(self.directory / "receipt.json", lambda b: b.replace(b'"activatedAt":9999', b'"activatedAt":1002'))
        self.assertTrue(self.ok(1, 0))
        self.tamper(self.directory / "approval.json", lambda b: b.replace(b'"approvedAt":1001', b'"approvedAt":1000'))
        self.assertFalse(self.ok(1, 0))  # receipt binds the approval bytes

    def test_receipt_missing(self):
        os.chmod(self.directory, 0o700)
        (self.directory / "receipt.json").unlink()
        self.assertFalse(self.ok(1, 0))

    def test_approval_missing(self):
        os.chmod(self.directory, 0o700)
        (self.directory / "receipt.json").unlink()
        (self.directory / "approval.json").unlink()
        self.assertFalse(self.ok(1, 0))

    def test_extra_file(self):
        (self.directory / "extra.txt").write_bytes(b"x")
        self.assertFalse(self.ok(1, 0))

    def test_symlinked_record(self):
        target = self.top / "copy.json"
        shutil.copy(self.directory / "upgrade.json", target)
        os.chmod(target, 0o400)
        os.chmod(self.directory, 0o700)
        (self.directory / "upgrade.json").unlink()
        os.symlink(target, self.directory / "upgrade.json")
        self.assertFalse(self.ok(1, 0))

    def test_hard_linked_record(self):
        os.link(self.directory / "diff.txt", self.top / "alias.txt")
        self.assertFalse(self.ok(1, 0))

    def test_group_or_world_writable(self):
        for mode in (0o420, 0o402, 0o444, 0o600):
            with self.subTest(mode=oct(mode)):
                os.chmod(self.directory / "diff.txt", mode)
                self.assertFalse(self.ok(1, 0))
        os.chmod(self.directory / "diff.txt", 0o400)
        self.assertTrue(self.ok(1, 0))
        os.chmod(self.directory, 0o720)
        self.assertFalse(self.ok(1, 0))

    def test_upgrade_dir_outside_root(self):
        elsewhere = self.top / "elsewhere"
        shutil.copytree(self.directory, elsewhere)
        module = self.version(1)
        self.refused(lambda: module["read_code_upgrade"](elsewhere))
        self.refused(lambda: self.version(2)["prepare_code_upgrade"](self.dirs[1], self.top / "new-upgrade", now=1000))

    def test_wrong_approval_fields(self):
        for number, extra in enumerate(({"statement": "yes"}, {"upgradeSha256": "0" * 64}, {"operator": ""},
                                        {"operator": "  "}, {"expiresAt": 1002}, {"approvedAt": 1003},
                                        {"approvedAt": 999}, {"expiresAt": 9999}, {"approvedAt": True},
                                        {"action": "approve-recovery"}, {"extra": 1})):
            with self.subTest(extra=extra):
                directory, _ = self.prepare(1, 2 + number)
                self.refused(lambda: self.activate(directory, 2 + number, **extra))
                self.assertFalse((directory / "receipt.json").exists())

    def test_approval_window_over_one_hour(self):
        directory, _ = self.prepare(1, 2)
        self.refused(lambda: self.activate(directory, 2, expiresAt=1001 + 3601))
        late, _ = self.prepare(1, 3, now=1000)
        self.refused(lambda: self.activate(late, 3, approvedAt=4601, expiresAt=5000, now=4602), "stale")

    def test_activate_requires_target_code(self):
        directory, _ = self.prepare(1, 2)
        self.refused(lambda: self.activate(directory, 1), "not the upgrade target")
        self.refused(lambda: self.activate(directory, 3), "not the upgrade target")

    def test_activate_twice(self):
        directory, _ = self.prepare(1, 2)
        self.activate(directory, 2)
        self.refused(lambda: self.activate(directory, 2))

    def test_activate_refuses_fork(self):
        directory, _ = self.prepare(0, 2)
        self.refused(lambda: self.activate(directory, 2), "no forks")
        self.assertFalse((directory / "receipt.json").exists())

    def test_fork_in_lineage(self):
        self.step(1, 2)
        directory, _ = self.prepare(1, 3)
        module = self.version(3)
        original = module["activate_code_upgrade"].__globals__["_upgrade_directories"]
        module["activate_code_upgrade"].__globals__["_upgrade_directories"] = lambda: []
        try:
            self.activate(directory, 3)  # forged past the activation guard
        finally:
            module["activate_code_upgrade"].__globals__["_upgrade_directories"] = original
        self.assertFalse(self.ok(3, 0))
        self.assertFalse(self.ok(2, 0))

    def test_cycle(self):
        self.step(1, 0, now=1002)
        self.assertFalse(self.ok(2, 0))
        self.assertFalse(self.ok(2, 1))

    def test_chain_not_ending_at_current(self):
        self.assertFalse(self.ok(2, 0))

    def test_prepare_same_code_or_existing_dir(self):
        self.refused(lambda: self.prepare(1, 1), "unchanged")
        self.refused(lambda: self.prepare(0, 1, name="u1"), "new")

    def test_prepare_refuses_missing_from_files(self):
        empty = self.top / "empty"
        empty.mkdir(mode=0o700)
        self.refused(lambda: self.version(2)["prepare_code_upgrade"](empty, self.root / "uX", now=1000))


class ChainIntegrationTests(Base):
    """A real same-boot recovery prepared by old code survives one approved upgrade."""

    def fixture(self, module):
        self.source = self.top / "original.json"
        self.source.write_bytes(module["encode"]({"boot": BOOT, "cursor": cursor(0), "stopped": "fixture SIGSEGV"}))
        self.original = self.source.read_bytes()
        log = self.top / "regression.log"
        log.write_text("fixture corrected; regression PASS\n")
        self.evidence = self.top / "evidence.json"
        self.evidence.write_bytes(module["encode"]({
            "status": "PASS", "conclusion": "resolved", "explanation": "fixture correction reviewed",
            "sourceStateSha256": module["digest"](self.original), "stopSha256": module["digest"](b"fixture SIGSEGV"),
            "files": [{"path": str(log), "sha256": module["digest"](log.read_bytes())}]}))
        self.entries = [{"__CURSOR": cursor(1), "MESSAGE": "ordinary", "_BOOT_ID": BOOT.replace("-", ""),
                         "_TRANSPORT": "kernel", "PRIORITY": "6"}]

    def reader(self, _cursor):
        return self.entries, self.entries[-1]["__CURSOR"]

    def plan_and_approval(self, module, target):
        classify = module["guard_module"]()["problem"]
        plan = module["prepare"](self.source, self.evidence, target, reader=self.reader, classify=classify,
                                 boot=BOOT, now=100)
        plan_path, approval_path = self.top / "plan.json", self.top / "recovery-approval.json"
        plan_path.write_bytes(module["encode"](plan))
        approval_path.write_bytes(module["encode"]({
            "schema": module["SCHEMA"], "action": "approve-recovery",
            "planSha256": module["digest"](plan_path.read_bytes()), "operator": "unit-test fixture operator",
            "statement": module["APPROVAL_STATEMENT"], "approvedAt": 101, "expiresAt": 200}))
        return plan_path, approval_path, classify

    def test_old_successor_validates_after_upgrade_only(self):
        old, new = self.version(0), self.version(1)
        self.fixture(old)
        plan_path, approval_path, classify = self.plan_and_approval(old, self.top / "successor")
        state_path = Path(old["apply"](plan_path, approval_path, reader=self.reader, classify=classify,
                                       boot=BOOT, now=102))
        state = old["document"](state_path.read_bytes())
        old["validate_successor"](state_path, state)
        self.refused(lambda: new["validate_successor"](state_path, state), "code/schema changed")
        self.step(0, 1)
        new["validate_successor"](state_path, state)

    def test_strict_apply_of_old_plan_refused_even_with_upgrade(self):
        old, new = self.version(0), self.version(1)
        self.fixture(old)
        plan_path, approval_path, classify = self.plan_and_approval(old, self.top / "successor2")
        self.step(0, 1)
        self.refused(lambda: new["apply"](plan_path, approval_path, reader=self.reader, classify=classify,
                                          boot=BOOT, now=102), "code/schema changed")
        self.assertFalse((self.top / "successor2").exists())

    def test_tampered_upgrade_breaks_old_successor(self):
        old, new = self.version(0), self.version(1)
        self.fixture(old)
        plan_path, approval_path, classify = self.plan_and_approval(old, self.top / "successor3")
        state_path = Path(old["apply"](plan_path, approval_path, reader=self.reader, classify=classify,
                                       boot=BOOT, now=102))
        state = old["document"](state_path.read_bytes())
        directory = self.step(0, 1)
        self.tamper(directory / "archive" / "system-health-guard.py", lambda b: b + b"#")
        self.refused(lambda: new["validate_successor"](state_path, state), "code/schema changed")


if __name__ == "__main__":
    unittest.main()
