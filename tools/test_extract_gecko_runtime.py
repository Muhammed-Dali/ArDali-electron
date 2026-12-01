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


if __name__ == '__main__':
    unittest.main()
