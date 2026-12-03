#!/usr/bin/env python3
"""Synthetic untrusted tar tests; never launches an engine."""
import importlib.util
import io
from pathlib import Path
import tarfile
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('extract_gecko_runtime', Path(__file__).with_name('extract_gecko_runtime.py'))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def archive(entries):
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode='w') as tar:
        for name, kind in entries:
            info = tarfile.TarInfo(name)
            info.type = kind
            if kind == tarfile.REGTYPE:
                content = b'data'
                info.size = len(content)
                tar.addfile(info, io.BytesIO(content))
            else:
                info.linkname = 'safe'
                tar.addfile(info)
    return data.getvalue()


class ExtractionTests(unittest.TestCase):
    def run_extract(self, entries):
        with tempfile.TemporaryDirectory() as tmp:
            module.extract_tar(module.BoundedReader(io.BytesIO(archive(entries))), Path(tmp))

    def test_safe(self):
        self.run_extract([('./safe', tarfile.REGTYPE), ('modules/config', tarfile.REGTYPE)])

    def test_unsafe_entries(self):
        for entries in ([('../outside', tarfile.REGTYPE)], [('/absolute', tarfile.REGTYPE)],
                        [('link', tarfile.SYMTYPE)], [('hard', tarfile.LNKTYPE)],
                        [('device', tarfile.CHRTYPE)], [('x', tarfile.REGTYPE), ('x', tarfile.REGTYPE)]):
            with self.subTest(entries=entries), self.assertRaises(ValueError):
                self.run_extract(entries)

    def test_stream_limit_including_trailing_data(self):
        data = archive([('safe', tarfile.REGTYPE)]) + b'x' * 4096
        stream = module.BoundedReader(io.BytesIO(data), limit=len(data) - 1)
        with tempfile.TemporaryDirectory() as tmp:
            module.extract_tar(stream, Path(tmp))
            with self.assertRaises(ValueError):
                while stream.read(1024):
                    pass

    def test_extract_symlinked_archive_file(self):
        import subprocess
        data = archive([('safe', tarfile.REGTYPE)])
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            real_archive = root / 'runtime.tar.zst'
            compressed = subprocess.check_output(['zstd', '-q', '-c'], input=data)
            real_archive.write_bytes(compressed)
            link_archive = root / 'linked.tar.zst'
            link_archive.symlink_to(real_archive)
            dest = root / 'out'
            module.extract(link_archive, dest)
            self.assertEqual((dest / 'safe').read_bytes(), b'data')


if __name__ == '__main__':
    unittest.main()
