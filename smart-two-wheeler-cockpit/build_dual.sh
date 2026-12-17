#!/usr/bin/env bash
set -euo pipefail

project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
parent_dir="$(cd "$project_dir/.." && pwd)"
if [[ -f "$parent_dir/tools/imde/imde.py" ]]; then
    sdk_root="$parent_dir"
elif [[ -f "$parent_dir/../tools/imde/imde.py" ]]; then
    sdk_root="$(cd "$parent_dir/.." && pwd)"
else
    echo "Unable to locate IMDE SDK root from $project_dir" >&2
    exit 2
fi
project_name="$(basename "$project_dir")"
imde="$sdk_root/tools/imde/imde.py"
imde_project_args=()
imde_project_dir="$sdk_root"

v0_build="${sdk_root}/build/v219-v0"
v1_build="${sdk_root}/build/v219-final"
v0_defconfig="${project_name}/config/v0_defconfig"
v1_defconfig="${project_name}/config/lcd_defconfig"
skip_v0=0
lock_held=0
check_only=0
v1_cmake_defs=()

usage() {
    cat <<'EOF'
Usage: build_dual.sh [OPTIONS]

Options:
  --v0-build-dir DIR       V0 build directory under <SDK>/build
                           (default: <SDK>/build/v219-v0)
  --v1-build-dir DIR       V1 build directory under <SDK>/build
                           (default: <SDK>/build/v219-final)
  --v0-defconfig PATH      V0 defconfig relative to the SDK root
  --v1-defconfig PATH      V1 defconfig relative to the SDK root
  --v1-cmake-def KEY=VAL   Add one V1 CMake cache definition; repeatable
  --skip-v0                Reuse the existing V0 binary, then build V1
  --lock-held              Internal option for a caller holding the SDK lock
  --check-only             Validate arguments and paths without building
  -h, --help               Show this help

The regular build takes an exclusive lock at
<SDK>/build/.g32s105-build.lock. Build directories outside <SDK>/build are
rejected. This script changes the SDK-root .config during its two stages.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --v0-build-dir|--v1-build-dir|--v0-defconfig|--v1-defconfig)
            if [[ $# -lt 2 || -z "$2" ]]; then
                echo "$1 requires a value" >&2
                exit 2
            fi
            case "$1" in
                --v0-build-dir) v0_build="$2" ;;
                --v1-build-dir) v1_build="$2" ;;
                --v0-defconfig) v0_defconfig="$2" ;;
                --v1-defconfig) v1_defconfig="$2" ;;
            esac
            shift 2
            ;;
        --v1-cmake-def)
            if [[ $# -lt 2 || "$2" != *=* ]]; then
                echo "--v1-cmake-def requires KEY=VALUE" >&2
                exit 2
            fi
            v1_cmake_defs+=("$2")
            shift 2
            ;;
        --skip-v0)
            skip_v0=1
            shift
            ;;
        --lock-held)
            lock_held=1
            shift
            ;;
        --check-only)
            check_only=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

resolve_under_build() {
    local raw="$1"
    local resolved
    if [[ "$raw" = /* ]]; then
        resolved="$(realpath -m "$raw")"
    else
        resolved="$(realpath -m "$sdk_root/$raw")"
    fi
    case "$resolved/" in
        "$sdk_root/build/"*) printf '%s\n' "$resolved" ;;
        *)
            echo "Build directory must stay under $sdk_root/build: $raw" >&2
            return 1
            ;;
    esac
}

# Kconfig has no per-file override hook for choices/selects. Keep the small
# project delta under sdk_overrides/kconfig and swap only those files while
# IMDE parses/regenerates .config; restore the SDK tree before returning or on
# any error so the SDK stays clean.
sdk_kconfig_files=(
    "code/devices/wireless/Kconfig"
    "code/devices/wireless/skw6621/Kconfig"
    "code/middleware/filesystem/elmfat/Kconfig"
)
restore_kconfig_files() {
    local rel src bak
    for rel in "${sdk_kconfig_files[@]}"; do
        src="$sdk_root/$rel"
        bak="$sdk_root/$rel.g32s105-orig"
        if [[ -f "$bak" ]]; then
            mv -f "$bak" "$src"
        fi
    done
}
install_kconfig_overrides() {
    local rel src dst bak
    for rel in "${sdk_kconfig_files[@]}"; do
        src="$project_dir/sdk_overrides/kconfig/$rel"
        dst="$sdk_root/$rel"
        bak="$dst.g32s105-orig"
        test -f "$src" || { echo "Missing project Kconfig override: $src" >&2; return 1; }
        # Backup the clean SDK input only once; repeated stages reuse it.
        if [[ ! -f "$bak" ]]; then
            cp "$dst" "$bak"
        fi
        cp "$src" "$dst"
    done
}
# Preserve a pre-existing crash recovery backup instead of overwriting it.
for _rel in "${sdk_kconfig_files[@]}"; do
    if [[ -f "$sdk_root/$_rel.g32s105-orig" ]]; then
        echo "Stale Kconfig recovery backup: $sdk_root/$_rel.g32s105-orig" >&2
        echo "Restore or remove it before running the build." >&2
        exit 1
    fi
done
unset _rel
trap restore_kconfig_files EXIT INT TERM

v0_build="$(resolve_under_build "$v0_build")"
v1_build="$(resolve_under_build "$v1_build")"
v0_bin="$v0_build/artifacts/g32s10_v0.bin"
mkdir -p "$sdk_root/build"

v0_bin_rel="${v0_bin#"$sdk_root"/}"

if [[ "$check_only" -eq 1 ]]; then
    printf 'v0_build=%s\n' "$v0_build"
    printf 'v1_build=%s\n' "$v1_build"
    printf 'v0_defconfig=%s\n' "$v0_defconfig"
    printf 'v1_defconfig=%s\n' "$v1_defconfig"
    printf 'skip_v0=%s\n' "$skip_v0"
    printf 'v1_cmake_defs=%s\n' "${v1_cmake_defs[*]:-}"
    exit 0
fi

if [[ "$lock_held" -eq 0 ]]; then
    exec 9>"$sdk_root/build/.g32s105-build.lock"
    if ! flock -n 9; then
        echo "Another G32S105 build holds $sdk_root/build/.g32s105-build.lock" >&2
        exit 75
    fi
fi

cd "$sdk_root"
install_kconfig_overrides

if [[ "$skip_v0" -eq 0 ]]; then
    echo "[1/2] V0 telemetry producer -> $v0_bin"
    python3 "$imde" "${imde_project_args[@]}" use-defconfig "$v0_defconfig"
    python3 "$imde" "${imde_project_args[@]}" -B "$v0_build" \
        -D SDK_APP_DIR="$project_name" configure --fresh
    python3 "$imde" "${imde_project_args[@]}" -B "$v0_build" build
    test -s "$v0_bin"
else
    echo "[1/2] Reusing V0 telemetry producer -> $v0_bin"
    test -s "$v0_bin"
fi

echo "[2/2] V1 dashboard with embedded V0 -> $v1_build/artifacts"
python3 "$imde" "${imde_project_args[@]}" use-defconfig "$v1_defconfig"
python3 - "$imde_project_dir/.config" "$v0_bin_rel" <<'PY'
from pathlib import Path
import sys

config_path = Path(sys.argv[1])
v0_bin_rel = sys.argv[2]
key = "CONFIG_G32S10_V1_BOOT_V0_BIN_FILE"
lines = config_path.read_text(encoding="utf-8").splitlines()
replacement = f'{key}="{v0_bin_rel}"'
found = False
for index, line in enumerate(lines):
    if line.startswith(f"{key}=") or line.startswith(f"# {key} is not set"):
        lines[index] = replacement
        found = True
        break
if not found:
    lines.append(replacement)
config_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
PY
cmake_def_args=()
for cmake_def in "${v1_cmake_defs[@]}"; do
    cmake_def_args+=("-D" "$cmake_def")
done
python3 "$imde" "${imde_project_args[@]}" -B "$v1_build" \
    -D SDK_APP_DIR="$project_name" "${cmake_def_args[@]}" \
    configure --fresh
python3 "$imde" "${imde_project_args[@]}" -B "$v1_build" build
restore_kconfig_files

echo "V0:       $v0_bin"
echo "Firmware: $v1_build/artifacts/spl_with_zero.bin"
