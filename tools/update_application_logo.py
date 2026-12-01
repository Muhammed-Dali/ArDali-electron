#!/usr/bin/env python3
"""Regenerate application branding with ImageMagick; no installation required.

Usage: python3 tools/update_application_logo.py ~/DaliNira.png
The input artwork is fitted, never stretched or cropped. Feature icons are untouched.
"""

import base64
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SIZES = (16, 24, 32, 48, 64, 128, 256, 512)


def generate(source):
    icons = ROOT / "browser/assets/icons"
    for size in (*SIZES, 1024):
        name = f"dalinira-browser-{size}.png" if size != 1024 else "dalinira-browser.png"
        subprocess.run([
            "magick", str(source), "-colorspace", "sRGB", "-alpha", "on",
            "-filter", "Lanczos", "-resize", f"{size}x{size}",
            "-gravity", "center", "-background", "none", "-extent", f"{size}x{size}",
            "-depth", "8", "-strip", f"PNG32:{icons / name}",
        ], check=True)
    # Use the exact small PNGs for each ICO frame, including 24/48/64px.
    subprocess.run([
        "magick", *(str(icons / f"dalinira-browser-{s}.png") for s in SIZES if s <= 256),
        str(icons / "dalinira-browser.ico"),
    ], check=True)
    for src, dest in (
        ("dalinira-browser-512.png", "docs/images/dalinira-icon.png"),
        ("dalinira-browser.png", "website/assets/images/dalinira-logo.png"),
        ("dalinira-browser-512.png", "website/assets/images/dalinira-logo-512.png"),
        ("dalinira-browser-128.png", "website/assets/images/dalinira-logo-128.png"),
        ("dalinira-browser-32.png", "website/favicon.png"),
    ):
        shutil.copyfile(icons / src, ROOT / dest)
    # Retain the existing favicon URL with self-contained official raster art.
    encoded = base64.b64encode((icons / "dalinira-browser-128.png").read_bytes()).decode()
    (ROOT / "website/favicon.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">\n'
        '  <title>DaliNira Browser</title>\n'
        f'  <image width="128" height="128" href="data:image/png;base64,{encoded}"/>\n'
        '</svg>\n'
    )


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    generate(Path(sys.argv[1]).expanduser().resolve(strict=True))
