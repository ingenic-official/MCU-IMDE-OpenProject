#!/usr/bin/env bash
set -euo pipefail

# Run from the package root. The exact Hack files are included under fonts/.
# Keep plain, unprefiltered bitmaps: this project's LVGL configuration has
# LV_USE_FONT_COMPRESSED disabled, and compressed output would render blank.
lv_font_conv --font fonts/Hack-BoldItalic.ttf:--symbols=0123456789 \
  --size 34 --bpp 4 --format lvgl --lv-include lvgl.h \
  --no-compress --no-prefilter --lv-font-name hack_34 -o src/hack_34.c

lv_font_conv --font fonts/Hack-BoldItalic.ttf:--symbols=0123456789%.:,-+ \
  --size 72 --bpp 4 --format lvgl --lv-include lvgl.h \
  --no-compress --no-prefilter --lv-font-name hack_72 -o src/hack_72.c

# Ensure LVGL 9 font descriptors explicitly set the stride field.
python3 "$(dirname "$0")/fix_font_stride.py"
