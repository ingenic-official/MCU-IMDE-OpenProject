# Smart Two-Wheeler Cockpit v1.0.0

**简体中文** | [English](#english)

---

## 中文说明

> **v1.0.0 正式版** — 本版本提供面向 **G32S105 EVB V1.1** 的可烧录固件包。源码与完整说明见 [项目 README](https://github.com/ingenic-official/MCU-IMDE-OpenProject/tree/main/smart-two-wheeler-cockpit) 和 [SDK 接入指南](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/IMDE_INTEGRATION_GUIDE.md)。

### 硬件要求

| 项目 | 要求 |
| --- | --- |
| 开发板 | G32S105 EVB V1.1 |
| SoC | G32S10 |
| PSRAM | W958D6N，**32 MiB**，16 位 |
| SRAM | 双核划分：V0 使用 64 KiB SRAM（裸机遥测生产者），V1 运行 FreeRTOS/LVGL 9 |
| 屏幕 | FW070TFT-V40M12，1024 × 600 MIPI DSI，50 Hz |
| 存储 | F35SQA001G SFC NAND，三分区：`uboot` / 只读 `/fs` / 可写 `/data`；无 microSD 路径 |
| 串口控制台 | UART0，115200 8N1 |
| 摄像头/手势 | SC035 MIPI（CIM0/I2C1，0x30，640×480 NV12，8 FPS）+ multiobjectDet v1.0.2 gestureDet OK 代理（`class_id=18`） |
| 传感器 | MPU6050（PA00 SCL / PA01 SDA 软件 I2C，0x68）用于自动转向检测 |

### 烧录产物

| 文件 | 用途 | 烧录方式 |
| --- | --- | --- |
| `uboot-3part.bin` | SPL + 三分区表 + V1 负载（8 MiB） | **推荐**：Workbench 烧录到 `uboot`，偏移 `0x0` |
| `fs.yaffs2` | 只读 `/fs` YAFFS2 镜像（16,332,800 字节） | 烧录到 `fs`，偏移 `0x800000`，长度 `0x2800000` |
| `data.yaffs2` | 可写 `/data` YAFFS2 镜像（12,288 字节） | 烧录到 `data`，偏移 `0x3000000`，长度 `0x5000000` |
| `s10-palm-v219-efuse792-full.bin` | 128 MiB 整机镜像（未使用区填充 `0xFF`） | 仅用于支持整机烧录的工具；因 Gitee 单附件上限 100 MB，此文件包含在 `smart-two-wheeler-cockpit-v1.0.0.zip` 内，原始文件可从 [GitHub Release](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases/tag/smart-two-wheeler-cockpit-v1.0.0) 下载 |
| `spl_with_zero.bin` | SPL + V1 连续镜像 | 旧版整包烧录兼容；新布局请优先使用三分区或 128 MiB 整机镜像 |
| `g32s10_v0.bin` | V0 遥测固件（已嵌入 V1） | 仅作独立参考/调试，无需单独烧录 |
| `g32s10_v1.bin` | V1 应用负载（未含分区表） | 仅供分析，不要直接烧录到 NAND |
| `g32s10_v1.elf` / `.map` | 带调试符号 ELF / 链接 map | 调试与内存布局分析 |
| `g32s10_v1_prelink.elf` / `.map` | 预链接 ELF / map | 构建诊断 |

### SHA-256

| 文件 | 大小（字节） | SHA-256 |
| --- | ---: | --- |
| `uboot-3part.bin` | 8,388,608 | `21bb2e2336c4ad84cc78ebfbb58d2192e6139d554456948f259480decaf5d1af` |
| `fs.yaffs2` | 16,332,800 | `fc9a0eecbdfd9e930f90f5bcd31144ece48a01a4fd5ac3385a4af1d252225b26` |
| `data.yaffs2` | 12,288 | `9f00b9815dcfa6e75ec83ff1227d66d63c6dc12d69d9154ac9f3e2f33cb53ce1` |
| `s10-palm-v219-efuse792-full.bin` | 134,217,728 | `0a97a671a4cc0fe8edcc56517bf2a0487ee6559169c204d324f9e3d0519ba5a0` |
| `spl_with_zero.bin` | 3,412,372 | `06ca041a727599a78d1ac84a87b5322c00d9ed7948638375a700076539c57019` |
| `g32s10_v0.bin` | 36,044 | `66f052e57284847e6a4586c6878ed37f0d936e0cdbe9d5ef1097b8e792e82f78` |
| `g32s10_v1.bin` | 3,379,604 | `4743a2cb7b034840302a5447778270f6fbf7aab4d32758fa95e2a679f2461cc2` |
| `g32s10_v1.elf` | 13,878,852 | `e57090c3105eca81deb94f51e7dde5dde0a35864a99d65a11849b6ba455cab3f` |
| `g32s10_v1.map` | 5,406,164 | `200d7cd98422beef351d84aaa3a1e7b3a34bc1bbeb3d7b67310b7b5039227f01` |
| `g32s10_v1_prelink.elf` | 12,574,168 | `ebe07166f221c661019dddd25baeca570f010e76fadc81ccf28987ee00b64bc2` |
| `g32s10_v1_prelink.map` | 5,485,559 | `0e0179dcbbb26087f5012ba335b9d65c0f6fd750d6481008598c3c9e7d9d102a` |
| `smart-two-wheeler-cockpit-v1.0.0.zip` | 见 Release 资产 | 完整包，内含以上产物、清单、烧录说明、许可证与校验文件 |

### 烧录步骤

1. 打开 **君正 MCU Workbench** 并连接 **G32S105 EVB V1.1**。
2. 选择 `G32S105 EVB V1.1` 目标，使用 **SFC NAND** 烧录操作。
3. **三分区烧录（推荐）**：将 `uboot-3part.bin` 烧录到 `uboot`（`0x0`），`fs.yaffs2` 烧录到 `fs`（`0x800000`），`data.yaffs2` 烧录到 `data`（`0x3000000`）。
4. **整机烧录**：使用 `s10-palm-v219-efuse792-full.bin` 烧录整片 128 MiB NAND；未使用区域已按 `0xFF` 擦除态填充。
5. 连接 UART0，参数 **115200 8N1**。
6. 上电后应看到：`Power: service ready state=OFF`、`Assets: ... loaded from /fs into RAM; fonts loaded`、`V0 boot ok`、`source=V0`；向 SC035 摄像头做 OK 手势后进入 `Power: ACTIVE display=1 audio=1 bt=1 turns=1 ret=0`。
7. 若出现 `underrun`、`LVGL I2D` 错误或 `EOD wait`，请先保存串口日志及 `display_diag`、`power_diag`、`ai_diag` 输出再排查。

### v1.0.0 主要更新

- **代码结构重构**：产品源码迁移到 `src/` 与 `include/`，SDK 改动隔离在 `sdk_overrides/`，构建直接使用 SDK `tools/imde/imde.py`，不再依赖项目内旧 `project/`、`tools/`、`spl/` 目录。
- **资源迁移到 `/fs`**：所有仪表图像、字体、开机 MJPEG 动画和音频资源由构建打包进 `fs.yaffs2`，启动时一次性预载到 RAM，固件内不再包含图像/字体 C 数组；支持 `xmas <on|off|toggle|status>` 串口控制。
- **三分区 NAND 与 YAFFS2 加固**：`uboot` / 只读 `/fs` / 可写 `/data` 布局；YAFFS 只读挂载、ECC 错误传播、有界写重试与脏分区恢复加固；去掉 microSD/GT9xx 触控路径。
- **Palm OK 代理电源控制**：SC035 + multiobjectDet v1.0.2 gestureDet OK 类（`class_id=18`）作为手掌存在代理，8 FPS、3 帧确认/释放；冷启动保持 OFF，OK 手势切换 OFF/ACTIVE，唤醒时播放 168 帧开机动画与音频。
- **MPU6050 自动转向**：恢复 PA00/PA01 软件 I2C、0x68、Z 轴陀螺仪，50 Hz 采样与启动校准，V0 拥有转向状态。
- **服务稳定性与音频修复**：电源服务改为最新目标邮箱 + generation guard，蓝牙关断异步化；修复蓝牙媒体取消/AVRCP 控制跨任务访问；修复 IMAF 播放器/混音器调度，音频 ring 扩至 400 ms / 200 ms prefill，改善蓝牙 A2DP 共存与多次唤醒音频。
- **构建清理**：清理诊断专用 SDK 覆盖和未使用代码，保留存储加固、DPU/LVGL、BT/AVRCP、IMAF、板级 pinmux/SFC/Wi-Fi 与 V0 初始化所需覆盖；默认 `-O2`、无 LTO，792 MHz eFuse SPL。
- **完整文档**：更新 `README.md` / `README.en.md`、`CURRENT_STATUS.md`、`FEATURE_PLAN.md`、`TECHNICAL_PLAN.md`、接入与 AI 开发指南，并补充 `CHANGELOG.md` 与 `RELEASE_MANIFEST.json`。

### 说明

- 本 Release 固件来自 2026-12-22 的 `v1-efuse792-app` 构建；`g32s10_v0.bin` 已嵌入 `g32s10_v1.bin`，且 `uboot-3part.bin` / `spl_with_zero.bin` 的 `0x8000` 负载与 `g32s10_v1.bin` 逐字节一致。
- 已知限制：长时蓝牙 A2DP 共存 XRUN soak 仍需现场复验；完整上板复验记录见 `CURRENT_STATUS.md`。本版本为源码与可烧录固件正式发布，硬件资源与第三方许可边界请以项目内 `LICENSE`、`NOTICE`、`THIRD_PARTY_NOTICES.md` 为准。
- 许可证与声明：[LICENSE](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/LICENSE)、[NOTICE](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/NOTICE)、[THIRD_PARTY_NOTICES.md](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/THIRD_PARTY_NOTICES.md)。

---

<a id="english"></a>

## English

> **v1.0.0 stable release** — this release provides flash-ready firmware for **G32S105 EVB V1.1**. See the [project README](https://github.com/ingenic-official/MCU-IMDE-OpenProject/tree/main/smart-two-wheeler-cockpit) and [SDK integration guide](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/IMDE_INTEGRATION_GUIDE.en.md).

### Hardware requirements

| Item | Requirement |
| --- | --- |
| Board | G32S105 EVB V1.1 |
| SoC | G32S10 |
| PSRAM | W958D6N, **32 MiB**, 16-bit |
| SRAM | Dual-core split: V0 uses the 64 KiB SRAM (bare-metal telemetry producer); V1 runs FreeRTOS/LVGL 9 |
| Display | FW070TFT-V40M12, 1024 × 600 MIPI DSI, 50 Hz |
| Storage | F35SQA001G SFC NAND, three partitions: `uboot` / read-only `/fs` / writable `/data`; no microSD path |
| Serial console | UART0 at 115200 8N1 |
| Camera / gesture | SC035 MIPI (CIM0/I2C1, 0x30, 640×480 NV12, 8 FPS) + multiobjectDet v1.0.2 gestureDet OK proxy (`class_id=18`) |
| Sensor | MPU6050 (PA00 SCL / PA01 SDA software I2C, 0x68) for automatic turn detection |

### Flashable artifacts

| File | Role | Flashing |
| --- | --- | --- |
| `uboot-3part.bin` | SPL + three-partition table + V1 payload (8 MiB) | **Recommended**: Workbench `uboot`, offset `0x0` |
| `fs.yaffs2` | Read-only `/fs` YAFFS2 image (16,332,800 bytes) | `fs`, offset `0x800000`, length `0x2800000` |
| `data.yaffs2` | Writable `/data` YAFFS2 image (12,288 bytes) | `data`, offset `0x3000000`, length `0x5000000` |
| `s10-palm-v219-efuse792-full.bin` | 128 MiB whole-device image (unused area filled with `0xFF`) | Whole-device flashing tools only |
| `spl_with_zero.bin` | SPL + V1 contiguous image | Legacy full-image compatibility; prefer the three-partition set or 128 MiB full image |
| `g32s10_v0.bin` | V0 telemetry firmware (embedded in V1) | Reference/debug only; no separate flash needed |
| `g32s10_v1.bin` | V1 application payload without partition table | Analysis only; do not flash directly to NAND |
| `g32s10_v1.elf` / `.map` | ELF with debug symbols / linker map | Debugging and memory-layout inspection |
| `g32s10_v1_prelink.elf` / `.map` | Pre-link ELF / map | Build diagnostics |

### SHA-256

| File | Size (bytes) | SHA-256 |
| --- | ---: | --- |
| `uboot-3part.bin` | 8,388,608 | `21bb2e2336c4ad84cc78ebfbb58d2192e6139d554456948f259480decaf5d1af` |
| `fs.yaffs2` | 16,332,800 | `fc9a0eecbdfd9e930f90f5bcd31144ece48a01a4fd5ac3385a4af1d252225b26` |
| `data.yaffs2` | 12,288 | `9f00b9815dcfa6e75ec83ff1227d66d63c6dc12d69d9154ac9f3e2f33cb53ce1` |
| `s10-palm-v219-efuse792-full.bin` | 134,217,728 | `0a97a671a4cc0fe8edcc56517bf2a0487ee6559169c204d324f9e3d0519ba5a0` |
| `spl_with_zero.bin` | 3,412,372 | `06ca041a727599a78d1ac84a87b5322c00d9ed7948638375a700076539c57019` |
| `g32s10_v0.bin` | 36,044 | `66f052e57284847e6a4586c6878ed37f0d936e0cdbe9d5ef1097b8e792e82f78` |
| `g32s10_v1.bin` | 3,379,604 | `4743a2cb7b034840302a5447778270f6fbf7aab4d32758fa95e2a679f2461cc2` |
| `g32s10_v1.elf` | 13,878,852 | `e57090c3105eca81deb94f51e7dde5dde0a35864a99d65a11849b6ba455cab3f` |
| `g32s10_v1.map` | 5,406,164 | `200d7cd98422beef351d84aaa3a1e7b3a34bc1bbeb3d7b67310b7b5039227f01` |
| `g32s10_v1_prelink.elf` | 12,574,168 | `ebe07166f221c661019dddd25baeca570f010e76fadc81ccf28987ee00b64bc2` |
| `g32s10_v1_prelink.map` | 5,485,559 | `0e0179dcbbb26087f5012ba335b9d65c0f6fd750d6481008598c3c9e7d9d102a` |
| `smart-two-wheeler-cockpit-v1.0.0.zip` | See Release assets | Complete package with artifacts, manifest, flashing guide, licenses and checksums |

### Flashing

1. Open **Ingenic MCU Workbench** and connect the **G32S105 EVB V1.1** board.
2. Select the `G32S105 EVB V1.1` target and use the **SFC NAND** operation.
3. **Three-partition flashing (recommended)**: flash `uboot-3part.bin` to `uboot` (`0x0`), `fs.yaffs2` to `fs` (`0x800000`), and `data.yaffs2` to `data` (`0x3000000`).
4. **Whole-device flashing**: write `s10-palm-v219-efuse792-full.bin` to the full 128 MiB NAND; unused bytes are filled with erased-state `0xFF`.
5. Connect UART0 at **115200 8N1**.
6. On power-up expect `Power: service ready state=OFF`, `Assets: ... loaded from /fs into RAM; fonts loaded`, `V0 boot ok`, `source=V0`; after an OK gesture to the SC035 camera expect `Power: ACTIVE display=1 audio=1 bt=1 turns=1 ret=0`.
7. If `underrun`, `LVGL I2D` errors, or `EOD wait` appear, preserve the serial log and `display_diag`, `power_diag`, `ai_diag` output before troubleshooting.

### What's new in v1.0.0

- **Source-layout refactor**: product code now lives under `src/` and `include/`; SDK changes are isolated under `sdk_overrides/`; builds use the SDK `tools/imde/imde.py` directly with no legacy `project/`, `tools/`, or `spl/` directories.
- **Runtime resources moved to `/fs`**: all dashboard images, fonts, boot MJPEG animation, and audio are packed into `fs.yaffs2` and preloaded into RAM once at startup; firmware contains no compiled-in image/font arrays. Serial `xmas <on|off|toggle|status>` replaces the touch control.
- **Three-partition NAND and YAFFS2 hardening**: `uboot` / read-only `/fs` / writable `/data` layout; read-only mount, ECC error propagation, bounded write retries and dirty-partition recovery; microSD and GT9xx touch paths removed.
- **Palm OK-proxy power control**: SC035 + multiobjectDet v1.0.2 gestureDet OK class (`class_id=18`) as palm-presence proxy at 8 FPS with 3-frame assertion/release; boot stays OFF, OK gestures toggle OFF/ACTIVE, wake plays the 168-frame boot animation and audio.
- **MPU6050 automatic turns**: PA00/PA01 software I2C, 0x68, gyro Z, 50 Hz polling and startup calibration; V0 owns turn state.
- **Service stability and audio fixes**: latest-target power mailbox with generation guards and asynchronous Bluetooth teardown; Bluetooth media cancel/AVRCP controls moved to the BT Host task; IMAF Player/mixer scheduling fixes; output ring raised to 400 ms / 200 ms prefill for Bluetooth A2DP coexistence and repeated wake audio.
- **Build cleanup**: removed diagnostic-only SDK overrides and dead code; retained storage hardening, DPU/LVGL, BT/AVRCP, IMAF, board pinmux/SFC/Wi-Fi and V0 init overrides; `-O2`, no LTO, 792 MHz eFuse SPL.
- **Documentation**: updated `README.md` / `README.en.md`, `CURRENT_STATUS.md`, `FEATURE_PLAN.md`, `TECHNICAL_PLAN.md`, integration/AI guides, plus `CHANGELOG.md` and `RELEASE_MANIFEST.json`.

### Notes

- Binary artifacts are from the 2026-12-22 `v1-efuse792-app` build; `g32s10_v0.bin` is embedded in `g32s10_v1.bin`, and the `0x8000` payload in `uboot-3part.bin` / `spl_with_zero.bin` is byte-identical to `g32s10_v1.bin`.
- Known limitations: long Bluetooth A2DP coexistence XRUN soak still requires field re-verification; see `CURRENT_STATUS.md` for full board evidence. Hardware-resource and third-party license boundaries are governed by `LICENSE`, `NOTICE`, and `THIRD_PARTY_NOTICES.md`.
- Licenses and notices: [LICENSE](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/LICENSE), [NOTICE](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/NOTICE), [THIRD_PARTY_NOTICES.md](https://github.com/ingenic-official/MCU-IMDE-OpenProject/blob/main/smart-two-wheeler-cockpit/THIRD_PARTY_NOTICES.md).
