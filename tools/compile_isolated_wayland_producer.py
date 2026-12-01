#!/usr/bin/env python3
"""Syntax-check the fixed producer units; old source/object tree is read-only.

No Gecko binary is linked or run. Uses the existing configured command DB,
an include overlay for modified exports, a fresh log directory and Landlock.
"""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import resource
import runpy
import shlex
import signal
import subprocess

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / 'build/esr-native-wayland-gpu-work-20261117'
SOURCE = WORK / 'src'
OLD = ROOT / 'scratch/gecko-esr-native-20261117'
UNITS = ('NativeLayerWayland.cpp', 'RenderCompositorNative.cpp', 'RenderCompositor.cpp',
         'RendererOGL.cpp', 'WaylandSurface.cpp', 'WindowSurfaceWaylandMultiBuffer.cpp')
EXPORTS = {
    'mozilla/widget/DngFrameSeal.h': 'widget/gtk/DngFrameSeal.h',
    'mozilla/widget/WaylandSurface.h': 'widget/gtk/WaylandSurface.h',
    'mozilla/layers/NativeLayer.h': 'gfx/layers/NativeLayer.h',
    'mozilla/layers/NativeLayerWayland.h': 'gfx/layers/NativeLayerWayland.h',
    'mozilla/webrender/RenderCompositorNative.h': 'gfx/webrender_bindings/RenderCompositorNative.h',
}
iso = runpy.run_path(str(ROOT / 'scripts/isolated-test-run.py'))


def restrict():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    resource.setrlimit(resource.RLIMIT_AS, (4*1024**3, 4*1024**3))
    resource.setrlimit(resource.RLIMIT_CPU, (120, 120))
    rights = iso['handled_rights']()
    libc = iso['libc']
    if libc.prctl(iso['PR_SET_NO_NEW_PRIVS'], 1, 0, 0, 0):
        raise RuntimeError('no_new_privs failed')
    attr = iso['RulesetAttr'](rights)
    fd = libc.syscall(iso['SYS_CREATE_RULESET'], ctypes.byref(attr), ctypes.sizeof(attr), 0)
    if fd < 0:
        raise RuntimeError('Landlock unavailable; no compiler fallback')
    def allow(path, access):
        target = os.open(path, iso['O_PATH'] | os.O_CLOEXEC)
        rule = iso['PathBeneathAttr'](access & rights, target)
        result = libc.syscall(iso['SYS_ADD_RULE'], fd, iso['RULE_PATH_BENEATH'], ctypes.byref(rule), 0)
        os.close(target)
        if result:
            raise RuntimeError('Landlock rule failed')
    for path in ('/usr', '/etc', '/proc', str(ROOT)):
        allow(path, iso['READ_EXEC'])
    allow(str(WORK), rights)
    allow('/tmp', rights)
    if libc.syscall(iso['SYS_RESTRICT_SELF'], fd, 0):
        raise RuntimeError('Landlock restriction failed')
    os.close(fd)


def proof():
    p = json.loads((WORK / 'original-source-proof.json').read_text())
    for f in p['files']:
        path = Path(p['original']) / f['path']
        assert hashlib.sha256(path.read_bytes()).hexdigest() == f['sha256'], 'original source changed'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('attempt')
    a = parser.parse_args()
    if not a.attempt or any(c not in 'abcdefghijklmnopqrstuvwxyz0123456789-' for c in a.attempt):
        parser.error('fresh simple attempt name required')
    out = WORK / ('syntax-'+a.attempt)
    out.mkdir(mode=0o700)
    overlay = out / 'include'
    exported = OLD / 'obj/dist/include'
    for original in exported.rglob('*'):
        relative = original.relative_to(exported)
        if str(relative) in EXPORTS:
            continue
        target = overlay / relative
        if original.is_dir() and not original.is_symlink():
            target.mkdir(parents=True, exist_ok=True)
            continue
        resolved = original.resolve()
        if resolved.is_relative_to(OLD / 'src'):
            resolved = SOURCE / resolved.relative_to(OLD / 'src')
        else:
            resolved = original
        target.parent.mkdir(parents=True, exist_ok=True)
        target.symlink_to(resolved)
    for export, local in EXPORTS.items():
        path = overlay / export
        path.parent.mkdir(parents=True, exist_ok=True)
        path.symlink_to(SOURCE / local)
    (out / 'home').mkdir()
    (out / 'tmp').mkdir()
    commands = json.loads((OLD / 'obj/clangd/compile_commands.json').read_text())
    results = []
    proof()
    for unit in UNITS:
        entries = [e for e in commands if Path(e['file']).name == unit]
        assert len(entries) == 1, unit
        entry = entries[0]
        args = entry.get('arguments') or shlex.split(entry['command'])
        filtered = []
        skip = False
        for arg in args:
            if skip:
                skip = False
                continue
            if arg in ('-o', '-MF', '-MT', '-MQ'):
                skip = True
                continue
            if arg in ('-c', '-MD', '-MMD', '-MP') or arg.startswith(('-ftime-trace', '-fmodules-cache-path=')):
                continue
            filtered.append(arg.replace(str(OLD / 'src'), str(SOURCE)))
        assert Path(filtered[0]).name in ('clang++', 'clang'), filtered[0]
        filtered[1:1] = ['-fsyntax-only', '-I'+str(overlay)]
        env = dict(PATH='/usr/bin:/bin', LANG='C.UTF-8', HOME=str(out / 'home'),
                   TMPDIR=str(out / 'tmp'))
        with (out / (unit+'.log')).open('x') as log:
            p = subprocess.Popen(filtered, cwd=entry['directory'], env=env, stdout=log,
                                 stderr=subprocess.STDOUT, preexec_fn=restrict,
                                 start_new_session=True, close_fds=True)
            try:
                rc = p.wait(timeout=180)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                p.wait()
                rc = 124
        results.append(dict(unit=unit, exitCode=rc))
        print(unit, 'PASS' if rc == 0 else 'FAIL', rc, flush=True)
        if rc:
            break
    proof()
    (out / 'results.json').write_text(json.dumps(results, indent=2))
    return 0 if len(results) == len(UNITS) and all(r['exitCode'] == 0 for r in results) else 1


if __name__ == '__main__':
    raise SystemExit(main())
