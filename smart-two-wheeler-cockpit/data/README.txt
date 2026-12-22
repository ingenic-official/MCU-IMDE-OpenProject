G32S105 IMSPEED FILESYSTEM RESOURCE TREE

This directory is the source for the factory read-only YAFFS2 /fs image and
the writable /data image. The v219 no-AI variant does not use a microSD card.
MSC0 is not registered; MSC1 remains dedicated to the SKW6621 Bluetooth SDIO
transport.

The build stages UI and audio resources under /fs:

  /RAS/theme-default/background.bin
  /RAS/theme-default/needle.bin
  /RAS/media/audio/
  /RAS/media/boot/
  /RAS/media/fonts/
  /RAS/media/images/
  /RAS/themes/
  /RAS/config/

The build stages mutable configuration and runtime directories under /data:

  /config/bt_config.json
  /RAS/logs/
  /RAS/screenshots/

The firmware resolves read-only resources through /fs/RAS. The palm-enabled
v219 variant stages the combined multiobjectDet model from the SDK component
checkout to /fs/models/s10_multi_person_ges_reid.mgk at build time. The
project tree does not duplicate that binary. KWS remains disabled in this
variant, so no KWS model or token table is staged. There is no removable-card
runtime path and no FAT filesystem adapter.

The opening MJPEG pack and both PCM effects are included in the source tree:
  RAS/media/boot/mjpeg_index.bin
  RAS/media/boot/splash_mjpeg.bin
  RAS/media/audio/ingenic_red_splash_audio.pcm
  RAS/media/audio/turn_signal_soft_tick.pcm

background.bin and needle.bin remain LVGL 9 binary images with the 1024x600
canvas and the documented needle pivot. Bluetooth media text comes from the
phone's AVRCP Now Playing title. This tree has no lyric store.

The firmware uses /data/config/bt_config.json for Bluetooth persistence.
All dashboard images and binary fonts are required runtime inputs from /fs;
there are no compiled-in image or font fallbacks. The console command
`xmas <on|off|toggle|status>` controls the Christmas demo mode. Verify the
source tree and generated images with SHA256SUMS.txt.
