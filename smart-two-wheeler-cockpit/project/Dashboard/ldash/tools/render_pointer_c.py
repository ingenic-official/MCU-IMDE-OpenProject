#!/usr/bin/env python3
"""Regenerate the cropped red ARGB8888 speed pointer LVGL array."""
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "assets/source/needle-user-cropped-50x196.png"
OUTPUT = ROOT / "src/needle_user_cropped.c"


def main() -> None:
    image = Image.open(SOURCE).convert("RGBA")
    width, height = image.size
    with OUTPUT.open("w", encoding="utf-8") as stream:
        stream.write('#include "lvgl.h"\n\n')
        stream.write("/* User-supplied pointer crop 50x196, exact ARGB8888. */\n")
        stream.write("static const uint8_t pixels[] = {\n")
        for index, (r, g, b, a) in enumerate(image.getdata()):
            stream.write(f"0x{b:02x},0x{g:02x},0x{r:02x},0x{a:02x},")
            if index % 4 == 3:
                stream.write("\n")
        stream.write("\n};\n\n")
        stream.write("const lv_image_dsc_t needle_user_cropped = {\n")
        stream.write("  .header = {\n")
        stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
        stream.write("    .cf = LV_COLOR_FORMAT_ARGB8888,\n")
        stream.write("    .flags = 0,\n")
        stream.write(f"    .w = {width},\n")
        stream.write(f"    .h = {height},\n")
        stream.write(f"    .stride = {width * 4},\n")
        stream.write("    .reserved_2 = 0,\n")
        stream.write("  },\n")
        stream.write("  .data_size = sizeof(pixels),\n")
        stream.write("  .data = pixels,\n")
        stream.write("};\n")


if __name__ == "__main__":
    main()
