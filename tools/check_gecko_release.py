#!/usr/bin/env python3
"""Offline release-input integrity gate; approval is the reviewed repository manifest."""
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import sys
import stat

REPO = Path(__file__).resolve().parents[1]
MANIFEST = REPO / 'packaging/gecko-release.json'
HEX = re.compile(r'^[0-9a-f]{64}$')
REV = re.compile(r'^[0-9a-f]{40,64}$')


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def safe_file(root, name):
    if not isinstance(name, str) or not name or '\\' in name:
        raise ValueError('invalid path')
    p = PurePosixPath(name)
    if p.is_absolute() or any(part in ('.', '..') for part in p.parts) or str(p) != name:
        raise ValueError('unsafe path: ' + name)
    path = root
    for part in p.parts:
        path = path / part
        if path.is_symlink():
            raise ValueError('symlink is not allowed: ' + name)
    if not path.is_file():
        raise ValueError('missing file: ' + name)
    return path


def check(runtime, manifest=MANIFEST, repo=REPO):
    data = json.loads(manifest.read_text(encoding='utf-8'))
    if type(data.get('schema')) is not int or data['schema'] != 1 or data.get('productionEligible') is not True:
        raise ValueError('no approved production manifest')
    if not REV.fullmatch(data.get('sourceRevision', '')) or not HEX.fullmatch(data.get('sourceArchiveSha256', '')):
        raise ValueError('source revision and archive SHA-256 must be pinned')
    files = data.get('runtimeFiles')
    if not isinstance(files, dict) or not files:
        raise ValueError('runtimeFiles must enumerate the complete runtime')
    root = Path(runtime)
    if root.is_symlink() or not root.is_dir():
        raise ValueError('runtime must be a directory, not a symlink')
    actual = set()
    for path in root.rglob('*'):
        if path.is_symlink():
            raise ValueError('runtime contains symlink: ' + str(path))
        if path.is_file():
            actual.add(path.relative_to(root).as_posix())
        elif not path.is_dir():
            raise ValueError('runtime contains a special file: ' + str(path))
    if actual != set(files):
        raise ValueError('runtime file set differs from approved manifest')
    for name, expected in files.items():
        if (not isinstance(expected, dict) or set(expected) != {'sha256', 'size', 'mode'}
                or not isinstance(expected['sha256'], str) or not HEX.fullmatch(expected['sha256'])
                or type(expected['size']) is not int or expected['size'] < 0
                or type(expected['mode']) is not int or expected['mode'] not in (0o644, 0o755)):
            raise ValueError('invalid runtime descriptor: ' + name)
        path = safe_file(root, name)
        if (digest(path) != expected['sha256'] or path.stat().st_size != expected['size']
                or stat.S_IMODE(path.stat().st_mode) != expected['mode']):
            raise ValueError('runtime hash mismatch: ' + name)
    for required in ('firefox', 'plugin-container', 'libxul.so', 'platform.ini', 'modules/AppConstants.sys.mjs'):
        if required not in files:
            raise ValueError('missing required runtime file: ' + required)
    if not os.access(root / 'firefox', os.X_OK) or not os.access(root / 'plugin-container', os.X_OK):
        raise ValueError('runtime executables lack execute permission')
    app_constants = (root / 'modules/AppConstants.sys.mjs').read_bytes()
    if b'MOZ_UPDATER: false,' not in app_constants and b'NIGHTLY_BUILD: true,' not in app_constants:
        raise ValueError('runtime incompatible with current host update policy')
    if (root / 'distribution/policies.json').exists():
        raise ValueError('runtime policy overrides host update policy')
    evidence = data.get('evidence')
    required_evidence = {'sourceArchive', 'recipe', 'toolchain', 'build1', 'build2', 'licenses', 'dependencies', 'securityUpdates', 'review'}
    if not isinstance(evidence, dict) or set(evidence) != required_evidence:
        raise ValueError('required release evidence is incomplete')
    for kind, item in evidence.items():
        if not isinstance(item, dict) or set(item) != {'path', 'sha256'} or not isinstance(item['sha256'], str) or not HEX.fullmatch(item['sha256']):
            raise ValueError('invalid evidence descriptor: ' + kind)
        if digest(safe_file(repo, item['path'])) != item['sha256']:
            raise ValueError('evidence hash mismatch: ' + kind)
    source_pin = safe_file(repo, evidence['sourceArchive']['path']).read_text(encoding='utf-8').strip()
    if source_pin != data['sourceArchiveSha256']:
        raise ValueError('source archive pin file differs from source pin')
    independent_tree = data.get('independentRuntimeTreeSha256')
    if independent_tree is not None and not HEX.fullmatch(independent_tree):
        raise ValueError('independentRuntimeTreeSha256 must be a valid SHA-256')
    tree_hash = hashlib.sha256(json.dumps(files, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
    if independent_tree is not None and independent_tree != tree_hash:
        raise ValueError('independent build is not bit-identical to the shipped runtime')
    builds = []
    for kind in ('build1', 'build2'):
        expected_tree = tree_hash
        attestation = json.loads(safe_file(repo, evidence[kind]['path']).read_text(encoding='utf-8'))
        if (not isinstance(attestation, dict) or attestation.get('runtimeTreeSha256') != expected_tree
                or attestation.get('sourceRevision') != data['sourceRevision']
                or attestation.get('sourceArchiveSha256') != data['sourceArchiveSha256']
                or attestation.get('recipeSha256') != evidence['recipe']['sha256']
                or attestation.get('toolchainSha256') != evidence['toolchain']['sha256']):
            raise ValueError('build attestation does not match runtime: ' + kind)
        if any(not isinstance(attestation.get(k), str) or not attestation[k].strip()
               for k in ('buildId', 'builderId', 'environmentId', 'buildTimeUtc')):
            raise ValueError('build attestation lacks identity or time: ' + kind)
        builds.append(attestation)
    if evidence['build1']['path'] == evidence['build2']['path']:
        raise ValueError('independent build attestations must be distinct files')
    if any(builds[0][k] == builds[1][k] for k in ('buildId', 'builderId', 'environmentId')):
        raise ValueError('build identities and environments must be distinct')
    print('PASS: release-input integrity checks only; independent provenance, functional and security review required')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit('usage: check_gecko_release.py RUNTIME_DIRECTORY')
    try:
        check(sys.argv[1])
    except (OSError, ValueError, TypeError, AttributeError, json.JSONDecodeError) as exc:
        sys.exit('STOP: Gecko release input: ' + str(exc))
