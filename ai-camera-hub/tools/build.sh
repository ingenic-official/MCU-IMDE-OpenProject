#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
SDK_ROOT="$(cd -- "${PROJECT_DIR}/.." && pwd)"
BUILD_DIR="${1:-build/ai-camera-hub}"

export PYTHONIOENCODING=utf-8
python3 "${PROJECT_DIR}/tools/build.py" --configure --build-dir "${BUILD_DIR}"
