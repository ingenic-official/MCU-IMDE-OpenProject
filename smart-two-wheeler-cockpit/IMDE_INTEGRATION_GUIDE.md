# 在 IMDE SDK 中接入 Smart Two-Wheeler Cockpit

[English](IMDE_INTEGRATION_GUIDE.en.md) | [项目首页](README.md)

## 放置项目

将本目录放在 SDK 根目录，保持名称为 `smart-two-wheeler-cockpit`：

```text
<SDK>/smart-two-wheeler-cockpit/
<SDK>/code/
<SDK>/components/
```

当前产品配置直接依赖 SDK 的 `components/`；不要在其中保留产品修改。
产品对 BT、IMAF 和 SDK 的其他修改全部放在
`smart-two-wheeler-cockpit/sdk_overrides/`。

## 配置与构建

在 SDK 根目录执行：

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
./smart-two-wheeler-cockpit/tools/build.sh
```

脚本先配置并编译 V0 裸机遥测核，再配置并编译 V1 LVGL 显示核。产物位于
SDK 的 `build/`：

```text
build/v219-v0/artifacts/g32s10_v0.bin
build/v219-final/artifacts/g32s10_v1.bin
build/v219-final/artifacts/spl_with_zero.bin
```

## SDK 覆盖机制

`sdk_overrides.cmake` 在 CMake 配置阶段替换源码、头文件和组件实现，并将
覆盖头文件放到 SDK 同名目录之前。`build_dual.sh` 在配置期间临时安装
`sdk_overrides/kconfig/` 中的 Kconfig 覆盖，退出或失败时恢复 SDK 文件。

## 烧录与首次检查

将 `build/v219-final/artifacts/spl_with_zero.bin` 烧录到 SFC NAND 后复位。
UART0 为 115200 8N1；成功时应看到：

```text
Dashboard: running 1024x600 touch=ready
V0 boot ok
source=V0
```

若出现 `underrun`、`LVGL I2D` 错误或 V0 `STALE`，保存串口日志和
`display_diag` 输出后再排查。
