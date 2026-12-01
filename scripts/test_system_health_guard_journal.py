#!/usr/bin/env python3
"""Bounded journal regression tests; synthetic files/pipes only, no engines."""
import importlib.util
import json
import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
spec = importlib.util.spec_from_file_location('bounded_health_guard', Path(__file__).with_name('system-health-guard.py'))
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)


def entry(message='ordinary', cursor='c1', **fields):
    return {'__CURSOR': cursor, 'MESSAGE': message, **fields}


def wire(*entries, footer=None):
    last = entries[-1]['__CURSOR'] if entries else ''
    return ''.join(json.dumps(e, ensure_ascii=False)+'\n' for e in entries)+'-- cursor: '+(last if footer is None else footer)+'\n'


class JournalParsingTests(unittest.TestCase):
    def read(self, text, cursor=None):
        with patch.object(guard, '_journal_output', return_value=text) as capture:
            result = guard.journal(cursor)
        args = capture.call_args.args[0]
        self.assertIn('--all', args)
        self.assertNotIn('--output-fields', args)  # no fields/records filtered out
        if cursor:
            self.assertEqual(args[-2:], ['--cursor', cursor])
        return result

    def test_ordinary(self):
        self.assertEqual(self.read(wire(entry())), ([entry()], 'c1'))

    def test_observed_and_boundary_sizes_are_intact(self):
        for size in (4096, 4097, 4265, 4868, 23174, 49152, 65535, 65536):
            with self.subTest(size=size):
                e = entry('x'*size)
                self.assertEqual(self.read(wire(e))[0][0]['MESSAGE'], e['MESSAGE'])

    def test_over_maximum_rejected(self):
        with self.assertRaisesRegex(RuntimeError, '65536-byte'):
            self.read(wire(entry('x'*65537)))

    def test_limit_counts_utf8_bytes(self):
        self.assertEqual(self.read(wire(entry('é'*32768)))[0][0]['MESSAGE'], 'é'*32768)
        with self.assertRaisesRegex(RuntimeError, '65536-byte'):
            self.read(wire(entry('é'*32769)))

    def test_escaped_and_unicode_line_separators_are_not_truncated(self):
        value = '\x01'*65536
        self.assertEqual(self.read(wire(entry(value)))[0][0]['MESSAGE'], value)
        value = 'before\u2028after\u0085end'
        self.assertEqual(self.read(wire(entry(value)))[0][0]['MESSAGE'], value)

    def test_other_fields_are_bounded_too(self):
        with self.assertRaisesRegex(RuntimeError, '65536-byte'):
            self.read(wire(entry(OTHER='x'*65537)))

    def test_missing_null_binary_or_ambiguous_message_rejected(self):
        for e in ({'__CURSOR':'c1'}, entry(None), entry([65,66]), entry(['a','b'])):
            with self.subTest(entry=e), self.assertRaises((RuntimeError, ValueError)):
                self.read(wire(e))
        self.assertEqual(guard.problem({}), 'unreadable journal message')

    def test_critical_metadata_arrays_rejected(self):
        for name in ('_TRANSPORT', 'PRIORITY', 'SYSLOG_IDENTIFIER'):
            with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, 'ambiguous'):
                self.read(wire(entry(**{name:['kernel','stdout']})))

    def test_malformed_or_truncated_json(self):
        for text in ('{\n', '{"MESSAGE":"cut\n', '[]\n-- cursor: c1\n', wire(entry())[:-1],
                     '{"__CURSOR":"c1","MESSAGE":"a","MESSAGE":"b"}\n-- cursor: c1\n',
                     '{"__CURSOR":"c1","MESSAGE":"\\ud800"}\n-- cursor: c1\n'):
            with self.subTest(text=text[:40]), self.assertRaises((RuntimeError, ValueError)):
                self.read(text)

    def test_cursor_anchor_and_no_new_entries(self):
        anchor = entry('already reviewed', 'c0')
        self.assertEqual(self.read(wire(anchor), 'c0'), ([], 'c0'))
        self.assertEqual(self.read(wire(anchor, entry()), 'c0'), ([entry()], 'c1'))

    def test_missing_anchor_cannot_skip_gap(self):
        with self.assertRaisesRegex(RuntimeError, 'refusing to skip gap'):
            self.read(wire(entry()), 'vacuumed-cursor')

    def test_cursor_corruption(self):
        for text in ('', '-- cursor: c0\n', json.dumps(entry())+'\n',
                     wire(entry(), footer='c2'), wire(entry(), entry()),
                     wire(entry())+'-- cursor: c1\n', wire(entry())+json.dumps(entry(cursor='c2'))+'\n',
                     wire(entry(cursor='')), wire(entry(cursor='c 1'))):
            with self.subTest(text=text[:40]), self.assertRaises((RuntimeError, ValueError)):
                self.read(text)

    def test_rejected_batch_does_not_advance_saved_cursor(self):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)/'state.json'
            p.write_text(json.dumps({'cursor':'c0','stopped':None,'boot':Path('/proc/sys/kernel/random/boot_id').read_text().strip()}))
            health = guard.Health(p, reader=guard.journal, require_existing=True)
            with patch.object(guard, '_journal_output', return_value=wire(entry(cursor='c0'), entry(None))):
                with self.assertRaises(RuntimeError):
                    health.check()
            saved = json.loads(p.read_text())
            self.assertEqual(saved['cursor'], 'c0')
            self.assertTrue(saved['stopped'])
            frozen = p.read_bytes()
            with self.assertRaisesRegex(RuntimeError, 'latched STOP'):
                health.check()
            self.assertEqual(p.read_bytes(), frozen)

    def test_query_timeout_latches_without_advancing_or_retrying(self):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)/'health.json'
            p.write_text(json.dumps({'cursor':'c0','stopped':None,'boot':Path('/proc/sys/kernel/random/boot_id').read_text().strip()}))
            health = guard.Health(p, reader=guard.journal, require_existing=True)
            with patch.object(guard, '_journal_output', side_effect=subprocess.TimeoutExpired(['journalctl'],5)) as query:
                with self.assertRaisesRegex(RuntimeError, 'timed out after 5 seconds'):
                    health.check()
                self.assertEqual(json.loads(p.read_text())['cursor'], 'c0')
                frozen = p.read_bytes()
                with self.assertRaisesRegex(RuntimeError, 'latched STOP'):
                    health.check()
                self.assertEqual(p.read_bytes(), frozen)
                query.assert_called_once()

    def test_large_warning_tail_is_detected_and_latched(self):
        for fault in ('i915 [drm] *ERROR* Atomic update failure on pipe A', 'NVRM Xid 31',
                      'GPU HANG', 'amdgpu fault', 'Out of memory', 'segfault at 18'):
            message = 'x'*(65536-len(fault))+fault
            with self.subTest(fault=fault), tempfile.TemporaryDirectory() as directory:
                p = Path(directory)/'health.json'
                p.write_text(json.dumps({'cursor':'c0','stopped':None,'boot':Path('/proc/sys/kernel/random/boot_id').read_text().strip()}))
                # Informational priority ensures the fault pattern itself
                # triggers STOP, rather than the generic priority<=4 rule.
                data = wire(entry(cursor='c0'), entry(message, _TRANSPORT='kernel', PRIORITY='6'))
                with patch.object(guard, '_journal_output', return_value=data):
                    with self.assertRaises(RuntimeError):
                        guard.Health(p, reader=guard.journal, require_existing=True).check()
                self.assertEqual(json.loads(p.read_text())['stopped'], message)


class JournalPipeTests(unittest.TestCase):
    def output(self, payload=b'', stderr=b'', exit_code=0):
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)/'stdout'; p.write_bytes(payload)
            e = Path(directory)/'stderr'; e.write_bytes(stderr)
            code = 'import pathlib,sys;sys.stdout.buffer.write(pathlib.Path(sys.argv[1]).read_bytes());sys.stderr.buffer.write(pathlib.Path(sys.argv[2]).read_bytes());sys.exit(int(sys.argv[3]))'
            return guard._journal_output([sys.executable,'-c',code,str(p),str(e),str(exit_code)])

    def test_valid_large_field_through_real_pipes(self):
        data = wire(entry('x'*65536))
        self.assertEqual(guard._parse_journal(self.output(data.encode()), None)[0][0]['MESSAGE'], 'x'*65536)

    def test_line_cap_and_total_cap(self):
        self.assertEqual(len(self.output(b'x'*guard.JOURNAL_LINE_MAX_BYTES+b'\n')),
                         guard.JOURNAL_LINE_MAX_BYTES+1)
        self.assertEqual(len(self.output(b'x\n'*(guard.JOURNAL_QUERY_MAX_BYTES//2))),
                         guard.JOURNAL_QUERY_MAX_BYTES)
        with self.assertRaisesRegex(RuntimeError, 'JSON line'):
            self.output(b'x'*(guard.JOURNAL_LINE_MAX_BYTES+1))
        with self.assertRaisesRegex(RuntimeError, 'bounded query'):
            self.output(b'x\n'*(guard.JOURNAL_QUERY_MAX_BYTES//2+1))

    def test_stderr_limit_warning_and_query_exit(self):
        for error in (b'permission warning', b'x'*(guard.JOURNAL_STDERR_MAX_BYTES+1)):
            with self.subTest(length=len(error)), self.assertRaises(RuntimeError):
                self.output(stderr=error)
        with self.assertRaisesRegex(RuntimeError, 'exit 7'):
            self.output(exit_code=7)

    def test_invalid_utf8_rejected_without_replacement(self):
        with self.assertRaises(UnicodeDecodeError):
            self.output(b'\xff\n')

    def test_query_address_space_and_core_bounds(self):
        text = guard._journal_output([sys.executable, '-c',
            'import resource,json;print(json.dumps([resource.getrlimit(resource.RLIMIT_AS),resource.getrlimit(resource.RLIMIT_CORE)]))'])
        self.assertEqual(json.loads(text), [[guard.JOURNAL_QUERY_ADDRESS_SPACE]*2, [0,0]])

    def test_actual_five_second_timeout_kills_query_group(self):
        self.assertEqual(guard.JOURNAL_QUERY_TIMEOUT, 5)
        with tempfile.TemporaryDirectory() as directory:
            marker = Path(directory)/'leak'
            child = 'import time,pathlib;time.sleep(6);pathlib.Path('+repr(str(marker))+').touch()'
            code = 'import subprocess,sys,time;subprocess.Popen([sys.executable,"-c",'+repr(child)+']);time.sleep(30)'
            before = time.monotonic()
            with self.assertRaises(subprocess.TimeoutExpired) as error:
                guard._journal_output([sys.executable,'-c',code])
            self.assertEqual(error.exception.timeout, 5)
            self.assertLess(time.monotonic()-before, 7.5)
            time.sleep(1.3)
            self.assertFalse(marker.exists())


REMOTE = Path('/usr/lib/systemd/systemd-journal-remote')


@unittest.skipUnless(REMOTE.exists(), 'local journal fixture importer not installed')
class NativeJournalFixtureTests(unittest.TestCase):
    def test_native_json_truncation_reproduced_and_bounded_full_read(self):
        # Import only into a new private temp journal; never write host journal.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); source = root/'synthetic.export'; target = root/'synthetic.journal'
            boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip().replace('-','')
            data = bytearray()
            sizes = (20, 4097, 4265, 49152, 65536, 65537)
            for i, size in enumerate(sizes):
                data.extend(('__REALTIME_TIMESTAMP='+str(1700000000000000+i)+'\n__MONOTONIC_TIMESTAMP='+str(i+1)+'\n_BOOT_ID='+boot+'\nPRIORITY=6\nSYSLOG_IDENTIFIER=synthetic-size-fixture\nMESSAGE='+'x'*size+'\n\n').encode())
            source.write_bytes(data)
            p = subprocess.run([str(REMOTE),'--split-mode=none','--output='+str(target),str(source)], capture_output=True, timeout=5)
            self.assertEqual(p.returncode, 0, p.stderr.decode(errors='replace'))
            command = ['journalctl','--file='+str(target),'--no-pager','-q','-o','json','--show-cursor']
            truncated = guard._journal_output(command)
            records = [json.loads(x) for x in truncated.split('\n') if x.startswith('{')]
            self.assertEqual(len(records), len(sizes))
            self.assertEqual(records[0]['MESSAGE'], 'x'*20)
            self.assertTrue(all(e['MESSAGE'] is None for e in records[1:]))
            complete = guard._journal_output(command+['--all'])
            records = [json.loads(x) for x in complete.split('\n') if x.startswith('{')]
            self.assertEqual([len(e['MESSAGE']) for e in records], list(sizes))
            # 65537 is fully retrieved, then rejected, never silently truncated.
            with self.assertRaisesRegex(RuntimeError, '65536-byte'):
                guard._parse_journal(complete, None)
            allowed = records[:-1]
            self.assertEqual(guard._parse_journal(wire(*allowed), None)[0], allowed)


if __name__ == '__main__':
    unittest.main()
