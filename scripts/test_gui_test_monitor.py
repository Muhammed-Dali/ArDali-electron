#!/usr/bin/env python3
"""Offline resource-monitor regression tests: no engine, display or live /proc scan."""
import csv
import importlib.util
import pathlib
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("gui_monitor", pathlib.Path(__file__).with_name("gui-test-monitor.py"))
monitor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(monitor)


class MonitorTests(unittest.TestCase):
    def test_gecko_content_names_and_startup_fallback(self):
        for name in monitor.GECKO_CONTENT_NAMES:
            self.assertEqual(monitor.role(name, 20, 10), "web")
        for executable in monitor.GECKO_EXECUTABLES:
            for child_type in ("tab", "unknown-future-type"):
                self.assertEqual(monitor.role("firefox", 20, 10,
                    ("/gre/" + executable, "-contentproc", child_type)), "web")

    def test_host_and_helpers_do_not_consume_content_budget(self):
        self.assertEqual(monitor.role("firefox", 20, 10, ("/gre/firefox", "-app", "host.ini")), "gecko_host")
        for name in monitor.GECKO_HELPER_NAMES:
            self.assertEqual(monitor.role(name, 20, 10), "gecko_other")
        self.assertEqual(monitor.role("Socket Process", 20, 10), "network")
        for child_type in ("rdd", "utility", "gpu", "forkserver", "gmplugin", "socket"):
            expected = "network" if child_type == "socket" else "gecko_other"
            self.assertEqual(monitor.role("firefox", 20, 10,
                ("/gre/firefox", "-contentproc", child_type)), expected)

    def test_arguments_are_exact_and_legacy_guards_remain(self):
        self.assertEqual(monitor.role("python3", 20, 10, ("python3", "-contentproc", "tab")), "other")
        self.assertEqual(monitor.role("firefox", 20, 10, ("/gre/firefox", "--label=-contentproc")), "gecko_host")
        self.assertEqual(monitor.role("Web Content", 10, 10), "test")
        self.assertEqual(monitor.role("WebKitWebProces", 20, 10), "web")
        self.assertEqual(monitor.role("QtWebEngineProc", 20, 10), "qtwebengine")

    def test_unreadable_child_arguments_count_conservatively(self):
        for comm in ("firefox", "firefox-bin", "plugin-containe", "gecko-host", "dalinira-gecko-"):
            self.assertEqual(monitor.role(comm, 20, 10, ("",)), "web")

    def test_only_owned_session_arguments_are_read(self):
        def stat(pid, comm, session, state="S"):
            return f"{pid} ({comm}) {state} 1 1 {session} 0 0 0 0 0 0 0 7 8"
        files = {
            "/proc/10/stat": stat(10, "dalinira-test", 10),
            "/proc/20/stat": stat(20, "Web Content", 10),
            "/proc/30/stat": stat(30, "Web Content", 30),
            "/proc/40/stat": stat(40, "Web Content", 10, "Z"),
            "/proc/50/stat": "",  # process exit during scan
            "/proc/10/cmdline": "dalinira-test\0",
            "/proc/20/cmdline": "/gre/firefox\0-contentproc\0tab\0",
        }
        with mock.patch.object(monitor.os, "listdir", return_value=["self", "10", "20", "30", "40", "50"]), \
             mock.patch.object(monitor, "read", side_effect=lambda path: files[path]) as reader:
            procs = monitor.session_processes(10)
        self.assertEqual(set(procs), {10, 20})
        self.assertEqual(procs[20]["cpu_ticks"], 15)
        self.assertEqual(procs[20]["argv"], ("/gre/firefox", "-contentproc", "tab"))
        self.assertNotIn(mock.call("/proc/30/cmdline"), reader.call_args_list)
        self.assertNotIn(mock.call("/proc/40/cmdline"), reader.call_args_list)

    def test_existing_memory_pressure_limits_are_unchanged(self):
        limits = {"web": 2, "available": 1500, "pss": 3000, "psi": 20}
        row = {"web_processes": 2, "available_mb": 1500, "pss_mb": 3000, "psi_mem": 20}
        self.assertEqual(monitor.limit_reason(row, limits), "")
        for field, value, expected in (("web_processes", 3, "content processes"),
                                      ("available_mb", 1499, "memory available"),
                                      ("pss_mb", 3001, "MB PSS"), ("psi_mem", 21, "memory pressure")):
            self.assertIn(expected, monitor.limit_reason(dict(row, **{field: value}), limits))

    def test_gecko_content_excess_writes_stop_and_evidence(self):
        # Execute the actual sample-to-STOP path with synthetic observations.
        procs = {pid: {"comm": "Isolated Web Co", "argv": (), "cpu_ticks": 0} for pid in (20, 21, 22)}
        system = {"available_mb": 4000, "swap_used_mb": 0, "psi_mem": 0, "psi_cpu": 0, "psi_io": 0, "coredump": 0}
        with tempfile.TemporaryDirectory() as root:
            out, stop = pathlib.Path(root) / "sample.csv", pathlib.Path(root) / "stop"
            with mock.patch.object(monitor.sys, "argv", ["monitor", "--session", "10", "--out", str(out), "--stop-file", str(stop)]), \
                 mock.patch.dict(monitor.os.environ, {}, clear=True), \
                 mock.patch.object(monitor, "session_processes", return_value=procs), \
                 mock.patch.object(monitor, "memory", return_value=(1024, 512)), \
                 mock.patch.object(monitor, "gpu", return_value=({}, set())), \
                 mock.patch.object(monitor, "windows", return_value=1), \
                 mock.patch.object(monitor, "system", return_value=system), \
                 mock.patch.object(monitor.time, "sleep"), \
                 mock.patch.object(monitor.signal, "signal"), \
                 mock.patch("builtins.print"):
                with self.assertRaises(SystemExit) as raised:
                    monitor.main()
            self.assertEqual(raised.exception.code, 3)
            self.assertEqual(stop.read_text(), "3 content processes at once (limit 2)\n")
            with out.open() as evidence:
                row = next(csv.DictReader(evidence))
            self.assertEqual(row["web_processes"], "3")
            self.assertEqual(row["pss_web_mb"], "3")


if __name__ == "__main__":
    unittest.main()
