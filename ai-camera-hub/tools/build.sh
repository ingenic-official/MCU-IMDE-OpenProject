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
