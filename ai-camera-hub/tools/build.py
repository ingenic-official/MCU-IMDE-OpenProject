#!/usr/bin/env python3
"""Build ai-camera-hub from the SDK root."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys


def sdk_root_from(project: Path) -> Path:
    candidate = project.parent
    if (candidate / "tools" / "imde" / "imde.py").is_file():
        return candidate
    raise SystemExit(
        f"error: place ai-camera-hub directly under the SDK root: {project}"
    )


def run(sdk_root: Path, args: list[str], env: dict[str, str]) -> None:
    command = [sys.executable, str(sdk_root / "tools" / "imde" / "imde.py")]
    command.extend(args)
    subprocess.run(command, cwd=sdk_root, env=env, check=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--build-dir", default="build/ai-camera-hub", help="CMake build directory"
    )
    parser.add_argument(
        "--configure", action="store_true", help="Select defconfig and configure"
    )
    args = parser.parse_args()

    project = Path(__file__).resolve().parents[1]
    sdk_root = sdk_root_from(project)
    env = os.environ.copy()
    env["PYTHONIOENCODING"] = "utf-8"
    extension = str((project / "imde-extension.json").relative_to(sdk_root))
    build_dir = args.build_dir

    if args.configure:
        run(
            sdk_root,
            [
                "--extension",
                extension,
                "use-defconfig",
                "ai-camera-hub/config/G32S103_OpenGestureCam_defconfig",
            ],
            env,
        )
        run(
            sdk_root,
            [
                "--extension",
                extension,
                "--no-preset",
                "-B",
                build_dir,
                "-D",
                "SDK_APP_DIR=ai-camera-hub",
                "configure",
            ],
            env,
        )
    run(
        sdk_root,
        [
            "--extension",
            extension,
            "--no-preset",
            "-B",
            build_dir,
            "-D",
            "SDK_APP_DIR=ai-camera-hub",
            "build",
            "--no-configure",
        ],
        env,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
