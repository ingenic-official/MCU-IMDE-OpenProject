# Smart Two-Wheeler Cockpit AI Engineering Guide

English | [简体中文](AI_DEVELOPMENT_GUIDE.md)

This guide is for AI agents and developers working on this project. The mandatory
working rules are in [AGENTS.md](AGENTS.md). Current state, requirements, and
technical decisions are maintained in [CURRENT_STATUS.md](CURRENT_STATUS.md),
[FEATURE_PLAN.md](FEATURE_PLAN.md), and [TECHNICAL_PLAN.md](TECHNICAL_PLAN.md).

## Before changing code

1. Read the three source-of-truth documents and the relevant source files.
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
- Keep project configuration in `config/`, `Kconfig`, and
  `imde-extension.json`.
- Build directly with the IMDE CLI and put every V0/V1 build output under
  `<SDK>/proj/build/smart-two-wheeler-cockpit/`. Never duplicate them into
  Hermes or the repository.
- Change SDK integration rules through `sdk_overrides/` or the project
  CMake/Kconfig instead of editing tracked SDK files.

## Implementation workflow

1. Keep ownership explicit: V0 owns telemetry, physical/event arbitration, and
   state; V1 owns the LVGL UI and presentation.
2. Prefer a product-directory change. Add an SDK override only for ABI, a missing
   platform capability, component behavior, or a necessary upstream defect fix.
3. Wire every override in `sdk_overrides.cmake` and add its header/source to
   the existence checks.
4. Preserve the single-precision constraint (`-Wdouble-promotion`). Record memory
   and bandwidth consequences for display, PSRAM, audio, and timing changes.
5. Avoid unrelated formatting, reordering, or broad rewrites. One change should
   have one verifiable purpose.
6. Update all three authoritative documents when behavior, requirements,
   hardware configuration, resources, or measured evidence changes.

## Verification

- Documentation-only changes: validate links, language switches, and relative paths.
- Source, override, or build changes: perform an isolated clean V0/V1 dual build.
- Override changes: inspect `compile_commands.json` for override source paths,
  include precedence, and `LV_CONF_PATH`; verify the SDK and `components/` trees
  have no tracked diff.
- Board-facing display, audio, Bluetooth, touch, or resource changes: flash and
  cold boot only when authorized, then record FPS, CPU, I2D errors, DPU underrun,
  V0 freshness, and visible behavior.
- Before each build, verify that `buildDir` in `imde status --json` is
  `<SDK>/proj/build/smart-two-wheeler-cockpit/...`.

## Published project

`MCU-IMDE-OpenProject` uses one top-level directory per independent project.
Keep `smart-two-wheeler-cockpit/` self-contained, use relative links, and omit
personal machine paths. See [IMDE_INTEGRATION_GUIDE.en.md](IMDE_INTEGRATION_GUIDE.en.md).
The directory includes `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`,
`CHANGELOG.md`, `RELEASE_NOTES.md`, `RELEASE_MANIFEST.json`, and the official
`imde-extension.json` entry point.
