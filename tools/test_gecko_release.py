#!/usr/bin/env python3
"""Synthetic integrity-gate tests; no fixture is a production approval."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

import importlib.util
spec = importlib.util.spec_from_file_location('check_gecko_release', Path(__file__).with_name('check_gecko_release.py'))
gate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gate)


def sha(data):
    return hashlib.sha256(data).hexdigest()


class ReleaseGateTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.runtime = self.root / 'gre'
        self.runtime.mkdir()
        files = {}
        for name in ('firefox', 'plugin-container', 'libxul.so', 'platform.ini', 'modules/AppConstants.sys.mjs'):
            path = self.runtime / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = b'NIGHTLY_BUILD: true,' if name.endswith('.mjs') else name.encode()
            path.write_bytes(data)
            path.chmod(0o755)
            files[name] = {'sha256': sha(data), 'size': len(data), 'mode': 0o755}
        tree = sha(json.dumps(files, sort_keys=True, separators=(',', ':')).encode())
        source_archive_sha = sha(b'sourceArchive')
        self.data = {'schema': 1, 'productionEligible': True, 'sourceRevision': 'a' * 40,
                     'sourceArchiveSha256': source_archive_sha, 'runtimeFiles': files, 'evidence': {}}
        for key in ('sourceArchive', 'recipe', 'toolchain', 'build1', 'build2', 'licenses', 'dependencies', 'securityUpdates', 'review'):
            if key.startswith('build'):
                content = json.dumps({'sourceRevision': 'a' * 40, 'runtimeTreeSha256': tree,
                                      'sourceArchiveSha256': source_archive_sha, 'recipeSha256': sha(b'recipe'),
                                      'toolchainSha256': sha(b'toolchain'), 'buildId': key, 'builderId': key,
                                      'environmentId': key, 'buildTimeUtc': '2026-11-10T00:00:00Z'}).encode()
            elif key == 'sourceArchive':
                content = (source_archive_sha + '\n').encode()
            else:
                content = key.encode()
            (self.root / key).write_bytes(content)
            self.data['evidence'][key] = {'path': key, 'sha256': sha(content)}
        self.manifest = self.root / 'manifest.json'

    def check(self):
        self.manifest.write_text(json.dumps(self.data))
        gate.check(self.runtime, self.manifest, self.root)

    def test_synthetic_valid_and_tamper(self):
        self.check()
        (self.runtime / 'libxul.so').write_text('tampered')
        with self.assertRaises(ValueError):
            self.check()

    def test_missing_approval_and_evidence(self):
        self.data['productionEligible'] = False
        with self.assertRaises(ValueError): self.check()
        self.data['productionEligible'] = True
        del self.data['evidence']['licenses']
        with self.assertRaises(ValueError): self.check()

    def test_extra_file_and_symlink(self):
        (self.runtime / 'extra').write_text('extra')
        with self.assertRaises(ValueError): self.check()
        (self.runtime / 'extra').unlink()
        (self.runtime / 'extra').symlink_to('libxul.so')
        with self.assertRaises(ValueError): self.check()

    def test_attestation_mismatch(self):
        self.data['evidence']['build2'] = self.data['evidence']['build1'].copy()
        with self.assertRaises(ValueError): self.check()


    def test_wrong_source_or_recipe_attestation(self):
        for field in ('sourceArchiveSha256', 'recipeSha256'):
            path = self.root / 'build2'
            original = path.read_bytes()
            attestation = json.loads(original)
            attestation[field] = '0' * 64
            changed = json.dumps(attestation).encode()
            path.write_bytes(changed)
            self.data['evidence']['build2']['sha256'] = sha(changed)
            with self.assertRaises(ValueError): self.check()
            path.write_bytes(original)
            self.data['evidence']['build2']['sha256'] = sha(original)

    def test_schema_boolean_and_mode(self):
        self.data['schema'] = True
        with self.assertRaises(ValueError): self.check()
        self.data['schema'] = 1
        (self.runtime / 'libxul.so').chmod(0o644)
        with self.assertRaises(ValueError): self.check()

    def test_evidence_path_escape(self):
        self.data['evidence']['review']['path'] = '../outside'
        with self.assertRaises(ValueError): self.check()

    def rewrite_attestation(self, key, **changes):
        attestation = json.loads((self.root / key).read_text())
        attestation.update(changes)
        content = json.dumps(attestation).encode()
        (self.root / key).write_bytes(content)
        self.data['evidence'][key]['sha256'] = sha(content)

    def tree_hash(self):
        return sha(json.dumps(self.data['runtimeFiles'], sort_keys=True, separators=(',', ':')).encode())

    def test_identical_builds_pass(self):
        self.data['independentRuntimeTreeSha256'] = self.tree_hash()
        self.check()

    def test_differing_independent_tree_rejected(self):
        self.data['independentRuntimeTreeSha256'] = '1' * 64
        with self.assertRaisesRegex(ValueError, 'not bit-identical'):
            self.check()

    def test_malformed_independent_tree_rejected(self):
        self.data['independentRuntimeTreeSha256'] = 'xyz'
        with self.assertRaises(ValueError): self.check()

    def test_build2_tree_differing_from_runtime_rejected(self):
        self.rewrite_attestation('build2', runtimeTreeSha256='1' * 64)
        with self.assertRaisesRegex(ValueError, 'build2'):
            self.check()

    def test_build2_matching_other_tree_rejected_even_with_independent_hash(self):
        # The former tolerance: build2 attested to a different tree plus a
        # matching manifest-supplied independent hash must now fail.
        self.data['independentRuntimeTreeSha256'] = '1' * 64
        self.rewrite_attestation('build2', runtimeTreeSha256='1' * 64)
        with self.assertRaises(ValueError): self.check()

    def test_moz_updater_false_runtime(self):
        (self.runtime / 'modules/AppConstants.sys.mjs').write_bytes(b'MOZ_UPDATER: false,\n')
        self.data['runtimeFiles']['modules/AppConstants.sys.mjs']['sha256'] = sha(b'MOZ_UPDATER: false,\n')
        self.data['runtimeFiles']['modules/AppConstants.sys.mjs']['size'] = len(b'MOZ_UPDATER: false,\n')
        new_tree = sha(json.dumps(self.data['runtimeFiles'], sort_keys=True, separators=(',', ':')).encode())
        
        # Update build1 attestation to match new tree
        b1_data = json.loads((self.root / 'build1').read_text())
        b1_data['runtimeTreeSha256'] = new_tree
        b1_bytes = json.dumps(b1_data).encode()
        (self.root / 'build1').write_bytes(b1_bytes)
        self.data['evidence']['build1']['sha256'] = sha(b1_bytes)

        # Build 2 must attest the same tree as the shipped runtime
        self.data['independentRuntimeTreeSha256'] = new_tree
        b2_data = json.loads((self.root / 'build2').read_text())
        b2_data['runtimeTreeSha256'] = new_tree
        b2_bytes = json.dumps(b2_data).encode()
        (self.root / 'build2').write_bytes(b2_bytes)
        self.data['evidence']['build2']['sha256'] = sha(b2_bytes)

        self.check()


    def test_source_archive_pin_mismatch_rejected(self):
        wrong_pin = ('0' * 64 + '\n').encode()
        (self.root / 'sourceArchive').write_bytes(wrong_pin)
        with self.assertRaisesRegex(ValueError, 'evidence hash mismatch'):
            self.check()
        self.data['evidence']['sourceArchive']['sha256'] = sha(wrong_pin)
        with self.assertRaisesRegex(ValueError, 'source archive pin file differs'):
            self.check()


if __name__ == '__main__':
    unittest.main()
