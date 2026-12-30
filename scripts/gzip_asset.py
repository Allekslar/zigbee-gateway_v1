#!/usr/bin/env python3
"""Generate deterministic gzip-compressed assets for embedded web UI files."""

from __future__ import annotations

import gzip
import hashlib
from pathlib import Path
import sys


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: gzip_asset.py <src> <dst> [<versioned asset>...]", file=sys.stderr)
        return 1

    src = Path(sys.argv[1])
    dst = Path(sys.argv[2])
    dst.parent.mkdir(parents=True, exist_ok=True)

    data = src.read_bytes()
    if len(sys.argv) > 3:
        # The assets are served as immutable, so their URL must change whenever
        # their content does.
        digest = hashlib.sha256()
        for asset in sys.argv[3:]:
            digest.update(Path(asset).read_bytes())
        if b"__ASSET_VERSION__" not in data:
            print(f"{src}: __ASSET_VERSION__ placeholder missing", file=sys.stderr)
            return 1
        data = data.replace(b"__ASSET_VERSION__", digest.hexdigest()[:12].encode())
    with gzip.GzipFile(filename="", mode="wb", fileobj=dst.open("wb"), compresslevel=9, mtime=0) as gz_file:
        gz_file.write(data)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
