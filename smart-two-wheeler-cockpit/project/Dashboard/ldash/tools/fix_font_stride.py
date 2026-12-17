#!/usr/bin/env python3
"""LVGL 9 requires the font descriptor stride field; set it explicitly."""
from pathlib import Path

root = Path(__file__).resolve().parent.parent
for name in ("hack_17.c", "hack_34.c", "hack_72.c"):
    path = root / "src" / name
    text = path.read_text(encoding="utf-8")
    if ".stride =" not in text:
        text = text.replace("    .bitmap_format = 0,\n",
                            "    .bitmap_format = 0,\n    .stride = 0,\n")
        path.write_text(text, encoding="utf-8")
