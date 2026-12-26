#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Alex.K.
"""Tests for make_device_label.py. Standard library only; the drawing itself
is skipped when the optional `segno` package is missing."""

import contextlib
import importlib.util
import io
import os
import stat
import sys
import tempfile
import unittest
import xml.dom.minidom
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import make_device_label as label  # noqa: E402

SECRET = bytes(range(32))


class DeriveTest(unittest.TestCase):
    def test_matches_the_firmware(self):
        # The same values are checked in test/host/test_provisioning_secrets.cpp.
        self.assertEqual(label.derive_passphrase(bytes(range(16))), "OGTGNWR7ZHN5GRNK")
        self.assertEqual(label.derive_passphrase(SECRET), "VJ4GKQTPRAECVCB6")
        self.assertEqual(label.derive_passphrase(bytes(range(64))), "I5EXYLUNRVZUFWP4")

    def test_rejects_wrong_length(self):
        for length in (0, 15, 65):
            with self.assertRaises(ValueError):
                label.derive_passphrase(bytes(length))


class ParseTest(unittest.TestCase):
    def test_gateway_id(self):
        self.assertEqual(label.parse_gateway_id("00:12:4B:AA:BB:CC\n"), "00124baabbcc")
        for bad in ("", "00:12:4b:aa:bb", "00:12:4b:ff:fe:aa:bb:cc", "zz:12:4b:aa:bb:cc", "00:00:00:00:00:00"):
            with self.assertRaises(ValueError):
                label.parse_gateway_id(bad)

    def test_secret(self):
        self.assertEqual(label.parse_secret("00fF\n"), b"\x00\xff")
        for bad in ("", "0", "xy", "00 ff"):
            with self.assertRaises(ValueError):
                label.parse_secret(bad)


class LabelTest(unittest.TestCase):
    def test_data(self):
        data = label.label_data("00124baabbcc", SECRET)
        self.assertEqual(data["wifi_qr"], "WIFI:T:WPA;S:zigbee-gateway-aabbcc;P:VJ4GKQTPRAECVCB6;;")
        self.assertEqual(data["setup_qr"], f"https://zigbee-gateway-aabbcc.local/#setup={SECRET.hex()}")

    @unittest.skipUnless(importlib.util.find_spec("segno"), "segno is not installed")
    def test_svg_is_valid_and_complete(self):
        data = label.label_data("00124baabbcc", SECRET)
        svg = label.render_svg(data)
        xml.dom.minidom.parseString(svg)
        self.assertEqual(svg.count("<path"), 2)
        for key in ("ssid", "passphrase", "url"):
            self.assertIn(data[key], svg)

    def test_output_is_private_even_if_the_file_existed(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "label.svg"
            path.write_text("old")
            path.chmod(0o644)
            label.write_private(path, "new")
            self.assertEqual(path.read_text(), "new")
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
            self.assertEqual(os.listdir(folder), ["label.svg"])


class MainTest(unittest.TestCase):
    def run_main(self, code: Path, output: Path) -> int:
        with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            return label.main(["--mac", "00:12:4b:aa:bb:cc", "--code-file", str(code), "--output", str(output)])

    def test_never_overwrites_the_device_code(self):
        with tempfile.TemporaryDirectory() as folder:
            code = Path(folder) / "code"
            code.write_text(SECRET.hex())
            link = Path(folder) / "link"
            link.symlink_to(code)
            for output in (code, link):
                self.assertEqual(self.run_main(code, output), 1)
                self.assertEqual(code.read_text(), SECRET.hex())

    def test_bad_output_path_is_an_error_message(self):
        with tempfile.TemporaryDirectory() as folder:
            code = Path(folder) / "code"
            code.write_text(SECRET.hex())
            self.assertEqual(self.run_main(code, Path(folder) / "missing" / "label.svg"), 1)
            self.assertEqual(self.run_main(code, Path(folder)), 1)
            self.assertEqual(os.listdir(folder), ["code"])


if __name__ == "__main__":
    unittest.main()
