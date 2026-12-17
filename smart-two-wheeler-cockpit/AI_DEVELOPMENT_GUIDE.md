# Smart Two-Wheeler Cockpit AI 开发指导

简体中文 | [English](AI_DEVELOPMENT_GUIDE.en.md)

本文面向在本项目中工作的 AI 代理和开发者。它是工作流程指南，项目入口见
[README.md](README.md)，SDK 接入步骤见
[IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md)。

## 开始前

1. 阅读项目 README、SDK 接入指南和目标功能对应的源代码。
2. 确认改动范围、验收标准以及是否允许上板。用户只要求改代码时，不要复位、烧录或操作设备。
3. 先检查 `git status`、SDK 的 `git diff` 和 `components/` 的 `git status`，不要覆盖已有的用户改动。
4. 不要把临时构建目录、日志、生成的静态库或实验性 AIE 代码留在 SDK 源码树中。

## 目录边界

- 产品代码、平台适配、资源、配置和文档只写在 `smart-two-wheeler-cockpit/`。
- SDK 源码、头文件和组件覆盖只写在 `smart-two-wheeler-cockpit/sdk_overrides/code/`；
  路径必须与 SDK 中的相对路径一一对应，包括 `components/bt/...` 和
  `components/imaf/...`。
- Kconfig 配置覆盖只写在 `sdk_overrides/kconfig/`，由 `build_dual.sh` 临时安装并恢复。
- 构建脚本把 V0/V1 产物写入 SDK 的 `build/` 目录；不要把产物放回项目源码树。
- 需要修改 SDK 中的构建规则时，优先放入 `sdk_overrides/` 或 `build_dual.sh`，不要直接改 SDK tracked 文件。

## 修改流程

1. 先明确数据和显示所有权：V0 负责模拟/真实车辆数据和事件仲裁，V1 负责 LVGL 显示与用户交互；不要让 UI 直接驱动底层硬件或建立第二套状态。
2. 优先在产品目录实现，只有 ABI、底层能力、组件行为或 SDK 缺陷需要时，才新增 SDK override。
3. 每个 override 都必须在 `sdk_overrides.cmake` 或 `build_dual.sh` 中接线，并补充到 header/source 校验清单。
4. 保持单精度浮点约束（项目启用 `-Wdouble-promotion`）；涉及时间、音频、显示带宽或 PSRAM 的改动要记录内存和带宽影响。
5. 不进行无意义的格式化、重排或大规模改写；一次提交只解决一个可验证问题。
6. 行为、需求、硬件配置、资源或性能证据变化时，同步更新对应的公开文档和发布清单。

## 验证

- 纯文档改动：检查中英文互链、相对路径和 Markdown 语法。
- SDK 覆盖、构建选项或产品代码改动：运行一次隔离的 V0/V1 双核完整构建。
- 覆盖机制改动：检查 `compile_commands.json` 中每个 override 源路径、include 优先级和 `LV_CONF_PATH`，并确认 SDK tracked tree、`components/` 均无 diff。
- 需要上板的显示、音频、蓝牙、触摸或资源改动：再执行烧录和冷启动，记录 FPS、CPU、I2D errors、DPU underrun、V0 freshness 和可见状态。
- 构建或配置失败时先保留 `.config`、configure 输出和 compile database；不要用改动依赖或删除错误来掩盖失败。

## 提交到 MCU-IMDE-OpenProject

官方仓库以一个一级目录对应一个独立项目。提交前保持 `smart-two-wheeler-cockpit/` 自包含，并使用相对链接，不在文档中写入个人机器的绝对路径。接入步骤见
[IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md)。发布前还需要检查项目许可证、`NOTICE`、第三方声明、固件发布清单以及官方扩展/构建入口的完整性。
