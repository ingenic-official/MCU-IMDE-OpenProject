<div align="center">
  <img src="assets/ingenic-logo.png" width="96" alt="Ingenic">

  <h1>MCU-IMDE-OpenProject</h1>

  <p><strong>Ingenic MCU open-source project collection</strong></p>
  <p>Independent projects · Real-world examples · Open collaboration</p>
  <p><a href="README.md">简体中文</a> | <strong>English</strong></p>

  <p>
    <a href="#project-overview">Project overview</a> |
    <a href="#project-directory">Project directory</a> |
    <a href="#firmware-releases">Firmware releases</a> |
    <a href="#project-conventions">Project conventions</a> |
    <a href="#licenses-and-notices">Licenses and notices</a> |
    <a href="#developer-resources">Developer resources</a>
  </p>
</div>

---

`MCU-IMDE-OpenProject` is a collection of independent open-source projects built on Ingenic MCUs and IMDE. **Each top-level folder is a self-contained project** with its own documentation, source code, configuration, build instructions, and compliance notices. Browse projects by application area, then follow each project's README to work with [`MCU-IMDE-SDK`](https://github.com/ingenic-official/MCU-IMDE-SDK). The repository will keep expanding into areas such as smart instruments and AI robotics; what is currently included is determined by the actual folders.

## Project overview

[![Ingenic MCU-IMDE-OpenProject overview: one folder is one independent project, covering AI vision, smart instruments, and related applications](assets/openproject-overview.svg)](assets/openproject-overview.svg)

## Project directory

| Project folder | Application area | Hardware platform | Project contents | Status |
| --- | --- | --- | --- | --- |
| [ai-camera-hub](ai-camera-hub/README.md) | AI vision · USB camera | G32S103 EVB | Dual-camera capture, person/gesture detection, OSD boxes, offline TTS, and UVC MJPEG output; includes prebuilt Boot firmware and a data-partition image. | Available |
| [smart-two-wheeler-cockpit](smart-two-wheeler-cockpit/README.md) | Smart mobility · Two-wheeler instrument | G32S105 EVB | ARGB8888 LVGL 9 instrument, V0/V1 telemetry, Bluetooth A2DP/AVRCP media control, MPU6050 turn detection, Palm OK gesture power control, three-partition YAFFS2 resources, and audio effects. | v1.0.0 |

> The repository will keep adding independent projects. Supported platforms, documentation languages, build methods, and release formats are described in each project's own README. What is published is determined by the top-level folders in the repository.

## Firmware releases

Each project publishes flash-ready firmware through its own GitHub Release, using tags in the `<project>-v<version>` format. Every release and firmware manifest must state the target board, SoC, **PSRAM and SRAM requirements**, storage and partition layout, firmware files, flash offsets, checksums, flashing steps, verification method, and the project's applicable licenses and notices.

| Project | Target version | Status | Release entry |
| --- | --- | --- | --- |
| [ai-camera-hub](ai-camera-hub/README.md) | `ai-camera-hub-v1.0.0` | Published: firmware assets uploaded; PSRAM / SRAM requirements pending | [Releases](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases) |
| [smart-two-wheeler-cockpit](smart-two-wheeler-cockpit/README.md) | `smart-two-wheeler-cockpit-v1.0.0` | Published: firmware package uploaded (three-partition `uboot-3part.bin` + `fs.yaffs2` + `data.yaffs2`, 128 MiB full image and debug files); PSRAM 32 MiB, SRAM 64 KiB (V0) | [Releases](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases) |

## Project conventions

- **One folder, one project.** Each top-level folder maintains its own README, source code, configuration, and build and verification instructions.
- **Artifacts are optional.** A project may include prebuilt firmware, filesystem images, model or resource assets, and host-side tools, with their purpose and limitations described in its README.
- **Dependencies are explicit.** Each project documents its own hardware platform, required SDK and IMDE configuration, and steps for building and flashing.
- **Licenses stay with the project.** Each project maintains its own license, `NOTICE`, and third-party notices. See [Licenses and notices](#licenses-and-notices).

## Licenses and notices

This repository is a collection of independent projects and **does not have a repository-wide license**. The licenses and notices in each project folder govern that project's source code, configuration, documentation, prebuilt firmware, models, assets, and related materials. Materials are not open-source licensed merely because they appear in this repository unless a project provides a license or otherwise grants explicit permission. Read the applicable compliance files before use.

For example, [ai-camera-hub](ai-camera-hub/README.md) includes:

- [`LICENSE`](ai-camera-hub/LICENSE): Apache License 2.0, covering the project's original source code, configuration, and documentation.
- [`NOTICE`](ai-camera-hub/NOTICE): Copyright and attribution notice.
- [`THIRD_PARTY_NOTICES.md`](ai-camera-hub/THIRD_PARTY_NOTICES.md): Third-party components, together with models, TTS, and voice resources that are outside the project's Apache-2.0 license scope.

## Developer resources

| Resource | Description |
| --- | --- |
| [MCU-IMDE-SDK](https://github.com/ingenic-official/MCU-IMDE-SDK) | Ingenic MCU firmware development kit with board support packages (BSPs), peripheral drivers, middleware, algorithm components, build tools, and application examples. |
| [MCU-IMDE-Tools-for-vscode](https://github.com/ingenic-official/MCU-IMDE-Tools-for-vscode) | IMDE extension for configuring and building projects in VS Code and inspecting build artifacts. Download it from [Releases](https://github.com/ingenic-official/MCU-IMDE-Tools-for-vscode/releases/latest). |
| [MCU-series](https://github.com/ingenic-official/MCU-series) | Ingenic MCU series entry point for navigating the firmware SDK, developer tools, and open-source repositories. |

## Official links

- [Ingenic website](https://www.ingenic.com.cn/)
- [Ingenic forum](https://forum.ingenic.com/)
- [Ingenic Workbench](https://www.ingenic.com.cn/workbench/)
