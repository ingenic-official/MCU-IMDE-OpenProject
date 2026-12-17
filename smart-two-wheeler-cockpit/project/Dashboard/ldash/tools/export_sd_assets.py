#!/usr/bin/env python3
"""Export the default SD theme as LVGL 9 binary image files.

The files are read through the project's LVGL "S:" DFS adapter with paths such
as S:/RAS/theme-default/background.bin. The conversion preserves 32-bit alpha
for themed assets and uses the exact panel dimensions for the static layer.
"""
from __future__ import annotations

import argparse
import json
import struct
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUTPUT = ROOT.parent / "sdcard/RAS/theme-default"

LV_IMAGE_HEADER_MAGIC = 0x19
LV_COLOR_FORMAT_ARGB8888 = 0x10


def write_lvgl_bin(image: Image.Image, output: Path) -> None:
    image = image.convert("RGBA")
    width, height = image.size
    if width > 0xFFFF or height > 0xFFFF:
        raise ValueError(f"image too large: {width}x{height}")
    stride = width * 4
    header = struct.pack(
        "<BBHHHHH",
        LV_IMAGE_HEADER_MAGIC,
        LV_COLOR_FORMAT_ARGB8888,
        0,
        width,
        height,
        stride,
        0,
    )
    # LVGL's ARGB8888 byte order on this little-endian target is B, G, R, A.
    pixels = bytearray()
    for red, green, blue, alpha in image.getdata():
        pixels.extend((blue, green, red, alpha))
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(header + pixels)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--background", type=Path,
                        default=ROOT / "assets/dashboard-static-runtime-1024x600.png")
    parser.add_argument("--needle", type=Path,
                        default=ROOT / "assets/source/needle-user-cropped-50x196.png")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()

    background = Image.open(args.background)
    if background.size != (1024, 600):
        raise SystemExit(f"background must be 1024x600, got {background.size}")
    needle = Image.open(args.needle)
    write_lvgl_bin(background, args.output / "background.bin")
    write_lvgl_bin(needle, args.output / "needle.bin")
    print(json.dumps({
        "output": str(args.output),
        "background": str(args.output / "background.bin"),
        "needle": str(args.output / "needle.bin"),
    }, indent=2))


if __name__ == "__main__":
    main()
