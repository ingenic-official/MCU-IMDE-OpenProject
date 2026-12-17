G32S105 IMSPEED SD RESOURCE CARD

Copy the CONTENTS of this directory to a microSD card formatted as FAT32.
Do not copy the enclosing "sdcard" folder itself.
The resulting root layout is:

  /README.txt
  /CARD_VERSION.txt
  /SHA256SUMS.txt
  /RAS/icons/
  /RAS/config/
  /RAS/theme-default/manifest.txt
  /RAS/theme-default/background.bin
  /RAS/theme-default/needle.bin
  /RAS/theme-default/preview/preview.jpg
  /RAS/themes/README.txt
  /RAS/media/README.txt
  /RAS/media/fonts/
  /RAS/media/images/
  /RAS/media/audio/
  /RAS/logs/
  /RAS/screenshots/
  /RAS/updates/

RAS is the application data root. The firmware maps this card to LVGL "S:",
so the first theme can be addressed as:

  S:/RAS/theme-default/background.bin
  S:/RAS/theme-default/needle.bin

For the current serial-shell build, the SDK may expose the same volume as
/mscblk0p0 rather than the LVGL alias. Use synchronization before removing
the card:

  sync

background.bin and needle.bin are LVGL 9 binary images. Keep the same 1024x600
background canvas and the same logical needle pivot. Long file names are
currently enabled, but keep the complete RAS tree unchanged.

Bluetooth media text comes from the phone's AVRCP Now Playing title. The card
does not contain an LRC lyric store, and the firmware does not scan for one.

Do not put the boot SPL or the only copy of a required UI resource on the card.
The embedded firmware assets remain the fallback when this card is missing.
Use SHA256SUMS.txt to validate a copied card.
