#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
SDK_ROOT="$(cd -- "${PROJECT_DIR}/.." && pwd)"
PROJECT_NAME="smart-two-wheeler-cockpit"

if [[ ! -f "${SDK_ROOT}/tools/imde/imde.py" ]]; then
    echo "${PROJECT_NAME} must be placed directly under the SDK root: ${PROJECT_DIR}" >&2
    exit 2
fi

exec "${PROJECT_DIR}/build_dual.sh" "$@"
