#!/usr/bin/env python3
"""Build ai-camera-hub from the SDK root."""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys


RELEASE_FILES = (
    "ai_camera_hub_boot.bin",
    "data.yaffs2",
    "nand_partitions.bin",
    "g32s10_v1.bin",
    "g32s10_v1.elf",
    "g32s10_v1.map",
)
INTERMEDIATE_FILES = (
    "g32s10_v1_prelink.elf",
    "g32s10_v1_prelink.map",
    "spl_with_zero.bin",
)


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


def write_sha256sums(artifact_dir: Path) -> None:
    lines = []
    for name in RELEASE_FILES:
        path = artifact_dir / name
        lines.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {name}")
    (artifact_dir / "SHA256SUMS.txt").write_text(
        "\n".join(lines) + "\n", encoding="ascii"
    )


def publish_artifacts(sdk_root: Path, build_dir: str, target: Path) -> None:
    source = sdk_root / build_dir / "artifacts"
    missing = [
        name for name in RELEASE_FILES if not (source / name).is_file()
    ]
    if missing:
        raise SystemExit(
            "error: required build artifacts missing: " + ", ".join(missing)
        )
    target.mkdir(parents=True, exist_ok=True)
    for name in RELEASE_FILES:
        shutil.copy2(source / name, target / name)
    for name in INTERMEDIATE_FILES:
        stale = target / name
        if stale.is_file():
            stale.unlink()
    write_sha256sums(target)


def build_data_image(
    sdk_root: Path, project: Path, build_dir: str, env: dict[str, str]
) -> None:
    source = project / "data"
    output = sdk_root / build_dir / "artifacts" / "data.yaffs2"
    run(
        sdk_root,
        [
            "fs",
            "build",
            "--type",
            "yaffs2",
            "--source",
            str(source),
            "--output",
            str(output),
            "--page-size",
            "2048",
            "--force",
        ],
        env,
    )
    digest = hashlib.sha256(output.read_bytes()).hexdigest()
    print(f"data image sha256: {digest}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--build-dir", default="build/ai-camera-hub", help="CMake build directory"
    )
    parser.add_argument(
        "--configure", action="store_true", help="Select defconfig and configure"
    )
    parser.add_argument(
        "--publish-only",
        action="store_true",
        help="Publish existing build artifacts without rebuilding",
    )
    args = parser.parse_args()

    project = Path(__file__).resolve().parents[1]
    sdk_root = sdk_root_from(project)
    env = os.environ.copy()
    env["PYTHONIOENCODING"] = "utf-8"
    extension = str((project / "imde-extension.json").relative_to(sdk_root))
    build_dir = args.build_dir

    if args.configure and not args.publish_only:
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
    if not args.publish_only:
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
        build_data_image(sdk_root, project, build_dir, env)
    target = project / "artifacts"
    publish_artifacts(sdk_root, build_dir, target)
    print(f"published artifacts: {target}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
