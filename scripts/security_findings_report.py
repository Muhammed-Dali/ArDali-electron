#!/usr/bin/env python3
"""Security findings report for CI artifacts and package builds.

Renders, as Markdown, every unresolved vulnerability of the reviewed record
(browser/native/tests/security_known_findings.json) together with what the
security baselines and the regression gate actually reported in this run
(their ctest output). It never hides a result: a baseline that failed is
listed as failed, and the report always states that production release
approval is blocked pending security review. A passing regression gate only
means "nothing changed against the record", never "secure".

  security_findings_report.py --manifest FILE [--baseline-log FILE] [--gate-log FILE] [--output FILE]

Exit status: 0 when the report was written (the report itself is not a gate).
"""
import json
import re
import sys

SEVERITY_ORDER = {"critical": 0, "high": 1, "medium": 2, "low": 3}
SUMMARY_RE = re.compile(r"=== SECURITY BASELINE \(([^)]+)\): (.+?) ===")
GATE_RE = re.compile(r"=== SECURITY REGRESSION GATE \(([^)]+)\): (.+?) ===")
SKIP_RE = re.compile(r"SECURITY REGRESSION GATE \(([^)]+)\): SKIPPED")
CTEST_RE = re.compile(r"Test\s+#\d+: (browser-security-(?:baseline|regression)-\S+) \.+\s*(\*{0,3}\S+)")


def read(path):
    if not path:
        return None
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    except OSError:
        return None


def main(argv):
    args = dict(zip(argv[1::2], argv[2::2]))
    if "--manifest" not in args:
        print(__doc__)
        return 2
    with open(args["--manifest"], encoding="utf-8") as handle:
        manifest = json.load(handle)
    baseline_log = read(args.get("--baseline-log"))
    gate_log = read(args.get("--gate-log"))
    findings = sorted((f for f in manifest.get("findings", []) if f.get("status", "unresolved") != "fixed"),
                      key=lambda f: (SEVERITY_ORDER.get(f.get("severity", "low"), 9), f["mode"], f["id"]))
    lines = [
        "# DaliNira security findings report",
        "",
        "**Production release approval: BLOCKED pending security review.**",
        f"Unresolved recorded vulnerabilities: **{len(findings)}** (record version `{manifest.get('version', '?')}`).",
        "A passing security regression gate means only that nothing changed against this record; it is not proof of security.",
        "",
        "## Unresolved vulnerabilities",
        "",
        "| Severity | Finding | Mode | Summary |",
        "| --- | --- | --- | --- |",
    ]
    for f in findings:
        lines.append(f"| {f.get('severity', '?')} | `{f['id']}` | {f['mode']} | {f.get('summary', '')} |")
    lines += ["", "## Security baselines in this run", ""]
    if baseline_log is None:
        lines.append("_No baseline output was provided: the baselines were **not run** in this report._")
    else:
        summaries = SUMMARY_RE.findall(baseline_log)
        outcomes = CTEST_RE.findall(baseline_log)
        if not summaries and not outcomes:
            lines.append("_The baseline output contains no results (not run, or failed before reporting)._")
        for mode, verdict in summaries:
            lines.append(f"- `{mode}`: {verdict}")
        for name, status in outcomes:
            if name.startswith("browser-security-baseline-"):
                lines.append(f"- ctest `{name}`: **{status.strip('*')}**")
    lines += ["", "## Security regression gate in this run", ""]
    if gate_log is None:
        lines.append("_No gate output was provided: the gate was **not run** in this report._")
    else:
        verdicts = GATE_RE.findall(gate_log)
        skipped = SKIP_RE.findall(gate_log)
        outcomes = [(n, s) for n, s in CTEST_RE.findall(gate_log) if n.startswith("browser-security-regression-")]
        if not verdicts and not skipped and not outcomes:
            lines.append("_The gate output contains no results (not run, or failed before reporting)._")
        for mode, verdict in verdicts:
            lines.append(f"- `{mode}`: {verdict}")
        for mode in skipped:
            lines.append(f"- `{mode}`: SKIPPED (the baseline itself was skipped; not a pass)")
        for name, status in outcomes:
            lines.append(f"- ctest `{name}`: **{status.strip('*')}**")
    report = "\n".join(lines) + "\n"
    if "--output" in args:
        with open(args["--output"], "w", encoding="utf-8") as handle:
            handle.write(report)
    sys.stdout.write(report)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
