# Third-party notices

This repository contains application source and the runtime TTS assets needed
to build `data.yaffs2`. It does not include the G32S10 SDK, vendor camera
drivers, IMVF, TNPU, or multi-object detection libraries.

The following dependencies are supplied by the company SDK and retain their
upstream licenses and notices:

- G32S10 SDK and hardware abstraction
- GC0308 and SC035 MIPI camera drivers
- IMVF camera, JPEG encoder and OSD components
- TNPU runtime and multi-object detection library
- TTS runtime
- YAFFS and other SDK middleware

## TTS runtime assets

The following files under `data/tts/` are copied from the SDK multi-voice
model zoo:

- `tts_model.bin`
- `tts_resource.bin`

They are packaged only as runtime files for the `data` partition. Their
redistribution and licensing are governed by the company SDK and model
vendor, not by this repository's Apache-2.0 license.

Except as otherwise stated, the original source code, configuration, and
documentation contained in this repository are released under the Apache-2.0
License. Third-party components remain subject to their respective licenses.
The TTS model/resource files and the embedded detection model are not covered
by this repository's Apache-2.0 license.
