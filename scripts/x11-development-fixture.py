#!/usr/bin/env python3
"""Development-only, motorless X11 fixture. Never a health/acceptance result.

Only fixed commands are supported. The child sees system libraries, two test
binaries and a fresh evidence directory, not the checkout, Gecko runtime,
personal home, host devices, processes, sockets or network. No guard is called.
Missing sandbox support is a failure, with no fallback. A failed run is latched
in its own immutable-to-reuse directory; it cannot update real health state.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import resource
import signal
import stat
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / 'build/x11-development'
SCHEMA = 'dalinira-development-only-v1'


def protected():
    paths = [ROOT / 'scripts/system-health-guard.py', ROOT / 'scripts/health_recovery.py']
    paths += list((ROOT / 'scratch').glob('system-health-guard.json*'))
    paths += [p for d in (ROOT / 'scratch').glob('health-recovery-*')
              for p in d.rglob('*') if p.is_file()]
    result = {}
    for p in paths:
        info = p.lstat()
        result[str(p)] = [info.st_mode, info.st_uid, info.st_gid, info.st_nlink,
                          info.st_size, info.st_mtime_ns,
                          hashlib.sha256(p.read_bytes()).hexdigest() if stat.S_ISREG(info.st_mode)
                          else os.readlink(p) if p.is_symlink() else None]
    return result


PROBE = r'''
import os, socket
from pathlib import Path
assert not Path('/dev/dri').exists()
assert not list(Path('/dev').glob('nvidia*'))
assert not Path('/run/user').exists()
assert not Path('/home').exists() and not Path('/root').exists()
assert not Path('/sys').exists()
assert not Path('/usr/lib/firefox/libxul.so').exists()
assert 'DISPLAY' not in os.environ and 'WAYLAND_DISPLAY' not in os.environ
assert 'DALINIRA_GECKO_HOST_TESTS' not in os.environ
assert not list(Path('/tmp/.X11-unix').glob('*'))
for path in ('/checkout/scripts/system-health-guard.py',
             '/checkout/scratch/system-health-guard.json',
             '/checkout/build/gecko-host/omni.ja'):
    try:
        open(path, 'wb').close()
        raise AssertionError('protected path writable: '+path)
    except OSError:
        pass
s=socket.socket(socket.AF_UNIX)
try:
    s.connect('\0/tmp/.X11-unix/X0')
    raise AssertionError('host abstract X11 reachable')
except OSError:
    pass
assert set(os.listdir('/sys/class/drm')) == set() if Path('/sys/class/drm').exists() else True
assert Path('/proc/1/root').resolve() == Path('/')
Path('/evidence/probe-passed').write_text('development-only containment PASS\n')
'''
PROBE += '\nassert not Path('+repr(str(ROOT))+').exists()\n'

FIXTURE = r'''
set -eu
test ! -e /dev/dri
mkdir -m 700 /tmp/home /tmp/runtime
mkdir -m 1777 /tmp/.X11-unix
python3 -c "$1"
export QT_QPA_PLATFORM=xcb HOME=/tmp/home XDG_RUNTIME_DIR=/tmp/runtime
export XDG_CONFIG_HOME=/tmp/home/config XDG_DATA_HOME=/tmp/home/data
export XDG_CACHE_HOME=/tmp/home/cache XDG_STATE_HOME=/tmp/home/state
export DALINIRA_SEALED_STARTUP=1 DALINIRA_GECKO_HOST_TESTS=1
export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
export __GLX_VENDOR_LIBRARY_NAME=mesa LIBGL_ALWAYS_SOFTWARE=1
exec xvfb-run -a -e /evidence/xvfb.log -s '-screen 0 1920x1080x24 -nolisten tcp' sh -ec '
  /fixture/wm --wm > /evidence/wm.log 2>&1 & wm=$!
  trap "kill $wm 2>/dev/null || true" EXIT
  i=0
  until grep -q TEST-WM-READY /evidence/wm.log; do
    i=$((i+1)); test "$i" -lt 100; sleep 0.05
  done
  export DALINIRA_FIXTURE_WM_PID=$wm
  /fixture/test --x11-wm-resize-fixture
'
'''


def command(out, mode):
    args = ['bwrap', '--unshare-all', '--die-with-parent', '--new-session',
            '--cap-drop', 'ALL', '--tmpfs', '/']
    for name in ('bin', 'sbin', 'lib', 'lib64'):
        p = Path('/') / name
        if p.is_symlink():
            args += ['--symlink', os.readlink(p), str(p)]
        elif p.exists():
            args += ['--ro-bind', str(p), str(p)]
    args += ['--ro-bind', '/usr', '/usr', '--ro-bind', '/etc', '/etc',
             '--proc', '/proc', '--dev', '/dev', '--tmpfs', '/tmp',
             '--tmpfs', '/run', '--dir', '/fixture',
             '--ro-bind', str(ROOT / 'build/dalinira-browser-gecko-startup-window-test'), '/fixture/test',
             '--ro-bind', str(ROOT / 'build/dalinira-x11-window-timeline'), '/fixture/wm',
             '--bind', str(out), '/evidence', '--clearenv',
             '--setenv', 'PATH', '/usr/bin:/bin', '--setenv', 'LANG', 'C.UTF-8',
             '--setenv', 'DBUS_SESSION_BUS_ADDRESS', 'disabled:', '--chdir', '/evidence']
    # System Firefox is not a development runtime either.
    if Path('/usr/lib/firefox').is_dir():
        args += ['--tmpfs', '/usr/lib/firefox']
    if mode == 'wayland-frame':
        args += ['--ro-bind', str(ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_frame'),
                 '/fixture/frame']
        return args + ['--', '/bin/sh', '-ec', 'python3 -c "$1"; exec /fixture/frame', 'sh', PROBE]
    if mode == 'wayland-dmabuf-admission':
        args += ['--ro-bind', str(ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_dmabuf'),
                 '/fixture/dmabuf-admission']
        return args + ['--', '/bin/sh', '-ec', 'python3 -c "$1"; exec /fixture/dmabuf-admission', 'sh', PROBE]
    if mode == 'gecko-native-seal':
        args += ['--ro-bind', str(ROOT / 'build/native-integration-20261117/wayland/tst_gecko_native_frame_seal'),
                 '/fixture/native-seal']
        return args + ['--', '/bin/sh', '-ec', 'python3 -c "$1"; exec /fixture/native-seal', 'sh', PROBE]
    if mode == 'wayland-gpu-device-refusals':
        args += ['--ro-bind', str(ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_gpu_device'),
                 '/fixture/gpu-device-refusals']
        return args + ['--', '/bin/sh', '-ec', 'python3 -c "$1"; exec /fixture/gpu-device-refusals', 'sh', PROBE]
    if mode in ('fixture', 'legacy-completion-control'):
        script = FIXTURE if mode == 'fixture' else FIXTURE.replace(
            '/fixture/test --x11-wm-resize-fixture',
            '/fixture/test --x11-wm-resize-fixture --fixture-legacy-completion-control')
        return args + ['--', '/bin/sh', '-ec', script, 'sh', PROBE]
    if mode == 'probe':
        return args + ['--', '/usr/bin/python3', '-c', PROBE]
    if mode == 'failure':
        return args + ['--', '/bin/sh', '-c', 'exit 77']
    if mode == 'timeout':
        return args + ['--', '/usr/bin/sleep', '30']
    raise ValueError('unsupported development mode')


def run(name, mode='fixture'):
    if not name or any(c not in 'abcdefghijklmnopqrstuvwxyz0123456789-_' for c in name):
        raise ValueError('use a simple, fresh run name')
    # No caller-selected evidence path, symlink or reuse can reach audit files.
    if OUTPUT.is_symlink() or OUTPUT.parent.is_symlink():
        raise ValueError('symlink output root refused')
    OUTPUT.mkdir(mode=0o700, exist_ok=True)
    out = OUTPUT / name
    out.mkdir(mode=0o700)  # exclusive; a local failure is never reset/reused
    before = protected()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    result = dict(schema=SCHEMA, acceptanceEligible=False, mode=mode,
                  status='FAIL', stopped=True, reason='sandbox not completed')
    result['artifacts'] = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                           for p in (Path(__file__), ROOT / 'build/dalinira-browser-gecko-startup-window-test',
                                     ROOT / 'build/dalinira-x11-window-timeline')}
    if mode == 'wayland-frame':
        p = ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_frame'
        result['artifacts'][str(p.relative_to(ROOT))] = hashlib.sha256(p.read_bytes()).hexdigest()
    if mode == 'wayland-dmabuf-admission':
        p = ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_dmabuf'
        result['artifacts'][str(p.relative_to(ROOT))] = hashlib.sha256(p.read_bytes()).hexdigest()
    if mode == 'gecko-native-seal':
        p = ROOT / 'build/native-integration-20261117/wayland/tst_gecko_native_frame_seal'
        result['artifacts'][str(p.relative_to(ROOT))] = hashlib.sha256(p.read_bytes()).hexdigest()
    if mode == 'wayland-gpu-device-refusals':
        p = ROOT / 'build/native-integration-20261117/wayland/tst_gecko_wayland_gpu_device'
        result['artifacts'][str(p.relative_to(ROOT))] = hashlib.sha256(p.read_bytes()).hexdigest()
    try:
        with (out / 'console.log').open('x') as log:
            p = subprocess.Popen(command(out, mode), stdout=log, stderr=subprocess.STDOUT,
                                 close_fds=True, start_new_session=True)
            try:
                rc = p.wait(timeout=1 if mode == 'timeout' else 90)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                p.wait()
                raise RuntimeError('development command timeout')
            result.update(exitCode=rc, reason='development command exit '+str(rc))
            if rc == 0:
                result.update(status='PASS', stopped=False)
    except (OSError, RuntimeError) as error:
        result['reason'] = str(error)
    unchanged = protected() == before
    result['protectedStateUnchanged'] = unchanged
    if not unchanged:
        result.update(status='FAIL', stopped=True, reason='protected state changed')
    with (out / 'result.json').open('x') as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result))
    return 0 if result['status'] == 'PASS' else 1


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('name')
    parser.add_argument('--mode', choices=('fixture', 'legacy-completion-control', 'wayland-frame', 'wayland-dmabuf-admission', 'gecko-native-seal', 'wayland-gpu-device-refusals', 'probe', 'failure', 'timeout'), default='fixture')
    a = parser.parse_args()
    try:
        sys.exit(run(a.name, a.mode))
    except (OSError, ValueError) as e:
        print('FAIL development runner: '+str(e), file=sys.stderr)
        sys.exit(1)
