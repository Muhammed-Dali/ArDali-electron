#!/usr/bin/env python3
"""Engine-free tests for timeline evidence, including undersized displays."""
import importlib.util
from pathlib import Path
import unittest
import tempfile

spec = importlib.util.spec_from_file_location(
    'sealed_startup', Path(__file__).with_name('gecko_startup_window_sealed.py'))
sealed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sealed)


def timeline(width=400, height=300):
    return [
        dict(ev='start', t=0, root=1),
        dict(ev='existing', t=10, w=2, p=1, mapped=True, x=0, y=0, wd=400, h=300),
        dict(ev='info', t=10, w=2, pid=50, comm='qt'),
        dict(ev='create', t=20, w=3, p=2, mapped=False, x=0, y=0, wd=width, h=height),
        dict(ev='info', t=20, w=3, pid=60, comm='host'),
        dict(ev='map', t=30, w=3),
    ]


class SizeEvidence(unittest.TestCase):
    def report(self, events):
        return sealed.host_size_report(events, {60}, 0)

    def test_no_display_is_not_success(self):
        for events in ([], timeline()[:3]):
            result = self.report(events)
            self.assertFalse(result['evidence'])
            self.assertEqual(result['samples'], 0)

    def test_matching_display_is_observed(self):
        result = self.report(timeline())
        self.assertTrue(result['evidence'])
        self.assertEqual(result['firstSize'], [400, 300])
        self.assertEqual(result['firstSlot'], [400, 300])
        self.assertEqual(result['maxDeviation'], 0)

    def test_small_and_large_frames_both_fail(self):
        for width, height in ((300, 225), (900, 600)):
            events = timeline() + [
                dict(ev='configure', t=40, w=3, x=0, y=0, wd=width, h=height),
                dict(ev='configure', t=70, w=3, x=0, y=0, wd=400, h=300),
            ]
            result = self.report(events)
            self.assertEqual(result['wrongSizeMs'], 30)
            self.assertEqual(result['wrongSizeConfigures'], 1)
            self.assertGreater(result['maxDeviation'], 4)
            self.assertEqual(result['undersizeConfigures'], int(width < 400))
            self.assertEqual(result['oversizeConfigures'], int(width > 400))

    def test_initial_small_display_is_not_vacuous(self):
        result = self.report(timeline(300, 225) + [dict(ev='state', t=90, w=3, mapped=True)])
        self.assertTrue(result['evidence'])
        self.assertEqual(result['wrongSizeMs'], 60)
        self.assertEqual(result['maxDeficit'], 100)

    def test_existing_observer_tolerance_is_preserved(self):
        result = self.report(timeline(398, 301))
        self.assertEqual(result['wrongSizeMs'], 0)
        self.assertLessEqual(result['maxDeviation'], 4)

    def test_page_below_qt_chrome_is_not_a_size_error(self):
        events = timeline()
        events[1]['h'] = 420
        events[3]['y'] = 120
        result = self.report(events)
        self.assertEqual(result['firstSlot'], [400, 300])
        self.assertEqual(result['maxDeviation'], 0)
        self.assertEqual(result['wrongSizeMs'], 0)

    def test_destroyed_display_does_not_remain_a_sample(self):
        events = timeline(300, 225) + [dict(ev='destroy', t=60, w=3),
                                     dict(ev='state', t=100, w=2, mapped=True)]
        self.assertEqual(self.report(events)['wrongSizeMs'], 30)

    def test_missing_launch_marks_cannot_pass_analysis(self):
        with tempfile.TemporaryDirectory() as root:
            self.assertGreater(sealed.analyse(Path(root), False, False), 0)
            result = __import__('json').loads((Path(root) / 'analysis.json').read_text())
            self.assertEqual(result['runs'], [])


if __name__ == '__main__':
    unittest.main()
