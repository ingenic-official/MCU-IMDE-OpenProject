# G32S105 IMSPEED Technical Implementation Plan

> This document is the engineering companion to `FEATURE_PLAN.md`. It defines
> the implementation route, platform constraints, optimization experiments,
> and evidence required before changing the production path.
>
> Last reviewed: 2026-12-22 CST

## 2026-12-21 filesystem-only asset migration

Runtime images are stored as LVGL 9 `.bin` files and fonts as
`lv_font_conv --format bin` files under `/fs/RAS`. At UI creation,
`ldash_assets.c` opens each file through SDK DFS, validates its header and
payload, and retains the pixels in RAM. This moves flash reads out of the live
render path while removing generated C arrays from the firmware. The LVGL POSIX
driver is replaced by a project override backed by `dfs_posix.h`; `R:` paths
map to `/fs/RAS`.

The current defconfig disables `CONFIG_MIDDLEWARE_INPUT` and
`CONFIG_DEVICE_TOUCH_GT9XX`. Because the SDK LVGL CMake adds touch adapters
unconditionally, `sdk_overrides.cmake` explicitly removes `lv_port_touch.c` and
`lv_port_indev.c` from the firmware source list. Serial `xmas` commands use the
existing V0 IPC path and GUI status is derived from telemetry, so no LVGL input
device is required.

### 2026-12-21 MPU6050 automatic-turn restore

The v219 no-AI filesystem variant now enables `CONFIG_DRIVER_GPIO_I2C` and
compiles `dashboard_mpu6050.c` and `dashboard_mpu_motion.c` into V0. The
sensor uses software I2C on PA00 (SCL) and PA01 (SDA), address `0x68`,
`WHO_AM_I=0x68`, gyro Z with positive-right sign, and a 50 Hz sample loop.
The turn state is produced in V0 and reaches V1 through the existing
`turn_phase_ms` and `DASHBOARD_STATUS_*` fields; the telemetry ABI is
unchanged.

Startup calibration collects 100 accelerometer and 128 gyro samples (about
4.56 s), so the board must remain still at boot. Runtime filtering uses 1
deg/s deadband, 4 deg/s arm, 5 deg/s enter, 2.5 deg/s release, 6 deg enter
angle, 300 ms confirmation, 500 ms minimum hold, 350 ms release confirmation,
and 3 s maximum lock. A sensor failure reports `IMU_FAULT`; simulated turns
are compiled only in the no-GPIO-I2C branch and are not active in this build.

The clean V0 link reports text 35,156 B, data 888 B, bss 26,804 B and fits
the 64 KiB V0 SRAM limit. V1 embeds that exact V0 image; the matching
Workbench partition images are under
`build/smart-two-wheeler-cockpit/resources-v219/artifacts/`. Board flashing
and physical left/right rotation remain `VERIFY` because Workbench currently
reports no USB burn target.

### Christmas mode data ownership

Christmas mode is a V0-owned presentation override. V1 sends a one-byte
`DASHBOARD_LINK_MSG_CHRISTMAS` control message through the
host-to-core IPC ring. V0 latches the request in its IPC callback and applies it
only while filling the next telemetry sample.

The physical vehicle state continues stepping at 50 Hz behind the override.
Random values therefore do not replace the battery-energy, odometer, moving
time, or peak-power history used after the mode is disabled. The telemetry
status carries an explicit mode bit so V1 can distinguish the active source.

The local turn-audio consumer ignores random turn flags while this mode bit is
set. Bluetooth A2DP, AVRCP metadata, transport controls, and the media UI do not
share the vehicle-state path and remain unaffected.

## Palm-presence power trigger

The current v219 variant uses the SDK SC035 MIPI sensor on CIM0/I2C1
(`0x30`, 24 MHz MCLK, 640x480 NV12) and the combined multiobjectDet v1.0.2
`gestureDet` model. The 812,200-byte `.mgk` is staged from the SDK component
checkout into `/fs/models`; it is a gesture OK (`class_id=18`) proxy, not a palm-vein
identity model.

`dashboard_palm_service.c` samples at 8 FPS, currently presents the full
frame to the single-stage gesture model during initial bring-up, applies
three-frame assertion and three-frame release hysteresis, and owns
camera/model teardown. Shared TNPU access remains behind
`dashboard_tnpu_manager_inference_lock()`. The callback only enqueues
`dashboard_power_service_toggle()`; the power worker starts OFF, starts
splash/audio/Bluetooth on the first palm event, and parks those outputs on the
next event. KWS is excluded from the release tree in this variant.

Initial board verification showed acquisition and inference running at 8 FPS
with zero frame timeouts and zero camera recoveries. Four STOP hits
(`0.783`, `0.901`, `0.827`) completed the 3-frame debounce and toggled the
full product state `OFF -> ACTIVE -> OFF -> ACTIVE`; the last query reported
`frames=2720 detections=35 events=3`, `Power state=ACTIVE ... toggles=3
error=0`. The occasional inference error counter (`errors=9 error=2`) does
not currently interrupt 8 FPS operation or triggering and still lacks
per-stage attribution. The official SDK's two-stage `personDet -> ROI ->
gestureDet` flow remains an option if full-frame recall proves insufficient
in the real installation. STOP recall was too low in field use, so the source
now selects the SDK's OK gesture (`class_id=18`). The wake path keeps LVGL
suspended until the opening animation releases its exclusive DPU lease,
preventing the observed EOD `INVALID_STATE` (23) and subsequent
`fb_pan_display()` `BUSY` (4) failures. The flashed image was accepted on the
board: three OK gestures toggled OFF→ACTIVE→OFF→ACTIVE, the full splash
completed, and no EOD or pan-display fault appeared. The current image uses
AIE128 plus AIE context save
because the vendor vision libraries require it; this is a separate stability
gate from the earlier LVGL AIE experiment.

The initial hand-built whole-device image left unused NAND bytes as `0x00`,
which made YAFFS report `no more erased blocks` immediately after boot. The
corrected image initializes unused bytes to `0xFF`; a subsequent cold boot
mounted `/fs` and `/data` with 12,505 and 40,954 free blocks respectively and
produced no allocator-out message. Future manual full-image generation must
keep this erased-byte invariant.

## Requirements engineering decisions

### v188 low-noise mode and build retention

This section records historical v188 behavior. At that time
`G32S105_LOW_NOISE=ON` kept the on-screen monitor and reduced routine console
noise. The current production runtime removes the monitor UI, timer, histograms
and periodic PERF record; the option now retains only diagnostic log filtering.

The ABS/TC replacement uses the existing 36x36 A8 masks. Both objects are
hidden when inactive; fault/deceleration states show the original bright
`#ffb21f` glyph at full opacity. This preserves the earlier product behavior,
where an indicator exists only while its warning is active.

The 250 ms sequence also owns the masks while it is active. Previously every
10 ms telemetry update executed the normal `abs_fault`/`tyre_alert` fallback
and hid a just-shown glyph before it could be seen. v188 gates those fallbacks
on `s_decel_cycle_active`. A deadline handles timer pauses or mode transitions,
and the timer is explicitly stopped on stale/disconnect.

Christmas mode now starts and keeps the same ABS/TC alternation timer running
for the duration of the mode. It no longer executes a per-sample
`warning_abs_tc_set(false, false)` before the Christmas tell-tales.

Historical build cleanup kept `spl_with_zero.bin`, `g32s10_v1.bin`,
`CMakeCache.txt`, and hash manifests for v128-v177. Object trees, static
libraries, dependency databases, ELFs and maps are reconstructible and were
removed. Builds before v120 and their temporary cache moved through Trash were
permanently purged after compact release payloads and durable Hermes evidence
were confirmed.

Current build policy generates every V0/V1 artifact under
`<SDK>/proj/build/smart-two-wheeler-cockpit/` (the `build` directory beside
`imde.json`). Build products are never copied into `<workspace>/Hermes/artifacts`;
Hermes is reserved for non-build run evidence, previews, and logs. The SDK
build is the single current location for ELF, map, static archive, raw `.bin`,
and packed firmware outputs.

### SDK override boundary

The product plugin is the single owner of local SDK customizations. Source
and header replacements are copied under `smart-two-wheeler-cockpit/sdk_overrides/code`
and wired by `sdk_overrides.cmake`. Project configuration lives in
`config/`, the product `Kconfig`, and `imde-extension.json`; the project does
not carry a separate Kconfig override directory. The SDK itself is consumed
as the clean checkout.

The override CMake file is the authoritative manifest: it prepends override
include roots before SDK headers on V1 components, swaps exact SDK sources,
preserves source properties, registers `board_wifi.c` and the overridden
`board_pinmux.c`/`board_sfc.c` through the BSP target, supplies the SDK MSC
include directory to that BSP target, and fails configuration when a required
source/header or `LV_CONF_PATH` is missing. The old project-local
`middleware/fb` copy, diagnostic-only board/PWMA overrides, comment-only
root-stub override, and unreferenced override CMake/Kconfig/Markdown copies
were removed so there is one maintenance source.
The product-owned BT/IMAF component changes are mirrored under
`sdk_overrides/code/components/` (seven files after removing the disabled KWS
gain extension) and replace their matching sources in the
`imde_bt_service_v1` and `imde_imaf_v1` targets; the SDK `components` checkout
stays clean. The clean override rebuild is recorded in `CURRENT_STATUS.md`;
the V0 output matches frozen v219 byte-for-byte.

The 2026-12-22 cleanup returned three small SDK extensions to their public
users and removed two no-behavior source copies. The Bluetooth audio sink
keeps its non-consuming peek in `dashboard_bt_audio_sink.c` and reads the
public ring-buffer state directly; the display port performs per-row cache
maintenance through `sys_cache_data_clean_invalidate_by_addr()`. The
diagnostic-only `free` command override, the behavior-equivalent TNPU priority
copy, and the comment-only Wi-Fi source copy were removed. The product
`lv_conf.h` also drops the unused `LV_USE_DRAW_G32S10_IPU` macro, all built-in
Montserrat fonts, and the unused Flex layout. `LV_FONT_DEFAULT` is now `NULL`;
every rendered label sets an explicit file-loaded font. The override tree is
now 46 files, with the remaining entries corresponding to behavior-bearing
storage, display, Bluetooth, audio, board, and V0 changes.


### v183 supplied red-motif background

The user-supplied 1024x600 artwork replaces the former red-grid runtime
background. Its unchanged dimensions and speed/power centers allow the
existing dynamic layers to remain in place. The generation tools now consume
the explicit runtime PNG, rather than a historical intermediate image, and
emit both embedded firmware data and `/data` representations from the same source.

Verification compares the source, the decoded firmware BGRA stream, and the
`data/` payload byte for byte. The JPEG preview is derived solely for package
inspection.
The combined v183 firmware is
`build/v183-background-red-motif/artifacts/spl_with_zero.bin`, `5,965,060`
bytes, SHA-256
`1afbc61cfe6228413331941463ff5b62bdbd55c812f5e4eb18b80d8f5ff5f716`.
Workbench operation
`audit-v183-background-red-motif-20261215-094151` flashed and cold-booted the
image. Framebuffer samples at multiple background points matched the source,
and the user visually accepted the dynamic-layer alignment without changing
the existing layout coordinates.

The platform has different engines for different jobs. Use the least costly
engine that preserves the requested visual result:

| Requirement | Implementation route | Rejected route |
|---|---|---|
| Glass, translucent cards, shadows, antialiased text | ARGB8888 LVGL DIRECT into a DPU-owned frame; bake expensive material | XRGB does not reduce bytes; RGB565 compromises alpha |
| Values, arcs, needle, lamps | Bounded native LVGL objects with display-value deduplication | Full-screen redraw or per-frame CPU rotation of a map |
| Map travel and heading | `DEFERRED`; the current firmware creates no map object | Claiming the archived static screenshots implement travel |
| DIRECT frame synchronization | Dirty-rectangle CPU copy for small strips, I2D for suitable large rectangles | Routine full-screen ARGB copy |
| Large opaque scene plus transparent UI | IPU background plus one OSD layer, output directly to DPU | Using IPU as a general mask/gradient/small-task renderer |
| JPEG boot sequence | JPEGD to NV12 with bounded read-ahead and double buffering | Loading the full sequence or decoding dashboard frames |
| Video or future map texture resize | Scaler on Y/NV12/YUYV | Handing ARGB8888 to Scaler |
| CPU hotspot acceleration | Selective AIE/RVV experiment after pixel traffic is bounded | Assuming clock or compiler flags solve PSRAM bandwidth |

The current production baseline remains ARGB8888 LVGL DIRECT double buffering
with I2D outstanding=1. That value is a conservative scanout-protection
setting, not the SDK's general throughput recommendation.

### 2026-12-21 1080 MHz eFuse SPL decision

The latest SPL source (`origin/g32s10_spl`, commit `4ebc0a7`) was built with
`CONFIG_APLL_1080M=y`, `CONFIG_PSRAM_FROM_EFUSE=y`, and
`CONFIG_PSRAM_DLL_TRAINING=y`, then flashed as a full 128 MiB image. The
resulting image is not usable on this board: after the first eFuse PSRAM
authentication, the SPL aborted with:

```text
efuse read failed: unsupported read timing
segment: 0x00000284
```

The failure occurs in the `efuse_read_segment()` timing calculation before
the SPL can configure PSRAM. A 1080 MHz APLL must therefore be paired with a
compatible APLL/H2 divider or a different eFuse access timing; simply raising
the CPU clock is not safe. The 1080 MHz experiment, custom SPL artifacts, and
custom SPL directory were removed. The product configuration is back on the
SDK bundled 792 MHz eFuse SPL, which cold-booted with `CCLK=792000000 Hz`,
`APLL=792000000 Hz`, successful eFuse PSRAM training, both filesystem mounts,
and ARGB8888 direct DPU initialization. The detected PSRAM eFuse continuing
to report `W958D8N, 250 MHz` is the board's configured PSRAM parameter;
the production image reports 32 MiB and trains RDLL0/RDLL1/WDLL successfully.

### v219 media glyph and tyre-temperature correction

The media transport glyphs are generated at their display size rather than
downscaling a 38 px source. This keeps their edges crisp in A8 and makes the
previous symbol unambiguously left-facing. Their touch actions remain
`LDASH_MEDIA_ACTION_PREVIOUS`, `TOGGLE`, and `NEXT`, forwarded to the
corresponding SWTBT AVRCP commands.

The peak-power value moves from `y=486` to `y=492`. The tyre model derives
front/rear temperature from speed and power, starting at 26/27 C and clipping
at 65/70 C. The former model reached its high bound at ordinary demonstration
speeds and therefore produced an implausible 99 C display.

The temperature producer lives in V0. v219 separately rebuilds V0 as
`build/v219-v0/artifacts/g32s10_v0.bin`, embeds that path into V1, and verifies
the resulting board values. The final v219 image is
`build/v219-final/artifacts/spl_with_zero.bin`.

### v114 sparse-content and scheduling correction

The former 51-56 second FPS trough reproduced across `-Os`, `-O2`, no-LTO,
LTO, and display-path experiments. Those records always retained V0 at
48-50 Hz with fresh data, zero EOD wait, zero I2D errors, and zero DPU
underruns while CPU and dirty pixels fell. The trough was therefore sparse
visible content, not a hardware bottleneck.

The old `Pp` metric was also invalid: it measured submission to the next
`flush_wait` callback, so an idle gap before buffer reuse was reported as
presentation latency. v114 replaces it with `EODw`, measured only across
`lv_port_panel_wait_presented()`.

Three changes address the real workload:

1. V0 arms the sole CLINT one-shot deadline and enters WFI rather than
   spinning in five-millisecond slices. The final deadline check, arm, and WFI
   are one locally-masked critical sequence, preventing a timer IRQ between
   arm and sleep from leaving V0 asleep. `CONFIG_DRIVER_HRTIMER` is explicitly
   excluded because it owns the same hardware deadline.
2. The needle consumes V0's millimetres-per-second rate and publishes at most
   one angle per display period. Integer speed and 10 W power labels remain
   coarse display fields and no longer gate needle motion.
3. The demo curve retains a continuously changing, realistic low-speed power
   demand instead of a several-second near-static tail. The monitor is opaque
   and clipped on LVGL's top layer.

The v114 on-board 65-second run produced 47 FPS at 51 seconds and 49 FPS at
56 seconds, versus 16/11 in v104. Later active windows stayed at 47-49 FPS,
with a p50 of 49. Every sample had `source=V0`, fresh data, V0 at 48-50 Hz,
`EODw50/p95/min=0/0/0 us`, `clean_skip=1000`, I2D errors zero, and underrun
zero. A subsequent `display_diag` read EOD/committed/target `4695/4695`,
no frame in flight, I2D errors zero, and underrun zero.

The v105 compiler matrix remains the evidence for rejecting compiler flags as
the fix. `-Os`/LTO cold-booted with an illegal instruction; O2 and no-LTO did
not materially change the trough. LTO/O2 are retained only as the current
build experiment, not as a claimed source of the v114 gain.

The reusable analyzer accepts Workbench JSON `output`, parses `content_fps`,
uses the new `EODw` percentiles, and classifies the v114 final capture as
`PASS`: 13 samples, 47 FPS minimum, 49 FPS p50, zero EOD-wait p95, zero I2D
errors, and zero DPU underruns.

The bandwidth model explains why a compiler-only strategy cannot close large
gaps. A 1024x600 ARGB8888 frame is 2,457,600 bytes. At 50 Hz, scanout alone
consumes 122.88 MB/s. DIRECT synchronization of a large damage rectangle adds
a source read and an off-screen destination write before cache maintenance and
render accesses. The exact total depends on damaged pixels and clipping, so
record measured damage sizes and timings rather than treating a single
full-screen figure as the runtime requirement.

The normal V1 build enables FPU but not AIE. The SoC also provides the custom
G32S10 AIE128 vector extension. Gerrit change 4928 supplies a separately
maintained LVGL middleware implementation that replaces nine upstream draw,
conversion, and font units with AIE-assisted variants when AIE and context
saving are enabled. It directly covers the product's ARGB8888 destination and
coexists with DIRECT plus I2D: I2D still moves completed dirty regions into
the DPU-backed destination, while AIE accelerates pixel generation.

The upstream change combined the AIE kernels with compiler
auto-vectorization. That produced a reproducible early-boot stop at the first
`dashboard_run()` call on this board. The vendor integration metadata uses
`-fno-tree-vectorize`, so the SDK applies that option to the whole V1 target
when the AIE implementation is selected.
The historical AIE experiment used a separate defconfig. That configuration
is archived outside the v219 production tree.

v159 cold-booted and ran the dashboard at 48-49 FPS. Against adjacent v158
samples at the same clock, panel rate, assets, and workload, median CPU/GUI
fell from `34%/33.5%` to `32%/30%`, render p50 fell from `8 ms` to `6 ms`, and
render p95 averaged `11.5 ms` instead of `12 ms`. I2D errors and DPU underruns
remained zero. This is evidence for keeping AIE available as an experiment,
not yet justification for making it the default production configuration;
long-duration audio, touch, warning, splash, and reconnect acceptance remain.

The AIE experiment was closed before the v219 freeze. The supported
production configuration is `lcd_defconfig`; the production CMake path is
ARGB8888, LVGL DIRECT, I2D synchronization, O2, and a 50 Hz panel.

The SDK search found no reusable map, tile, vector-map, Skia, WebView, or
MapLibre Native renderer. Automotive SDK interfaces inform the architecture,
but MapLibre's GPU-vector renderer is outside this MCU's current software and
graphics stack. The map feature is currently deferred; if it is reopened, the
first candidate is an authored corridor and the second is a bounded
raster-tile cache.

## CarPlay, Android Auto, and phone map projection

The current G32S105 EVB is a vehicle instrument controller, not a complete
phone-projection head unit. Keep this boundary explicit:

| Layer | Owner in a certified projection product | Current EVB |
|---|---|---|
| Phone discovery, authentication, projection protocol, DRM and session recovery | Licensed phone-projection subsystem | Absent |
| H.264/HEVC decode | Projection module or SoM hardware decoder | No hardware H.264/HEVC decoder found |
| Decoded video transport | Module `CSI-2 TX`, DVP/BT.656, or USB UVC | Candidate consumer interfaces exist on G32S105 |
| Scale and compose | G32S105 Scaler plus IPU/DPU | Available, but the direct product path still needs an adapter |
| Instrument and warning layers | G32S105 V0/V1/LVGL | Available |
| Touch transport | Projection protocol supplied by the module | G32S105 can read touch, but no projection protocol exists |

The EVB Type-C path exposes USB0 and uses 5.1 kOhm CC pulldowns. It therefore
presents a USB device/UFP for flashing and gadget use; it cannot directly
supply host VBUS to a phone or UVC source without board changes or an external
powered host arrangement. The SDK has device, host, and dual-role USB support,
but the current product defconfig does not enable a projection transport.

Local performance rules out a native video receiver in the current firmware:

- TinyH264 measured 7.7 FPS at 1280x720 and requires 5.82 MiB working memory.
  It is Baseline/Constrained Baseline, CAVLC, I/P-frame software decode and
  does not provide the codec/profile coverage expected from a vehicle
  projection receiver.
- JPEGD measured 70 FPS at 1920x1080 NV12, making MJPEG a practical fallback
  when a certified module or product-owned companion supplies JPEG frames.
- Scaler consumes Y/NV12/YUYV, never ARGB8888. VIC can accept YUV video, and
  DPU/IPU can present compatible surfaces without an ARGB round trip.
- The IPU guide measures 38.53 FPS for a 1280x1280 NV12 background with a
  1280x720 ARGB overlay. That is enough evidence to prototype a 720p30
  "video background plus instrument UI" route, but not proof that the current
  DIRECT ARGB dashboard can coexist at 45 FPS. The production adapter must
  use IPU-DPU direct output or another ownership model whose end-to-end
  latency and underrun behavior are measured on this 1024x600 panel.
- The current DPU scans two 1024x600 ARGB8888 DIRECT frames at 50 Hz. A
  projection mode must reserve a dedicated continuous frame pool rather than
  allocate or transform every incoming frame from the shared heap.

### Supported projection routes

1. **Licensed projection subsystem + decoded-video consumer.** This is the
   only preferred basis for genuine CarPlay or Android Auto. The subsystem
   owns the phone link, Apple/Google-authorized projection implementation,
   codec hardware, audio and touch mapping. Its decoded output must be
   available as a documented CSI-2 transmit, DVP/BT.656, or UVC stream; a DSI
   output intended for a panel cannot be attached directly to G32S105 CSI.
   The first integration target is 1280x720p30 YUV422/NV12. G32S105 then owns
   VIC/JPEGD reception, scaling, instrument composition, panel timing, and
   fault recovery.
2. **Product-owned phone companion map projection.** A companion app sends a
   bounded map viewport, tiles, vehicle pose, and optional JPEG/MJPEG updates
   using a versioned protocol. Interactive map changes stay data-driven and
   low-rate; video motion uses JPEGD, not LVGL image transforms in the render
   path. This route provides a convincing IMSPEED map-rendering demonstration
   without claiming CarPlay or Android Auto.
3. **Complete projection module drives a viewport or panel.** This has the
   smallest protocol risk but moves composition and failure recovery outside
   the instrument. Use it only if the certified module cannot expose decoded
   frames and touch injection to G32S105.

Do not add a native projection stack or reverse-engineered receiver. Apple
vehicle support is obtained through MFi authorization and product
certification. Android's public material covers phone applications and the
Desktop Head Unit test environment; it is not a production head-unit receiver
contract. AOA and UVC are transport technologies and do not imply Android
Auto or CarPlay compatibility.

### Projection integration gate

Before committing product code or selecting hardware, obtain from the
subsystem supplier:

- written scope for Apple MFi/CarPlay and Android Auto authorization covering
  this product brand, manufacturing, sales region, and OTA model;
- exact electrical output: CSI-2 TX lane/clock limits and format, or DVP
  timing and pins, or UVC version and descriptors;
- video format, resolution, cadence, color order, stride, buffer count,
  ownership, frame sequence, timestamp, and reconnect behavior;
- touch and button injection API, including coordinate transforms, pressure,
  multi-touch, cancel, safety-area changes and accessibility input;
- audio routing contract that can coexist with the existing IMAF/PWMA product
  audio service;
- reference firmware and a stand-alone source that proves video and touch
  without G32S105.

Then build a bounded product proof of concept with one USB-powered source,
one 720p30 stream, one touch path, and no wireless or secondary-display scope.
Acceptance requires 30 FPS source continuity, instrument updates at or above
35 FPS, `underrun=0`, no black frames or tearing, correct touch alignment,
audio without IMAF/PWMA faults, and recovery after source disconnect. Only
after that pass should wireless phone link, navigation metadata, instrument
map streaming, or CarPlay Ultra be considered.

External policy references:

- https://developer.apple.com/carplay/
- https://mfi.apple.com/en/how-it-works.html
- https://developer.apple.com/documentation/carplay
- https://developer.android.com/training/cars/platforms/android-auto
- https://developer.android.com/training/cars/testing/dhu
- https://source.android.com/docs/core/interaction/accessories/aoa

## Deferred map architecture

The visual map is paused by the 2026-12-14 product decision. The current
dashboard does not create a map object, does not compile its renderer or pose
assets into the firmware, and makes no active map pose update or orientation
call. Its source, generated images and tools were archived outside the product
tree; no map implementation is part of the product source baseline. At the
telemetry boundary, V0 still publishes its existing turn state and
`turn_phase_ms`; those fields remain available to the instrument and future
consumers.

The archived candidate was not an offline-map renderer. It was a 304x224
decorative bitmap with six pre-rotated images. V0 owns the lamp state and
local `turn_phase_ms`; the inactive V1 helper used a phase table and had no
private map turn timer. The marker remained pinned at card pixel `(143, 165)`,
and speed or distance did not move the map.

Two product gaps remain:

1. **Coordinate model:** the marker is not placed in map coordinates, so it
   cannot remain attached to a road while the camera translates or rotates.
2. **Visual meaning:** switching screenshots by angle does not represent
   travel. Speed-dependent distance must translate the map relative to the
   vehicle.

If map work resumes, keep map data, camera, positioning, and overlay contracts
separate:

| Layer | Owner | Responsibility |
|---|---|---|
| Map data | Offline asset builder or tile store | road geometry, hierarchy, lane attributes, labels |
| Vehicle pose | V0 | map-space position, heading, speed, sequence, timestamp |
| Camera | Map renderer or V0 policy | center, zoom, azimuth, pitch, update sequence |
| Vehicle marker | V1 map layer | bounded glyph, normally fixed at the viewport center |
| Instrument tell-tales | V1 instrument layer | lamps and warnings from V0 status |

The former product policy kept the vehicle marker at the viewport center.
That design would move the map beneath the marker to keep damage bounded.

### Deferred embedded map approaches

Automotive map SDKs normally expose a map view with a camera, map sources and
styles, and a separately positioned user-location layer. TomTom's map matching
documentation explicitly interpolates between location updates for smooth
display and snaps the chevron to road geometry. Mapbox and MapLibre expose
center, zoom, bearing, source, style, and layer controls; their client engines
rely on GPU-oriented graphics stacks. Their public interfaces are useful
architecture references even though their renderers are not proposed as direct
G32S105 dependencies.

If map work is reopened, use one of these implementation tiers:

| Tier | Renderer | Best use | Main limitation |
|---|---|---|---|
| A: authored corridor | crop and pan a larger pre-baked map under a fixed marker | a future 1024x600 demo and one route | free roaming |
| B: raster tile compositor | cached raster tiles and bounded pan | a larger authored demo area | labels/styles and cache management |
| C: applied vector renderer | tessellation or road strips rendered into bounded layers | authored offline regions | CPU and memory cost |

LVGL 9.5 has no built-in map-data provider. Its image and scroll primitives
can display prepared map content, but they do not turn road data into a styled
map. Scaler accepts Y/NV12/YUYV and cannot resize an ARGB8888 map. I2D
supports rectangular copy and orthogonal rotation, not arbitrary-angle camera
transforms. IPU performs one overlay over one background and color conversion;
it is not a vector map rasterizer. JPEGD decodes cold images and cannot supply
every moving frame.

If map scope is reopened, the former plan selects Tier A as the first
implementation:

1. Author one map corridor substantially larger than the central viewport.
2. Assign roads and lanes map-space coordinates.
3. V0 integrates travel distance to move the vehicle pose along that route,
   and emits heading plus sample sequence.
4. The renderer calculates camera center and azimuth from the pose.
5. Quantize or pre-render camera poses at an affordable cadence; update only
   the newly exposed viewport region.
6. Keep the vehicle marker at a fixed screen point and rotate its glyph from
   heading.
7. Keep indicators, navigation status, warnings, and text outside the map
   renderer.

A later Tier B study may use cached raster tiles if free roaming is required.
Tier C is justified only after the product needs vector styling over a large
region and measured CPU/PSRAM capacity supports it.

### Deferred map experiments

No map experiment is part of current scope. If map work resumes, use the same
V0 pose trace and central circular viewport for every test:

1. Straight travel at constant speed with a north-up camera.
2. Straight travel with a heading-up camera.
3. Authored left and right turns with the fixed-center marker.
4. Stop and restart, including stale V0 and dropped-sample recovery.
5. Camera-angle quantization from 6 degrees down to 2 degrees.
6. Oversized source crop with integer pan versus CPU image transform.
7. Map-tile/cache hits and misses while the latency histogram is active.

For each run, log source coordinates, camera pose, vehicle pose, V0 sequence,
storage bytes, map-render writes, damaged pixels, I2D extent/time, CPU, render time,
present FPS, DPU wait, and underrun. A map result passes only after the visible
direction, road alignment, clipping, and no-route-content checks also pass.

### External architecture references

- TomTom map matching:
  https://developer.tomtom.com/navigation/android/guides/navigation/map-matching
- Mapbox GL camera and client-rendered sources:
  https://docs.mapbox.com/mapbox-gl-js/guides/
  and https://docs.mapbox.com/mapbox-gl-js/api/map/
- MapLibre Native development documentation:
  https://maplibre.org/maplibre-native/docs/book/
- HERE SDK map view, map items, and offline-data overview:
  https://www.here.com/docs/bundle/sdk-for-android-navigate-developer-guide/page/topics/concept/map-view.html
- MapLibre Style sources and layers:
  https://maplibre.org/maplibre-style-spec/
- MapLibre GL map/camera API:
  https://maplibre.org/maplibre-gl-js/docs/API/classes/Map/
- HERE map, camera, items, and offline data:
  https://docs.here.com/here-sdk/docs/android-maps
  https://docs.here.com/here-sdk/docs/android-camera
  https://docs.here.com/here-sdk/docs/android-map-items
  https://docs.here.com/here-sdk/docs/android-offline-maps
- Qt Location map camera and geographic items:
  https://doc.qt.io/qt-6/qml-qtlocation-map.html
  https://doc.qt.io/qt-6/qml-qtlocation-mapquickitem.html
- OSM raster tile naming and provider policy:
  https://wiki.openstreetmap.org/wiki/Slippy_map_tilenames
  https://operations.osmfoundation.org/policies/tiles/
- Android automotive template/surface separation:
  https://developer.android.com/reference/androidx/car/app/navigation/model/NavigationTemplate
  https://developer.android.com/reference/androidx/car/app/SurfaceCallback

These are architecture references only. None of these GPU-oriented SDKs is
assumed to compile or run on G32S105.

The common architecture across these systems separates map source, style,
layers, camera, projected location/items, cache and the host UI surface.
Offline mode changes the source provider; it does not change camera, marker,
layer or UI semantics. On the MCU this becomes:

```text
V0 pose/sequence -> camera policy -> authored-corridor viewport
                                    + map-space vehicle marker
                                    -> LVGL/DPU presentation
```

The low-end implementation order is authored corridor, bounded raster tiles,
then a narrowly defined authored-vector renderer. A full generic vector map
engine is excluded until the platform has a proven graphics backend and the
memory/bandwidth budget has been measured.

## Dashboard data and stale-state acceptance

The vehicle values are already produced by V0 and forwarded through a
fixed-size IPC sample. Their relationships are a test contract:

- Power changes acceleration; integrated speed changes trip distance and
  odometer.
- Observed top speed and peak power are monotonic maxima for the run.
- Battery energy changes from drive/regen power; SOC feeds pack voltage, range,
  and alerts.
- Tyre load, temperature, and pressure relationships stay bounded.
- V1 converts units once at the transport boundary and does not synthesize an
  alternate source.
- A stale link cannot leave an indicator, warning pulse, or other transient
  state advancing independently.

Use one V0 sequence trace to compare displayed values with raw telemetry. Test
source loss after every active transient class begins, especially a turn,
high-beam double flash, and ABS/TC alternation. Acceptance requires a named
stale policy and no hidden UI fallback.

### Implemented data-path corrections in v94

The v94 data-model revision, carried into v104, corrects the prior
display-affecting defects:

1. **Temperature units:** tyre temperatures stay integer degrees Celsius end to
   end and use the invalid-value sentinel for hidden placeholders.
2. **Range baseline:** consumption uses energy and distance measured over the
   same interval, replacing the mismatched boot/counter baseline.
3. **Status width:** `status_flags` is 16 bits in the same 64-byte ABI, so
   warning bit 8 and VALID/STALE survive the V0/V1 round trip.
4. **Sequence zero:** a separate `has_applied_sequence` flag makes first
   sequence zero valid and idempotent.
5. **Pre-data and reconnect:** `WAIT` renders explicit placeholders; reconnect
   applies the latest snapshot without replaying missed transients.

The 400 ms stale timeout keeps the last continuous values, stops turn and
warning transients, cancels pending edge presentation work, and exposes
`STALE`. There is no current map object or pose to reset. A subsequent fresh
sample converges to the latest V0 state. Retaining a same-image physical
`WAIT→V0→STALE→V0` trace is still required before this path is `DONE`.

### ABS/TC deceleration and turn-edge transition

The current workspace uses the unquantized V0 `speed_mmps` rate for automatic
deceleration effects. It maintains a rolling history of 25 samples (about
500 ms at 50 Hz), compares the mean before the newest sample against that
sample, and retains the existing 2 km/h trigger threshold while speed remains
at or above 15 km/h. Because LVGL logic runs entirely on V1, this history is
sampled from each fresh V0 snapshot in UI timer context; V1 does not move the
simulated speed source out of V0. A qualifying sample starts four 250 ms
alternating ABS/TC states; the active-cycle guard prevents a later dense
sample from restarting the sequence, and the 1.8 s window prevents immediate
repeat activation. Computing this from rounded 0.1 km/h telemetry can delay or
erase the expected step.

Turn entry is a single presentation transition. The UI clears both warning
visibility flags, selects the turn mode, and applies the left and right A8 edge
states in the same LVGL call. This matters because applying only the active
green side first can leave an already visible red mask in the same scanout
frame. While either turn flag is active, neither red edge may be displayed.
When both left and right flags arrive together, the UI treats the input as
invalid and resolves both turn edges to dark.

The v123 cold boot demonstrated an automatic deceleration sequence in the
on-board serial trace: `ABS -> TC -> ABS -> TC` at 250 ms intervals, followed
by both lamps hidden. The v122 framebuffer sequence demonstrates the same
regenerated 36 x 36 masks visually. The retained combined acceptance remains
`VERIFY / 待验证`: the user must accept the final continuous physical footage,
including deceleration, left/right turns with no residual red edge, and
red-warning recovery after each turn when speed remains above 60 km/h.

## Future command ownership

Touch and voice are intent sources; neither owns vehicle state:

```text
touch/button -> intent
voice KWS -> parsed intent
physical/CAN input -> intent
                       |
                       v
              V0 serialized state
                       |
                       v
              telemetry stream plus future optional pose
                       |
                       v
            V1 instrument view
```

The command model needs source priority, duplicate suppression, cancel
semantics, and an idle timeout for latched indicators. The simulated input uses
the same interface, so the demo and a later physical input cannot silently
develop different behaviour.

### Implemented MPU6050 adapter

v144 contains the first board-proven MPU6050 adapter. The sensor path runs in
V0 so the display never becomes a second vehicle-state owner:

```text
raw gyro sample
  -> bias-corrected, filtered yaw-rate signal
  -> configurable threshold + confirmation timer
  -> Intent { TURN_LEFT, TURN_RIGHT, TURN_OFF }
  -> V0 command arbitration
  -> authoritative vehicle turn state
```

Automatic detection uses yaw rate from the gyroscope. Accelerometer tilt is not
a substitute for heading rate. The current adapter includes stationary bias
calibration, axis/sign mapping, deadband, confirmation delay, release
hysteresis, sensor health, and recovery. Manual-override arbitration remains
future command work.

The historical paragraph above describes the v144 prototype. The 2026-12-21
v219 restore uses the same software-I2C path and the settings table below;
physical rotation acceptance remains a separate check from storage bring-up.

Current adapter settings are:

| Setting | Initial value | Adjustment |
|---|---:|---|
| selected bus | PA00 SCL / PA01 SDA, software I2C | keep transfers bounded in V0 |
| selected address / ID | `0x68` / `0x68` | primary address found on the board |
| selected axis | Z | mounting acceptance still uses physical rotation |
| bus rate / range / filter | 100 kHz / ±500 deg/s / 42 Hz DLPF | current initialization |
| sample rate | 50 Hz | drive from scheduler/queue budget |
| stationary calibration | 100 accel + 128 gyro samples (about 4.56 s) | current v219 restore |
| deadband | 1 deg/s | measured noise floor |
| low-pass | 3-sample median + `shift=2` | current implementation |
| enter threshold | 4 deg/s arm, 5 deg/s enter | current v219 restore |
| release threshold | 2.5 deg/s | hysteresis below enter threshold |
| confirmation time | 300 ms, 6 deg enter angle | reject short steering corrections |
| release time | 350 ms after a 500 ms minimum hold | prevent blink chatter |
| explicit-input priority | always above auto | manual/voice/CAN wins |

The 2/12/5/400/600 ms settings are configuration defaults, not accepted
motorcycle thresholds. The v144 board capture proves detection, ID, calibration
completion, fresh sampling, and a clear resting state:

```text
bus=1 init=0 i2c=0 addr=0x68 id=0x68 h=1 cal=200/200 axis=z
bias10=-15 yaw=0 turn=0 cand=0 err=0 rx10=-41 ry10=-34 rz10=-15
```

The `rz10` diagnostic is quantized in tenths of a degree per second. Its value
is close to `-1.5 dps`, matching the integer calibration average `bias10=-15`. Their difference is below the 2 dps deadband, so the
corrected/filtered rate remains zero while stationary. A physically rotated
board must still prove the side mapping, threshold crossing, confirmation
delay, status bits, lamp/audio consumer path, and release. The complete
detection-to-acceptance chain is therefore `VERIFY / 待验证`.

The V0 image is bare-metal with `CONFIG_OS_BACKEND_BAREMETAL`; the existing
high-level `MIDDLEWARE_I2C` wrapper depends on `OS_API`. v144 uses direct
GPIO/software I2C calls from V0's periodic loop instead of copying that V1-only
wrapper. A transfer failure marks the sensor unhealthy, clears turn transients,
and schedules bounded recovery. Do not block the vehicle telemetry loop
indefinitely on I2C.

The v178 V0 routing keeps the same direct GPIO/software-I2C and bounded
recovery design while removing unused diagnostics. UART, console, shell, the
periodic MPU text formatter, and its UART writes are disabled. The kernel boot
marker remains in the V1 log, and `dashboard_mpu6050_get_status()` remains the
structured access path for the turn controller.

v178 adds a V0 presentation generator that is intentionally faster than the
physical model. It uses per-field cubic smoothstep segments (`start`, `target`,
elapsed and duration) rather than stepping a whole set of values every 240 ms.
Speed and power traverse a short segment at 50 Hz, while odometer, range,
battery, voltage, tyre pressure and temperature use longer segments. The V1
needle continues to consume the unquantized 50 Hz value directly; it does not
add a second interpolation stage.

Each of the ten lamp masks has its own 180-700 ms countdown. Turn state is a
three-state off/left/right signal, so several complete indicator cadences can
finish before another direction is selected. The ordinary speed-edge warning
timers remain paused while Christmas mode owns the tell-tales.

The v178 V0 image has `35,804` file bytes, `.text=34,916`, `.data=888`, and
`.bss=26,804`, with SHA-256
`5e4f7517638f0d80d2372734df46b636d910878176deefbe87c4176d741fe831`.
The configured 8 KiB user stack, 4 KiB IRQ stack, 4 KiB uncached IPC area and
4 KiB user heap fit. Keep the existing SDK HAL/state/assert checks enabled;
their safety value outweighs the remaining 1-2 KiB of possible reduction.

The V1 image was cold-booted as
`build/v178-christmas-cubic-ui/artifacts/spl_with_zero.bin`. It embeds the v178
V0 byte sequence exactly once at offset `0x1a2224`. The board sustained
`source=V0 fresh=1`, `v0_fps=49-50`, 48-49 content FPS over a 150-second run,
zero I2D errors, and zero DPU underruns.

### v182 Christmas symmetric random walk

The v178 Christmas noise generator computed a value in the interval
`[-step, 0]` and added it to the current value. Every field therefore formed
a downward-only random walk. Speed and recharge-aware power were the most
visible cases: both eventually reached zero and stayed there, while the
independently timed lamps continued to blink.

The v182 generator samples `[-step, +step]` with integer modulo
`2 * step + 1`. A zero sample is allowed because later samples can move in
either direction, so the lower bound is no longer absorbing. Christmas entry
also clamps the initial speed to `0..80 km/h` and power to `0..3500 W` before
Q8 conversion; the physical model can be regenerating when the mode begins.
The same initializer limits signed Q8 fields to `INT32_MAX >> 8` before
conversion, avoiding undefined shifts for large distance-like values.

The V0 result is `35,896` file bytes and SHA-256
`311f70339787757f0fedfb534bd87f06fbadbf9071c019430c65e6d8e6192008`.
The V1 combined image is `5,965,060` bytes and SHA-256
`1901bef13380f2515f23e9dc19c9accc276050d42c272bca3855eb3d09745cc3`;
it embeds the exact V0 sequence once at offset `0x1aa224`. The final image
removes the bench-only `christmas_toggle` shell command and its V1 helper.

Framebuffer evidence separates data correctness from timing perception:
six pointer reads moved through distinctly different bounding boxes, twenty
power-label captures produced nineteen unique frames, and two upper-arc
captures changed 734 pixels. A normal-mode performance sample remained at
`source=V0 fresh=1`, `v0_fps=49`, 48 content FPS, zero I2D errors and zero
underruns. UART frame captures are intentionally small because large serial
transfers temporarily reduce the measured content rate while the command is
running.

## Versioned real-data interface

The existing 64-byte, 50 Hz demonstration packet is acceptable as a migration
bridge, not as the final input interface. Speed, optional future pose, motor
telemetry, battery telemetry, slow totals, events, commands, and
acknowledgements have different rates, owners, and failure modes.

Use this ownership chain:

```text
raw source -> normalize -> V0 authoritative state
                              |
                              +-> versioned snapshots/events
                              +-> command arbitration and ACKs
                              |
                              v
                    V1 merged receive state
                              |
                              v
                  render-only dashboard adapter
                              |
                              v
                           LVGL view
```

Drivers expose normalized interfaces. They do not include `dashboard_*` or
`lvgl.h`. V1 does not select a speed source, derive faults, choose turn
ownership, or invent deferred map motion.

### Message family

All payloads are fixed-size, little-endian, explicitly serialized and shared a
16-byte header: `schema_major`, `schema_minor`, `sequence`,
`sample_time_ms`, and `boot_id`.

| Message | Direction | Rate | Intended data |
|---|---|---:|---|
| `FAST_STATE` | V0 -> V1 | ~50 Hz for the current demo; target contract stays about 40 Hz plus V1 interpolation | speed, selected drive power, accelerations, yaw rate, lean, controls, turn/light and aggregate alerts |
| `POWERTRAIN_STATE` | V0 -> V1 | ~5 Hz + change | motor and battery values, states and detailed fault bits |
| `POSE` | V0 -> V1 | <=10 Hz + change | Optional future GPS/fused pose, map x/y, heading, route progress, map revision |
| `SUMMARY` | V0 -> V1 | ~1 Hz + change | odometer, trip, range, top/peak, consumption and tyre data |
| `EVENT` | V0 -> V1 | edge | one-shot DTC, command result or UI notification |
| `COMMAND` | V1 -> V0 | intent | request ID, source, TTL, operation and arguments |
| `COMMAND_ACK` | V0 -> V1 | per request | disposition, reason, result and resulting state sequence |

The 512-byte IPC ring has 504 bytes of business payload. Keep each fixed
snapshot at 64 bytes or less, leave room for burst events and ACKs, and use no
more IPC message types than the current eight-handler limit permits.

`FAST_STATE` carries only smoothly visible fields. Motor RPM, pack current,
SOC, SOH, temperatures, detailed faults, slow totals and raw MPU axes stay out
of this stream. `drive_power_w` in the fast state is the canonical selected
vehicle power; detailed motor and battery values remain in powertrain.

If map work resumes, `POSE` is the only source for map camera translation and
heading. V1 may
interpolate between adjacent pose sequences, but it may not derive another
three-second turn trajectory from lamp state. `map_id` or `map_revision`
changes reset map-cache and interpolation anchors.

`SUMMARY` removes slow totals from high-rate traffic. Vehicle position and motion
use metres/millimetres, pressure uses kPa, temperature uses tenths of °C, and
angles use tenths/hundredths of a degree. Wall time belongs to a V1 time
service rather than every vehicle snapshot.

### Validity, sequence, and staleness

- Each message type has its own sequence; missing messages increment a gap
  counter but do not stop use of later snapshots.
- Sequence zero is valid. Receivers retain an explicit `has_rx` flag.
- A per-stream receive age uses V1 local monotonic time. A validity mask states
  whether the field or source is valid; freshness and validity must both pass.
- Initial timeout candidates are 150 ms for fast state, 500 ms for pose,
  750 ms for powertrain, and 3 s for summary. These must be calibrated to real
  source rates.
- On fast-state stale, stop blink/pulse transients, mark motion unavailable,
  and do not treat the final values as current. If a future map is active, on
  pose stale stop map motion and interpolation. On powertrain stale, mark
  unavailable without clearing a previously latched safety fault.
- A changed `boot_id`, sequence rollback, or session reset clears merged state,
  event deduplication, and display interpolation anchors.

### Snapshots, events, commands, and ACK

Snapshots are idempotent, latest-wins state. Events are edge notifications and
carry an ID and TTL; losing an event cannot corrupt current state. Turn ON/OFF
state belongs in snapshots, never only in events. Blink phase is a V1
presentation detail.

A command includes request ID, source, opcode, TTL, and arguments. Successful
IPC insertion means only "sent". V0 validates source permission and state,
deduplicates `(client_boot_id, request_id)`, applies the command, publishes the
resulting state snapshot, then returns `COMMAND_ACK` with
`ACCEPTED/APPLIED/REJECTED/FAILED/DUPLICATE/EXPIRED`, a reason and the
resulting state sequence.

Command priority is local safety protection, physical/hard-wired input,
authorized UI/voice/CAN intent, then demo/test. V0 maps permissions from the
actual endpoint and opcode; a numeric priority supplied by V1 is not trusted.
Use explicit `SET_LEFT`, `SET_RIGHT`, and `CLEAR`, not `TOGGLE`.

Retry with the same request ID after 150-200 ms and expire after roughly 1 s.
V0 caches recent command results so a retry cannot execute twice.

### Compatibility and code boundaries

- Reject mismatched `schema_major`; add `schema_minor` extensions only through
  reserved fields.
- Never serialize C padding, `bool`, enum storage or pointers as wire ABI.
- Add a `FAST_STATE_V2` type rather than changing the size of a released type.
- Keep bounded static queues and deduplication tables. A ring overrun discards
  the oldest replaceable snapshot but never silently loses commanding state.
- Use a temporary dual-read migration where V1 accepts both the old 64-byte
  packet and the new fast-state stream. Remove the legacy publisher after all
  consumers and fault paths switch.

Suggested module boundary:

```text
vehicle/protocol/vehicle_wire_v1.[ch]
vehicle/sources/{mpu6050,motor_can,bms_can,gps}.[ch]
vehicle/normalize/{imu,motor,battery,pose}_signal.[ch]
vehicle/core/vehicle_state.[ch]
vehicle/commands/vehicle_command_service.[ch]
vehicle/link/vehicle_v0_tx.[ch]
vehicle/link/vehicle_v1_rx.[ch]
vehicle/state/vehicle_rx_store.[ch]
dashboard/dashboard_state_adapter.[ch]
dashboard/dashboard_view.[ch]
```

## Evidence hierarchy

Use evidence in this order:

1. Measured behavior of the current G32S105 image.
2. The vendored G32S10 SDK documentation, headers, examples, and drivers.
3. LVGL 9.5 documentation and source shipped in this SDK.
4. Public Ingenic or LVGL material when it matches the local version.
5. Community reports as hypotheses only.

The network is not available from every host. Public links are included for
cross-checking, while exact version-specific behavior is also verified from
the local SDK.

## Correct platform model

The current system has:

- One V0 SRAM producer that owns the simulated vehicle state.
- One V1 RTOS/LVGL consumer that owns presentation and UI input.
- Two 1024x600 ARGB8888 DPU scanout buffers at a 4096-byte stride.
- A 50 Hz panel baseline, limiting sustainable presentation to roughly 50
  updates per second.
- One 200 MHz PSRAM channel shared by CPU rendering, I2D, IPU, JPEGD, and DPU
  scanout.
- Hardware engines with different jobs:

  - DPU scans composed pixels to the display.
  - I2D rotates, mirrors, and copies whole pixel planes.
  - IPU composites a background with one OSD layer / alpha blend or converts
    color space; regular product limits are documented as 1280x1280 in the
    SDK performance guide.
  - MSCALER resizes single-plane Y, NV12, or YUYV images.
  - JPEGD decodes baseline JPEG to Y, NV12, or YUYV.

DMA is not a general alpha compositor. I2D is not a full LVGL renderer. IPU is
not a transparent replacement for software text, masks, rounded corners,
gradients, or arbitrary blend modes.

## Display-path implementation

Keep LVGL DIRECT rendering into the DPU-owned frames. This matches the LVGL
9.5 display guidance:

- DIRECT renders only invalidated regions into the correct locations of a
  screen-sized buffer.
- With two DIRECT buffers, LVGL synchronizes damaged regions to the other
  buffer and then flushes by changing the displayed frame.
- FULL mode redraws the full screen for every invalidated pixel and is not a
  production candidate here.
- PARTIAL can use smaller render buffers but then requires copying each dirty
  region into the scanout frame. It remains an experiment for reducing
  staging memory, not an assumed speedup.

Current implementation supplies the DPU frames as LVGL buffers and uses a
custom draw-buffer copy hook for I2D/C++-safe dirty-area synchronization. The
hook must preserve LVGL's DIRECT semantics for every copy caller, including
small areas and image/cache internals. The next review must instrument and
verify callers before expanding or removing this hook.

Current source review confirms the call path: LVGL 9.5 calls
`lv_draw_buf_copy()` in `lv_refr.c` to synchronize the invalidated DIRECT
region to the second frame. The port overrides the global `buf_copy_cb`, then
performs bounded rectangle cache maintenance and an I2D 0-degree copy above a
16,384-pixel threshold. Narrow strips and non-DPU buffers use CPU copy.

The implemented producer contract removes the duplicate maintenance sweep only
when the caller can prove that the complete internal frame is clean. For a
4096x600 ARGB frame, the fallback full-plane sweep covers 2,457,600 bytes.

The v94 path is:

1. Time the DPU commit-side clean.
2. Mark pixels clean only from the LVGL DIRECT path after every damaged
   rectangle has been maintained.
3. Pass the one-shot `FB_PAN_FLAG_INTERNAL_FRAME_CLEAN` hint for that exact
   presentation.
4. Skip the duplicate full-plane sweep only when the hint is present and the
   frame is an internal memory frame.
5. Keep the existing clean for splash JPEG output, external/user memory layers,
   scroll source-to-destination copies, non-memory producers, first-frame
   maintenance, and any producer without the guarantee.
6. Report LVGL clean and commit clean separately in the monitor and UART.

The one-shot flag applies only to the current submission and never changes a
producer's default policy.

This is an application-specific acceleration of a documented LVGL operation,
not an unsupported private renderer. Its risk is scope: because the hook is
global, every draw-buffer copy must remain safe. The benchmark must distinguish
DIRECT synchronization copies from image decoder, canvas, and other callers.

Refresh work is dirty-region driven. LVGL's display refresh timer runs at the
panel period, checks whether invalidation was accumulated, prepares the target
frame, and synchronizes only pending dirty regions. It does not redraw the
entire UI merely because time has passed.

The SDK I2D guide lists 1920x1080 ARGB8888 transform at 14 fps and recommends
starting concurrency tuning with outstanding=16 before balancing I2D against
IPU. The current value of 1 is a scanout-protection setting, not a universal
optimum. Compare 1, 4, 8, and 16 under fixed load while measuring both DPU
underrun and I2D latency.

The public I2D benchmark does not predict every small dirty region: the former
304x224 ARGB8888 map view was about 273 KiB per layer. The SDK's
cache-maintained ARGB8888 reference measures 31.11 ms / 32 FPS at 1280x720,
55.11 ms / 18 FPS at 1280x1280, and 69.23 ms / 14 FPS at 1920x1080. Measure the
actual rectangle size used by each dashboard operation rather than
extrapolating from the externally archived map assets.

Default cache maintenance in the SDK I2D guide can add about 47 percent to a
single transform. The LVGL port performs narrower rectangle-level maintenance
and calculates its I2D timing after that explicit preparation. Do not re-enable
the middleware's blanket cache maintenance on the same buffers.

The SDK documents IPU as one OSD overlay over one background, typically
outputting in the background format, and gives about 25.95 ms for a
1280x1280 NV12 background with a 1280x720 ARGB8888 overlay plus software,
cache, and wait overhead. A 1024x600 composition is smaller, but the measured
IPU latency, double-buffering, and bus contention must be compared with the
software path for actual draw tasks. The IPU is not suitable for every small
label or mask task. Use it only for large, compatible composition jobs whose
buffer format and alpha convention are already validated.

The local IPU middleware also supports a continuous refresh mode and a direct
output route to the DPU. Those are platform extensions, not general LVGL draw
semantics. If used, a dedicated compositor must own the background and overlay
buffer lifetimes until the DPU frame completes. Do not submit continuous IPU
frames while LVGL is also using those same DPU surfaces as its render target.

The official DPU performance page records an IPU-to-DPU direct path with an
ARGB8888 background and an NV12 foreground on a 720x1280 TFT. The composition
result is not written back to PSRAM, and the run reports no underrun, size
error, or EOD timeout. The local `tft_passthrough_argb` test exercises the
1024x600 ARGB8888 direct path. These prove a candidate route, not current
product integration.

The high-level IMVF graph still rejects `IPU_DPU`,
`IPU_FB_CONTINUOUS`, and `IPU_LCD` as `NOT_SUPPORTED`. A product adapter may
use the lower-level `im_ipu`, FB direct-layer, and DPU interfaces, but the plan
must not claim IMVF already supplies this route. Keep the first PoC below IMVF
graph integration so format, ownership, and failure handling are proved before
extending the general display framework.

`lv_port_overlay` supplies a producer/consumer lease model for exposing a
complete LVGL frame, but its demonstration composes through IPU into an ARGB
result in PSRAM and then submits that result to the display. It is a lifecycle
reference, not proof of the no-write-back direct path.

The SDK IPU LVGL draw unit is a separate experiment. Its current narrow
backend stages source and destination pixels and adds PSRAM traffic. Keep
`G32S105_LVGL_IPU=OFF`. The unused `LV_USE_DRAW_G32S10_IPU` macro was removed
from the product `lv_conf.h` during the 2026-12-22 configuration cleanup.

### Required display experiments

Run these as controlled A/B configurations with the same dashboard motion,
turn schedule, monitor, panel rate, CPU clock, image hash, and duration:

1. Producer-clean fast path versus forced full-frame clean.
2. I2D outstanding = 1, 4, 8, 16 after the cache experiment.
3. Small-copy CPU threshold = 16,384 px; test 8,192 and 65,536.
4. Official LVGL DIRECT copy versus the guarded I2D hook.
5. Incremental scroll shift versus ordinary damage for the same viewport.
6. DPU burst = 4, 8, 16, 32.
7. Stay at the current 50 Hz panel; 60 FPS is outside the product target.
8. LVGL draw-IPU fixture versus disabled; never enable it by default.
9. IPU-to-DPU direct PoC versus the ARGB DIRECT baseline.
10. Compiler matrix: Os/no LTO, Os/LTO, selective O2/no LTO, selective
    O2/LTO. The latter two use `G32S105_LVGL_O2`; other SDK sources remain
    `-Os` in every variant. Drive the matrix with
    `scripts/perf_ab_driver.sh`; build products stay under SDK `build/` and
    classify serial samples with the archived A/B workflow; the runtime
    product no longer carries the development script.

Use four workloads for every variant:

1. settled values with a small bounded animation;
2. horizontal scroll;
3. large full-width invalidation;
4. moving transparent overlay with needle motion.

Record V0 sequence/freshness; `content_fps` p50/p95/min; submit and present
counts; refresh; render and flush p50/p95; true `EODw` p50/p95/min;
damage count and pixels; I2D tasks, errors, and
latency; LVGL and DPU cache time; CPU; heap; underrun; visible tearing/black
frames; and the image hash.

## Rendering and UI rules

- Pre-render expensive material: metal rings, glass highlights, glows,
  shadows, and complex gradients.
- Keep live text, arcs, needles, and status lamps as separate objects so they
  can invalidate bounded regions.
- Avoid frequently moving or resizing large semitransparent containers.
  LVGL may need an intermediate layer when whole-widget opacity, blend mode,
  or style transformation is used.
- Prefer opaque static layers where transparency adds no visible value.
- Keep labels short and fonts precompiled. Do not use runtime CJK shaping for
  static phrases that can be baked or shipped as a restricted font.
- Use LVGL animation timing for visual interpolation where appropriate, but
  source simulation remains in V0.
- Update labels only when their displayed value changes.

The supplied instrument reference confirms a layered design:

- Static: black/red grid background, dial rings, ticks, labels, warning
  sectors, section labels, and non-animated status artwork.
- Dynamic: speed text, power text, arc, needle, time, numeric telemetry, edge
  glows, and warning icons.
- Map: deferred and absent from the current runtime composition.

The reference's ring materials, glass highlights, blurred neon and subtle
metal noise should remain baked. Recomputing these every frame would spend
PSRAM bandwidth without improving the information displayed.

Build the visual hierarchy from bottom to top:

```text
static full-screen background
  static dashboard materials and labels
    translucent HUD/overlay regions only where required
      live values, arcs, needle, lamps, time
```

Do not put the whole dashboard into one dynamic image. Do not split every
static glyph into a separate image either. Group elements by how often they
change:

- never: bake;
- once per theme: preload and reuse;
- once per value change: native label or small image;
- every animation frame: needle, arc, or another bounded dynamic element and
  nothing larger than necessary.

This grouping controls both LVGL object traversal and the number of dirty
rectangles synchronized between the two scanout frames.

## V0/V1 and future input ownership

V0 is the stable simulation and input-state owner for the demonstration.
Dashboard switches, voice-command results, and future CAN inputs should update
the same vehicle state. V1 must not maintain a second independent turn
timeline.

For dynamic edge presentation, any active turn state has priority over the
red high-speed warning: the corresponding side blinks green, the opposite side
stays dark, and both left and right red edge pulses remain off for the full
turn. The fixed 60-80 km/h red sector inside the speedometer is static artwork
and remains unchanged. After the turn clears, both red edge warnings resume if
speed is still above 60 km/h.

On turn entry, the left and right edge targets are applied in one LVGL call so
the old red state cannot survive the transition on either side. An input with
both turn flags set is invalid and leaves both turn edges dark; it is not
presented as a simultaneous-turn state.

Suggested ownership:

| State | Owner | Consumer |
|---|---|---|
| Driving model, SOC, range, trip distance | V0 | V1 telemetry |
| Future map-space position, route progress, vehicle heading | V0 | Deferred map camera and marker |
| Turn request / indicator state | V0 input service | Instrument lamps; future map may consume the resulting pose |
| Camera presence / voice intent | V0 command service or an input bridge to V0 | V0 vehicle state |
| Button / touch UI action | V1 event handler | V0 through the same command API |
| Camera capture | IMVF on V1 | Presence algorithm |
| Media playback | Dedicated media service | Instrument status |

The IPC direction is important. Vehicle commands and their persistent state
belong to V0. V1 may collect a UI/camera/audio intent, but it must send a
command to V0 rather than create a second vehicle-stability state machine.

Voice recognition must produce a command event such as `TURN_LEFT_ON`,
`TURN_RIGHT_ON`, `TURN_CANCEL`, or `SHUTDOWN`, not directly mutate arbitrary UI
objects. A timeout or explicit cancel must clear a latched turn.

Use a bounded intent parser after KWS. The SDK KWS model identifies the wake
phrase reliably enough to wake an application, but command grammar must be
explicit. Add hysteresis, duplicate suppression, and a maximum command
window. A false wake must never latch turn lamps indefinitely.

## Deferred map strategy

The visual map is not part of the current runtime or product source tree. The
externally archived prototype was a visual card, not an offline map engine:

- One base map plus six 304x224 ARGB8888 turn poses total 1,906,688 bytes of
  uncompressed pixels in the archived asset set.
- Switching those poses avoided per-frame CPU transforms but did not model
  travel.
- The generator padded a 304x224 source by only 72 pixels before rotation and
  cropped back to 304x224. At 12 and 18 degrees the padded source did not
  cover the whole rotated viewport, producing dark corner wedges.
- V0 still owns the 3-second turn phase in the current 64-byte bridge. If map
  work resumes, map position, heading, sequence, and freshness should move
  into a versioned `POSE` message.

The archived prototype remains useful as a rendering-cost reference. It was
not the target interaction model:

| Route | Advantage | Cost / risk |
|---|---|---|
| Six firmware-baked poses | predictable latency, no decode | no travel; fixed screenshot-like angles |
| Eight pre-baked 6-degree increments | smoother turn, direct switching | more image data |
| LVGL image transform at run time | arbitrary angle, no extra assets | CPU transform and layer cost |
| `/data` cold-loaded poses | lower firmware footprint | first-use latency; poses still do not model travel |
| Viewport crop from larger map | coherent pan and fixed marker | larger source, cache management |

The public I2D interface describes a source plane, destination plane,
geometry, stride, rotation, and flip. It can perform a 0-degree rectangle copy
by pointing both planes at cropped addresses, but arbitrary-angle warp is not
part of this interface. Do not plan continuous smooth camera rotation through
I2D alone; it only supplies 90-degree rotations. The current implementation
   must not assume I2D can crop a rotating sub-rectangle without reading and
   writing the corresponding source/destination extents honestly.

### Deferred first map prototype

No prototype work is active. If map scope is explicitly reopened, keep the
six-pose implementation only as a display-path reference, then evaluate a
coordinate-backed corridor:

1. Generate an oversized corridor from a substantially larger map
   supersource and a manifest containing map-space extents. Do not add more
   pre-rotated 304x224 screenshots; that increases raw pixel storage while
   retaining the uncovered-viewport problem.
2. Add V0 map position, route progress, heading, sequence, and freshness.
3. Move a fixed-center camera over the corridor using speed-integrated
   distance and authored heading.
4. Rotate the vehicle glyph, not the whole UI stack.
5. Quantize/pre-bake camera headings and compare them with LVGL image
   transform.
6. Copy only the newly exposed viewport into the map layer.
7. Compare firmware, `/data`-cached, and tile-cache sources without putting
   NAND/DFS in a synchronous render path.
8. Retain the simplest representation that preserves direction, road
   alignment, and clipping at the measured frame floor.

For a future offline map, use an authored high-resolution raster or vector
source and an integer-aligned viewport. Scaler is appropriate for NV12/YUYV/Y
resizing, not for an existing ARGB8888 map; planning it as an ARGB renderer
would be wrong.

For storage, do not reintroduce the archived 1.9 MiB map asset set by
embedding ever more full-card images. If map work is reopened, keep one
firmware fallback and load a compact corridor or bounded tile set from `/data`
at startup or on approach, then retain it in PSRAM. SFC NAND/DFS remains outside
the frame-render path.

The first future prototype's gate would be visible correctness before a
performance claim:
the map must pan under a fixed vehicle marker, preserve the same road under
the marker, fill the circular viewport at every heading, and keep the
instrument indicator driven by the same V0 sample sequence.

If resumed, map content stays within the explicit product boundary: layout,
roads, and lanes. Navigation overlays are excluded. Labels and POIs are
deferred content decisions.

## Camera, palm presence, and boot flow

The SDK has GC0308 DVP and SC035 DVP/MIPI camera drivers. The face sample is
the best local reference for IMVF camera → I2D → display/LVGL lifecycle.

Palm presence does not need to wait for a complete identity stack. A staged
approach is:

1. Open one camera at low resolution and low FPS.
2. Rotate/resize through I2D followed by Scaler when needed for NV12.
3. Run a lightweight presence detector; any stable palm patch counts.
4. Trigger a boot state machine event.
5. Stop or idle the camera when the instrument is active unless needed.

Do not allocate camera, decode, and LVGL buffers all for peak capacity at
boot. Use explicit ownership and release paths.

## Voice and Bluetooth integration

SDK references:

- `app/app_audio/src/audio_kws.c` initializes a TNPU KWS model and already
  names the wake phrase `小飞小飞`.
- `app/app_bt` provides SKW6621 Bluetooth, A2DP sink/source, saved keys, and
  IMAF playback.
- `smart-two-wheeler-cockpit/src/app/dashboard_bt_media_service.c` owns
  the product worker, AVRCP media snapshots, local bond recovery, and song
  selection actions.
- `smart-two-wheeler-cockpit/src/app/dashboard_mpu6050.c` owns the V0
  software-I2C sampling, bias calibration, filtered yaw rate, candidate
  confirmation, active turn, and release state.
- `smart-two-wheeler-cockpit/src/ui/ldash_dashboard.c` owns the
  backgroundless media presentation and callbacks; its layout constants live
  in `ldash_layout.h`.

For the product KWS capture path, the SDK-validated PGA gain is code 31
(+28.5 dB), matching the KWS reference sample and the board microphone
working point. The upstream `im_af_cap` API did not expose analog PGA control,
so the product adds `im_af_cap_set_alcl_gain()` through the project-owned
IMAF override and applies it before `im_af_cap_start()`. KWS keeps a 64 KiB
worker stack and Palm/gesture keeps a 48 KiB worker stack because model
initialization and inference use vendor code paths with substantial stack
frames. Both services check their `/fs` model/token files and the shared
TNPU owner before creating workers; the CMake configure step fails early when
required model files or the staged `data/config/bt_config.json` are absent or
empty.

The TNPU is shared by the KWS and Palm workers and its IRQ completion worker
must outrank application inference. The first bring-up attempt ran KWS above
the IRQ worker and Palm at low priority, which starved Palm and stalled
completion notifications; UART counters showed both worker loops stopped while
the shell remained responsive. The corrected scheduling is:

- TNPU IRQ completion worker: high priority, created before the consumers;
- LVGL/DPU UI worker: high priority so descriptor retirement runs before the
  next inference batch;
- KWS and Palm inference workers: normal priority, no priority inversion;
- audio and other optional background work: lower priority.

The product `power_apply_on()` path queues Bluetooth enable asynchronously
instead of waiting synchronously for the Bluetooth host/controller stages.
The panel and audio path therefore become active immediately; Bluetooth status
is reported by `bt_media` and by its own worker. Power-off is synchronous for
backlight, display, audio and turn outputs; Bluetooth/media teardown is queued
to the BT worker. The launch splash path is assembled from `/fs/RAS/media/boot`
plus `mjpeg_index.bin`/`splash_mjpeg.bin` once. If the files are absent, the
dashboard fallback is intentional. Bluetooth persistence uses
`/data/config/bt_config.json`; `prepare_default_config()` writes defaults only
when the file differs.

Use one audio framework instance and one arbitration policy. Start/stop the
KWS, boot sound, voice prompt, and Bluetooth playback through a media service
rather than independently claiming the same codec/player.

The shipped audio application currently depends on the V8 LVGL application
container, while this product uses LVGL 9. Treat its DSP/IMAF/KWS code as a
reference and port the hardware pipeline, not its UI/Kconfig shell. The
Bluetooth application also shares the process-wide IMAF Player and wireless
transport, so only one foreground media owner should exist at a time.

Suggested states:

```text
IDLE
  -> VOICE_WAKING
  -> VOICE_COMMAND
  -> PROMPT
  -> BT_PLAYBACK
  -> IDLE
```

Commands produce semantic events. Lowering a volume, pausing playback, or
canceling a turn must have deterministic priority and recovery.

### v145 Bluetooth media data path

The dashboard Bluetooth worker owns status, AVRCP snapshots, reconnect
observations, and media service calls. The LVGL side polls that snapshot every
250 ms; it does not call the Bluetooth host stack from the render callback.

```text
SKW6621 Sink / AVRCP host
  -> stable PLAY_STATUS and NowPlaying snapshots
  -> TRACK_CHANGED / PLAYBACK_STATUS_CHANGED notifications
  -> delayed post-control status refresh and slow fallback poll
  -> ldash media model
  -> local playback-position interpolation between snapshots
  -> previous / play-pause / next action callback
  -> dashboard_bt_media_service
  -> AVRCP transport command
```

The accepted visual state is implemented with ordinary LVGL objects so the
image remains compatible with the product's reduced widget selection:

- card origin `(760, 188)`, size `252x132`, no background, border, shadow, or
  radius;
- white 14 px title at the resting `未知音频` state;
- 220x1 px white track and white progress object, not progress widgets from
  the supplied mockup;
- three actual clickable regions with 38x38 white A8 images for previous,
  play/pause, and next;
- status, time, and artist lines hidden while disconnected;
  metadata lines become visible only from mapped AVRCP fields.

`ldash-music-player-transparent-v1.zip` is not a merge unit. Its C uses
`lv_bar`, `lv_line`, and `lv_font_montserrat_10`, includes demo-only progress,
and has no product button callbacks. v144 applies its approved transparent
visual principle without introducing those dependencies or static fake data.

`bt_media` is the acceptance probe for the phone-side chain. It reads the product
status and AVRCP snapshot without sending a transport operation, and reports
connection/streaming state, packets, PCM frames and fps, drops/xruns, playback
status, position/duration, metadata, title, and artist in one bounded line.

### v145 AVRCP transport transaction

The AVRCP transport path now has one shared application-level in-flight slot:

```text
UI or bt_control
  -> product media service
  -> demo_dispatch queue
  -> AVRCP Host validates channel/ACL
  -> avrcp_controller_send_pass_through_cmd
  -> matching OPERATION_COMPLETE with ctype + operation_id
  -> accepted/rejected/timeout releases the slot
```

AVRCP channel connectivity, not optional metadata availability, gates the
controls. A second click while a command is queued or awaiting the phone is
reported busy. A rejected or timed-out command is cleared without blind replay,
which protects next/previous from double-skipping when the original response
is merely late. The toggle control uses known phone status when available;
otherwise it waits for one bounded status refresh and falls back to AVRCP
`PLAY`. `bt_media` exposes the transaction counters and `bt_control` drives the
same product service for testing.

Local interpolation is presentation-only. A phone position snapshot resets the
base time; while playback is known to be active, the UI advances from the last
reported position. Metadata, track identity, and transport authority remain
with AVRCP. Unknown values stay placeholders and are not converted into a fake
track.

The v211 transaction sequence is:

```text
connection
  -> subscribe TRACK_CHANGED and PLAYBACK_STATUS_CHANGED
  -> initial PLAY_STATUS query
  -> NowPlaying(all attributes)
NEXT / PREVIOUS accepted
  -> arm NowPlaying refresh after the control transaction
  -> delayed PLAY_STATUS refresh
TRACK_CHANGED
  -> compare 8-byte Track UID
  -> advance track generation only when UID differs
  -> NowPlaying refresh
PLAYBACK_STATUS_CHANGED
  -> update UI state; refresh PLAY_STATUS when status becomes stable
```

`PLAY_STATUS` accepts the AVRCP `IMPLEMENTED_STABLE` response as well as
`ACCEPTED`. The first version accepted only the latter even though the phone
returns `0x0c`, leaving the play/pause direction unknown. A control's direct
Target acknowledgement is not treated as a fresh source state: the status
query is delayed by 350 ms so the phone can publish its updated reader state.
A slow status poll remains as a notification-loss fallback.

NowPlaying SongLength is stored independently from the optional SongLength in
`PLAY_STATUS`. A zero or unavailable duration in `PLAY_STATUS` cannot erase a
valid NowPlaying duration. Playback timing is separate from metadata text:
`track_generation` advances once after an accepted local NEXT/PREVIOUS or a
stable source-side `TRACK_CHANGED` whose 8-byte Track UID differs from the
previous UID. Only that generation change clears position and duration. Title,
Artist and Album refreshes never reset the progress rail, and repeated metadata
snapshots carrying the same phone position do not re-anchor the local
presentation clock.

Some source stacks send `TRACK_CHANGED` repeatedly while reading metadata for
the same song. The phone used for acceptance reported UID
`0000000000000000` for every notification, so the UID alone cannot be the
whole policy. An accepted local NEXT still advances generation once and starts
a bounded suppression window for that notification; later source-driven UIDs
must differ before they can advance again. This avoids both repeated resets
and a UID-less phone failing to report a real local track change.

The supplied precompiled AVRCP parser still copies text after a seven-byte
event header but reports a seven-byte event size. The product reader trusts the
bounded field length supplied by that object. Rebuilding the matching vendor
source remains the durable protocol fix.

### v210-v211 metadata timing and single-precision audit

v210 decouples song text updates from playback timing. Product media state now
tracks the AVRCP `track_generation`; it no longer guesses a track change from a
Title or Artist string comparison. The clock adopts a phone position only when
that absolute sample changes, so repeated metadata replies cannot pull an
interpolated position backward.

v211 historically added UID-aware source-side detection after physical testing showed the
phone repeats `TRACK_CHANGED` on one song. All notifications carried the same
(zero) UID, kept the track generation stable, and progress continued
monotonically. A subsequent NEXT advanced the generation exactly once, reset
position to the new track, and adopted that track's duration. A later repeated
same-UID notification did not advance the generation again.

The firmware uses `rv32imafc` with the `ilp32f` ABI, so `float` operations use
the G32S10 hardware single-precision FPU. The product target now enables
`-Wdouble-promotion`; all active dashboard translation units compile without
warnings under that check. Product code contains no real `double` or
`long double` type, and the 44.1-to-48 kHz audio resampler uses float-suffixed
constants plus `sinf()` and `sqrtf()`. Its object has no unresolved
double-precision helper.

This is an active-path guarantee, not an ELF-wide zero-double claim. The final
image still contains double and 128-bit long-double helpers from:

- full newlib formatting and parsing, including `_dtoa_r` and `strtod`;
- the linked Wi-Fi `libwpa_supplicant.a` ACS path, including `pow()`.

Those vendors are not used by the current dashboard render loop or Bluetooth
music playback. cJSON still stores JSON numbers as `double`; current
configuration reads integer fields through `valueint`. Its public ABI must not
be changed to `float` without a separate compatibility project.

### v144 Bluetooth bond recovery

`bt_recover` implements a bounded recovery state machine:

```text
request -> disconnect if needed -> identify peer -> queue local forget
        -> wait for bond removal -> reopen discoverable/pairing
```

The recovery peer is selected from the active peer, remembered peer, or a
persisted bond. Queueing `im_bt_forget()` is tracked separately because the
host-side deletion is asynchronous; recovery does not repeatedly queue the same
operation. On completion, the remembered last peer is cleared and the product
logs `BT: stale bond removed; pairing reopened`.

The board test removed local bond `54:32:C7:53:63:C7` and produced both
`local bond removed` and `stale bond removed; pairing reopened`. This proves
the local stale-key cleanup and pairing reopen. A new phone pairing, A2DP
stream, `pcm_fps`, transport controls, repeated pause/resume, and reconnect
remain `VERIFY / 待验证`.

### v220 PWMA XRUN follow-up

A board run on 2026-12-21 reproduced a single PWMA XRUN during continuous
A2DP playback after approximately 298 seconds of uptime. The diagnostic
`ret=-9 events=0x3 wait_ms=40 q=0 ... thr=im_af_mix` maps to
`PERIOD_DONE | XRUN`; `q=0` is the post-XRUN unsigned queue sample. The
sustained prefill was only five 20 ms periods (100 ms) and the mixer and UI
shared FreeRTOS priority 4, while SKW/WiFi workers also used higher priority.

The current mitigation increases the steady-state prefill to ten periods
(200 ms) inside a 400 ms output ring, runs the mixer output worker at
`OS_priority_realtime`, bounds catch-up to ten periods, removes the
sub-millisecond realtime busy wait, and raises the BT handoff Player write
timeout to 80 ms. The source tree and `v1-efuse792-app` build are updated; a
new long phone-A2DP soak on this exact image remains `VERIFY`.

## Product audio service and XRUN prevention

Dashboard opening audio and turn ticks use one process-wide IMAF Player and two
live PCM streams. Both raw 48 kHz mono S16LE files are read once from `/fs`
into cache-aligned PSRAM; the render path never opens a file. Missing or invalid
resources disable feedback without delaying the display indefinitely.

The earlier v124 implementation used a looping file plus per-turn in-memory
ticks. This produced concurrent mixed inputs and PWMA `write-wait ret=-9
events=0x3` XRUNs. The v126 design instead:

- keeps one persistent turn stream for the whole turn;
- queues one 150 ms tick at each V0-owned 350 ms phase;
- emits silence between ticks and lets the final tick drain for 250 ms;
- uses a 20 ms hardware/mixer period, a 200 ms hardware ring, and a 250 ms live
  input ring;
- allows two output periods for the shared mix backend write, because the
  former fixed 10 ms timeout was shorter than one 20 ms period;
- explicitly closes every completed or failed stream so the fixed IMAF task
  table cannot leak across repeated turns;
- requests the opening sound only after the first MJPEG frame has reached EOD
  and backlight is enabled.

v126 booted with the tick and splash PCM at 14,400 and 268,800 bytes. The
opening stream started at 1.664 s, about 9 ms after `Splash: decoded=1`, and
closed at 4.534 s when its 2.8 s PCM reached EOS. Repeated turns produced nine
ticks at 0, 350, ..., 2800 ms, one stream start and one stop per turn, with no
PWMA fault. A run through about 240 seconds retained 47-49 FPS active windows,
`I2D errors=0`, `EODw=0`, and `underrun=0`. The earlier media state diagram now
describes the same arbitration boundary that these effects already use.

### v167 A2DP Sink negotiation and lifecycle

The v162 capture isolated a codec regression and a local teardown:

- v162 advertised SBC byte `0x18` (48 kHz, mono only). v160 had advertised
  `0x3F` (16/44.1/48 kHz and mono/stereo/joint stereo), and the same phone
  selected `44100 Hz, 2 ch` on the earlier image.
- v162 created the Sink signaling channel, but no media-codec configuration
  followed. Its local four-second timer then called `avdtp_disconnect()`,
  masking whether the phone or the board ended the negotiation.

v165 restores the proven capability mask and default 44.1 kHz joint-stereo
configuration. It sends exactly one Sink `avdtp_connect()` after the cached
key or pairing has reached `LEVEL_2`, and removes the local fallback timer.
The product audio port downmixes stereo and resamples to its 48 kHz PWMA
format. The Sink COD is `0x240414`: Audio + Rendering service classes,
Audio/Video major, and Loudspeaker minor.

Physical evidence:

```text
pairing/security complete level=2
requesting signaling ... cid=0x0001
signaling connected ... cid=0x0001
SBC configured 44100 Hz 2 ch block=16 subband=8 bitpool=53
stream open state=0x00
bt: backend=skw6621 state=streaming enabled=1 discoverable=0
bt: peer=5c:1d:d9:8a:01:f0 connected=1 streaming=1
bt: rate=44100 ch=2 volume=74/127
bt: packets=1686 dropped=0 xruns=0 errors=0
```

The v165 image is
`build/v165-speaker-sink/artifacts/spl_with_zero.bin`, size `5,925,508`,
SHA-256
`02e25c8c62bf2788052971d8cc3ebd7d10fe09ccdfa31bcbc66f46792a43b967`.
Workbench operation `audit-v165-speaker-sink-20261215-044156` succeeded.

v166 keeps that protocol path and changes only the product audio buffering. A
reconnect or pause/resume can overlap the new media burst with asynchronous
retirement of the previous Player input. v165 reported one fixed
`dropped=18432` after that transition and no later increase. v166 therefore
uses:

- 1 s bounded handoff capacity;
- 120 ms initial Player start and 80 ms resume thresholds;
- no automatic retirement for a transient handoff gap.

The extra handoff cost is 176,400 bytes for 44.1 kHz stereo and does not add
the full second to normal start latency. Image
`build/v166-speaker-sink/artifacts/spl_with_zero.bin` has size `5,925,188`,
SHA-256
`fd7955dd3ee5ac929b98b431e20115c68883d8b65516463c4bdd3ba4bd950f89`.
Workbench operation `audit-v166-speaker-sink-20261215-044812` succeeded and
the board cold-booted to idle/discoverable with all media counters clear.

v167 removed the remaining unused idle-retirement state and was the Bluetooth
freeze at that time. Its image is
`build/releases/v167-dual-phone-frozen/payload/g32s105-v167-dual-phone-frozen.bin`;
size `5,925,156`, SHA-256
`8640fd15850a9eeec856a9e7943d0fa490f69da5f9369e299ab15fb5121a2300`.
Workbench operation `audit-v167-speaker-sink-20261215-045618` succeeded.
iPhone and vivo Android both reached 44.1 kHz stereo streaming and exercised
AVRCP play/pause. The final vivo run passed 8,000 media packets with
`dropped=0`, `xruns=0`, and `errors=0`. The release supports SBC and one
simultaneously connected Source phone; AAC, aptX, and LDAC are not advertised.

Phone-side speaker visibility is a separate presentation/cache gate. The A2DP
SDP record is present and the board streams. A phone that retains an old
`IM-BT`, `Ingenic`, or `IMSPEED` pairing must first remove that entry and then
pair the current `IMSPEED` record again.

### v161 A2DP/PWMA timing revision

v160 made the remaining fault mechanism observable. With a live 44.1 kHz
stereo A2DP stream, a 500-byte `dashboard perf` line occupied the
high-priority UI task while the mixer ran at normal priority. The polling
UART write lasted about 44 ms at 115200 baud. PWMA faults with
`events=0x3` appeared on the five-second reporting cadence, and the actual
channel had only three 20 ms periods of steady prefill even though its ring
capacity was 200 ms.

That capture also showed two independent pipeline weaknesses: a negotiated
44.1 kHz stereo format forced live downmix and resampling, and any
`BAD_STATE`/`NOT_FOUND` from the Player cleared the A2DP handle without
activating retirement, so the normal close/reopen path could never run.

v161 changes both timing and recovery:

- The steady prefill watermark is five periods, 100 ms. The 200 ms DMA ring
  remains the capacity limit.
- The mixer owns a high-priority 20 ms thread instead of competing with UI
  and Bluetooth workers at normal priority.
- A source gap shorter than 100 ms is filled by the mixer while the backend
  stays live. Longer gaps still drain and close normally.
- The A2DP memory handoff is 500 ms. One player write has a single 40 ms
  deadline, replacing five waits whose worst case approached the old 250 ms
  queue capacity.
- Historical v161 advertised only 48 kHz mono. This was reverted in v165 after
  a physical source failed codec configuration; resampling and downmixing
  remain owned by the product audio port.
- The Player handle remains valid until the BT service retires it.
- Historical v161 kept the monitor visually live and emitted its large
  synchronous serial record every 15 seconds. Both paths are absent from the
  current production image.

v161 image
`build/v161-audio-pipeline/artifacts/spl_with_zero.bin` has size `5,925,636`
and SHA-256
`fb8aefe846aac598a27bce8d16883c6b065a222b4d397a34a29a06c818672287`.
Workbench operation `audit-v161-audio-pipeline-20261215-041148` succeeded.
The resulting 210-second run kept the monitor at 47-50 FPS, 20-42% CPU, zero
I2D errors, zero DPU underruns, `EODw=0`, and zero PWMA XRUNs while display,
V0, splash, and turn effects were active. The phone stayed disconnected, so
the remaining proof is a v161 48 kHz mono A2DP playback run with repeated
turns and pause/resume.

v162 fixes the Sink link-to-profile handoff found during the reconnect test.
The Core service previously issued an explicit Sink AVDTP request only in its
Source branch. A Sink security event could also arrive after the event worker
had snapshotted pending events while processing `LINK_UP`. v162 re-samples the
secure latch immediately before the Sink decision and invokes the product
adapter's `a2dp_sink_connect()` hook from that branch.

The v162 cold boot was clean. Phone-initiated reconnects reached security and
signaling, but the 48 kHz mono-only capability did not configure a codec and
the local fallback released AVDTP. v165 restores the broad capability mask,
removes that fallback, and reached a live 44.1 kHz stereo stream. Continuous
audible playback, pause/resume, and a repeated-turn stress run remain the next
acceptance checks.

## Boot-animation reliability

The source is 168 frames at 60 FPS. The current path reads JPEG payloads from
`/fs/RAS/media/boot`, decodes through JPEGD to NV12, and
submits to the DPU; missing resources fall back to the dashboard. The v94 final cold
boot decoded `136/168` frames in `2.981` seconds, skipped 32 frames to stay on
the source timeline, and entered the dashboard. The splash task retained
`11,816` bytes at its minimum stack watermark. This proves bounded completion;
it does not claim unfiltered source-rate 60 FPS.

Use a small sequential read-ahead window. Do not copy the full 11.6 MiB file
into PSRAM. Suggested window: 48-64 compressed frames, with the 2-in-flight
NV12 buffers retained. Hold an exclusive IO claim during the boot playback
and prevent DFS/MSC re-probe, theme loading, logging, or file scans from
entering the same MSC state machine.

For normal dashboard operation, keep boot JPGs, theme artwork, fonts, and
media in the `/fs` read-only YAFFS2 resource tree. Keep only the small first-screen
placeholder and firmware fallback in flash. Future map packs would use the
same policy if map work resumes; JPEGD remains a cold-asset decode engine, not
a replacement for cached UI images.

Benchmark the active DFS/YAFFS2 path with:

- per-complete-frame DFS reads;
- sequential read-ahead/cache windows;
- bounded staging into PSRAM before playback.

Add per-window read timing, per-frame decode/submit timing, drop count, stack
high-water mark, and DFS errors. Acceptance is repeated cold boots with no
stall, no lost final frame, and a defined transition if `/data` fails.

## Storage policy

- SFC NAND `/fs` (YAFFS2) is read-only cold storage; `/data` holds writable config and runtime state; no rendering path may synchronously
  read it.
- Firmware keeps only the minimum boot and failure-recovery assets.
- Large themes, future map packs, animation sources, and media should have a
  single authoritative copy.
- Use a manifest with version, dimensions, format, sizes, offsets, and SHA-256.
- “A fallback exists” does not justify unbounded duplication. A fallback is
  for boot and failure safety and must have a stated memory budget.

## Performance acceptance

The instrument should report:

- V0 input rate.
- LVGL render rate.
- DPU submit and presentation rate.
- Panel refresh rate.
- I2D count, errors, and latency.
- DPU EOD lease wait and underrun.
- CPU/idle and heap.
- LVGL-side dirty-rectangle cache time.
- DPU commit-side cache time.
- Damage count and pixel area for every active refresh.

Do not use a single long sample to claim a stable frame-rate floor. For each
test, report the phase timeline, minimum sustained window, median, high
percentile render latency, the active image hash, and the exact workload.
The current `render_avg` is an arithmetic average in the monitor/perf path;
do not invent a p95 until the timing histogram is added.

Use controlled phases so `render_fps` falling to near zero during no-damage
periods is not mistaken for a display stall. The panel remains at 50 Hz.
Approximately 45 FPS sustained is the target; 60 FPS is not a product
requirement.

The acceptance thresholds for the 50 Hz production path are:

- approximately 45 FPS in each sustained active window;
- active `content_fps` p50 at least 45;
- active p95 at least 40;
- worst supported interaction window at or above 35 FPS;
- DPU underrun and I2D errors both zero;
- no black frame, persistent tear, or GUI stall over 100 ms.

The current arithmetic averages are not percentiles. Add bounded histograms
before claiming p95. Keep frame rendering and presentation metrics separate;
`render_fps` legitimately falls when few displayed values change.

The v104 and v114 evidence provides the current comparison:

| Image / condition | Active-window result |
|---|---|
| v93 pre-fix right-turn + warning burst | 26 FPS worst burst |
| v94 final sampled active windows | 38-46 FPS |
| v94 final retained 45 s run | 38/42/39/42 FPS; median 40.5 |
| v104 50 Hz sustained active windows | 41-49 FPS; common high-damage windows about 48 FPS |
| v104 representative turn windows | 48 FPS |
| v114 former 51/56-second trough windows | 47/49 FPS |
| v114 complete 65-second active set | 47-49 FPS; p50 49 |

The v144 audit adds the combined media/IMU build:

| Image / condition | Audit result |
|---|---|
| v144 combined display, 2026-12-14 12:31:58 Workbench audit | 48-49 FPS, CPU about 31-51% during boot/radio and 31-43% steady, I2D errors 0, DPU underruns 0 |
| v144 freshness and presentation | `source=V0`, `fresh=1` (`v0_fps=48..50`), `EODw50/p95/min=0/0/0 us` |
| v144 IMU static health | PA00/PA01 software I2C, addr/ID `0x68`, `h=1`, `cal=200/200`, `axis=z`, `err=0`, continuing `n` |
| v144 IMU static rate | raw Z about `-1.5 dps`, `bias10=-15`, `turn=0`, `cand=0`, corrected/filtered rate 0 |

These records pass the display-health and stationary sensor checks. They do
not replace the physical turn test or the end-to-end phone-stream test.

I2D errors and DPU underruns stayed at zero, and all observed qualifying frames
reported the producer-clean fast path. Raising V0 from 40 to 50 Hz raised real
source cadence and materially improved the high-damage window. V1 still reads
the newest sequence at its 20 ms poll and never duplicates a sample. The
remaining design choice is whether to keep the 50 Hz demo producer or return
to roughly 40 Hz and add bounded V1 presentation interpolation.

## Recommended order of work

For every new feature, decide before coding:

1. Is it static art, a cold asset, a data-bound widget, or a hardware-filtered
   stream?
2. Which engine naturally owns the pixels or bytes?
3. What are its source/destination formats and alignments?
4. How much memory is live while the feature runs?
5. Can it coexist with DPU scanout without underrun?
6. What disables or stops when it fails?
7. What is the visible acceptance test?

1. Validate the v94 dashboard over a same-image V0 sequence trace, including
   WAIT→V0→STALE→V0 transitions, a live turn/warning interruption, and image
   hashes.
2. Keep the visual map out of the current product tree, firmware, and build;
   any reference copy remains in the external archive for a possible redesign.
3. Instrument display callbacks and cache maintenance so producer paths,
   damage sizes, I2D duration, and the producer-clean fast path are
   attributable. Window percentiles and clean-hit reporting now exist; split
   commit-clean latency from producer clean for the final attribution.
4. Run I2D outstanding, copy-threshold, panel-rate, IPU-direct, and compiler
   experiments against the four fixed workloads.
5. Validate the `/data` YAFFS2 resource manifest and corrupt-file fallback on
   the target.
6. Validate the boot read-ahead window and DFS/YAFFS2 timing when the MJPEG
   package is present.
7. Add a camera presence proof of concept, followed by boot-state integration.
8. Add KWS command events, then extend the existing dashboard audio service
   into the full prompt/music arbitration policy.
9. Accept the implemented MPU6050 source-to-intent path with user-driven
   physical left/right rotations, side checks, lamp/audio behavior, and release.
10. Reopen map scope only by a new product decision; then define the versioned
    `POSE` message, viewport, corridor, and cache/rendering gates.

## Bluetooth board bring-up gate

The G32S105 EVB V1.1 schematic and the product configuration now agree on the
transport: the removed microSD runtime path is not configured; SKW6621 uses
MSC1 on PA23-PA28; PD02 drives
the active-low Q1 switch for the module's VDD_3V3, PD01 drives the host
WIFI_CS enable, and PD00/PD03 are module-to-host wake outputs that remain
inputs on the SoC. `WIRELESS_SKW6621` explicitly selects the MSC middleware so
this board topology cannot be produced accidentally with a missing transport
stack.

The first product Bluetooth image failed before BTstack Host startup because
it did not control PD02, so the modem rail was never explicitly enabled. MSC1
therefore returned `IM_ERR_IO` for SDIO reset, CMD5, and CMD52. This failure
was below the product audio sink and Bluetooth capability layer, so changing
A2DP code could not fix it.

v135 closes the board-level gate. The production application follows the
same order as `app/app_bt`: register the board transport, initialize the
shared Wi-Fi/SDIO driver, prepare the BT service, initialize the Sink, set the
name, then enable it. PD02 goes low to enable the Q1 rail, PD01 enables
WIFI_CS, and PD00/PD03 remain inputs. On cold boot MSC1 enumerated
`vendor=0x1ffe device=0x6621`; the driver loaded the SV6160 controller image
and received `WIFIREADY` and `BTREADY`. The service then reported
`IMSPEED A2DP Sink ready`, `enabled=1`, and `discoverable=1`.

v144 carries the media service above this transport. The next physical test
starts above enumeration: pair a phone as `IMSPEED`, confirm the A2DP stream
and sample format, observe `pcm_fps` near 48,000, test AVRCP
previous/play-pause/next and absolute volume, then disconnect, reconnect, and
exercise voice prompt/music ducking. The regression gate is unchanged: the
instrument must retain at least 35 FPS, target approximately 45 FPS, with zero
I2D errors and DPU underruns.

## Bluetooth music quality path

v139 separated three audio failures that had previously been mixed together.
The phone negotiated `44.1 kHz stereo` with SBC bitpool 53. The product then
downmixed to mono, ran a 64-tap 44.1 -> 48 kHz software FIR, and fed an IMAF
mixer whose 20 ms periods did not align with the 4 x 128-frame A2DP bursts.
Before pause, short-term queue-full events dropped new PCM. After the phone's
first SUSPEND/START, the reused paused Player stream stopped accepting data:
the PCM counter froze at `2,710,144` while packets continued to roughly 9,462
and dropped frames reached `2,134,400`.

v140 addresses those product-path causes:

1. Advertise only the `48 kHz mono` SBC source that matches the EVB's one
   speaker and the Player/PWMA output. This removes stereo downmix and the
   44.1 -> 48 kHz software sample-rate conversion from the normal path.
2. Compact the OI decoder's stride-2 mono result before delivery. The decoder
   duplicates mono into both slots; treating that buffer directly as mono
   shipped alternate samples and halved source duration.
3. On A2DP suspend or stop, retire the existing Player input and create a new
   stream on the next START. Player close remains outside the BT Host task.
4. Start after 80 ms of PCM, require 60 ms before resuming after a short gap,
   use `UNDERFLOW_WAIT` to preserve partial data, and use
   `OVERFLOW_DROP_OLD` only when the bounded queue genuinely overruns.

Compile-time negotiation and decoder correctness are covered by the v140
build and retained in v144. The board still needs the following measured A/B
sequence:

1. Confirm `SBC configured 48000 Hz 1 ch` and `pcm_fps` near 48,000.
2. Play continuously for at least 60 seconds and require drop and ring-full
   counters to remain flat after the startup transition.
3. Pause and resume ten times; every START must create a fresh stream and the
   PCM counter must continue advancing.
4. Compare phone music against a local 48 kHz mono PCM source. If both sound
   dull, the remaining limit is the EVB analog path.

The EVB schematic uses PWMA through a 1 kOhm / 22 nF three-section network
before CS8302M. A first-order product estimate per section gives about
`-5.1 dB` at 5 kHz, `-13.9 dB` at 10 kHz, and `-28.1 dB` at 20 kHz for the
three sections together. The board therefore remains a low-cost buzzer/PWM
filter path even when the digital stream is clean; high-fidelity product
hardware should use an I2S/codec path or an appropriately redesigned analog
filter.

## Bluetooth media text and artwork

The current product path separates three different data sources:

| Content | Source | Current route | Delivery state |
|---|---|---|---|
| Song title, artist, album | AVRCP Controller `GetNowPlayingInfo` | SKW6621 BTstack -> `swtbt_stack_avrcp_media_snapshot_t` -> product player snapshot -> LVGL | title and artist rendered; album received but not rendered |
| Album image | AVRCP `DEFAULT_COVER_ART` handle -> Cover Art client -> BIP/GOEP over L2CAP ERTM | absent | fixed local placeholder |

The current BTstack build supports classic audio, AVRCP Controller/Target,
title/artist/album/duration, AVDTP, and AVRCP passthrough. It does not compile
or export the Cover Art client, BIP/GOEP/OBEX transport, or the required L2CAP
ERTM channel API. The public event constants in `btstack_event.h` are not proof
that a producer exists. The fixed SDK library is hash-checked, so this cannot
be enabled by changing only Dashboard code.

### Text rendering

Keep one stable media grid. Add an album line only by subdividing the current
artist/spectrum area or by using the available 176x17 artist row with a compact
two-line layout; do not move the progress rail or buttons. Preserve complete
text as UTF-8 and use an explicit glyph fallback. The 20 px title face and
14 px media face currently contain different glyph subsets, so accepting more
Unicode text also requires regenerating the fallback face with the required
Latin, punctuation, Japanese and Simplified Chinese coverage.

The title identity should be sticky across partial AVRCP replies: an empty
field in a later response must not replace a valid title or artist unless the
track itself changes. This prevents spurious `Unknown audio` flashes.

The title-only v189 implementation keeps the existing title geometry. It uses
`media_ui_20` for Latin, digits and punctuation, with `media_font_14` as the
CJK fallback, and sets the title label to `LV_LABEL_LONG_MODE_DOTS`. The
generated 20 px fallback adds the printable ASCII, CJK punctuation and common
Chinese song-title characters while remaining small enough to avoid a broad
Unicode font expansion. `dashboard_speaker.c` retains the last valid AVRCP
title and publishes it when a later metadata poll omits Title. Spectrum
rendering, album text, cover art and audio buffering remain separate.

Some source applications rewrite AVRCP Title with lyric-like snippets while a
track plays. v213 treats the phone value as authoritative and preserves the
observed dynamic title effect. There is no local LRC lookup, parser, directory
scan, or synchronization path in the firmware.

### Artwork capability gate

Implementing phone artwork requires a vendor rebuild containing and exporting:

- `ENABLE_AVRCP_COVER_ART` and the cover-art client API;
- BIP image-property/thumbnail operations and an OBEX client;
- GOEP 2 over L2CAP ERTM, with channel and object-pool capacity verified
  alongside AVDTP, AVCTP, SDP and BIP;
- `AVRCP_SUBEVENT_NOW_PLAYING_COVER_ART_INFO` with a valid seven-character image
  handle and a cover-art SDP/PSM result;
- final image events carrying a bounded byte stream and explicit completion,
  abort, and disconnect behavior.

Use the existing static library without artwork until this symbol and event
gate passes. Do not patch around it with a consumer dongle protocol or a
handler connected to an event that no stack object produces.

### Artwork data flow

```text
AVRCP album metadata
  -> DEFAULT_COVER_ART image handle
  -> Cover Art client/SDP
  -> BIP x-bt/img-thm (preferred)
  -> bounded encoded buffer
  -> background JPEGD worker: baseline JPEG -> decoded image
  -> one 92x92/96x96 LVGL image descriptor
  -> dashboard player snapshot
  -> UI callback thread publishes on LVGL
```

The first release accepts baseline JPEG only. Limit the encoded object to
256 KiB and the decoded dimensions to a conservative bound before allocation.
Use one current image and one pending image with generation counters. A stale
decode completion is discarded. The device never calls LVGL from the BIP,
AVRCP or JPEGD worker; it snapshots the image and wakes the UI path so the
existing GUI mutex and display lifecycle remain authoritative.

The image handle belongs to the current phone session and track. Clear it on
AVRCP disconnect, track change, a Cover Art abort, and reconnect. A missing
cover falls back to the built-in placeholder without delaying title, playback
or controls.

For a deterministic no-repackaged-BTstack demonstration, use an exact-match
cover cache on the card keyed by `artist/album/title`, with a pre-scaled
baseline JPEG or LVGL ARGB8888 descriptor. Clearly label that state as local
artwork. It validates visual placement and lifetime but is not evidence of
phone Cover Art transport.

### Artwork acceptance and budget

New runtime storage should be bounded to one encoded object, one decode
surface, one pending 92x92/96x96 result and one visible result. The LVGL cover
is under 36 KiB at 96x96 ARGB8888; 200x200 intermediate ARGB is about 154 KiB.
The full Cover Art/BIP/ERTM path should reserve roughly 160-260 KiB of PSRAM,
including parser and stack objects, and must use a dedicated worker stack
rather than the existing UI or 64 KiB V0 memory.

Acceptance runs must cover current track on first connect, track change,
pause/resume, source-app switch, no cover, malformed/oversized cover, phone
disconnect, reconnect, simultaneous A2DP playback and title updates.
The audio gate remains zero BT sink drops/XRUNs; the display gate remains at
least 35 FPS, zero I2D errors and zero DPU underruns.

## References

Local SDK, version-matched:

- `<SDK>/proj/docs/performance/multimedia/i2d.html`
- `<SDK>/proj/docs/performance/multimedia/ipu.html`
- `<SDK>/proj/docs/performance/multimedia/scaler.html`
- `<SDK>/proj/docs/performance/multimedia/jpeg-解码.html`
- `<SDK>/proj/docs/performance/multimedia/dpu.html`
- `<SDK>/proj/docs/datasheet/features/risc-v-v1.html`
- `<SDK>/proj/code/middleware/ipu/example/main/main.c`
- `<SDK>/proj/test/g32s10/module/dpu/tft_passthrough_argb`
- `<SDK>/proj/test/g32s10/third_party/lvgl/lvgl9/overlay`
- `<SDK>/proj/code/examples/hal/i2d_blocking_transform_example.c`
- `<SDK>/proj/components/imvf/examples/README.md`
- `<SDK>/proj/app/app_audio/src/audio_kws.c`
- `<SDK>/proj/app/app_bt/src/bt_app.c`

LVGL 9.5, bundled source and public pages:

- https://docs.lvgl.io/9.5/main-modules/display/setup.html
- https://docs.lvgl.io/9.5/main-modules/display/refreshing.html
- https://docs.lvgl.io/9.5/main-modules/display/color_format.html
- https://docs.lvgl.io/9.5/main-modules/draw/draw_pipeline.html
- https://docs.lvgl.io/9.5/main-modules/draw/draw_layers.html
- https://docs.lvgl.io/9.5/main-modules/images/caching.html
- https://docs.lvgl.io/9.5/debugging/sysmon.html
- https://docs.mapbox.com/mapbox-gl-js/guides/
- https://docs.mapbox.com/mapbox-gl-js/api/map/
- https://maplibre.org/maplibre-native/docs/book/
- https://github.com/maplibre/maplibre-native
- https://developer.tomtom.com/navigation/android/guides/navigation/map-matching
- https://www.here.com/docs/bundle/sdk-for-android-navigate-developer-guide/page/topics/concept/map-view.html
- `code/third_party/lvgl9/docs/src/main-modules/display/setup.rst`
- `code/third_party/lvgl9/docs/src/main-modules/display/color_format.rst`
- `code/third_party/lvgl9/docs/src/main-modules/display/rotation.rst`
- `code/third_party/lvgl9/docs/src/widgets/image.rst`

Public pages may move. Local bundled source is the final version check for
this project.

## Storage validation notes

- The NAND Burner parameter block at `0x6800` must retain the explicit
  `uboot` (`0x0..0x800000`), `fs` (`0x800000..0x3000000`), and `data`
  (`0x3000000..0x8000000`) layout when a full-device image is assembled.
  The runtime `all` partition normalizer is only a fallback for images that
  arrive with a single `all` entry; it is not a substitute for the persisted
  partition table.
- The historical `s10-rofs-tags-final-full.bin` was assembled from the
  2026-12-17 V1 payload and then-current filesystem images. The current
  2026-12-21 `s10-palm-v219-full.bin` was cold-booted with the explicit
  three-partition table and clean erased-byte fill.

## SFC NAND write timing and failure containment

The SDK NAND performance and stability tests on the same FS35SQA001G EVB use a
two-transaction page-program sequence: a direct transfer carrying WREN (`0x06`)
and PROGRAM LOAD (`0x02` single-line or `0x32` quad-data) in two phases, then a
separate CDT chain carrying PROGRAM EXECUTE (`0x10`) and the OIP poll. The
product override now follows that sequence in
`sdk_overrides/code/middleware/sfc/src/im_sfc_nand.c`. This replaces the
earlier CDT chain that combined WREN, PROGRAM LOAD, PROGRAM EXECUTE, and OIP
in one chain, which could turn a write failure into repeated block-allocation
attempts and the historical `Allocator out` / `write required 133 attempts
failed` failure mode.

YAFFS now propagates cache-write and readback failures at the cache, file, and
POSIX adapter boundaries. A dirty cache that fails writeback remains resident
for retry; a later successful flush clears it. Cache allocation does not hand
out a dirty entry after a failed flush. The product override also sets
``yaffs_wr_attempts`` to `8`: the SDK default of `0` is interpreted by this
YAFFS lineage as unlimited retries, which can consume every erased block when
one page persistently fails write or verify. The loop now stops after eight
attempts, logs the bounded failure, and returns the existing `-EIO` path instead
of producing repeated `Allocator out` messages.

Board evidence on 2026-12-21 confirms the distinction between a dirty
filesystem and an application write storm. A previous `/data` state mounted
with `free=58` chunks and immediately emitted `yaffs tragedy: no more erased
blocks` / `Allocator out` before application services started. Rewriting the
corrected three-partition image restored `/data` to `free=40954`; two cold boots
then mounted `/fs` (`free=12505`) and `/data` (`free=40954`) without allocator or
SFC errors, and Palm ran at 8 FPS. The dirty state is therefore historical
NAND/YAFFS recovery debris, not a normal dashboard write volume.

Host regression evidence in `<workspace>/Hermes/tmp/yaffs_host_test`:

- `read_fault_test` plus `scan_harness2_override`: clean and FIXED data pass;
  UNFIXED/UNKNOWN data, cross-page faults, and header faults fail cleanly with
  `errno=-5` where applicable and `writes=0` / `erases=0`.
- `cache_fault_test`: overwrite-then-sync clears the dirty entry; forced flush
  failure returns `-EIO`, retains one dirty entry, and the second sync succeeds;
  forced persistent write failure reaches exactly eight bounded attempts and
  returns `-EIO`; partial-page read fault returns `-EIO` without writing.
- `partition_map_test`: `/fs`/`/data` partition mapping stays within the
  expected block ranges and performs no writes or erases during read-only scan.

## SFC NAND on-die ECC and YAFFS error propagation

After the storage split exposed intermittent empty-block scan and allocator
failures, the product override layer now explicitly configures and verifies the
FORESEE `FS35SQA001G` (`0xCD71`) internal ECC state (`B0h[4]`). The product
reference material for the same F35SQA family states that internal ECC is
enabled by default and protects 512-byte main data plus a 16-byte segment.
The chip reports segment ECC state in `C0h[5:4]`: `0` clean, `1` one-bit
corrected, `2` uncorrectable. The SFC layer latches this field after cache
reads, MTD raw exposes it, and the YAFFS NAND bridge maps it to YAFFS ECC
results so corrupt chunks are not silently treated as clean data. The board
timing override uses sample-delay 5 for the 100 MHz SFC working clock; the
initialization clock retains delay 4. Unreadable or unknown ECC status is
treated as `YAFFS_ECC_RESULT_UNKNOWN` (not as clean or unconditionally
uncorrectable), while explicit `2/3` is `UNFIXED`.

The YAFFS2 tag-marshalling override clears caller-owned `yaffs_ext_tags`
before every read, preserves the bridge's page ECC result after the in-band
tag unpacker clears the structure, and initializes `query_block` tag state,
preventing a failed NAND read from scanning random stack fields. The
`UNFIXED`/`UNKNOWN` object-data and header paths return failure; `yaffsfs`
propagates that failure as `-1` with `-EIO`. The `/fs` mount is passed through
DFS `rwflag != 0` as read-only; scan-time mutations, checkpoint reads/writes,
background GC, and NAND writes/erases are all rejected.

Host fault-injection checks against the current `fs.yaffs2` cover clean data
(`2032` bytes), `FIXED`, `UNFIXED`, `UNKNOWN`, cross-page failure after a valid
first page, and object-header faults; all failure cases returned `-1`/`-EIO`
or `YAFFS_FAIL` with `writes=0` and `erases=0`. The historical 2026-12-17 V1
build succeeded:

- `g32s10_v1.bin`: 6,471,812 bytes, SHA-256
  `12217ca82fbb1fa371b5db3b6b06507b62791cc9d941ef343cf91844330a27c6`;
- `spl_with_zero.bin`: 6,504,580 bytes, SHA-256
  `ec794a344b77794896679e03d0676f5294c6ab820d2b4ccbc050f6c64622212c`;
- whole-device `s10-rofs-tags-final-full.bin`: 134,217,728 bytes, SHA-256
  `671331c14b8eac32bf9dc6e5c59f3fe08c434e59c153a54cd95176444f66040a`.

The 2026-12-21 board run subsequently confirmed the startup feature readback
(`feature=0x11`), `/fs` and `/data` mounts, no allocator/ECC fault during cold
boot, and `/data` create/write/delete plus cold reset persistence.

## SFC NAND `all` partition compatibility

Some production NAND images expose only one Burner partition named `all`
covering the device. The product builds a single runtime compatibility layer in
`sdk_overrides/code/middleware/sfc/src/im_sfc_nand.c`, replacing the SDK SFC
source through `sdk_overrides.cmake`. After the parameter block is read and
validated, a sole full-device `all` entry is expanded in memory to:

- `uboot`: offset `0x0`, size `8 MiB` (`0x800000`);
- `fs`: offset `0x800000`, size `0x2800000`;
- `data`: offset `0x3000000`, size `0x5000000`.

The flash parameter block is not modified in memory; images carrying only
`all` are normalized to `uboot + data` for compatibility. The current product
image instead embeds `uboot + fs + data`, so `/fs` is read-only and `/data`
holds writable configuration. The normalized SFC snapshot flows through the existing
`im_sfc_nand_init()` -> `im_mtd_raw_attach()` -> `im_mtd_nand_devices_register()`
path, so the configured DFS/YAFFS2 auto-mount of `/data` works without
changing Kconfig or filesystem code.

## Bluetooth stale-key and stop-failure recovery

A2DP stop failure must not silently become an ACL teardown. The product sink
now returns its close result; the A2DP profile is retained if that close
fails. Role teardown waits for the asynchronous product-sink retirement via a
noinline product hook whose SDK default remains weak. A2DP signaling also
rejects a connection before classic security reaches `LEVEL_2`.

Security failures `0x06` (`PIN_OR_KEY_MISSING`) delete the board-side stale key
after ACL release and log `before/after`. The HCI disconnect reason is carried
through `im_bt_event_t` and `im_bt_status_t`, and `bt_media` prints it as
`disc=0xNN`. The phone may still hold the opposite stale key; the recovery
procedure therefore clears the phone pairing once before retrying. Board
acceptance of this v155 isolation image produced a confirmed board-side
recovery: the first stale reconnect returned `0x06`, the board removed its
key, the phone re-paired, security reached `LEVEL_2`, A2DP and AVRCP opened,
and the later `0x13` was a phone-initiated release.

v156 closes the subsequent state race. The SDK's public status snapshot is
published periodically and may still contain `connected=1` immediately after
`IM_BT_EVENT_LINK_DOWN`. The service therefore keeps `s_event_link_connected`
under `s_state_lock`, updates it directly in the event callback, resets it on
a generation change, and uses that latch when applying
`CONFIG_BT_SERVICE_AUTO_DISCOVERABLE`. The apply return code and final state
are logged. The built configuration has 488 LVGL sources compiled `-O2`,
LVGL-family LTO disabled, ARGB8888 direct DPU scanout, I2D outstanding limit
1, and the 1100 MHz SPL. The cold boot passed with 48-49 FPS, zero I2D errors,
zero DPU underruns, `enabled=1`, `discoverable=1`, and no peer.

v157 fixes the remaining profile-initiation gap. The v156 phone test reached
classic security `LEVEL_2`, but the phone never opened AVDTP signaling PSM
`0x0019`; after about 26 seconds the controller returned HCI reason `0x08`.
The A2DP standard permits either peer to initiate signaling. The product
service now handles `IM_BT_EVENT_LINK_SECURE` in the Sink role and calls
`avdtp_connect(address, AVDTP_SINK, &cid)` on the Bluetooth Host task. The
adapter exposes this through a role-specific
`im_bt_ops_t.a2dp_sink_connect()` hook while the Source API remains unchanged.

A live phone test produced `pairing/security complete level=2`,
`bt service: sink AVDTP connect requested`,
`[swtbt_stack_a2dp_sink] signaling connected ... cid=0x0001`, and
`[swtbt_stack_avrcp] connected ... cid=0x0001`. `bt_media` then reported
`connected=1 avrcp=1 input=1` and remained connected beyond the former
timeout. `streaming=0` and zero packet counters are expected until the phone
actually starts media.


## 2026-12-22 service cleanup decisions

- Rapid power requests now use a latest-target mailbox with generation guards.
  The worker never waits synchronously for Bluetooth teardown; OFF queues the
  BT worker after backlight, display, audio and turn outputs are stopped.
- Bluetooth media cancellation is worker-owned. The service validates its
  mutex initialization before clearing pending state and queues AVRCP cancel
  requests through the existing AVRCP dispatch path, and media toggle/next/
  previous/cancel decisions execute on the BT Host task rather than mutating
  Host-owned state from the UI thread.
- The Bluetooth initialization path re-reads `enable_requested` after its
  multi-second bring-up. A power-off that arrives during initialization is
  therefore the target applied at the end of that pass.
- Splash task retirement is explicit. A second async start is rejected while
  the previous task is being joined, preventing two tasks from sharing the
  static splash state.
- Product audio resources are loaded from `/fs`; stream pointers and lengths
  are snapshotted under the audio lock before a queue operation, and resource
  load failures are logged once while the service retries quietly.
- All SDK/component changes remain under `sdk_overrides/` and are wired by
  `sdk_overrides.cmake`; no SDK tracked source is edited.

## 2026-12-18 v219 no-AI variant decisions

- The `dashboard_speaker` UI worker starts the SKW6621 service only after
  `dashboard_splash_is_active()` becomes false.  This intentionally preserves
  the 2.8 s splash audio tail; starting `board_wifi_init()` earlier caused the
  high-priority WiFi/SDIO firmware download to preempt the last PWMA periods.
- The `swtbt_stack_host` task uses one priority level above the LVGL UI worker
  so HCI RX consumption remains responsive during 50 Hz redraws.  The host log
  remains at ERROR and the product BT debug Kconfig option is disabled.
- IMAF mixer and PWMA runtime stay in `sdk_overrides/code/components` and
  `sdk_overrides/code/middleware`; no SDK tracked file is modified.
