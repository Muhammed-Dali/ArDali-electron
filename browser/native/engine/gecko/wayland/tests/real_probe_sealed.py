#!/usr/bin/env python3
"""Separate-authorized real Gecko probe; no desktop display, GPU or egress.

Usage: real_probe_sealed.py BINARY GRE HOST_APP NEW_EVIDENCE_DIR [DPR]
Requires DALINIRA_GECKO_HOST_TESTS=1 and DALINIRA_REAL_WAYLAND_ACCEPTANCE=1.
Never called by the engine-free runner or default CTest configuration.
"""
import hashlib
import json
import os
from pathlib import Path
import resource
import subprocess
import sys

REPO = Path(__file__).resolve().parents[6]
sys.path.insert(0, str(REPO / 'browser/native/tests'))
from developer_picker_gui_supervisor import socket_directories


def main():
    synthetic = '--synthetic' in sys.argv[1:]
    arguments = [arg for arg in sys.argv[1:] if arg != '--synthetic']
    if not synthetic and any(os.environ.get(key) != '1' for key in
           ('DALINIRA_GECKO_HOST_TESTS', 'DALINIRA_REAL_WAYLAND_ACCEPTANCE')):
        print('UNTESTED: separate real-Gecko authorization and both explicit gates required')
        return 77
    if len(arguments) not in (4, 5):
        raise SystemExit(__doc__)
    binary, gre, app, evidence = [Path(p).resolve() for p in arguments[:4]]
    scale = arguments[4] if len(arguments) == 5 else '1'
    if scale not in ('1', '1.5', '2'):
        raise SystemExit('REFUSED: DPR must be 1, 1.5 or 2')
    audit = binary.name == 'dng_wayland_shm_audit_probe'
    if binary.name not in ('dng_wayland_real_probe', 'dng_wayland_shm_audit_probe') or not all(p.is_relative_to(REPO) for p in (binary, gre, app)):
        raise SystemExit('REFUSED: only the reviewed probe and runtime/application inside this checkout')
    if audit and not synthetic and os.environ.get('DALINIRA_WAYLAND_SHM_AUDIT') != '1':
        raise SystemExit('REFUSED: separate SHM audit authorization and explicit third gate required')
    if synthetic:
        known = binary.parent / 'dng_wayland_synthetic_host'
        if hashlib.sha256(known.read_bytes()).digest() != hashlib.sha256((gre / 'firefox').read_bytes()).digest():
            raise SystemExit('REFUSED: synthetic mode must use the exact synthetic Qt host binary')
    if not evidence.is_relative_to(REPO / 'build') or (evidence.exists() and any(evidence.iterdir())):
        raise SystemExit('REFUSED: evidence must be a fresh directory under this checkout/build')
    evidence.mkdir(parents=True, mode=0o700, exist_ok=True)
    evidence.chmod(0o700)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    args = ['bwrap', '--unshare-all', '--die-with-parent', '--new-session', '--tmpfs', '/']
    for name in sorted(os.listdir('/')):
        if os.path.islink('/' + name):
            args += ['--symlink', os.readlink('/' + name), '/' + name]
    # Mount only the reviewed binaries, GRE and app; source checkouts and
    # historical profile/evidence trees are unnecessary inside the probe.
    readonly = ['/usr', '/etc', '/sys'] + list(dict.fromkeys(map(str, (binary.parent, gre, app))))
    for path in readonly:
        args += ['--ro-bind', path, path]
    args += ['--proc', '/proc', '--dev', '/dev', '--tmpfs', '/tmp', '--tmpfs', '/run',
             '--tmpfs', '/var', '--dir', '/var/tmp', '--symlink', '../run', '/var/run',
             '--bind', str(evidence), '/evidence']
    for directory in socket_directories([p for p in readonly if p != '/sys'], [str(evidence)]):
        args += ['--tmpfs', directory]
    args += ['--clearenv', '--setenv', 'PATH', '/usr/bin:/bin', '--setenv', 'LANG', 'C.UTF-8',
             '--setenv', 'HOME', '/tmp/home', '--setenv', 'XDG_RUNTIME_DIR', '/tmp/runtime',
             '--setenv', 'QT_QPA_PLATFORM', 'offscreen', '--setenv', 'QT_SCALE_FACTOR', scale,
             '--setenv', 'QT_FORCE_STDERR_LOGGING', '1',
             '--setenv', 'DALINIRA_WAYLAND_SHM_AUDIT', '1' if audit else '0',
             '--setenv', 'DBUS_SESSION_BUS_ADDRESS', 'disabled:', '--setenv', 'DBUS_SYSTEM_BUS_ADDRESS', 'disabled:',
             '--setenv', 'NO_AT_BRIDGE', '1', '--setenv', 'DALINIRA_GECKO_HOST_TESTS', '1',
             '--setenv', 'DALINIRA_REAL_WAYLAND_ACCEPTANCE', '1', '--chdir', '/evidence', '--',
             '/bin/sh', '-ec', 'ulimit -c 0; test ! -e /dev/dri; mkdir -m 700 /tmp/home /tmp/runtime; '
             'exec "$@"', 'sh', str(binary), '--real-gecko', '--gre', str(gre), '--host-app', str(app), '--root', '/evidence']
    if synthetic:
        args += ['--synthetic']
    (evidence / 'manifest.json').write_text(json.dumps({
        'binary': str(binary), 'binarySha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
        'greReadOnly': str(gre), 'hostApplicationReadOnly': str(app), 'parentDpr': scale,
        'privateProfile': True, 'network': 'private namespace; loopback fixture only',
        'desktopSockets': False, 'gpuDevices': False, 'geckoSandboxDisabled': False,
        'realGecko': not synthetic,
        'snapshotReferenceAudit': audit,
    }, indent=2))
    print(('SYNTHETIC HOST' if synthetic else 'REAL GECKO') + ': private PID/network/mount/Wayland; read-only checkout/runtime; no desktop/GPU/egress', flush=True)
    with (evidence / 'run.log').open('w') as log:
        try:
            result = subprocess.run(args, stdout=log, stderr=subprocess.STDOUT, timeout=240)
        except subprocess.TimeoutExpired:
            print('FAIL: sealed real probe timed out; private process namespace terminated')
            return 1
    print((evidence / 'run.log').read_text())
    result_file = evidence / 'result.json'
    accepted = result_file.exists() and json.loads(result_file.read_text()).get('passed') is True
    return result.returncode if result.returncode else int(not accepted)


if __name__ == '__main__':
    sys.exit(main())
