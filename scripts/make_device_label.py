#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Alex.K.
"""Draws the printable label of one gateway as an SVG file.

The label carries two QR codes: the first joins a phone to the setup access
point, the second opens the gateway's page and passes it the device code. The
same data is printed as text for typing by hand.

The label is a secret: anyone who has it can join the setup access point.
Creating the administrator also takes a press of the button on the board.

Needs the `segno` package (pip install segno).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import os
import re
import sys
import tempfile
from pathlib import Path

# Must match derive_provisioning_passphrase() in
# components/service/provisioning_secrets.cpp.
PASSPHRASE_LABEL = b"zgw-setup-ap-pw1"
PASSPHRASE_BYTES = 10
MIN_SECRET_BYTES = 16
MAX_SECRET_BYTES = 64

HOST_PREFIX = "zigbee-gateway"  # kGatewayHostNamePrefix
QR_QUIET_ZONE = 4  # modules, required by the QR standard


def derive_passphrase(secret: bytes) -> str:
    if not MIN_SECRET_BYTES <= len(secret) <= MAX_SECRET_BYTES:
        raise ValueError(f"device code must be {MIN_SECRET_BYTES} to {MAX_SECRET_BYTES} bytes, got {len(secret)}")
    derived = hashlib.pbkdf2_hmac("sha256", secret, PASSPHRASE_LABEL, 1, PASSPHRASE_BYTES)
    return base64.b32encode(derived).decode("ascii")


def parse_gateway_id(text: str) -> str:
    gateway_id = text.strip().lower().replace(":", "")
    if not re.fullmatch(r"[0-9a-f]{12}", gateway_id) or gateway_id == "0" * 12:
        raise ValueError(f"not a base MAC address: {text}")
    return gateway_id


def parse_secret(text: str) -> bytes:
    value = text.strip()
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2})+", value):
        raise ValueError("device code must be a hex string")
    return bytes.fromhex(value)


def label_data(gateway_id: str, secret: bytes) -> dict[str, str]:
    name = f"{HOST_PREFIX}-{gateway_id[-6:]}"
    passphrase = derive_passphrase(secret)
    return {
        "ssid": name,
        "passphrase": passphrase,
        "url": f"https://{name}.local",
        "code": secret.hex(),
        # Neither value contains a character that the Wi-Fi QR format escapes.
        "wifi_qr": f"WIFI:T:WPA;S:{name};P:{passphrase};;",
        # The part after # stays in the browser and is not sent in the request.
        "setup_qr": f"https://{name}.local/#setup={secret.hex()}",
    }


def qr_path(text: str, x: float, y: float, size: float) -> str:
    import segno

    matrix = [bytes(row) for row in segno.make(text, micro=False, error="m").matrix]
    scale = size / (len(matrix) + 2 * QR_QUIET_ZONE)
    parts = []
    for row_index, row in enumerate(matrix):
        for column_index, dark in enumerate(row):
            if dark:
                parts.append(f"M{column_index + QR_QUIET_ZONE} {row_index + QR_QUIET_ZONE}h1v1h-1z")
    return f'<path transform="translate({x} {y}) scale({scale:.5f})" d="{"".join(parts)}"/>'


def render_svg(data: dict[str, str]) -> str:
    """90 x 58 mm label. Values are safe to embed: hex, Base32 and fixed text."""
    code = data["code"]
    code_lines = [" ".join(code[i : i + 32][j : j + 4] for j in range(0, len(code[i : i + 32]), 4))
                  for i in range(0, len(code), 32)]
    code_text = "".join(
        f'<text x="4" y="{50.5 + 2.6 * index:.1f}" font-size="2" font-family="monospace">{line}</text>'
        for index, line in enumerate(code_lines)
    )
    height = 55 + 2.6 * (len(code_lines) - 1)
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="90mm" height="{height:.1f}mm" viewBox="0 0 90 {height:.1f}" font-family="sans-serif">
<rect width="90" height="{height:.1f}" fill="#fff"/>
<text x="4" y="5.5" font-size="3" font-weight="bold">1. Join Wi-Fi</text>
<text x="48" y="5.5" font-size="3" font-weight="bold">2. Open setup</text>
{qr_path(data["wifi_qr"], 2, 6, 32)}
{qr_path(data["setup_qr"], 46, 6, 32)}
<text x="4" y="41" font-size="2.3">{data["ssid"]}</text>
<text x="4" y="44.5" font-size="2.6" font-family="monospace">{data["passphrase"]}</text>
<text x="48" y="41" font-size="2">{data["url"]}</text>
<text x="4" y="48" font-size="2">Device code</text>
{code_text}
</svg>
"""


def write_private(path: Path, text: str) -> None:
    """Writes a file only the owner can read. A failure keeps the old file."""
    descriptor, temporary = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")  # mode 0600
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            handle.write(text)
        os.replace(temporary, path)
    except BaseException:
        os.unlink(temporary)
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mac", required=True, help="base MAC of the board, as printed by esptool.py read_mac")
    parser.add_argument("--code-file", required=True, type=Path, help="file with the device code (PoP) as hex")
    parser.add_argument("--output", required=True, type=Path, help="SVG file to write; keep it out of the repository")
    args = parser.parse_args(argv)

    try:
        if args.output.exists() and args.output.samefile(args.code_file):
            raise ValueError("--output is the device code file")
        data = label_data(parse_gateway_id(args.mac), parse_secret(args.code_file.read_text(encoding="utf-8")))
        write_private(args.output, render_svg(data))
    except ImportError:
        print("The 'segno' package is missing: pip install segno", file=sys.stderr)
        return 1
    except (OSError, ValueError) as error:
        print(f"Cannot make the label: {error}", file=sys.stderr)
        return 1

    print(f"Label for {data['ssid']} written to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
