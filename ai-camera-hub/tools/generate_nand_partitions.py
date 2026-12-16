#!/usr/bin/env python3
"""Generate the legacy SPINAND Burner partition table used by G32S10."""

from __future__ import annotations

import argparse
import configparser
import os
from pathlib import Path
import struct
import tempfile
from typing import NamedTuple


APP_DIR = Path(__file__).resolve().parent.parent
DEFAULT_CONFIG = APP_DIR / "config" / "nand_partitions.cfg"
NAND_MAGIC = 0x646E616E
PARTITION_MAX = 10
PARTITION_NAME_BYTES = 32
UINT32_LIMIT = 1 << 32


class Partition(NamedTuple):
    name: str
    offset: int
    size: int
    mask_flags: int
    manager_mode: int


def parse_integer(value: str, field: str) -> int:
    try:
        return int(value.strip(), 0)
    except ValueError as exc:
        raise ValueError(f"{field} is not an integer: {value!r}") from exc


def load_partitions(path: Path) -> list[Partition]:
    parser = configparser.ConfigParser(interpolation=None)
    parser.optionxform = str
    try:
        with path.open("r", encoding="utf-8") as config_file:
            parser.read_file(config_file)
    except OSError as exc:
        raise ValueError(f"cannot read partition config {path}: {exc}") from exc
    except configparser.Error as exc:
        raise ValueError(f"cannot parse partition config {path}: {exc}") from exc

    section = "storage.nand"
    if not parser.has_section(section):
        raise ValueError(f"{path} has no [{section}] section")

    partitions: list[Partition] = []
    seen_names: set[str] = set()
    while parser.has_option(section, f"Partition{len(partitions)}"):
        index = len(partitions)
        raw = parser.get(section, f"Partition{index}").strip()
        if len(raw) >= 2 and raw[0] == raw[-1] and raw[0] in "\"'":
            raw = raw[1:-1]
        fields = [field.strip() for field in raw.split(",")]
        if len(fields) != 5:
            raise ValueError(
                f"[{section}] Partition{index} must contain exactly "
                "name,offset,size,mask_flags,manager_mode"
            )

        name, offset_text, size_text, mask_text, manager_text = fields
        try:
            encoded_name = name.encode("ascii")
        except UnicodeEncodeError as exc:
            raise ValueError(f"Partition{index} name is not ASCII: {name!r}") from exc
        if not 1 <= len(encoded_name) < PARTITION_NAME_BYTES:
            raise ValueError(
                f"Partition{index} name must be 1..{PARTITION_NAME_BYTES - 1} "
                "ASCII bytes"
            )
        if any(byte < 0x20 or byte > 0x7E for byte in encoded_name):
            raise ValueError(f"Partition{index} name has non-printable bytes")
        if name in seen_names:
            raise ValueError(f"duplicate partition name: {name}")
        seen_names.add(name)

        partition = Partition(
            name=name,
            offset=parse_integer(offset_text, f"Partition{index}.offset"),
            size=parse_integer(size_text, f"Partition{index}.size"),
            mask_flags=parse_integer(mask_text, f"Partition{index}.mask_flags"),
            manager_mode=parse_integer(
                manager_text, f"Partition{index}.manager_mode"
            ),
        )
        for field_name in ("offset", "size", "mask_flags", "manager_mode"):
            value = getattr(partition, field_name)
            if not 0 <= value < UINT32_LIMIT:
                raise ValueError(
                    f"Partition{index}.{field_name} is outside uint32 range"
                )
        if partition.size == 0:
            raise ValueError(f"Partition{index}.size must not be zero")
        if partition.offset + partition.size > UINT32_LIMIT:
            raise ValueError(f"Partition{index} exceeds the 4 GiB device range")
        partitions.append(partition)

    if not partitions:
        raise ValueError(f"[{section}] contains no PartitionN rows")
    if len(partitions) > PARTITION_MAX:
        raise ValueError(f"NAND supports at most {PARTITION_MAX} partitions")

    for option in parser.options(section):
        if not option.startswith("Partition"):
            continue
        suffix = option[len("Partition") :]
        if not suffix.isdigit():
            raise ValueError(f"invalid partition key: {option}")
        if int(suffix) >= len(partitions):
            raise ValueError(
                f"[{section}] partition indexes must be contiguous from Partition0"
            )

    ordered = sorted(partitions, key=lambda item: item.offset)
    for previous, current in zip(ordered, ordered[1:]):
        if previous.offset + previous.size > current.offset:
            raise ValueError(
                f"partitions overlap: {previous.name} and {current.name}"
            )
    return partitions


def encode_table(partitions: list[Partition]) -> bytes:
    encoded = bytearray(struct.pack("<Ii", NAND_MAGIC, len(partitions)))
    for partition in partitions:
        name = partition.name.encode("ascii").ljust(PARTITION_NAME_BYTES, b"\x00")
        encoded.extend(
            struct.pack(
                "<32sIIII",
                name,
                partition.size,
                partition.offset,
                partition.mask_flags,
                partition.manager_mode,
            )
        )
    return bytes(encoded)


def write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb", prefix=f".{path.name}.", dir=path.parent, delete=False
        ) as temporary:
            temporary_name = temporary.name
            temporary.write(data)
            temporary.flush()
            os.fsync(temporary.fileno())
        os.chmod(temporary_name, 0o644)
        os.replace(temporary_name, path)
        temporary_name = None
    finally:
        if temporary_name is not None:
            Path(temporary_name).unlink(missing_ok=True)


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=Path,
        default=DEFAULT_CONFIG,
        help=f"partition config (default: {DEFAULT_CONFIG})",
    )
    parser.add_argument("--output", type=Path, required=True)
    return parser


def main() -> int:
    args = make_parser().parse_args()
    try:
        partitions = load_partitions(args.config)
        encoded = encode_table(partitions)
        write_atomic(args.output, encoded)
    except ValueError as exc:
        raise SystemExit(f"error: {exc}") from exc

    print(f"partition table: {args.output}")
    print(f"size: {len(encoded)} bytes")
    for partition in partitions:
        print(
            f"{partition.name}: offset=0x{partition.offset:x} "
            f"size=0x{partition.size:x}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
