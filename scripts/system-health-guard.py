#!/usr/bin/env python3
"""Guard one test/build command; share --state across the entire work session.

Poll the journal during commands and retain the cursor between commands. Any
new driver error, crash, compositor stall, unreadable journal or timeout latches
a STOP on disk. The command-line runner requires an already reviewed, seeded
state; it never initializes a new cursor when that state is missing. There is
deliberately no automatic reset or retry. Review the state and system health
before starting a new monitoring session.
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import runpy
import selectors
import signal
import subprocess
import sys
import time

# A hang signature starts at a word boundary: "changed" is not a hang.
# Keep prefixes such as hanging/hangcheck, and explicitly include "hung".
KERNEL = re.compile(r"segfault|general protection|traps:|NVRM|Xid|nvidia.*(error|fail)|GPU HANG|i915.*(error|reset|\bhang|\bhung\b)|amdgpu.*(error|fault|timeout)|drm.*(error|timeout)|xhci.*error|hung task|Out of memory", re.I)
DRIVER = re.compile(r"i915|\bdrm\b|nvidia|NVRM|amdgpu|GPU", re.I)
WARNING = re.compile(r"warn|error|fail|fault|timeout|timed\s*out|\bhang|\bhung\b|reset|fatal|stall|wedg", re.I)
GRAPHICS = re.compile(r"mesa|libegl|libgl|\begl\b|\bglx\b|GLXBad|\bDRI[23]?\b|render.?node", re.I)
GRAPHICS_FAILURE = re.compile(r"warn|error|fail|fatal|cannot|unable|not available|not found|GLXBad", re.I)
USER_CRASH = re.compile(r"segmentation fault|\bSIG(?:ABRT|SEGV|BUS|ILL|FPE)\b|^Aborted(?:\s|$)|assertion.*failed", re.I)
COMPOSITOR = re.compile(r"main thread was hanging|kwin.*(frozen|not responding)", re.I)
# Gecko reports software-compositor/probe failures without EGL/GLX keywords.
# Keep these critical diagnostics visible to the same fail-stop policy.
GECKO_GRAPHICS_FAILURE = re.compile(
    r"GraphicsCriticalError|\[GFX1[+-]?\].*(?:fail|error|cannot|unable)|"
    r"\b(?:RenderCompositor\w*|FireTestProcess)\b.*(?:fail|error|cannot|unable)", re.I)

# journalctl JSON otherwise replaces fields over 4096 bytes with null.
# --all retrieves them intact; these independent bounds reject, never truncate.
JOURNAL_FIELD_MAX_BYTES = 64 * 1024
JOURNAL_LINE_MAX_BYTES = 512 * 1024  # includes JSON escaping and metadata
JOURNAL_QUERY_MAX_BYTES = 8 * 1024 * 1024
JOURNAL_STDERR_MAX_BYTES = 64 * 1024
JOURNAL_QUERY_TIMEOUT = 5
JOURNAL_QUERY_ADDRESS_SPACE = 256 * 1024 * 1024

# Exact netfilter LOG form of a UFW inbound drop (empty OUT=: not forwarded, not
# outbound). The restricted character set leaves no room for driver text.
FIREWALL_INBOUND_BLOCK = re.compile(
    r"\[UFW BLOCK\] IN=[A-Za-z0-9_.-]+ OUT= (?:MAC=[0-9a-f:]* )?SRC=[0-9a-f.:]+ DST=[0-9a-f.:]+ "
    r"LEN=\d+ [A-Za-z0-9=:. ]*PROTO=[A-Za-z0-9]+(?: [A-Za-z0-9=:. ]*)?")

# Exact i915 vblank-evasion report (intel_pipe_update_end, i915 display code):
# one plane update of the integrated GPU (PCI 0000:00:02.0) finished one frame
# late. It names no hang, reset, fault or wedge; those have their own records,
# which stay STOP (KERNEL/DRIVER above). Only this exact kernel form, one frame
# late, a bounded duration and a bounded rate qualify. Review 2026-11-18: 10
# events in 11 retained boots, 280-3354 us, never followed by a GPU hang/reset.
DISPLAY_TIMING = re.compile(
    r"i915 0000:00:02\.0: \[drm\] \*ERROR\* Atomic update failure on pipe [A-D] "
    r"\(start=([0-9]{1,10}) end=([0-9]{1,10})\) time ([0-9]{1,7}) us, min ([0-9]{1,6}), max ([0-9]{1,6}), "
    r"scanline start [0-9]{1,5}, end [0-9]{1,5}", re.ASCII)
DISPLAY_TIMING_MAX_US = 20000      # a 60 Hz frame is 16.7 ms; observed maximum 3354 us
DISPLAY_TIMING_WINDOW_S = 600
DISPLAY_TIMING_MAX_IN_WINDOW = 2   # a third event within 10 minutes is a STOP
DISPLAY_TIMING_KEEP = 64


def display_timing_event(entry):
    """One late display update: recorded, rate-bounded, not a health STOP by itself."""
    message = entry.get("MESSAGE", "")
    if not (isinstance(message, str) and entry.get("_TRANSPORT") == "kernel"
            and str(entry.get("PRIORITY", "")) == "3"):
        return None
    match = DISPLAY_TIMING.fullmatch(message)
    if not match:
        return None
    start, end, took, low, high = (int(x) for x in match.groups())
    if end != start + 1 or took > DISPLAY_TIMING_MAX_US or not 0 < low <= high:
        return None
    return message


def display_timing_burst(times_s):
    """True when more than the allowed number of events fall inside one window."""
    times_s = sorted(times_s)
    for i, t in enumerate(times_s):
        if sum(1 for u in times_s[i:] if u - t <= DISPLAY_TIMING_WINDOW_S) > DISPLAY_TIMING_MAX_IN_WINDOW:
            return True
    return False


def _entry_time_s(entry):
    value = entry.get("__REALTIME_TIMESTAMP")
    if isinstance(value, str) and value.isdigit():
        return int(value) / 1e6
    return time.time()


def security_event(entry):
    """Ordinary inbound firewall drop: recorded separately, never a health STOP.

    Only kernel priority 4 in the exact form above qualifies. Any other priority-4
    kernel message, outbound/forwarded drop, other UFW action, or text matching a
    driver/crash/graphics pattern stays a problem.
    """
    message = entry.get("MESSAGE", "")
    if (isinstance(message, str)
            and entry.get("_TRANSPORT") == "kernel"
            and str(entry.get("PRIORITY", "")) == "4"
            and FIREWALL_INBOUND_BLOCK.fullmatch(message)
            and not any(p.search(message) for p in (KERNEL, DRIVER, WARNING, GRAPHICS, USER_CRASH, COMPOSITOR))):
        return message
    return None


def problem(entry):
    message = entry.get("MESSAGE")
    if not isinstance(message, str):
        return "unreadable journal message"
    if security_event(entry) or display_timing_event(entry):
        return None
    priority = str(entry.get("PRIORITY", ""))
    kernel_problem = (KERNEL.search(message)
                      or (DRIVER.search(message) and WARNING.search(message))
                      or priority in {"0", "1", "2", "3", "4"})
    if ((entry.get("_TRANSPORT") == "kernel" and kernel_problem)
            or COMPOSITOR.search(message)
            or entry.get("SYSLOG_IDENTIFIER") == "systemd-coredump"):
        return message
    return None


def userspace_problem(message):
    """Conservative fail-stop policy; never suppress graphics setup failures."""
    if ((GRAPHICS.search(message) and GRAPHICS_FAILURE.search(message))
            or USER_CRASH.search(message) or GECKO_GRAPHICS_FAILURE.search(message)):
        return message
    return None


def watch_command(process, health, timeout):
    """Drain both pipes live, retaining split-line diagnostics; journal never stops."""
    deadline = time.monotonic() + timeout
    buffers = {}
    with selectors.DefaultSelector() as selector:
        for pipe, output in ((process.stdout, sys.stdout), (process.stderr, sys.stderr)):
            selector.register(pipe, selectors.EVENT_READ, output)
            buffers[pipe] = b""
        while selector.get_map() or process.poll() is None:
            health.check()
            if time.monotonic() >= deadline:
                health.stop("command timed out (including diagnostic-pipe closure)")
            for key, _ in selector.select(0.1):
                chunk = os.read(key.fileobj.fileno(), 4096)
                if chunk:
                    # Flush before checking so the failure that stops a session survives.
                    output = key.data
                    if hasattr(output, "buffer"):
                        output.buffer.write(chunk)
                    else:
                        output.write(chunk.decode("utf-8", "replace"))
                    output.flush()
                    data = buffers[key.fileobj] + chunk
                    # Per line (incl. the retained partial line): terms from
                    # different lines of one read must never combine.
                    for line in data.decode("utf-8", "replace").split("\n"):
                        if userspace_problem(line):
                            health.stop("userspace graphics/crash diagnostic: " + line.strip())
                    if len(data) > 65536:
                        health.stop("diagnostic line exceeds bounded monitor buffer")
                    buffers[key.fileobj] = data.rsplit(b"\n", 1)[-1]
                else:
                    selector.unregister(key.fileobj)
                    key.fileobj.close()
        return process.wait()


def _journal_process_limits():
    # --all may expand a field inside journalctl before any pipe bytes arrive.
    # Bound that query process too, without raising an inherited stricter limit.
    soft, hard = resource.getrlimit(resource.RLIMIT_AS)
    cap = JOURNAL_QUERY_ADDRESS_SPACE
    resource.setrlimit(resource.RLIMIT_AS,
                       (min(soft, cap) if soft != resource.RLIM_INFINITY else cap,
                        min(hard, cap) if hard != resource.RLIM_INFINITY else cap))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def _journal_output(command):
    """Bound both pipes while reading; a timeout/overflow kills the query group."""
    deadline = time.monotonic() + JOURNAL_QUERY_TIMEOUT
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               start_new_session=True, preexec_fn=_journal_process_limits)
    output, errors = bytearray(), bytearray()
    line_bytes = 0
    try:
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ, output)
            selector.register(process.stderr, selectors.EVENT_READ, errors)
            while selector.get_map() or process.poll() is None:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise subprocess.TimeoutExpired(command, JOURNAL_QUERY_TIMEOUT)
                for key, _ in selector.select(min(remaining, 0.05)):
                    chunk = os.read(key.fileobj.fileno(), 4096)
                    if not chunk:
                        selector.unregister(key.fileobj)
                        continue
                    target = key.data
                    limit = JOURNAL_QUERY_MAX_BYTES if target is output else JOURNAL_STDERR_MAX_BYTES
                    if len(target) + len(chunk) > limit:
                        raise RuntimeError("journal output exceeds bounded query size")
                    if target is output:
                        pieces = chunk.split(b"\n")
                        for i, piece in enumerate(pieces):
                            line_bytes += len(piece)
                            if line_bytes > JOURNAL_LINE_MAX_BYTES:
                                raise RuntimeError("journal JSON line exceeds bounded size")
                            if i < len(pieces) - 1:
                                line_bytes = 0
                    target.extend(chunk)
        if process.returncode:
            raise RuntimeError("journal query failed with exit " + str(process.returncode))
        # Strict decoding: replacement characters must not hide a diagnostic.
        stderr = errors.decode("utf-8", errors="strict")
        if stderr.strip():
            raise RuntimeError("journal warning: " + stderr.strip())
        return output.decode("utf-8", errors="strict")
    except BaseException:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()
        raise
    finally:
        process.stdout.close()
        process.stderr.close()


def _journal_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate journal JSON field")
        result[key] = value
    return result


def _journal_field_size(value):
    if isinstance(value, str):
        return len(value.encode("utf-8", errors="strict"))
    # Journal JSON uses arrays for repeated fields or binary byte values.
    # Critical classification fields below must still be unambiguous strings.
    if isinstance(value, list):
        if all(type(x) is int and 0 <= x <= 255 for x in value):
            return len(value)
        if all(isinstance(x, str) for x in value):
            return sum(len(x.encode("utf-8", errors="strict")) for x in value)
    raise ValueError("unreadable journal field")


def _parse_journal(text, cursor):
    if not text.endswith("\n"):
        raise RuntimeError("truncated journal output")
    entries, next_cursor, seen = [], None, set()
    for line in text.split("\n"):
        if not line.strip():
            continue
        if next_cursor is not None:
            raise RuntimeError("journal output after final cursor")
        if line.startswith("-- cursor: "):
            next_cursor = line[len("-- cursor: "):]
            continue
        entry = json.loads(line, object_pairs_hook=_journal_object)
        if not isinstance(entry, dict) or not entry:
            raise RuntimeError("malformed journal entry")
        for value in entry.values():
            if _journal_field_size(value) > JOURNAL_FIELD_MAX_BYTES:
                raise RuntimeError("journal field exceeds 65536-byte maximum")
        for name in ("MESSAGE", "__CURSOR"):
            if not isinstance(entry.get(name), str):
                raise RuntimeError("missing or unreadable journal " + name)
        for name in ("_TRANSPORT", "PRIORITY", "SYSLOG_IDENTIFIER"):
            if name in entry and not isinstance(entry[name], str):
                raise RuntimeError("ambiguous journal classification field " + name)
        position = entry["__CURSOR"]
        if not position or any(c.isspace() for c in position) or position in seen:
            raise RuntimeError("invalid or repeated journal cursor")
        seen.add(position)
        entries.append(entry)
    if not entries or not next_cursor or next_cursor != entries[-1]["__CURSOR"]:
        raise RuntimeError("journal final cursor missing or inconsistent")
    if cursor is not None:
        # An inclusive query must return the exact saved anchor. A missing or
        # vacuumed anchor must not silently seek to a later entry and skip a gap.
        if entries[0]["__CURSOR"] != cursor:
            raise RuntimeError("saved journal cursor unavailable; refusing to skip gap")
        entries = entries[1:]  # only the already inspected anchor is excluded
    return entries, next_cursor


def journal(cursor=None):
    command = ["journalctl", "-b", "--no-pager", "-q", "--all", "-o", "json", "--show-cursor"]
    command += ["--cursor", cursor] if cursor is not None else ["-n", "1"]
    return _parse_journal(_journal_output(command), cursor)


# Successor links the guard follows from the original STOP. health_recovery.py
# MAX_CHAIN is the same number, and its apply refuses a recovery that would
# create a chain the guard cannot follow (test_recovery_chain_limit.py).
RECOVERY_CHAIN_LINKS_MAX = 31


def resolve_recovered(path, limit=RECOVERY_CHAIN_LINKS_MAX + 1):
    """Follow an audited recovery reservation from a latched state.

    The original STOP file is never read for writing or changed. A reservation
    only names a candidate successor; Health(require_recovery=True) then
    validates the complete audit chain before any monitoring, and a missing or
    forged chain latches a new STOP in that successor. Returns (path, followed).
    """
    path, followed = Path(path), False
    recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
    read = recovery["read_bytes"]
    # Sealed epochs (operator-approved checkpoints beside the root STOP): every
    # sealed byte is verified, then the walk starts at the newest epoch's head with
    # a fresh per-epoch limit. Any unexpected, incomplete or changed epoch record
    # raises: the guard latches a STOP, it never falls back to an older link.
    if os.path.lexists(path):
        base = recovery["epoch_base"](path)
        if base is not None:
            path, followed = Path(base), True
    for _ in range(limit):
        if not os.path.lexists(path):
            return path, followed
        raw = read(path)
        recovery["verify_guard_checkpoint"](path, raw)
        state = json.loads(raw)
        if not state.get("stopped"):
            return path, followed
        marker = path.with_name(path.name + ".recovery-" + hashlib.sha256(raw).hexdigest() + ".json")
        if recovery["incomplete_recovery"](marker):
            raise recovery["PublicationError"](recovery["INCOMPLETE"],
                                               "incomplete recovery publication; original STOP retained")
        if not os.path.lexists(marker):
            return path, followed  # the latched STOP applies unchanged
        reference = json.loads(read(marker))
        if not isinstance(reference, dict) or not isinstance(reference.get("directory"), str):
            raise RuntimeError("invalid recovery reservation " + str(marker))
        path, followed = Path(reference["directory"]) / "state.json", True
    raise RuntimeError("recovery chain too long")


class Health:
    def __init__(self, path, reader=journal, *, require_existing=False, require_recovery=False):
        self.path, self.reader, self.require_recovery = Path(path), reader, require_recovery
        self.persistence_failed = False
        if self.path.exists():
            recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
            raw = recovery["read_bytes"](self.path)
            recovery["verify_guard_checkpoint"](self.path, raw)
            self.state = recovery["document"](raw)
        else:
            if require_existing:
                raise RuntimeError("reviewed, pre-seeded health state required; refusing to initialize a new cursor")
            _, cursor = reader()
            self.state = {"cursor": cursor, "stopped": None,
                          "boot": Path("/proc/sys/kernel/random/boot_id").read_text().strip()}
            self.save()
            print("health-guard: monitoring starts now; earlier warnings need separate review", flush=True)

    def save(self):
        recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
        try:
            recovery["save_guard_state"](self.path, (json.dumps(self.state, indent=2) + "\n").encode())
        except Exception:
            self.persistence_failed = True
            raise

    def stop(self, message):
        self.state["stopped"] = message
        self.save()
        raise RuntimeError(message)

    def check(self):
        if self.state.get("stopped"):
            raise RuntimeError("latched STOP: " + self.state["stopped"])
        recovery = None
        if self.require_recovery and "recovery" not in self.state:
            self.stop("recovery reservation points to a state without an audit chain")
        # Recovered sessions retain an immutable original STOP and approval
        # chain. Audit failure is a new STOP, never permission to fall back.
        if "recovery" in self.state or (self.path.name == "state.json" and
                                       (self.path.parent / "receipt.json").exists()):
            try:
                recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
                recovery["validate_successor"](self.path, self.state)
            except Exception as error:
                if getattr(error, "publication_status", None) in ("INCOMPLETE", "INDETERMINATE"):
                    raise
                self.stop("recovery audit validation failed: " + str(error))
        if self.state.get("boot") != Path("/proc/sys/kernel/random/boot_id").read_text().strip():
            self.stop("boot changed; review health before a new monitoring session")
        try:
            # Verify the saved cursor is still available (rotation/reboot must
            # not silently skip an unobserved interval).
            entries, cursor = self.reader(self.state["cursor"])
            if recovery is not None:
                recovery["validate_live_interval"](self.state, entries, cursor)
        except Exception as error:
            self.stop("journal monitoring failed: " + str(error))
        problems = [p for entry in entries if (p := problem(entry))]
        events = [{"cursor": entry.get("__CURSOR"), "message": m} for entry in entries if (m := security_event(entry))]
        if events:
            # Saved before any STOP below so the record survives a mixed batch.
            self.state.setdefault("securityEvents", []).extend(events)
            for event in events:
                print("health-guard: recorded firewall security event (not a health STOP): " + event["message"], flush=True)
        timing = [{"cursor": entry.get("__CURSOR"), "time": _entry_time_s(entry), "message": m}
                  for entry in entries if (m := display_timing_event(entry))]
        if timing:
            recorded = self.state.setdefault("displayTimingEvents", [])
            recorded.extend(timing)
            del recorded[:-DISPLAY_TIMING_KEEP]
            for event in timing:
                print("health-guard: recorded i915 display timing event (not a health STOP): "
                      + event["message"], flush=True)
            if display_timing_burst([e["time"] for e in recorded]):
                problems.append("repeated i915 display timing failures (more than "
                                + str(DISPLAY_TIMING_MAX_IN_WINDOW) + " in "
                                + str(DISPLAY_TIMING_WINDOW_S) + " s): " + timing[-1]["message"])
        self.state["cursor"] = cursor
        self.state["lastCheckEpoch"] = time.time()
        if problems:
            self.stop(" | ".join(problems))
        self.save()


def terminate(process):
    # A GUI runner also traps TERM to clean its separately-created test session.
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(process.pid, sig)
        except ProcessLookupError:
            pass
        if sig == signal.SIGTERM:
            time.sleep(1)
    process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state", required=True)
    parser.add_argument("--timeout", type=float, default=900)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    # Apply to every child, including non-GUI CTest targets. GUI wrappers
    # alone do not cover headless tests (a core dump can stall the desktop).
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.timeout <= 0:
        parser.error("a command and positive timeout are required")
    path = Path(args.state)
    path.parent.mkdir(parents=True, exist_ok=True)
    process, health = None, None
    def interrupted(signum, frame):
        raise RuntimeError("guard interrupted by signal " + str(signum))
    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    locks = contextlib.ExitStack()
    try:
        recovery = runpy.run_path(str(Path(__file__).with_name("health_recovery.py")))
        locks.enter_context(recovery["source_lock"](path))
        # A latched original stays latched; only an audited successor
        # named by its exclusive reservation can be monitored instead.
        active, followed = resolve_recovered(path)
        if followed:
            # Same exclusivity for the successor as for the original.
            locks.enter_context(recovery["source_lock"](active))
            print("health-guard: original STOP retained; using audited recovery successor "
                  + str(active), flush=True)
        # A preceding precheck/seed may have refused a warning. Never
        # silently create a later cursor and then launch its command.
        health = Health(active, require_existing=True, require_recovery=followed)
        health.check()  # includes the gap since the previous invocation
        process = subprocess.Popen(command, start_new_session=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   close_fds=True)
        status = watch_command(process, health, args.timeout)
        health.check()  # final tail, also for a command that failed
        if status:
            health.stop("command failed with exit " + str(status))
        print("health-guard: command passed; journal clean through final check", flush=True)
        return 0
    except Exception as error:
        print("health-guard: STOP: " + str(error), file=sys.stderr, flush=True)
        if process is not None:
            terminate(process)
        if (health is not None and not health.state.get("stopped") and not health.persistence_failed
                and getattr(error, "publication_status", None) not in ("INCOMPLETE", "INDETERMINATE")):
            health.state["stopped"] = str(error)
            try:
                health.save()
            except Exception as write_error:
                print("health-guard: STOP persistence failed: " + str(write_error), file=sys.stderr, flush=True)
        return 2
    finally:
        # An unexpected monitor failure must finish stopping the child and
        # persisting its STOP before another Guard can acquire these locks.
        locks.close()


if __name__ == "__main__":
    sys.exit(main())
