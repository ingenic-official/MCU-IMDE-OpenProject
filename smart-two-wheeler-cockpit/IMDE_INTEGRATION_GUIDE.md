# 在 IMDE SDK 中接入 Smart Two-Wheeler Cockpit

简体中文 | [English](IMDE_INTEGRATION_GUIDE.en.md)

## 适用环境

本项目面向 `G32S105 EVB V1.1`，使用 W958D6N 32 MiB PSRAM、FW070TFT-V40M12 1024×600 屏幕、F35SQA001G SFC NAND 和 SDK 自带的 LVGL 9.5。当前 SDK 版本与工具链可直接以现有 `proj/` 工作树为基线。

## 放置项目

将整个项目目录放在 SDK 的 `proj/` 下：

```text
<SDK>/proj/smart-two-wheeler-cockpit/
<SDK>/proj/code/
<SDK>/proj/components/
```

项目放在 SDK 工程根目录（包含 `imde.json` 的 `proj/`）下，构建直接使用 IMDE CLI，不再提供项目内构建脚本。所有构建产物通过 `--build-dir build/smart-two-wheeler-cockpit/...` 放在同一 `proj/build/` 下。当前产品配置会直接包含 SDK 的 `components/CMakeLists.txt`，因此 `components/` 是当前构建所需的 SDK 组件依赖，不要在里面保留项目修改；所有组件覆盖已经放在 `smart-two-wheeler-cockpit/sdk_overrides/code/components/`。

## 获取依赖

从 SDK 工程根目录（`proj/`）获取 LVGL9：

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
```

确认 `code/third_party/lvgl9/` 存在，并且 SDK 的 `components/` 已按 SDK 的常规方式检出。CMake 需要能访问项目的 `CMakeLists.txt`、`config/`、`sdk_overrides/` 和 `imde-extension.json`。

## 配置与构建

`smart-two-wheeler-cockpit/imde-extension.json` 会向 SDK 工程根目录执行的
IMDE 自动注册本项目的 `config/lcd_defconfig` 与 `config/v0_defconfig`。在
`proj/` 下按 V0 → V1 顺序直接使用 IMDE CLI：

```sh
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

所有编译、链接和打包产物只放在 SDK 工程根目录的
`build/smart-two-wheeler-cockpit/`（即 `<SDK>/proj/build/smart-two-wheeler-cockpit/`），
不会复制到 Hermes 或仓库。关键产物是：

```text
build/smart-two-wheeler-cockpit/v0-v219-mpu/artifacts/g32s10_v0.bin
build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/g32s10_v1.bin
build/smart-two-wheeler-cockpit/v1-efuse792-app/artifacts/spl_with_zero.bin
```

## SDK 覆盖机制

`sdk_overrides.cmake` 是唯一的 CMake 接线入口。它在配置阶段：

- 将 `sdk_overrides/code` 中的相对路径映射到 SDK 同名源文件并替换 target source；
- 把覆盖头文件路径放到 SDK include 路径之前；
- 保留原源文件的编译选项、宏和 include 属性；
- 检查必需源文件、头文件和 `LV_CONF_PATH`；
- 对存在配置开关的可选组件打印明确的跳过信息。

项目扩展通过 `imde-extension.json` 加载项目 `config/` 与 `Kconfig`，不把配置
复制到 SDK 跟踪目录。源码与头文件覆盖统一由 `sdk_overrides.cmake` 接入；项目
不保留未接线的 Kconfig 镜像副本。

新增 SDK 或组件覆盖时：

1. 在 `sdk_overrides/code/` 创建与 SDK 相对路径相同的文件；
2. 在 `sdk_overrides.cmake` 中将它加入对应 target 的替换清单；
3. 如果是头文件，加入 header existence check，并确认 include 顺序；
4. 运行完整 V0/V1 构建并检查 `compile_commands.json`；
5. 确认 SDK 和 `components/` 没有修改。

当前项目已经收拢的组件覆盖包括 BT 配置/按键存储/服务事件、IMAF 缓冲/混音运行时及相关 BT/IMAF 文件，全部位于 `sdk_overrides/code/components/`；它们不依赖修改 SDK 的 `components/` 仓库。当前 SDK 的 SKW6621 Kconfig 仍会为通用示例同时选择 A2DP Source、libmad 与 MP3 解码；产品运行逻辑只启用 Sink，上游能力裁剪留待 SDK 更新时处理。

## 产物与烧录

使用 IMDE 生成的整机镜像，目标介质为 SFC NAND。烧录前确认 Workbench 已识别目标设备并进入烧录模式；不要在正常运行时状态下强制烧录。V0 镜像由 `build/smart-two-wheeler-cockpit/v0/artifacts/g32s10_v0.bin` 生成并嵌入 V1。

## 首次启动检查

串口使用 UART0、115200 8N1。成功启动应看到：

```text
Assets: ... loaded from /fs into RAM; fonts loaded
V0 boot ok
source=V0
```

正常运行日志还应显示蓝牙 `WIFIREADY`/`BTREADY`，以及 `/data` YAFFS2 资源挂载/校验状态。若出现 `underrun`、`LVGL I2D` 错误或 V0 `STALE`，先保存串口日志和 `display_diag` 输出，再回到构建与资源边界排查。

## 常见问题

- **include 仍命中 SDK 原文件**：查看 `compile_commands.json` 中覆盖 include 是否排在 SDK 同目录之前，并检查是否遗漏了同目录源文件替换。
- **构建输出位置错误**：确认命令行使用了 `--build-dir build/smart-two-wheeler-cockpit/...`，并检查 `imde status --json` 的 `buildDir` 和 `artifactDir`。
- **组件文件被直接修改**：把修改迁入 `sdk_overrides/code/components/`，然后恢复 SDK `components/` 到其 HEAD。

## 提交到 MCU-IMDE-OpenProject

官方仓库以一级目录组织独立项目。本目录已自包含双语 README、接入指南、`LICENSE`、`NOTICE`、`THIRD_PARTY_NOTICES.md`、`CHANGELOG.md`、`RELEASE_NOTES.md`、`RELEASE_MANIFEST.json` 与 `imde-extension.json`。发布使用 `smart-two-wheeler-cockpit-v<version>` 标签，并附带可烧录产物与校验值。
