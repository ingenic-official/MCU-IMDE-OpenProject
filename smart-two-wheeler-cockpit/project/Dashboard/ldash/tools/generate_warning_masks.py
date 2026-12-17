#!/usr/bin/env python3
"""Generate transparent A8 tell-tale masks from the authored icon pack."""

from pathlib import Path

from PIL import Image


ROOT = Path(__file__).resolve().parent.parent
ICON_ROOT = ROOT / "assets/vehicle-icons/png/48"
OUTPUT = ROOT / "src/ldash_warning_masks_a8.c"

MASKS = (
    ("ldash_warning_highbeam_a8", "highbeam-white.png", 36, 36, 0),
    ("ldash_warning_abs_a8", "abs_fault-amber.png", 36, 36, 34),
    ("ldash_warning_tc_a8", "traction_control-amber.png", 36, 36, 34),
)


def normalized_alpha(filename: str, width: int, height: int,
                     floor: int) -> Image.Image:
    image = Image.open(ICON_ROOT / filename).convert("RGBA")
    alpha = image.getchannel("A")
    alpha = alpha.crop(alpha.getbbox())
    alpha.thumbnail((width, height), Image.Resampling.LANCZOS)
    # Preserve hollow glyph interiors. The authored ABS sprite has opaque
    # alpha inside its black disc, so alpha alone would recolor the entire
    # disc as one luminous circle.
    luminance = image.convert("RGB").crop(image.getchannel("A").getbbox())
    luminance = luminance.resize(alpha.size, Image.Resampling.LANCZOS)
    mask_pixels = []
    for (red, green, blue), alpha_value in zip(
            luminance.getdata(), alpha.getdata()):
        color = max(red, green, blue)
        chroma = color - min(red, green, blue)
        coverage = max(color, chroma * 2)
        mask_pixels.append(
            0 if coverage <= floor
            else min(255, coverage * alpha_value // 255)
        )
    mask = Image.new("L", alpha.size, 0)
    mask.putdata(mask_pixels)
    cell = Image.new("L", (width, height), 0)
    cell.paste(mask, ((width - mask.width) // 2,
                      (height - mask.height) // 2))
    return cell


with OUTPUT.open("w", encoding="utf-8") as stream:
    stream.write('#include "lvgl.h"\n\n')
    stream.write(
        "/* Transparent warning masks from the authored vehicle-icon pack. */\n"
    )
    for identifier, filename, width, height, floor in MASKS:
        mask = normalized_alpha(filename, width, height, floor)
        stream.write(f"static const uint8_t {identifier}_pixels[] = {{\n")
        for row in range(height):
            values = mask.tobytes()[row * width:(row + 1) * width]
            stream.write(
                "    " + ",".join(f"0x{value:02x}" for value in values) +
                ",\n"
            )
        stream.write("};\n\n")
        stream.write(f"const lv_image_dsc_t {identifier} = {{\n")
        stream.write("  .header = {\n")
        stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
        stream.write("    .cf = LV_COLOR_FORMAT_A8,\n")
        stream.write("    .flags = 0,\n")
        stream.write(f"    .w = {width},\n")
        stream.write(f"    .h = {height},\n")
        stream.write(f"    .stride = {width},\n")
        stream.write("    .reserved_2 = 0,\n")
        stream.write("  },\n")
        stream.write(f"  .data_size = sizeof({identifier}_pixels),\n")
        stream.write(f"  .data = {identifier}_pixels,\n")
        stream.write("};\n\n")

print(OUTPUT)
