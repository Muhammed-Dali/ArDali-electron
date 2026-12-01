#!/usr/bin/env python3
"""Focused branding checks. Run with python3 tools/test_application_logo.py.

Requires ImageMagick. Does not build or launch Gecko or install anything.
"""
import base64
from html.parser import HTMLParser
from pathlib import Path
import struct
import subprocess
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
ICONS = ROOT / "browser/assets/icons"
SIZES = (16, 24, 32, 48, 64, 128, 256, 512)


class ApplicationLogoTest(unittest.TestCase):
    def test_png_sizes_and_transparency(self):
        for size in (*SIZES, 1024):
            with self.subTest(size=size):
                name = f"dalinira-browser-{size}.png" if size != 1024 else "dalinira-browser.png"
                path = ICONS / name
                data = path.read_bytes()
                self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
                self.assertEqual(struct.unpack(">IIBB", data[16:26]), (size, size, 8, 6))
                alpha = subprocess.check_output([
                    "magick", str(path), "-alpha", "extract", "-depth", "8", "gray:-"
                ])
                self.assertEqual(min(alpha), 0)
                self.assertEqual(max(alpha), 255)
                self.assertTrue(any(0 < value < 255 for value in alpha))

    def test_ico_frames_match_png_pixels(self):
        path = ICONS / "dalinira-browser.ico"
        data = path.read_bytes()
        self.assertEqual(struct.unpack("<HHH", data[:6]), (0, 1, 7))
        for index, size in enumerate(SIZES[:-1]):
            with self.subTest(size=size):
                width, height = data[6 + index * 16:8 + index * 16]
                self.assertEqual((width or 256, height or 256), (size, size))
                def pixels(file):
                    return subprocess.check_output(["magick", str(file), "-depth", "8", "rgba:-"])
                self.assertEqual(pixels(f"{path}[{index}]"), pixels(ICONS / f"dalinira-browser-{size}.png"))

    def test_documentation_and_website_use_official_art(self):
        for name, size in (
            ("docs/images/dalinira-icon.png", 512),
            ("website/assets/images/dalinira-logo.png", 1024),
            ("website/assets/images/dalinira-logo-512.png", 512),
            ("website/assets/images/dalinira-logo-128.png", 128),
            ("website/favicon.png", 32),
        ):
            source = "dalinira-browser.png" if size == 1024 else f"dalinira-browser-{size}.png"
            self.assertEqual((ROOT / name).read_bytes(), (ICONS / source).read_bytes())
        svg = ET.parse(ROOT / "website/favicon.svg").getroot()
        image = svg.find("{http://www.w3.org/2000/svg}image")
        self.assertEqual(base64.b64decode(image.attrib["href"].split(",", 1)[1]),
                         (ICONS / "dalinira-browser-128.png").read_bytes())
        self.assertIn('src="docs/images/dalinira-icon.png"', (ROOT / "README.md").read_text().split("</p>")[0])

    def test_resource_and_launcher_routes(self):
        cmake = (ROOT / "CMakeLists.txt").read_text()
        for size in SIZES:
            self.assertIn(f"browser/assets/icons/dalinira-browser-{size}.png",
                          cmake.split('"app_icons"', 1)[1].split(")", 1)[0])
            self.assertIn(f"icons/hicolor/{size}x{size}/apps RENAME dalinira.png", cmake)
        self.assertIn("Icon=dalinira\n", (ROOT / "browser/resources/linux/dalinira.desktop.in").read_text())
        self.assertIn('dalinira-browser.ico', (ROOT / "browser/resources/windows/dalinira-browser.rc").read_text())
        resolver = (ROOT / "browser/native/newtab/new_tab_asset_resolver.cpp").read_text()
        self.assertIn('"/dalinira-browser.png", "image/png", ":/assets/icons/dalinira-browser-128.png"', resolver)
        html = (ROOT / "browser/native/newtab/new_tab_html.cpp").read_text()
        self.assertIn('<div class="brand"><img src="dalinira-browser.png"', html)
        self.assertIn('<span class="search-icon"><img src="dalinira-browser.png"', html)

    def test_new_tab_head_passes_gecko_bundle_validation(self):
        # Gecko rejects the entire bundle if its parsed DOM contains a link,
        # including a favicon link. Native tabs already use BrowserIcons::appIcon.
        html = (ROOT / "browser/native/newtab/new_tab_html.cpp").read_text()
        head = html.split("<head>", 1)[1].split("</head>", 1)[0]
        forbidden = []

        class HeadParser(HTMLParser):
            def handle_starttag(self, tag, attrs):
                if tag in {"script", "iframe", "object", "embed", "base", "link"}:
                    forbidden.append(tag)
                if tag == "meta" and any(key == "http-equiv" for key, _ in attrs):
                    forbidden.append("meta[http-equiv]")

        HeadParser().feed(head)
        self.assertEqual(forbidden, [], "Gecko rejects the whole New Tab bundle")


if __name__ == "__main__":
    unittest.main()
