#!/usr/bin/env python3
"""Regenerate the default Bluetooth music cover as LVGL ARGB8888 pixels."""
from pathlib import Path

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "assets/music-cover-photoreal-glyph-104.png"
OUTPUT = ROOT / "src/media_cover_placeholder.c"
SIZE = 92


def main() -> None:
    source = Image.open(SOURCE).convert("RGBA")
    image = source.resize((SIZE, SIZE), Image.Resampling.LANCZOS)

    # LVGL ARGB8888 uses native-endian 32-bit words on this little-endian
    # target. Its memory byte order is therefore B, G, R, A.
    pixels = image.tobytes("raw", "BGRA")
    if len(pixels) != SIZE * SIZE * 4:
        raise RuntimeError(f"unexpected BGRA payload size: {len(pixels)}")

    with OUTPUT.open("w", encoding="utf-8") as stream:
        stream.write('#include "lvgl.h"\n\n')
        stream.write(
            "/* 92x92 LVGL ARGB8888 default artwork. "
            "Little-endian pixels are B,G,R,A. */\n"
        )
        stream.write("static const uint8_t pixels[] = {\n")
        for offset in range(0, len(pixels), 64):
            row = pixels[offset:offset + 64]
            stream.write(
                "    " + ",".join(f"0x{value:02x}" for value in row) + ",\n"
            )
        stream.write("};\n\n")
        stream.write("const lv_image_dsc_t media_cover_placeholder_a8 = {\n")
        stream.write("  .header = {\n")
        stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
        stream.write("    .cf = LV_COLOR_FORMAT_ARGB8888,\n")
        stream.write("    .flags = 0,\n")
        stream.write(f"    .w = {SIZE},\n")
        stream.write(f"    .h = {SIZE},\n")
        stream.write(f"    .stride = {SIZE * 4},\n")
        stream.write("    .reserved_2 = 0,\n")
        stream.write("  },\n")
        stream.write("  .data_size = sizeof(pixels),\n")
        stream.write("  .data = pixels,\n")
        stream.write("};\n")


if __name__ == "__main__":
    main()
