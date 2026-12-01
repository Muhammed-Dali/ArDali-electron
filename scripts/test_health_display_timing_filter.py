#!/usr/bin/env python3
"""Positive/negative tests: the runner's kernel check (safe-gui-test.sh
check_system_health, extracted verbatim) and its display-timing classifier."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
RUNNER = HERE / "safe-gui-test.sh"
FILTER = HERE / "health_display_timing_filter.py"
PREFIX = "Kas 18 18:29:08.527229 cachyos-x8664 kernel: "
TIMING = ("i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=385193 end=385194) "
          "time 1242 us, min 1066, max 1079, scanline start 952, end 1122")
RECORDED = [
    "Kas 15 22:05:41.000001 cachyos-x8664 kernel: i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=203601 end=203602) time 280 us, min 1066, max 1079, scanline start 1045, end 1083",
    "Kas 18 23:11:11.123456 cachyos-x8664 kernel: i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=319936 end=319937) time 357 us, min 1066, max 1079, scanline start 1042, end 1091",
    PREFIX + TIMING,
]
STOPS = [
    PREFIX + "i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb, in kwin_wayland [1234]",
    PREFIX + "i915 0000:00:02.0: [drm] Resetting rcs0 for preemption time out",
    PREFIX + "i915 0000:00:02.0: [drm] *ERROR* CPU pipe A FIFO underrun",
    PREFIX + "NVRM: Xid (PCI:0000:01:00): 79, GPU has fallen off the bus.",
    PREFIX + "dalinira-browse[15518]: segfault at 1921 ip 00005639ecf68c6e sp 00007ffc2a803060 error 4",
    PREFIX + "Out of memory: Killed process 2079 (claude-desktop)",
    PREFIX + TIMING.replace("end=385194", "end=385195"),          # two frames late
    PREFIX + TIMING.replace("time 1242 us", "time 20001 us"),     # too long
    PREFIX + TIMING.replace("0000:00:02.0", "0000:01:00.0"),      # other device
    PREFIX + TIMING + " GPU HANG",                                # appended text
    PREFIX + TIMING.replace("start=385193", "start=١٠٠"),  # non-ASCII digits
    "garbage " + TIMING,                                          # not the journal line form
    PREFIX.replace(" kernel: ", " kwin: ") + TIMING,              # not a kernel line
]


def classify(lines):
    result = subprocess.run([sys.executable, "-I", str(FILTER)], input="\n".join(lines) + "\n",
                            text=True, capture_output=True, timeout=30)
    return result.returncode, result.stdout.splitlines()


def runner_check(lines, *, break_filter=False):
    """check_system_health from the staged runner, verbatim, over `lines`."""
    text = RUNNER.read_text()
    start = text.index("check_system_health() {")
    end = text.index("\n}\n", start) + 3
    function = text[start:end]
    problems = text[text.index("KERNEL_PROBLEMS='"):].split("\n", 1)[0]
    with tempfile.TemporaryDirectory() as tmp:
        script_dir = Path(tmp) / "scripts"
        script_dir.mkdir()
        for name in ("health_display_timing_filter.py", "system-health-guard.py"):
            (script_dir / name).write_bytes((HERE / name).read_bytes())
        if break_filter:
            (script_dir / "health_display_timing_filter.py").write_text("import sys\nsys.exit(3)\n")
        entries = Path(tmp) / "entries.txt"
        entries.write_text("\n".join(lines) + "\n")
        harness = f"""set -u
SCRIPT_DIR={script_dir}
SESSION_LOG={tmp}/session.log
LAST_CHECK_EPOCH=0
{problems}
COMPOSITOR_PROBLEMS='main thread was hanging|kwin.*(frozen|not responding)'
session_log() {{ echo "$*" >> "$SESSION_LOG"; }}
die() {{ echo "DIE: $*"; exit 2; }}
coredumpctl() {{ echo "No coredumps found."; }}
journal_since_cursor() {{ if [ "$1" = KERNEL_CURSOR ]; then JOURNAL_ENTRIES="$(cat {entries})"; else JOURNAL_ENTRIES=""; fi; }}
{function}
check_system_health "in test" && echo CLEAN
"""
        result = subprocess.run(["bash", "-c", harness], text=True, capture_output=True, timeout=60)
        log = Path(tmp, "session.log").read_text() if Path(tmp, "session.log").exists() else ""
        return result.returncode, result.stdout, log


class FilterTests(unittest.TestCase):
    def test_recorded_lines_are_timing(self):
        code, out = classify(RECORDED)
        self.assertEqual(code, 0)
        self.assertEqual(out, ["TIMING\t" + line for line in RECORDED])

    def test_every_other_line_is_kept(self):
        code, out = classify(STOPS)
        self.assertEqual(code, 0)
        self.assertEqual(out, ["KEEP\t" + line for line in STOPS])


class RunnerTests(unittest.TestCase):
    def test_single_timing_line_does_not_stop_and_is_logged(self):
        code, out, log = runner_check([RECORDED[-1]])
        self.assertEqual(code, 0, out)
        self.assertIn("CLEAN", out)
        self.assertIn("display-timing (recorded, not a stop): " + RECORDED[-1], log)

    def test_every_stop_line_still_stops(self):
        for line in STOPS:
            if not any(word in line.lower() for word in ("i915", "nvrm", "segfault", "out of memory", "gpu hang")):
                continue
            code, out, _ = runner_check([line])
            self.assertEqual(code, 2, line)
            self.assertIn("DIE: kernel reported a crash or GPU/driver problem", out)

    def test_mixed_batch_stops_on_the_real_problem(self):
        code, out, log = runner_check([RECORDED[-1], STOPS[0]])
        self.assertEqual(code, 2)
        self.assertIn("GPU HANG", log)
        self.assertNotIn("kernel: " + RECORDED[-1], log)

    def test_broken_classifier_keeps_every_line(self):
        code, out, _ = runner_check([RECORDED[-1]], break_filter=True)
        self.assertEqual(code, 2)
        self.assertIn("DIE:", out)

    def test_non_problem_lines_are_untouched(self):
        code, out, _ = runner_check([PREFIX + "usb 1-5: new full-speed USB device"])
        self.assertEqual(code, 0)
        self.assertIn("CLEAN", out)


if __name__ == "__main__":
    unittest.main()
