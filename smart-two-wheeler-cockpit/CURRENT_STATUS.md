# G32S105 IMSPEED Current Status

> This document records what exists now. It is not a wish list.
>
> Update this file in the same change whenever code behavior, hardware
> configuration, assets, performance results, or known failures change.
>
> Last updated: 2026-12-22 CST

## Source of truth

- Product source: `<SDK>/proj/smart-two-wheeler-cockpit`
- Product code and UI: `src/`
- Public headers: `include/`
- Display adapter: `src/platform/` (touch is disabled in the current variant)
- SDK replacement boundary: `sdk_overrides/code/`
- Project build outputs: `<SDK>/proj/build/smart-two-wheeler-cockpit/{v0,v1}` (generated through IMDE; no Hermes copy)
- Functional requirements and acceptance criteria: [FEATURE_PLAN.md](FEATURE_PLAN.md)
- Implementation route and optimization evidence:
  [TECHNICAL_PLAN.md](TECHNICAL_PLAN.md)
- Durable non-build previews and logs: `<workspace>/Hermes/artifacts`
- Scratch files: `<workspace>/Hermes/tmp`

The SDK is used and patched only where the product integration requires it.
New product code belongs in `smart-two-wheeler-cockpit`.

## Current v219 filesystem + Palm OK proxy variant

### 2026-12-22 runtime-service cleanup and image recovery

The current v219 filesystem build keeps the 792 MHz eFuse SPL, Palm OK proxy,
KWS excluded from the release tree, MPU6050 turn input, ARGB8888 DIRECT double
buffering, and the
three-partition NAND layout (`uboot` / read-only `/fs` / writable `/data`).
The current development artifacts are under
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/`; earlier
`resources-v219` and release snapshots remain historical snapshots, while the
current V0 source artifact is produced by a separate clean V0 build when
required.

The release tree was reduced to behavior-bearing SDK overrides. Removed from
`sdk_overrides/code` are the diagnostic-only PWMA clock query, the unused MSC
DMA-start extension and its private header copy, the disabled KWS capture-gain
extension, the polluting Bluetooth `last_peer` persistence field, the
comment-only root-stub copy, and the zero-diff TNPU cache header copy. The SDK
MSC include directory is supplied directly to the BSP target, so
`board_wifi.c` can use the clean SDK header. The build now uses the SDK
`board_audio.c`, `im_pwma_adapter.c`, and `im_msc_device.c` implementations.
The unreachable KWS service and diagnostic branches were also removed from the
project source tree. The remaining overrides cover storage
hardening, direct-DPU/LVGL, BT/AVRCP, IMAF scheduling/audio stability, board
pinmux/SFC/Wi-Fi, and V0 initialization.
The complete V1 rebuild after this removal passed; `g32s10_v1.bin` is
3,379,604 bytes and the SDK built-in SPL remains 32 KiB. The unpacked
`uboot-3part.bin` and 128 MiB `s10-palm-v219-efuse792-full.bin` were repacked
with the same V1 payload and three-part table at `0x6800`; the resulting
artifacts are `uboot-3part.bin` SHA-256
`21bb2e2336c4ad84cc78ebfbb58d2192e6139d554456948f259480decaf5d1af` and
`s10-palm-v219-efuse792-full.bin` SHA-256
`0a97a671a4cc0fe8edcc56517bf2a0487ee6559169c204d324f9e3d0519ba5a0`.

The 2026-12-21 log established two separate causes of the intermittent power
behavior. The old power worker waited synchronously for Bluetooth teardown;
a Palm request arriving during that wait was queued behind the stale OFF pass,
and the log ended with `Power: state=OFF ... ret=3` before the next request
returned to `ACTIVE`. Separately, `write-wait ret=-9 events=0x3` is
`PERIOD_DONE | XRUN`, not a clock/configuration failure; `q=0` is the
unsigned post-XRUN queue sample. The current audio path uses a 400 ms output
ring, a 200 ms device prefill watermark, bounded mixer catch-up, and no
sub-millisecond realtime busy wait. Long phone A2DP coexistence remains
`VERIFY` until a new soak confirms zero XRUNs.

The power service now collapses rapid requests to the latest target, debounces
at enqueue time, uses generation guards so an in-flight transition cannot
overwrite a newer target, and treats Bluetooth shutdown as asynchronous. The
Bluetooth service guards cancel paths before touching its mutex, queues media
cancellation to its worker, re-reads the enable target after initialization,
and avoids blocking the power worker on Player/AVRCP teardown. AVRCP media
controls, including pause/toggle and cancel, now dispatch to the BT Host task,
so UI-thread calls no longer mutate Host-owned state. Splash start
rejects a second task while the previous task is retiring. These edits built
successfully on 2026-12-22 after a clean configure. Workbench watch failed before
writing the image (`E_USB_TIMEOUT` at BootROM Stage2), and a direct whole-device
probe/execute also timed out before erase; the board was reset to the last
working application. The final V1 build reports `text 2.64 MiB`, `data 593.00 KiB`, and
`bss 28.78 MiB`, with `g32s10_v1.bin` SHA-256
`4743a2cb7b034840302a5447778270f6fbf7aab4d32758fa95e2a679f2461cc2`. A final reset of the board returns to the last working application and reports
`Power state=OFF` after cold start with the model/display/audio stack ready; a
serial `power_toggle` then reaches `ACTIVE display=1 audio=1 bt=1 turns=1
ret=0`. This confirms recovery and the working intermediate image, not that the
new cleanup image itself was flashed. Final board soak of the new image remains
`VERIFY`; do not attribute the current board run to this cleanup build.

The workbench image layout is `uboot-3part.bin` (SPL at `0x0`, three-partition
table at `0x6800`, V1 payload at `0x8000`), `fs.yaffs2`, `data.yaffs2`, and
`s10-palm-v219-efuse792-full.bin` (128 MiB, unused bytes `0xFF`). A previous
hand-built image placed the payload at `0x10000`, producing `spl: bad RTOS
magic: ffffffff`; that layout is invalid. The 2026-12-22 recovery cold boot
through the 792 MHz SPL, mounted `/fs` (74 objects, 12505 free blocks) and
`/data` (9 objects, 40954 free blocks), loaded 29 images and fonts, and reached
`Power: service ready state=OFF`. A subsequent `power_toggle` reached `ACTIVE`
with Bluetooth `IMSPEED` enabled and no DPU underrun or I2D error.

### 2026-12-21 palm-presence power control

The current variant enables the existing SC035 MIPI capture and
multiobjectDet v1.0.2 gestureDet OK-class (`class_id=18`) proxy as the
palm-presence power trigger. It preserves the prior benchmark wiring on
CIM0/I2C1, address `0x30`, 24 MHz MCLK, 640x480 NV12 at 8 FPS, and loads the
812,200-byte model from
`/fs/models/s10_multi_person_ges_reid.mgk`. KWS is excluded from the release
tree and stays quiescent.

V1 now starts `Power: service ready state=OFF` and runs `ai_diag`-visible
Palm detection in `dashboard-palm`. Three stable OK detections at the lowered
gesture recognition threshold produce one power toggle; the callback only
enqueues the power transition, which displays the
normal splash/dashboard and enables audio/Bluetooth on wake and parks the
display, audio, Bluetooth, and turn outputs on sleep. Camera timeout recovery
is bounded, and `camera_set_fps(8)` is checked by `camera_get_fps()` before
model startup.

The initial board image cold booted with SC035 chip ID `0x0031`, TNPU
initialization, model loading, `Palm: running camera=0 fps=8 stable=3
release=3`, and `Power state=OFF`. It stayed dark until a physical apex
gesture was presented. Three board-observed STOP-proxy hits toggled the full product
state in sequence:

- `18:27:24`, confidence `783`: `OFF -> ACTIVE`;
- `18:27:36`, confidence `901`: `ACTIVE -> OFF`;
- `18:28:27`, confidence `827`: `OFF -> ACTIVE`.

The accompanying `power_diag` recorded `display=1 audio=1 bt_requested=1
toggles=3 error=0`; `ai_diag` recorded `frames=2720 detections=35 events=3
timeouts=0 recoveries=0`. The current hand was released, so `present=0`.
This verified the earlier STOP-gesture proxy and the complete toggle path; it does
not claim real palm-vein identity. The current OK configuration lowers the
gesture-specific confidence threshold from `0.75` to `0.35`, lowers the
application threshold from `400` to `350`, and uses three stable frames instead
of four. Cold boot on the 2026-12-21 792 MHz image reported `stable=3`,
`sense[18]=0.35`, framebuffer/DFS initialization, and `Power state=OFF`.
`errors=9 error=2` is intermittent and does not currently block acquisition or
triggers, but per-stage inference error attribution remains a follow-up.

The historical palm image had an invalid all-zero tail after `data.yaffs2`;
the corrected whole-device image initializes all unused NAND bytes to `0xFF`.
Cold boot reports `/fs` mounted with 74 objects and 12,505 free blocks,
`/data` with 9 objects and 40,954 free blocks, and no YAFFS allocator-out
message after the corrected image was flashed. The historical palm-enabled build is
`build/smart-two-wheeler-cockpit/palm-v219/`; its `g32s10_v1.bin` SHA-256 is
`bf8a7983bb84bcd0c04ccf9861bd1d2b5eb8b2b21cb8f99e1071466852d3996c`,
`spl_with_zero.bin` is
`6d27a126eadcdcc660ac80c7d01cfff3369fe9d6156deefe9f1b5ca7bd6a0d24`,
`fs.yaffs2` is
`9cee7b3c515480dbd1eff2f11cd0b77a7f1b64ebd2229e0de4d51570dcc008a8`,
`data.yaffs2` is
`e2c8d171c488224d07c95e6c383dbb1f63f0da79cf92b60ef3e90194bf8f7925`,
and the corrected whole-device image
`s10-palm-v219-full.bin` is
`8ba839d86d2093892bf6033186a736173d796c900a14ea3c37df9824b4db7319`.

Field testing found STOP recall too low, so the current source selects the
SDK's OK gesture (`class_id=18`). It also fixes wake-time display ownership:
LVGL remains suspended until the opening animation has released its exclusive
DPU lease, avoiding the observed `EOD wait ret=23` followed by continuous
`fb_pan_display ret=4` sequence.

The visible-splash wake-fix image was flashed successfully (Workbench operation
`cockpit-final-full-20261221-190200`). Cold boot loaded the model at 8 FPS
and stayed OFF. An OK gesture with confidence `823` produced
`detections=4`/`events=1`, completed the 168-frame splash with 116 displayed
frames and no `EOD ret=23` or `fb_pan_display ret=4` error, and entered
`Power: ACTIVE display=1 audio=1 bt=1 turns=1`. A later OK gesture with
confidence `755` entered `ACTIVE` in `15.175 s`; the splash began immediately
and completed 111/168 frames at `18.203 s`, proving the backlight now wakes
while the animation is still playing. Five more OK hits
(`787`, `846`, `838`, `834`, `810`) produced the expected
`ACTIVE -> OFF -> ACTIVE -> OFF -> ACTIVE` sequence. Their splash completions
reported 99, 111, 120, and 126 displayed frames in roughly 3.0 s, with no
`EOD ret=23` or `fb_pan_display ret=4` error. The historical triggered state at that checkpoint was `ACTIVE` with `toggles=5`.

After requiring a visible splash, field testing found that wakeups after the
first could be silent because completed stream state survived power-off. The
current audio service resets splash completion state on each active edge,
clears it on deactivation, and keeps reaping completed streams even while the
service is inactive. On the flashed image, an OK hit with confidence `868`
started stream handle `65537`; after power-off, another hit with confidence
`872` started a fresh handle `196609`, followed by `splash stream closed after
EOS` and a 115-frame splash completion at `97.340 s`. This verifies repeated
opening audio playback.

The current 792 MHz eFuse artifacts are under
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/`.
The latest build has `g32s10_v1.bin` SHA-256
`4743a2cb7b034840302a5447778270f6fbf7aab4d32758fa95e2a679f2461cc2`,
`spl_with_zero.bin` SHA-256
`06ca041a727599a78d1ac84a87b5322c00d9ed7948638375a700076539c57019`,
`uboot-3part.bin` SHA-256
`21bb2e2336c4ad84cc78ebfbb58d2192e6139d554456948f259480decaf5d1af`,
and `s10-palm-v219-efuse792-full.bin` SHA-256
`0a97a671a4cc0fe8edcc56517bf2a0487ee6559169c204d324f9e3d0519ba5a0`.
The embedded 32 KiB SPL is byte-identical to the SDK built-in
`g32s10-spl-sfcnand-efuse-792-uart0.bin`. `fs.yaffs2` remains 16,332,800 bytes
and `data.yaffs2` 12,288 bytes; their current SHA-256 values are
`fc9a0eecbdfd9e930f90f5bcd31144ece48a01a4fd5ac3385a4af1d252225b26` and
`9f00b9815dcfa6e75ec83ff1227d66d63c6dc12d69d9154ac9f3e2f33cb53ce1`. Older hashes in historical sections describe
earlier intermediate images.

The custom 1080 MHz eFuse experiment was built from the latest SPL source and
flashed, but failed during cold boot with `efuse read failed: unsupported read
timing` at segment `0x284`. The cause was the APLL/CPCCR divider combination
used by the custom SPL; because the board must be usable now, the experiment
was abandoned, all custom SPL artifacts were removed, and `lcd_defconfig` was
restored to the SDK's built-in 792 MHz eFuse SPL. The
2026-12-21 cold boot after restoration reported `CCLK=792000000 Hz`, eFuse
PSRAM training success, `/fs` read-only mount, `/data` read-write mount,
ARGB8888 direct DPU buffers, and `Power: service ready state=OFF`.

### 2026-12-21 MPU6050 automatic-turn restore

The v219 no-AI filesystem build has restored the prior MPU6050 automatic-turn
path on the same wiring used before: software I2C SCL on `PA00` and SDA on
`PA01`, primary address `0x68`, `WHO_AM_I=0x68`, gyro Z as the turn axis, and
`MPU_MOTION_YAW_SIGN=1` (positive Z maps to right). V0 polls the sensor at
50 Hz and owns the turn state; V1 still receives the existing 64-byte
telemetry ABI.

The retained motion implementation performs 100 accelerometer and 128 gyro
samples of startup calibration (about 4.56 s), then applies a 1 deg/s
deadband, 4 deg/s arm, 5 deg/s enter, 2.5 deg/s release, 6 deg turn angle,
300 ms enter confirmation, 500 ms minimum hold, 350 ms release confirmation,
and 3 s maximum auto-lock. Keep the board stationary during startup
calibration. An absent or unhealthy sensor reports `IMU_FAULT` and does not
fall back to simulated turns. The deterministic 12/24 s simulation is compiled
only in builds with `CONFIG_DRIVER_GPIO_I2C` disabled.

The historical clean V0 build is
`build/smart-two-wheeler-cockpit/v0-v219-mpu/artifacts/g32s10_v0.bin`
(text 35,156 B, data 888 B, bss 26,804 B). V1 embeds that exact V0 image and
was rebuilt into
`build/smart-two-wheeler-cockpit/resources-v219/artifacts/g32s10_v1.bin`
(SHA-256 `4e2b79b96e914a7fa29ac4f7dbf3bf3eda1a32d1f3de38aaa2f3aab70bf558db`).
The matching three-part Workbench files are `uboot-3part.bin` (SHA-256
`b81f8a44294a5d79851e775e2d56c7aec2c69b30b33780b59ef61e2283522d86`),
`fs.yaffs2` (SHA-256
`3dada10ddbd55e07511eaf32fcacb5db9c1e956f7428cede5ec9be65fe3602b9`), and
`data.yaffs2` (SHA-256
`cad9126a61d364317f763f4eba354f6bd3dd3896b6bfa590d1b8c10541905d82`).
The whole-device image is
`s10-resources-v219-mpu-full.bin` (SHA-256
`6343b7d4a804eb5e8706139a82d56c3f81e2f1f9077616ffdd5ca3ef55322c3b`).
Workbench upload is prepared, but board flashing and physical rotation
acceptance remain `VERIFY`: no USB burn target is currently enumerated.

### 2026-12-21 filesystem-only resource variant

The historical filesystem-only resource migration applied the new hardware
direction on top of the v219 no-AI baseline:

- Touch is removed from the product defconfig, BSP pinmux, application startup,
  LVGL input device registration, and generated SDK source list. The generic
  SDK input adapters are filtered out at CMake configure time when input is
  disabled.
- The historical center-top Christmas touch button has been removed. The V0
  Christmas telemetry stream is selected from the serial console with
  `xmas <on|off|toggle|status>`.
- All dashboard runtime images and fonts have moved to `/fs/RAS`. The startup
  loader preloads 29 LVGL image files into RAM and loads 8 unique binary font files (9 handles because time/value share Hack 34).
  No image/font C arrays remain in the firmware; only the 24-byte spectrum
  layout table stays in code.
- The V1 firmware is `3,100.8 KB` (down from `6,287.0 KB` in the previous
  v219 no-AI build) and `fs.yaffs2` is `16,332,800` bytes. The build directory is
  `build/smart-two-wheeler-cockpit/resources-v219/`.

Board validation on 2026-12-21 confirmed the new image boots from `/fs`, loads
all 29 images and 8 fonts, plays the splash, starts Bluetooth/A2DP, and accepts
`xmas on/off/status`. The first board pass exposed an asset-header error:
26 A8 masks had been tagged with numeric `8` (LVGL I2), while LVGL 9 uses
`LV_COLOR_FORMAT_A8` (`0x0E`). After correcting the headers, reflashing passed;
the loader now rejects any color format other than A8 or ARGB8888 and validates
the corresponding row stride.

A later visual review found a second migration defect in `media_ui_14.bin`:
the binary font had been generated with only seven glyphs instead of the
accepted v219 ASCII range. The generator now selects `--range` for the
`0x20-0x7e` specification and the rebuilt font contains all 95 glyphs
(`2,260` bytes, line height `16`, baseline `4`). The latest image was rebuilt,
reflashed, and cold-booted; `/fs` preloads all 29 images and all eight fonts,
`display_diag` reports zero DPU underruns and zero I2D errors, and the seven
Christmas tell-tales remain wired through the `xmas` telemetry path.

A runtime PWMA underrun was also reproduced on the v219 image after several minutes of
Bluetooth A2DP playback. The log `ret=-9 events=0x3` is an Audio Core XRUN
(`PERIOD_DONE | XRUN`), not a PWMA clock setup failure: the mixer worker
failed to refill the ring before the hardware position passed the software
position. The fix raises the mixer output task to `OS_priority_realtime`,
increases the output ring/prefill from `200 ms / 100 ms` to `400 ms / 200 ms`,
and widens the BT handoff Player wait from `40 ms` to `80 ms`. The code builds
and the board-side validation for sustained A2DP playback remains `VERIFY`
after Workbench's USB re-enumeration failed during the attempted flash.

The old board image was returned to normal boot after the failed USB-boot
attempt. The current source also explicitly disables the unused AIC
dual-feed path (`use_aic_path = false`) so the PWMA mixer cannot be coupled
to a second playback stream in this BT dashboard. The final rebuilt image
(`g32s10_v1.bin` SHA-256
`4256075acead50abcec2d0c56fa3f3ba915abe704e3cb0742362e2ab2d95ac31`;
full-image SHA-256
`51c53de55a51eb0455714ae3df3a56cc945c19c9a648886d1cfff9acc42d1493`)
is preserved at
`build/smart-two-wheeler-cockpit/resources-v219/s10-resources-v219-pwma-fix-full.bin`
with the matching `uboot-3part.bin`, `fs.yaffs2`, and `data.yaffs2`; the
release copy is
`build/smart-two-wheeler-cockpit/resources-v219/release-v219-pwma-fix-20261221/`.

The corresponding full image is
`build/smart-two-wheeler-cockpit/resources-v219/artifacts/s10-resources-v219-full.bin`
(`134,217,728` bytes, SHA-256
`4debb42d74ea6eb5f8af751f9c292f93aff49ec53def907950d01cdae02737da`).
The Workbench three-part files are the same directory's `uboot-3part.bin`
(`0x0`, `8 MiB`), `fs.yaffs2` (`0x800000`), and `data.yaffs2` (`0x3000000`).

A second v219 variant is board-verified and frozen for local file-system use.
It keeps the v219 visuals and Bluetooth A2DP/AVRCP path but removes the AI
and removable-card runtime and historically removed MPU6050:

- The historical no-MPU variant excluded MPU6050 source files and GPIO
  software I2C and supplied the deterministic simulated left/right turn
  schedule. The current source restores MPU6050 on PA00/PA01 and enables
  SC035/TNPU/Palm as the OK proxy; KWS is excluded from the release tree.
- The opening MJPEG animation, theme assets, and both PCM effects are read from
  `/fs`; `/data` contains only writable configuration/state. MSC1 remains bound
  to SKW6621 and MSC0/removable-card DFS is disabled.
- SKW6621 uses MSC1 `PA23..PA28` as `IM_GPIO_FUNCTION_1`. Bluetooth and WiFi
  initialization are deferred until the opening animation and splash audio
  have closed, preventing SDIO firmware download from preempting the final
  PWMA periods.
- Bluetooth host startup runs above the LVGL worker, runtime BT debug output is
  disabled, and high-frequency warning/turn INFO logs are removed. The mixed
  audio worker and A2DP path remain single-precision clean.

Manual Workbench burn set:

- `build/releases/v219-noai-imu-v7-20261218/workbench-manual/spl_with_zero.bin`
  for `uboot`: offset `0x0`, size `0x800000`
- `build/releases/v219-noai-imu-v7-20261218/workbench-manual/fs.yaffs2`
  for `fs`: offset `0x800000`, size `0x2800000`
- `build/releases/v219-noai-imu-v7-20261218/workbench-manual/data.yaffs2`
  for `data`: offset `0x3000000`, size `0x5000000`
- Select `spl_with_zero.bin` (SPL + V1) for `uboot`; do not select
  the raw `g32s10_v1.bin` intermediate payload.

Frozen whole-device image (automatic/whole-device tooling only):

- `build/releases/v219-noai-imu-v7-20261218/payload/g32s105-v219-noai-imu-v7.bin`
- Size: `134217728` bytes
- SHA-256: `007e3089a0069b6ef3ffcb0d67a9535465497b42caf811bda3b4b7343113aa22`
- Board evidence: `build/releases/v219-noai-imu-v7-20261218/board-evidence.txt`
- Workbench operation `cockpit-codex-20261218-165938` succeeded.

Cold-boot evidence from the frozen image:

- `/fs` and `/data` mounted with 52/9 objects; `Power: state=ACTIVE` reported
  `display=1 audio=1 bt=1 turns=1 ret=0`.
- Splash decoded `131/168` frames and completed in `2996 ms`; the opening PCM
  closed at `5.746 s`, before Bluetooth config at `5.821 s` and SDIO at
  `7.247 s`.
- SKW6621 enumerated as `vendor=0x1ffe device=0x6621`; `BT: enabled` at
  `12.577 s`; the phone connected and streamed A2DP with `drop=0/0 xrun=0`.
- Simulated turn audio starts every 12/24/36 s and closes after the 3 s hold.
  `audio_diag` reports splash `1/1` and zero errors; PWMA clock detail is a
  historical diagnostic and was removed from the release diagnostic set.
- `display_diag` reports DPU `underrun=0` and I2D `errors=0`; the turn and
  warning effect logs that previously flooded UART are absent.

## Current source-refactor milestone

The source project now uses `src/` and `include/` directly; the former
`project/`, `tools/`, and project-local `spl/` directories are absent.
SDK implementation changes stay under `sdk_overrides/code`, while product
configuration is in `config/`, `Kconfig`, and `imde-extension.json`; none of
these are copied into SDK tracked files. The active V0/V1 build uses the SDK
`imde` CLI and SDK built-in 792 MHz SFC NAND SPL. The project Kconfig remains
the only product configuration source `imde-extension.json` loads; unused
Kconfig mirror files are not retained.

`data/` is packed by the normal V1 build into
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/fs.yaffs2`
(YAFFS2 page size 2048, 16,332,800 bytes) and `data.yaffs2` (12,288 bytes).
Read-only UI, fonts, boot animation, audio, and Palm model resources are staged
from the tracked `data/` and SDK inputs into `/fs`; `/data` contains only
writable configuration/runtime state. The former MSC0 microSD path and its
board pinmux are removed.

The current source build also adds:

- a default-OFF power service with a latest-target mailbox and 350 ms enqueue
  debounce;
- SC035 + `multiobjectDet` v1.0.2 gestureDet OK-class palm-presence proxy
  (8 FPS, 3-frame assertion, 3-frame release), clearly marked as an adapter
  for a future palm-vein model;
- KWS is excluded from the release tree; Palm detection uses a 48 KiB worker
  stack and `/fs` model resources;
- resource checks before the Palm worker starts and CMake configuration checks
  for available model inputs and first-boot BT JSON;
- Bluetooth configuration is fixed to `/data/config/bt_config.json` and the
  staged factory JSON is materialized on a clean `/data` partition;
- component Kconfig discovery for `components/bt`, `components/imaf`,
  `components/imvf`, and `components/algorithm`;
- The SDK's `free` command reports the FreeRTOS heap capacity, used space,
  available space, minimum-ever-free block, and largest free block. The
  diagnostic-only static/BSS/stack override was removed during the
  2026-12-22 cleanup; static memory is audited from the ELF and map artifacts.

The 2026-12-17 image was historically board-verified for the power/input
integration: it was flashed through Workbench and cold-booted from `OFF`.
KWS and Palm both ran continuously without starvation after the TNPU priority
correction (approximately 34 FPS and 11 FPS in the measured window), KWS
capture had zero overruns, and `power_toggle` transitions were verified in
both directions:

- OFF -> ACTIVE: display/backlight, audio, V0 turn output and asynchronous
  Bluetooth enable are accepted; Bluetooth completes in the background instead
  of holding the panel in `BOOTING`. The final 2026-12-17 board run reported
  `ACTIVE display=1 audio=1 bt_requested=1 error=0` and completed Bluetooth
  host startup to `bt=1 state=IDLE lifecycle=READY`.
- ACTIVE -> OFF: backlight and display refresh stop, audio is muted and live
  streams are closed, Bluetooth media is disabled, and turn output is cleared.
  The final board run reported `OFF display=0 audio=0 bt_requested=0
  toggles=2 error=0`.
- `power_diag` and `ai_diag` provide UART-visible state for the power,
  Bluetooth, KWS and Palm services.

The `/data` boot-animation path was corrected from the duplicated
`/fs/RAS/media/boot/RAS/media/boot` path to the single
`/fs/RAS/media/boot` path. Earlier images had no `mjpeg_index.bin` in the
tracked `data/` tree, so it correctly reports the resource as absent and falls
back to the dashboard. On the final priority-tuned image the first wake completed
`ACTIVE ... error=0` without a new EOD timeout in the captured window, but the
previous build still showed a first-frame DPU underrun and a short KWS capture
overrun burst while Bluetooth was starting. Those remain explicit
verification issues rather than a claim of a stable 45 FPS result.

## Verified hardware baseline

| Item | Current value | Evidence |
|---|---|---|
| SoC / board | G32S10, G32S105 EVB | `config/lcd_defconfig`, board init logs |
| CPU / APLL | 792 MHz | 2026-12-21 restore-image cold boot reported `CCLK=792000000 Hz (792 MHz) APLL=792000000 Hz` |
| MPLL / PSRAM clock | 400 MHz / 200 MHz | prior cold-boot UART log |
| Panel | FW070TFT-V40M12, 1024x600 MIPI DSI | board config and panel init |
| Panel rate | 50 Hz | `G32S105_PANEL_REFRESH_HZ=50` |
| PSRAM | W958D6N, 32 MiB | prior board boot |
| Storage | embedded SFC NAND `/data` YAFFS2 partition; a Burner `all` partition is normalized in memory to `uboot` 0..8 MiB, `/fs` 8..48 MiB, and `/data` 48..128 MiB | `config/lcd_defconfig`, DFS/YAFFS logs, `sdk_overrides/code/middleware/sfc/src/im_sfc_nand.c` |
| Touch | Removed from the current variant | legacy GT9xx log remains in the general baseline notes; current product defconfig and board pinmux omit touch |
| Serial | COM18 through Workbench TermLink, 115200 8N1 | Workbench binding |
| SPL | SDK built-in `g32s10-spl-sfcnand-efuse-792-uart0.bin` | current `lcd_defconfig`; SHA-256 `40a747cb59840089d1dcbc7eae62165477717c1cd930650ae3b0828bd5ab6e11`; 1080 MHz experiment rejected after eFuse timing failure |

## LVGL 9 pure-SIMD AIE experiment

Gerrit change 4928 (`9ec85224`, `[mcu_wh] 接入 LVGL9 pure_simd
AIE 优化`) adds AIE128 kernels for LVGL's ARGB8888 blend, mask, image
recolor, font unpack, gradient, shadow, arc, and buffer-conversion paths.
The middleware integration keeps LVGL's upstream tree unmodified, replaces
nine matching implementation units only when AIE and AIE context saving are
both enabled, and fails configuration unless the vector width is 128 bits.

The source submission omitted `-fno-tree-vectorize`. The first exact
integration therefore built but hung after `start FreeRTOS scheduler`,
before the panel setup returned. Applying the vendor-referenced compile flag
to the V1 target and the AIE units removed the fault. Temporary
`panel preparation begin/end` markers were used to isolate the early-boot
stop and were removed from the final source.

The validated AIE image was built at
`build/v159-lvgl-aie/artifacts/spl_with_zero.bin`. The final clean rebuild,
with the temporary panel markers removed, is
`build/v159-lvgl-aie-final/artifacts/spl_with_zero.bin`:

- Size: `5,923,812` bytes
- SHA-256:
  `7e3247aef19b8179debb7b12a6034d370388e6919ca279f4221979f06ffe8f56`
- ELF object map selects the nine files under
  the archived AIE experiment tree (`<workspace>/Hermes/artifacts/g32s105-v159-lvgl-aie`) and the corresponding nine
  `*_aie.c` kernels; the upstream versions of those units are absent.
- Cold boot reached the panel, LVGL DIRECT ARGB8888 display, touch, V0 link,
  and `Dashboard: running 1024x600 touch=ready`.
- The final image subsequently completed a 60-second cold-boot watch. Twelve
  active windows retained 49 content FPS; the post-startup CPU range was
  26-33%, render p50 was 6-8 ms, I2D errors and DPU underruns were zero, and
  V0 freshness stayed valid.
- An eight-window moving/turning sample retained 48-49 content FPS and
  48-present FPS. Median CPU/GUI was `32%/30%`; render p50 was `6 ms` and
  render p95 averaged `11.5 ms`.
- The adjacent v158 comparison had median CPU/GUI `34%/33.5%`, render p50
  `8 ms`, and render p95 `12 ms`.
- `display_pixels` produced matching values from both DPU frames;
  `display_diag` reported I2D errors zero and DPU underrun zero. Heap after
  startup remained `25.8 MiB` capacity, `5.7 MiB` used, `20.0 MiB` free.

The AIE experiment was closed before the v219 freeze. Its separate
defconfig is archived with the non-production cleanup artifacts. The only
supported product configuration is `config/lcd_defconfig`; AIE is not part
of the frozen build.

## Bluetooth reconnect fault under test

The current Bluetooth “connect then immediately disconnect” failure was
traced to the classic security path. When a phone reconnects with a stale
bond, `GAP_EVENT_SECURITY_LEVEL` returns `0x06`
(`ERROR_CODE_PIN_OR_KEY_MISSING`). The host then closes the ACL with local
reason `0x16`; it is not a remote `0x14` release. Earlier A2DP close failures
also remained on the same ACL path because the local sink did not preserve a
failed profile stop.

A v155 test image now does the following:

- refuses A2DP until the classic ACL has reached `LEVEL_2`;
- keeps A2DP and its connection when the product audio close reports a
  retryable failure;
- prevents role teardown from advancing while the product sink is
  asynchronously retiring;
- clears the local stale key after a `0x06` security failure and exposes the
  before/after result in the UART log;
- reports the last HCI disconnect reason as `disc=0xNN` in `bt_media`.

V156 adds an event-owned link-state latch in the Bluetooth service. The
automatic discoverable worker restores page scan from
`IM_BT_EVENT_LINK_DOWN` / `IM_BT_EVENT_LINK_UP` instead of reading a driver
snapshot that can still contain the pre-disconnect `connected` value. The
apply result is logged, so a later failure cannot be silent.

Build image:
`build/v155-bt-stable-spl/artifacts/spl_with_zero.bin`, size `5,906,308`
bytes, SHA-256
`97ab1eec50f302b576770771febe83634c1970c53bd3dcf296f01ec00cb6c236`.
It historically embedded the intermediate 1100 MHz SPL previously used by the stable v152 build; the
the active product SPL is the SDK built-in `g32s10-spl-sfcnand-efuse-792-uart0.bin`, so this test isolates
the Bluetooth changes from the clock experiment. The first flash attempt stopped before USB enumeration; after triggering the
bound PMT Mini boot path, operation
`audit-v155-bt-reconnect-ready-20261215-022526` flashed successfully and the
board cold-booted. Display, touch, SD, SKW6621 `BTREADY`, and A2DP Sink startup
passed. Live `bt_media` reports the new `disc=0xNN` field. In the phone test,
the first reconnect returned `0x06`; the board logged
`stale link key remove ... before=1 after=0`, then the phone immediately
re-initiated pairing. Security reached `LEVEL_2`, A2DP and AVRCP connected, and
the final disconnect was remote reason `0x13` after about three seconds. This
proves the board-side stale-key loop is broken. The phone still held the
opposite old bond; deleting `IMSPEED` on the phone and pairing again remains
the physical acceptance step. If the phone still retains an old
`IMSPEED` bond, deleting it once on the phone is required because a device
cannot remotely erase the peer's saved key.

V156 build image:
`build/v156-bt-discoverable-recovery/artifacts/spl_with_zero.bin`, size
`5,906,532` bytes, SHA-256
`fbfcbbfb6bf98a3b05fc1f271ceb61df8005fb4309a7643cbf6e502ead020f0e`.
Workbench operation
`audit-v156-bt-discoverable-recovery-20261215-023434` flashed it successfully.
The immediate cold boot reached `WIFIREADY`, `BTREADY`,
`IMSPEED A2DP Sink ready`, `enabled=1`, `discoverable=1`, and no peer.
Display samples were 48-49 FPS with zero I2D errors and DPU underruns.

The phone list still contained cached identities beginning with `IM-BT-48:9E`
and `Ingenic/INGENIC`; those names are not emitted by this configuration
(`WIRELESS_SKW6621_BLE=off`, product name `IMSPEED`). Fresh pairing requires
removing those records and every old `IMSPEED` entry on the phone once.

V157 build image:
`build/v157-bt-sink-avdtp/artifacts/spl_with_zero.bin`, size `5,907,748`
bytes, SHA-256
`7b5082cde966731b774cf7543e7003580ca66116ac4524efdfadb81c9cebcd8b`.
Workbench operation `audit-v157-bt-sink-avdtp-20261215-024612` flashed it.
The real phone connection to `5C:1D:D9:8A:01:F0` produced:

```text
pairing/security complete level=2
bt service: sink AVDTP connect requested
[swtbt_stack_a2dp_sink] signaling connected ... cid=0x0001
[swtbt_stack_avrcp] connected ... cid=0x0001
bt_media connected=1 avrcp=1 input=1
```

The connection remained up after the previous 26-second failure window. With
no phone media playing, `streaming=0`, `pkt=0`, and `pcm=0` were expected.

## Current verified image

### v219 frozen baseline

The board and source tree are frozen to v219. The complete whole-device image
is preserved at:

```text
build/releases/v219-tyre-temp-final-20261216/payload/
  g32s105-v219-tyre-temp-final.bin
```

- Clock: W958D6N, SPL 1080 MHz
- Display: 1024x600 ARGB8888, 50 Hz, LVGL direct rendering with I2D
- LVGL compiler configuration: `-O2`, LTO disabled

The changing upper-right text is the phone's AVRCP Now Playing Title. Some
source applications rewrite this title with lyric-like snippets during one
track. The product accepts and displays that source behavior as part of the
frozen visual baseline.

### SDK source-override layout

The product no longer keeps modified SDK sources in project-local copies that
mirror arbitrary SDK paths. The only project-owned SDK replacements now live
under `sdk_overrides/code` (plus the platform port replacements declared in the
same CMake manifest), and `sdk_overrides.cmake` is the single CMake wiring entry
for V0/V1. Header include ordering and required/active source replacements are
checked during configure; the legacy project-local `middleware/fb` duplicate and
the unused CMake/Kconfig/Markdown override copies were removed. The AIE
experiment tree was archived under
`<workspace>/Hermes/artifacts/g32s105-v159-lvgl-aie`. The SDK `components/`
checkout required by the current product configuration is also kept clean: the
product-owned BT/IMAF component files are mirrored under
`sdk_overrides/code/components/` and
replaced by target in `sdk_overrides.cmake`. The clean SDK and `components`
trees remain unchanged. See [AI_DEVELOPMENT_GUIDE.md](AI_DEVELOPMENT_GUIDE.md)
and [IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md), with English
equivalents alongside them.

The 2026-12-22 cleanup also removed the diagnostic-only `free` command
override, the `ring_buffer` peek extension, the batched cache-rectangle
extension, the behavior-equivalent TNPU priority copy, and a comment-only
Wi-Fi source copy. The BT audio sink now peeks through the public ring-buffer
structs and APIs; the display port now calls the public per-row cache-clean
API. The product `lv_conf.h` drops the unused `LV_USE_DRAW_G32S10_IPU` macro,
all built-in Montserrat font enables, and the unused Flex layout.
`LV_FONT_DEFAULT` is now `NULL`; every rendered label sets an explicit
file-loaded font. The override tree now contains 46 files under
`sdk_overrides/code`.

Project configuration is supplied by `config/*_defconfig`, the product
`Kconfig`, and `imde-extension.json`. The current SDK's SKW6621 option still
selects the A2DP Source example path and its MP3/IMAF decoder at Kconfig time;
the product runtime remains Sink-only, and pruning that upstream capability in
a future SDK update is tracked as follow-up work.

### v219 clock, media, and temperature layout

v219 uses the `hack_34` clock face at `x=442, y=519, w=140, h=32`.
The date/time baseline remains intact.

v218 makes three presentation corrections on top of that clock layout:

- the transport controls now use the accepted solid white glyphs
  `|◀`, `Ⅱ`/`▶`, and `▶|`; their 42 px touch boxes remain bound to AVRCP
  previous, toggle-play/pause, and next;
- the peak-power value moves from `y=486` to `y=492`;
- the front/rear tyre-temperature model starts at 26/27 C and is bounded at
  65/70 C. This replaces a model that could show 99 C under ordinary
  demonstration speeds.

v219 rebuilds the V0 telemetry producer and embeds that image into V1.
The production runtime has no permanent monitor, monitor timer, periodic
performance sampler, or `dashboard perf:` UART record. Pull-based shell
diagnostics remain available.

- Firmware:
  `build/releases/v219-tyre-temp-final-20261216/payload/g32s105-v219-tyre-temp-final.bin`
- Size: `6,336,260` bytes
- SHA-256:
  `d3308c02fc7cc71ee6b0014ee432f88b93155379267dd45715993eb89b35da38`
- V0 SHA-256:
  `5b5de0e5ed51662ea7ae00294134a4ffcea3a58d793761fa47f08532349e069b`
- Flash operation:
  `audit-v219-clean-current-20261216-20261216-050308`, succeeded.
- Final build:
  `build/v219-final/artifacts/spl_with_zero.bin`; V0 is in
  `build/v219-v0/artifacts/g32s10_v0.bin`.
- Completed clean override validation (temporary build directories were removed):
  the generated V0 matches the frozen V0 SHA-256
  exactly; the later component-override validation rebuilt every active V1
  override source from `sdk_overrides/code`, and the generated config keeps
  `CONFIG_DFS_ROOT_DEVICE_STUB=y` and disables RAMDISK; upstream SKW6621 currently still selects the A2DP Source capability as a known Kconfig/toolchain follow-up.
- Board captures confirm the left media control is `|◀`; front/rear tyre
  temperature changed from 99/99 C to moving samples of 65/55 C and 52/70 C.
  DPU underrun is zero and I2D errors are zero.

### v211 AVRCP track identity, progress, and duration (historical)

The media card uses this AVRCP transaction sequence:

```text
connection -> PLAY_STATUS retry -> NOW_PLAYING(all attributes)
           -> TRACK_CHANGED + PLAYBACK_STATUS_CHANGED subscriptions
           -> periodic PLAY_STATUS fallback
```

Verified on the v211 board image:

- `PLAY_STATUS` accepts `IMPLEMENTED_STABLE` (`ctype=0x0c`); the previous
  handler accepted only `ACCEPTED` and therefore left `status_known=0`.
- After `PAUSE`, the command completes and a delayed status refresh reports
  paused instead of immediately rereading stale target state.
- A successful NEXT command triggers a new NowPlaying query. The target
  accepts the `TRACK_CHANGED` subscription and emits `ctype=0x0d`
  notifications, each producing a fresh title query and complete Title,
  Artist, Album and SongLength responses. `PLAYBACK_STATUS_CHANGED` is also
  subscribed.
- `SongLength` is committed directly when received. A separate `PLAY_STATUS`
  zero/unavailable duration no longer erases the valid NowPlaying duration.
- Only a real `track_generation` change clears the previous progress and
  duration. An accepted local NEXT/PREVIOUS advances it once. A source-side
  `TRACK_CHANGED + CHANGED_STABLE` advances it only when the 8-byte Track UID
  differs; repeated notifications carrying the same UID do not reset timing.
  Title, Artist and Album refreshes leave playback timing untouched, and a
  repeated phone position sample cannot move the local progress pointer
  backward.
- The AVRCP state is authoritative once known; `streaming=1` is only a
  fallback while AVRCP status is still unavailable. This prevents a local
  A2DP drain from masking an explicit phone-side pause.

Observed v211 media state:

```text
repeated source notifications: stable generation, no reset
track uid=0000000000000000 changed=0 pos=11579 -> 22053 dur=200000
next accepted op=0x4b -> generation+1 pos=296 dur=233000
same track pos=10167 dur=233000 after further notification
```

Build/flash state:

- Source image:
  `build/v211-track-uid/artifacts/spl_with_zero.bin`
- Size: `6,362,404` bytes
- SHA-256:
  `d908463e30335349727560c7dc6242b0839fece82b4e316e53438e59f7fed0dd`
- Workbench operation
  `audit-v211-track-uid-final-20261216-031247` flashed the whole device image.
- Durable copy:
  `<workspace>/Hermes/artifacts/g32s105-v211-track-uid`
- Cold boot reached the splash, LVGL direct ARGB8888 display, GT9xx touch,
  V0 link, WIFIREADY, BTREADY, and `A2DP Sink ready`.
- A2DP selected 44.1 kHz stereo and delivered about 44-47 kHz PCM with zero
  drops, XRUNs, ring-full events, and decoder errors during this test.
- `display_diag` reported I2D errors `0` and DPU underrun `0`.
- The final connection accepted the first Track UID as a baseline without
  advancing or clearing playback position. Repeated notifications then kept
  the same generation while position advanced monotonically.
- The precompiled vendor AVRCP parser still declares text events as seven
  bytes while placing the UTF-8 payload after byte seven. The compatibility
  reader trusts the bounded, SDK-supplied field length. A matching vendor
  source rebuild remains the durable protocol fix.

### v198 playback state and Bluetooth indicator

The v198 working tree corrects two independent status defects:

- The media card now treats an active A2DP stream as authoritative for
  "正在播放"; a stale AVRCP STOPPED response can no longer leave real playback
  on "等待播放".
- The lower-right Bluetooth tell-tale starts hidden, appears from the live
  `bt.connected` state, and disappears on physical link loss. The earlier V0
  status bit was a constant simulation flag and is no longer used for this
  indicator.

The AVRCP metadata investigation found that the vendor BTstack object copies
the phone's Title/Artist values after the event header but declares the event
length as only seven bytes. The product callback now reads the SDK-populated
buffer using the field length instead of rejecting the otherwise valid value.
Physical title acceptance remains `VERIFY` because the phone must reconnect
through AVRCP after each flash.

The flashed v189 image changes only Bluetooth song-title presentation. It uses
the 20 px Latin/digit face as the primary title font and a generated 20 px
common-Chinese fallback, keeps a valid AVRCP title across transient empty
metadata replies, and uses a bounded end ellipsis for long titles. There is no
local lyric reader; album text, album artwork, audio buffering, Bluetooth
behavior, and the instrument data model remain separate.

- Image: `build/v189-title-only/artifacts/spl_with_zero.bin`, `6,361,412`
  bytes, SHA-256
  `31e07c4ba3270848588e8322a3758644c420c7cec11dfef791d237a6f67397f2`.
- V1 payload: `6,328,644` bytes, SHA-256
  `0dd593cd9913d2ea6c267c0b55d8e62feeb88e779cde46c2769aaf97b9bbfd1a`.
- Embedded V0 is rebuilt in v219, SHA-256
  `5b5de0e5ed51662ea7ae00294134a4ffcea3a58d793761fa47f08532349e069b`.
- Workbench operation `audit-v189-title-only-final2-20261215-124838` flashed
  successfully and cold-booted with the 1080 MHz SPL. Bluetooth reached
  `WIFIREADY`, `BTREADY`, `A2DP Sink ready`, `enabled=1`, and
  `discoverable=1`; the runtime heap reported 25.8 MiB capacity, 5.7 MiB used,
  and 20.0 MiB free.
- The framebuffer title-region capture is
  `<workspace>/Hermes/artifacts/G32S105_v189_title_region_final.png`, SHA-256
  `5eb6ca0f9c1d99859baf40b7310476d8da49ec4c96bf5bb3f73a0a908f45f6e0`.
  The placeholder title is fully legible and uses the intended title slot.
- Physical phone-title and long-title acceptance remains `VERIFY` because no
  phone was connected during the post-flash check.
- Durable copy:
  `<workspace>/Hermes/artifacts/g32s105-v189-title-only-final/`.

### v188 low-noise build and conditional ABS/TC indicators

This is historical v188 behavior. It kept the on-screen development monitor,
refreshed it every two seconds, emitted the full serial performance record once
per minute, suppressed periodic I2D INFO rows, and switched SDK logging to
warnings after initialization. The current production image supersedes that
monitor path; `G32S105_LOW_NOISE` now retains only routine log suppression.

The replacement background has no baked ABS/TC glyphs. The masks remain hidden
in normal operation and appear only for an ABS fault or during the existing
deceleration alternation. The original bright `#ffb21f` tint and full opacity
are retained so the indicators match the earlier behavior.

- Image:
  `build/v188-abs-tc-fixed/artifacts/spl_with_zero.bin`,
  `5,965,220`
  bytes, SHA-256
  `e1e8431bc06fa9eb09e1b0fb1df05d3be73d7070972b530f45500f2ccafd5852`.
- V0 is the v219 image, SHA-256
  `5b5de0e5ed51662ea7ae00294134a4ffcea3a58d793761fa47f08532349e069b`.
- Workbench operation
  `audit-v188-abs-tc-fixed-20261215-101124` flashed
  successfully and cold-booted. The normal-state framebuffer capture shows
  both ABS/TC glyphs absent as requested. The normal-mode serial output no
  longer contains routine dashboard INFO lines. A manual deceleration trigger
  produced a framebuffer capture of the bright ABS glyph, confirming that
  10 ms telemetry updates no longer overwrite the 250 ms alternation.

### Historical build retention

The SDK build tree was reduced from approximately 13 GB to 2.9 GB. Builds
predating v120 were removed. For v128-v177, the reconstructible CMake objects,
static libraries, dependency databases, ELF and map files were removed after
retaining each version's `CMakeCache.txt`, final `.bin` artifacts, and
`minified/ARTIFACTS.json` hash record. v183-v186 remain complete. Published
v126/v127 release archives were reduced to compact payload/source/acceptance
packages. Durable run evidence under `<workspace>/Hermes/artifacts` remains.

### v183 red-motif background replacement

The 2026-12-15 supplied 1024x600 `表底.png` is now the single immutable
background source. The firmware C descriptor, the exact `B,G,R,A` payload,
and the `/data` `background.bin` plus preview were regenerated from that image:

- Runtime PNG:
  `src/app/ldash/assets/dashboard-static-runtime-1024x600.png`.
- Firmware C:
  `src/ui/dashboard_bg_1024x600_argb8888.c`.
- `/data` fallback source:
  `data/RAS/theme-default/background.bin`.
- Preview:
  `data/RAS/theme-default/preview/preview.jpg`.
- Full firmware:
  `build/v183-background-red-motif/artifacts/spl_with_zero.bin`, `5,965,060`
  bytes, SHA-256
  `1afbc61cfe6228413331941463ff5b62bdbd55c812f5e4eb18b80d8f5ff5f716`.
- Durable copy:
  `<workspace>/Hermes/artifacts/g32s105-v183-background-red-motif/`.
- Workbench operation
  `audit-v183-background-red-motif-20261215-094151` flashed successfully and
  the board cold-booted. The user visually accepted the displayed background.

The source PNG, decoded runtime image, all 2,457,600 firmware pixels, and the
2,457,600-byte `/data` payload match. The fixed speed and power centers remain
`(512,286)` and `(184,205)`. Board cold boot, framebuffer pixel checks, and
the user's visual alignment check passed. Long-duration display/audio/Bluetooth
coexistence remains covered by the existing `VERIFY` matrix.

### v182 Christmas bidirectional value fix (historical)

The v178 Christmas generator used a one-sided random target step whose range
was `[-step, 0]`. Speed and power therefore drifted monotonically toward zero
and became permanently stationary after reaching that bound. v182 replaces it
with a symmetric `[-step, +step]` sample and clamps the initial speed and
power before Q8 conversion. This eliminates the absorbing zero state and the
negative-power initialization edge.

Build:

- V1:
  the archived v182 evidence directory `archived historical v182 release evidence`,
  `5,965,060` bytes, SHA-256
  `1901bef13380f2515f23e9dc19c9accc276050d42c272bca3855eb3d09745cc3`.
- V0:
  the archived v182 V0 image,
  `35,896` bytes, SHA-256
  `311f70339787757f0fedfb534bd87f06fbadbf9071c019430c65e6d8e6192008`.
  ELF totals are `text=35,008`, `data=888`, `bss=26,808`.
- Durable copies and two arc captures:
  `<workspace>/Hermes/artifacts/g32s105-v182-christmas-bidirectional/`.
- The V1 image contains the exact V0 byte sequence once at offset `0x1aa224`.
- Workbench operation
  `audit-v182-christmas-bidirectional-final-20261215-093627` succeeded.

Physical evidence:

- Six consecutive `display_needle` reads produced changing pointer bounding
  boxes from `437..669` through `608..669`, proving the central gauge moved.
- Twenty captures of the live-power label at `(132,185,104,32)` contained 19
  distinct frames.
- Two captures of the upper power arc changed 734 pixels in a `86x12` area.
- A normal-mode sample retained `source=V0 fresh=1`, `v0_fps=49`,
  `content_fps=48`, zero I2D errors, and zero DPU underruns.
- Final visual smoothness and long-duration touch/Bluetooth coexistence remain
  `VERIFY`. The final image removes the temporary `christmas_toggle` serial
  injection command, so the center-top touch control is the product entry
  path.

### v178 V0 trim and Christmas-mode hardware check

The center-top `圣诞树模式` control is a latching touch button. Pressing it
sends a small V1-to-V0 control message. While latched:

- V0 replaces the published speed, power, observed peak and top speed,
  average speed, odometer, range, voltage, state of charge, tyre pressure,
  and tyre temperature with fast random values;
- turn/warning-derived tell-tales, ABS/off, tyre, battery, low beam, front
  fog, rear fog, engine, motorcycle, and Bluetooth flags use independent
  180-700 ms holds instead of changing as one group;
- the presentation values use V0-authored cubic smoothstep segments. Each
  segment has explicit start and target values; speed and power complete a
  segment in about 140-500 ms, while cumulative/conservative values move more
  slowly. The full 50 Hz stream remains continuous;
- the underlying physical model continues stepping in V0, so releasing the
  button restores that model with its battery, distance, and history intact;
- random turn flags are suppressed from the local turn-audio service, while
  Bluetooth A2DP/AVRCP and the music UI continue on their independent path.

The UI button uses a red filled state when active and a muted gray state after
the next V0 sample confirms it has returned to normal simulation. The supplied
music placeholder is transparent and generated in the target's BGRA byte
order.

Build image:
`<SDK>/proj/build/v178-christmas-cubic-ui/artifacts/spl_with_zero.bin`

- Size: `5,964,964` bytes
- SHA-256:
  `e21dcb319c6d9df5302359c5256e570f8e2d68fdfa48c5b4eaa11f218f27fb6f`
- Durable copy:
  `<workspace>/Hermes/artifacts/g32s105-v178-christmas-cubic/spl_with_zero.bin`
- V0:
  `build/v178-christmas-cubic-v0/artifacts/g32s10_v0.bin`, `35,804` bytes,
  SHA-256
  `5e4f7517638f0d80d2372734df46b636d910878176deefbe87c4176d741fe831`.
  Durable copy:
  `<workspace>/Hermes/artifacts/g32s105-v178-christmas-cubic/g32s10_v0.bin`.
  The V0 image contains `text=34,916`, `data=888`, and `bss=26,804` bytes.
  Console, UART, shell, periodic IMU text logging, and the debug formatter are
  absent. The configured 8 KiB user stack, 4 KiB IRQ stack, 4 KiB uncached IPC
  area, and 4 KiB user heap all fit.
- The V1 image contains this exact V0 byte sequence once at offset `0x1a2224`.
  The generated `.incbin` points to the v178 V0 artifact.
- Workbench operation
  `audit-v178-christmas-cubic-20261215-091045` flashed successfully and
  cold booted. The V1 log reports the V0 marker, dashboard/touch ready,
  `source=V0 fresh=1`, `v0_fps=49-50`, I2D errors zero, and DPU underruns zero.
  A 150-second run retained 48-49 content FPS with a 44 FPS observed minimum;
  a later `display_diag` read `underrun=0` and `I2D errors=0`.
- The earlier v175 image supplied the two touch-driven Christmas requests and
  a framebuffer capture that proved the low-beam glyph was green. v178 changes
  only the V0-authored value/lamp dynamics. Final visual smoothness, button
  color, physical model restoration, and Bluetooth coexistence remain
  `VERIFY`.

### v171 music player visual and timing iteration

The active media region is a transparent fixed grid at `(684,104)`,
`316x222`. It uses a `92x92` cover slot, a 20 px title face with a
14 px CJK fallback, a 14 px DejaVu/CJK metadata face, a full-width progress
rail, per-second elapsed/remaining labels, and three 42 px transport targets
in a dedicated row below the timeline. The grid does not reflow when
metadata or connection state changes.

The image fixes the former transport-row error that placed the controls over
the cover. It also makes the remaining-time label advance every second and
adds the complete media region capture diagnostic.

The local playback clock now:

- preserves a stable phone playback state across a transient unknown status;
- treats a repeated AVRCP zero as non-authoritative once playback has a
  running clock;
- resynchronizes only when a nonzero absolute position differs materially
  from the prediction;
- resets on a confirmed metadata track identity change;
- freezes on pause/stop and resumes from the frozen position;
- uses the interpolated position only for the progress rail and media clock.

Build image:
`<SDK>/proj/build/v171-media-ui/artifacts/spl_with_zero.bin`

- Workbench operation
  `audit-v171-media-ui-release-20261215-070243` succeeded.
- The displayed v171 release before the final capture-only diagnostic
  adjustment reports 48-49 content FPS in normal motion, zero I2D errors,
  zero DPU underruns, and fresh V0 data.
- This historical v171 capture did not complete a physical media-region
  screenshot because the terminal channel reset during capture. The later
  v213 board image was the historical visual baseline; v219 remains the frozen visual baseline with the current 2026-12-22 service/image fixes layered on it.
- An iPhone that reports `position=0` and `duration=0` can still advance
  elapsed time and progress from the local clock. A numeric remaining time is
  shown only when the phone supplies a valid duration.

### v167 dual-phone Bluetooth freeze

v167 was the dual-phone Bluetooth freeze. It keeps the v161 PWMA recovery work and
the phone-tested v165/v166 A2DP lifecycle, then removes the final dormant
idle-retirement bookkeeping:

- SBC advertises 16/44.1/48 kHz with mono, stereo, and joint-stereo modes.
  The default configuration is 44.1 kHz joint stereo. This restores the
  `3F FD` capability byte used by the phone-tested v160 path; v162's
  `48 kHz mono only` mask (`18 FD`) caused a source that previously selected
  44.1 kHz stereo to leave AVDTP without configuring a codec.
- The Sink issues one AVDTP request only after classic security reaches
  `LEVEL_2`. The product service no longer waits indefinitely for a phone
  that does not open signaling itself.
- The local four-second AVDTP fallback and its forced `avdtp_disconnect()`
  have been removed. A slow phone negotiation is now allowed to finish.
- Classic device discovery identifies the Sink as Audio + Rendering,
  Audio/Video major, Loudspeaker minor (`0x240414`). The Capturing bit is
  absent.
- The A2DP SDP record uses the runtime product name `IMSPEED`, the Audio Sink
  UUID, and the Speaker feature bit.
- The front-end handoff is 1 s, while the Player starts at 120 ms and
  resumes at 80 ms. This absorbs an asynchronous Player retirement after a
  phone pause/resume without turning the extra capacity into first-packet
  latency.
- A transient handoff gap no longer initiates automatic Player retirement.
  A2DP pause/resume and explicit STOP/CLOSE own that lifecycle; Player faults
  retain their fault-driven recovery path.

Image:
`<SDK>/proj/build/releases/v167-dual-phone-frozen/payload/g32s105-v167-dual-phone-frozen.bin`

- Size: `5,925,156` bytes
- SHA-256:
  `8640fd15850a9eeec856a9e7943d0fa490f69da5f9369e299ab15fb5121a2300`
- Workbench operation
  `audit-v167-speaker-sink-20261215-045618` succeeded.
- Cold boot reached splash, dashboard/touch, V0, SD, WIFIREADY, BTREADY, and
  `IMSPEED A2DP Sink ready`.

Dual-phone acceptance:

- iPhone (`5C:1D:D9:8A:01:F0`, Apple): security `LEVEL_2`, AVDTP, AVRCP,
  44.1 kHz stereo streaming, pause/resume, explicit disconnect, and
  reconnect.
- vivo Android (`DC:2D:04:CF:74:68`): fresh pairing, security `LEVEL_2`,
  AVDTP, AVRCP, 44.1 kHz stereo streaming, pause/resume, and track controls.
  The active run passed 8,000 A2DP SBC media packets with `dropped=0`,
  `xruns=0`, and `errors=0`.
- Both phones use standard SBC. AAC, aptX, and LDAC are not advertised.
- One Source phone is supported at a time.

v165 is the immediately preceding phone-verified handoff:

- Size: `5,925,508` bytes
- SHA-256:
  `02e25c8c62bf2788052971d8cc3ebd7d10fe09ccdfa31bcbc66f46792a43b967`
- Workbench operation
  `audit-v165-speaker-sink-20261215-044156` succeeded.
- A physical phone reconnect reached `pairing/security complete level=2`,
  `signaling connected`, `SBC configured 44100 Hz 2 ch block=16 subband=8
  bitpool=53`, and `stream open state=0x00`.
- `bt status` then reported `state=streaming`, `connected=1`,
  `streaming=1`, and `rate=44100 ch=2`. After more than 2,000 media packets,
  `dropped=0`, `xruns=0`, and `errors=0`.
- A forced disconnect returned the product to `idle / discoverable=1`; a
  reconnect repeated codec configuration and streaming. AVRCP pause/resume
  also received successful remote responses and restarted the media stream.
- Reconnect/resume added `dropped=18432`, `xruns=0` at the front-end queue and
  then stopped increasing. v166/v167 address this startup-only loss.
- The stable artifact copy is
  `<workspace>/Hermes/artifacts/G32S105_v167_speaker_sink/spl_with_zero.bin`.
  The v165 predecessor copy is
  `<workspace>/Hermes/artifacts/G32S105_v165_speaker_sink/spl_with_zero.bin`.

Fresh pairing with a phone that still stored an old board identity remains a
one-time manual phone-side operation. The board can connect, negotiate audio,
and stream with its current cached bond; phone visibility in the media-output
list must be checked after removing the stale phone entry and pairing
`IMSPEED` again. The phone address observed in the successful run,
`5C:1D:D9:8A:01:F0`, has an Apple, Inc. vendor prefix, so the protocol and UI
behaviour above were verified with iOS.

### v161 audio pipeline

The v161 baseline kept the v159 LVGL AIE128 display path and replaced the
fragile A2DP/PWMA timing assumptions:

- PWMA steady-state prefill is now five 20 ms periods (100 ms) instead of
  three periods (60 ms). The ring remains 200 ms, ten periods.
- The mixed output thread runs at high RTOS priority so synchronous UI/UART
  work cannot preempt the 20 ms audio cadence indefinitely.
- A source gap shorter than 100 ms writes silence through the live mixer
  backend. This avoids a drain, close, prefill, and reopen for a transient
  A2DP scheduling gap.
- The A2DP handoff ring is 500 ms and one write has a single 40 ms total
  deadline. The old five nested waits could occupy the worker for about
  250 ms.
- A Player `BAD_STATE`/`NOT_FOUND` now requests retirement without clearing
  the handle prematurely, fixing a permanent playback freeze path.
- Historical v161 behaviour restricted SBC capabilities to 48 kHz mono. v165
  supersedes it after the physical failure showed that the source selected
  44.1 kHz stereo; the product port now owns the downmix and sample-rate
  conversion.
- Historical v161 kept the on-screen monitor live and emitted its synchronous
  serial snapshot every 15 seconds. That monitor and periodic record are
  removed from the current production image.
- `im_af device` XRUN diagnostics now include software queue frames,
  hardware frame position, stream generation/state, and the active thread.

Image:
`<SDK>/proj/build/v161-audio-pipeline/artifacts/spl_with_zero.bin`

- Size: `5,925,636` bytes
- SHA-256:
  `fb8aefe846aac598a27bce8d16883c6b065a222b4d397a34a29a06c818672287`
- Workbench operation
  `audit-v161-audio-pipeline-20261215-041148` succeeded.
- The image cold-booted through splash, touch, V0, SD, WIFIREADY, BTREADY,
  and `IMSPEED A2DP Sink ready`.
- A subsequent 210-second run retained 47-50 FPS, about 20-42% CPU, zero I2D
  errors, zero DPU underruns, `EODw=0`, and no PWMA XRUN. This verifies the
  idle/display/turn-effect coexistence after the timing changes.
- Phone audio has not yet been re-tested on v161 because the peer remained
  disconnected (`peer=(none)`). A2DP/AVRCP/PWMA playback and zero-XRUN
  acceptance remain `VERIFY`.

### v162 Sink handoff

During the v161 phone reconnect test, the remote phone completed an ACL
connection but released it after about three seconds with HCI reason `0x14`,
before a GAP security-level event reached the product service. Source review
also found that the service performed Sink AVDTP initiation only through the
Source branch of its event worker. v162 moves an explicit Sink request onto
the Sink path and re-samples the security event after link handling, avoiding
an event that arrives while the worker is processing `LINK_UP`.

v162 image:
`<SDK>/proj/build/v162-audio-sink-handoff/artifacts/spl_with_zero.bin`

- Size: `5,926,084` bytes
- SHA-256:
  `5529d8ba156f5da4154e4f40ae36f3deea2725c95df518f8c8fbd6c1387df83f`
- Workbench operation
  `audit-v162-audio-sink-handoff-r2-20261215-042614` succeeded.
- Cold boot reached splash, dashboard/touch, V0, SD, WIFIREADY, BTREADY, and
  `IMSPEED A2DP Sink ready`; display held 49-50 FPS with zero I2D errors,
  DPU underruns, or PWMA XRUN.
- An active reconnect request again reached `ACL connected`, after which the
  phone initiated `ACL disconnected reason=0x14`. No security event reached
  the board, so v162 could not open AVDTP in that run. Manual phone-side
  connection or removal of a stale phone bond remains the physical gate.

The previous phone-tested image remains v157. It combines the event-owned
discoverable recovery from v156 with explicit Sink-side AVDTP initiation after
classic security reaches `LEVEL_2`. The real phone test advanced beyond ACL and
security to `signaling connected cid=0x0001`, `AVRCP connected`, and
`bt_media: connected=1 avrcp=1 input=1`. Audio streaming remains the next
physical check while the phone is actually playing media.

The historical v145 release-candidate image combines the Bluetooth media
service, MPU6050 automatic-turn source, accepted transparent media area, and
the AVRCP transport-control transaction fix. Workbench audit
`audit-v145-release-final-20261214-131725` succeeded.

- Build:
  `<SDK>/proj/build/v145-avrcp-control/artifacts/spl_with_zero.bin`
- Size: `5,897,380` bytes
- SHA-256:
  `a275a244f57f55332bb136cbcca3753e03483c4660012b0e7c87e820324b459e`
- V0 build:
  `<SDK>/proj/build/v144-bt-imu/artifacts/g32s10_v0.bin`
- V0 size and SHA-256: `34,212` bytes,
  `a169696009a68d201da2d928fd70bf7ae66ece2692ec473ec582b68762bae395`
- V0 ELF sections: `.text=33,332`, `.data=880`, `.bss=5,344` bytes. The
  remaining SRAM allocation is the IRQ stack (`4,096`), user stack (`10,240`),
  uncached memory (`4,096`), retention-stub stack (`12`), and user heap
  (`4,096`).
- The on-board perf records in this audit show 48-49 content FPS, about
  31-51% CPU during the concurrent boot/radio interval and 31-43% after it
  settles, zero I2D errors, zero DPU underruns, fresh V0 data, and `EODw=0`.
- A stationary watch lasting almost five minutes (about `297 s`, sample
  `14,751`) still reports `h=1`, `cal=200/200`, `err=0`, `turn=0`, `cand=0`; the display remains
  49 FPS at 35% CPU with zero I2D errors and DPU underruns.
- The final image `free -h` reports 25.9 MiB heap capacity, 5.7 MiB used,
  and 20.1 MiB free after Bluetooth, media, audio, SD, and dashboard startup.
- A PCM frame-rate counter is present in the Bluetooth status path for the
  next phone-stream test. The audit capture does not contain a paired A2DP
  phone-stream result, so no PCM continuity or audible-quality claim is made.
- The MPU6050 is live on software I2C using PA00 as SCL and PA01 as SDA.
  Diagnostics report address/ID `0x68`, `h=1`, calibration `200/200`,
  `axis=z`, and a continuing sample count with `err=0`.
- The final image reports rest values of about `rx10=-41`, `ry10=-35`,
  `rz10=-15`, and `bias10=-14` on the selected Z axis, with `turn=0`,
  `cand=0`, and `corr10=0`. Earlier boot samples used `bias10=-15`; the
  one-count change is normal stationary calibration variation. The unselected
  axes are diagnostic only and are never summed into the selected Z yaw rate.
- Captured status words are `0xa0c` and `0xb0c`. The common set bits are 2, 3,
  9, and 11: `BT`, `GPS`, `VALID`, and `IMU_VALID`. `IMU_FAULT` (bit 13) and
  both turn bits are clear. `0xb0c` additionally sets bit 8 `WARNING`.
- `bt_media` is now a compact shell diagnostic for the complete phone path:
  A2DP counters, PCM fps, drops/xruns, AVRCP status/playback, position,
  duration, metadata, title, and artist. At the flashed audit start it reports
  `bt=1 lifecycle=2 connected=0 streaming=0 avrcp=0 pkt=0 pcm=0 fps=0`.
  The current release image and this command were rechecked after the final
  flash with the same disconnected baseline.
- v145 adds an actual transport-control acceptance path. `bt_control
  <prev|toggle|next>` exercises the same product service as the touchscreen,
  while `bt_media` reports enqueue, sent, accepted, rejected, busy, and timeout
  counts plus the operation sequence and matching phone response.
- The AVRCP controller channel now enables transport controls immediately after
  connection. Optional play-status or metadata replies no longer block the
  keys. One shared in-flight transaction owns the remote round trip; a second
  click returns busy instead of silently overlapping. The Host keeps the slot
  until the matching `OPERATION_COMPLETE`; a rejected or timed-out operation
  releases it without automatic replay, so a delayed next/previous command
  cannot skip twice.
- When playback status is unknown, toggle waits for a bounded fresh status
  update and falls back to an actual AVRCP `PLAY` rather than assuming the
  local icon state is correct.
- A separate post-flash check at about 118 seconds kept MPU `h=1 err=0`,
  49 FPS, 33% CPU, zero I2D errors, and zero underruns.
- Durable resting-layout preview:
  `<workspace>/Hermes/artifacts/G32S105_v144_media_preview.png`
  (1024x600, SHA-256
  `1c2f34edea3756b4157178ee7c870e91f773991e85051ea4f943db575c414595`).
- Physical left/right rotation has not yet been performed by the user.
  Automatic turn recognition, side sign, blink/audio behavior, and release
  remain `VERIFY / 待验证`.

The proven Bluetooth baseline remains v135:

- Build:
  `<SDK>/proj/build/v135-power-seq/artifacts/spl_with_zero.bin`
- Size: `5,713,924` bytes
- SHA-256:
  `efff4a95f83108fcfed040069bbdb13fc87589b9667f30956674c5a7af0edf0d`
- Workbench operation `burn-v135-power-seq` succeeded.
- Cold boot powered the radio through PD02 and PD01, enumerated
  `vendor=0x1ffe device=0x6621` on MSC1, downloaded the controller image,
  received `WIFIREADY` and `BTREADY`, and reached
  `BT: IMSPEED A2DP Sink ready` and `BT: enabled`.
- `bt status` reports `backend=skw6621 state=idle enabled=1
  discoverable=1`, with no peer yet.
- A dashboard sample with the radio enabled remained at 49 FPS and 35% CPU,
  with zero I2D errors and zero DPU underruns.
- Physical phone pairing, A2DP stream establishment, and speaker playback
  remain `VERIFY / 待验证`.

The protected release image remains v126:

- Flashed and cold-boot verified:
  `<workspace>/Hermes/artifacts/G32S105_opt_v126_audio_service/spl_with_zero.bin`
- Size: `3,472,608` bytes
- SHA-256:
  `1ab4ea2f4623e7d9cb5fd6afceb24795f03b43c28768ced7057ca0ca1be0be96`
- The image adds the product audio service, SD-backed opening/turn PCM,
  stream lifecycle cleanup, and a mixer write timeout that spans two output
  periods.
- Cold boot reached the dashboard with touch ready and decoded 132/168 splash
  frames in 2.995 s. The opening sound stream was requested before the first
  decoded frame and closed at EOS.
- Repeated left/right turns each produced one stream, nine ticks from 0 through
  2800 ms, and one normal stream stop. No PWMA write wait/Xrun occurred.
- Samples through about 240 seconds generally had p50 48-49 FPS; active
  windows were 47-49 FPS, with a 41 FPS high-damage power-ramp sample. I2D
  errors, true DPU EOD wait, and DPU underruns stayed zero.
- The final continuous-driving visual and audible acceptance remains
  `VERIFY / 待验证`.


The v114 performance image remains retained as evidence:

- `<workspace>/Hermes/artifacts/G32S105_opt_v114_perf_final/spl_with_zero.bin`
- Size: `5,292,684` bytes
- SHA-256:
  `1de5ea25a8b8f2489927660d4e3da656001b2211e6714ed5a000b45cc5f99c6f`
- V1 payload SHA-256:
  `de2b8d6d92383efd1a2f0a9ed84dcc0daf75bc2f2aba9cff7012baccebd27779`
- V0 payload SHA-256:
  `cac48b70683522233e9618bbffb58c95b2b91d11ca2b5f43ce650540eaf767a6`

The previous v104 image remains retained as the prior stable baseline:

- Flashed and cold-boot verified v104 50 Hz candidate:
  `<workspace>/Hermes/artifacts/G32S105_opt_v104_50hz_final/spl_with_zero.bin`
- Size: `5,292,284` bytes
- SHA-256:
  `0758f2dc38aaa9f90625196b6037371db4b0d12393f942c40bf11cada39b84ca`
- Embedded V1 payload SHA-256:
  `dcb7557aa8b78b5b91b1d08895d2ca03f61fc4b2e60a5fef27d2d18558f5bde8`
- Embedded V0 payload SHA-256:
  `b204abcca39b21bd501e7d14351836491edcedd81f1056c31ff8c34354637952`
- Flash result: Workbench watch operation
  `g32s105_opt_v104_50hz_final_flash` succeeded.
- Cold boot: 1100 MHz, PSRAM initialized, splash completed, DPU and GT9xx
  touch ready, and V0 telemetry live.
- Splash stack high-water mark: `11,800` bytes free.
- ELF budget: text 4.98 MiB, data 36.22 KiB, user heap 26.93 MiB.
- Durable build, serial, performance, diagnostic, and SHA evidence:
  `<workspace>/Hermes/artifacts/G32S105_opt_v104_50hz_final/`
- Previous verified v94 evidence remains available at:
  `<workspace>/Hermes/artifacts/G32S105_opt_v94_final/`.
- Previous verified v93 evidence remains available at:
  `<workspace>/Hermes/artifacts/G32S105_opt_v93/`.

v114 remains the retained long-running display baseline. Later source includes
the map removal, ABS/TC, 36 x 36 masks, audio service, Bluetooth media service,
MPU6050 adapter, and v144 media presentation. Their combined physical
acceptance follows the status attached to each item below.

## Implemented dashboard

The product is a single 1024x600 instrument screen using LVGL 9.5.

- The main background is one immutable ARGB8888 image.
- The central speedometer, power indicator, needle, labels, and warning lamps
  are separate LVGL layers.
- The screen uses the IMSPEED visual treatment and the NinebotDash-derived
  cockpit reference. The legacy NinebotDash cockpit source assets have been
  archived outside the product tree and are not part of the product source
  baseline.
- The production runtime no longer creates the development monitor.
- Dynamic vehicle values and the clock come from V0 over IPC.
- Before the first fresh V0 sample, live fields show explicit placeholders.
  Temperature digits are hidden rather than shown as a false `00`.
- The dashboard keeps ARGB8888 output so translucent cards, shadows,
  gradients, and antialiased edges retain real alpha.
- The map is deferred and is not created by the current dashboard runtime.
  Its source and generated assets have been archived outside the product tree;
  the current firmware neither links nor updates map content.
- The current Bluetooth media area is a transparent fixed grid at
  `(684,104)`, `316x222`. It keeps status, cover, title, artist, spectrum,
  timeline, and controls in fixed slots. Real AVRCP metadata replaces the
  placeholders without moving the layout.

The intended core instrument content is:

- Center speedometer: 0-80 km/h, with the 60-80 km/h region in red.
- Left live-power dial with a 3500 W maximum.
- Speed, power, observed top speed, average speed, odometer, battery
  percentage, voltage, range, observed peak power, tyre pressure, and tyre
  temperature.
- Center time and the bottom status-icon strip.

The source in the current build contains those layers. Their final physical
alignment, icon set, typography, and real-panel color remain under visual
acceptance.

The central instrument currently shows speed, power, top speed, average
speed, odometer, battery percentage, pack voltage, estimated range, peak
power, tyre pressure, and tyre temperature. The needle uses the supplied
cropped needle asset.

## V0 data model

V0 is a bare-metal producer in 64 KiB SRAM. V1 is the FreeRTOS/LVGL consumer.
Each 50 Hz sample is a 64-byte IPC message for the current demonstration.
This rate is a measured performance hypothesis, not a permanent protocol
requirement. The long-term plan keeps fast state near 40 Hz and adds V1
presentation interpolation.

The v94 audit fixes are present in the flashed final image:

- Tyre temperature is carried as integer degrees Celsius. The invalid-value
  sentinel maps to a hidden placeholder.
- Range consumption now uses energy and distance measured over the same
  interval instead of mixing boot energy with a pre-existing trip distance.
- `status_flags` is 16-bit, so warning bit 8 and newer VALID/STALE bits survive
  the V0-to-V1 round trip. The telemetry layout remains exactly 64 bytes.
- V0 publishes the lamp state and local `turn_phase_ms` from the same sample.
  Empty phases use `UINT16_MAX`; zero is a valid first turn phase.
- V1 applies sequence zero through a separate `has_applied_sequence` flag and
  applies the latest cached snapshot after reconnect without replaying a
  missed transient.
- Before the first fresh V0 sample, the instrument is in the explicit `WAIT`
  state. Live values use `--`, the clock uses `--:--`, and temperature digits
  are hidden instead of displaying fabricated running data.
- After 400 ms without a fresh sample, the V1 data consumer enters `STALE`.
  Continuous values freeze at the last valid sample, and turn and warning
  transients stop. There is no current map object or map pose to cancel or
  reset. Reconnect resumes from the latest V0 snapshot without replaying
  missed turns or warnings.

Implemented coupling includes:

- Power demand drives acceleration and deceleration.
- Speed integrates into distance and odometer.
- Maximum speed and peak power retain observed maxima.
- Battery energy responds to drive and regeneration power.
- State of charge feeds pack voltage, range, and low-battery state.
- Average speed is derived from moved distance and moving time.
- Tyre temperature and pressure vary with load.
- Time of day advances from device uptime.
- The V1 data state distinguishes fresh V0 data from `WAIT` and `STALE`.

V0 is the only runtime data source. There is no independent V1 fallback
simulation.

## Turn-signal behavior and deferred map work

The turn indicators belong to the instrument and remain active independently
of the deferred map.

The map is `DEFERRED`. The user found the current visual result inadequate for
the product interface. The current dashboard therefore does not create a map
object, does not include map rendering or pose assets in CMake, and makes no
active map pose update or orientation call. The former map source, generated
assets and tools have been archived outside the product tree. They are not
part of the product source baseline and must not be treated as current runtime
behavior or as validated product functionality.

The SDK still contains no reusable map, tile, vector-map, Skia, WebView, or
MapLibre Native renderer for this target. A future attempt should begin from a
new product decision and a coordinate-backed rendering design; the deferred
card implementation is only prior art.

Turn-state ownership remains in V0. The v144 V0 build polls an MPU6050
through a GPIO bit-banged software I2C path on PA00/PA01 at 50 Hz and feeds the selected Z-axis
yaw rate into the same V0 turn state used by presentation. The 64-byte sample
still carries the turn flags and `turn_phase_ms`; the deferred map does not
consume the phase.

- Device detection succeeds at primary address `0x68`, and `WHO_AM_I` returns
  `0x68`. Startup calibration collects 200 samples. The software path runs at
  100 kHz and configures the sensor at ±500 deg/s with the 42 Hz DLPF. The
  retained enter and release thresholds are 12 and 5 deg/s, with a 2 deg/s
  deadband and 8-sample low-pass filter. Confirmation and release are 400 and
  600 ms.
- The resting board reports `h=1`, `cal=200/200`, `err=0`, and continuing
  samples. Recent raw Z-axis values, in tenths of a degree per second, are
  about `-8`, `-16`, `-16`, and `-15`; the startup integer average leaves
  `bias10=-15`. Their difference is below the retained 2 dps deadband, so the
  corrected/filtered rate is 0, with `turn=0` and `cand=0`.
- The old 12/24-second synthetic schedule remains as disabled source under
  `if (0U && ...)`. It is not the source of the captured v144 production
  state.
- A physical left/right rotation is still required to prove that the observed
  Z-axis movement crosses the threshold, maps to the correct side, advances
  the authoritative V0 flags, blinks the correct lamp, drives the same turn
  phase audio, and releases. This whole chain is `VERIFY / 待验证`; a
  stationary `IMU_VALID` bit does not complete it.
- Any active turn signal owns both dynamic edge zones. The corresponding
  green lamp blinks at approximately 350 ms intervals while the opposite side
  stays dark, and both left and right red high-speed edge pulses remain off
  for the full turn interval.
- V0 owns the authoritative turn state and duration. V1 never restarts or
  extends a turn from a private vehicle-state simulation.
- The central speedometer's fixed 60-80 km/h red sector is static artwork and
  is unaffected by turn signals. A turn suppresses only the left and right
  dynamic red edge warnings.
- The deferred map implementation formerly consisted of `dashboard_map.c/.h`,
  the AMap base bitmap, six baked turn views, and their generators. Those
  legacy files are now in the external archive and are absent from the product
  tree; they are neither compiled nor displayed.

The archived map prototype used a `(704, 68, 304, 224)` card. Its dark
road/lane base and six turn views were generated by external scripts that
were removed with the retired project `tools/` directory; no generator script
remains in the product tree. The planned central viewport, V0
map pose, distance-driven camera movement, and fixed-center vehicle marker
were not implemented before the map was paused. The known uncovered-corner
issue in the 12/18-degree prototype can be reviewed only if the map returns
to active scope; see `TECHNICAL_PLAN.md`.

## Display and acceleration path

- LVGL renders directly into two DPU-owned ARGB8888 frames.
- Both frames are 1024x600 with a 4096-byte stride, totaling 4.69 MiB.
- No third full-screen framebuffer is allocated.
- I2D performs damage-area DIRECT copy/synchronization.
- LVGL DIRECT uses the producer-clean fast path: after every dirty area for a
  frame has been cache-cleaned, presentation passes the one-shot
  `FB_PAN_FLAG_INTERNAL_FRAME_CLEAN` hint. The DPU backend skips its duplicate
  full-frame sweep only for a clean internal frame that matches the hint.
- The full-frame backend sweep remains the fallback whenever the hint is absent
  or cannot be proven, including external/user memory, non-memory producers,
  first-frame maintenance, splash output, scroll shifts, and other uncertain
  paths.
- I2D read outstanding is limited to 1 to protect scanout. This is a
  conservative stability setting for the current shared PSRAM channel, not
  the SDK's general throughput recommendation.
- V0 waits on its CLINT one-shot deadline and enters WFI instead of spinning
  in 5 ms polling slices. The arm/recheck/WFI sequence runs with local
  interrupts masked to prevent a lost wakeup. The generic V0 HRTIMER is
  explicitly excluded because both users would overwrite the same deadline.
- The former opaque, clipped monitor label and its timer were removed from the
  production runtime. The complete pre-removal source is archived externally.
- The needle consumes V0's unquantized millimetres-per-second rate. The speed
  label remains integer km/h and the power label remains at 10 W precision;
  the needle no longer waits for their coarser display quantization.
- Deceleration detection for the automatic ABS/TC alternation compares the
  unquantized V0 `speed_mmps` history across about 500 ms (25 samples at the
  current 50 Hz producer). The retained threshold is a 2 km/h drop, so
  rounding a 0.1 km/h display value cannot hide the event.
- The low-speed segment of the V0 demonstration profile now retains a
  realistic continuous power demand instead of spending several seconds with
  almost no visible rate change.
- Incremental horizontal scrolling moves existing pixels and invalidates only
  the newly exposed strip.
- Left and right edge glows are `64x600` A8 masks. Recolors use the same mask,
  and visibility uses image opacity. When a turn begins, both edge states are
  committed in one LVGL call so the old red warning is removed before either
  green turn glow appears.
- The ABS/TC deceleration path and the same-call turn-edge update are present
  in the current source and in the flashed v123 image. v123's automatic path
  was observed in the on-board trace, and v122 framebuffer captures show both
  regenerated masks. The combined normal-driving sequence is still
  `VERIFY / 待验证` until the user accepts the final side-by-side physical
  footage. The pre-existing edge suppression behavior and fixed central red
  sector remain as already documented elsewhere.
- DPU scanout uses high QoS and protected PSRAM priority.
- Frame reuse is gated by the DPU end-of-display reader lease.
- The SDK IPU LVGL draw unit remains opt-in and disabled: its narrow backend
  does not cover the present composite safely.
- The IPU LVGL draw unit is not the same mechanism as DPU direct input from
  IPU. The former stages small LVGL operations through extra buffers; the
  latter composes one background plus one OSD layer and sends the result
  directly to DPU. Only the latter is a candidate product-level optimization.
- The SDK's `lv_port_overlay` proves LVGL producer/consumer ownership, but its
  demo performs IPU composition to a PSRAM result and then presents that
  result. It is not evidence that the current production path already uses
  IPU-to-DPU direct mode.

Historical experimental builds used `-O2` for product/LVGL-family code and LTO
for the LVGL source set. Image descriptor sources remain `-fno-lto;-O2` to
preserve descriptor ABI. The v105 matrix showed no material gain from these
flags and one cold-boot failure with `-Os`/LTO; v114's improvement is not
attributed to compiler optimization.

### Latest performance evidence

The v114 65-second on-board run covers the former 51-61 second low-content
window:

| Time window | v104 content FPS | v114 content FPS |
|---|---:|---:|
| 51 s | 16 | 47 |
| 56 s | 11 | 49 |
| 61 s | 49 | 49 |
| 66 s | 44 | 48 |

- v114 later windows remained at 47-49 FPS, with a p50 of 49 across the
  measured active windows.
- Every v114 performance record showed `source=V0`, `fresh=1`, V0 at 48-50
  Hz, `EODw50/p95/min=0/0/0 us`, `clean_skip=1000`, I2D errors zero, and
  DPU underrun zero.
- The same run's V1 CPU stayed at 21-42% with p50 35%, while changed-content
  FPS stayed at 47-49. The remaining variation follows differences in damage
  area and simultaneous pointer, arc, text, turn, and monitor updates.
- A shell `display_diag` readback after the run showed DPU EOD and committed
  targets both `4695`, no in-flight frame, I2D errors zero, and underrun zero.
  A second check during rendering showed the normal one-frame lease
  `6374/6375`, no underrun, and I2D errors zero.
- `content_fps` is the actual changed-frame refresh rate. `submit_fps` is the
  successful DPU submission rate, and `present_fps` is completed presentation.
  The retired `Pp`
  metric measured the interval until the next buffer-reuse request and
  incorrectly included idle time. It has been replaced by `EODw`, measured
  around `lv_port_panel_wait_presented()`.
- The run proves the former dip was driven by sparse visible state changes,
  not by I2D, PSRAM saturation, EOD blocking, or compiler settings.

`render_fps`, `present_fps`, and `content_fps` count actual changed-frame
submissions. They fall during deliberate no-damage periods while the panel
continues scanning.
Performance acceptance is therefore evaluated on changing/active windows.

| Image / condition | Active-window result |
|---|---|
| v93 pre-fix right-turn + warning burst | 26 FPS worst burst |
| v104 50 Hz, sustained MOVE windows | 41-49 FPS |
| v104 50 Hz, representative turn/movement windows | 48 FPS |
| v104 first cold-boot active windows | 46 and 49 FPS |
| v104 turn window | 48 FPS |

- Increasing the V0 producer rate from 40 to 50 Hz raised sustained active
  windows from the v94 common result of about 40-45 FPS to 45-49 FPS. The
  change increases real source cadence; V1 does not duplicate samples or
  fabricate displayed values.
- All retained v104 samples had `source=V0`, `fresh=1`, `v0_fps=49..50`,
  `clean_skip=1000` per mille, I2D errors zero, and DPU `underrun=0`.
- The v114 active windows produced 47-49 FPS. Transition windows still need
  their changed-frame count reported separately from a static panel rate.
- Static and low-damage periods intentionally report values below 35 because
  there are few newly rendered pixels. These samples are not counted as active
  performance windows.
- `display_diag` has reported committed DPU frames with `underrun=0`, I2D
  errors 0, and a pipeline frame time around 3-8 ms during normal movement.
- A later v114 shell check while rendering showed EOD/target
  `14891/14892`, I2D errors zero, and underrun zero; this transient difference
  is the expected one-frame lease at snapshot time.
- The v114 `free -h` readback showed 26.9 MiB heap capacity, 4.7 MiB used,
  and 22.1 MiB free.
- The final cold boot decoded `136/168` splash frames in `3.001` s with
  `11,800` bytes minimum free splash-task stack. Touch, dashboard start, V0
  telemetry, and the 50 Hz direct display path were all reported ready.
- The reusable analyzer classifies the final 65-second capture as `PASS`
  with 13 active samples: 47 FPS minimum, 49 FPS p50/p95, zero p95 EOD wait,
  zero I2D errors, zero underruns, and 18 ms maximum V0 age.
- Freezing the live needle as an isolation A/B did not improve output and was
  discarded. The apparent needle-only hypothesis is therefore not sufficient
  evidence for removing arbitrary-angle rotation or changing the supplied
  ARGB8888 artwork.

## Filesystem `/data`, themes, and boot animation

- The runtime storage is the SFC NAND YAFFS2 partition mounted at `/data`; no
  removable microSD, FAT32, or `S:` runtime path is configured.
- The build stages `data/` plus the SDK KWS/gesture models and packs
  `artifacts/data.yaffs2`; DFS mounting and resource validation are the active
  startup path.
- `/data` theme background and needle are loaded into heap before publication;
  `/data` is not accessed for each frame.
- Firmware-embedded background and needle remain the fallback when `/data` is
  absent or a resource fails validation.
- The product audio service reads
  `/RAS/media/audio/turn_signal_soft_tick.pcm` (14,400 bytes) and
  `/RAS/media/audio/ingenic_red_splash_audio.pcm` (268,800 bytes) once into
  cache-aligned PSRAM. Both are 48 kHz mono S16LE. Playback never reopens SD.
- One shared IMAF Player mixes the opening sound and turn ticks. The opening
  stream is requested after first-frame EOD and closes at EOS. Each turn keeps
  one stream, emits nine 350 ms ticks from the V0 phase, drains for 250 ms, and
  then closes. Task slots and resources are explicitly released on success and
  error.
- The v144 media service polls AVRCP status and metadata every 250 ms. The UI
  timer locally advances a known playback position between polls, then rebases
  that extrapolation whenever fresh phone position arrives. Transport icons
  remain interactive when the AVRCP controller channel is connected, even if
  the phone omits optional idle status or metadata replies.
- The supplied `ldash-music-player-transparent-v1.zip` was not merged as a
  package. Its visual principle is present in source, but its C depends on
  disabled `lv_bar`/`lv_line`/Montserrat 10 widgets, static demo progress, and
  control buttons without product callbacks. v144 keeps native mapped objects,
  real AVRCP data, and the actual previous/play-pause/next callbacks.
- The `data/` tree contains the two authoritative PCM files and no turn-loop
  PCM. `SHA256SUMS.txt` validates the packaged `/data` source files.
- Only the fixed `theme-default` is loaded. Multi-theme selection is not
  implemented.
- The source JPEG sequence is 168 frames, 1024x600, 60 FPS, and nominally 2.8
  seconds. It is decoded with hardware JPEGD into NV12 and sent directly to
  the DPU.
- The splash uses a dedicated task stack and bounded EOD polling.
- The final v94 cold boot decoded `136/168` frames in `2.981` seconds and
  skipped 32 frames to remain on the source timeline. The dedicated splash task
  retained `11,816` bytes at its minimum stack watermark.
- The final v94 boot completed the animation and entered the dashboard. The
  hardware path is proven; decoding all 168 source frames at an unfiltered
  60 FPS is still not proven or required.
- Boot animation resources are loaded from `/fs/RAS/media/boot` when present;
  missing files fall back safely. Windowed boot-buffer sizing and DFS/YAFFS
  read timing remain reliability work if the full MJPEG pack is added.

## Optimization configuration and evidence

- The frozen v219 production build uses LVGL-family `-O2` with LTO disabled; v211 is a historical verification point.
  Historical A/B results did not establish a stable LTO gain and v114's
  measured result does not rely on that choice.
- The current source-selection filter does not yet exclude every image source
  from the LTO set. `ldash_warning_masks_a8.c`,
  `ldash_warning_patches_argb8888.c`, and `hack_17/20/23.c` can receive both
  `-fno-lto` and `-flto`. This is a build-configuration cleanup item; no
  launch-time failure is currently attributed to it.
- The compiler evidence is mixed by generation. Historical official-demo,
  800/900 MHz, and 8 MiB-board data does not establish a stable LTO gain, and
  O2 increased image size without a consistent FPS benefit. Those tests do not
  define the historical 1100 MHz, 32 MiB, instrument-only result; v219 is the frozen visual baseline; the current tree retains its display path with 2026-12-22 runtime updates. Run the
  four-way matrix before changing the production flag set.
- Historical widgets-demo A/B results do not show a stable frame-rate gain
  from LTO and show that O2 can be neutral or slower while increasing image
  size.
- The v105 compiler matrix at the same clock and workload produced no
  material FPS gain from O2 or no-LTO. `-Os`/LTO cold-booted to an illegal
  instruction and is rejected for this source version. Changing flags is not
  the route to further frame-rate gains.

## Warning effects

- High beam double-flashes once when the speed rises through 50 km/h.
- Automatic ABS/TC alternation detects a 2 km/h decrease against a rolling
  history of 25 unquantized V0 speed samples (about 500 ms at 50 Hz) while at
  or above 15 km/h, then cycles through four 250 ms ABS/TC states. A running
  sequence is not restarted by further dense samples, and the 1.8 s window
  limits re-triggering. The v123 cold boot and framebuffer captures demonstrate
  the automatic sequence; final continuous-driving acceptance remains
  `VERIFY / 待验证`.
- Above 60 km/h, both dynamic edge masks are eligible to pulse red.
- During any turn, both left and right red edge pulses are suppressed. The
  active side blinks green and the opposite side remains dark. The fixed red
  sector inside the central 60-80 km/h speedometer is not changed. When the
  turn clears and speed remains above 60 km/h, the two edge warnings resume.
  Entering the turn clears both red warning states in the same LVGL update
  that applies the green turn state.
- Left and right turn inputs asserted together are rejected as invalid, and
  both turn edges resolve to dark rather than displaying a simultaneous-turn
  state.
- `warning_effect highbeam` and `warning_effect abs_tc` are available for
  deliberate serial-shell validation.

## Diagnostics

Historical 800 MHz widgets-demo data:

| Path | Light page | Slow page |
|---|---:|---:|
| FULL + Os + LTO + software | about 22 FPS, CPU 14%, render 65 ms | 7-9 FPS, CPU 84-89%, render 80-111 ms |
| RGB565 + Os + LTO | 21-24 FPS, CPU about 10%, render 21 ms | 14-15 FPS, CPU 65-67%, render 34-35 ms |

These are comparison data from a different UI and clock configuration; they
must not be presented as measurements of the current instrument.

The production runtime no longer creates the on-screen CPU/FPS monitor, its
timer, rolling performance histograms, or the periodic `dashboard perf:`
record. A complete pre-removal source file is preserved at
the v219 release source snapshot.
Performance measurements are historical evidence or require a temporary
diagnostic rebuild. On-demand shell diagnostics remain available.

Available display commands include:

```text
display_diag
display_recover
display_pixels 0
display_pixels 1
display_capture <y0> <rows 1..10>
display_shot 0
display_shot 1
```

## Known limitations and risks

- Bluetooth media text support is split. AVRCP already provides song title,
  artist, album and duration; the current UI renders title and artist, while
  album text is received but not displayed. There is no local LRC lyric path.
  The 92x92 album slot exists but remains the bundled placeholder because the
  current fixed SeekWave BTstack does not link the AVRCP Cover Art client,
  BIP/GOEP/OBEX transfer path or L2CAP ERTM channels needed to retrieve the
  phone image. Phone artwork is therefore pending a rebuilt vendor stack;
  title/artist display and a deterministic local artwork fallback can proceed
  independently.
- CarPlay, Android Auto and phone map projection are feasibility-reviewed but
  not implemented. The current G32S105 EVB has no vehicle-side projection
  stack, no hardware H.264/HEVC decoder, and its single Type-C USB0
  receptacle is wired as a device/UFP. Native TinyH264 measures 7.7 FPS at
  720p, below the video cadence needed for projection. Genuine CarPlay or
  Android Auto requires a licensed projection subsystem or an authorized
  head-unit implementation. A decoded-video module consuming VIC/JPEGD and
  composing through IPU/DPU is a feasible engineering direction; the product
  route and supplier remain pending user confirmation.
- The screen can hold only about 50 display updates per second; changed-frame
  rates above 50 are not expected while the panel remains at 50 Hz.
- Approximately 45 FPS in sustained active windows is the performance target.
  The lowest acceptable rate in any supported scene is 35 FPS. 60 FPS is not
  required and is not a planned product milestone.
- v126 was clean for splash/turn-only audio, but v160 exposed periodic PWMA
  XRUNs once A2DP and the five-second 500-byte perf line coexisted. v161
  increases steady-state prefill to 100 ms, runs the mixer at high priority,
  holds the backend through short gaps, fixes A2DP retirement, restricts SBC
  to 48 kHz mono, and reduces serial perf logging to every 15 seconds. A
  210-second v161 idle/display/turn-effect run had zero PWMA XRUNs. Phone A2DP
  playback on v161 remains the required XRUN acceptance test.
- Current active-window statistics are calculated from the same one-second
  submit/present interval. A no-damage interval is excluded instead of being
  accumulated into a changing-scene denominator.
- The product-level `WAIT`, `STALE`, and reconnect policy is implemented in
  v94, but a retained same-image test that starts a turn or warning and then
  removes V0 input is still outstanding. Data continuity and stale-state
  recovery therefore remain `VERIFY`.
- The current 64-byte telemetry has no map-space position, route progress,
  camera azimuth, or map sequence. This is relevant only if deferred map work
  resumes; no current runtime consumer requires those fields.
- Large ARGB8888 damage still consumes substantial PSRAM bandwidth.
- The automatic ABS/TC alternation and the same-call red-to-green edge
  transition are source-level changes in the current workspace. They have not
  yet passed the required combined physical display test.
- The producer-clean hint removes the duplicate full-frame sweep for qualifying
  internal LVGL DIRECT frames. Cache/maintenance timing is not yet split
  comprehensively by producer path, so F-007 remains an instrumented
  acceptance item.
- I2D outstanding=1 reduces contention with scanout, but it also limits I2D
  throughput. It should be retuned only after duplicate cache maintenance and
  damage sizes are measured under the four standard workloads.
- The stable 50 Hz panel configuration remains the production baseline. A
  60 Hz mode is not part of the delivery plan.
- IPU is not a general-purpose LVGL accelerator in the current backend.
- The active build does not yet use IPU-to-DPU direct composition. The local
  `lv_port_overlay` demo proves an LVGL-to-consumer handoff, but it composes
  through IPU into PSRAM and copies the result; it is not the direct route.
- The official SDK proves IPU-to-DPU direct output on another panel and the
  local tests cover 1024x600 ARGB8888, but the instrument has no product
  adapter for this route yet. It needs one-background/one-OSD lifetime
  ownership, colour-order verification, and underrun instrumentation.
- IMVF's current high-level display graph still marks `IPU_DPU`,
  `IPU_FB_CONTINUOUS`, and `IPU_LCD` unsupported. Any initial direct-route PoC
  must use the lower-level product adapter rather than assume graph support.
- Scaler is not connected to the current dashboard rendering path.
- JPEGD participates in boot-animation decode; it is not used for each
  instrument frame.
- The CPU was raised to 1100 MHz in an intermediate experiment; the current
  board build uses the built-in 792 MHz eFuse SPL while PSRAM remains at its
  configured clock. CPU frequency is not the main limit for full-screen pixel
  traffic.
- `/fs` theme and boot-animation reads use the read-only YAFFS2 partition;
  `/data` is reserved for persistent configuration. The current board cold
  boot has mounted both partitions successfully.
- The tracked `data/` tree now contains the boot MJPEG pack; the splash path
  runs when those files are present and falls back to the dashboard if they
  are missing or malformed.
- The six archived map turn images account for about 1.63 MiB of source and
  generated assets, and the deferred map is not linked into the current
  firmware. Its storage and bandwidth cost becomes active only if map work
  resumes.
- `assets/source/map_turns/` and the generated C file have been removed from
  the product tree and preserved in the external archive. The stale
  `assets/source/turns/` duplicate remains outside the product tree at
  `<workspace>/Hermes/tmp/g32s105-stale-turn-source`.
- Palm presence is implemented through the gesture OK proxy; real palm-vein
  identity and voice commands remain follow-on work and are not implemented in
  the current product. Bluetooth transport, the A2DP
  Sink host, and the product media service are active:
  `WIRELESS_SKW6621` selects MSC1 on PA23-PA28, PD02 enables the module's
  VDD_3V3 through the active-low Q1 load switch, PD01 drives WIFI_CS, and
  PD00/PD03 are module-to-host inputs. `app/app_bt` confirms the production
  sequence of `board_wifi_init()`, `im_net_wifi_init()`,
  `im_bt_service_prepare()`, role selection, and enable. v135 reproduces that
  path on the G32S105 EVB. v144 retains v140's `48 kHz mono` SBC negotiation,
  stride-2 mono compaction, fresh Player stream after A2DP suspend, and the
  80/60 ms jitter window. Offline map work is deferred. USB music is only a
  candidate requirement awaiting explicit confirmation.
- The `bt_recover` path was exercised against stale local bond
  `54:32:C7:53:63:C7`. The stack logged `local bond removed` and the product
  service logged `stale bond removed; pairing reopened`, then made the sink
  discoverable. Pairing a phone and proving AVRCP control, A2DP counters,
  pause/resume, and audible playback on v144 remain `VERIFY / 待验证`.
- The historical v144 media path uses actual LVGL objects with product callbacks.
  The separate `ldash-music-player-transparent-v1.zip` is not present in the
  active tree as a merged component; it informed the accepted transparent
  layout only.
- MPU6050 automatic turn detection is implemented and running on the board:
  software I2C uses PA00 SCL and PA01 SDA; address and `WHO_AM_I` are both
  `0x68`; `h=1`, `cal=200/200`, `axis=z`, and `err=0` persist. The current
  resting raw Z value is about `-1.5 dps` and the integer calibration average
  is `bias10=-15`; their difference is below the 2 dps deadband, so the
  corrected/filtered rate remains zero. The threshold has not yet been
  exercised by a user-driven physical left/right rotation. Detection side,
  release, lamp, and audio integration therefore remain
  `VERIFY / 待验证`.
- The current 64-byte vehicle telemetry is a migration bridge, not the final
  real-data interface. The planned message family separates fast state,
  powertrain, pose, summary, events, commands, and command acknowledgements,
  with independent validity, cadence, sequence, and staleness.
- Current V0 telemetry is produced in a bare-metal SRAM image while V1 owns the
  FreeRTOS/LVGL consumer. The selected MPU6050 path uses direct GPIO bit-banged
  I2C in V0, avoiding the existing `OS_API`-dependent device wrapper.
- The archived map turn poses do not completely fill the viewport at 12 and
  18 degrees. They must be redesigned before reuse; no current firmware path
  displays them.
- The archived map prototype proved only bounded image switching, not map
  travel. It has no map coordinate system, V0 position/heading, or
  distance-driven camera.

## SFC NAND recovery status (2026-12-17)

On 2026-12-21 the board reproduced the allocator-exhaustion message after a
previous `/data` state had only `free=58` YAFFS chunks at mount. Rewriting the
corrected three-partition image restored `/data` to `free=40954`; two subsequent
cold boots mounted `/fs` (`free=12505`) and `/data` (`free=40954`) without
`Allocator out`, `no more erased blocks`, or SFC errors. The YAFFS product
override now limits per-page write attempts to eight so a future media write or
verify fault cannot consume all erased blocks.

The current source override explicitly configures and verifies the
`FS35SQA001G` internal ECC state (`B0h[4]`; the part also documents internal
ECC as enabled by default), propagates ECC status (`C0h[5:4]`) through SFC ->
MTD raw -> YAFFS, and uses sample delay 5 at the 100 MHz SFC working clock.
The SFC NAND write path now follows the same sequence used by the SDK
`test_nand_perform` EVB test: WREN plus PROGRAM LOAD in one direct transfer,
then PROGRAM EXECUTE plus OIP polling as a separate CDT chain. The previous
four-entry CDT write chain is no longer used by `im_sfc_nand_write()`.

The YAFFS tag-marshalling override preserves the bridge's page ECC result
after decoding in-band tags, rejects `UNFIXED`/`UNKNOWN` object data and
headers, and reports an explicit `-EIO` from `read()`. The cache-flush path
propagates writeback failure, keeps a failed dirty cache resident for retry,
and prevents cache exhaustion from silently discarding dirty data. The `/fs`
mount remains read-only and scan-time mutation, checkpointing, background GC,
and bridge writes/erases are rejected.

Host fault-injection checks against the current `fs.yaffs2` cover clean data,
fixed ECC, unfixed/unknown data, unfixed/unknown cross-page reads, and
unfixed/unknown object-header reads with `writes=0` and `erases=0`. A separate
cache fault harness covers overwrite-then-sync, failed flush followed by a
successful retry with the dirty entry retained, and partial-page read failure.

Earlier on 2026-12-17, after a three-partition NAND flash, the board produced
repeated `Block 331...446 write failed` and `Allocator out` messages. That run
used the pre-fix CDT write path and the old YAFFS error handling; it is
historical evidence, not a validation result for the current image.

The 2026-12-17 historical V1 build is in
`build/smart-two-wheeler-cockpit/v1-spl1080-mountfix/artifacts/`:

- `g32s10_v1.bin`: 6,471,812 bytes, SHA-256
  `12217ca82fbb1fa371b5db3b6b06507b62791cc9d941ef343cf91844330a27c6`;
- `spl_with_zero.bin`: 6,504,580 bytes, SHA-256
  `ec794a344b77794896679e03d0676f5294c6ab820d2b4ccbc050f6c64622212c`.

That historical run staged a whole-device image at
`build/smart-two-wheeler-cockpit/v1-spl1080-mountfix/s10-rofs-tags-final-full.bin`
(128 MiB, SHA-256
`671331c14b8eac32bf9dc6e5c59f3fe08c434e59c153a54cd95176444f66040a`) with
the explicit three-partition table and then-current filesystem images. The
current 2026-12-21 palm build and board flash evidence is recorded above.

## Update protocol

For every substantive change:

1. Update the affected behavior and verification line here.
2. Update the matching requirement and acceptance state in
   `FEATURE_PLAN.md`.
3. Record build, flash, and cold-boot results, including the current image
   hash.
4. Move an item between verified, implemented-but-unverified, and known issue
   only when the evidence supports it.

## Change log

| Date | Artifact / source state | Result |
|---|---|---|
| 2026-12-21 | Bounded YAFFS write retry and `/data` recovery | Reproduced allocator exhaustion on a prior dirty `/data` mount (`free=58` chunks), then restored the partition and cold-booted `/fs` with `74` objects / `12,505` free chunks and `/data` with `9` objects / `40,954` free chunks. Set product override `yaffs_wr_attempts=8` and bounded the `yaffs_write_new_chunk()` loop; host fault injection stops after eight failed writes with `-EIO`, and the running board reads `0x08` at `yaffs_wr_attempts`. A full 128 MiB flash (`s10-palm-v219-recovery-ff.bin`, SHA-256 `79956073d2880a69481a40bb127a98460ec4e3f1dcea727207c43b26d35a92d1`) completed; cold boot loaded all 29 images/8 fonts, Palm ran at 8 FPS, Bluetooth enabled, and no YAFFS/SFC allocator error appeared. The v1 artifact recorded in that historical run had SHA-256 `fca847a644ae4d079f51743bdf7066ed1b9876962cd7d7c494cbd1e6d9e3aa3a1a`. |
| 2026-12-17 | SFC write timing and YAFFS cache-failure hardening | Replaced the NAND page-program CDT chain with the SDK-validated WREN+PROGRAM LOAD direct transfer followed by PROGRAM EXECUTE+OIP, added cache-flush error propagation and dirty-cache retention, and completed host fault-injection regressions. Target flashing and cold boot remain `VERIFY` because Workbench MCP `10.5.4.180:8765` is unreachable. |
| 2026-12-17 | YAFFS read-only and tag-read hardening | Added a project-owned `yaffs_tagsmarshall.c` override so failed reads clear caller tags, preserve page ECC results across in-band tag unpacking, and propagate explicit ECC results; hardened `/fs` mount, scan, checkpoint, GC, NAND writes, and `read()` error propagation in the existing YAFFS overrides. Host fault-injection checks cover clean/fixed/unfixed/unknown data, unfixed headers, and cross-page failure after a valid first page with `writes=0 erases=0`; `audit_yaffs_readonly.py` and `audit_storage_semantics.py` passed. Final V1 image built (`g32s10_v1.bin` SHA-256 `5bac0b787a8bcd613348e0adc26a0f58edc8e14f41cc480551d7c8a401e4d550`; full image SHA-256 `8bc95fdf940b9d22f14f0075db5bd5b35b53f9e5b40aebc5a28228444add5e69`); board validation remains `VERIFY` because Workbench MCP `10.5.4.180:8765` is unreachable. |
| 2026-12-17 | SFC NAND `all` compatibility | Added a project-owned `im_sfc_nand.c` override (wired through `sdk_overrides.cmake`) that normalizes a Burner parameter block containing only a single `all` partition into runtime `uboot` (0..8 MiB) and `data` (8 MiB..chip end) entries. The on-flash parameter block is untouched; existing `uboot`/`data` layouts and non-full `all` entries are left unchanged. V1 incremental build and direct compile passed. |
| 2026-12-17 | KWS/Palm capture and resource hardening | Added a project-owned `im_af_cap_set_alcl_gain()` extension and wired the IMAF capture override; KWS now applies verified PGA code 31 before capture start. KWS/Palm worker stacks are 64 KiB/48 KiB, model/token checks run before start, the shared TNPU owner is checked, and BT defaults are unified under `/data/config/bt_config.json` with a staged first-boot file. CMake validates all required models and the BT JSON; data checksum manifest is current. Full V1 build passed. |
| 2026-12-17 | TNPU scheduling, splash path and asynchronous power-on correction | Fixed TNPU consumer starvation: KWS/Palm use normal RTOS priority, the TNPU IRQ completion worker is highest priority, and the LVGL/DPU UI worker is high priority. Fixed splash path assembly to `/fs/RAS/media/boot/mjpeg_index.bin` and `/fs/RAS/media/boot/splash_mjpeg.bin`. Power-on now queues Bluetooth enable instead of blocking the panel for six asynchronous Bluetooth stages; power-off still synchronously stops media/output. Board verified cold boot OFF, continuous KWS/Palm progress, OFF -> ACTIVE -> OFF transitions, asynchronous Bluetooth startup, and `power_diag`/`ai_diag` output. A short KWS overrun burst during Bluetooth bring-up and first-frame EOD/underrun behavior remain `VERIFY`. |
| 2026-12-17 | SDK-project build output and storage cleanup | IMDE builds V0/V1 through `--build-dir build/smart-two-wheeler-cockpit/{v0,v1}` from the SDK project root; both clean builds completed. Removed project-local SPL/tools/microSD paths, fixed the V0 build path to the SDK project-root `build/` policy, and aligned docs to `src/`, `include/`, `sdk_overrides/`, `data/`, and IMDE-only builds. |
| 2026-12-16 | v211 Track UID progress stability and FPU audit | Built and flashed `build/v211-track-uid/artifacts/spl_with_zero.bin`, size `6,362,404` bytes, SHA-256 `d908463e30335349727560c7dc6242b0839fece82b4e316e53438e59f7fed0dd`; durable copy is `<workspace>/Hermes/artifacts/g32s105-v211-track-uid`. Workbench operation `audit-v211-track-uid-final-20261216-031247` succeeded. Same-song testing observed repeated `TRACK_CHANGED` notifications with UID all zero, stable track generation, and monotonic position. NEXT changed generation exactly once, reset position, and adopted the new duration. A2DP stayed near 44 kHz PCM with zero drops/XRUNs, I2D errors, or DPU underruns. Active product code and resampler are single-precision clean; vendor/newlib double helpers remain linked and are documented in `TECHNICAL_PLAN.md`. |
| 2026-12-16 | SDK override cleanup | Moved SDK replacements exclusively to `smart-two-wheeler-cockpit/sdk_overrides`; retained product-owned code override files; removed the legacy project-local `middleware/fb` copy, the unreferenced Kconfig copies, and six unused CMake/Markdown copies. A clean V0+V1 rebuild passed, V0 is byte-identical to frozen v219, and every active V1 override C source compiled from `sdk_overrides` with override headers before SDK headers. No SDK tracked diff or `*.g32s105-orig` residue remains. |
| 2026-12-16 | Override wiring consolidation | Consolidated source replacement helpers into a single strict raw implementation, moved the three LVGL port swaps into `sdk_overrides.cmake`, fixed the stale background-array property path, archived the disabled AIE experiment, and removed duplicate include wiring. Isolated V0+V1 rebuild succeeded; V0 SHA remains `5b5de0e5...`, V1 clean bytes remain `0b8c5713...` and the generated config keeps the SDK Root Stub plus the currently selected upstream Bluetooth capabilities. |
| 2026-12-16 | Component override consolidation and bilingual docs | Moved the seven BT/IMAF files from the ignored SDK `components` checkout into `sdk_overrides/code/components`; restored `components` to HEAD; clean V0/V1 rebuild selected all five component C sources and all 27 project override C sources from the project override tree. Validation build evidence: `<workspace>/Hermes/artifacts/g32s105-component-overrides-20261216`. Added bilingual AI development and IMDE integration guides plus project English entry links. |
| 2026-12-16 | v213 title-dynamic freeze | Preserved the v213 board image in archived historical release evidence, size `6,359,972` bytes, SHA-256 `b0358ae0b835e27374fc211ee1b9ad0e92b35cc053a780761a93d30a35d56097`. The changing upper-right text is the phone's AVRCP Title stream; the board has no SD lyric directory and the firmware has no LRC reader. The release directory passed its SHA-256 manifest. |
| 2026-12-16 | v208 AVRCP media correction | Built and flashed `build/v208-avrcp-final/artifacts/spl_with_zero.bin`, SHA-256 `cb53ca53530767ccd687e8bf44a4ef6f5f5d69e39cc731f0b89ee917c97d7f07`. Accepts stable `PLAY_STATUS`, restores the real paused state, subscribes to track/playback notifications, refreshes NowPlaying after NEXT/PREV and source-side track changes, and keeps valid SongLength from being overwritten by AVRCP zero. Board validation showed zero DPU underruns and I2D errors. Vendor text-event length mismatch remains a known compatibility workaround. |
| 2026-12-15 | Bluetooth media metadata/artwork audit | Confirmed AVRCP title, artist, album and duration reception. Album is received but not rendered. The existing cover slot is a fixed placeholder because the supplied BTstack library lacks Cover Art/BIP/GOEP/OBEX/ERTM objects. Documented the metadata/font plan, bounded JPEGD artwork pipeline, local cover fallback, and vendor stack gate. The earlier local LRC experiment is not part of the v213 freeze. |
| 2026-12-15 | v189 title-only final | Built and flashed `build/v189-title-only/artifacts/spl_with_zero.bin`, size `6,361,412` bytes, SHA-256 `31e07c4ba3270848588e8322a3758644c420c7cec11dfef791d237a6f67397f2`. Keeps the v188 1080 MHz SPL, V0 payload, 50 Hz panel, I2D limit 1, and LVGL O2/no-LTO configuration. Adds the practical 20 px AVRCP song-title font fallback, sticky non-empty title handling, and bounded end ellipsis. No lyrics, album text, or artwork behavior changed. Cold boot and Bluetooth reachability passed; phone-title visual and long-title checks remain `VERIFY`. |
| 2026-12-15 | CarPlay/Android Auto projection feasibility | Documented the current EVB limits and legal boundary. Native receiver work is rejected; a licensed projection subsystem feeding decoded CSI/DVP/UVC video into VIC/JPEGD, Scaler and IPU/DPU is the viable genuine-CarPlay route. A product-owned phone companion map projection is the lower-cost demonstration route. No code, build, flash, or board behavior changed. |
| 2026-12-12 | v93 | Recorded a 26 FPS right-turn/warning burst as the pre-fix comparison. |
| 2026-12-12 | v94: `23cea339cd7e2259b241efe8e1393506fec9919d2bc20ed1a32dfa7556a8f066` | Flashed and cold booted; 38-46 FPS active windows, zero underrun/I2D errors, 136/168 splash frames in 2.981 s, 11,816-byte minimum stack headroom. |
| 2026-12-12 | v104: `0758f2dc38aaa9f90625196b6037371db4b0d12393f942c40bf11cada39b84ca` | Flashed and cold booted; V0 at 49-50 Hz; 41-49 FPS active windows with common high-damage windows about 48 FPS; clean fast path 1000 per mille; zero underrun/I2D errors; 136/168 splash frames in 2.981 s. |
| 2026-12-12 | v114: `1de5ea25a8b8f2489927660d4e3da656001b2211e6714ed5a000b45cc5f99c6f` | Flashed and cold booted; V0 WFI scheduling, continuous unquantized needle updates, top-layer opaque monitor, corrected EOD metric, and sustained low-speed demand. Former 51/56-second windows reached 47/49 FPS; all active windows 47-49 FPS, p50 49; zero EOD wait, I2D errors, and DPU underruns. |
| 2026-12-14 | Deferred map documentation | Marked the visual map as paused and removed it from the current runtime description. The source and assets were later archived outside the product tree; turn signals, V0 telemetry, edge red/green states, and the fixed central red sector remain in scope. Documentation-only change; no build or board result is claimed. |
| 2026-12-14 | ABS/TC and turn-edge source revision | Documented unquantized `speed_mmps` deceleration detection, same-call suppression of both red edges on turn entry, and rejection of simultaneous left/right input. Status is `VERIFY / 待验证`; this documentation pass did not build, flash, or claim a physical result. |
| 2026-12-14 | v120: `ac9bb7f2964438294e34aa2226918081c7c4b38aab7e04be6b7e497472580a4f` | Removed the map object, update path, compiled map renderer, and linked map pixels. The image shrank to 3,348,684 bytes and cold-booted at 48-49 FPS with zero I2D errors and underrun. |
| 2026-12-14 | v123: `82a24721e6a50a929a3bbf7d7f451efc66abffe758e033ec8b8d6b67f5a33c6b` | Flashed and cold-booted. ABS/TC now triggers automatically from a 500 ms unquantized V0 speed history, uses four 250 ms states, and ignores dense retriggers while running. 36 x 36 A8 masks were regenerated; active windows remained 48-49 FPS with zero I2D errors and underrun. |
| 2026-12-14 | v126: `1ab4ea2f4623e7d9cb5fd6afceb24795f03b43c28768ced7057ca0ca1be0be96` | Flashed and cold-booted. Added SD-backed opening audio and per-blink turn ticks through one IMAF Player. Opening audio closed at EOS; repeated left/right turns each produced one stream, nine ticks and a clean stop. No PWMA XRUN. Active windows remained 47-49 FPS with zero I2D errors and DPU underruns through about 240 seconds. |
| 2026-12-14 | Bluetooth board audit build (not flashed) | Added PD02 active-low module rail control, corrected WL_WAKE_HOST/BT_WAKE_HOST from SoC outputs to module-driven inputs, and made the SKW6621 selection depend explicitly on MSC. Full firmware build and fresh configure passed; generated config selects MSC1 and Classic A2DP Sink. Prior cold-boot evidence, produced without PD02 rail control, shows MSC1 SDIO reset/CMD5/CMD52 timeouts before the BT host starts. New-image board validation remains outstanding. |
| 2026-12-14 | v135: `efff4a95f83108fcfed040069bbdb13fc87589b9667f30956674c5a7af0edf0d` | Flashed and cold-booted. MSC1 enumerated SV6160/SWT6621, downloaded the controller image, received `WIFIREADY`/`BTREADY`, and enabled the IMSPEED A2DP Sink. The instrument stayed at 49 FPS in the sampled interval with zero I2D errors and underruns. Pairing, streaming, AVRCP, and audible playback remain physical checks. |
| 2026-12-14 | v140: `c979c2205e25bd2a698ab3ce1190c95fb26e434bb9853df989ef973460acd646` | Built successfully. Changed SBC negotiation to 48 kHz mono, corrected stride-2 mono decoding, rebuilt the Player stream after A2DP suspend, and added an 80/60 ms Bluetooth jitter window with wait/drop-old policies. Not flashed in this pass because Workbench's USB burn target was absent; board audio acceptance remains outstanding. |
| 2026-12-14 | v144: `d9b01f2fdbb36b66d68455392c5842d4c3aaa85318a5e53382290cb4b464ceff` | Workbench audit `audit-v144-diagnostic-20261214-123845` passed. MPU6050 on PA00/PA01 software I2C reports addr/ID `0x68`, `h=1`, `cal=200/200`, `axis=z`, `err=0`, and about 50 Hz sampling; stationary `turn/cand=0`. Status alternates `0xa0c`/`0xb0c`, and perf samples show 48-49 FPS, roughly 31-51% during boot/radio startup and 31-43% steady, zero I2D errors, and zero underruns. The transparent media layout and 250 ms AVRCP poll with local position interpolation are present. Physical rotation and full phone pairing/stream acceptance remain `VERIFY`. |
| 2026-12-14 | v145: `a275a244f57f55332bb136cbcca3753e03483c4660012b0e7c87e820324b459e` | Workbench audit `audit-v145-release-final-20261214-131725` passed. Removed optional metadata/status from the transport gate, added one in-flight AVRCP operation with matching completion, rejection, busy, and timeout tracking, added unknown-status toggle fallback, and added `bt_media` plus `bt_control` diagnostics. Phone pairing and physical command acceptance remain `VERIFY`. |
| 2026-12-15 | v156: `fbfcbbfb6bf98a3b05fc1f271ceb61df8005fb4309a7643cbf6e502ead020f0e` | Flashed and cold-booted. `IM_BT_EVENT_LINK_UP/DOWN` now maintain the authoritative service link state, so automatic discoverable recovery does not use a stale status snapshot after disconnect. The image contains the full Dashboard, ARGB8888 display path, `I2D_OUTSTANDING_LIMIT=1`, classic A2DP Sink, and 1100 MHz SPL. Cold boot reached `WIFIREADY`, `BTREADY`, `IMSPEED A2DP Sink ready`, `discoverable=1`, with 48-49 FPS, zero I2D errors, and zero underruns. Physical stale-cache removal and fresh phone pairing remain `VERIFY`. |
| 2026-12-12 | Documentation sync | Reconciled current, requirement, and technical documents to the v94 final handoff; code was not rebuilt, flashed, or modified. |
| 2026-12-12 | Documentation baseline | Added maintained status, requirements source, project update contract, and stale-source cleanup |

