#!/usr/bin/env python3
"""Safety fault injection only: no engines, display, GPU or real journal writes."""
import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

SCRIPT = Path(__file__).with_name("system-health-guard.py")
spec = importlib.util.spec_from_file_location("health_guard", SCRIPT)
assert spec is not None and spec.loader is not None
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)


class HealthTests(unittest.TestCase):
    def test_original_warnings_and_crash_match(self):
        for message in ("i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A time 283 us",
                        "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A time 1664 us",
                        "plugin-containe[4242]: segfault at 18", "NVRM Xid 31", "GPU HANG"):
            self.assertEqual(guard.problem({"_TRANSPORT": "kernel", "MESSAGE": message}), message)

    def test_compositor_and_core_match(self):
        self.assertTrue(guard.problem({"MESSAGE": "kwin main thread was hanging"}))
        self.assertTrue(guard.problem({"SYSLOG_IDENTIFIER": "systemd-coredump", "MESSAGE": "crashed"}))
        self.assertIsNone(guard.problem({"_TRANSPORT": "kernel", "MESSAGE": "[UFW BLOCK]"}))

    def exercise(self, mode):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            journal = root / "journalctl"
            journal.write_text("#!/usr/bin/python3\n" +
                "import json,os,pathlib,sys\n" +
                "event=pathlib.Path(os.environ['HEALTH_TEST_EVENT'])\n" +
                "text=event.read_text() if event.exists() else ''\n" +
                "if text == 'ERROR': sys.exit(1)\nif text == 'WARNING_STDERR': print('journal permission warning',file=sys.stderr)\nif text == 'MALFORMED': print('{not json'); sys.exit(0)\n" +
                "if '--cursor' in sys.argv: print(json.dumps({'__CURSOR':sys.argv[sys.argv.index('--cursor')+1], 'MESSAGE':'reviewed anchor'}))\nif text and '--cursor' in sys.argv: print(json.dumps({'__CURSOR':'fake-event','_TRANSPORT':'kernel','MESSAGE':text}))\n" +
                "print('-- cursor: '+('fake-event' if text and '--cursor' in sys.argv else 'fake-cursor'))\n")
            journal.chmod(0o700)
            event, marker, state = root / "event", root / "marker", root / "state.json"
            state.write_text(json.dumps({"cursor": "fake-cursor", "stopped": None,
                                         "boot": Path('/proc/sys/kernel/random/boot_id').read_text().strip()}))
            env = dict(os.environ, PATH=str(root) + ":" + os.environ["PATH"], HEALTH_TEST_EVENT=str(event))
            prefix = [sys.executable, "-I", str(SCRIPT), "--state", str(state), "--timeout", "5", "--"]
            def run(code):
                return subprocess.run(prefix + [sys.executable, "-c", code], env=env,
                                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=10)
            # Seed a cursor, without a test engine or a persistent background process.
            self.assertEqual(run("pass").returncode, 0)
            if mode == "gap":
                event.write_text("i915 [drm] *ERROR* Atomic update failure on pipe A")
                result = run(f"open({str(marker)!r}, 'w').write('started')")
                self.assertFalse(marker.exists(), result.stdout)
            elif mode == "live":
                # The child would write a marker later unless the entire group is killed.
                child = f"import time; time.sleep(2); open({str(marker)!r}, 'w').write('leaked')"
                result = run(f"import subprocess,sys,time; subprocess.Popen([sys.executable,'-c',{child!r}]); "
                             f"open({str(event)!r},'w').write('i915 [drm] *ERROR* Atomic update failure'); time.sleep(4)")
                time.sleep(1.5)  # past the child's marker deadline, not just the guard's return
                self.assertFalse(marker.exists(), result.stdout)
            elif mode == "read-error":
                event.write_text("ERROR")
                result = run(f"open({str(marker)!r},'w').write('started')")
                self.assertFalse(marker.exists(), result.stdout)
            elif mode in ("stderr-warning", "malformed"):
                event.write_text("WARNING_STDERR" if mode == "stderr-warning" else "MALFORMED")
                result = run(f"open({str(marker)!r},'w').write('started')")
                self.assertFalse(marker.exists(), result.stdout)
            elif mode == "userspace":
                result = run("import os,time; os.write(2,b'libE'); time.sleep(.2); os.write(2,b'GL warning: failed to initialize'); time.sleep(4)")
                self.assertIn("libEGL warning", result.stdout)
            elif mode == "gecko-graphics":
                result = run("import os,time; os.write(2,b'[GFX1-]: RenderCompo'); time.sleep(.2); "
                             "os.write(2,b'sitorSWGL failed mapping default framebuffer, no dt\\n'); time.sleep(4)")
            elif mode == "cross-line":
                # Round 22 false positive: graphics and failure words on different lines.
                result = run("import os,time; os.write(1,b'absent /dev/dri PASS\\nsymlink cannot escape PASS\\n'); time.sleep(.2)")
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertIsNone(json.loads(state.read_text())["stopped"])
                return
            elif mode == "same-line":
                result = run("import os,time; os.write(1,b'probe PASS\\nlibEGL warning: DRI3 cannot open render node\\n'); time.sleep(4)")
            elif mode == "mid-chunk-abort":
                # ^Aborted is line-anchored; a whole-chunk scan missed it after a first line.
                result = run("import os,time; os.write(2,b'probe PASS\\nAborted (core dumped)\\n'); time.sleep(4)")
            elif mode == "failure":
                result = run("raise SystemExit(7)")
            elif mode == "tail":
                result = run(f"open({str(event)!r},'w').write('plugin-containe[4242]: segfault at 18')")
            elif mode == "timeout":
                prefix[prefix.index("5")] = "0.3"
                result = run("import time; time.sleep(4)")
            self.assertEqual(result.returncode, 2, result.stdout)
            self.assertTrue(json.loads(state.read_text())["stopped"])
            event.unlink(missing_ok=True)
            latched_bytes = state.read_bytes()
            self.assertEqual(run(f"open({str(marker)!r},'w').write('next test')").returncode, 2)
            self.assertFalse(marker.exists())
            self.assertEqual(state.read_bytes(), latched_bytes)

    def test_driver_warning_variants(self):
        for text in ("i915 WARNING at display.c", "WARNING: CPU: 7 drm", "nvidia warning: device",
                     "DRM timed out", "amdgpu fault", "NVIDIA GPU stalled", "i915 wedged"):
            self.assertEqual(guard.problem({"_TRANSPORT": "kernel", "MESSAGE": text}), text)
        self.assertTrue(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "4", "MESSAGE": "WARNING at unknown.c"}))
        self.assertIsNone(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "6", "MESSAGE": "i915 initialized"}))

    def test_userspace_patterns(self):
        for text in ("libEGL warning: failed to initialize", "MESA: error: failed to create screen",
                     "libGL error: failed to load driver", "GLXBadFBConfig", "SIGABRT", "Aborted (core dumped)"):
            self.assertEqual(guard.userspace_problem(text), text)
        self.assertIsNone(guard.userspace_problem("EGL initialized"))

    def test_informational_driver_changes_are_not_hangs(self):
        for message in (
            "i915 0000:00:02.0: vgaarb: VGA decodes changed: olddecodes=io+mem,decodes=io:owns=io+mem",
            "nvidia 0000:01:00.0: vgaarb: VGA decodes changed: olddecodes=io+mem,decodes=none:owns=none",
        ):
            with self.subTest(message=message):
                self.assertIsNone(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "6", "MESSAGE": message}))
                # A warning-priority change remains a problem regardless of wording.
                self.assertTrue(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "4", "MESSAGE": message}))

    def test_actual_driver_hang_variants_remain_fatal(self):
        for message in (
            "i915 engine hang detected", "i915 engine hangs", "i915 engine hanging",
            "i915 hangcheck expired", "i915 engine hung", "GPU HANG: recovery",
            "drm changed state before hangcheck timeout", "nvidia changed state: GPU stalled",
        ):
            with self.subTest(message=message):
                self.assertTrue(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "6", "MESSAGE": message}))

    def test_gecko_graphics_failures(self):
        for text in ("[GFX1-]: FireTestProcess failed: Failed to spawn child process gfxtest",
                     "[GFX1-]: RenderCompositorSWGL failed mapping default framebuffer, no dt",
                     "Crash Annotation GraphicsCriticalError: compositor startup",
                     "RenderCompositorSWGL failed mapping default framebuffer, no surf"):
            self.assertEqual(guard.userspace_problem(text), text)
        for text in ("[GFX1-]: native renderer initialized", "RenderCompositorSWGL initialized",
                     "safe path absent PASS", "fixture cannot escape PASS"):
            self.assertIsNone(guard.userspace_problem(text))

    def test_split_gecko_graphics_failure_latches(self): self.exercise("gecko-graphics")

    def test_journal_stderr_warning_stops(self): self.exercise("stderr-warning")
    def test_malformed_journal_stops(self): self.exercise("malformed")

    def test_split_userspace_diagnostic_latches(self): self.exercise("userspace")

    def test_gap_prevents_next_test(self): self.exercise("gap")
    def test_live_warning_kills_process_group(self): self.exercise("live")
    def test_read_failure_stops_before_launch(self): self.exercise("read-error")
    def test_cross_line_terms_do_not_combine(self): self.exercise("cross-line")
    def test_same_line_graphics_failure_latches(self): self.exercise("same-line")
    def test_mid_chunk_abort_line_latches(self): self.exercise("mid-chunk-abort")
    def test_failed_command_latches(self): self.exercise("failure")
    def test_final_tail_checked(self): self.exercise("tail")
    def test_timeout_latches(self): self.exercise("timeout")

    def test_child_core_limit_is_zero(self):
        with tempfile.TemporaryDirectory() as directory:
            # An in-process assertion checks the inherited limit without
            # creating a real crash or touching the real journal.
            code = "import resource; assert resource.getrlimit(resource.RLIMIT_CORE) == (0, 0)"
            root = Path(directory)
            state = root / 'state.json'
            state.write_text(json.dumps({"cursor": "fake-cursor", "stopped": None,
                                         "boot": Path('/proc/sys/kernel/random/boot_id').read_text().strip()}))
            journal = root / 'journalctl'
            journal.write_text("#!/usr/bin/python3\nimport json\nprint(json.dumps({'__CURSOR':'fake-cursor','MESSAGE':'reviewed anchor'}))\nprint('-- cursor: fake-cursor')\n")
            journal.chmod(0o700)
            result = subprocess.run([sys.executable, '-I', str(SCRIPT), '--state',
                                     str(state), '--', sys.executable, '-c', code],
                                    env=dict(os.environ, PATH=str(root)+':'+os.environ['PATH']),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_cli_missing_seed_cannot_launch_or_read_new_cursor(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            state, command_marker, journal_marker = (root / name for name in ('absent.json', 'command', 'journal'))
            journal = root / 'journalctl'
            journal.write_text("#!/usr/bin/python3\nfrom pathlib import Path\nPath("+repr(str(journal_marker))+").touch()\nprint('-- cursor: later-cursor')\n")
            journal.chmod(0o700)
            result = subprocess.run([sys.executable, '-I', str(SCRIPT), '--state', str(state), '--',
                                     sys.executable, '-c', 'from pathlib import Path; Path('+repr(str(command_marker))+').touch()'],
                                    env=dict(os.environ, PATH=str(root)+':'+os.environ['PATH']),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn('pre-seeded health state required', result.stderr)
            self.assertFalse(state.exists())
            self.assertFalse(command_marker.exists())
            self.assertFalse(journal_marker.exists())

    def test_required_seed_missing_never_initializes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'missing.json'
            def unexpected_reader(cursor=None):
                self.fail('missing seed must not establish a new journal cursor')
            with self.assertRaisesRegex(RuntimeError, 'pre-seeded health state required'):
                guard.Health(path, reader=unexpected_reader, require_existing=True)
            self.assertFalse(path.exists())


# Recorded 2026-11-02 forms (23:01:16 entry verbatim; others with MAC= as logged).
RECORDED_UFW = (
    "[UFW BLOCK] IN=wlan0 OUT= MAC=24:41:8c:91:29:81:4e:78:85:5f:3c:bf:08:00 SRC=160.79.104.10 "
    "DST=10.121.203.44 LEN=76 TOS=0x14 PREC=0x00 TTL=49 ID=38161 DF PROTO=TCP SPT=443 DPT=43410 "
    "WINDOW=16 RES=0x00 ACK PSH URGP=0 ",
    "[UFW BLOCK] IN=wlan0 OUT= MAC= SRC=10.121.203.138 DST=224.0.0.251 LEN=32 TOS=0x00 PREC=0xC0 "
    "TTL=1 ID=0 DF PROTO=2 ",
    "[UFW BLOCK] IN=wlan0 OUT= MAC= SRC=fe80:0000:0000:0000:2fd0:62ed:b1b3:fa01 "
    "DST=ff02:0000:0000:0000:0000:0000:0001:0003 LEN=79 TC=0 HOPLIMIT=255 FLOWLBL=670203 "
    "PROTO=UDP SPT=5355 DPT=5355 LEN=39 ",
)


def kernel(message, priority="4"):
    return {"_TRANSPORT": "kernel", "PRIORITY": priority, "MESSAGE": message, "__CURSOR": "c-" + message[:12]}


class FirewallEventTests(unittest.TestCase):
    def test_recorded_inbound_blocks_are_security_events_not_problems(self):
        for message in RECORDED_UFW:
            self.assertEqual(guard.security_event(kernel(message)), message)
            self.assertIsNone(guard.problem(kernel(message)))

    def test_outbound_and_forwarded_blocks_still_stop(self):
        inbound = RECORDED_UFW[0]
        for message in (inbound.replace("IN=wlan0 OUT= ", "IN= OUT=wlan0 "),
                        inbound.replace("IN=wlan0 OUT= ", "IN=wlan0 OUT=eth0 ")):
            self.assertIsNone(guard.security_event(kernel(message)))
            self.assertEqual(guard.problem(kernel(message)), message)

    def test_other_priorities_and_transports_are_not_exempt(self):
        for priority in ("0", "1", "2", "3"):
            self.assertIsNone(guard.security_event(kernel(RECORDED_UFW[0], priority)))
            self.assertTrue(guard.problem(kernel(RECORDED_UFW[0], priority)))
        forged = {"_TRANSPORT": "syslog", "PRIORITY": "4", "MESSAGE": RECORDED_UFW[0]}
        self.assertIsNone(guard.security_event(forged))

    def test_other_ufw_actions_and_generic_priority4_warnings_still_stop(self):
        for message in (RECORDED_UFW[0].replace("UFW BLOCK", "UFW AUDIT"),
                        RECORDED_UFW[0].replace("UFW BLOCK", "UFW LIMIT BLOCK"),
                        RECORDED_UFW[0].replace("UFW BLOCK", "UFW ALLOW"),
                        "[UFW BLOCK]", "WARNING: CPU: 3 PID: 1 at kernel/fake.c:1",
                        "usb 1-2: device descriptor read/64, error -71"):
            self.assertIsNone(guard.security_event(kernel(message)))
            self.assertEqual(guard.problem(kernel(message)), message)

    def test_driver_fault_and_crash_text_in_firewall_form_still_stops(self):
        base = "[UFW BLOCK] IN=wlan0 OUT= SRC=10.0.0.1 DST=10.0.0.2 LEN=40 PROTO=TCP "
        for suffix in ("GPU HANG", "i915 reset", "drm timeout", "NVRM Xid 31", "nvidia fail",
                       "segfault at 18", "general protection", "Out of memory", "hung task",
                       "mesa error", "SIGSEGV", "kwin frozen", "stall", "wedged"):
            message = base + suffix
            self.assertIsNone(guard.security_event(kernel(message)), suffix)
            self.assertEqual(guard.problem(kernel(message)), message, suffix)
        for message in ("[UFW BLOCK] IN=nvidia0 OUT= SRC=10.0.0.1 DST=10.0.0.2 LEN=40 PROTO=TCP ",
                        RECORDED_UFW[0] + "\ni915 0000:00:02.0: [drm] *ERROR* Atomic update failure",
                        "i915 [drm] *ERROR* " + RECORDED_UFW[0]):
            self.assertIsNone(guard.security_event(kernel(message)))
            self.assertTrue(guard.problem(kernel(message)))
        self.assertEqual(guard.problem({"_TRANSPORT": "kernel", "PRIORITY": "4", "MESSAGE": [1, 2]}),
                         "unreadable journal message")

    def health(self, directory, batch):
        reader = lambda cursor=None: (([], "c0") if cursor is None else (batch, "c1"))
        return guard.Health(Path(directory) / "state.json", reader=reader)

    def test_health_records_event_without_stopping(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(directory, [kernel(RECORDED_UFW[0])])
            health.check()
            state = json.loads((Path(directory) / "state.json").read_text())
        self.assertIsNone(state["stopped"])
        self.assertEqual(state["securityEvents"], [{"cursor": "c-" + RECORDED_UFW[0][:12], "message": RECORDED_UFW[0]}])

    def test_mixed_batch_stops_on_gpu_and_keeps_event_record(self):
        gpu = "i915 0000:00:02.0: [drm] *ERROR* Atomic update failure on pipe A"
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(directory, [kernel(RECORDED_UFW[0]), kernel(gpu, "3")])
            with self.assertRaises(RuntimeError):
                health.check()
            state = json.loads((Path(directory) / "state.json").read_text())
        self.assertEqual(state["stopped"], gpu)
        self.assertEqual(len(state["securityEvents"]), 1)

    def test_outbound_block_batch_stops(self):
        outbound = RECORDED_UFW[0].replace("IN=wlan0 OUT= ", "IN= OUT=wlan0 ")
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            health = self.health(directory, [kernel(outbound)])
            with self.assertRaises(RuntimeError):
                health.check()
            state = json.loads((Path(directory) / "state.json").read_text())
        self.assertEqual(state["stopped"], outbound)
        self.assertNotIn("securityEvents", state)


if __name__ == "__main__":
    unittest.main()
