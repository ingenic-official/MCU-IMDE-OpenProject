#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 3 || $# -gt 5 ]]; then
    echo "usage: $0 <spl_with_zero.bin> <nand_partitions.bin> <output> [boot_size] [parameter_offset]" >&2
    exit 2
fi

spl_image=$1
partition_table=$2
output=$3
boot_size=${4:-0x800000}
parameter_offset=${5:-0x7000}
boot_size_bytes=$((boot_size))
parameter_offset_bytes=$((parameter_offset))
usb_product_default="Webcam gadget"
usb_product_project="S10 AI CAM"
usb_product_default_len=${#usb_product_default}
usb_product_project_len=${#usb_product_project}

test -f "$spl_image"
test -f "$partition_table"

spl_size=$(stat -c %s "$spl_image")
table_size=$(stat -c %s "$partition_table")
if ((spl_size > boot_size_bytes)); then
    echo "SPL image is larger than the boot partition" >&2
    exit 1
fi
if ((parameter_offset_bytes + table_size > boot_size_bytes)); then
    echo "Partition table does not fit in the boot image" >&2
    exit 1
fi

temporary="${output}.tmp.$$"
trap 'rm -f "$temporary"' EXIT

cp "$spl_image" "$temporary"
truncate -s "$boot_size_bytes" "$temporary"

if ((usb_product_project_len > usb_product_default_len)); then
    echo "USB product replacement is longer than the SDK label" >&2
    exit 1
fi
usb_product_padding=$((usb_product_default_len - usb_product_project_len))
product_occurrences=$(
    (LC_ALL=C grep -aFo "$usb_product_default" "$temporary" || true) | wc -l
)
if [[ "$product_occurrences" -gt 1 ]]; then
    echo "expected at most one USB product label, found $product_occurrences" >&2
    exit 1
fi
if [[ "$product_occurrences" -eq 1 ]]; then
    product_offset=$(
        LC_ALL=C grep -abo "$usb_product_default" "$temporary" |
        cut -d: -f1
    )
    {
        printf '%s' "$usb_product_project"
        head -c "$usb_product_padding" /dev/zero
    } | dd of="$temporary" bs=1 seek="$product_offset" \
        conv=notrunc status=none

    if LC_ALL=C grep -aFq "$usb_product_default" "$temporary"; then
        echo "SDK USB product label remains after replacement" >&2
        exit 1
    fi
    if ! LC_ALL=C grep -aFq "$usb_product_project" "$temporary"; then
        echo "packaged USB product label verification failed" >&2
        exit 1
    fi
fi

dd if="$partition_table" of="$temporary" bs=1 \
   seek="$parameter_offset_bytes" conv=notrunc status=none
if ! cmp -s \
    <(dd if="$temporary" bs=1 skip="$parameter_offset_bytes" \
          count="$table_size" status=none) \
    "$partition_table"; then
    echo "packaged NAND partition table verification failed" >&2
    exit 1
fi
chmod 0644 "$temporary"
mv "$temporary" "$output"
trap - EXIT

printf 'boot image: %s\n' "$output"
printf 'size: %s bytes\n' "$(stat -c %s "$output")"
sha256sum "$output"
