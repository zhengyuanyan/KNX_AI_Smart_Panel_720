#!/usr/bin/env python3
"""Build the LittleFS image for KNX Smart Panel 720 resources.

Usage:
    python tools/build_littlefs.py
    python tools/build_littlefs.py --src resources/fs --output resources/littlefs.bin --size 8M
"""
from __future__ import annotations

import argparse
import posixpath
from pathlib import Path

from littlefs import LittleFS, UserContext


def parse_size(value: str) -> int:
    text = str(value).strip().upper()
    scale = 1
    if text.endswith("K"):
        scale = 1024
        text = text[:-1]
    elif text.endswith("M"):
        scale = 1024 * 1024
        text = text[:-1]
    size = int(text, 0) * scale
    if size < 4096 or size % 4096 != 0:
        raise argparse.ArgumentTypeError("size must be a multiple of 4096 bytes")
    return size


def build_image(src_dir: Path, output: Path, size: int) -> None:
    if not src_dir.is_dir():
        raise SystemExit(f"source directory not found: {src_dir}")

    block_size = 4096
    block_count = size // block_size
    buffer = bytearray(size)
    context = UserContext(buffer=buffer)
    fs = LittleFS(context=context, mount=False, block_size=block_size, block_count=block_count)
    fs.format()
    fs.mount()

    file_count = 0
    total_bytes = 0
    for path in sorted(src_dir.rglob("*")):
        rel = path.relative_to(src_dir).as_posix()
        if path.is_dir():
            fs.makedirs(rel, exist_ok=True)
            continue
        parent = posixpath.dirname(rel)
        if parent:
            fs.makedirs(parent, exist_ok=True)
        data = path.read_bytes()
        with fs.open(rel, "wb") as handle:
            handle.write(data)
        file_count += 1
        total_bytes += len(data)
        print(f"  + {rel} ({len(data)} bytes)")

    fs.unmount()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(buffer)

    verify_ctx = UserContext(buffer=bytearray(buffer))
    verify_fs = LittleFS(context=verify_ctx, mount=True, block_size=block_size, block_count=block_count)
    fs_stat = verify_fs.fs_stat()
    for path in sorted(src_dir.rglob("*")):
        if path.is_dir():
            continue
        rel = path.relative_to(src_dir).as_posix()
        with verify_fs.open(rel, "rb") as handle:
            if handle.read() != path.read_bytes():
                raise SystemExit(f"verification failed for {rel}")
    print(f"Built {output} ({len(buffer)} bytes), {file_count} files, {total_bytes} payload bytes")
    print(f"LittleFS stat: block_size={fs_stat.block_size}, block_count={fs_stat.block_count}, "
          f"name_max={fs_stat.name_max}")


def main() -> None:
    project_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Build LittleFS image for KNX Smart Panel 720")
    parser.add_argument("--src", type=Path, default=project_root / "resources" / "fs")
    parser.add_argument("--output", type=Path, default=project_root / "resources" / "littlefs.bin")
    parser.add_argument("--size", type=parse_size, default=parse_size("8M"))
    args = parser.parse_args()
    build_image(args.src, args.output, args.size)


if __name__ == "__main__":
    main()
