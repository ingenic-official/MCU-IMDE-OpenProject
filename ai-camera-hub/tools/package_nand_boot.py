#!/usr/bin/env python3
"""Package the Boot image with the USB label and NAND partition table."""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import tempfile


USB_PRODUCT_DEFAULT = b"Webcam gadget"
USB_PRODUCT_PROJECT = b"S10 AI CAM"


def parse_int(value: str) -> int:
    return int(value, 0)


def package_boot(
    spl_image: Path,
    partition_table: Path,
    output: Path,
    boot_size: int,
    parameter_offset: int,
) -> None:
    if not spl_image.is_file():
        raise ValueError(f"SPL image not found: {spl_image}")
    if not partition_table.is_file():
        raise ValueError(f"partition table not found: {partition_table}")
    if len(USB_PRODUCT_PROJECT) > len(USB_PRODUCT_DEFAULT):
        raise ValueError("USB product replacement is longer than the SDK label")

    package = bytearray()
    package.extend(spl_image.read_bytes())
    if len(package) > boot_size:
        raise ValueError("SPL image is larger than the boot partition")

    padding = boot_size - len(package)
    package.extend(b"\0" * padding)

    occurrences = package.count(USB_PRODUCT_DEFAULT)
    if occurrences > 1:
        raise ValueError(
            f"expected at most one USB product label, found {occurrences}"
        )
    if occurrences == 1:
        offset = package.index(USB_PRODUCT_DEFAULT)
        label = USB_PRODUCT_PROJECT.ljust(
            len(USB_PRODUCT_DEFAULT), b"\0"
        )
        package[offset : offset + len(label)] = label

    table = partition_table.read_bytes()
    if parameter_offset + len(table) > len(package):
        raise ValueError("Partition table does not fit in the boot image")
    package[parameter_offset : parameter_offset + len(table)] = table

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        dir=output.parent, prefix=output.name + ".tmp.", delete=False
    ) as handle:
        temporary = Path(handle.name)
        handle.write(package)
    os.replace(temporary, output)

    print(f"boot image: {output}")
    print(f"size: {output.stat().st_size} bytes")
    print(hashlib.sha256(output.read_bytes()).hexdigest() + "  " + str(output))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("spl_image")
    parser.add_argument("partition_table")
    parser.add_argument("output")
    parser.add_argument("--boot-size", default="0x800000")
    parser.add_argument("--parameter-offset", default="0x7000")
    args = parser.parse_args()
    try:
        package_boot(
            Path(args.spl_image),
            Path(args.partition_table),
            Path(args.output),
            parse_int(args.boot_size),
            parse_int(args.parameter_offset),
        )
    except (OSError, ValueError) as exc:
        raise SystemExit(f"error: {exc}") from exc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
