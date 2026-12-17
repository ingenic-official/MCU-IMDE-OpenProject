# G32S105 Dashboard

Project overview, release metadata, and implementation boundaries are described
in the [project README](../../README.md) and
[integration guide](../../IMDE_INTEGRATION_GUIDE.md). The notes below describe
the Dashboard component boundaries.

All product UI code lives in this directory. `../platform` contains display,
touch, and panel adapters; SDK middleware remains under the SDK tree.

The application entry point initializes LVGL, the 1024x600 panel and GT9xx
touch, then starts the single-page instrument in
`ldash/src/ldash_dashboard.c`.

`dashboard_link.c` splits the runtime by core. V0 generates the simulated
speed, power and clock samples and publishes them through the SDK IPC message
ring. V1 consumes the latest sample in interrupt context, then applies it to
LVGL from its UI timer. V1 has no fallback data source: before the first V0
frame it enters `WAIT`, and after 400 ms without a new frame it enters
`STALE`.

The V1 display path uses two DPU-owned ARGB8888 frames and I2D for damage-area
copy/synchronization. I2D runs with an AXI read outstanding limit of 1. The
optional IPU LVGL draw unit remains disabled because the current backend only
handles a narrow set of large ARGB8888 copies and its rectangular-fill path is
not safe to enable.

The current IMSPEED instrument uses pre-baked visual materials for the static
scene. Dynamic values, the speed pointer, arcs, media controls, and transient
warnings are native LVGL objects. The panel output and LVGL composition remain
ARGB8888.

The application does not allocate a third framebuffer. The two 1024x600 DPU
frames occupy 4.69 MiB. The W958D6N board provides 32 MiB PSRAM, but display,
LVGL and application allocations share one heap. The embedded runtime
background, speed pointer, A8 masks, generated fonts, and media glyphs remain
immutable flash data. When SD storage is enabled, a compatible
`S:/RAS/theme-default` background and pointer are preloaded asynchronously;
the embedded assets remain the fallback.

## Sources and attribution

The visual treatment derives from the NinebotDash cockpit reference,
copyright (c) 2026 Fancy (zyfzsi), source
`https://github.com/zyfzsi/NinebotDash`, GPL-3.0-only. This is an unofficial
LVGL derivative. The upstream project name, NoneBot branding, logos, and
trademarks are not part of the current product UI.

The legacy cockpit source assets and the abandoned map source/generated assets
are archived outside the product tree. The current runtime links neither the
legacy cockpit scene nor any map content.

Vehicle-symbol sources and licenses are recorded in
`ldash/assets/vehicle-icons/ATTRIBUTION.md`. The bundled Hack font license is
`ldash/fonts/Hack-LICENSE.md`.

## Audio service

`dashboard_audio_service.c` owns the product effects path. It preloads
`/RAS/media/audio/turn_signal_soft_tick.pcm` and
`/RAS/media/audio/ingenic_red_splash_audio.pcm` into cache-aligned PSRAM, then
uses one process-wide IMAF Player. The opening sound is requested after the
splash first-frame EOS. A turn reuses one stream for its 350 ms tick cadence
and closes it after the final drain.

The current path uses 48 kHz mono S16LE output, 20 ms output/mix periods, a
200 ms hardware ring, and a 250 ms live-stream ring. Bluetooth A2DP enters
through its own sink and shared audio service. The media display consumes
AVRCP playback state and title metadata; it does not parse or display lyrics.

## Diagnostics

The production runtime contains no permanent monitor, monitor timer, periodic
performance sampler, or `dashboard perf:` record. The last monitor-enabled
source and firmware remain archived in the v219 release snapshot.
Performance work that needs those values must use a temporary diagnostic
build or the retained historical captures.

The serial shell exposes:

```text
display_diag
display_recover
display_pixels 0
display_pixels 1
display_needle 0
display_needle 1
display_capture <y0> <rows 1..10>
display_capture_rect <x> <y> <w<=256> <h<=128>
display_capture_media
display_shot 0
display_shot 1
audio_diag
sd_card
```

`display_diag` reports DPU EOD/commit generations and IRQ state.
`display_pixels` prints sampled ARGB values from both framebuffers.
`display_needle` locates saturated red pointer pixels. `display_capture`,
`display_capture_rect`, and `display_capture_media` stream lossless RGB888
regions from the active DPU frame. `display_shot` prints a 64x24 luminance map
for layout checks without a camera.

## Verified image

See [RELEASE_MANIFEST.json](../../RELEASE_MANIFEST.json) and
[CHANGELOG.md](../../CHANGELOG.md) for the current release metadata. The
regenerated Hack fonts use uncompressed bitmaps because this build has
`LV_USE_FONT_COMPRESSED` disabled.
