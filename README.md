<div align="center">
  <img src="assets/ingenic-logo.png" width="96" alt="君正 Ingenic">

  <h1>MCU-IMDE-OpenProject</h1>

  <p><strong>君正 MCU 开源项目合集</strong></p>
  <p>独立项目 · 场景示例 · 开放共建</p>
  <p><strong>简体中文</strong> | <a href="README.en.md">English</a></p>

  <p>
    <a href="#项目总览">项目总览</a> |
    <a href="#项目目录">项目目录</a> |
    <a href="#固件发布">固件发布</a> |
    <a href="#目录约定">目录约定</a> |
    <a href="#许可证与声明">许可证与声明</a> |
    <a href="#开发资源">开发资源</a>
  </p>
</div>

---

`MCU-IMDE-OpenProject` 汇集基于君正 MCU 和 IMDE 的独立开源项目。**每个一级目录就是一个完整项目**，各自维护说明文档、源码、配置、构建方式和合规声明。你可以按应用场景浏览项目，也可以按项目 README 的说明与 [`MCU-IMDE-SDK`](https://github.com/ingenic-official/MCU-IMDE-SDK) 配合构建。仓库将持续扩展，覆盖智能仪表、AI 机器人等更多方向；具体已收录项目以实际目录为准。

## 项目总览

[![君正 MCU-IMDE-OpenProject 项目总览：一个目录对应一个独立项目，覆盖 AI 视觉、智能仪表等方向](assets/openproject-overview.svg)](assets/openproject-overview.svg)

## 项目目录

| 项目目录 | 应用方向 | 硬件平台 | 项目内容 | 状态 |
| --- | --- | --- | --- | --- |
| [ai-camera-hub](ai-camera-hub/README.md) | AI 视觉 · USB 摄像机 | G32S103 EVB | 双摄采集、人物/手势识别、OSD 检测框、离线 TTS 和 UVC MJPEG 输出；提供预编译 Boot 固件及数据分区镜像。 | 已收录 |
| [smart-two-wheeler-cockpit](smart-two-wheeler-cockpit/README.md) | 智能出行 · 两轮车仪表 | G32S105 EVB | ARGB8888 LVGL 9 仪表、V0/V1 遥测、Bluetooth A2DP/AVRCP 音乐控制、MPU6050 转向检测、Palm OK 手势电源控制、三分区 YAFFS2 资源和音效。 | v1.0.0 |

> 仓库会持续新增独立项目。各项目的支持平台、文档语言、构建方式和发布形式由项目自身 README 说明；是否已收录以仓库中的一级目录为准。

## 固件发布

各项目通过独立的 GitHub Release 发布可直接烧录的固件，标签采用 `<project>-v<version>` 格式。每次发布都应在 Release 正文和固件包清单中列明目标板卡、SoC、**PSRAM 与 SRAM 需求**、存储与分区布局、固件文件、烧录偏移、校验值、烧录步骤和验证方法，并遵守项目自身的许可证与声明。

| 项目 | 目标版本 | 状态 | 发布入口 |
| --- | --- | --- | --- |
| [ai-camera-hub](ai-camera-hub/README.md) | `ai-camera-hub-v1.0.0` | 已发布：固件包已上传，PSRAM / SRAM 需求待补充 | [Releases](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases) |
| [smart-two-wheeler-cockpit](smart-two-wheeler-cockpit/README.md) | `smart-two-wheeler-cockpit-v1.0.0` | 已发布：固件包已上传（三分区 `uboot-3part.bin` + `fs.yaffs2` + `data.yaffs2`、128 MiB 整机镜像及调试文件）；PSRAM 32 MiB，SRAM 64 KiB（V0） | [Releases](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases) |

## 目录约定

- **一个目录，一个项目**：每个一级目录独立维护 README、源码、配置，以及构建和验证说明。
- **按需提供产物**：项目可附带预编译固件、文件系统镜像、模型或资源文件，以及主机侧工具，并在自身 README 中说明用途与限制。
- **依赖说明清晰**：每个项目单独说明硬件平台、SDK 与 IMDE 配置要求，以及构建、烧录步骤。
- **许可证随项目存放**：每个项目独立维护许可证、`NOTICE` 和第三方声明，详见[许可证与声明](#许可证与声明)。

## 许可证与声明

本仓库是多个相互独立项目的合集，**不设统一的全仓许可证**。各项目的代码、配置、文档、预编译固件、模型、资源及相关材料，均以该项目目录中的许可证和声明为准；未随项目提供许可证或未明确授权的材料，不因收录在本仓库中而自动获得开源许可。使用前请阅读对应项目的合规文件。

以 [ai-camera-hub](ai-camera-hub/README.md) 为例：

- [`LICENSE`](ai-camera-hub/LICENSE)：Apache License 2.0，适用于该项目的原创源代码、配置和文档。
- [`NOTICE`](ai-camera-hub/NOTICE)：版权与归属声明。
- [`THIRD_PARTY_NOTICES.md`](ai-camera-hub/THIRD_PARTY_NOTICES.md)：第三方组件说明，以及不包含在项目 Apache-2.0 授权范围内的模型、TTS 和语音资源。

## 开发资源

| 资源 | 说明 |
| --- | --- |
| [MCU-IMDE-SDK](https://github.com/ingenic-official/MCU-IMDE-SDK) | 君正 MCU 固件开发套件，包含板级支持包（BSP）、外设驱动、中间件、算法组件、构建工具和应用示例。 |
| [MCU-IMDE-Tools-for-vscode](https://github.com/ingenic-official/MCU-IMDE-Tools-for-vscode) | IMDE 的 VS Code 扩展，支持工程配置、构建和产物分析。可从 [Releases](https://github.com/ingenic-official/MCU-IMDE-Tools-for-vscode/releases/latest) 下载。 |
| [MCU-series](https://github.com/ingenic-official/MCU-series) | 君正 MCU 系列总入口，查看固件 SDK、开发工具和开源仓库的整体导航。 |

## 官方链接

- [君正官网](https://www.ingenic.com.cn/)
- [君正论坛](https://forum.ingenic.com/)
- [君正 Workbench](https://www.ingenic.com.cn/workbench/)
