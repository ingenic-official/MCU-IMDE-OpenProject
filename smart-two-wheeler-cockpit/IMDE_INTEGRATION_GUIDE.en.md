# Integrating Smart Two-Wheeler Cockpit with the IMDE SDK

[简体中文](IMDE_INTEGRATION_GUIDE.md) | [Project README](README.en.md)

## Place the project

Place this directory directly under the SDK root with the name
`smart-two-wheeler-cockpit`:

```text
<SDK>/smart-two-wheeler-cockpit/
<SDK>/code/
<SDK>/components/
```

The current configuration directly depends on the SDK `components/` checkout.
Do not keep product modifications there; put them under
`smart-two-wheeler-cockpit/sdk_overrides/`.

## Configure and build

From the SDK root:

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
./smart-two-wheeler-cockpit/tools/build.sh
```

The script configures and builds the bare-metal V0 telemetry producer first,
then builds the V1 LVGL display firmware with V0 embedded. Outputs remain under
the SDK `build/` directory:

```text
build/v219-v0/artifacts/g32s10_v0.bin
build/v219-final/artifacts/g32s10_v1.bin
build/v219-final/artifacts/spl_with_zero.bin
```

## SDK override mechanism

`sdk_overrides.cmake` replaces sources, headers, and component implementations
during CMake configuration and puts override headers ahead of SDK headers.
`build_dual.sh` temporarily installs Kconfig overrides from
`sdk_overrides/kconfig/` and restores the SDK tree on exit or failure.

## Flash and first boot

Flash `build/v219-final/artifacts/spl_with_zero.bin` to SFC NAND and reset.
UART0 uses 115200 8N1. A successful cold boot includes:

```text
Dashboard: running 1024x600 touch=ready
V0 boot ok
source=V0
```

If `underrun`, `LVGL I2D` errors, or V0 `STALE` appear, preserve the serial log
and `display_diag` output before troubleshooting.
