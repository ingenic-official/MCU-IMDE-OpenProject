# G32S105 IMSPEED Feature Plan

> This document is the requirements source of truth. It records what the
> product must do, how it will be accepted, current status, dependencies, and
> explicit exclusions.
>
> When the user adds or changes a requirement, update this file in the same
> change. Implementation status must agree with `CURRENT_STATUS.md`.
>
> Last updated: 2026-12-22 CST

## 2026-12-21 hardware and resource direction

- Remove touch from the current build. Headless serial control replaces the
  Christmas button.
- Keep all runtime image and font payloads outside the firmware. Source
  resources are packaged in `/fs` and loaded once during UI startup.
- Christmas mode is toggled with `xmas on|off|toggle|status`; Bluetooth and
  audio services remain independent.
- The new G32S105 board profile includes fill light, microphone/speaker,
  SC035 palm-presence input, and the bench MPU6050 on PA00/PA01 software I2C;
  touch remains removed.

## Status and priority

Status values:

- `DONE`: implemented and verified against every observable acceptance item.
- `VERIFY`: implemented end to end, with a named physical or visual check
  still outstanding.
- `PARTIAL`: delivers part of the accepted behavior, with the gap named.
- `IMPLEMENTED`: code path exists but has not passed build and flash.
- `BUILT`: the current artifact contains the change and built successfully.
- `FLASHED`: the artifact was programmed, but hardware acceptance is
  incomplete.
- `SUPERSEDED`: replaced by a later decision; retained for history.
- `DOING`: currently being implemented.
- `PLANNED`: accepted scope, not started.
- `BLOCKED`: accepted scope, waiting for hardware, resource, or an external
  decision.
- `DEFERRED`: paused by a current product decision. Code and assets may be
  preserved in an external archive as future reference, but they are not part
  of the product source tree, active runtime, build, verification matrix, or
  delivery sequence.
- `PENDING USER CONFIRMATION`: mentioned as a possible direction, but not yet
  an approved product requirement.
- `HISTORICAL`: retained for comparison and excluded from current scope.

Priority values:

- `P0`: required for the current integrated demonstration.
- `P1`: next product-level capability.
- `P2`: later enhancement.

## Product direction

The product is an IMSPEED motorcycle instrument centered on a dark,
high-contrast cockpit display. Static visual materials are pre-rendered;
dynamic layers use LVGL. The design should carry the texture, dial, lighting,
and typography of the supplied reference while remaining practical on the
G32S105 memory and PSRAM bandwidth.

The map is paused. The current instrument does not create or render a map
object. The legacy map source, generated images and tools are archived outside
the product tree, leaving no map implementation in the product source
baseline. V0 vehicle telemetry, including turn state and the existing
turn-phase field, remains active.

Product resources and generated artifacts follow these boundaries:

- Product code and source assets live under `smart-two-wheeler-cockpit`.
- Build products are generated in place under
  `build/smart-two-wheeler-cockpit/`; build commands do not copy them to
  Hermes.
- Durable non-build previews, logs, and evidence may live under
  `<workspace>/Hermes/artifacts`.
- Temporary files live under `<workspace>/Hermes/tmp`.

## NAND recovery acceptance

| Item | Acceptance | Current status |
|---|---|---|
| On-die ECC | `FS35SQA001G` reports internal ECC enabled (the part documents default-on ECC); `B0h[4]` is verified as on; `C0h[5:4]` status is propagated to YAFFS and read failures are rejected | `VERIFY`; final image built and host fault-injected, board validation pending |
| Three-partition layout | Boot uses `0x0..0x800000`, read-only `/fs` uses `0x800000..0x3000000`, writable `/data` uses `0x3000000..0x8000000` | `DONE`; byte-checked image and 2026-12-22 cold boot confirmed `/fs` and `/data` mounts; repeated dirty-partition recovery remains a separate field check |
| YAFFS health | Cold boot scans the expected partition ranges for `/fs` and `/data`, with no ECC/allocator fault and both mounts reported ready; `/fs` permits no writes, checkpoints, or GC; `UNFIXED`/`UNKNOWN` reads return `-EIO`; write retries are bounded | `VERIFY`; board repeated cold boots clean after `/data` repair and host write-retry fault test passes; dirty-old-partition recovery remains a field cleanup case |

## v219 filesystem + Palm OK proxy variant

This v219 baseline is the current bench demonstration target, with the Palm OK
proxy enabled and KWS excluded from the release tree; the MPU6050 path was restored on 2026-12-21:

| Requirement | Acceptance | Status |
|---|---|---|
| MPU6050 automatic turn | PA00/PA01 software I2C, address/ID 0x68, Z-axis detection, startup calibration, and V0-owned turn state; simulated turns only when GPIO I2C is disabled | `VERIFY`; clean V0/V1 build, board flash and physical rotation pending |
| No removable card | MSC0/DFS card path and SDC references removed; assets load from `/fs` and writes stay under `/data` | `DONE`; `/fs` and `/data` mount on board |
| Palm presence trigger | SC035 MIPI + multiobjectDet gestureDet OK-class (`18`) proxy runs at 8 FPS, uses `/fs/models/s10_multi_person_ges_reid.mgk`, lowers the gesture confidence threshold to `0.35` and uses three stable frames; KWS is excluded from the release tree | `DONE` for the OK proxy: cold boot stayed OFF; OK hits toggled OFF→ACTIVE→OFF→ACTIVE, the visible 168-frame splash completed, and no EOD/pan-display fault appeared; the 792 MHz image boots with `stable=3` and `Power state=OFF`; real palm-vein identity remains a future provider |
| Turn audio | A 3-second simulated turn produces consecutive ticks from `/fs` with one stream, then closes without PWMA XRUN | `DONE`; v7 cold boot |
| Bluetooth startup order | No SKW6621/SDIO bring-up overlaps the opening audio tail; `IMSPEED` becomes enabled after splash audio closes | `DONE`; v7 cold boot |
| Bluetooth coexistence | During a streaming run, the A2DP ring has no drops/XRUNs and `IMSPEED` remains connected | `DONE`; v7 board run |

Frozen manual Workbench guide: `build/releases/v219-noai-imu-v7-20261218/WORKBENCH_MANUAL.md`;
selection directory: `build/releases/v219-noai-imu-v7-20261218/workbench-manual/`.
The selection directory contains exactly `spl_with_zero.bin`, `fs.yaffs2`, and
`data.yaffs2`; map them to `uboot` (`0x0`, `0x800000`), `fs` (`0x800000`,
`0x2800000`), and `data` (`0x3000000`, `0x5000000`), and do not select the raw
`g32s10_v1.bin`. The complete 128 MiB image remains at
`build/releases/v219-noai-imu-v7-20261218/payload/g32s105-v219-noai-imu-v7.bin`
for whole-device tooling (SHA-256
`007e3089a0069b6ef3ffcb0d67a9535465497b42caf811bda3b4b7343113aa22`).

The current development Workbench images are in
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/`: select
`uboot-3part.bin` (offset `0x0`, size `0x800000`), `fs.yaffs2` (`0x800000`,
`0x2800000`), and `data.yaffs2` (`0x3000000`, `0x5000000`) for a three-slot
flash, or use `s10-palm-v219-efuse792-full.bin` for whole-device tooling.
The `uboot` image carries the notification/partition table at `0x6800` and the
latest V1 payload at `0x8000`; verify those offsets before flashing.

## Current refactor requirements (source milestone)

| Requirement | Delivery choice | Status |
|---|---|---|
| Flat source layout | Product code is in `src/` and `include/`; no `project/` tree | `DONE` |
| SDK isolation | SDK/component patches live in `sdk_overrides/` and are wired by `sdk_overrides.cmake` | `DONE` |
| Storage | Runtime resources come from SFC NAND YAFFS2 `/fs`; writable state stays under `/data`; no removable-card path | `DONE`; both partitions mounted on board |
| Build entry | Use SDK `tools/imde/imde.py` directly; outputs in SDK project-root `build/smart-two-wheeler-cockpit/{v0,v1}`; no project scripts | `DONE` |
| SPL | Use SDK built-in `g32s10-spl-sfcnand-efuse-792-uart0.bin`; do not maintain project SPL | `DONE`; restored 792 MHz image cold-booted at `CCLK=792000000 Hz`; custom 1080 MHz experiment rejected after `unsupported read timing` |
| Palm trigger | SC035 + gestureDet OK proxy starts the current v219 filesystem variant; KWS is excluded from the release tree | `DONE` for the proxy path; `VERIFY` for repeated real-device soak |
| Voice trigger | Excluded from the current v219 no-AI variant | `SUPERSEDED` for this variant; retained in the full-product plan |
| Memory visibility | The SDK `free` command reports FreeRTOS heap statistics; static image, code/RO, BSS, and stack sizes are audited from the build map | `DONE`; the diagnostic-only static-memory override was removed on 2026-12-22 |

## Requirements review and delivery gates

The current requirements map to these implementation choices:

| Capability | Delivery choice | Acceptance boundary |
|---|---|---|
| Translucent instrument | ARGB8888 LVGL DIRECT, with costly material baked | Real alpha and correct colours, with no black frames, persistent tearing, or underrun |
| Values, arcs, needle, warning lamps | Native bounded LVGL objects | Updates occur only when the displayed value changes |
| Map movement | `DEFERRED`; legacy implementation is archived outside the product tree | Not part of the product source baseline, current runtime, or acceptance gate |
| LVGL double-buffer sync | Dirty-rectangle CPU/I2D copy | No routine full-screen copy after a local invalidation |
| Large opaque scene plus transparent UI | IPU one-background/one-OSD direct output to DPU | Demonstrated colour, alpha, lifetime ownership, and underrun on this EVB |
| JPEG boot sequence | JPEGD to NV12 with bounded `/data` read-ahead | Repeated cold boot completes without competing NAND/DFS access |
| Video or future map texture resize | Scaler on Y/NV12/YUYV only | No unsupported ARGB8888 Scaler assumption |
| CPU hotspot acceleration | Selective experiment after pixel traffic is reduced | Measured gain on the same workload and output format |

The SDK contains no reusable map, tile, vector-map, Skia, WebView, or
MapLibre Native renderer for this target. GPU-oriented automotive map stacks
remain architecture references only. If map work is explicitly resumed, the
viable sequence starts with an authored panning corridor, then considers a
bounded raster-tile cache if free roaming is required.

For the current 50 Hz panel, active-workload performance is accepted when:

- the sustained active-window target is approximately 45 FPS;
- `content_fps` p50 is at least 45 and p95 is at least 40;
- every supported motion/scroll window remains at or above 35 FPS;
- DPU `underrun=0`, I2D errors are zero, and there is no GUI stall over
  100 ms;
- the visible sequence has no black frame or persistent tear.

60 FPS is not a product requirement. The current 50 Hz panel remains the
baseline; 60 Hz is not planned as a delivery milestone.

## P0: instrument and runtime foundation

### Current iteration gate

The current board-audited baseline is v219 plus the 2026-12-22 service/image fixes. It carries the established display,
audio, Bluetooth media, MPU6050, and reliable AVRCP transport-control paths
together. The final v219 artifact is:

- V1-combined image
  `build/releases/v219-tyre-temp-final-20261216/payload/g32s105-v219-tyre-temp-final.bin`,
  SHA-256
  `d3308c02fc7cc71ee6b0014ee432f88b93155379267dd45715993eb89b35da38`.
- V0 image `build/v219-v0/artifacts/g32s10_v0.bin`, SHA-256
  `5b5de0e5ed51662ea7ae00294134a4ffcea3a58d793761fa47f08532349e069b`.

Workbench operation `audit-v219-clean-current-20261216-20261216-050308` succeeded.
On-board perf samples report 48-49 FPS, roughly 31-51% during boot/radio
startup and 31-43% steady, zero I2D errors,
zero DPU underruns, and fresh V0 data. These samples establish the combined
board path, while the remaining physical acceptance items stay `VERIFY`.

The image retains the v104 data-correctness fixes, explicit `WAIT`/`STALE`
behavior, V0-owned turn state, 64 px edge masks, the producer-clean hint fast
path, and the measured 50 Hz demonstration producer. Current gaps are:

1. Retain one same-image `WAIT→V0→STALE→V0` trace that interrupts a live turn
   or warning, then verify reconnect without replaying missed transients.
2. Keep the visual map and its archived prototype out of the current firmware
   and product source tree.
3. Extend the performance evidence to every supported active workload, with
   p50/p95 histograms and visible tear/black-frame review.
4. Perform the user-driven physical left and right rotations and accept the
   automatic IMU side, release, lamps, and turn audio.
5. Complete v144 phone pairing, AVRCP transport control, A2DP playback,
   pause/resume, audible quality, and reconnect acceptance.
6. Keep the current image hash and archived diagnostic evidence attached to
   each acceptance result.

### F-001 Single IMSPEED instrument

- Requirement: Provide one coherent instrument screen; keep old demos,
  speaker experiments, and unrelated pages out of the product entry path.
- Acceptance: boot and cold start show the IMSPEED instrument directly after
  the intended boot sequence.
- Current status: `DONE`
- Evidence: `ldash_dashboard.c`, current cold-boot log.
- Dependencies: panel, LVGL, assets.

### F-002 Vehicle data model

- Requirement: Simulate realistic, connected vehicle behavior rather than
  unrelated random values.
- Acceptance: power affects speed; speed updates distance and odometer;
  observed top speed and peak power persist; battery, voltage, range, average
  speed, tyre temperatures, and pressures respond consistently.
- Current status: `VERIFY`
- Evidence: V0 model in `dashboard_link.c`, live V0 telemetry logs.
- Dependencies: V0 IPC producer.
- Open acceptance gap: source relationships are present, but display-level
  continuity of range, voltage, odometer, and round-trip loss requires the
  same-image physical trace described by F-046.

### F-003 V0/V1 ownership

- Requirement: V0 produces simulation and V1 only handles display-side work.
- Acceptance: fresh runtime values contain `source=V0`; disconnecting V0
  makes the display stale instead of silently launching another simulator.
- Current status: `DONE` for vehicle telemetry and turn-state ownership. The
  map is deferred and is not required for this status.
- Evidence: 64-byte IPC samples at approximately 50 Hz in the current
  bounded-rate experiment and archived diagnostic records.
- Dependencies: SDK IPC.

### F-004 Runtime monitor removal

- Requirement: The production instrument must not display a permanent
  development monitor or run its periodic diagnostics sampler.
- Acceptance: no monitor object, monitor timer, rolling histogram, or periodic
  `dashboard perf:` log exists in the production entry path.
- Current status: `DONE`; the v219 image cold-booted and board diagnostics
  confirm no permanent monitor or periodic sampler.
- Evidence: the complete pre-removal source and firmware are preserved in
  the v219 release source snapshot. On-demand shell
  diagnostics remain available.

### F-005 Stable ARGB8888 display path

- Requirement: Preserve translucent/glass/highlight effects while avoiding
  black frames, tearing, and FIFO underrun.
- Acceptance: normal dashboard interaction sustains smooth output with zero
  underrun, no persistent tearing, and bounded frame synchronization.
- Current status: `VERIFY`
- Evidence: ARGB8888 DIRECT double buffer, I2D outstanding=1, DPU QoS,
  EOD lease, and `underrun=0`. A recorded interaction scan is still
  needed for the no-black-frame and no-tearing part of acceptance.

### F-006 Quality and performance budget

- Requirement: Maintain approximately 45 FPS in sustained active workload at
  the current 50 Hz panel rate. During supported motion and scrolling, the
  observed floor must remain at or above 35 FPS.
- Acceptance: normal changing data, scrolling, and turns maintain
  the approximately 45 FPS sustained target, with no underrun, I2D error,
  black frame, persistent tear, or multi-frame stall.
- Current status: `VERIFY` for current turn and normal dynamic content.
- Evidence: v93 worst burst was 26 FPS; v94 produced 38-46 FPS active windows.
  The v104 50 Hz producer raised sustained activity to 41-49 FPS. v114
  preserved the former 51/56-second windows at 47/49 FPS and produced active
  windows of 47-49 FPS with p50 49. I2D errors and DPU underrun stayed zero,
  true EOD waits were zero, and every qualifying internal frame hit the clean
  fast path. A retained physical video review for tearing remains outstanding.
- Guardrail: the 50 Hz panel caps steady presentation at about 50 FPS.

### F-007 Display timing and cache attribution

- Requirement: Every display operation has one measurable owner. Normal LVGL
  DIRECT refreshes clean the pixels LVGL writes, without the DPU commit path
  silently cleaning the full frame again for those same pixels.
- Acceptance: the commit-side clean is timed; the duplicate is removed only
  for producers that declare pixels already clean; splash, external layers,
  scroll shifts, and every other producer retain their required maintenance.
- Current status: `VERIFY`
- Evidence: LVGL DIRECT passes a one-shot producer-clean hint after all dirty
  areas are maintained. The DPU backend skips its duplicate full-frame sweep
  only for a clean internal frame with that hint; external/user, non-memory,
  first-frame, scroll-shift, splash, and unproven paths keep the full clean.
- The v104 and v114 performance logs report `clean_skip=1000` per mille in
  every observed active interval. Open acceptance gap: commit-clean latency is not
  split from producer clean in every diagnostic path.

### F-008 Display experiment gate

- Requirement: Tune engine concurrency and compiler settings only through a
  retained A/B matrix at the same clock, panel rate, image hash, and workload.
- Acceptance: each variant records active FPS p50/p95/min, render/flush,
  DPU EOD wait, damaged pixels, I2D latency and errors, LVGL/DPU cache time,
  heap, underrun, and visible-state review.
- Current status: `VERIFY`; the reusable matrix scripts and v94 baseline are
  retained, and Gerrit change 4928's LVGL9 pure-SIMD AIE128 path now has a
  completed cold-boot and same-workload A/B comparison in v159.
- Evidence: v159 retained 48-49 content FPS and reduced median CPU/GUI from
  `34%/33.5%` to `32%/30%` and render p50 from `8 ms` to `6 ms`; I2D errors
  and DPU underruns stayed zero. The normal production config remains
  non-AIE until longer audio, touch, warning, boot-animation, and reconnect
  acceptance completes.
- AIE guardrail: enable only with `CONFIG_ENABLE_AIE`,
  `CONFIG_SAVE_AIE_CONTEXT`, `CONFIG_AIE_VECTOR_BITS=128`, and
  `-fno-tree-vectorize`. Without the last flag, the exact upstream submission
  stopped before panel setup on this board.
- Guardrail: LTO, O2/O3, AIE, and higher CPU clocks are lower priority than
  reducing duplicate full-frame traffic and damage area.

## P0: instrument feedback

### F-010 Dashboard turn indicators

- Requirement: Left and right indicators are instrument functions. They must
  blink while a turn state is active.
- Acceptance: each accepted turn source produces several green blinks on the
  correct side without leaving a lamp stuck on; an IMU-derived turn releases
  from the same V0 state after the release window.
- Current status: `VERIFY`
- Evidence: the V0-owned turn phase and 350 ms lamp blink are present. v144's
  stationary IMU state remains clear; physical left/right rotation must now
  prove both sides and release on the current image.

### F-011 Turn input ownership and simulated fallback

- Requirement: V0 is the only turn-state owner and must accept sensor input
  without giving the UI a second turn timeline. A compile-time synthetic cycle
  may remain for demonstrations and diagnostics.
- Acceptance: the MPU6050 left/right yaw signal emits the common V0 turn flags;
  the user-driven physical rotation produces the requested side, and return to
  rest clears it after release confirmation. The optional synthetic left/right
  cycle still produces its documented demo windows.
- Current status: `VERIFY`
- Evidence: v144 polls an MPU6050 at 50 Hz on PA00/PA01 software I2C and
  reports address/ID `0x68`, `h=1`, `cal=200/200`, `axis=z`, and `err=0`.
  Stationary logs report `turn/cand=0`. The required user-driven left and
  right rotations have not yet been completed, so sensor direction, release,
  and downstream lamp/audio behavior remain `VERIFY / 待验证`.

### F-012 Deferred map turn response

- Former requirement: The map camera and vehicle marker must consume one
  V0-owned positioning state. The UI must not start an independent map turn
  timeline.
- Former acceptance: a timestamped V0 sequence defines vehicle heading and
  camera azimuth; both reach the same target, hold, and reset without a
  V1-generated second state machine.
- Current status: `DEFERRED`
- Rationale: the user paused the visual map because the result did not meet
  the interface goal expected by 2026-12-14. No map pose consumer is active.
- Retained: V0 still owns the turn duration and `turn_phase_ms` in the same
  sample as the lamps. The former V1 phase-table code and assets were archived
  outside the product tree.

### F-013 Deferred map content boundaries

- Former requirement: Show map layout, road hierarchy, and lane markings only.
- Former acceptance: no route, destination, navigation arrows, NAV/GPS status,
  coordinates, zoom level, ETA, or map speed bubble.
- Current status: `DEFERRED`
- Boundary to retain if the map returns: navigation overlays remain excluded.

### F-014 Deferred map does not invent turns

- Former requirement: Road bends must not independently trigger indicators or
  a turn animation.
- Former acceptance: map camera moves only in response to the V0 left/right
  flags.
- Current status: `DEFERRED`
- Boundary to retain if the map returns: automatic bend detection and
  map-internal signal drawing remain excluded.

### F-015 Deferred map turn rendering cost

- Former requirement: Camera motion and map scrolling must preserve the display
  budget on G32S105.
- Former acceptance: the map path declares every per-frame source and
  destination extent, stays within measured CPU/I2D/IPU capabilities, and
  introduces no per-frame full-map arbitrary-angle CPU transform or DPU
  underrun.
- Current status: `DEFERRED`
- Retained finding: six baked pose images proved image switching only. They
  did not prove continuous map translation, camera rotation, tile loading, or
  a real offline-map renderer.

### F-016 Deferred map placement

- Former requirement: a central map viewport follows the round-map reference
  and preserves the outer instrument information.
- Former acceptance: the map viewport occupies the central geometry and no
  upper-right card remains.
- Current status: `DEFERRED`
- Supersedes: the former `(704, 68, 304, 224)` upper-right-card decision.
- Current runtime: no map object is created. The prior layout constants and
  source files were removed from the product tree and archived for a possible
  future redesign.
- CMake: no map renderer source, generated map asset, or pose source is in the
  active target or product source baseline.
- Update path: no active map pose update or map-orientation call is made.

### F-017 Turn-state timing and reset

- Requirement: Indicator state and any future pose consumer derive from the
  same V0 sample and sample sequence. A timeout, cancel, or stale link must
  converge to the V0 state.
- Acceptance: each left or right state owns an unambiguous start, correct-side
  lamp behavior, deterministic cancel/release, and reset. The demo schedule
  still lasts 3 seconds on each side; MPU duration follows the sensor plus
  confirmation/release policy. Stale V0 input cannot leave a turn animation
  latched while the instrument has already cleared. A future map pose follows
  the same rule if reopened.
- Current status: `VERIFY` for MPU-driven active turn lamps; `DEFERRED` for
  map pose.
- Implemented: lamps consume authoritative V0 turn state. The MPU6050 emits
  that V0 state through the same left/right flags used by presentation. The
  former map pose consumer is not instantiated.
- Open gap: a same-image physical stale-interruption recording remains
  outstanding for the active turn/warning transients.

### F-018 Deferred map visual fidelity

- Former requirement: The map should use a modern dark automotive-map language at
  the final central viewport size. The supplied round map is a composition
  reference for map/vehicle interaction; its navigation-only elements remain
  excluded.
- Former acceptance: road hierarchy and lanes remain readable; the vehicle marker is
  anchored to map coordinates; no stale wedges, clipping, or mismatched
  map/marker motion appears.
- Current status: `DEFERRED`
- Retained finding: the former 304x224 artwork was a fixed decorative card,
  not a coordinate-backed viewport, and its marker was pinned to a screen
  pixel.

### F-019 Deferred map asset architecture

- Former requirement: Keep the authored map, camera, vehicle marker, and instrument
  overlays as separate responsibilities. A turn may not alter road geometry
  or invent a navigation route.
- Former acceptance: every central-viewport pose fills the full circle without
  stale wedges; the vehicle marker stays registered to map coordinates;
  firmware contains one compact fallback and a bounded map source rather than
  an unbounded collection of uncompressed screenshots.
- Current status: `DEFERRED`
- Archived evidence: the base and six 304x224 ARGB8888 poses occupy 1,906,688
  bytes of uncompressed pixels. The generated 12/18-degree previews also
  showed uncovered corner wedges because the rotation supersource was too
  small.
- Reuse gate: generate camera poses from a substantially larger authored map
  source and crop the central viewport around a V0-owned pose.
- Later option: use a bounded raster-tile cache with a viewport compositor;
  keep dynamic labels and HUD objects in LVGL.

### F-019A Deferred map integration tiers

- Former requirement: Evaluate map integration as a data/renderer problem, not
  as a collection of full-card images.
- Current status: `DEFERRED`
- If resumed, Tier A: an authored corridor larger than the central
  viewport, panned under a fixed-centre marker. V0 emits position, heading, and
  sequence.
- Tier B, later option: a bounded raster-tile cache with a viewport compositor
  for a larger authored area.
- Tier C, later option: an authored vector renderer or applied road-strip
  renderer. MapLibre Native, Mapbox GL, WebView, and Skia are reference
  architectures only; the SDK contains none of their required rendering stack.
- Reuse acceptance: the chosen tier runs without synchronous storage/DFS access
  in the render path, preserves road alignment, and has a measured cost for pan,
  turn, and cache miss.

### F-046 Instrument data continuity and stale-state acceptance

- Requirement: Preserve a single coherent runtime state for all displayed
  values and fail safe when V0 input becomes stale.
- Acceptance: one V0 sequence trace reproduces power, speed, odometer, range,
  voltage, battery, top speed, peak power, tyre values, time, and indicator
  changes without hidden UI fallback. On V0 loss, time-varying motion freezes
  or enters a named stale state; an existing indicator, warning, or animation
  must not continue using a private UI clock.
- Current status: `VERIFY`
- Implemented: after the 400 ms timeout, the V1 data consumer enters `STALE`, transient
  effects stop, pending edge presentation is cancelled, and reconnect applies
  the latest snapshot without replaying missed transients. There is no current
  map pose to reset.
- Open acceptance gap: the same-image V0 sequence trace, image hash, and a
  retained physical interruption recording are still required.

### F-047 Input command arbitration

- Requirement: Touch, simulated input, voice, and future CAN all enter through
  one serialized command model. Display code never competes with a second
  vehicle or indicator state machine.
- Acceptance: simultaneous commands have a defined priority; duplicate
  commands are suppressed; cancel and timeout work for latched indicators;
  stale/reconnected input converges to the latest valid V0 state.
- Current status: `PLANNED`
- Scope: controls indicator behaviour through V0. Future map camera movement
  is outside current scope and no route planning is implied.

### F-047A Real-data vehicle input contract

- Requirement: Let IMU, motor, BMS, and future optional pose/map sources attach
  independently without rewriting the UI or replacing an already deployed
  protocol.
- Layering: source driver -> normalized signal -> V0 vehicle state -> versioned
  snapshots -> V1 merged state -> render-only adapter -> LVGL view. No source
  driver may include LVGL or write a dashboard widget.
- Messages: split the monolithic high-rate packet into `FAST_STATE`,
  `POWERTRAIN_STATE`, `POSE`, `SUMMARY`, `EVENT`, `COMMAND`, and
  `COMMAND_ACK`. Each message has a fixed size, version, sequence, monotonic
  sample time, producer boot ID, and validity mask.
- Rates: fast state about 40 Hz, powertrain about 5 Hz plus changes, pose at
  10 Hz or less plus changes, summary about 1 Hz plus changes. Raw gyro samples,
  CAN frames, ADC counts, future map tiles, and full diagnostics do not cross
  this high-rate display ring.
- Acceptance: adding a motor or BMS source requires only a source adapter and
  field mapping; the UI does not gain new vehicle state machines. A source
  disconnect invalidates only its fields. Unknown is never represented as
  zero.
- Current status: `PLANNED`
- Existing monolithic 64-byte protocol is a migration bridge and is
  `SUPERSEDED` as the long-term public interface.

### F-048 Vehicle-state correctness audit

- Requirement: Correct the physical and protocol semantics behind displayed
  values before further visual tuning.
- Acceptance:
  1. Tyre temperatures use one documented unit and boot near `24–30 °C`.
  2. Range uses energy and distance measured over the same interval and cannot
     jump hundreds of kilometres at startup.
  3. Every status bit fits the wire field and survives the V0 to V1 round trip.
  4. Energy accounting names battery-side and mechanical power explicitly so a
     loss term is not applied twice.
  5. Speed thresholds compare the common deci-km/h representation everywhere.
  6. First V0 sequence `0` is applied once, not repeatedly.
  7. Persistent totals and this-run maxima are labeled and initialized
     consistently.
- Current status: `VERIFY`
- Evidence: v94 fixes the integer-degree tyre values, same-interval range
  energy/distance baseline, 16-bit status flags, and valid first sequence zero.
- Open acceptance gap: one same-image V0 trace still needs to verify all
  cross-field relationships and every status bit through V0/V1. Items 4, 5,
  and 7 remain source-review items until that trace is retained.

### F-049 Pre-data display state

- Requirement: Before the first fresh V0 sample, show an explicit waiting state
  instead of fabricated running values.
- Acceptance: `WAIT` shows placeholders for speed, power, time, tyre values and
  other live fields; values appear only after a valid V0 sequence. Transition
  from `WAIT` to `V0` and back through `STALE` is visible and deterministic.
- Current status: `VERIFY`
- Evidence: v94 renders `--`, `--:--`, and hidden temperature digits before the
  first valid V0 sample; the data state is `WAIT`. A deterministic same-image
  `WAIT→V0→STALE→V0` capture remains outstanding.

### F-050A MPU6050 automatic turn detection

- Requirement: Consume the MPU6050 through a sensor-to-intent adapter in V0.
  When the calibrated yaw rate exceeds a configurable threshold continuously
  for a configurable confirmation time, V0 enters a latched left or right turn
  state. Straight-line stability or an opposite turn clears/replaces it.
- Acceptance: auto detection emits the same V0 turn command used by manual,
  voice, and future CAN input; it cannot directly mutate LVGL. A manual cancel
  or opposite explicit command overrides auto detection. Sensor loss clears
  automatic turns and exposes a fault/stale reason.
- Signal policy: use gyro yaw rate, not accelerometer tilt. Apply gyro bias
  calibration, deadband, low-pass filtering, confirm time, enter/exit
  hysteresis, and a bounded auto-latch timeout.
- Configurable inputs: axis/sign, sample rate, bias samples, deadband
  `deg/s`, turn threshold `deg/s`, release threshold, confirmation time,
  release time, maximum auto-latch time, and manual-override priority.
- Current status: `VERIFY / 待验证` for the current v219 restore. The sensor,
  wiring, calibration, and stationary telemetry were proven on v144; the
  restored image is built but board flash and physical automatic-turn
  acceptance are pending.
- Hardware: PA00 is software-I2C SCL and PA01 is SDA. The primary address is
  `0x68`, and `WHO_AM_I` returns `0x68`.
- Historical v144 evidence: `h=1`, `cal=200/200`, `axis=z`, and `err=0` with
  continuing samples. Current build evidence is compile-only until the board
  is flashed.
- Signal policy: the restored Z-axis adapter uses 1 dps deadband, 4 dps arm,
  5 dps enter, 2.5 dps release, 6 deg enter angle, 300 ms enter confirmation,
  500 ms minimum hold, 350 ms release confirmation, and 3 s maximum lock.
- Current implementation boundary: sensor loss clears the turn state and the
  V0 sample marks `IMU_VALID` only while healthy and `IMU_FAULT` otherwise.
  The full versioned command broker, maximum auto-latch policy, and manual
  override are not yet wired to the IMU source.
- Open acceptance: the user must rotate physically left and right, then return
  to rest. The trace must show the correct `turn` side, a non-zero candidate
  through confirmation, the same V0 flags used by the lamps/audio, and release
  after the stationary window.

## P0: warning and status behavior

### F-020 High-beam double flash

- Requirement: Set high beam to flash twice when speed reaches 50 km/h.
- Acceptance: one armed crossing produces two visible pulses, then restores
  the prior state.
- Current status: `DONE`; shell and automatic triggers exist.

### F-021 ABS/TC alternation

- Requirement: ABS and TC indicators alternate during a deceleration event.
- Acceptance: visible alternation occurs within the requested deceleration
  window and both restore correctly.
- Current status: `VERIFY / 待验证`.
- Implemented: the automatic path retains the 2 km/h trigger threshold over
  about 500 ms (25 V0 samples), but compares unquantized `speed_mmps` history
  rather than the displayed 0.1 km/h value. At or above 15 km/h, a qualifying
  decrease starts four alternating 250 ms states. A running sequence is not
  restarted by later dense samples. The shell trigger remains available for
  isolation.
- Open acceptance gap: v123 automatically triggered the complete sequence and
  v122 framebuffer captures show both regenerated 36 x 36 masks, but the final
  combined continuous normal-driving sequence still needs user acceptance on
  the physical display.

### F-022 Turn priority over warning glow

- Requirement: Any active turn signal must suppress the red high-speed warning
  on both dynamic edge zones for the full turn interval.
- Acceptance: the active turn side blinks green and the opposite side remains
  dark; neither left nor right edge shows a red pulse during the turn; the
  fixed central 60-80 km/h red sector remains unchanged; if speed is still
  above 60 km/h after the turn clears, both red edge warnings resume; no lamp
  remains stuck.
- Current status: `VERIFY / 待验证`
- Implemented: a turn entry clears both red warning states and applies both
  edge states in the same LVGL call. Left and right asserted together are
  rejected as invalid, and both turn edges resolve to dark.
- Evidence gap: the combined normal-driving sequence must show that no red
  pulse remains on either edge while either turn is active, followed by red
  warning recovery above 60 km/h after the turn clears.

## P0/P1: storage and startup

### F-030 `/data` cold storage

- Requirement: Use the SFC NAND YAFFS2 `/data` partition for suitable cold
  resources through DFS without making normal dashboard operation depend on
  them.
- Acceptance: a missing/corrupt `/data` image or resource leaves the dashboard
  running from firmware assets; no DFS reads occur in frame rendering.
- Current status: `VERIFY`
- Evidence: `data.yaffs2` is packed by the build and the runtime paths use
  `/data`; a corrupt-partition/file test must be recorded on the same image.

### F-031 Theme assets

- Requirement: Keep large theme artwork and needle assets out of duplicated
  storage and load them without consuming per-frame PSRAM bandwidth.
- Acceptance: validated theme files are loaded into heap and published behind
  the LVGL lock; failure uses embedded defaults.
- Current status: `VERIFY`
- Evidence: `data/RAS/theme-default/{background,needle}.bin` are packed into
  `data.yaffs2`; target-side load and fallback remain `VERIFY`.

### F-032 User-provided final theme package

- Requirement: Support the supplied final resource package as `/data`
  content.
- Acceptance: `data/` matches the firmware's required manifest/version and its
  background, needle, icons, and previews load successfully.
- Current status: `VERIFY` on the board after packing `data.yaffs2`.

### F-033 Boot animation

- Requirement: Play the user-provided JPEG sequence through hardware decode
  before the instrument.
- Acceptance: cold boot completes the animation without hanging and then
  transitions to the instrument at the intended duration.
- Current status: `VERIFY`
- Evidence: v94 final decoded `136/168` source frames in `2.981` s, skipped
  32 frames to stay on the source timeline, entered the dashboard, and retained
  11,816 bytes at the splash task's minimum stack watermark. Sustained
  source-rate 60 FPS is not proven or required.

### F-034 Boot-animation `/data` reliability

- Requirement: Prevent NAND/DFS contention from stalling `/data` boot-animation
  reads.
- Acceptance: bounded sequential/windowed loading, no competing DFS resource
  access during playback, and no missed completion; verify repeated cold boots.
- Current status: `DOING`
- Already present: dedicated splash task stack, bounded EOD waits, sequential
  MJPEG reads from `/fs/RAS/media/boot`, single-path assembly for
  `mjpeg_index.bin` and `splash_mjpeg.bin`, and dashboard fallback when files
  are absent.
- Missing: the MJPEG pack in the tracked `data/` tree, windowed/bulk staging,
  and a repeated-cold-boot acceptance run with the final YAFFS2 image.
- Preferred design: 48-64 frame PSRAM window, not loading the full 11.6 MiB
  source into memory.

## P1: product integration

### F-040 Palm presence as boot trigger

- Requirement: Use the proposed GC0308/035 camera as a simulated palm-vein
  presence sensor; any detected palm presence authorizes boot/display start.
- Acceptance: camera input triggers the boot animation, then the instrument
  self-check/demo; loss of camera or false input leaves a defined safe state.
- Current status: `DONE` for the current v219 OK-proxy milestone. An earlier
  SC035 + multiobjectDet STOP proxy, stable-frame debounce, default-OFF state
  and power-toggle callback were cold-booted; four physical hits toggled the
  full product state `OFF -> ACTIVE -> OFF -> ACTIVE`, including display,
  audio and Bluetooth teardown/restore. STOP recall was too low, so the current
  source selects OK (`class_id=18`) and fixes the wake race between splash and
  LVGL. The final image was board-accepted: three OK hits toggled the full
  state, completed the splash, and produced no display-ownership fault. A true
  palm-vein model remains a future
  provider.
- Dependencies: camera board, capture path, cabling, palm-presence model.
- Preferred staged approach: camera capture through IMVF and I2D, followed by
  a low-frequency presence detector. The existing SDK face application is a
  reference for camera lifecycle, not a requirement to ship face identity
  recognition.
- The user's "035" description matches the SDK's SC035 DVP or MIPI drivers;
  confirm the physical interface before wiring and integration.

### F-041 Instrument self-check sequence

- Requirement: After power-on animation, run an instrument self-check/demo
  sequence before stable driving data.
- Acceptance: needles, arcs, and warning lamps enter a defined test and return
  to normal without stale pixels or missing assets.
- Current status: `IN PROGRESS` — fixed KWS phrase, PGA 31 capture, TNPU
  ownership, worker lifecycle, callback-to-power routing and UART diagnostics
  are implemented; physical phrase recognition and command expansion remain
  `VERIFY`.
- Dependency: final boot trigger and final animation.

### F-042 Voice recognition and commands

- Requirement: Support wake phrase and commands such as left turn, right turn,
  and power off.
- Acceptance: command recognition updates the same V0 vehicle state used by
  manual/simulated input; ambiguous commands do not latch indicators.
- Current status: `PLANNED`
- Planned commands: left turn on, right turn on, cancel indicators, shutdown.
- Hardware choice: microphone/audio front end still to be finalized.
- Existing SDK starting point: `app/app_audio` includes a TNPU-backed KWS
  pipeline and the wake phrase is already configured as `小飞小飞`.
- Missing work: map recognized events into a single command/state service,
  reuse V0 turn state, add timeout/cancel behavior, and validate the chosen
  microphone and false-trigger behavior on this board.

### F-043A Dashboard audio effects

- Requirement: Play the opening sound once at the first splash frame and one
  150 ms turn tick for each visual turn phase, using the same product audio
  service that will later serve voice prompts and Bluetooth music.
- Acceptance: the opening PCM begins within 100 ms of first-frame presentation
  and releases its stream at EOS. Each accepted turn phase generates one 150 ms
  tick every 350 ms; a 3-second demo turn produces exactly nine ticks at 0,
  350, ..., 2800 ms. The turn keeps one stream, releases it after draining, and
  produces no PWMA XRUN. Missing or invalid `/data` files do not block display
  startup.
- Current status: `DONE`
- Evidence: v126 cold boot loaded `14,400`-byte tick and `268,800`-byte splash
  PCM into PSRAM (historically from the removable-card path; the current tree
  maps the same files under `/fs/RAS/media/audio`), synchronized the opening
  stream within about 10 ms of the first decoded frame, and closed it at EOS. Repeated left
  and right turns each produced nine ticks and one stream start/stop with no
  PWMA write wait/Xrun. Active display windows remained 47-49 FPS with zero
  I2D errors and DPU underruns through about 240 seconds.
- Recovery note: the current `/data`-based build uses the corrected single
  `/fs/RAS/media/audio` path. On the 2026-12-17 image the audio service
  initialized, loaded resources and remained muted while OFF; live hardware
  audio during ACTIVE remains subject to the first-wake display timing issue.
- Runtime NAND compatibility: when the Burner parameter block exposes only
  one full-device `all` partition, normalize it in memory to `uboot`
  `0x0..0x800000` and `data` `0x800000..chip end` before MTD/DFS registration,
  while preserving explicit multi-partition tables.
- Dependencies: `/data` YAFFS2, IMAF Player, PWMA output.

### F-043A Stale-pair reconnect recovery

- Requirement: A phone reconnecting with stale or missing classic keys must
  not remain in a connect-then-disconnect loop.
- Acceptance: an unencrypted A2DP profile is rejected; `0x06` removes the
  board-side stale key without erasing unrelated bonds; `bt_media` exposes the
  HCI disconnect reason; after one phone-side removal of the old `IMSPEED`
  pairing, a normal encrypted reconnect reaches A2DP and remains connected.
- Current status: `VERIFY / 待验证`; stale-key removal, profile retention, and
  security gating are implemented in v155. V156 additionally owns link state
  directly in the Bluetooth event callback and restores discoverable mode
  after `LINK_DOWN`; the firmware cold-booted with page scan enabled. V157
  initiates AVDTP from the Sink after `LINK_SECURE`. A real phone completed
  pairing, AVDTP signaling, and AVRCP and remained connected beyond the old
  timeout window. Media streaming while the phone plays remains `VERIFY`.
- Dependencies: user-side phone pairing reset, based on the historical
  `PIN_OR_KEY_MISSING` (`0x06`) evidence.

### F-043 Bluetooth audio

- Requirement: Use Bluetooth as an audio/music source for the device.
- Acceptance: discovery/pairing, connection status on the instrument, playback,
  and source switching have defined behavior.
- Current status: `DONE`; v167 supports iPhone and vivo Android as standard
  SBC Audio Sinks. Both reached 44.1 kHz stereo media streaming and exercised
  AVRCP play/pause. The final vivo run passed 8,000 A2DP SBC media packets
  with zero drops, XRUNs, or decode errors. AAC, aptX, and LDAC are outside
  this release. One Source phone is supported at a time.
  The AVRCP-driven media view and transport calls are implemented. v135
  passed MSC1 enumeration, controller firmware startup, `BTREADY`, the A2DP
  Sink setup, and discoverable enable. v157 passed signaling and AVRCP. v161
  retained the Player retirement and scheduler fixes but its narrow SBC
  contract was replaced in v165. v162 moved explicit Sink AVDTP initiation
  onto the Sink event path; v165 completes that path with the phone-tested
  codec mask and removes the erroneous local fallback teardown.
- Dependencies: Bluetooth hardware/controller, codec/audio path, protocol.
- Existing SDK starting point: `app/app_bt`, the SKW6621 backend, A2DP
  sink/source, persisted pairing keys, and IMAF playback exist in a separate
  application.
- Required hardware path: SKW6621 on MSC1 PA23-PA28, powered by the PD02
  active-low VDD_3V3 switch and enabled by PD01 WIFI_CS; PD00 and PD03 are
  module-to-SoC wake inputs. MSC0/removable-card is disabled; SKW6621 uses
  MSC1.
- Root cause and evidence: earlier runs timed out before the BT host because
  they did not control PD02, the V1.1 module rail switch. v135 drives PD02,
  PD01, and the wake pins in the schematic-defined sequence. Cold boot then
  enumerated `vendor=0x1ffe device=0x6621`, downloaded the SV6160 controller
  image, received `WIFIREADY` and `BTREADY`, and reported
  `IMSPEED A2DP Sink ready`, `enabled=1`, and `discoverable=1`.
- Media presentation accepted for v144: the card is backgroundless and
  positioned at y=188; resting white text is `未知音频`; the progress rail is
  1 px white and the white A8 controls are 38x38. Disconnected state hides
  status/time/artist lines. Only actual AVRCP metadata reveals metadata lines.
- AVRCP now performs an initial stable `PLAY_STATUS` query, subscribes to
  `TRACK_CHANGED` and `PLAYBACK_STATUS_CHANGED`, keeps a low-frequency status
  fallback, and delays the post-control status read until the phone target has
  settled. The UI locally advances a known playback position between
  snapshots. Transport buttons call previous, play/pause toggle, and next on
  the product service when the controller channel is connected. v208 verified
  that AVRCP pause is authoritative over residual A2DP buffering and that
  both local NEXT and source-side track changes trigger a new NowPlaying
  title and duration query.
- `ldash-music-player-transparent-v1.zip` is source reference only and was not
  package-merged: its C uses disabled `lv_bar`/`lv_line`/Montserrat 10,
  placeholder progress, and buttons without product callbacks. v144 adopts the
  visual principle with native objects, real metadata, and real callbacks.
- `bt_media` exposes the live A2DP/AVRCP chain in one line so the remaining
  phone test can be accepted from `connected`, `streaming`, `pkt`, `pcm`,
  `fps`, drop/xrun counters, playback status, position, duration, and metadata.
- v156 makes automatic discoverable recovery event-driven. `LINK_UP` and
  `LINK_DOWN` directly update the service's last-link latch; the worker no
  longer relies on a driver snapshot that can still show `connected` when the
  disconnect completion arrives. The successful restore is logged as
  `bt service: discoverable=1 link=disconnected`.
- v157 adds the missing Sink role action after secure authentication:
  `IM_BT_EVENT_LINK_SECURE` dispatches
  `swtbt_stack_a2dp_sink_connect_on_host()`, which calls
  `avdtp_connect(address, AVDTP_SINK, &cid)`. This supports phones that
  complete ACL/SSP but never open AVDTP PSM `0x0019` themselves. The real phone
  test produced `signaling connected cid=0x0001` and `AVRCP connected`, then
  remained `connected=1, avrcp=1, input=1`.
- v145 adds `bt_control <prev|toggle|next>` as a headless adapter over the same
  product callback path as the three on-screen controls. Acceptance requires a
  matching remote operation response and observable phone-side playback/stream
  evidence; enqueue success alone is not enough.
- Recovery evidence: `bt_recover` removed local bond `54:32:C7:53:63:C7`; logs
  included `local bond removed` and `stale bond removed; pairing reopened`,
  and the sink reopened for pairing.
- Remaining work: pair a phone as `IMSPEED`, verify A2DP playback through the
  product audio service, require `pcm_fps` near 48 kHz during a continuous
  stream, test AVRCP transport/volume and disconnect/reconnect, and accept
  audible quality and pause/resume. Pairing controls and final playback remain
  `VERIFY / 待验证`.
- Historical v140/v161 advertised only the board-native 48 kHz mono format.
  v165 restores 16/44.1/48 kHz and stereo modes after field testing showed the
  phone selects 44.1 kHz stereo. Decoding, downmix, resampling, and IMAF/PWMA
  delivery remain in the product audio port. A2DP suspend still retires the
  Player input so START rebuilds a fresh stream.
- v165 identifies the Sink as a loudspeaker with `0x240414`, publishes the
  `IMSPEED` Audio Sink SDP record, and reaches `state=streaming`. More than
  2,000 packets were received with no drops, XRUNs, or decoder errors.
- v166 increases the handoff capacity to 1 s and removes transient-gap
  retirement. This targets the one fixed 18,432-frame drop observed when a
  new burst overlapped Player retirement after reconnect or resume. It
  cold-boots cleanly.
- v167 keeps that audio policy, removes dormant retirement bookkeeping, and is
  the frozen Android + iPhone release. Its board evidence covers fresh pairing,
  AVDTP codec configuration, AVRCP, pause/resume, disconnection, and
  reconnection.
- Phone media-output visibility must be checked after removing a stale phone
  pairing once. Continuous audible playback, pause/resume, and repeated-turn
  stress remain acceptance checks.

### F-054 Bluetooth media metadata and album artwork

- Requirement: Present the current song title, artist, album text, and album
  image in the existing media card without changing the audio path or allowing
  artwork work to stall A2DP playback.
- Current title path: AVRCP Title is already received and displayed. Preserve
  the last non-empty identity across transient partial metadata replies and
  render unmatched Unicode through a glyph fallback instead of producing
  missing digits or boxes.
- Current album path: AVRCP Album is received into the player snapshot but is
  not rendered. A future album field must not move the fixed title, spectrum,
  progress, or transport controls.
- Text path: there is no local LRC lyric feature. The title shown by the card
  is the AVRCP Now Playing Title exactly as supplied by the phone. Some music
  applications rewrite that field with changing lyric-like text, and v213
  freezes the observed result rather than replacing the source value.
- Album artwork is `PARTIAL`: the 92x92 cover slot and LVGL image state exist,
  but no phone image is received. AVRCP metadata carries an image handle; the
  image itself requires the Cover Art client plus a BIP/GOEP-over-L2CAP ERTM
  transfer. The currently supplied fixed BTstack library does not contain that
  client/transport, so a rebuilt vendor library is mandatory.
- Preferred artwork route: request `x-bt/img-thm`, cap the download at 256 KiB,
  accept only a validated baseline JPEG in the first release, decode in a
  worker with the existing JPEGD, scale to one reusable 92x92 or 96x96 image,
  and publish it to LVGL through the existing `cover_art` contract. PNG,
  progressive JPEG, malformed images, and oversized images fall back to the
  bundled placeholder.
- Fallback route for deterministic demonstration: match the exact artist,
  album, and title to a card-backed, pre-scaled JPEG/ARGB8888 cover. This route
  proves layout and lifecycle but does not claim on-phone artwork transport.
  Do not fetch artwork or auxiliary text from the network in the render path.
- Acceptance: title and artist match the phone's AVRCP values; the cover
  appears asynchronously for supported phones; missing metadata or image never
  blocks playback; artwork changes only on a new handle/track; stale artwork
  is cleared on disconnect; A2DP remains free of drops/XRUNs; the instrument
  remains at or above 35 FPS with zero I2D errors and DPU underruns; iPhone and
  at least one Android phone pass track-change, pause, resume, app-switch,
  no-artwork, and reconnect tests.
- Memory boundary: one current image plus one pending image, a bounded encoded
  input, and a reusable decode surface. Do not retain each phone's original
  artwork or load a full-size cover into the LVGL scene.
- Title-only implementation status: v208 established the 20 px Latin/digit
  face with the existing 14 px CJK fallback, sticky validated AVRCP titles
  across partial metadata replies, and bounded end ellipsis. v211 physically
  verifies that repeated source notifications for one song keep the same track
  generation and advancing progress, while NEXT advances generation once,
  resets position, and adopts the new duration. Metadata text remains
  independent of playback timing.
- Remaining status: v208 physically verifies phone Title and total-duration
  parsing across NEXT and source-side track changes, plus play/pause state
  restore. Album text and fallback artwork remain `PLANNED`; phone-provided
  artwork remains `BLOCKED`
  on a rebuilt BTstack containing Cover Art, BIP/GOEP/OBEX, and L2CAP ERTM
  support.

### F-044 USB music candidate

- Candidate requirement: Play music from USB storage as another media source.
- Acceptance: enumerate the device, handle supported audio files, play/pause,
  track selection, source switching, and disconnect recovery.
- Current status: `PENDING USER CONFIRMATION`
- Dependencies: USB host stack and media controller.

### F-045 Finalized icons and text placement

- Requirement: Use the user's supplied reference and icons, and correct all
  label/section geometry.
- Acceptance: content stays within its intended section at final resolution;
  icons match the selected standard set and flash only when requested.
- Current status: `VERIFY`
- Note: latest visual reference expects precise positions; indicator and
  deferred map work are separate from this alignment pass.
- v219 frozen geometry: odometer, range and peak power use `hack_34`,
  matching the 34 px battery value. Odometer, peak power, front/rear pressure
  and front/rear temperature are shifted down from the old baseline. The
  exact y coordinates are odometer `427`, range `429`, peak `492`,
  front/rear pressure `478/510`, and front/rear temperature `480/512`.

### F-053 CarPlay, Android Auto, and map projection feasibility

- Requirement: Determine whether the current G32S105 EVB can add genuine
  CarPlay, Android Auto, or a product-owned phone-to-map projection mode
  without compromising the 45 FPS instrument target, touch behavior, or
  product legality.
- Feasibility result: the current EVB cannot provide a certified CarPlay or
  Android Auto head unit by itself. It has no published vehicle-side
  projection stack, no H.264/HEVC hardware decoder, and its single USB 2.0
  Type-C receptacle is wired as a device/UFP rather than a powered host.
  TinyH264 is a software decoder and measured only 7.7 FPS for 1280x720,
  below the required video cadence.
- Legal product boundary: Apple CarPlay is an MFi-licensed vehicle
  technology. Android Auto's public SDK covers phone apps and the Desktop
  Head Unit test environment; it does not grant an MCU a production
  head-unit receiver implementation. A certified MFi chip, a "CarPlay ready"
  label, AOA, UVC, or a reverse-engineered dongle is not by itself a license.
- Supported implementation directions:

  | Direction | Product meaning | Initial status |
  |---|---|---|
  | Certified projection module or application SoM | The supplier or subsystem performs phone authentication, projection protocol, H.264/HEVC decode, audio, and touch injection. G32S105 receives decoded video and sends normalized touch. | Preferred path for genuine CarPlay/AA |
  | Product-owned phone companion and map projection | A known app on the phone sends bounded map tiles, route/viewport updates, or MJPEG/JPEG frames over USB/Wi-Fi. It is labelled as IMSPEED map projection, not CarPlay/AA. | Preferred lower-cost demonstration path |
  | Complete projection module drives the panel | The module owns the projected viewport and G32S105 keeps vehicle state or forwards touch. | Fallback demonstration only; loses unified instrument composition |
  | Native stack on G32S105 | Implement phone projection directly on the MCU. | Rejected |

- External-video acceptance for the preferred certified-module route:
  decoded YUV422/NV12 at up to 1280x720p30 through MIPI CSI-2, DVP/BT.656, or
  UVC MJPEG; video feeds VIC/JPEGD or the direct decoder output, Scaler and
  IPU/DPU own resizing and composition, and touch coordinates return through a
  documented API. The video source and touch injector must have explicit
  static buffer ownership, sequence/timestamp handling, reconnect behavior,
  and a defined fallback to the instrument.
- Projection acceptance: a 720p30 source remains at or above the instrument's
  35 FPS floor with zero DPU underrun and no black frames or tearing; touch,
  audio, and reconnect tests pass; the supplier confirms that its Apple MFi
  and Google Android Auto authorization covers this product, image,
  manufacturing arrangement, and sales region.
- Current status: `PENDING USER CONFIRMATION` for the product route.
- Explicit exclusions: no reverse-engineered CarPlay/Android Auto protocol,
  no claim that UVC, AOA, Miracast, or Wi-Fi Display equals CarPlay/Android
  Auto, and no native 720p H.264 software-decode path in the dashboard.
- The previously deferred local map remains separate from both projection
  routes and does not become active solely because this feasibility review
  was requested.

## P2: deferred map and graphics evolution

This section is retained for architecture history. It is not active scope and
does not appear in the current delivery sequence.

### F-050 Deferred real offline map data

- Former requirement: Move beyond the decorative map card to offline map data while
  retaining the dark automotive-map visual language.
- Former acceptance: road/lane layers come from authored offline data, have stable
  map-space coordinates, support camera translation and heading, and obey the
  device's memory, cache, and bandwidth budgets.
- Current status: `DEFERRED` by the 2026-12-14 product decision.
- First implementation candidate: a small authored corridor around a
  simulated route that can pan under a fixed vehicle marker.
- Engine gate: compare pre-baked raster views, a custom applied-geometry
  renderer, LVGL runtime image transforms, and Scaler/I2D/IPU only in their
  documented format and geometry roles. Every candidate must be measured;
  hardware reachability is not proof of acceleration.

### F-051 Deferred simulated route-follow behavior

- Former requirement: Without GNSS navigation, simulate a vehicle following an
  authored road network. The map viewport follows vehicle position and
  heading; it is not an arbitrary rotating decorative wallpaper.
- Former acceptance: map motion is integrated from the same V0 distance/pose data as
  speed and odometer; simulated turns are tied to V0 heading; the fixed
  vehicle marker remains road-aligned; no route line, navigation status,
  remaining-distance readout, or in-map speed bubble appears.
- Current status: `DEFERRED`.
- First acceptance scenario: central circular viewport, one authored road
  corridor, a straight section, one left bend/turn, and one right bend/turn.
- Proposal: use the existing V0 turn schedule to steer the simulated vehicle
  along authored map geometry. The indicator remains V0 state; the map camera
  follows the resulting pose.

### F-052 Cold and warm boot validation

- Requirement: Both repeated cold boots and late app relaunches recover bound
  framebuffer leases and display I2D/DPU state.
- Acceptance: repeated resets, app restarts, and stale leases do not leave a
  black or partially rendered screen; diagnostics converge and underrun stays
  zero.
- Current status: `VERIFY`

## Verification matrix

| Area | Required evidence | Status |
|---|---|---|
| Turn ownership | One V0 state drives lamp behaviour; no independent UI vehicle-state timeline | Implemented; physical trace pending |
| Map runtime | No map object, map renderer, or pose updater in the current firmware/build | `DEFERRED`; legacy source/assets are archived outside the product tree |
| Map ownership | Future versioned position/heading/sequence drives camera and marker | `DEFERRED` |
| Central map placement | Future map would replace the obsolete upper-right card | `DEFERRED` |
| Vehicle-map progress | Speed/distance moves the map under a fixed vehicle marker | `DEFERRED` |
| Data continuity | Power→speed→distance and battery→voltage→range stay explainable | `VERIFY` |
| WAIT / STALE / reconnect | Explicit placeholders, transient stop, pending edge-work cancel, latest-snapshot recovery | Implemented; physical trace pending |
| Left turn | Correct-side green blink; both red edges suppressed in the same UI update; fixed red sector unchanged | `VERIFY / 待验证`; capture pending |
| Right turn | Correct-side green blink; both red edges suppressed in the same UI update; fixed red sector unchanged | `VERIFY / 待验证`; capture pending |
| Deferred map boundaries | No navigation overlays if map work resumes | `DEFERRED` |
| Normal driving | Speed, power, distance, battery/voltage/range stay connected | Logs checked; visual acceptance pending |
| Legibility | All values and labels stay inside their sections | v219 frozen; board visual review accepted |
| High-speed warning | Red edge pulse and correct recovery | `VERIFY` |
| Turn versus warning | Any active turn suppresses both red edge pulses; active side blinks green, opposite side stays dark, fixed central 60-80 km/h red sector remains unchanged, and >60 edge warnings resume after the turn | `VERIFY / 待验证` |
| Simultaneous turn input | Reject left and right asserted together; leave both turn edges dark | `VERIFY / 待验证`; physical fault-injection check pending |
| ABS/TC deceleration | Keep ABS and TC hidden when inactive; detect a 2 km/h unquantized V0 speed decrease over about 500 ms and visibly alternate the original bright-amber indicators, then restore to hidden | `VERIFY / 待验证`; v188 normal-state capture confirms both glyphs absent and a manual deceleration capture confirms the bright ABS state survives telemetry refresh; Christmas-mode and continuous-driving acceptance remain pending |
| Instrument background | Use the supplied 1024x600 red-motif artwork as the single embedded and `/data` background source while keeping all dynamic controls aligned | `DONE`; payloads are byte-exact, the image cold-booted, framebuffer samples match the source, and the user visually accepted alignment |
| Runtime monitor removal | No on-screen CPU/FPS monitor or periodic performance sampler in the production runtime | `DONE` in source; pre-removal implementation archived and on-demand shell diagnostics retained |
| Build retention | Remove superseded SDK build products and retain one frozen release package | `DONE`; frozen release remains in `build/releases/v219-tyre-temp-final-20261216`; the clean V0/V1 validation directories are temporary and can be removed after review |
| SDK override boundary | Keep SDK/component source/header replacements in `smart-two-wheeler-cockpit/sdk_overrides/code`; keep project configuration in `config/`, `Kconfig`, and `imde-extension.json` | `DONE`; all active V1 override sources compile with override includes first |
| Component override consolidation | Keep BT and IMAF product changes under `smart-two-wheeler-cockpit/sdk_overrides/code/components/` with exact SDK relative paths; leave the SDK `components/` checkout clean | `DONE`; all overridden component sources compile from `sdk_overrides` and the SDK `components/` checkout stays clean |
| AI and SDK integration guides | Maintain Chinese and English AI development and IMDE SDK integration guides with working relative links and upstream-repository preparation notes | `DONE`; `AI_DEVELOPMENT_GUIDE{,.en}.md`, `IMDE_INTEGRATION_GUIDE{,.en}.md`, `README{,.en}.md`, and `AGENTS.md` cross-link cleanly |
| Scrolling motion | No persistent tearing or black flash | `VERIFY` |
| Active frame health | 45 FPS target, 35 FPS floor, zero I2D errors/underrun | v144 audit: 48-49 FPS, 31-51% during boot/radio startup and 31-43% steady, zero I2D errors, zero underruns, fresh V0, `EODw=0` |
| Producer-clean path | Dirty-clean fast path with full-clean fallbacks | v104: `clean_skip=1000` per mille in observed active windows; commit-clean latency attribution pending |
| Splash | Completes and transitions with bounded stack | v104: 136/168, 2.981 s, 11,816 bytes free |
| `/data` absent/corrupt | Firmware theme fallback, instrument remains usable | `VERIFY` |
| Opening audio | One `/data`-backed PCM stream starts with first splash presentation and closes at EOS | `DONE`; v126 cold boot |
| Turn audio | One stream per turn, nine 350 ms ticks, explicit drain/release, no PWMA XRUN | `DONE`; repeated v126 turns |
| Audio/display coexistence | Audio effects do not reduce active display below target | `VERIFY`; v161 cold boot and 210-second display/turn-effect run held 47-50 FPS with zero PWMA faults, I2D errors, or underruns. v211 Bluetooth playback ran near 44 kHz PCM with zero A2DP drops/XRUNs, I2D errors, and DPU underruns; long-duration phone-audio coexistence remains |
| IMU device health | Software I2C on PA00/PA01; addr/ID `0x68`; calibrated and fresh | `DONE`; v144 `h=1`, `cal=200/200`, `axis=z`, `err=0`, continuing `n` |
| IMU physical turns | Physical left/right maps to the correct side and releases | `VERIFY / 待验证`; stationary logs only |
| Bluetooth media UI | Fixed backgroundless media grid with cover, title, artist, spectrum, timeline, and mapped controls | v219 frozen; current board visual baseline |
| Media transport glyph set | Solid white `|◀`, `Ⅱ`/`▶`, `▶|`, centered in 42 px touch boxes | `DONE`; v219 board capture |
| Peak-power value placement | Move the value from `y=486` to `y=492` | `DONE`; v219 board capture |
| Tyre temperature presentation | Simulate realistic 26/27 C cold values with 65/70 C bounded hot values | `DONE`; v219 board captures show 65/55 C and 52/70 C, no 99 C |
| AVRCP transport | Stable status query, playback/track notifications, delayed post-control refresh, Track UID plus local-command generation, local interpolation, and mapped controls | `DONE` in v211: four same-track notifications kept `track=1` and monotonic position; NEXT changed once to `track=2`, reset position, and adopted the new duration |
| Christmas random-display mode | Center-top latched touch control; V0 rapidly but continuously varies the complete instrument presentation and restores the untouched physical model when disabled; Bluetooth media remains independent | `VERIFY / 待验证`; v182 fixes the one-sided random walk that parked speed and power at zero. Framebuffer captures prove the center pointer and left live-power label/arc move; final long-duration touch color, model restoration, and Bluetooth coexistence remain |
| Bluetooth bond recovery | Stale local bond removal reopens pairing | `DONE`; `54:32:C7:53:63:C7` removal produced both recovery log lines |
| Bluetooth pairing/playback | Pair, A2DP signaling, AVRCP, actual stream, `pcm_fps`, pause/resume, audio quality, and discoverable recovery after disconnect | `DONE`; v167 passed iPhone and vivo Android pairing, AVDTP, AVRCP, 44.1 kHz stereo playback, pause/resume, and practical stability checks, including 8,000 Android packets with zero drops/XRUNs/errors |
| Repeated cold boots | Lease and display state recover on every attempt | `VERIFY` |

## Explicit expectations

- The map is deferred. The current firmware creates no map object and does not
  update map orientation.
- Legacy map source, generated images and tools are archived outside the
  product tree. They are not part of the product source baseline.
- Turn indicators belong to the dashboard and remain active. V0 owns their
  state; the deferred map is not a turn-state dependency.
- If map work resumes, navigation overlays remain excluded and map motion must
  be driven by V0 pose state rather than a separate UI turn timeline.
- Product code does not belong in SDK middleware except for narrowly scoped
  adapters owned by this product.
- Build outputs remain in `build/smart-two-wheeler-cockpit/` and are not copied
  under Hermes.
- V0 must remain a telemetry producer, not a console appliance. UART, console,
  shell, and periodic diagnostic formatting stay out of its 64 KiB SRAM image.
  The V1 boot marker, fresh data state, and archived capture evidence provide
  liveness evidence.
- Large resource data should not be silently duplicated in both firmware and
  `/data` when one authoritative copy can be used.

## Superseded decisions

- W956D8N 8 MiB is superseded by the W958D6N 32 MiB board.
- 900 MHz is a historical baseline; 1100 MHz and 1080 MHz were timing
  experiments and are superseded by the current 792 MHz eFuse SPL. The 1080
  MHz custom build failed cold boot with `unsupported read timing` while
  reading eFuse segment `0x284`, so it is not a supported configuration.
- XRGB8888 is excluded from the product display path.
- RGB565 remains a performance experiment and is excluded from the final
  translucent visual path.
- Routes, destinations, navigation arrows, NAV/GPS status, ETA, coordinates,
  zoom labels, in-map speed, and in-map turn lamps are excluded.
- Road geometry may not trigger a turn.
- Rotating the entire map with a CPU transform every frame is excluded.
- The former upper-right map-card placement is superseded by the latest
  central-map reference.
- The visual map is paused as a current product feature; archived map files
  are inactive reference material, not a supported runtime path.

Historical hardware:

- W956D8N 8 MiB board: `SUPERSEDED`.
- W956D8N 900 MHz SPL configuration: `SUPERSEDED`.

## Pending user decisions

- Whether front and rear tyre pressure should both display about 2.5 bar.
- Whether USB music is in product scope.
- The exact camera model/interface behind the user's "035" description.
- Whether themes are selected at boot or switched at runtime.
- Map labels, placement, viewport diameter, and corridor content are deferred
  until the user explicitly reopens map scope.
- Whether to pursue genuine CarPlay/Android Auto through a licensed projection
  subsystem, a product-owned phone companion map projection, or pause both.

## Change protocol

When requirements change:

1. Add or revise the requirement here with an observable acceptance test.
2. Record exclusions the user explicitly makes.
3. Update priority and dependencies when hardware or sequencing changes.
4. Move status only after evidence exists.
5. Update `CURRENT_STATUS.md` in the same change.

