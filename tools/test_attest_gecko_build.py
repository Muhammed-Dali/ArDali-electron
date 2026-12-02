#!/usr/bin/env python3
"""Unit tests for Gecko build attestation and per-worker environment records."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

SPEC = importlib.util.spec_from_file_location(
    'attest_gecko_build', Path(__file__).with_name('attest_gecko_build.py'))
attest = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(attest)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class AttestGeckoBuildTest(unittest.TestCase):
    def test_worker_env_preserves_kernel_and_identities(self):
        rootfs_sha = 'a' * 64
        env = {
            'DALINIRA_GECKO_BUILDER_ID': 'local-cachyos-i5-9300h',
            'DALINIRA_GECKO_ENVIRONMENT_ID': 'env-local-20261202',
            'DALINIRA_GECKO_ISOLATION_RUNTIME': 'bwrap-unshare-net',
            'DALINIRA_GECKO_ROOTFS_SHA256': rootfs_sha,
            'GITHUB_RUN_ID': '987654',
            'RUNNER_NAME': 'GitHub Actions 1',
        }
        with mock.patch.dict(os.environ, env, clear=True):
            record = attest.worker_env_record('a')
        self.assertEqual(record['schema'], 1)
        self.assertEqual(record['label'], 'a')
        self.assertEqual(record['builderId'], 'local-cachyos-i5-9300h')
        self.assertEqual(record['environmentId'], 'env-local-20261202')
        self.assertTrue(record['host']['kernel'])
        self.assertTrue(record['host']['machine'])
        self.assertEqual(record['isolation']['runtime'], 'bwrap-unshare-net')
        self.assertEqual(record['isolation']['builderRootfsSha256'], rootfs_sha)
        self.assertEqual(record['ci']['runId'], '987654')

    def test_worker_env_refuses_missing_identity_or_bad_rootfs_hash(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            with self.assertRaises(SystemExit):
                attest.worker_env_record('a')
        with mock.patch.dict(
            os.environ,
            {
                'DALINIRA_GECKO_BUILDER_ID': 'worker-a',
                'DALINIRA_GECKO_ENVIRONMENT_ID': 'env-a',
                'DALINIRA_GECKO_ROOTFS_SHA256': 'not-a-sha',
            },
            clear=True,
        ):
            with self.assertRaises(SystemExit):
                attest.worker_env_record('a')

    def test_toolchain_record_omits_kernel_and_pins_rootfs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / 'bin'
            fake_bin.mkdir()
            fake_tool = fake_bin / 'tool'
            fake_tool.write_bytes(b'#!/bin/sh\necho v1\n')
            fake_tool.chmod(0o755)
            fake_lib = root / 'libclang.so'
            fake_lib.write_bytes(b'libclang')
            sysroot = root / 'rust-sysroot'
            (sysroot / 'bin').mkdir(parents=True)
            for name in ('rustc', 'cargo'):
                p = sysroot / 'bin' / name
                p.write_bytes(b'rust-bin')
                p.chmod(0o755)
            wasi = root / 'wasi'
            (wasi / 'wasi-toolchain/usr/share/wasi-sysroot').mkdir(parents=True)
            (wasi / 'wasi-toolchain/wasi-sdk.sha256').write_text('b' * 64 + '\n', encoding='utf-8')
            (wasi / 'wasi-bin').mkdir()
            for w in ('wasm-cc', 'wasm-cxx'):
                (wasi / 'wasi-bin' / w).write_bytes(b'#!/bin/sh\n')

            env = {
                'DALINIRA_WASI_ROOT': str(wasi),
                'DALINIRA_GECKO_ROOTFS_SHA256': 'c' * 64,
            }
            fake_run = mock.Mock(return_value='tool 1.0')
            fake_subproc = mock.Mock(
                return_value=mock.Mock(returncode=0, stdout=str(sysroot) + '\n', stderr=''))
            with mock.patch.dict(os.environ, env, clear=True), \
                 mock.patch.object(attest.subprocess, 'run', fake_subproc), \
                 mock.patch.object(attest, 'run', fake_run), \
                 mock.patch.object(attest, 'find_libclang', return_value=str(fake_lib)), \
                 mock.patch.object(
                     attest.shutil,
                     'which',
                     side_effect=lambda name: None if name in ('pacman', 'dpkg-query') else str(fake_tool),
                 ):
                record = attest.toolchain_record()
            self.assertNotIn('kernel', record['host'])
            self.assertEqual(record['host']['machine'], attest.platform.machine())
            self.assertEqual(record['builderRootfsSha256'], 'c' * 64)
            self.assertEqual(record['wasiSysroot']['sdkArchiveSha256'], 'b' * 64)
            self.assertEqual(set(record['wasiSysroot']['wrappers']), {'wasm-cc', 'wasm-cxx'})

    def test_release_build_attestation_binds_worker_env_and_requires_identities(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = root / 'runtime'
            runtime.mkdir()
            (runtime / 'firefox').write_bytes(b'bin')
            (runtime / 'firefox').chmod(0o755)
            build_root = root / 'build'
            build_root.mkdir()
            (build_root / 'build.log').write_text('ok\n', encoding='utf-8')
            (build_root / 'build-result.json').write_text(
                json.dumps({
                    'label': 'a',
                    'started': '2026-12-02T20:00:00Z',
                    'finished': '2026-12-02T21:00:00Z',
                    'status': 0,
                    'jobs': 4,
                    'release': True,
                }),
                encoding='utf-8',
            )
            out = root / 'build-a-attestation.json'
            argv = [
                'attest_gecko_build.py', 'build',
                str(runtime), str(build_root), 'a',
                '1' * 64, '2' * 64, '3' * 40, '4' * 64, str(out),
            ]
            with mock.patch.dict(os.environ, {}, clear=True):
                with self.assertRaises(SystemExit):
                    attest.main(argv)

            worker_env_sha = '5' * 64
            with mock.patch.dict(
                os.environ,
                {
                    'DALINIRA_GECKO_BUILDER_ID': 'worker-a',
                    'DALINIRA_GECKO_ENVIRONMENT_ID': 'env-a',
                    'DALINIRA_GECKO_WORKER_ENV_SHA256': worker_env_sha,
                },
                clear=True,
            ):
                rc = attest.main(argv)
            self.assertEqual(rc, 0)
            written = json.loads(out.read_text(encoding='utf-8'))
            self.assertEqual(written['builderId'], 'worker-a')
            self.assertEqual(written['environmentId'], 'env-a')
            self.assertEqual(written['workerEnvironmentSha256'], worker_env_sha)


if __name__ == '__main__':
    unittest.main()
