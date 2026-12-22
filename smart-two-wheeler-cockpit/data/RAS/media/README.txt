Runtime media tree loaded from the read-only /fs volume.

  boot/   Hardware-decoded MJPEG opening sequence and index.
  audio/  Opening sound and turn-signal loop source samples.
  fonts/  LVGL 9 binary fonts; loaded by lv_binfont_create().
  images/ LVGL 9 binary images; referenced directly by LVGL file paths.

There is no compiled-in image or font fallback. The UI verifies every required
image and font at startup and reports the exact missing path on the serial
console. Only the tiny spectrum bar-height table remains in code.
