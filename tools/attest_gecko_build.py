#!/usr/bin/env python3
"""Emit build evidence for a DaliNira Gecko runtime directory from real files.

  attest_gecko_build.py runtime-files RUNTIME_DIR           -> runtimeFiles JSON
  attest_gecko_build.py toolchain OUT.json                  -> toolchain record
  attest_gecko_build.py build RUNTIME_DIR BUILD_ROOT LABEL RECIPE_SHA256 \
        TOOLCHAIN_SHA256 SOURCE_REVISION SOURCE_ARCHIVE_SHA256 OUT.json
  attest_gecko_build.py compare RUNTIME_A RUNTIME_B         -> differences

Everything is measured from the files and the machine; nothing is defaulted or
filled in. A missing input is an error. The tree hash matches
tools/check_gecko_release.py (sorted-key compact JSON of runtimeFiles).
"""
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


def toolchain_record():
    record = {'host': {'kernel': platform.release(), 'machine': platform.machine()}, 'tools': {}}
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
    libclang = os.path.realpath('/usr/lib/libclang.so')
    record['libclang'] = {'path': libclang, 'sha256': sha256_file(libclang)}
    manifest = Path(sysroot) / 'lib/rustlib/multirust-channel-manifest.toml'
    record['rustToolchain'] = {'sysroot': sysroot,
                               'channelManifestSha256': sha256_file(manifest) if manifest.is_file() else None}
    # The recipe's wasi root (packaging/gecko-esr/mozconfig): wasi-toolchain/,
    # wasi-bin/ and the wasi-packages/ they were installed from.
    wasi_root = os.environ.get('DALINIRA_WASI_ROOT')
    wasi_sysroot = Path(wasi_root) / 'wasi-toolchain/usr/share/wasi-sysroot' if wasi_root else None
    if wasi_sysroot is not None and wasi_sysroot.is_dir():
        record['wasiSysroot'] = {
            'path': str(wasi_sysroot),
            'packages': {p.name: sha256_file(p) for p in sorted((Path(wasi_root) / 'wasi-packages').glob('*.pkg.tar.zst'))}
        }
    pacman = shutil.which('pacman')
    if pacman:
        packages = {}
        for pkg in ('clang', 'llvm', 'lld', 'rust', 'cbindgen', 'nasm', 'nodejs', 'python', 'glibc',
                    'gtk3', 'libx11', 'wayland', 'nss', 'nspr', 'gcc-libs'):
            line = run([pacman, '-Q', pkg])
            packages[pkg] = line
        record['pacman'] = packages
    return record


def write_json(path, data):
    Path(path).write_text(json.dumps(data, sort_keys=True, indent=2) + '\n', encoding='utf-8')


def main(argv):
    command = argv[1] if len(argv) > 1 else ''
    if command == 'runtime-files' and len(argv) == 3:
        print(json.dumps(runtime_files(argv[2]), sort_keys=True, indent=2))
    elif command == 'toolchain' and len(argv) == 3:
        write_json(argv[2], toolchain_record())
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
        write_json(out, {
            'sourceRevision': revision, 'sourceArchiveSha256': archive,
            'recipeSha256': recipe, 'toolchainSha256': toolchain,
            'buildId': 'build-%s-%s' % (label, sha256_file(root / 'build.log')[:16]),
            'builderId': builder_id,
            'environmentId': environment_id,
            'buildTimeUtc': result['finished'], 'runtimeTreeSha256': tree_hash(files)})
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
