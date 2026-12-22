# Smart Two-Wheeler Cockpit



## v1.0.0 release

This is the **Smart Two-Wheeler Cockpit v1.0.0 stable release**, containing source, configuration, documentation, and flash-ready firmware for **G32S105 EVB V1.1**. See the [v1.0.0 Release](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases/tag/smart-two-wheeler-cockpit-v1.0.0) for full notes, hardware requirements, flashing steps, and SHA-256 values, and [CHANGELOG.md](CHANGELOG.md) for the change history.

Target hardware: G32S105 EVB V1.1 (G32S10), W958D6N 32 MiB PSRAM, FW070TFT-V40M12 1024×600 MIPI DSI, F35SQA001G SFC NAND (`uboot` / `/fs` / `/data` three-partition layout), SC035 camera (Palm OK proxy), and MPU6050 (PA00/PA01).

### Firmware package

| File | Role | Flash location |
| --- | --- | --- |
| `uboot-3part.bin` | SPL + three-partition table + V1 payload | `uboot`, `0x0` (recommended) |
| `fs.yaffs2` | Read-only `/fs` resource image | `fs`, `0x800000`, length `0x2800000` |
| `data.yaffs2` | Writable `/data` configuration image | `data`, `0x3000000`, length `0x5000000` |
| `s10-palm-v219-efuse792-full.bin` | 128 MiB whole-device image (unused bytes `0xFF`) | Whole-device tooling |
| `spl_with_zero.bin` | SPL + V1 contiguous image | Legacy full-package compatibility |
| `g32s10_v0.bin` | V0 telemetry firmware (embedded in V1) | Reference/debug only |
| `g32s10_v1.bin` | V1 application payload | Analysis only; do not flash directly |
| `g32s10_v1.elf` / `.map`, `g32s10_v1_prelink.elf` / `.map` | Debug / link analysis files | Debugging |

The complete offline package is `smart-two-wheeler-cockpit-v1.0.0.zip`, containing all artifacts, `RELEASE_NOTES.md`, `RELEASE_MANIFEST.json`, `SHA256SUMS`, `LICENSE`, `NOTICE`, and `THIRD_PARTY_NOTICES.md`.

### Quick flashing

1. Open **Ingenic MCU Workbench**, connect **G32S105 EVB V1.1**, and select SFC NAND flashing.
2. Recommended three-partition flashing: `uboot-3part.bin` → `uboot` (`0x0`); `fs.yaffs2` → `fs` (`0x800000`); `data.yaffs2` → `data` (`0x3000000`).
3. Alternatively, flash the full 128 MiB NAND with `s10-palm-v219-efuse792-full.bin`.
4. Connect UART0 at 115200 8N1. A cold boot should show `Power: service ready state=OFF`, `Assets: ... loaded from /fs into RAM; fonts loaded`, `V0 boot ok`, and `source=V0`; after an OK gesture to the SC035 camera expect `Power: ACTIVE display=1 audio=1 bt=1 turns=1 ret=0`.

> Caution: `g32s10_v1.bin` is an intermediate payload without the partition table; do not select it as a NAND image. Keep the partition offsets above exact; unused bytes in the full image are filled with `0xFF`.

### v1.0.0 highlights

- Source layout refactored to `src/`, `include/`, and `sdk_overrides/`; builds use the SDK `imde` CLI directly. `data/` resources are packed into `/fs` and preloaded into RAM at startup.
- Palm OK-proxy power control (SC035 + multiobjectDet v1.0.2, 8 FPS, 3-frame assertion/release): boot OFF, OK gesture toggles ACTIVE/OFF.
- MPU6050 automatic turns restored (PA00/PA01 software I2C, 0x68, gyro Z, 50 Hz).
- Three-partition NAND and YAFFS2 read-only/ECC/bounded-write-retry hardening; asynchronous power service, AVRCP and IMAF audio stability fixes; microSD and GT9xx touch paths removed.
- 792 MHz eFuse SPL, `-O2`, no LTO; diagnostic-only overrides and dead code removed.

### Licenses and notices

Unless otherwise stated, original project source, configuration, and documentation are Apache-2.0 licensed; SDK/vendor components, vehicle icons, the Hack font, and dashboard artwork/audio retain their respective licenses and attribution. Read [LICENSE](LICENSE), [NOTICE](NOTICE), [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), and the attribution files under `assets/` before redistribution or commercial use.

English | [简体中文](README.md)

## Project overview

This is the product workspace for the G32S105 IMSPEED instrument. The target
hardware is the G32S105 EVB V1.1 with a FW070TFT-V40M12 1024×600 MIPI DSI
panel, W958D6N 32 MiB PSRAM, and F35SQA001G SFC NAND. The application uses the
SDK's LVGL 9.5 support.

The instrument is a single-page dashboard. The display adapter reuses the
DPU's two ARGB8888 frames; GT9xx touch has been removed from this hardware
variant. Christmas mode is controlled by `xmas <on|off|toggle|status>`. The V0 core owns
the vehicle-data simulation and V1 owns LVGL composition, dashboard widgets,
Bluetooth media presentation, and user interaction. At 50 Hz the panel uses
ARGB8888 DIRECT double buffering with I2D synchronization; the current frozen
baseline is documented in [CURRENT_STATUS.md](CURRENT_STATUS.md).

## Documentation

- [CURRENT_STATUS.md](CURRENT_STATUS.md): implemented behavior, current image,
  hardware configuration, performance evidence, and known limitations.
- [FEATURE_PLAN.md](FEATURE_PLAN.md): requirements, acceptance criteria,
  priorities, dependencies, and explicit exclusions.
- [TECHNICAL_PLAN.md](TECHNICAL_PLAN.md): architecture, platform constraints,
  performance experiments, and implementation decisions.
- [IMDE_INTEGRATION_GUIDE.en.md](IMDE_INTEGRATION_GUIDE.en.md): how to place and
  build this project inside the IMDE SDK and how overrides are isolated.
- [AI_DEVELOPMENT_GUIDE.en.md](AI_DEVELOPMENT_GUIDE.en.md): workflow and
  validation rules for AI agents and developers.

The three status/requirement/technical documents are the maintained sources of
truth. Update the matching document when code, behavior, requirements, or
measured evidence changes.

## Build

From the SDK root:

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  use-defconfig smart-two-wheeler-cockpit/config/v0_defconfig
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  --no-preset -D SDK_APP_DIR=smart-two-wheeler-cockpit configure --fresh
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  --no-preset build
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  -D G32S10_V1_BOOT_V0_BIN_FILE=build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin \
  use-defconfig smart-two-wheeler-cockpit/config/lcd_defconfig
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  --no-preset \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  -D G32S10_V1_BOOT_V0_BIN_FILE=build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin \
  configure --fresh
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  --no-preset build
```

`imde-extension.json` registers the project's V0/V1 defconfigs with IMDE.
Build directly with the IMDE CLI and pass `--build-dir
build/smart-two-wheeler-cockpit/{v0,v1}` from the SDK project root. The
current artifacts are under
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/`: use
`uboot-3part.bin` (`0x0`, `0x800000`), `fs.yaffs2` (`0x800000`, `0x2800000`),
and `data.yaffs2` (`0x3000000`, `0x5000000`) for three-slot flashing, or the
128 MiB `s10-palm-v219-efuse792-full.bin` for whole-device flashing.

SDK source, header, and component replacements are wired through
`sdk_overrides.cmake`. The read-only `/fs` image is packed by the normal V1
build from `data/RAS`; it stores every runtime image and LVGL binary font.
Those assets are loaded once into RAM at startup, so the live render path has
no NAND reads and the firmware contains no image/font arrays. The SDK
`components/` checkout must remain clean. Keep all intermediate files and
final images under `build/smart-two-wheeler-cockpit/`; do not copy ELF, map,
archive, or `.bin` outputs into Hermes or the repository.
See [IMDE_INTEGRATION_GUIDE.en.md](IMDE_INTEGRATION_GUIDE.en.md) for the full
workflow.

## Directory map

```text
CMakeLists.txt       application sources, board options, and platform ports
sdk_overrides.cmake  single SDK/component override wiring entry
sdk_overrides/       product-owned SDK/component code replacements only
src/                 firmware entry, application services, UI, and platform ports
include/             project public headers
config/              V0 and V1 defconfig files
data/                `/fs` read-only assets and `/data` configuration layout
```

This project is published in
[MCU-IMDE-OpenProject](https://github.com/ingenic-official/MCU-IMDE-OpenProject)
under the one-directory-per-project convention. License, `NOTICE`,
third-party notices, release metadata, and the official IMDE extension entry
points are included in this directory.
