# Changelog

## 1.0.0 - 2026-12-22

First stable release of the G32S105 IMSPEED smart two-wheeler cockpit.

- Source layout refactored to `src/`, `include/`, `sdk_overrides/`, `config/`, `data/`; IMDE CLI direct build.
- Runtime UI images, fonts, boot animation, and audio moved to `/fs/RAS` and preloaded into RAM; firmware no longer embeds image/font arrays.
- Three-partition SFC NAND layout (`uboot` / read-only `/fs` / writable `/data`) with YAFFS2 read-only/ECC/write-retry hardening.
- Palm-presence power control via SC035 + multiobjectDet gestureDet OK proxy; boot OFF, OK gesture toggles ACTIVE/OFF with splash and audio.
- MPU6050 automatic-turn detection restored on PA00/PA01 software I2C.
- Power service latest-target mailbox/generation guards, asynchronous Bluetooth teardown, AVRCP/BT Host task dispatch, IMAF audio ring stability fixes.
- Removed microSD/GT9xx touch paths and diagnostic-only overrides; 792 MHz eFuse SPL; `-O2`, no LTO.
- Bilingual README, release notes, manifest, license and third-party notices included.

## 0.9.0 - 2026-12-17

Initial public source release for the Ingenic MCU OpenProject collection.

- G32S105 EVB V1.1, W958D6N 32 MiB PSRAM, FW070TFT 1024x600 panel.
- V0 telemetry producer and V1 LVGL 9 dashboard integration.
- Speed, power, battery, range, tyre, trip, and warning presentation with connected local telemetry simulation.
- Bluetooth A2DP sink, AVRCP media controls and title display, audio effects, MPU6050 turn detection, SD-card resource support, and optional boot splash.
- Product-owned SDK/component overrides isolated under `sdk_overrides/`.
- Public project entry points, documentation, and standard release metadata.
