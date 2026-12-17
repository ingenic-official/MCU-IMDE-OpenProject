# LDASH dashboard — LVGL 9 / ARGB8888

This component targets LVGL 9 and the G32S105 1024 × 600, 32-bit ARGB8888
display path. The full-screen background is immutable image data; values,
clock, speed pointer, power arc, edge lights, media controls, and transient
warnings are separate LVGL objects.

## Image layout

The background C array uses `LV_COLOR_FORMAT_ARGB8888`. Its non-premultiplied
pixels are stored as `B, G, R, A` with opaque alpha. The 1024-pixel row stride
is 4096 bytes and the payload is 2,457,600 bytes.

The active pointer is the supplied 50 × 196 ARGB8888 crop. Its four-byte pixels
use the same `B, G, R, A` order. LVGL places it at `(487, 110)` with pivot
`(25, 176)`, which maps to the dial centre `(512, 286)`.

## Files

- `assets/dashboard-static-runtime-1024x600.png`: runtime background with
  dynamically controlled tell-tale pixels cleared.
- `src/dashboard_bg_1024x600_argb8888.c`: generated runtime LVGL array.
- `src/ldash_glow_left_a8.c`, `ldash_glow_right_a8.c`: transparent edge masks.
- `assets/source/needle-user-cropped-50x196.png` and
  `src/needle_user_cropped.c`: active speed-pointer source and generated array.
- `src/hack_17.c`, `hack_34.c`, `hack_72.c`: active
  or linked generated Hack bitmap fonts. `hack_23.c` was removed after the
  value typography unification.
- `src/media_ui_12.c`, `media_ui_14.c`, `media_ui_20.c`,
  `media_font_14.c`, `media_font_20.c`: fixed-slot media text fonts.
- `src/ldash_status_icons_a8.c` and `include/ldash_status_icons.h`: the
  retained 48 × 48 status icon bank; it is compiled for reference, while the
  v219 runtime background supplies the fixed idle tell-tales.
- `src/ldash_warning_masks_a8.c`: three 36 × 36 dynamic warning masks.
- `src/ldash_christmas_masks_a8.c`: seven 32 × 32 Christmas-mode tell-tales.
- `src/media_icons_a8.c`, `media_cover_placeholder.c`, and
  `temp_digits_a8.c`: compact media and temperature assets.
- `assets/vehicle-icons/`: selected PNG sources, attribution and licenses.
- `tools/render_argb8888.py`: regenerate the full-screen ARGB array.
- `tools/render_pointer_c.py`: regenerate the active cropped pointer array.
- `tools/generate_status_icons.py`: regenerate the A8 status assets.
- `tools/generate_warning_masks.py`: regenerate dynamic warning masks.
- `tools/export_sd_assets.py`: export the optional SD theme background and
  pointer.
- `tools/regenerate-fonts.sh`: regenerate the fixed-width fonts.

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
- ISO-style status glyphs are available as A8 assets. The current runtime
  background supplies the fixed idle tell-tales; dynamic overlays are limited
  to the pointer, glows, high beam, ABS/TC, and the seven Christmas-mode lamps.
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
  phone. The current UI does not read LRC files from SD and does not display
  lyrics.
- When SD resources are enabled, `dashboard_theme_sd.c` asynchronously
  preloads `S:/RAS/theme-default/background.bin` and `needle.bin`. The
  embedded assets remain the fallback and are usable without the card.

The package is designed for the V0 telemetry → IPC → V1 display split. V0 owns
the demonstration data model; V1 applies received values during UI timer
context.
