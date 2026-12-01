#!/usr/bin/env python3
"""Build and verify DaliNira's C Tor runtime from signed Tor Project sources."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import tempfile


RELEASE = Path(__file__).resolve().parents[1] / "packaging/tor/source-release.json"
FILES = {
    "tor": "src/app/tor",
    "geoip": "src/config/geoip",
    "geoip6": "src/config/geoip6",
    "LICENSE-TOR.txt": "LICENSE",
}
MANIFEST_NAME = "tor-manifest.json"
CONFIGURE_FLAGS = (
    "--enable-seccomp", "--enable-gcc-hardening", "--enable-linker-hardening",
    "--disable-systemd", "--disable-asciidoc", "--disable-unittests",
    "--disable-lzma", "--disable-zstd",
)


def sha256(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def verify(directory, release):
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError("Tor runtime must be a real directory")
    if {path.name for path in directory.iterdir()} != FILES.keys() | {MANIFEST_NAME}:
        raise ValueError("unexpected Tor runtime file list")
    for name in FILES.keys() | {MANIFEST_NAME}:
        mode = (directory / name).lstat().st_mode
        expected = 0o755 if name == "tor" else 0o644
        if not stat.S_ISREG(mode) or stat.S_IMODE(mode) != expected:
            raise ValueError(f"invalid Tor runtime file or mode: {name}")
    manifest = json.loads((directory / MANIFEST_NAME).read_bytes())
    if (manifest["source"] != release or manifest["version"] != release["version"]
            or manifest["configure"] != list(CONFIGURE_FLAGS) or manifest["files"].keys() != FILES.keys()):
        raise ValueError("Tor runtime provenance does not match the pinned source")
    for name, digest in manifest["files"].items():
        if sha256(directory / name) != digest:
            raise ValueError(f"Tor runtime hash mismatch: {name}")
    if manifest["sha256"] != manifest["files"]["tor"]:
        raise ValueError("inconsistent Tor executable hash")


def verify_source(archive, checksum, signature, keyring, release):
    result = subprocess.run(
        ["gpgv", "--keyring", str(keyring.resolve()), "--status-fd", "1",
         str(signature.resolve()), str(checksum.resolve())],
        check=True, stdout=subprocess.PIPE, text=True,
    )
    signed_by = {line.split()[2] for line in result.stdout.splitlines()
                 if line.startswith("[GNUPG:] VALIDSIG ")}
    if signed_by != set(release["signingKeys"]):
        raise ValueError("Tor release checksum lacks the pinned signatures")
    name = f"tor-{release['version']}.tar.gz"
    if (checksum.read_text().split() != [release["archiveSha256"], name]
            or sha256(archive) != release["archiveSha256"]):
        raise ValueError("Tor source does not match the signed checksum and the release pin")


def build(archive, checksum, signature, keyring, directory, jobs, release):
    if directory.exists() or directory.is_symlink():
        raise ValueError("Tor runtime output directory already exists")
    verify_source(archive, checksum, signature, keyring, release)
    with tempfile.TemporaryDirectory(dir=directory.parent, prefix=".tor-build-") as work:
        work = Path(work)
        env = dict(os.environ, LC_ALL="C", TZ="UTC", SOURCE_DATE_EPOCH="1794591071")
        subprocess.run(["tar", "-xzf", str(archive.resolve()), "-C", str(work)], check=True, env=env)
        source = work / f"tor-{release['version']}"
        subprocess.run(["./configure", *CONFIGURE_FLAGS], cwd=source, check=True, env=env)
        subprocess.run(["make", f"-j{jobs}", "src/app/tor"], cwd=source, check=True, env=env)
        dynamic = subprocess.check_output(["readelf", "-d", str(source / FILES["tor"])], text=True)
        if "[libseccomp.so." not in dynamic or "(RPATH)" in dynamic or "(RUNPATH)" in dynamic:
            raise ValueError("Tor must link libseccomp and have no build-time library search path")
        staged = work / "runtime"
        staged.mkdir(mode=0o755)
        for dest, relative in FILES.items():
            path = staged / dest
            path.write_bytes((source / relative).read_bytes())
            path.chmod(0o755 if dest == "tor" else 0o644)
        files = {name: sha256(staged / name) for name in FILES}
        manifest = {"source": release, "version": release["version"], "sha256": files["tor"],
                    "files": files, "configure": list(CONFIGURE_FLAGS)}
        (staged / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        (staged / MANIFEST_NAME).chmod(0o644)
        verify(staged, release)
        staged.rename(directory)


def fetch(directory, jobs, release):
    def download(url, path):
        subprocess.run(["curl", "--fail", "--silent", "--show-error", "--location",
                        "--proto", "=https", "--max-time", "90", "--output", str(path), url], check=True)

    with tempfile.TemporaryDirectory(prefix="dalinira-tor-download-") as tmp:
        downloads = Path(tmp)
        archive = downloads / "tor.tar.gz"
        checksum = downloads / "tor.sha256sum"
        signature = downloads / "tor.sha256sum.asc"
        keyring = downloads / "source-release.gpg"
        url = release["archiveUrl"]
        for suffix, destination in (("", archive), (".sha256sum", checksum), (".sha256sum.asc", signature)):
            download(url + suffix, destination)
        with keyring.open("xb") as output:
            for fingerprint in release["signingKeys"]:
                key = downloads / (fingerprint + ".asc")
                binary_key = downloads / (fingerprint + ".gpg")
                download(f"https://keys.openpgp.org/vks/v1/by-fingerprint/{fingerprint}", key)
                subprocess.run(["gpg", "--no-options", "--homedir", str(downloads), "--batch",
                                "--dearmor", "--output", str(binary_key), str(key)], check=True)
                output.write(binary_key.read_bytes())
        build(archive, checksum, signature, keyring, directory, jobs, release)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    staging = commands.add_parser("build")
    for name in ("archive", "checksum", "signature", "keyring"):
        staging.add_argument(name, type=Path)
    download = commands.add_parser("fetch")
    verify_parser = commands.add_parser("verify")
    for command in (staging, download, verify_parser):
        command.add_argument("directory", type=Path)
    for command in (staging, download):
        command.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    release = json.loads(RELEASE.read_bytes())
    try:
        if args.action == "build":
            build(args.archive, args.checksum, args.signature, args.keyring, args.directory, args.jobs, release)
        elif args.action == "fetch":
            fetch(args.directory, args.jobs, release)
        else:
            verify(args.directory, release)
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Tor runtime rejected: {error}\n")
    print(f"Verified C Tor {release['version']} at {args.directory}")


if __name__ == "__main__":
    main()
