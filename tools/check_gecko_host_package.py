#!/usr/bin/env python3
"""Checks a Gecko host package built without test hooks (test-hooks=off):
no test-only file, no test hook left in any entry, and the files the hooks
were removed from still parse (with Node.js, when it is installed)."""
import pathlib, shutil, subprocess, sys, tempfile, zipfile

HOOK_NAMES = [b'dng-test-hooks', b'DngNetProbe', b'DaliNiraUboTest', b'DNG-NETSTAT', b'youtube-click-', b'youtube-ad-state', b'fixture-facts',
              b'"DNG_TEST_INPUT"', b"'DNG_TEST_INPUT'"]  # read only as a string literal
TEST_ONLY_FILES = {'chrome/content/netprobe.js', 'chrome/content/DaliNiraUboTest.sys.mjs'}
import re
# The IPC allowlist and the command dispatch hold no test command.
NO_TEST_COMMANDS = {'chrome/content/ipc.js': re.compile(rb'"test_[a-z_]+"'),
                    'chrome/content/tabs.js': re.compile(rb'case "test_|msg\.type === "test_')}

# --package PACKAGER SOURCE OUTDIR UNSAVED DALI READER: build the package
# without test hooks first (as a release build does), then check it.
if sys.argv[1] == '--package':
    packager, source, outdir = sys.argv[2], sys.argv[3], pathlib.Path(sys.argv[4])
    shutil.rmtree(outdir, ignore_errors=True)
    subprocess.run([sys.executable, packager, source, str(outdir), *sys.argv[5:8], 'test-hooks=off'], check=True)
    omni = outdir / 'omni.ja'
else:
    omni = pathlib.Path(sys.argv[1])
failures = []
with zipfile.ZipFile(omni) as archive:
    names = set(archive.namelist())
    for name in sorted(TEST_ONLY_FILES & names):
        failures.append('test-only file packaged: ' + name)
    for name in sorted(names):
        data = archive.read(name)
        for hook in HOOK_NAMES:
            if hook in data:
                failures.append('test hook in %s: %s' % (name, hook.decode()))
    if b'netprobe.js' in archive.read('chrome/content/host.xhtml'):
        failures.append('host.xhtml still loads netprobe.js')
    for name, pattern in NO_TEST_COMMANDS.items():
        found = sorted(set(m.decode() for m in pattern.findall(archive.read(name))))
        if found:
            failures.append('test commands in %s: %s' % (name, ', '.join(found)))
    node = shutil.which('node')
    if node:
        with tempfile.TemporaryDirectory() as tmp:
            for name in sorted(n for n in names if n.endswith(('.js', '.mjs'))):
                path = pathlib.Path(tmp) / name.replace('/', '_')
                path.write_bytes(archive.read(name))
                # Classic scripts as a function body; modules with --check.
                check = [node, '--check', str(path)] if name.endswith('.mjs') else \
                        [node, '-e', 'new Function(require("fs").readFileSync(process.argv[1], "utf8"))', str(path)]
                result = subprocess.run(check, capture_output=True, text=True)
                if result.returncode != 0:
                    failures.append('%s does not parse: %s' % (name, result.stderr.strip()[:300]))
    else:
        print('NOTE node not found: the stripped files were not parsed')

for failure in failures:
    print('FAIL ' + failure)
if failures:
    sys.exit(1)
print('PASS Gecko host package without test hooks: %d entries' % len(names))
