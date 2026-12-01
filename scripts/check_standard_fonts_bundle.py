#!/usr/bin/env python3
"""Verify the staged DaliNira standard font bundle (no fontconfig, no browser)."""
import hashlib
import sys
import xml.dom.minidom
from pathlib import Path

FONT_SUFFIXES = {".ttf", ".ttc", ".otf", ".woff", ".woff2"}


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: check_standard_fonts_bundle.py <fonts-standard dir>", file=sys.stderr)
        return 2
    root = Path(sys.argv[1])
    errors = []
    manifest = {}
    manifest_path = root / "MANIFEST.sha256"
    if not manifest_path.is_file():
        print(f"missing {manifest_path}", file=sys.stderr)
        return 1
    for line in manifest_path.read_text().splitlines():
        if not line.strip():
            continue
        digest, _, rel = line.partition("  ")
        manifest[rel.strip()] = digest.strip()
    total = 0
    for rel, digest in sorted(manifest.items()):
        path = root / rel
        if not rel.startswith("fonts/") or ".." in Path(rel).parts:
            errors.append(f"bad manifest path: {rel}")
        elif not path.is_file():
            errors.append(f"missing font: {rel}")
        else:
            data = path.read_bytes()
            total += len(data)
            if hashlib.sha256(data).hexdigest() != digest:
                errors.append(f"sha256 mismatch: {rel}")
    for path in (root / "fonts").rglob("*"):
        if path.is_file() and path.suffix.lower() in FONT_SUFFIXES:
            rel = path.relative_to(root).as_posix()
            if rel not in manifest:
                errors.append(f"font not in manifest: {rel}")
    for lic, needle in (("OFL-1.1-Noto.txt", "SIL Open Font License"),
                        ("Liberation-LICENSE.txt", "SIL Open Font License")):
        lp = root / "LICENSES" / lic
        if not lp.is_file() or needle not in lp.read_text(errors="replace"):
            errors.append(f"licence missing or wrong: LICENSES/{lic}")
    if not (root / "README.md").is_file():
        errors.append("missing README.md")
    conf = root / "fonts.conf.in"
    if not conf.is_file():
        errors.append("missing fonts.conf.in")
    else:
        text = conf.read_text()
        try:
            xml.dom.minidom.parseString(text.encode())
        except Exception as exc:
            errors.append(f"fonts.conf.in is not well-formed XML: {exc}")
        for needle in ("@DALINIRA_STANDARD_FONTS_DIR@", "@DALINIRA_STANDARD_FONTS_CACHE@",
                       "<family>Arial</family>", "<family>Times New Roman</family>",
                       "<family>Courier New</family>"):
            if needle not in text:
                errors.append(f"fonts.conf.in lacks {needle}")
    for e in errors:
        print("ERROR:", e, file=sys.stderr)
    print(f"standard fonts: {len(manifest)} files, {total / 1048576:.1f} MiB")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
