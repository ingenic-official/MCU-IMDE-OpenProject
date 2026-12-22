# Integrating Smart Two-Wheeler Cockpit with the IMDE SDK

English | [简体中文](IMDE_INTEGRATION_GUIDE.md)

## Target environment

This project targets G32S105 EVB V1.1 with W958D6N 32 MiB PSRAM, the
FW070TFT-V40M12 1024×600 panel, F35SQA001G SFC NAND, and the SDK's LVGL 9.5
integration.

## Place the project

Keep the entire project under `<SDK>/proj/`:

```text
<SDK>/proj/smart-two-wheeler-cockpit/
<SDK>/proj/code/
<SDK>/proj/components/
```

Keep the project in place under `<SDK>/proj/` (the SDK project root containing
`imde.json`). Pass `--build-dir build/smart-two-wheeler-cockpit/...` so outputs
land in `<SDK>/proj/build/`. The current product configuration directly includes
the SDK's `components/CMakeLists.txt`, so `components/` is a required SDK
component dependency; do not keep product changes there. Component replacements live in
`smart-two-wheeler-cockpit/sdk_overrides/code/components/`.

## Prepare dependencies

From the SDK project root (`proj/`), fetch LVGL9:

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
```

Ensure `code/third_party/lvgl9/` exists and the SDK's `components/` checkout is
available through its normal setup. CMake must be able to reach the project's
`CMakeLists.txt`, `config/`, `sdk_overrides/`, and `imde-extension.json`.

## Configure and build

`smart-two-wheeler-cockpit/imde-extension.json` registers the project's
`config/lcd_defconfig` and `config/v0_defconfig` with IMDE when commands run
from the SDK project root (`proj/`). Build directly with the IMDE CLI in
V0 → V1 order:

```sh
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

All build, link, and packing products remain under
`<SDK>/proj/build/smart-two-wheeler-cockpit/`; do not copy them into Hermes or the repository. The current
baseline outputs are:

```text
build/smart-two-wheeler-cockpit/v0-v219-mpu/artifacts/g32s10_v0.bin
build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/g32s10_v1.bin
build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/spl_with_zero.bin
```

## SDK override mechanism

`sdk_overrides.cmake` is the single CMake wiring entry. During configuration it:

- maps relative paths under `sdk_overrides/code/` to matching SDK source files
  and replaces the target source;
- prepends override include roots before SDK include directories;
- preserves source compile options, definitions, and include properties;
- validates required sources, headers, and `LV_CONF_PATH`;
- reports explicit skip messages for configuration-gated optional components.

The project extension loads `config/` and the project `Kconfig` through
`imde-extension.json` without copying configuration into tracked SDK files.
Source and header overrides are wired only through `sdk_overrides.cmake`; the
project does not retain unused Kconfig mirror files.

To add an SDK or component override:

1. Create the replacement under `sdk_overrides/code/` using the exact relative
   SDK path, including `components/...` for component files.
2. Add it to the appropriate target replacement list in `sdk_overrides.cmake`.
3. For a header, add it to the existence check and verify include precedence.
4. Run a clean V0/V1 build and inspect `compile_commands.json`.
5. Verify that the SDK and `components/` Git trees have no tracked diff.

The component overrides cover BT configuration, key storage, service events,
IMAF buffering/mix runtime, and the related BT/IMAF sources under
`sdk_overrides/code/components/`. They do not require editing the SDK
`components/` checkout.

## Artifacts and flashing

Flash the IMDE-generated full image to SFC NAND. Confirm that
Workbench has discovered the target and placed it in burn mode before flashing;
do not force flashing while the board is running normally. The V0 image is
built as `build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin` and
embedded into V1.

## First boot check

UART0 uses 115200 8N1. A successful boot includes:

```text
Assets: ... loaded from /fs into RAM; fonts loaded
V0 boot ok
source=V0
```

Normal logs should also show Bluetooth `WIFIREADY`/`BTREADY` and `/data`
YAFFS2 resource mount/validation status. If `underrun`, `LVGL I2D` errors, or V0 `STALE` appear, save the
serial log and `display_diag` output before changing build or resource settings.

## Troubleshooting

- **SDK headers still win**: inspect the `-I` order in `compile_commands.json`,
  then check whether a same-directory source also needs replacement.
- **Build output went to the wrong place**: pass
  `--build-dir build/smart-two-wheeler-cockpit/...` and inspect `buildDir` and
  `artifactDir` in `imde status --json`.
- **A component file was edited directly**: move the change to
  `sdk_overrides/code/components/` and restore the SDK `components/` checkout.

## MCU-IMDE-OpenProject publication

The official repository organizes one top-level directory per independent
project. This directory is self-contained with bilingual README files, the
integration guide, `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`,
`CHANGELOG.md`, `RELEASE_NOTES.md`, `RELEASE_MANIFEST.json`, and the official
`imde-extension.json` entry point. Releases are tagged
`smart-two-wheeler-cockpit-v<version>` and include flashable artifacts plus
their checksums.
