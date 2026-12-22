# LDASH dashboard — LVGL 9 / ARGB8888

This component targets LVGL 9 and the G32S105 1024 × 600, 32-bit ARGB8888
display path. The full-screen background is immutable image data; values,
clock, speed pointer, power arc, edge lights, media controls, and transient
warnings are separate LVGL objects.

## Storage and loading

All runtime images and fonts are packaged under `/fs/RAS` and loaded during
UI startup. Source files remain in `data/`, and the binary output is produced
by the normal IMDE build into `artifacts/fs.yaffs2`. No generated image or
font C arrays are compiled into the firmware.

The background and pointer are LVGL 9 binary images under
`RAS/theme-default/`. The other 27 masks, media glyphs and temperature digits
are under `RAS/media/images/`. Eight binary fonts are under
`RAS/media/fonts/`.

Mask images use `LV_COLOR_FORMAT_A8` (`0x0E`), while the cover placeholder
and theme images use `LV_COLOR_FORMAT_ARGB8888` (`0x10`). The startup loader
rejects any other color format, preventing an A8 payload from being mistaken
for indexed RGB data.

LVGL starts with its POSIX filesystem driver mapped through the SDK DFS to
`/fs/RAS`. `ldash_assets.c` validates each file, reads the complete image once
into PSRAM heap and creates memory-backed `lv_image_dsc_t` descriptors. Fonts
are loaded once with `lv_binfont_create()` and retained for the UI lifetime.
This keeps NAND access out of live rendering while avoiding compiled-in
resource blobs.

## Image layout

The background uses `LV_COLOR_FORMAT_ARGB8888`. Its non-premultiplied
pixels are stored as `B, G, R, A` with opaque alpha. The 1024-pixel row stride
is 4096 bytes and the payload is 2,457,600 bytes.

The active pointer is the supplied 50 × 196 ARGB8888 crop. Its four-byte pixels
use the same `B, G, R, A` order. LVGL places it at `(487, 110)` with pivot
`(25, 176)`, which maps to the dial centre `(512, 286)`.

## Runtime files

- `data/RAS/theme-default/background.bin` and `needle.bin`: full-screen
  background and active pointer.
- `data/RAS/media/images/glow_*.bin`, `warning_*.bin`, `christmas_*.bin`,
  `media_*_28.bin`, `media_cover_placeholder.bin`, and `temp_digit_0..9.bin`:
  runtime masks, icons, cover placeholder and digits.
- `data/RAS/media/fonts/*.bin`: LVGL binary fonts generated with
  `lv_font_conv --format bin`.
- `assets/vehicle-icons/`: selected PNG sources, attribution and licenses.
- `src/ui/ldash_assets.c` and `ldash_assets.h`: startup validation,
  one-time RAM preload and font lifetime management.
- `src/ui/media_spectrum.c`: only the small 24-byte spectrum layout table
  remains in code.

## Integration

The board application creates the component on the existing active screen. V1
then applies fresh V0 telemetry from LVGL timer context:

```c
lv_obj_t *dashboard = ldash_dashboard_create(lv_screen_active());
ldash_start_turn_indicator();
ldash_set_telemetry(dashboard, &telemetry);
```

`ldash_load_screen()` remains available for standalone use.

## Dynamic layers

- The static background has no baked speed, power or clock value.
- The main pointer rotates from 225° at 0 km/h through 495° at 80 km/h.
- The text label consumes 0.1 km/h telemetry; the pointer consumes the
  unquantized V0 millimetres-per-second rate.
- Power uses a 166 px circular arc with a 270° sweep and a 16 px indicator.
- Edge masks use `image_opa` and `image_recolor` for the green turn signals.
- Left and right turn edge glow is driven by telemetry state. The old
  boot-time two-sided cosmetic animation has been removed.
- Left and right turn input blinks the matching edge lamp at approximately
  350 ms intervals for the duration of the V0 three-second turn simulation.
- ABS/TC alternation consumes the unquantized `speed_mmps` carried by each
  fresh V0 snapshot. Its 25-sample history covers about 500 ms at 50 Hz and
  lives in the LVGL component at or above 15 km/h; a 2 km/h decrease starts
  four alternating 250 ms states and a running sequence is not restarted.
  V0 remains the sole simulation source. v123 automatically produced those
  states in the on-board trace, and v122 framebuffer captures show both
  regenerated masks; final continuous user acceptance remains
  `VERIFY / 待验证`.
- The current runtime background supplies the fixed idle tell-tales; dynamic
  overlays are limited to the pointer, glows, high beam, ABS/TC, and the seven
  Christmas-mode lamps.
- The map remains deferred. Its source and generated assets are archived
  outside the product tree; this component neither links nor updates map
  content. Legacy cockpit source assets are archived in the same way.
- Outside a turn, both edge masks are eligible to pulse red above 60 km/h.
- During any turn, both left and right red edge pulses are suppressed. The
  active side blinks green, the opposite side remains dark, and the red
  warnings resume after the turn only if speed is still above 60 km/h. Turn
  entry applies both edge states in one LVGL call so stale red cannot survive
  the transition on either side.
- Left and right turn inputs asserted together are invalid input and resolve
  both turn edges to dark.
- The fixed red sector inside the central 60-80 km/h speedometer belongs to the
  static background and is unchanged by the dynamic turn/edge state.
- The Bluetooth media card consumes AVRCP playback and title metadata from the
  phone. The current UI does not read LRC files and does not display lyrics.
- `/data` stores mutable configuration and runtime directories. Read-only UI
  assets are packed into `/fs` as `artifacts/fs.yaffs2`.
- Christmas mode is controlled headlessly with `xmas <on|off|toggle|status>`;
  there is no center-top touch button in the current hardware build.

The package is designed for the V0 telemetry → IPC → V1 display split. V0 owns
the demonstration data model; V1 applies received values during UI timer
context.
