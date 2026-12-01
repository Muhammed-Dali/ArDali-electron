#!/usr/bin/env python3
"""Classify safe-gui-test.sh kernel problem lines (journalctl -k -o short-precise).

Reads lines on stdin; writes one line per input to stdout:
  "TIMING\t<line>" for the exact one-frame i915 display-timing record the
                   health guard records without a STOP (display_timing_event
                   in system-health-guard.py, the single authority);
  "KEEP\t<line>"   for everything else (the runner stops on it).
A line that is not in the strict short-precise kernel form is KEEP. Rate
(more than two such records in 600 s) is the guard's decision: the runner
always runs under the guard, which reads the same journal with full fields.
Any failure exits non-zero; the runner then keeps every line (fail closed).
"""
import re
import runpy
import sys
from pathlib import Path

# "Kas 18 18:29:08.527229 cachyos-x8664 kernel: <message>" (any locale month).
LINE = re.compile(r"\S{1,16} {1,2}[0-9]{1,2} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{6} [A-Za-z0-9._-]{1,64} kernel: (.*)",
                  re.ASCII | re.DOTALL)


def main():
    guard = runpy.run_path(str(Path(__file__).with_name("system-health-guard.py")))
    timing = guard["display_timing_event"]
    out = []
    for raw in sys.stdin.read().split("\n"):
        if not raw:
            continue
        match = LINE.fullmatch(raw)
        # Kernel records only: drm_err() is KERN_ERR (priority 3).
        entry = {"_TRANSPORT": "kernel", "PRIORITY": "3", "MESSAGE": match.group(1)} if match else None
        out.append(("TIMING\t" if entry and timing(entry) else "KEEP\t") + raw)
    sys.stdout.write("".join(line + "\n" for line in out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
