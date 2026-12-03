#!/usr/bin/env python3
"""Extract a zstd-compressed GRE archive without trusting its tar paths or types."""
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile
import tempfile

MAX_FILES = 100000
MAX_BYTES = 4 * 1024 ** 3
MAX_STREAM_BYTES = MAX_BYTES + 256 * 1024 ** 2


class BoundedReader:
    def __init__(self, stream, limit=MAX_STREAM_BYTES):
        self.stream, self.remaining = stream, limit

    def read(self, size=-1):
        if size < 0:
            size = self.remaining + 1
        data = self.stream.read(min(size, self.remaining + 1))
        self.remaining -= len(data)
        if self.remaining < 0:
            raise ValueError('decompressed archive exceeds stream limit')
        return data


def extract_tar(stream, target):
    seen = set()
    total = 0
    with tarfile.open(fileobj=stream, mode='r|') as archive:
        for member in archive:
            name = member.name
            while name.startswith('./'):
                name = name[2:]
            if name in ('', '.') and member.isdir():
                continue
            name = name.rstrip('/') if member.isdir() else name
            p = PurePosixPath(name)
            if (not name or '\\' in name or p.is_absolute() or str(p) != name
                    or any(part in ('.', '..') for part in p.parts)):
                raise ValueError('unsafe archive path: ' + member.name)
            if name in seen or len(seen) >= MAX_FILES:
                raise ValueError('duplicate path or excessive members: ' + name)
            seen.add(name)
            if not (member.isdir() or member.isfile()):
                raise ValueError('archive links and special files are forbidden: ' + name)
            out = target.joinpath(*p.parts)
            if member.isdir():
                out.mkdir(parents=True, exist_ok=True)
                continue
            total += member.size
            if member.size < 0 or total > MAX_BYTES:
                raise ValueError('runtime archive exceeds size limit')
            out.parent.mkdir(parents=True, exist_ok=True)
            src = archive.extractfile(member)
            if src is None:
                raise ValueError('missing archive content: ' + name)
            with src, out.open('xb') as dst:
                shutil.copyfileobj(src, dst, 1024 * 1024)
            os.chmod(out, 0o755 if member.mode & 0o111 else 0o644)


def extract(archive, target):
    archive_path = Path(archive).resolve(strict=True)
    if not archive_path.is_file():
        raise ValueError('archive must be a regular file')
    target = Path(target)
    if target.exists() or target.is_symlink():
        raise ValueError('destination must not already exist')
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.gecko-extract-', dir=target.parent) as tmp:
        staging = Path(tmp) / 'runtime'
        staging.mkdir()
        with subprocess.Popen(['zstd', '-q', '-d', '-c', '--', str(archive_path)], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL) as proc:
            try:
                bounded = BoundedReader(proc.stdout)
                extract_tar(bounded, staging)
                # Consume remaining zstd output so decompression errors are observed.
                while bounded.read(1024 * 1024):
                    pass
                if proc.wait() != 0:
                    raise ValueError('zstd decompression failed')
            except BaseException:
                proc.kill()
                proc.wait()
                raise
        os.rename(staging, target)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('usage: extract_gecko_runtime.py ARCHIVE.tar.zst NEW_DIRECTORY')
    try:
        extract(sys.argv[1], sys.argv[2])
    except (OSError, ValueError, tarfile.TarError) as exc:
        sys.exit('STOP: Gecko archive: ' + str(exc))
