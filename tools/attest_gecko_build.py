#!/usr/bin/env python3
"""Emit build evidence for a DaliNira Gecko runtime directory from real files.

  attest_gecko_build.py runtime-files RUNTIME_DIR           -> runtimeFiles JSON
  attest_gecko_build.py toolchain OUT.json                  -> shared toolchain record
  attest_gecko_build.py worker-env LABEL OUT.json           -> per-worker host/kernel record
  attest_gecko_build.py build RUNTIME_DIR BUILD_ROOT LABEL RECIPE_SHA256 \
        TOOLCHAIN_SHA256 SOURCE_REVISION SOURCE_ARCHIVE_SHA256 OUT.json
  attest_gecko_build.py compare RUNTIME_A RUNTIME_B         -> differences

Everything is measured from the files and the machine; nothing is defaulted or
filled in. A missing input is an error. The tree hash matches
tools/check_gecko_release.py (sorted-key compact JSON of runtimeFiles).
"""
from datetime import datetime, timezone
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path

HEX_SHA256 = re.compile(r'^[0-9a-f]{64}$')
LABEL_RE = re.compile(r'^[a-z0-9]+$')


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def runtime_files(root):
    root = Path(root)
    if root.is_symlink() or not root.is_dir():
        raise SystemExit('runtime must be a real directory: %s' % root)
    files = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink():
            raise SystemExit('symlink in runtime: %s' % path)
        if path.is_dir():
            continue
        if not path.is_file():
            raise SystemExit('special file in runtime: %s' % path)
        mode = stat.S_IMODE(path.stat().st_mode)
        if mode & 0o111:
            mode = 0o755
        elif mode & 0o444:
            mode = 0o644
        else:
            raise SystemExit('unreadable file: %s' % path)
        files[path.relative_to(root).as_posix()] = {
            'sha256': sha256_file(path), 'size': path.stat().st_size, 'mode': mode}
    if not files:
        raise SystemExit('empty runtime')
    return files


def tree_hash(files):
    return hashlib.sha256(json.dumps(files, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def run(cmd):
    """First two non-empty lines of a command's output (stdout then stderr); a
    tool that prints nothing is an error, not a blank version."""
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    lines = [line.strip() for line in (result.stdout + '\n' + result.stderr).splitlines() if line.strip()]
    if not lines:
        raise SystemExit('no version output from: ' + ' '.join(cmd))
    return ' | '.join(lines[:2])


def find_libclang():
    candidates = []
    llvm_config = shutil.which('llvm-config')
    if llvm_config:
        res = subprocess.run([llvm_config, '--libdir'], capture_output=True, text=True, timeout=30)
        if res.returncode == 0 and res.stdout.strip():
            libdir = Path(res.stdout.strip())
            candidates.append(libdir / 'libclang.so')
            candidates.extend(sorted(libdir.glob('libclang-*.so*')))
            candidates.extend(sorted(libdir.glob('libclang.so.*')))
    candidates.append(Path('/usr/lib/libclang.so'))
    for base in (Path('/usr/lib/x86_64-linux-gnu'), Path('/usr/lib')):
        if base.is_dir():
            candidates.extend(sorted(base.glob('libclang-*.so*')))
    for candidate in candidates:
        if candidate.exists():
            real = os.path.realpath(str(candidate))
            if os.path.isfile(real):
                return real
    raise SystemExit('required build library missing: libclang.so')


def read_os_release(path=Path('/etc/os-release')):
    info = {}
    if not path.is_file():
        return info
    for raw in path.read_text(encoding='utf-8', errors='replace').splitlines():
        line = raw.strip()
        if not line or line.startswith('#') or '=' not in line:
            continue
        key, value = line.split('=', 1)
        if key in ('ID', 'VERSION_ID', 'PRETTY_NAME', 'VERSION_CODENAME'):
            info[key] = value.strip().strip('"')
    return info


def toolchain_record():
    # Shared across independent builders: record architecture and pinned
    # toolchain artifacts only. Per-worker host kernel and builder identity
    # live in the separate worker-env record (so distinct Linux kernels on
    # independent workers do not break toolchainSha256 agreement).
    record = {'host': {'machine': platform.machine()}, 'tools': {}}
    rootfs_sha = os.environ.get('DALINIRA_GECKO_ROOTFS_SHA256', '').strip()
    if rootfs_sha:
        if not HEX_SHA256.fullmatch(rootfs_sha):
            raise SystemExit('DALINIRA_GECKO_ROOTFS_SHA256 must be a lowercase SHA-256')
        record['builderRootfsSha256'] = rootfs_sha
    # /usr/bin/rustc and cargo are rustup proxies: record the toolchain's own
    # binaries (the proxy would hash rustup, not the compiler that runs).
    sysroot = subprocess.run(['rustc', '--print', 'sysroot'], capture_output=True, text=True,
                             check=True).stdout.strip()
    located = {'rustc': str(Path(sysroot) / 'bin/rustc'), 'cargo': str(Path(sysroot) / 'bin/cargo')}
    for name in ['clang', 'clang++', 'ld.lld', 'llvm-strip', 'llvm-ar', 'rustc', 'cargo', 'cbindgen',
                 'nasm', 'node', 'python3', 'make', 'ninja', 'xz', 'tar']:
        path = located.get(name) or shutil.which(name)
        if not path or not os.path.isfile(path):
            raise SystemExit('required build tool missing: ' + name)
        real = os.path.realpath(path)
        record['tools'][name] = {'path': real, 'sha256': sha256_file(real), 'version': run([real, '--version'])}
    libclang = find_libclang()
    record['libclang'] = {'path': libclang, 'sha256': sha256_file(libclang)}
    manifest = Path(sysroot) / 'lib/rustlib/multirust-channel-manifest.toml'
    record['rustToolchain'] = {'sysroot': sysroot,
                               'channelManifestSha256': sha256_file(manifest) if manifest.is_file() else None}
    # The recipe's wasi root (packaging/gecko-esr/mozconfig): wasi-toolchain/,
    # wasi-bin/ and the wasi-packages/ (or wasi-sdk.sha256) they came from.
    wasi_root = os.environ.get('DALINIRA_WASI_ROOT')
    wasi_sysroot = Path(wasi_root) / 'wasi-toolchain/usr/share/wasi-sysroot' if wasi_root else None
    if wasi_sysroot is not None and wasi_sysroot.is_dir():
        wasi_entry = {'path': str(wasi_sysroot)}
        arch_pkgs = sorted((Path(wasi_root) / 'wasi-packages').glob('*.pkg.tar.zst'))
        if arch_pkgs:
            wasi_entry['packages'] = {p.name: sha256_file(p) for p in arch_pkgs}
        wasi_pin = Path(wasi_root) / 'wasi-toolchain/wasi-sdk.sha256'
        if wasi_pin.is_file():
            pin_value = wasi_pin.read_text(encoding='utf-8').strip()
            if not HEX_SHA256.fullmatch(pin_value):
                raise SystemExit('invalid wasi-sdk.sha256 pin')
            wasi_entry['sdkArchiveSha256'] = pin_value
        wasi_bin_dir = Path(wasi_root) / 'wasi-bin'
        if wasi_bin_dir.is_dir():
            wrappers = {}
            for wrapper in ('wasm-cc', 'wasm-cxx'):
                wp = wasi_bin_dir / wrapper
                if wp.is_file():
                    wrappers[wrapper] = sha256_file(wp)
            if wrappers:
                wasi_entry['wrappers'] = wrappers
        record['wasiSysroot'] = wasi_entry
    pacman = shutil.which('pacman')
    dpkg_query = shutil.which('dpkg-query')
    if pacman:
        packages = {}
        for pkg in ('clang', 'llvm', 'lld', 'rust', 'cbindgen', 'nasm', 'nodejs', 'python', 'glibc',
                    'gtk3', 'libx11', 'wayland', 'nss', 'nspr', 'gcc-libs'):
            line = run([pacman, '-Q', pkg])
            packages[pkg] = line
        record['pacman'] = packages
    elif dpkg_query:
        packages = {}
        for pkg in ('libc6', 'libc6-dev', 'libstdc++6', 'libstdc++-12-dev', 'libgtk-3-dev',
                    'libx11-dev', 'libxcb-shm0-dev', 'libwayland-dev', 'libasound2-dev',
                    'libdbus-1-dev', 'libfontconfig1-dev', 'libfreetype-dev',
                    'python3', 'nasm', 'make', 'ninja-build', 'tar', 'xz-utils'):
            res = subprocess.run([dpkg_query, '-W', '-f=${Package} ${Version} ${Architecture}\n', pkg],
                                 capture_output=True, text=True, timeout=30)
            if res.returncode == 0 and res.stdout.strip():
                packages[pkg] = res.stdout.strip()
        if packages:
            record['dpkg'] = packages
    return record


def worker_env_record(label):
    if not LABEL_RE.fullmatch(label):
        raise SystemExit('invalid label: ' + label)
    builder_id = os.environ.get('DALINIRA_GECKO_BUILDER_ID', '').strip()
    environment_id = os.environ.get('DALINIRA_GECKO_ENVIRONMENT_ID', '').strip()
    if not builder_id or not environment_id:
        raise SystemExit('worker-env requires DALINIRA_GECKO_BUILDER_ID and DALINIRA_GECKO_ENVIRONMENT_ID')
    record = {
        'schema': 1,
        'label': label,
        'builderId': builder_id,
        'environmentId': environment_id,
        'recordedAtUtc': datetime.now(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'host': {
            'kernel': platform.release(),
            'kernelVersion': platform.version(),
            'machine': platform.machine(),
            'osRelease': read_os_release(),
        },
    }
    isolation = {}
    runtime = os.environ.get('DALINIRA_GECKO_ISOLATION_RUNTIME', '').strip()
    if runtime:
        isolation['runtime'] = runtime
    rootfs_sha = os.environ.get('DALINIRA_GECKO_ROOTFS_SHA256', '').strip()
    if rootfs_sha:
        if not HEX_SHA256.fullmatch(rootfs_sha):
            raise SystemExit('DALINIRA_GECKO_ROOTFS_SHA256 must be a lowercase SHA-256')
        isolation['builderRootfsSha256'] = rootfs_sha
    if isolation:
        record['isolation'] = isolation
    ci = {}
    for env_key, out_key in (
        ('GITHUB_REPOSITORY', 'repository'),
        ('GITHUB_WORKFLOW', 'workflow'),
        ('GITHUB_RUN_ID', 'runId'),
        ('GITHUB_RUN_ATTEMPT', 'runAttempt'),
        ('GITHUB_SHA', 'commitSha'),
        ('RUNNER_NAME', 'runnerName'),
        ('RUNNER_OS', 'runnerOs'),
        ('RUNNER_ARCH', 'runnerArch'),
    ):
        val = os.environ.get(env_key, '').strip()
        if val:
            ci[out_key] = val
    if ci:
        record['ci'] = ci
    return record


def write_json(path, data):
    Path(path).write_text(json.dumps(data, sort_keys=True, indent=2) + '\n', encoding='utf-8')


def main(argv):
    command = argv[1] if len(argv) > 1 else ''
    if command == 'runtime-files' and len(argv) == 3:
        print(json.dumps(runtime_files(argv[2]), sort_keys=True, indent=2))
    elif command == 'toolchain' and len(argv) == 3:
        write_json(argv[2], toolchain_record())
    elif command == 'worker-env' and len(argv) == 4:
        write_json(argv[3], worker_env_record(argv[2]))
    elif command == 'build' and len(argv) == 10:
        runtime, root, label, recipe, toolchain, revision, archive, out = argv[2:10]
        for name, value in (('recipe', recipe), ('toolchain', toolchain), ('archive', archive)):
            if not re.fullmatch(r'[0-9a-f]{64}', value):
                raise SystemExit('%s must be a lowercase SHA-256' % name)
        if not re.fullmatch(r'[0-9a-f]{40,64}', revision):
            raise SystemExit('source revision must be 40-64 lowercase hex digits')
        root = Path(root)
        result = json.loads((root / 'build-result.json').read_text())
        if result.get('status') != 0 or result.get('label') != label:
            raise SystemExit('build %s did not finish successfully' % label)
        if result.get('release') is True:
            builder_id = os.environ.get('DALINIRA_GECKO_BUILDER_ID', '').strip()
            environment_id = os.environ.get('DALINIRA_GECKO_ENVIRONMENT_ID', '').strip()
            if not builder_id or not environment_id:
                raise SystemExit('release attestation needs the actual builder and environment identities')
        else:
            boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
            builder_id = 'local-%s' % label
            environment_id = hashlib.sha256(('%s|%s|%s' % (label, boot, result['started'])).encode()).hexdigest()
        files = runtime_files(runtime)
        payload = {
            'sourceRevision': revision, 'sourceArchiveSha256': archive,
            'recipeSha256': recipe, 'toolchainSha256': toolchain,
            'buildId': 'build-%s-%s' % (label, sha256_file(root / 'build.log')[:16]),
            'builderId': builder_id,
            'environmentId': environment_id,
            'buildTimeUtc': result['finished'], 'runtimeTreeSha256': tree_hash(files)}
        worker_env_sha = os.environ.get('DALINIRA_GECKO_WORKER_ENV_SHA256', '').strip()
        if worker_env_sha:
            if not HEX_SHA256.fullmatch(worker_env_sha):
                raise SystemExit('DALINIRA_GECKO_WORKER_ENV_SHA256 must be a lowercase SHA-256')
            payload['workerEnvironmentSha256'] = worker_env_sha
        write_json(out, payload)
    elif command == 'compare' and len(argv) == 4:
        a, b = runtime_files(argv[2]), runtime_files(argv[3])
        only_a, only_b = sorted(set(a) - set(b)), sorted(set(b) - set(a))
        differing = sorted(n for n in set(a) & set(b) if a[n] != b[n])
        print(json.dumps({'identical': not (only_a or only_b or differing), 'files': [len(a), len(b)],
                          'onlyInA': only_a, 'onlyInB': only_b, 'differing': differing}, indent=2))
        return 0 if not (only_a or only_b or differing) else 1
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
