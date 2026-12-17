# Smart Two-Wheeler Cockpit AI Engineering Guide

English | [简体中文](AI_DEVELOPMENT_GUIDE.md)

This guide is for AI agents and developers working on this project. Read the
project [README](README.en.md) and [IMDE SDK Integration Guide](IMDE_INTEGRATION_GUIDE.en.md)
alongside the source files for the area being changed.

## Before changing code

1. Read the project README, integration guide, and relevant source files.
2. Confirm the scope, acceptance criteria, and whether board access is authorized.
   A request to change code does not authorize flashing, resetting, or touching hardware.
3. Check the SDK working tree and the `components/` checkout for existing changes;
   never overwrite user work.
4. Do not leave temporary build trees, logs, static libraries, or experimental
   accelerator code in the SDK source tree.

## Repository boundaries

- Put product code, platform adapters, resources, and project documentation in
  `smart-two-wheeler-cockpit/`.
- Put SDK source and header replacements in `sdk_overrides/code/`, preserving
  the exact relative path of the upstream file, including
  `components/bt/...` and `components/imaf/...`.
- Put Kconfig-only changes in `sdk_overrides/kconfig/`; `build_dual.sh` installs
  them only during configuration and restores the SDK afterward.
- Build V0/V1 outputs under the SDK `build/` directory, never in the product tree.
- Change SDK integration rules through `sdk_overrides/` or `build_dual.sh`
  instead of editing tracked SDK files.

## Implementation workflow

1. Keep ownership explicit: V0 owns telemetry, physical/event arbitration, and
   state; V1 owns the LVGL UI and presentation.
2. Prefer a product-directory change. Add an SDK override only for ABI, a missing
   platform capability, component behavior, or a necessary upstream defect fix.
3. Wire every override in `sdk_overrides.cmake` or `build_dual.sh` and add its
   header/source to the existence checks.
4. Preserve the single-precision constraint (`-Wdouble-promotion`). Record memory
   and bandwidth consequences for display, PSRAM, audio, and timing changes.
5. Avoid unrelated formatting, reordering, or broad rewrites. One change should
   have one verifiable purpose.
6. Update the matching public documentation and release manifest when behavior,
   requirements, hardware configuration, resources, or measured evidence changes.

## Verification

- Documentation-only changes: validate links, language switches, and relative paths.
- Source, override, or build changes: perform an isolated clean V0/V1 dual build.
- Override changes: inspect `compile_commands.json` for override source paths,
  include precedence, and `LV_CONF_PATH`; verify the SDK and `components/` trees
  have no tracked diff.
- Board-facing display, audio, Bluetooth, touch, or resource changes: flash and
  cold boot only when authorized, then record FPS, CPU, I2D errors, DPU underrun,
  V0 freshness, and visible behavior.

## Preparing an upstream submission

`MCU-IMDE-OpenProject` uses one top-level directory per independent project.
Keep `smart-two-wheeler-cockpit/` self-contained, use relative links, and omit personal
machine paths. See [IMDE_INTEGRATION_GUIDE.en.md](IMDE_INTEGRATION_GUIDE.en.md).
Before publishing a new version, verify the project license, `NOTICE`,
third-party notices, release manifest, and official extension/build entry
points required by the upstream repository.
