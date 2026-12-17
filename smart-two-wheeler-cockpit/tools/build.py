#!/usr/bin/env python3
"""Build the Smart Two-Wheeler Cockpit from an IMDE SDK root."""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess


def sdk_root_from(project: Path) -> Path:
    candidate = project.parent
    if (candidate / "tools" / "imde" / "imde.py").is_file():
        return candidate
    raise SystemExit(
        f"error: place {project.name} directly under the SDK root: {project}"
    )


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build G32S105 Smart Two-Wheeler Cockpit"
    )
    parser.add_argument(
        "--v0-build-dir", default=None, help="V0 build directory under SDK build/"
    )
    parser.add_argument(
        "--v1-build-dir", default=None, help="V1 build directory under SDK build/"
    )
    args, passthrough = parser.parse_known_args()
    project = Path(__file__).resolve().parents[1]
    sdk_root = sdk_root_from(project)
    command = [str(project / "build_dual.sh")]
    if args.v0_build_dir:
        command += ["--v0-build-dir", args.v0_build_dir]
    if args.v1_build_dir:
        command += ["--v1-build-dir", args.v1_build_dir]
    command += passthrough
    return subprocess.run(command, cwd=sdk_root).returncode


if __name__ == "__main__":
    raise SystemExit(main())
