#!/usr/bin/env python3
"""Security regression gate for DaliNira's security baselines.

The security baselines (browser/native/tests/security_baseline_test.cpp) stay
as they are: they report every case and exit 3 while recorded vulnerabilities
(KNOWN_FAIL) remain, so they keep showing the unresolved security debt. This
gate answers a different question: did anything CHANGE against the reviewed,
versioned record of findings (browser/native/tests/security_known_findings.json)?

For one baseline mode it runs the same command as the baseline test and fails
(exit 1) when:
  * the baseline reports FAIL or UNEXPECTED_PASS (its exit status 1): a
    regression, or a recorded vulnerability that is fixed but still recorded;
  * it crashes, times out or exits with any status other than 0 or 3;
  * the case inventory differs from the record: a case is new, missing, or
    has another status (e.g. a PASS case became UNTESTED or LIMITATION, or a
    new KNOWN_FAIL appeared without a reviewed record);
  * a recorded KNOWN_FAIL or LIMITATION does not show its recorded evidence.
It exits 77 (skipped) only when the baseline itself reports skipped (77).

Passing this gate is NOT a security pass: it prints the unresolved known
vulnerabilities every time.

  security_regression_gate.py --manifest FILE --mode MODE -- COMMAND...
  security_regression_gate.py --record DRAFT --mode MODE -- COMMAND...   (draft only)
  security_regression_gate.py --self-test
"""
import json
import os
import re
import subprocess
import sys
import tempfile

CASE_RE = re.compile(r"^CASE (\S+) (PASS|KNOWN_FAIL|LIMITATION|UNTESTED|FAIL|UNEXPECTED_PASS)\b(.*)$")
SUMMARY_PREFIX = "SECURITY-BASELINE "
TIMEOUT_SECONDS = 900


def run_baseline(command):
    """Returns (exit status or None on timeout, {id: (status, text)}, summary dict or None, output)."""
    try:
        completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   timeout=TIMEOUT_SECONDS, check=False)
    except subprocess.TimeoutExpired as expired:
        return None, {}, None, (expired.stdout or b"").decode("utf-8", "replace")
    output = completed.stdout.decode("utf-8", "replace")
    cases, summary = {}, None
    for line in output.splitlines():
        match = CASE_RE.match(line)
        if match:
            cases[match.group(1)] = (match.group(2), match.group(3))
        elif line.startswith(SUMMARY_PREFIX):
            try:
                summary = json.loads(line[len(SUMMARY_PREFIX):])
            except ValueError:
                summary = None
    return completed.returncode, cases, summary, output


def check(manifest, mode, exit_status, cases, summary):
    """Returns (problems, known) for one mode."""
    problems = []
    if exit_status is None:
        return ["the baseline timed out"], []
    if exit_status == 1:
        problems.append("the baseline reports an UNEXPECTED RESULT (FAIL or UNEXPECTED_PASS): a regression, "
                        "or a recorded vulnerability is fixed and its record must be reviewed")
    elif exit_status not in (0, 3):
        problems.append(f"the baseline exited with status {exit_status} (crash or error), not 0 or 3")
    if summary is None:
        problems.append("the baseline printed no SECURITY-BASELINE summary")
    elif summary.get("mode") != mode:
        problems.append(f"the baseline summary is for mode {summary.get('mode')!r}, not {mode!r}")
    else:
        # The per-case lines and the summary must agree.
        from_summary = {case: status for status, ids in summary.get("cases", {}).items() for case in ids}
        if from_summary != {case: value[0] for case, value in cases.items()}:
            problems.append("the CASE lines and the SECURITY-BASELINE summary disagree")

    record = manifest.get("modes", {}).get(mode)
    if record is None:
        return problems + [f"no reviewed record for mode {mode!r} in the manifest"], []
    expected = record.get("cases", {})
    for case, status in sorted(expected.items()):
        if case not in cases:
            problems.append(f"{case}: recorded as {status}, not reported any more (coverage changed)")
        elif cases[case][0] != status:
            problems.append(f"{case}: recorded as {status}, now {cases[case][0]}")
    for case, (status, _) in sorted(cases.items()):
        if case not in expected:
            problems.append(f"{case}: new case reported as {status}, not in the reviewed record")
    known = []
    for finding in manifest.get("findings", []) + manifest.get("limitations", []):
        if finding.get("mode") != mode:
            continue
        case = finding["id"]
        if expected.get(case) not in ("KNOWN_FAIL", "LIMITATION"):
            problems.append(f"{case}: the manifest's finding is not recorded as KNOWN_FAIL/LIMITATION for this mode")
            continue
        if case in cases and cases[case][0] == expected[case]:
            evidence = finding.get("evidence", "")
            if evidence and evidence not in cases[case][1]:
                problems.append(f"{case}: recorded evidence {evidence!r} not shown (now {cases[case][1].strip()!r})")
        if expected.get(case) == "KNOWN_FAIL":
            known.append(finding)
    for case, status in expected.items():
        if status in ("KNOWN_FAIL", "LIMITATION") and not any(
                f["id"] == case and f.get("mode") == mode for f in manifest.get("findings", []) + manifest.get("limitations", [])):
            problems.append(f"{case}: recorded as {status} without a finding entry (id, evidence, severity)")
    return problems, known


def gate(manifest_path, mode, command):
    with open(manifest_path, encoding="utf-8") as handle:
        manifest = json.load(handle)
    exit_status, cases, summary, output = run_baseline(command)
    if exit_status == 77:
        print(f"SECURITY REGRESSION GATE ({mode}): SKIPPED, the baseline itself was skipped (exit 77)")
        print(output[-2000:])
        return 77
    problems, known = check(manifest, mode, exit_status, cases, summary)
    version = manifest.get("version", "?")
    print(f"SECURITY REGRESSION GATE ({mode}) against known findings {version}: baseline exit {exit_status}")
    for case in sorted(cases):
        print(f"  {case}: {cases[case][0]}")
    if problems:
        print(output[-4000:])
        for problem in problems:
            print(f"  REGRESSION-GATE-PROBLEM {problem}")
        print(f"=== SECURITY REGRESSION GATE ({mode}): FAILED ({len(problems)} problem(s)) ===")
        return 1
    for finding in known:
        print(f"  UNRESOLVED {finding['id']} [{finding.get('severity', '?')}] {finding.get('summary', '')}")
    print(f"=== SECURITY REGRESSION GATE ({mode}): NO CHANGE AGAINST {version}; "
          f"{len(known)} KNOWN VULNERABILITIES REMAIN UNRESOLVED (this is not a security pass) ===")
    return 0


def record(draft_path, mode, command):
    """Writes a DRAFT inventory for review; never the reviewed manifest itself."""
    exit_status, cases, summary, output = run_baseline(command)
    draft = {}
    if os.path.exists(draft_path):
        with open(draft_path, encoding="utf-8") as handle:
            draft = json.load(handle)
    draft.setdefault("modes", {})[mode] = {
        "baselineExit": exit_status,
        "cases": {case: value[0] for case, value in sorted(cases.items())},
        "details": {case: value[1].strip() for case, value in sorted(cases.items()) if value[0] != "PASS"},
    }
    with open(draft_path, "w", encoding="utf-8") as handle:
        json.dump(draft, handle, indent=2, sort_keys=True)
        handle.write("\n")
    print(f"recorded draft for {mode} (baseline exit {exit_status}, {len(cases)} cases) in {draft_path}")
    return 0 if exit_status in (0, 3) else 1


def self_test():
    """The gate's own decisions, on fake baselines (no engine, no network)."""
    manifest = {
        "schema": 1, "version": "selftest",
        "modes": {"fake": {"cases": {"A": "PASS", "K": "KNOWN_FAIL", "L": "LIMITATION", "U": "UNTESTED"}}},
        "findings": [{"id": "K", "mode": "fake", "evidence": "flag=TRUE", "severity": "high"}],
        "limitations": [{"id": "L", "mode": "fake", "evidence": "documented"}],
    }
    def baseline(lines, status):
        cases = {}
        for line in lines:
            match = CASE_RE.match(line)
            if match:
                cases.setdefault(match.group(2), []).append(match.group(1))
        summary = SUMMARY_PREFIX + json.dumps({"mode": "fake", "cases": cases})
        script = "\n".join(f"echo {json.dumps(l)}" for l in lines + [summary]) + f"\nexit {status}\n"
        return ["sh", "-c", script]
    good = ["CASE A PASS | ok", "CASE K KNOWN_FAIL | bad | flag=TRUE", "CASE L LIMITATION | documented", "CASE U UNTESTED | x"]
    scenarios = [
        ("unchanged known findings pass the gate", good, 3, 0),
        ("a regression (FAIL, exit 1) fails", good[:1] + ["CASE A2 FAIL | broke"] + good[1:], 1, 1),
        ("a fixed known finding (UNEXPECTED_PASS) fails until the record is reviewed",
         [good[0], "CASE K UNEXPECTED_PASS | fixed"] + good[2:], 1, 1),
        ("a new KNOWN_FAIL without a reviewed record fails", good + ["CASE N KNOWN_FAIL | new"], 3, 1),
        ("a PASS case turning UNTESTED fails", ["CASE A UNTESTED | off"] + good[1:], 3, 1),
        ("a missing case fails", good[1:], 3, 1),
        ("changed evidence fails", [good[0], "CASE K KNOWN_FAIL | bad | flag=OTHER"] + good[2:], 3, 1),
        ("a crash (exit 139) fails", good, 139, 1),
        ("a skipped baseline is reported skipped", [], 77, 77),
    ]
    failures = 0
    with tempfile.TemporaryDirectory() as directory:
        path = os.path.join(directory, "manifest.json")
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(manifest, handle)
        for name, lines, status, expected in scenarios:
            with open(os.devnull, "w", encoding="utf-8") as sink:
                stdout, sys.stdout = sys.stdout, sink
                try:
                    result = gate(path, "fake", baseline(lines, status))
                finally:
                    sys.stdout = stdout
            ok = result == expected
            failures += not ok
            print(f"{'PASS' if ok else 'FAIL'} {name} (gate exit {result}, expected {expected})")
    print(f"=== SECURITY REGRESSION GATE SELF-TEST: {len(scenarios) - failures}/{len(scenarios)} PASSED ===")
    return 1 if failures else 0


def main(argv):
    if argv[1:] == ["--self-test"]:
        return self_test()
    args, command = argv[1:], []
    if "--" in args:
        index = args.index("--")
        args, command = args[:index], args[index + 1:]
    options = dict(zip(args[0::2], args[1::2]))
    mode = options.get("--mode")
    if not mode or not command or ("--manifest" in options) == ("--record" in options):
        print(__doc__)
        return 2
    if "--record" in options:
        return record(options["--record"], mode, command)
    return gate(options["--manifest"], mode, command)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
