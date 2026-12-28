# AI Camera Hub

[简体中文](README.md) | **English**

A dual-camera USB AI camera on the G32S103 EVB. The firmware runs person/gesture recognition and offline TTS while streaming MJPEG frames with detection overlays to a host computer over UVC.

## Features

- Simultaneous capture from the SC035 MIPI and GC0308 DVP cameras.
- An 1120x640 NV12 compositing canvas; the UVC descriptor advertises MJPEG at 30 fps; an `fps:xx` counter is overlaid in the upper-right corner.
- Person detection and gesture classification; the OK gesture plays the OK voice prompt, and the STOP gesture plays the STOP voice prompt.
- USB UVC device name `S10 AI CAM`, with video format MJPEG 1120x640.
- The serial Shell provides `cam`, `gesture`, and `voice` diagnostic commands.

## Directory layout

```text
ai-camera-hub/
├── artifacts/           # Ready-to-flash Boot firmware and data partition image
├── src/                 # Application, camera, gesture, TTS, and UVC implementation
├── include/             # Public interfaces
├── config/              # defconfig and NAND partition table
├── data/                # Source directory for data.yaffs2 (/tts/*.bin)
├── cmake/               # SDK integration notes
├── tools/               # Boot image and partition packaging tools
├── CMakeLists.txt
├── Kconfig
└── imde-extension.json
```

## Requirements

- G32S10 SDK with IMVF, TNPU, multi-object detection, TTS, GC0308, and SC035 drivers.
- G32S103 EVB V1.0.
- The RISC-V toolchain is provided by the SDK's IMDE development environment.
- Python 3.10+, CMake, and Ninja; the SDK's bundled IMDE tools can also be used.

Place this directory at the SDK root and keep the directory name `ai-camera-hub`:

```text
<SDK>/ai-camera-hub/
<SDK>/code/
<SDK>/components/
```

## SDK and development environment

This repository contains the AI Camera Hub application code, configuration, TTS runtime resources, and prebuilt firmware. It must be built with Ingenic's official [`MCU-IMDE-SDK`](https://github.com/ingenic-official/MCU-IMDE-SDK). The SDK already includes the IMDE development environment, so no separate installation is required.

## Hardware and board

This project uses the SDK's G32S103 EVB V1.0 board implementation and `code/bsp/g32s10/g32s103_evb/include/board_pins.h`. This repository does not copy or override the SDK files `board_audio.c`, `board_pinmux.c`, or `board_sfc.c`.

- CIM0 / CON2: SC035 MIPI, 640x480 NV12, horizontally mirrored.
- CIM1 / CON1: GC0308 DVP, 640x480 NV12, rotated counterclockwise and placed on the right side of the canvas.
- Output is 1120x640 MJPEG. Camera power uses `BOARD_CAM_PWR_EN`, and SC035 power-down uses `BOARD_CIM0_PWDN`.
- TTS uses the SDK's PWMA and ICODEC board resources. The optional CON3 fill light uses IRLED PB23 and WLED PB26, active high.
- UVC uses VID/PID `0x1d6b:0x0102`. The Boot image replaces `Webcam gadget` with `S10 AI CAM`.

## Build

Run from the SDK root.

Linux / macOS:

```sh
./ai-camera-hub/tools/build.sh
```

Windows:

```powershell
$env:PYTHONIOENCODING = "utf-8"
python ai-camera-hub/tools/build.py --configure
```

The build scripts use `config/G32S103_OpenGestureCam_defconfig` to select the G32S103 EVB, both cameras, IMVF, JPEG encoding, OSD, multi-object detection, offline TTS, UVC, and YAFFS. The SDK board component `imde_bsp_g32s10_g32s103_evb_v1` is also required.

When invoking IMDE manually, `--extension` must point to this repository's `imde-extension.json`. If the working copy is located in a different directory, rerun configuration so that `.imde/kconfig/extensions.Kconfig` points to the current copy.

The build scripts place raw CMake output in `build/ai-camera-hub/artifacts/` and, after a successful build, automatically sync the release artifacts to `ai-camera-hub/artifacts/` and generate `SHA256SUMS.txt`:

```text
ai-camera-hub/artifacts/ai_camera_hub_boot.bin
ai-camera-hub/artifacts/data.yaffs2
ai-camera-hub/artifacts/nand_partitions.bin
ai-camera-hub/artifacts/g32s10_v1.elf
ai-camera-hub/artifacts/g32s10_v1.map
ai-camera-hub/artifacts/SHA256SUMS.txt
```

`g32s10_v1_prelink.elf`, `g32s10_v1_prelink.map`, and `spl_with_zero.bin` are intermediate build artifacts. They are kept only in `build/ai-camera-hub/artifacts/` and are not published. `build.py` and `build.sh` share the same release manifest; the build fails if any required artifact is missing.

Both `build.py` and `build.sh` also generate the Boot and data partition images:

| Partition | Image | Flash address | Partition size |
| --- | --- | --- | --- |
| `uboot` | `ai_camera_hub_boot.bin` | `0x000000` | 8 MiB |
| `data` | `data.yaffs2` | `0x00800000` | 32 MiB |

`data.yaffs2` is a YAFFS2 image with 2048-byte pages and in-band tags, matching the `FS35SQA001G` SPI NAND on the EVB. Both partitions must be flashed; updating only Boot will not populate the TTS resources in `/data`.

Artifacts in `ai-camera-hub/artifacts/` are tracked in the repository and can be uploaded together with the source. When distributing firmware, publish `ai_camera_hub_boot.bin`, `data.yaffs2`, and `SHA256SUMS.txt` together as the Release assets.

The current prebuilt artifacts have the following SHA-256 checksums:

```text
55663af62c9d28fddc976e31fc06951477a8071a69f3abe6ec2b1ae000ca412d  ai_camera_hub_boot.bin
c049763351d30d18e9d6644a9bba145b7a6f0e6b003d788870a67a367965b8e3  data.yaffs2
```

## `/data` resources

The following TTS files must be placed in `/data` on the device:

```text
/data/tts/tts_model.bin
/data/tts/tts_resource.bin
```

Candidate source files in the SDK are located at:

```text
components/algorithm/g32s10/TNPU/tts/model_zoo/multi_voice/tts_model.bin
components/algorithm/g32s10/TNPU/tts/model_zoo/multi_voice/tts_resource.bin
```

The firmware reads these files at runtime and does not embed them in the Boot image. CMake compiles the combined detection model from the SDK file `components/algorithm/g32s10/TNPU/multi_obj_det/model/s10_multi_person_ges_reid.mgk` into the firmware; it does not need to be copied to `/data`.

The repository's `data/tts/` directory contains runtime resources copied from the SDK's `model_zoo/multi_voice`. `tools/build.py` and `tools/build.sh` repackage them into `ai-camera-hub/artifacts/data.yaffs2`. To rebuild only the resources:

```powershell
python tools/imde/imde.py fs build --type yaffs2 `
  --source ai-camera-hub/data `
  --output ai-camera-hub/artifacts/data.yaffs2 `
  --page-size 2048 --force
```

After generating the image, verify its structure:

```powershell
python tools/imde/imde.py fs inspect `
  ai-camera-hub/artifacts/data.yaffs2 --type yaffs2 `
  --page-size 2048 --json
```

`/data/ai/ok_w640_h480_5.nv12` is only for offline `gesture image` diagnostics and is not needed for normal UVC operation or real-time recognition. The project owner has approved committing `data/tts/*.bin` and the prebuilt firmware to the repository; external releases should still record the version, SHA-256, and corresponding SDK version in the GitHub Release.

## Serial commands

```text
cam start
cam stop
cam status
cam preview-on
cam preview-off
gesture test
gesture test ok
gesture test stop
gesture image [path] [--confirm]
gesture config
gesture set <confirmations> <accumulate_ms> <cooldown_ms>
gesture status
voice <text...>
```

`gesture config` displays the current trigger parameters. `gesture set` adjusts the confirmation count (1..5), accumulation window (100..3000 ms), and cooldown (0..10000 ms) without recompiling. The defaults are 1 confirmation, a 100 ms accumulation window, and 0 ms cooldown (fastest response mode).

`frames` in `cam status` must keep increasing to confirm that the host has actually started receiving video. In `PREVIEW` mode, `frames` only counts JPEG-encoded frames and does not mean the host is receiving video. The `fps` value in the status output is the output-loop frame rate over the latest 3-second window (updated before JPEG encoding), not the value declared in the descriptor.

## Verification criteria

- The build completes without errors and produces an 8 MiB `ai_camera_hub_boot.bin`.
- `ai-camera-hub/artifacts/SHA256SUMS.txt` matches the files in the same directory.
- `S10 AI CAM` appears in the computer's camera list.
- The image is a side-by-side dual-camera composite with person/gesture boxes.
- `cam status` reports the stream state, an `fps` value, and continuously increasing frame counts.
- The OK and STOP gestures each trigger their corresponding voice prompt.

## License

Unless otherwise stated, the original source code, configuration, and documentation in this repository are released under the Apache-2.0 License. Third-party components remain subject to their own licenses. The TTS model and speech resources in `data/tts/` and the detection model compiled into the firmware are not covered by Apache-2.0. See [NOTICE](NOTICE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for details.
