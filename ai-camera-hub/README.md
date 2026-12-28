# AI Camera Hub

[简体中文](README.md) | [English](README.en.md)

G32S103 EVB 上的双摄像头 USB AI 相机。固件同时运行人物/手势识别和离线
TTS，通过 UVC 把带检测框的 MJPEG 画面发送给电脑。

## 功能

- SC035 MIPI 与 GC0308 DVP 双摄同时采集。
- 1120x640 NV12 拼接画布，UVC 描述符声明 MJPEG、30 fps；画面右上角叠加 `fps:xx` 统计。
- 人物区域检测和手势分类；OK 手势播放“欧克”，STOP 手势播放“似道蒲”。
- USB UVC 设备名为 `S10 AI CAM`，视频格式为 MJPEG 1120x640。
- 串口 Shell 提供 `cam`、`gesture` 和 `voice` 诊断命令。

## 目录

```text
ai-camera-hub/
├── artifacts/           # 可直接烧录的 Boot 固件和 data 分区镜像
├── src/                 # 应用和摄像头、手势、TTS、UVC 实现
├── include/             # 对外接口
├── config/              # defconfig 和 NAND 分区表
├── data/                # data.yaffs2 的源目录（/tts/*.bin）
├── cmake/               # SDK 接入说明
├── tools/               # Boot 镜像和分区打包工具
├── CMakeLists.txt
├── Kconfig
└── imde-extension.json
```

## 环境要求

- G32S10 SDK，包含 IMVF、TNPU、多目标检测、TTS、GC0308 和 SC035 驱动。
- G32S103 EVB V1.0。
- RISC-V 工具链由 SDK 的 IMDE 开发环境准备。
- Python 3.10+、CMake 和 Ninja；也可使用 SDK 自带的 IMDE 工具。

把本目录放到 SDK 根目录，保持名称为 `ai-camera-hub`：

```text
<SDK>/ai-camera-hub/
<SDK>/code/
<SDK>/components/
```

## 获取 SDK 与开发环境

本仓库包含 AI Camera Hub 应用代码、配置、TTS 运行时资源和预编译固件，
需要搭配君正官方的
[`MCU-IMDE-SDK`](https://github.com/ingenic-official/MCU-IMDE-SDK) 构建。
SDK 已包含 IMDE 开发环境，不需要单独安装。

## 硬件与板级

使用 SDK 的 G32S103 EVB V1.0 板级实现和
`code/bsp/g32s10/g32s103_evb/include/board_pins.h`。本仓库不复制或覆盖
SDK 的 `board_audio.c`、`board_pinmux.c`、`board_sfc.c`。

- CIM0 / CON2：SC035 MIPI，640x480 NV12，水平镜像。
- CIM1 / CON1：GC0308 DVP，640x480 NV12，逆时针旋转后放到画布右侧。
- 输出为 1120x640 MJPEG；摄像头电源使用 `BOARD_CAM_PWR_EN`，SC035 关断
  使用 `BOARD_CIM0_PWDN`。
- TTS 使用 SDK 的 PWMA 和 ICODEC 板级资源；CON3 可选补光灯使用 IRLED
  PB23 和 WLED PB26，高电平有效。
- UVC 使用 VID/PID `0x1d6b:0x0102`，Boot 镜像将 `Webcam gadget` 替换为
  `S10 AI CAM`。

## 构建

在 SDK 根目录执行：

Linux / macOS：

```sh
./ai-camera-hub/tools/build.sh
```

Windows：

```powershell
$env:PYTHONIOENCODING = "utf-8"
python ai-camera-hub/tools/build.py --configure
```

构建脚本使用 `config/G32S103_OpenGestureCam_defconfig`，选择 G32S103 EVB、
两路摄像头、IMVF、JPEG 编码、OSD、多目标检测、离线 TTS、UVC 和 YAFFS。
还需要 SDK 板级组件 `imde_bsp_g32s10_g32s103_evb_v1`。

手工调用 IMDE 时，`--extension` 必须指向本仓库的
`imde-extension.json`。如果工作副本来自其他目录，重新执行配置，使
`.imde/kconfig/extensions.Kconfig` 指向当前副本。

构建脚本把 CMake 的原始输出放在 `build/ai-camera-hub/artifacts/`，并在构建完成后
自动把正式发布物同步到 `ai-camera-hub/artifacts/`，同时生成 `SHA256SUMS.txt`：

```text
ai-camera-hub/artifacts/ai_camera_hub_boot.bin
ai-camera-hub/artifacts/data.yaffs2
ai-camera-hub/artifacts/nand_partitions.bin
ai-camera-hub/artifacts/g32s10_v1.elf
ai-camera-hub/artifacts/g32s10_v1.bin
ai-camera-hub/artifacts/g32s10_v1.map
ai-camera-hub/artifacts/SHA256SUMS.txt
```

`g32s10_v1_prelink.elf`、`g32s10_v1_prelink.map` 和 `spl_with_zero.bin`
属于中间构建产物，只保留在 `build/ai-camera-hub/artifacts/`，不进入发布目录。
`build.py` 和 `build.sh` 共用同一份发布清单；任一必需产物缺失时构建会失败。

`build.py`/`build.sh` 同时生成 Boot 与数据分区镜像：

| 分区 | 镜像 | 烧录地址 | 分区大小 |
| --- | --- | --- | --- |
| `uboot` | `ai_camera_hub_boot.bin` | `0x000000` | 8 MiB |
| `data` | `data.yaffs2` | `0x00800000` | 32 MiB |

`data.yaffs2` 使用 2048 字节页、带内标签的 YAFFS2，适配 EVB 上的
`FS35SQA001G` SPI NAND。烧录时两个分区都需要；只更新 Boot 不会补齐
`/data` 中的 TTS 资源。

`ai-camera-hub/artifacts/` 中的产物已纳入仓库发布目录，因此可以随源码一起
上传；对外提供固件时，
将 `ai_camera_hub_boot.bin`、`data.yaffs2` 和 `SHA256SUMS.txt` 作为同一个
Release 附件发布。

当前预编译产物的 SHA-256 为：

```text
55663af62c9d28fddc976e31fc06951477a8071a69f3abe6ec2b1ae000ca412d  ai_camera_hub_boot.bin
c049763351d30d18e9d6644a9bba145b7a6f0e6b003d788870a67a367965b8e3  data.yaffs2
```

## `/data` 资源

以下 TTS 文件需要放入设备 `/data`：

```text
/data/tts/tts_model.bin
/data/tts/tts_resource.bin
```

SDK 中的候选源文件位于：

```text
components/algorithm/g32s10/TNPU/tts/model_zoo/multi_voice/tts_model.bin
components/algorithm/g32s10/TNPU/tts/model_zoo/multi_voice/tts_resource.bin
```

固件在运行时读取这些文件，不将其嵌入 Boot 镜像。合并检测模型由 CMake
从 SDK 的
`components/algorithm/g32s10/TNPU/multi_obj_det/model/s10_multi_person_ges_reid.mgk`
编入固件，不需要复制到 `/data`。

仓库的 `data/tts/` 就是从 SDK 的 `model_zoo/multi_voice` 复制的运行时
资源。`tools/build.py` 和 `tools/build.sh` 会把它重新打包成
`ai-camera-hub/artifacts/data.yaffs2`。若只更新资源，可以单独重建：

```powershell
python tools/imde/imde.py fs build --type yaffs2 `
  --source ai-camera-hub/data `
  --output ai-camera-hub/artifacts/data.yaffs2 `
  --page-size 2048 --force
```

镜像生成后必须检查结构：

```powershell
python tools/imde/imde.py fs inspect `
  ai-camera-hub/artifacts/data.yaffs2 --type yaffs2 `
  --page-size 2048 --json
```

`/data/ai/ok_w640_h480_5.nv12` 仅用于离线 `gesture image` 诊断，正常使用
UVC 和实时识别时不需要。`data/tts/*.bin` 与预编译固件已按项目负责人确认
允许随仓库提交；对外发布时仍应在 GitHub Release 中记录版本、SHA-256 和
对应 SDK 版本。

## 串口命令

```text
cam start
cam stop
cam status
cam preview-on
cam preview-off
gesture test
gesture test ok
gesture test stop
gesture image [path] [--confirm]
gesture config
gesture set <confirmations> <accumulate_ms> <cooldown_ms>
gesture status
voice <text...>
```

`gesture config` 查看当前触发参数；`gesture set` 可在不重新编译的情况下调整
确认次数（1..5）、累积窗口（100..3000ms）和冷却时间（0..10000ms）。默认值为
1 次确认、100ms 累积窗口、0ms 冷却（最快响应档）。

`cam status` 的 `frames` 持续增长，才表示主机已经真正开始接收视频；
`PREVIEW` 模式下 `frames` 只表示 JPEG 编码帧数，不代表主机收到视频。
状态中的 `fps` 是最近 3 秒窗口的输出循环帧率（在 JPEG 编码前更新），不是描述符声明值。

## 验证条件

- 构建无错误，生成 8 MiB `ai_camera_hub_boot.bin`。
- `ai-camera-hub/artifacts/SHA256SUMS.txt` 与同目录文件一致。
- 电脑摄像头列表出现 `S10 AI CAM`。
- 画面为左右双摄拼接、带人物/手势框。
- `cam status` 显示流状态、`fps` 与帧计数持续增长。
- OK 和 STOP 手势分别触发对应语音。

## 许可证

除另有说明外，本仓库中包含的原创源代码、配置和文档均按 Apache-2.0 许可
协议发布。第三方组件仍受其各自许可证约束。`data/tts/` 中的 TTS 模型和
语音资源以及编入固件的检测模型不属于 Apache-2.0 授权范围。详情见
[NOTICE](NOTICE) 和 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
