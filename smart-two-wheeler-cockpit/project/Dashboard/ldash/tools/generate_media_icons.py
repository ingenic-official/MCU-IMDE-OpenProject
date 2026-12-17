#!/usr/bin/env python3
"""Generate crisp A8 transport masks accepted by the product UI."""
from pathlib import Path

from PIL import Image, ImageDraw


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "src/media_icons_a8.c"
WIDTH = HEIGHT = 38
SMALL_SIZE = 28


def previous(draw):
    draw.rectangle((7, 7, 10, 31), fill=255)
    draw.polygon([(14, 7), (30, 19), (14, 31)], fill=255)


def play(draw):
    draw.polygon([(10, 6), (32, 19), (10, 32)], fill=255)


def pause(draw):
    draw.rectangle((11, 6, 16, 31), fill=255)
    draw.rectangle((23, 6, 28, 31), fill=255)


def next(draw):
    draw.polygon([(7, 7), (25, 19), (7, 31)], fill=255)
    draw.rectangle((28, 7, 31, 30), fill=255)


def previous_small(draw):
    # Previous track: bar on the left, arrow pointing left.
    draw.rectangle((4, 5, 7, 22), fill=255)
    draw.polygon([(23, 5), (10, 14), (23, 22)], fill=255)


def play_small(draw):
    draw.polygon([(5, 4), (23, 14), (5, 23)], fill=255)


def pause_small(draw):
    draw.rectangle((6, 4, 10, 23), fill=255)
    draw.rectangle((17, 4, 21, 23), fill=255)


def next_small(draw):
    draw.polygon([(5, 5), (17, 14), (5, 22)], fill=255)
    draw.rectangle((19, 5, 22, 22), fill=255)


IMAGES = {
    "media_icon_previous_a8": previous,
    "media_icon_play_a8": play,
    "media_icon_pause_a8": pause,
    "media_icon_next_a8": next,
}


with OUTPUT.open("w", encoding="utf-8") as stream:
    stream.write('#include "lvgl.h"\n#include "ldash_internal.h"\n\n')
    stream.write("/* Crisp masks matching the accepted media controls. */\n")
    for identifier, drawer in IMAGES.items():
        image = Image.new("L", (WIDTH, HEIGHT), 0)
        drawer(ImageDraw.Draw(image))
        pixels = image.tobytes()

        stream.write(f"static const uint8_t {identifier}_pixels[] = {{\n")
        for y in range(HEIGHT):
            row = pixels[y * WIDTH:(y + 1) * WIDTH]
            stream.write(
                "    " + ",".join(f"0x{value:02x}" for value in row) + ",\n"
            )
        stream.write("};\n\n")
        stream.write(f"const lv_image_dsc_t {identifier} = {{\n")
        stream.write("  .header = {\n")
        stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
        stream.write("    .cf = LV_COLOR_FORMAT_A8,\n")
        stream.write("    .flags = 0,\n")
        stream.write(f"    .w = {WIDTH},\n")
        stream.write(f"    .h = {HEIGHT},\n")
        stream.write(f"    .stride = {WIDTH},\n")
        stream.write("    .reserved_2 = 0,\n")
        stream.write("  },\n")
        stream.write(f"  .data_size = sizeof({identifier}_pixels),\n")
        stream.write(f"  .data = {identifier}_pixels,\n")
        stream.write("};\n\n")

    # Compact transport artwork for the v168 player card.
    small_images = {
        "media_icon_previous_28_a8": previous_small,
        "media_icon_play_28_a8": play_small,
        "media_icon_pause_28_a8": pause_small,
        "media_icon_next_28_a8": next_small,
    }
    for identifier, drawer in small_images.items():
        image = Image.new("L", (SMALL_SIZE, SMALL_SIZE), 0)
        drawer(ImageDraw.Draw(image))
        pixels = image.tobytes()
        stream.write(f"static const uint8_t {identifier}_pixels[] = {{\n")
        for y in range(SMALL_SIZE):
            row = pixels[y * SMALL_SIZE:(y + 1) * SMALL_SIZE]
            stream.write(
                "    " + ",".join(f"0x{value:02x}" for value in row) + ",\n"
            )
        stream.write("};\n\n")
        stream.write(f"const lv_image_dsc_t {identifier} = {{\n")
        stream.write("  .header = {\n")
        stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
        stream.write("    .cf = LV_COLOR_FORMAT_A8,\n")
        stream.write("    .flags = 0,\n")
        stream.write(f"    .w = {SMALL_SIZE},\n")
        stream.write(f"    .h = {SMALL_SIZE},\n")
        stream.write(f"    .stride = {SMALL_SIZE},\n")
        stream.write("    .reserved_2 = 0,\n")
        stream.write("  },\n")
        stream.write(f"  .data_size = sizeof({identifier}_pixels),\n")
        stream.write(f"  .data = {identifier}_pixels,\n")
        stream.write("};\n\n")

    stream.write("const uint8_t media_spectrum_a8[24][4] = {\n")
    heights = (2, 5, 8, 11, 6, 14, 9, 4, 12, 7, 16, 10,
               5, 13, 8, 11, 4, 15, 7, 9, 3, 12, 6, 10)
    for value in heights:
        stream.write("    {" + f"0x{value:02x},0x{value:02x},0x{value:02x},0x{value:02x}" + "},\n")
    stream.write("};\n")
