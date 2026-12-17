"""Regenerate the immutable 1024x600 runtime background as LVGL pixels."""

import argparse
from pathlib import Path

from PIL import Image

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument(
    "--source",
    type=Path,
    default=root / "assets/dashboard-static-runtime-1024x600.png",
)
args = parser.parse_args()

image = Image.open(args.source).convert("RGB")
if image.size != (1024, 600):
    raise SystemExit(f"background must be 1024x600, got {image.size}")

with (root / 'src/dashboard_bg_1024x600_argb8888.c').open('w', encoding='utf-8') as stream:
    stream.write('#include "lvgl.h"\n\n')
    stream.write('static const uint8_t pixels[] = {\n')
    for index, (r, g, b) in enumerate(image.getdata()):
        stream.write(f'0x{b:02x},0x{g:02x},0x{r:02x},0xff,')
        if index % 4 == 3:
            stream.write('\n')
    stream.write('\n};\n\n')
    stream.write('const lv_image_dsc_t dashboard_bg_1024x600 = {\n')
    stream.write('  .header = {\n')
    stream.write('    .magic = LV_IMAGE_HEADER_MAGIC,\n')
    stream.write('    .cf = LV_COLOR_FORMAT_ARGB8888,\n')
    stream.write('    .flags = 0,\n')
    stream.write('    .w = 1024,\n')
    stream.write('    .h = 600,\n')
    stream.write('    .stride = 4096,\n')
    stream.write('    .reserved_2 = 0,\n')
    stream.write('  },\n')
    stream.write('  .data_size = sizeof(pixels),\n')
    stream.write('  .data = pixels,\n')
    stream.write('};\n')
