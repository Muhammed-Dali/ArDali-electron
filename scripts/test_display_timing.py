"""Positive and negative tests for the candidate i915 display-timing rule.
Runs against the guard/recovery COPIES in this directory only."""
import contextlib
import io
import json
from pathlib import Path
import runpy
import tempfile
import unittest

HERE = Path(__file__).parent
guard = runpy.run_path(str(HERE / "system-health-guard.py"))
recovery = runpy.run_path(str(HERE / "health_recovery.py"))

# The ten records of this workstation's retained journal (15-18 Nov 2026).
RECORDED = [
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=203601 end=203602) time 280 us, min 1066, max 1079, scanline start 1045, end 1083",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=1005005 end=1005006) time 3207 us, min 1066, max 1079, scanline start 961, end 259",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=1518906 end=1518907) time 3354 us, min 1066, max 1079, scanline start 959, end 277",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=298756 end=298757) time 3030 us, min 1066, max 1079, scanline start 948, end 221",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=516532 end=516533) time 3309 us, min 1066, max 1079, scanline start 950, end 262",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=737983 end=737984) time 2937 us, min 1066, max 1079, scanline start 958, end 219",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=2672307 end=2672308) time 2921 us, min 1066, max 1079, scanline start 948, end 207",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=3223579 end=3223580) time 2414 us, min 1066, max 1079, scanline start 953, end 141",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=41584 end=41585) time 2774 us, min 1066, max 1079, scanline start 955, end 194",
    "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A (start=385193 end=385194) time 1242 us, min 1066, max 1079, scanline start 952, end 1122",
]
BASE = RECORDED[-1]


def kernel(message, priority="3", realtime_s=None, cursor=None):
    entry = {"_TRANSPORT": "kernel", "PRIORITY": priority, "MESSAGE": message,
             "__CURSOR": cursor or ("c-" + str(abs(hash((message, realtime_s)))))}
    if realtime_s is not None:
        entry["__REALTIME_TIMESTAMP"] = str(int(realtime_s * 1e6))
    return entry


class PositiveTests(unittest.TestCase):
    def test_every_recorded_event_is_a_timing_event_not_a_problem(self):
        for message in RECORDED:
            self.assertEqual(guard["display_timing_event"](kernel(message)), message)
            self.assertIsNone(guard["problem"](kernel(message)), message)

    def test_recovery_lists_it_but_not_as_critical(self):
        self.assertFalse(recovery["critical_record"](kernel(BASE)))

    def test_two_events_within_ten_minutes_do_not_stop(self):
        self.assertFalse(guard["display_timing_burst"]([1000, 1500]))
        self.assertFalse(guard["display_timing_burst"]([1000, 1601, 2202, 2803]))  # spaced > 600 s apart pairwise


class NegativeTests(unittest.TestCase):
    """Everything outside the exact form, and every real GPU fault, still stops."""

    def assert_stops(self, entry):
        self.assertIsNone(guard["display_timing_event"](entry))
        self.assertTrue(guard["problem"](entry))

    def test_real_gpu_faults_still_stop(self):
        for message in (
                "i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb, in kwin_wayland [1234]",
                "i915 0000:00:02.0: [drm] Resetting rcs0 for preemption time out",
                "i915 0000:00:02.0: [drm] *ERROR* GT0: GUC: CT: Corrupted descriptor",
                "i915 0000:00:02.0: [drm] *ERROR* CPU pipe A FIFO underrun",
                "i915 0000:00:02.0: [drm] *ERROR* flip_done timed out",
                "i915 0000:00:02.0: [drm] GT0: wedged",
                "[drm:intel_cpu_fifo_underrun_irq_handler [i915]] *ERROR* CPU pipe A FIFO underrun",
                "NVRM: Xid (PCI:0000:01:00): 79, GPU has fallen off the bus.",
                "segfault at 20 ip 0000561138fee270 sp 00007ffffd3e22b0 error 4",
                "Out of memory: Killed process 2079 (claude-desktop)",
                "INFO: task rg:175470 blocked for more than 122 seconds."):
            self.assert_stops(kernel(message))

    def test_other_devices_pipes_and_drivers_still_stop(self):
        for message in (BASE.replace("0000:00:02.0", "0000:01:00.0"),
                        BASE.replace("pipe A", "pipe E"),
                        BASE.replace("i915 ", "xe "),
                        BASE.replace("[drm] *ERROR*", "[drm] *WARNING*")):
            self.assert_stops(kernel(message))

    def test_more_than_one_frame_late_or_long_updates_still_stop(self):
        self.assert_stops(kernel(BASE.replace("end=385194", "end=385195")))   # two frames
        self.assert_stops(kernel(BASE.replace("end=385194", "end=385193")))   # no frame (nonsense)
        self.assert_stops(kernel(BASE.replace("time 1242 us", "time 20001 us")))
        self.assert_stops(kernel(BASE.replace("min 1066, max 1079", "min 1079, max 1066")))
        self.assert_stops(kernel(BASE.replace("min 1066", "min 0")))

    def test_appended_or_prefixed_text_still_stops(self):
        for message in (BASE + " GPU HANG", BASE + "\nsegfault at 0", "x " + BASE, BASE + " ",
                        BASE[:-5], BASE.replace("(start=", "(start= "),
                        "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A"):
            self.assert_stops(kernel(message))

    def test_other_priorities_and_transports_are_not_exempt(self):
        for priority in ("0", "1", "2", "4", "6", ""):
            self.assertIsNone(guard["display_timing_event"](kernel(BASE, priority)))
        forged = {"_TRANSPORT": "syslog", "PRIORITY": "3", "MESSAGE": BASE, "__CURSOR": "c"}
        self.assertIsNone(guard["display_timing_event"](forged))
        forged_user = {"_TRANSPORT": "stdout", "PRIORITY": "3", "MESSAGE": BASE, "__CURSOR": "c"}
        self.assertIsNone(guard["display_timing_event"](forged_user))
        self.assertIsNone(guard["display_timing_event"]({"_TRANSPORT": "kernel", "PRIORITY": "3",
                                                          "MESSAGE": [1, 2], "__CURSOR": "c"}))

    def test_three_within_ten_minutes_is_a_burst(self):
        self.assertTrue(guard["display_timing_burst"]([1000, 1200, 1599]))
        self.assertTrue(guard["display_timing_burst"]([5, 1000, 1300, 1600]))

    def test_recovery_keeps_gpu_faults_critical(self):
        for message in ("i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb",
                        BASE.replace("end=385194", "end=385196"),
                        "i915 0000:00:02.0: [drm] *ERROR* CPU pipe A FIFO underrun"):
            self.assertTrue(recovery["critical_record"](kernel(message)), message)


class HealthStateTests(unittest.TestCase):
    def health(self, directory, batches):
        batches = list(batches)
        def reader(cursor=None):
            if cursor is None:
                return [], "c0"
            return batches.pop(0), "c" + str(len(batches) + 1)
        return guard["Health"](Path(directory) / "state.json", reader=reader)

    def state(self, directory):
        return json.loads((Path(directory) / "state.json").read_text())

    def test_single_event_is_recorded_without_stop(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            self.health(d, [[kernel(BASE, realtime_s=1000)]]).check()
            state = self.state(d)
        self.assertIsNone(state["stopped"])
        self.assertEqual([e["message"] for e in state["displayTimingEvents"]], [BASE])

    def test_burst_across_checks_stops(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(d, [[kernel(RECORDED[0], realtime_s=1000)],
                                     [kernel(RECORDED[1], realtime_s=1200)],
                                     [kernel(RECORDED[2], realtime_s=1500)]])
            health.check()
            health.check()
            with self.assertRaises(RuntimeError):
                health.check()
            state = self.state(d)
        self.assertIn("repeated i915 display timing failures", state["stopped"])
        self.assertEqual(len(state["displayTimingEvents"]), 3)

    def test_timing_event_does_not_mask_a_crash_in_the_same_batch(self):
        crash = "dalinira-browse[15518]: segfault at 1921 ip 00005639ecf68c6e sp 00007ffc2a803060 error 4"
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(d, [[kernel(crash, "6", 998), kernel(BASE, realtime_s=1000)]])
            with self.assertRaises(RuntimeError):
                health.check()
            state = self.state(d)
        self.assertEqual(state["stopped"], crash)
        self.assertEqual(len(state["displayTimingEvents"]), 1)

    def test_coredump_record_still_stops(self):
        dump = {"_TRANSPORT": "journal", "PRIORITY": "2", "SYSLOG_IDENTIFIER": "systemd-coredump",
                "MESSAGE": "Process 59766 (x) of user 1000 dumped core.", "__CURSOR": "cd"}
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(d, [[kernel(BASE, realtime_s=1000), dump]])
            with self.assertRaises(RuntimeError):
                health.check()
            self.assertIn("dumped core", self.state(d)["stopped"])


if __name__ == "__main__":
    unittest.main()
