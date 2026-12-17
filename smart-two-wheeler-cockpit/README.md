# Smart Two-Wheeler Cockpit

[English](README.en.md) | [SDK 接入指南](IMDE_INTEGRATION_GUIDE.md)

面向 G32S105 EVB 的智能两轮车数字仪表项目。仪表在 1024×600 MIPI DSI
屏幕上运行 LVGL 9，使用 ARGB8888 DIRECT 双缓冲、I2D 同步和 DPU 扫描输出，
并包含 V0 遥测模拟、真实数据接口、Bluetooth A2DP/AVRCP 音乐控制、MPU6050
转向检测、音效和可选 SD 卡资源。

## v0.9.0 预编译说明

本版本先提交源码、SPL、配置、文档和项目入口。整机固件需要与对应版本的
MCU-IMDE-SDK 一起构建；发布前请用 SDK 中的 `tools/imde/imde.py` 生成产物，
再将固件作为 GitHub Release 资产发布。

目标硬件：

| 项目 | 配置 |
|---|---|
| SoC / 开发板 | G32S10 / G32S105 EVB V1.1 |
| 屏幕 | FW070TFT-V40M12，1024×600 MIPI DSI，50 Hz |
| PSRAM | W958D6N，32 MiB，16 位 |
| 启动存储 | F35SQA001G SFC NAND |
| 可选存储 | FAT32 microSD |
| SDK | IMDE SDK G32S10，LVGL 9.5 |

## 功能

- 中央速度/功率仪表、数字仪表和指针动画。
- 速度、功率、电量、电压、续航、里程、峰值和胎压/胎温联动模拟。
- V0 遥测核与 V1 LVGL 显示核分离，真实数据接口留有独立入口。
- Bluetooth A2DP Sink、AVRCP 播放控制和曲目标题显示。
- MPU6050 软件 I2C 转向检测、转向灯音效和提示音。
- 可选 SD 卡背景、指针、字体和音频资源。
- 产品源码、SDK 覆盖层和上游组件修改相互隔离。

## 目录

```text
smart-two-wheeler-cockpit/
├── artifacts/                # 由构建流程生成的固件产物（不提交缓存）
├── config/                   # V0/V1 defconfig
├── cmake/                    # SDK 接入入口
├── docs/                     # 公开项目文档
├── platform/                 # DPU、面板、触摸、I2D 适配
├── project/Dashboard/        # LVGL 仪表与资源
├── sdk_overrides/            # 产品拥有的 SDK/组件覆盖
├── spl/                      # W958D6N SFC NAND 启动段
├── tools/                    # 构建与发布工具
├── CMakeLists.txt
├── Kconfig
├── imde-extension.json
└── build_dual.sh
```

## 构建

请先把项目目录放在 SDK 根目录，保持目录名为 `smart-two-wheeler-cockpit`：

```text
<SDK>/
├── smart-two-wheeler-cockpit/
├── code/
├── components/
└── tools/
```

然后从 SDK 根目录执行：

```sh
bash code/middleware/lvgl/get_lvgl_lib.sh lvgl9
./smart-two-wheeler-cockpit/tools/build.sh
```

Windows 可以执行：

```powershell
$env:PYTHONIOENCODING = "utf-8"
python smart-two-wheeler-cockpit/tools/build.py
```

脚本会依次生成 V0 遥测固件和 V1 显示固件。默认产物位于：

```text
build/v219-v0/artifacts/g32s10_v0.bin
build/v219-final/artifacts/g32s10_v1.bin
build/v219-final/artifacts/spl_with_zero.bin
```

烧录和开发细节见 [IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md)。

## 资源和许可证

除另有说明外，项目原创源代码、配置和文档采用 Apache-2.0 许可证。SDK、
厂商无线协议栈、字体、车辆图标、视觉参考和音频资源适用各自的许可证；
请阅读 [NOTICE](NOTICE)、[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)
以及资源目录中的 attribution 文件。公开分发前请确认用户提供资源的授权范围。
