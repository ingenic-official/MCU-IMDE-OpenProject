Audio resources consumed by the dashboard audio service.

turn_signal_soft_tick.pcm
  signed PCM, little-endian
  48000 Hz, mono, 16 bit
  0.15 seconds, one soft tick
  14400 bytes

ingenic_red_splash_audio.pcm
  signed PCM, little-endian
  48000 Hz, mono, 16 bit
  2.8 seconds, opening sound
  268800 bytes

The product audio service loads the tick and splash files once into PSRAM.
The tick is queued by the V0-owned 350 ms turn phase. The splash sound is requested once
after the first MJPEG frame is presented and then mixed through the same IMAF
player used by future Bluetooth music and voice prompts.
Missing or invalid files disable only audio feedback; the instrument continues
to start and render normally.
