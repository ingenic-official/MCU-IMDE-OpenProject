# Smart Two-Wheeler Cockpit

[简体中文](README.md) | [IMDE SDK Integration Guide](IMDE_INTEGRATION_GUIDE.en.md)

Smart Two-Wheeler Cockpit is a G32S105 EVB digital instrument for two-wheeled
vehicles. It runs LVGL 9 on a 1024×600 MIPI DSI panel, with ARGB8888 DIRECT
double buffering, I2D synchronization, and DPU scanout. The project includes a
V0 telemetry producer, a real-data interface, Bluetooth A2DP/AVRCP media
control, MPU6050 turn detection, audio effects, and optional microSD resources.

## v0.9.0 source release

This release contains the source, SPL, configuration, documentation, and
project entry points. Build the complete firmware with the matching
MCU-IMDE-SDK release; upload flashable images through the project's GitHub
Release process.

Target hardware:

| Item | Configuration |
|---|---|
| SoC / board | G32S10 / G32S105 EVB V1.1 |
| Display | FW070TFT-V40M12, 1024×600 MIPI DSI, 50 Hz |
| PSRAM | W958D6N, 32 MiB, 16-bit |
| Boot storage | F35SQA001G SFC NAND |
| Optional storage | FAT32 microSD |
| SDK | IMDE SDK G32S10, LVGL 9.5 |

## Features

- Central speed/power instruments, digital readouts, and needle animation.
- Connected speed, power, battery, voltage, range, odometer, peak power, tyre
  pressure, and tyre temperature simulation.
- Explicit V0/V1 split with a real-data interface for future sensors.
- Bluetooth A2DP Sink, AVRCP playback controls, and track-title display.
- MPU6050 software-I2C turn detection, turn-signal audio, and status effects.
- Optional SD-card background, needle, font, and audio resources.
- Product-owned SDK and component overrides isolated from upstream checkout.

## Layout

```text
smart-two-wheeler-cockpit/
├── artifacts/                # build outputs (generated, not cached)
├── config/                   # V0/V1 defconfig files
├── cmake/                    # IMDE SDK integration entry
├── docs/                     # public project documentation
├── platform/                 # DPU, panel, touch, and I2D adapters
├── project/Dashboard/        # LVGL dashboard and resources
├── sdk_overrides/            # product-owned SDK/component overrides
├── spl/                      # W958D6N SFC NAND boot image
├── tools/                    # build and release tools
├── CMakeLists.txt
├── Kconfig
├── imde-extension.json
└── build_dual.sh
```

## Build

Place this directory directly under the SDK root:
`<SDK>/smart-two-wheeler-cockpit/`. From the SDK root, run:

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
./smart-two-wheeler-cockpit/tools/build.sh
```

On Windows:

```powershell
$env:PYTHONIOENCODING = "utf-8"
python smart-two-wheeler-cockpit/tools/build.py
```

The script builds V0 first, then V1 with the embedded V0 image. Default
outputs are `build/v219-v0/artifacts/g32s10_v0.bin`,
`build/v219-final/artifacts/g32s10_v1.bin`, and
`build/v219-final/artifacts/spl_with_zero.bin`. See
[IMDE_INTEGRATION_GUIDE.en.md](IMDE_INTEGRATION_GUIDE.en.md) for details.

## Resources and licenses

Unless otherwise stated, the project's original source code, configuration,
and documentation are licensed under Apache-2.0. SDKs, vendor protocol stacks,
fonts, vehicle icons, visual references, and audio resources retain their own
licenses. Read [NOTICE](NOTICE), [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md),
and the attribution files beside the resources. Confirm the authorization of
user-supplied assets before a public distribution.
