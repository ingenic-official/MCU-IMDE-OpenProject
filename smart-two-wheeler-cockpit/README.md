# Smart Two-Wheeler Cockpit



## v1.0.0 发布说明

本版本为 **Smart Two-Wheeler Cockpit v1.0.0 正式版**，提供源码、配置、文档与可直接烧录的 G32S105 EVB V1.1 固件。完整发布说明、硬件要求、烧录步骤与 SHA-256 见 [Release v1.0.0](https://github.com/ingenic-official/MCU-IMDE-OpenProject/releases/tag/smart-two-wheeler-cockpit-v1.0.0)；变更记录见 [CHANGELOG.md](CHANGELOG.md)。

目标硬件：G32S105 EVB V1.1（G32S10）、W958D6N 32 MiB PSRAM、FW070TFT-V40M12 1024×600 MIPI DSI、F35SQA001G SFC NAND（`uboot` / `/fs` / `/data` 三分区）、SC035 摄像头（Palm OK 代理）和 MPU6050（PA00/PA01）。

### 固件包

| 文件 | 说明 | 烧录位置 |
| --- | --- | --- |
| `uboot-3part.bin` | SPL + 三分区表 + V1 负载 | `uboot`，`0x0`（推荐） |
| `fs.yaffs2` | 只读 `/fs` 资源镜像 | `fs`，`0x800000`，长度 `0x2800000` |
| `data.yaffs2` | 可写 `/data` 配置镜像 | `data`，`0x3000000`，长度 `0x5000000` |
| `s10-palm-v219-efuse792-full.bin` | 128 MiB 整机镜像（未用区 `0xFF`） | 整机烧录工具 |
| `spl_with_zero.bin` | SPL + V1 连续镜像 | 旧版整包兼容 |
| `g32s10_v0.bin` | V0 遥测固件（已嵌入 V1） | 仅参考/调试 |
| `g32s10_v1.bin` | V1 应用负载 | 仅供分析，勿直接烧录 |
| `g32s10_v1.elf` / `.map`、`g32s10_v1_prelink.elf` / `.map` | 调试/链接分析文件 | 调试分析 |

完整离线包为 `smart-two-wheeler-cockpit-v1.0.0.zip`，内含以上全部产物、`RELEASE_NOTES.md`、`RELEASE_MANIFEST.json`、`SHA256SUMS`、`LICENSE`、`NOTICE` 与 `THIRD_PARTY_NOTICES.md`。

### 快速烧录

1. 打开 **君正 MCU Workbench** 并连接 **G32S105 EVB V1.1**，选择 SFC NAND 烧录。
2. 推荐三分区烧录：`uboot-3part.bin` → `uboot`（`0x0`）；`fs.yaffs2` → `fs`（`0x800000`）；`data.yaffs2` → `data`（`0x3000000`）。
3. 或使用 `s10-palm-v219-efuse792-full.bin` 整片烧录 128 MiB NAND。
4. 连接 UART0（115200 8N1）。冷启动应看到 `Power: service ready state=OFF`、`Assets: ... loaded from /fs into RAM; fonts loaded`、`V0 boot ok`、`source=V0`；向 SC035 做 OK 手势后应进入 `Power: ACTIVE display=1 audio=1 bt=1 turns=1 ret=0`。

> 注意：`g32s10_v1.bin` 是未带分区表的中间负载，不要直接选作 NAND 烧录镜像。三分区偏移必须与上表一致；整机镜像未使用区域已填充 `0xFF`。

### v1.0.0 亮点

- 源码重构到 `src/`、`include/`、`sdk_overrides/`，构建直接使用 SDK `imde` CLI；`data/` 资源打包为 `/fs` 并在启动时预载到 RAM。
- Palm OK 代理电源控制（SC035 + multiobjectDet v1.0.2，8 FPS、3 帧确认/释放），冷启动保持 OFF，OK 手势切换 ACTIVE/OFF。
- MPU6050 自动转向恢复（PA00/PA01 软件 I2C，0x68，Z 轴，50 Hz）。
- 三分区 NAND + YAFFS2 只读/ECC/有界写重试加固；电源服务异步化、蓝牙 AVRCP/IMAF 音频稳定性修复；移除 microSD/GT9xx 触控路径。
- 792 MHz eFuse SPL，`-O2`，无 LTO；移除诊断专用覆盖与未使用代码。

### 许可与声明

除另有说明外，项目原创源码、配置与文档采用 Apache-2.0 许可；SDK/厂商组件、车辆图标、Hack 字体、仪表图形/音频等各自保留其许可与归属。发布或商用前请阅读 [LICENSE](LICENSE)、[NOTICE](NOTICE)、[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 及 `assets/` 下归属文件。

简体中文 | [English](README.en.md)

## 当前项目状态

Read [CURRENT_STATUS.md](CURRENT_STATUS.md) for implemented behavior, hardware
configuration, current image identity, measured performance, and known
limitations. Read [FEATURE_PLAN.md](FEATURE_PLAN.md) for requirements,
acceptance criteria, priority, dependencies, and explicit exclusions.
Read [TECHNICAL_PLAN.md](TECHNICAL_PLAN.md) for the version-matched platform
research, optimization experiments, and implementation architecture.

Those three documents are the maintained project sources of truth. Update them
in the same change as the code or requirement they describe. See
[IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md) for SDK setup and
[AI_DEVELOPMENT_GUIDE.md](AI_DEVELOPMENT_GUIDE.md) for AI workflow. The sections
below describe the stable architecture; if a historical figure conflicts with
the status document, the status document is authoritative.

面向 G32S105 EVB 的项目工作区。当前板卡使用 FW070TFT-V40M12
（1024×600 MIPI DSI）、W958D6N（32 MiB、16 位 PSRAM）和
F35SQA001G（SFC NAND）。当前界面使用 SDK 提供的 LVGL 9.5，应用和
板级适配代码位于本目录。

当前产品界面是单页仪表应用。音箱页、LVGL widgets demo 和旧的实验页面均已
从构建入口和源码目录移除。

项目自己的显示端直接复用 DPU 的两帧 32-bit 显存，避免再分配第二组
全屏缓冲。当前硬件变体已移除 GT9xx 触控链路，圣诞树模式通过串口命令
`xmas <on|off|toggle|status>` 控制。

当前默认配置是 32-bit ARGB8888 最终目标 + DIRECT 双帧路径。LVGL
保留真实 alpha，透明卡片、阴影、渐变和抗锯齿在写入 DPU 帧前完成合成。
ARGB DIRECT 目标会经过 commit 后 EOD reader lease，并在下一次复用帧前
等待旧扫描结束；滚动平移同样在持有写权限前等待。每帧为
1024×600×4 B，两块 DPU 帧共 4,915,200 B。V1 链接窗口为 32 MiB，
但显示与业务任务仍共用同一 heap，因此不能把剩余容量当作连续媒体缓存。

LVGL 的双缓冲脏区同步由 I2D 完成，默认 outstanding=1，以降低其对 DPU scanout 的读取干扰。DPU 提交采用非阻塞 video-mode 路径，LVGL 在复用上一扫描帧前通过 `flush_wait_cb` 等待提交后的 EOD reader lease；滚动平移也先经过该 lease 门控。新增的“增量横滑”只失效滚动时新露出的边条，并在 DIRECT 前台目标帧中平移已有画面；它不重绘整页，也不降低到 RGB565。

面板默认以 50 Hz 运行。相比 60 Hz，固定 ARGB 扫屏读取从约 147.5 MB/s 降到约 122.9 MB/s，像素时钟从约 42.1 MHz 降到约 35.1 MHz。DPU 在 video mode 提交后不再阻塞 GUI 线程等待一个完整 DISPLAY_END；命令模式仍保留 80 ms 有界等待。

v219 冻结版固定使用 ARGB8888、DIRECT 双帧、I2D 同步和 50 Hz 面板。
下面只保留可调优的生产参数：

```sh
# I2D 接管 DIRECT 双缓冲同步
-D G32S105_LVGL_I2D=ON

# I2D AXI read outstanding，范围 1..255；1 对 scanout 干扰最小
-D G32S105_I2D_OUTSTANDING_LIMIT=1

# 面板刷新率；50 Hz 为当前 ARGB8888 scanout 带宽基线，60 Hz 可用于对照片段
-D G32S105_PANEL_REFRESH_HZ=50
```

生产路径不启用 IPU 作为 LVGL 绘制后端；仪表合成使用 ARGB8888 DIRECT 双帧和 I2D。底层 IPU 驱动与中间件保留，因为 v219 启动链路和设备依赖仍会链接它们。

文件系统资源存储由 `G32S105_FS_DATA_STORAGE=ON` 控制。只读 UI 资源
统一从 `/fs/RAS` 读取，资源模板位于 `data/`；SD 卡和 `/data` 都不参与
仪表图像资源存储。

当前 `/fs` 模板包含 `RAS/theme-default/background.bin`、`needle.bin`、
`RAS/media/images/*.bin`、`RAS/media/fonts/*.bin`、开机 MJPEG、音频和
`SHA256SUMS.txt`。V1 构建把只读资源打包为 `artifacts/fs.yaffs2`。启动时
`ldash_assets.c` 一次性把 29 张图像读入 RAM，并加载 8 个唯一 LVGL 二进制字体（时间与电压共用 Hack 34，共 9 个句柄）；
运行时不再访问 NAND，且固件内没有图像或字体数组。缺失或损坏的文件会打印
精确路径并使 UI 初始化失败，避免静默显示空白画面。

Historical 900 MHz widgets-demo measurements, retained only for comparison:

| 路径 | 轻页面 | 慢页面 |
|---|---:|---:|
| FULL + Os + LTO + 软件绘制 | 约 22 FPS，CPU 14%，render 65 ms | 7–9 FPS，CPU 84–89%，render 80–111 ms |
| RGB565 + Os + LTO | 21–24 FPS，CPU 约 10%，render 21 ms | 14–15 FPS，CPU 65–67%，render 34–35 ms |

当前 ARGB + DIRECT + I2D 双缓冲同步 + 增量横滑路径下，官方 Analytics 在变速拖动、松开和整屏重建混合压力下可持续刷新；同一组 20 轮自动压力中没有再次冻结，DPU EOD 持续推进、I2D errors 和 DPU underrun 均为 0。快滑实测可达到约 30–32 FPS；停止拖动后的整屏收敛仍可能降到约 14–21 FPS，说明 ARGB 大范围绘制的 PSRAM 带宽仍需继续优化。

显示端口对已提交帧的 EOD 等待是有界的。若 100 ms 内没有收到目标 EOD，会解除 LVGL flush 锁、将已提交帧保留为前台并打印错误，而不是让 GUI/shell 永久阻塞。串口可执行 `display_diag` 查看 DPU EOD/target、IRQ、descriptor、underrun 和 I2D 计数；执行 `display_recover` 可重建 I2D 状态机。复现异常时先保存 `display_diag` 输出。`xmas on|off|toggle|status` 控制圣诞树模式。

双核构建必须分两段完成：V0 是裸机、整份运行在 64 KiB SRAM 中的数据生产者；
V1 是 FreeRTOS/LVGL 显示端，并嵌入第一段生成的 V0。项目目录中的
`imde-extension.json` 已向 IMDE 注册本项目的 V0/V1 配置。构建直接从 SDK
工程根目录调用 IMDE CLI，不再提供项目内构建脚本。所有中间文件和最终镜像
都使用 SDK 工程下的 `build/smart-two-wheeler-cockpit/`：

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  use-defconfig smart-two-wheeler-cockpit/config/v0_defconfig
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  --no-preset -D SDK_APP_DIR=smart-two-wheeler-cockpit configure --fresh
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v0 \
  --no-preset build
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  -D G32S10_V1_BOOT_V0_BIN_FILE=build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin \
  use-defconfig smart-two-wheeler-cockpit/config/lcd_defconfig
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  --no-preset \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  -D G32S10_V1_BOOT_V0_BIN_FILE=build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin \
  configure --fresh
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  --no-preset build
```

IMDE 通过项目 `Kconfig`/`config/` 读取配置；源码、头文件和组件覆盖由
`sdk_overrides.cmake` 在 CMake 图中替换，不修改 SDK 的 Git 跟踪文件。
编译、链接、打包得到的所有中间文件和最终镜像都留在 SDK 工程根目录的
`build/smart-two-wheeler-cockpit/`；旧的 `smart-two-wheeler-cockpit/build/` 缓存不是正式产物目录。

当前开发产物位于
`build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/`。三分区烧录选择
`uboot-3part.bin`（`0x0`，`0x800000`）、`fs.yaffs2`（`0x800000`，
`0x2800000`）和 `data.yaffs2`（`0x3000000`，`0x5000000`）；整机烧录使用
`s10-palm-v219-efuse792-full.bin`。不要选择裸 `g32s10_v1.bin`。UART0 使用
115200 8N1；看到 `Assets: ... loaded from /fs into RAM; fonts loaded` 表示
图像与字体资源已全部预载，随后屏幕启动。再看到 `V0 boot ok`，且性能日志包含
`source=V0`，说明遥测由小核产生并经 IPC 到达显示核。v219 冻结版不显示常驻性能监测覆盖层；需要时使用按需串口诊断或临时诊断构建。

`src/app/dashboard_speaker.c` 负责初始化 LVGL、面板和 UI 任务；当前配置
不再创建 LVGL input device。产品界面入口位于
`src/ui/ldash_dashboard.c`，资源管理位于 `src/ui/ldash_assets.c`。LVGL 刷新周期初始为
16 ms，稳定后按面板 50 Hz 调整到 20 ms；UI 调度周期为 1 ms，并使用高
优先级 UI 任务。最终资源包的静态底图、A8 光晕、字体和 50×196 ARGB8888
指针均由该组件管理。

项目对 LVGL 9、SDK 的 LVGL 适配层、`src/platform/` 和 dashboard
启用生产 `-O2`，其余 SDK 仍按 `-Os`。v219 冻结版不启用 LTO。
关闭 O2 时可重新配置：

```sh
python3 tools/imde/imde.py --build-dir build/smart-two-wheeler-cockpit/v1 \
  --no-preset \
  -D SDK_APP_DIR=smart-two-wheeler-cockpit \
  -D G32S105_LVGL_O2=OFF configure --fresh
```

目录结构：

```text
CMakeLists.txt      应用源文件、板级选项和平台端口入口
sdk_overrides.cmake SDK 源文件替换和头文件搜索路径的唯一接线入口
sdk_overrides/     项目拥有的 SDK/组件实现覆盖（仅 code/ 构建期替换）
src/               固件入口、应用服务、界面和平台适配
include/           项目公共头文件
config/             板卡与功能选择
data/               `/fs` 只读资源与 `/data` 配置布局
```

镜像打包由 IMDE 构建目标完成；项目不维护 SPL，直接使用 SDK 内置 `g32s10-spl-sfcnand-efuse-792-uart0.bin`。

