#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
SDK_ROOT="$(cd -- "${PROJECT_DIR}/.." && pwd)"
BUILD_DIR="${1:-build/ai-camera-hub}"

cd "${SDK_ROOT}"

export PYTHONIOENCODING=utf-8
python3 tools/imde/imde.py \
    --extension ai-camera-hub/imde-extension.json \
    use-defconfig ai-camera-hub/config/G32S103_OpenGestureCam_defconfig
python3 tools/imde/imde.py \
    --extension ai-camera-hub/imde-extension.json \
    --no-preset -B "${BUILD_DIR}" \
    -D SDK_APP_DIR=ai-camera-hub configure
python3 tools/imde/imde.py \
    --extension ai-camera-hub/imde-extension.json \
    --no-preset -B "${BUILD_DIR}" \
    -D SDK_APP_DIR=ai-camera-hub build --no-configure
python3 tools/imde/imde.py fs build \
    --type yaffs2 \
    --source ai-camera-hub/data \
    --output "${BUILD_DIR}/artifacts/data.yaffs2" \
    --page-size 2048 \
    --force

ARTIFACT_DIR="ai-camera-hub/artifacts"
mkdir -p "${ARTIFACT_DIR}"
for name in \
    ai_camera_hub_boot.bin \
    data.yaffs2 \
    nand_partitions.bin \
    g32s10_v1.bin \
    g32s10_v1.elf \
    g32s10_v1.map
do
    if [ -f "${BUILD_DIR}/artifacts/${name}" ]; then
        cp -f "${BUILD_DIR}/artifacts/${name}" "${ARTIFACT_DIR}/${name}"
    fi
done
(
    cd "${ARTIFACT_DIR}"
    for name in \
        ai_camera_hub_boot.bin \
        data.yaffs2 \
        nand_partitions.bin \
        g32s10_v1.bin \
        g32s10_v1.elf \
        g32s10_v1.map
    do
        if [ -f "${name}" ]; then
            sha256sum "${name}"
        fi
    done > SHA256SUMS.txt
)
echo "published artifacts: ${ARTIFACT_DIR}"
