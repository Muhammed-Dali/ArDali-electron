"""Real sandbox boundary and failure-latch tests; never invokes real guard."""
import importlib.util
import json
from pathlib import Path
import runpy
import sys
import unittest
import uuid
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('dev', Path(__file__).with_name('x11-development-fixture.py'))
dev = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dev)


class DevelopmentBoundary(unittest.TestCase):
    def test_boundary_before_fixture(self):
        before = dev.protected()
        for mode, expected in [('probe', 0), ('failure', 1), ('timeout', 1)]:
            name = 'boundary-'+mode+'-'+uuid.uuid4().hex
            self.assertEqual(dev.run(name, mode), expected)
            out = dev.OUTPUT / name
            result = json.loads((out / 'result.json').read_text())
            self.assertFalse(result['acceptanceEligible'])
            self.assertEqual(result['stopped'], bool(expected))
            self.assertTrue(result['protectedStateUnchanged'])
            # A failed or passed directory cannot be silently reused.
            with self.assertRaises(FileExistsError):
                dev.run(name, mode)
            # Development output is not a valid recovered production state.
            rec = runpy.run_path(str(dev.ROOT / 'scripts/health_recovery.py'))
            with self.assertRaises((RuntimeError, KeyError)):
                rec['validate_successor'](out / 'result.json', result, 1)
        self.assertEqual(dev.protected(), before)

    def test_no_arbitrary_command_or_output(self):
        with self.assertRaises(ValueError):
            dev.run('../../scratch/system-health-guard.json')
        with self.assertRaises(ValueError):
            dev.command(Path('/tmp'), 'gecko')

    def test_missing_sandbox_has_no_fallback(self):
        before = dev.protected()
        name = 'missing-sandbox-'+uuid.uuid4().hex
        with patch.object(dev.subprocess, 'Popen', side_effect=FileNotFoundError('bwrap unavailable')) as spawn:
            self.assertEqual(dev.run(name, 'probe'), 1)
        self.assertEqual(spawn.call_count, 1)
        result = json.loads((dev.OUTPUT / name / 'result.json').read_text())
        self.assertTrue(result['stopped'])
        self.assertEqual(result['status'], 'FAIL')
        self.assertFalse(result['acceptanceEligible'])
        self.assertEqual(dev.protected(), before)


def resize_regression():
    before = dev.protected()
    names = []
    for mode, expected in [('legacy-completion-control', 1), ('fixture', 0)]:
        name = 'regression-'+mode+'-'+uuid.uuid4().hex
        names.append(name)
        assert dev.run(name, mode) == expected
        out = dev.OUTPUT / name
        result = json.loads((out / 'result.json').read_text())
        text = (out / 'console.log').read_text()
        assert result['protectedStateUnchanged'] and not result['acceptanceEligible']
        if expected:
            assert 'legacy completion accepted old size' in text
        else:
            assert text.count('host-first=no, violations=0') == 3
            assert 'WM-FIXTURE reproduction (plain QWidget::resize): REPRODUCED' in text
            assert 'PASS wm-resize fixture' in text
    assert dev.protected() == before
    print('PASS motorless FAIL -> PASS regression: '+', '.join(names))


if __name__ == '__main__':
    with_resize = '--with-resize' in sys.argv
    if with_resize:
        sys.argv.remove('--with-resize')
    result = unittest.main(exit=False).result
    if not result.wasSuccessful():
        sys.exit(1)  # Never launch fixture after a boundary-test failure.
    if with_resize:
        resize_regression()
