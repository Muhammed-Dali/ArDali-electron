#!/usr/bin/env python3
"""The guard follows every chain recovery can create, and recovery refuses one it cannot.
Synthetic chains in temporary directories only."""
import hashlib
import json
from pathlib import Path
import runpy
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
guard = runpy.run_path(str(HERE / "system-health-guard.py"))
recovery = runpy.run_path(str(HERE / "health_recovery.py"))
LIMIT = guard["RECOVERY_CHAIN_LINKS_MAX"]


def build_chain(root, links):
    """Original latched STOP + `links` latched successors, as the guard and recovery read them."""
    root = Path(root)
    original = root / "system-health-guard.json"
    state = {"cursor": "c0", "stopped": "original STOP", "boot": "b0"}
    raw = json.dumps(state).encode()
    original.write_bytes(raw)
    path = original
    for n in range(1, links + 1):
        target = root / ("link-%02d" % n)
        target.mkdir()
        (target / "original-stop.json").write_bytes(raw)
        marker = path.with_name(path.name + ".recovery-" + hashlib.sha256(raw).hexdigest() + ".json")
        marker.write_text(json.dumps({"directory": str(target), "receiptSha256": "0" * 64}))
        state = {"boot": "b%d" % n, "cursor": "c%d" % n, "stopped": "latched %d" % n,
                 "recovery": {"directory": str(target), "receiptSha256": "0" * 64}}
        raw = json.dumps(state).encode()
        path = target / "state.json"
        path.write_bytes(raw)
    return original, path, state


class ChainLimitTests(unittest.TestCase):
    def test_limits_are_one_number(self):
        self.assertEqual(recovery["MAX_CHAIN"], LIMIT)
        self.assertEqual(LIMIT, 31)

    def test_guard_follows_nine_links_today_s_real_case(self):
        with tempfile.TemporaryDirectory() as d:
            original, last, _ = build_chain(d, 9)
            active, followed = guard["resolve_recovered"](original)
            self.assertTrue(followed)
            self.assertEqual(Path(active), last)

    def test_guard_follows_the_maximum(self):
        with tempfile.TemporaryDirectory() as d:
            original, last, _ = build_chain(d, LIMIT)
            self.assertEqual(Path(guard["resolve_recovered"](original)[0]), last)

    def test_guard_refuses_beyond_the_maximum(self):
        with tempfile.TemporaryDirectory() as d:
            original, _, _ = build_chain(d, LIMIT + 1)
            with self.assertRaisesRegex(RuntimeError, "recovery chain too long"):
                guard["resolve_recovered"](original)

    def test_chain_links_counts_every_successor(self):
        for links in (0, 1, 9, LIMIT):
            with tempfile.TemporaryDirectory() as d:
                _, _, state = build_chain(d, links)
                self.assertEqual(recovery["chain_links"](state), links)

    def test_room_for_one_more_link_up_to_the_limit(self):
        with tempfile.TemporaryDirectory() as d:
            _, _, state = build_chain(d, LIMIT - 1)
            recovery["check_chain_room"](state)  # the new link is the LIMIT-th: allowed

    def test_recovery_refused_when_the_guard_could_not_follow(self):
        with tempfile.TemporaryDirectory() as d:
            _, _, state = build_chain(d, LIMIT)
            with self.assertRaisesRegex(RuntimeError, "exceed the health guard's limit"):
                recovery["check_chain_room"](state)

    def test_malformed_reference_is_refused(self):
        with self.assertRaisesRegex(RuntimeError, "invalid recovery reference"):
            recovery["chain_links"]({"recovery": {"directory": 5}})

    def test_both_recovery_entry_points_check_room(self):
        text = (HERE / "health_recovery.py").read_text()
        for function in ("def prepare_cross_boot(", "def apply_cross_boot("):
            body = text[text.index(function):]
            body = body[:body.index("\ndef ", 1)]
            self.assertIn("check_chain_room(source)", body, function)


if __name__ == "__main__":
    unittest.main()
