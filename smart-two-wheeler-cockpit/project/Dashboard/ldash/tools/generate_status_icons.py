#!/usr/bin/env python3
"""Generate the small A8 status icons used by the dashboard footer.

The source artwork is the supplied ldash-standard-vehicle-icons-v1 pack.
Only the status variants linked into this product are copied into the project.
The generated atlas is a single A8 image so a state change is one small LVGL
image redraw and the firmware does not carry ten unused ARGB8888 canvases.
"""
from __future__ import annotations

import shutil
from pathlib import Path

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
ICON_ROOT = ROOT / "assets/vehicle-icons"
SOURCE = ICON_ROOT / "png/48"
OUTPUT = ROOT / "src/ldash_status_icons_a8.c"
SOURCE_ROOT = ICON_ROOT

ICONS = (
    ("turn_left", "turn_left-amber.png", 0xECB044),
    ("turn_right", "turn_right-amber.png", 0xECB044),
    ("bluetooth", "bluetooth-cyan.png", 0x51D9E8),
    ("gps", "gps-cyan.png", 0x51D9E8),
    ("battery_low", "battery_low-red.png", 0xFF4B59),
    ("battery_charge", "battery_charge-red.png", 0xFF4B59),
    ("battery_temp", "battery_temp-amber.png", 0xF0B348),
    ("tyre_pressure", "tyre_pressure-amber.png", 0xF0B348),
    ("abs_fault", "abs_fault-amber.png", 0xF0B348),
    ("abs_off", "abs_off-amber.png", 0xF0B348),
    ("traction_control", "traction_control-amber.png", 0xF0B348),
    ("highbeam", "highbeam-white.png", 0xF2F6FA),
)

CELL_W = 48
CELL_H = 48
ATLAS_W = CELL_W * len(ICONS)
ATLAS_H = CELL_H

def copy_selected_assets(source_root: Path) -> None:
    """Keep attribution and licenses beside the selected source images."""
    ICON_ROOT.mkdir(parents=True, exist_ok=True)
    for name in ("ATTRIBUTION.md", "catalog.csv"):
        source = source_root / name
        if source.exists():
            shutil.copy2(source, ICON_ROOT / name)
    license_root = source_root / "licenses"
    if license_root.is_dir():
        destination = ICON_ROOT / "licenses"
        destination.mkdir(parents=True, exist_ok=True)
        for source in license_root.iterdir():
            if source.is_file():
                shutil.copy2(source, destination / source.name)
    destination = ICON_ROOT / "png/48"
    destination.mkdir(parents=True, exist_ok=True)
    for _, filename, _ in ICONS:
        shutil.copy2(source_root / "png/48" / filename,
                     destination / filename)


def write_atlas() -> None:
    atlas = Image.new("L", (ATLAS_W, ATLAS_H), 0)
    for index, (_, filename, _) in enumerate(ICONS):
        image = Image.open(SOURCE / filename).convert("RGBA")
        image.thumbnail((CELL_W, CELL_H), Image.Resampling.LANCZOS)
        cell = Image.new("L", (CELL_W, CELL_H), 0)
        cell.paste(image.getchannel("A"),
                   ((CELL_W - image.width) // 2,
                    (CELL_H - image.height) // 2))
        atlas.paste(cell, (index * CELL_W, 0))

    pixels = atlas.tobytes()
    OUTPUT.write_text("", encoding="utf-8")
    with OUTPUT.open("w", encoding="utf-8") as stream:
        stream.write('#include "lvgl.h"\n')
        stream.write('#include "ldash_status_icons.h"\n\n')
        stream.write("/* Separate A8 images generated from selected vehicle icons. */\n")
        for index, (identifier, _, _) in enumerate(ICONS):
            stream.write(f"static const uint8_t {identifier}_pixels[] = {{\n")
            for y in range(CELL_H):
                row = pixels[(y * ATLAS_W + index * CELL_W):
                             (y * ATLAS_W + (index + 1) * CELL_W)]
                stream.write(",".join(f"0x{value:02x}" for value in row) + ",\n")
            stream.write("};\n\n")
            stream.write(f"static const lv_image_dsc_t {identifier} = {{\n")
            stream.write("  .header = {\n")
            stream.write("    .magic = LV_IMAGE_HEADER_MAGIC,\n")
            stream.write("    .cf = LV_COLOR_FORMAT_A8,\n")
            stream.write("    .flags = 0,\n")
            stream.write(f"    .w = {CELL_W},\n")
            stream.write(f"    .h = {CELL_H},\n")
            stream.write(f"    .stride = {CELL_W},\n")
            stream.write("    .reserved_2 = 0,\n")
            stream.write("  },\n")
            stream.write(f"  .data_size = sizeof({identifier}_pixels),\n")
            stream.write(f"  .data = {identifier}_pixels,\n")
            stream.write("};\n\n")
        stream.write("const ldash_status_icon_t ldash_status_icons[] = {\n")
        for index, (identifier, _, color) in enumerate(ICONS):
            stream.write(
                f'    {{"{identifier}", 0x{color:06x}, '
                f"{index * CELL_W}, 0, {CELL_W}, {CELL_H}}},\n"
            )
        stream.write("};\n\n")
        stream.write(
            "const lv_image_dsc_t * const ldash_status_icon_images[] = {\n"
        )
        for identifier, _, _ in ICONS:
            stream.write(f"    &{identifier},\n")
        stream.write("};\n\n")

def main() -> None:
    if SOURCE_ROOT != ICON_ROOT:
        copy_selected_assets(SOURCE_ROOT)
    ICON_ROOT.joinpath("SELECTED.md").write_text(
        "# Selected dashboard status icons\n\n"
        "These are the status symbols currently linked by the product:\n\n"
        + "".join(f"- `{identifier}`\n" for identifier, _, _ in ICONS),
        encoding="utf-8",
    )
    write_atlas()
    print(OUTPUT)


if __name__ == "__main__":
    main()
