# AI Camera Hub 数据流与控制流学习指南

> 面向第一次接触这个项目的读者。本文以当前源码和现有构建产物为依据，重点解释“谁启动谁、数据怎么走、在哪里排队、谁在等谁、出错后会怎样”。
>
> 分析日期：2026-12-24  
> 分析基线：`ai-camera-hub/` 最新工作副本（相对 SDK 根目录），SDK 根仓库提交 `126d32bdd2d7d9a9bc1d66f7710ae755d6ca4d0f`。  
> 证据范围：当前源码、配置、CMake/Ninja 构建图、现有 `build/ai-camera-hub/artifacts/` 以及同步到 `ai-camera-hub/artifacts/` 的发布产物。没有把固件烧到板子上，也没有实测摄像头、USB 主机或扬声器，因此涉及硬件实际帧率和声音效果的结论会明确标为“静态推断”或“未实测”。

## 0. 先记住一句话

这个固件是一台“带 AI 识别的 USB 摄像头”：

1. 板子同时采集两路摄像头画面；
2. 把两路画面拼成一张 1120×640 的 NV12 大画布；
3. 在画布上叠加人物框和手势框，再压成 JPEG；
4. 通过 USB UVC 把 MJPEG 视频发给电脑，电脑看到名为 `S10 AI CAM` 的摄像头；
5. 同时，另一条后台任务拿其中一路原始画面做人形/手势识别，识别到 OK 或 STOP 后用离线 TTS 通过扬声器说话。

不要一开始就按文件名字逐个读。先记住下面的“工厂流水线”：

```text
构建阶段
  defconfig + SDK_APP_DIR
        |
        +--> 5 个应用 C 文件 + 检测模型 --> 应用固件
        |                                      |
        |                                      +--> SPL + 应用 --> ai_camera_hub_boot.bin（Boot 分区）
        |
        +--> ai-camera-hub/data/tts/*.bin --> data.yaffs2（Data 分区）

启动阶段
  复位
    -> SPL
    -> core_v1_init()
    -> 初始化驱动/文件系统/Shell
    -> 创建 main 线程并启动 FreeRTOS
    -> 应用 main()
         |
         +--> 挂载 /data
         +--> ogc_uvc_start(DUAL)
         |      |
         |      +--> 启动 gesture-app 线程，等它准备好
         |      +--> 创建 uvc-app 线程
         |
         +--> 主线程循环（实际为空轮询 + 睡眠）

运行时
  SC035 (CIM0, MIPI) ----\
                          +--> IMVF 两路摄像头线程 --> 帧回调
  GC0308 (CIM1, DVP) ----/                            |
                                                     +--> 左侧镜像 + 右侧旋转 --> 1120×640 画布
                                                     |                              |
                                                     |                              +--> 叠加 AI 框
                                                     |                              +--> 叠加 fps 统计
                                                     |                              +--> JPEG 编码
                                                     |                              +--> USB UVC --> 电脑
                                                     |
                                                     +--> SC035 原始帧复制给 gesture-app
                                                                                    |
                                                                           人物检测
                                                                              |
                                                                           手势分类
                                                                              |
                                                                    去抖/冷却/叠框
                                                                              |
                                                                         TTS --> PWMA 扬声器
```

## 1. 读这份代码前只需要懂的 6 个词

### 1.1 任务/线程

C 程序平时是“一条路走到底”。这个项目里有多个任务在 FreeRTOS 调度下轮流运行，看起来像同时在干活。你可以把它们想成工厂里的几个工人：

- `main` 线程：开机、挂载、启动服务，然后进入循环；
- `uvc-app` 线程：负责拼画面、画框、压 JPEG、发 USB；
- `gesture-app` 线程：负责人形/手势识别、TTS 发声；
- IMVF 摄像头线程：每路摄像头一个，负责从驱动取原始帧并发布给订阅者；
- Shell 任务：从串口读命令，执行 `cam`、`gesture`、`voice`；
- USB 回调：电脑插入、选择格式、开始/停止视频时，由 USB 栈调用。

主线程的循环里调用的 `ogc_uvc_poll()` 和 `ogc_gesture_poll()` 都是空函数（`ai-camera-hub/src/ogc_uvc_service.c:1246`、`ai-camera-hub/src/ogc_gesture_service.c:1781`）。所以**不要把 `main()` 里的循环当成数据主循环**，真正的数据流在两个后台线程和 IMVF 回调里。

### 1.2 回调

回调就是“先把函数地址交给框架，等事件发生时框架反过来调用你”。

本项目的关键回调有三个：

- `ogc_uvc_frame_cb()`：IMVF 有新摄像头帧时调用；
- USB 的 `connect_cb` / `format_cb` / `stream_cb`：电脑连接、选格式、开关视频流时调用；
- UVC 的 `buffer_complete()`：一帧 JPEG 通过 USB 发送完成时调用。

### 1.3 互斥锁和临界区

两个线程可能同时改同一块内存。互斥锁就是“同一时间只允许一个工人进这个房间”；临界区是更短的“关中断/关调度，快速改完马上退出”。

本项目最重要的两把锁：

- `s_canvas_mutex`：保护 1120×640 的大画布；
- `s_frame_mutex`：保护交给 AI 的“最新一帧”缓冲区。

### 1.4 NV12

NV12 是一种未压缩的图像格式：

- 前面一大块是亮度 Y；
- 后面一大块是交错的色度 UV；
- 640×480 NV12 的大小是 `640 × 480 × 3 / 2 = 460800` 字节；
- 1120×640 NV12 的大小是 `1120 × 640 × 3 / 2 = 1075200` 字节。

摄像头原始帧、AI 输入、拼接画布都使用 NV12；最后通过 USB 发出去的是 JPEG 压缩帧。

### 1.5 MJPEG / UVC

- MJPEG：把每一帧画面单独压成 JPEG，连续发很多张 JPEG，就是 MJPEG 视频；
- UVC：USB Video Class，USB 摄像头标准。板子通过 UVC 把自己的视频“伪装”成电脑上的摄像头；
- 本项目的 USB 设备描述里声明 MJPEG、1120×640、30 fps（`ai-camera-hub/src/ogc_uvc_service.c:35` 到 `:43`、`:150` 到 `:152`、`:352` 到 `:366`）。

### 1.6 IMVF、TNPU、TTS

- IMVF：SDK 的图像/视频框架，负责创建摄像头图、订阅帧、发布帧；
- TNPU：板子上的 AI 加速单元，负责跑人物/手势模型；
- TTS：Text To Speech，把文字变成语音。这里是离线 TTS，不依赖云端。

## 2. 构建和烧录：代码是怎样变成设备里的东西的

### 2.1 构建入口

`ai-camera-hub/tools/build.py` 是 Windows 下的构建脚本。它的主流程是：

1. 用 `imde-extension.json` 指向 `ai-camera-hub` 扩展；
2. 执行 `use-defconfig ai-camera-hub/config/G32S103_OpenGestureCam_defconfig`；
3. 以 `SDK_APP_DIR=ai-camera-hub` 配置 CMake；
4. 构建固件；
5. 把 `ai-camera-hub/data` 打成 YAFFS2 数据镜像 `data.yaffs2`。
6. 把 CMake 产物和 `data.yaffs2` 同步到 `ai-camera-hub/artifacts/`，并生成 `SHA256SUMS.txt`。

对应源码：`ai-camera-hub/tools/build.py:93` 到 `:154`。

### 2.2 SDK 如何选中这个应用

根 SDK 的 `main/core_v1/CMakeLists.txt` 在发现 `SDK_APP_DIR` 后，会包含应用自己的 `CMakeLists.txt`，否则才编译默认的空 `main/core_v1/main.c`（SDK 文件 `main/core_v1/CMakeLists.txt`）。

应用自己的 CMake 做了四件事：

- 确认板子、IMVF、JPEG、OSD、两路摄像头驱动、多目标检测和 TTS 都被选中；
- 把 `main.c`、`ogc_camera.c`、`ogc_fill_light.c`、`ogc_gesture_service.c`、`ogc_uvc_service.c` 加入固件（`ai-camera-hub/CMakeLists.txt:28` 到 `:33`）；
- 把合并检测模型路径作为编译宏 `OGC_COMBINED_MODEL_MGK` 传进去（`:43` 到 `:58`）；
- 生成 NAND 分区表并打包 Boot 镜像（`:60` 到 `:105`）。

### 2.3 配置文件决定了哪些代码真的会被编进去

`ai-camera-hub/config/G32S103_OpenGestureCam_defconfig` 里关键开关包括：

| 配置 | 含义 | 影响 |
| --- | --- | --- |
| `CONFIG_BOARD_G32S103_EVB=y` | 选择 G32S103 EVB 板级 | 摄像头电源、I2C、音频引脚使用 EVB 定义 |
| `CONFIG_IMVF=y` | 启用图像框架 | 摄像头图、订阅、帧发布存在 |
| `CONFIG_IMVF_ENABLE_CAMERA/JPEGE/OSD=y` | 启用相机/JPEG/OSD | 没有它们 UVC 应用会编译失败 |
| `CONFIG_DEVICE_SENSOR_SC035_MIPI=y` | SC035 MIPI 驱动 | CIM0 左路摄像头 |
| `CONFIG_DEVICE_SENSOR_GC0308_DVP=y` | GC0308 DVP 驱动 | CIM1 右路摄像头 |
| `CONFIG_COMPONENT_ALGORITHM_MULTI_OBJ=y` | 多目标检测组件 | 人物/手势识别 |
| `CONFIG_COMPONENT_ALGORITHM_TTS=y` | 离线 TTS 组件 | 语音合成 |
| `CONFIG_MIDDLEWARE_AUDIO_*` | 音频流/适配器 | PWMA 播放 |
| `CONFIG_USB_GADGET_UVC=y` | USB UVC 设备 | 电脑识别为摄像头 |
| `CONFIG_AI_CAMERA_HUB=y` | 本应用开关 | 让应用 CMake 真正加入源文件 |

### 2.4 产物关系

构建脚本在 CMake 的 `build/ai-camera-hub/artifacts/` 输出后，会同步到 `ai-camera-hub/artifacts/`。当前发布目录中的产物如下：

| 文件 | 当前大小 | 作用 |
| --- | ---: | --- |
| `g32s10_v1.elf` | 5,749,488 | 带符号的应用固件，调试用 |
| `g32s10_v1.bin` | 1,590,396 | 应用二进制 payload |
| `g32s10_v1.map` | 1,650,802 | 链接映射文件 |
| `g32s10_v1_prelink.elf` | 5,337,804 | prelink 阶段 ELF |
| `g32s10_v1_prelink.map` | 1,653,267 | prelink 阶段 map |
| `spl_with_zero.bin` | 1,623,164 | SPL + 应用 payload 的中间镜像 |
| `ai_camera_hub_boot.bin` | 8,388,608（8 MiB） | 最终 Boot 镜像，烧到 `uboot` 分区 |
| `nand_partitions.bin` | 104 | 分区表 |
| `data.yaffs2` | 5,199,872 | TTS 资源文件系统，烧到 `data` 分区 |
| `SHA256SUMS.txt` | 499 | 发布产物校验值 |

分区布局来自 `ai-camera-hub/config/nand_partitions.cfg`：

| 分区 | 偏移 | 大小 |
| --- | ---: | ---: |
| `uboot` | `0x000000` | 8 MiB |
| `data` | `0x00800000` | 32 MiB |

`package_nand_boot.py` 做三件具体的事（`ai-camera-hub/tools/package_nand_boot.py:22`）：

1. 把 `spl_with_zero.bin` 复制到 8 MiB 大小；
2. 在镜像里查找字符串 `Webcam gadget`，替换为 `S10 AI CAM`（`:43` 到 `:52`）；
3. 把 `nand_partitions.bin` 写到 `--parameter-offset` 指定的 `0x7000` 位置（`:54` 到 `:59`）。

所以电脑看到的名字 `S10 AI CAM` 不是在 C 代码里运行时改的，而是**打包 Boot 镜像时替换了固件里的 USB 产品字符串**。

### 2.5 哪些东西在 Boot，哪些东西在 Data

| 资源 | 位置 | 原因 |
| --- | --- | --- |
| 应用代码 | Boot 镜像里的 `g32s10_v1.bin` | 程序必须能直接运行 |
| 合并检测模型 `s10_multi_person_ges_reid.mgk` | 编译进 Boot 的只读数据段 | 通过 `IM_INCBIN` 嵌入（`ogc_gesture_service.c:56` 到 `:58`） |
| `tts_model.bin`、`tts_resource.bin` | Data 分区 `/data/tts/` | 运行时由文件系统读取 |
| `data.yaffs2` | Data 分区 | 需要和 Boot 一起烧录，不能只更新 Boot |

## 3. 开机之后：控制流从哪开始

### 3.1 SDK 启动链

FreeRTOS 启动前，SDK 的 `core_v1_init()` 先做早期初始化、驱动初始化、文件系统初始化和 Shell 初始化，然后创建名为 `main` 的线程，最后启动调度器（SDK 文件 `main/core_v1/init.c:172`、`:179`、`:215`、`:227`）。  

`main` 线程入口只是调用应用的 `main()`（SDK 文件 `main/core_v1/init.c:172` 到 `:177`）。这解释了两个现象：

- 应用 `main()` 不是最早运行的代码，前面已经有 SDK 初始化；
- 应用 `main()` 是一个 FreeRTOS 任务，不是裸机主循环。

### 3.2 串口 Shell 命令如何注册

Shell 初始化时会调用一个弱符号钩子 `im_shell_custom_commands_register()`（SDK 文件 `code/middleware/shell/im_shell_cmd.c:573`）。应用在 `main.c` 里提供了强实现，注册三个命令：

- `cam`
- `gesture`
- `voice`

对应源码：`ai-camera-hub/src/main.c:253` 到 `:266`。

### 3.3 应用 `main()` 的顺序

`ai-camera-hub/src/main.c:269` 的 `main()` 按下面顺序执行：

1. `arch_enable_fpu()`：打开浮点单元；
2. `file_system_init()`：初始化文件系统；
3. `ai_camera_data_mount()`：尝试挂载 `/data`；
4. `ai_camera_start()`：调用 `ogc_uvc_start(OGC_UVC_MODE_DUAL)`；
5. 进入无限循环：调用两个空 `poll()`，然后睡 1000 ms。

`ai_camera_data_mount()` 的逻辑在 `main.c:27`：

- 先 `stat("/data/tts/tts_model.bin")`；
- 如果文件存在，直接认为 `/data` 已就绪；
- 否则创建 `/data` 挂载点，再执行 `dfs_mount("data", "/data", "yaffs", ...)`；
- 如果挂载失败，只打印 warning，不阻止后面启动摄像头。

这意味着：**没有 `/data` 时，视频仍可能工作，但 TTS 初始化会失败，语音功能会降级。**

## 4. 启动阶段：`ogc_uvc_start(DUAL)` 做了什么

这一部分是控制流的“总开关”。对应源码：`ai-camera-hub/src/ogc_uvc_service.c:1128`。

### 4.1 先配置双摄布局

`ogc_uvc_configure_mode(DUAL)`（`:209`）设置：

- 输出画布：1120×640；
- 槽位 0：SC035，摄像头索引 CIM0；
- 槽位 1：GC0308，摄像头索引 CIM1；
- 槽位 0 放在画布 `(0, 40)`，变换为水平镜像；
- 槽位 1 放在画布 `(640, 0)`，由 IMVF I2D 旋转为 480×640（代码使用 `IM_VF_ROT_270`，日志和 README 中称为逆时针旋转 90°）；
- 两个摄像头都保持 640×480 原始采集。

为什么要这样摆：

```text
输出画布 1120×640（NV12）

左半边 x=0..639               右半边 x=640..1119
+-------------------------+   +------------------+
|  (上方留 40 行空白)      |   |                  |
|  SC035 640×480 水平镜像  |   | GC0308 640×480   |
|  放在 y=40              |   | 逆时针旋转后      |
|                         |   | 变成 480×640     |
|  (下方留 40 行空白)      |   |                  |
+-------------------------+   +------------------+
```

SC035 原本是 640×480，而画布高 640，所以垂直居中，上下各留 40 行；GC0308 旋转后正好是 480×640，放在右侧。

### 4.2 先初始化 gesture-app 和 TTS，再启动视频流水线

在 DUAL 模式下，`ogc_uvc_start()` 会先：

1. `ogc_gesture_start_with_tts()`：创建 `gesture-app` 线程并请求初始化 TTS；
2. `ogc_gesture_wait_tts_ready(15000)`：最多等 15 秒，直到 TTS 初始化流程结束（成功或降级）；
3. `ogc_gesture_wait_ready(10000)`：最多再等 10 秒，直到手势线程进入 `WAIT_FRAME`、`RUNNING` 或 `SPEAKING` 状态。

这样做的一个明确理由是：先让 AI 模型和音频大块内存分配好，再去让 IMVF 分配摄像头帧，减少堆碎片（源码注释在 `ogc_uvc_service.c:1154` 到 `:1160`）。

但要注意实际顺序：

- `gesture-app` 启动后会先初始化 TNPU、音频流、两个模型接口；
- 它进入 `WAIT_FRAME` 后，`wait_ready()` 就会返回；
- **TTS 在 IMVF 启动前完成初始化**：`ogc_gesture_start_with_tts()` 预先设置请求，`ogc_gesture_wait_tts_ready()` 等待工作区、模型和固定语音缓存就绪，之后才分配 IMVF/I2D 缓冲和启动摄像头。

这样可确保大块 TTS workspace 与模型副本先占用堆空间，避免后分配的 I2D 池、摄像头帧导致 vocoder 子模块初始化失败。

### 4.3 再分配 UVC 缓冲区和 USB Gadget

`ogc_uvc_start()` 后续做：

1. `ogc_uvc_allocate_buffers()`：让 `s_canvas` 指向静态画布内存，`s_jpeg_buffer` 指向静态 JPEG 缓冲；
2. `ogc_uvc_usb_init(DUAL)`：
   - `usb_core_init()`；
   - 填写 MJPEG、1120×640、30 fps 的格式配置；
   - 调用 `gadget_uvc_init()`，传入 VID/PID `0x1d6b:0x0102` 和三个 USB 回调；
3. 创建 `uvc-app` 线程，栈大小 12 KiB（`:1191`）。

### 4.4 `uvc-app` 线程打开摄像头和 IMVF 图

`ogc_uvc_worker()` 在 `ogc_uvc_service.c:1039`：

1. 设置初始状态；
2. `ogc_uvc_open_all()`：
   - 把画布填成黑色；
   - 对每个激活槽位调用 `ogc_camera_register()`；
   - 初始化 JPEG 编码器；
   - 创建 IMVF 图，配置两路 640×480 NV12、30 fps 摄像头流；
   - 给每个槽位订阅 `ogc_uvc_frame_cb`；
   - `im_vf_graph_start()` 启动摄像头采集线程；
3. 进入循环，等待电脑开始视频流。

`ogc_camera_register()` 在 `ai-camera-hub/src/ogc_camera.c:200`：

- CIM0 使用 `sc035_mipi_get_sensor_ops()`；
- CIM1 使用 `gc0308_dvp_get_sensor_ops()`；
- 通过 I2C1 注册两个传感器设备，配置摄像头电源、复位、待机和 24 MHz MCLK；
- 最后调用 `camera_register_device()` 把传感器注册到 SDK 摄像头层。

## 5. 主线 A：摄像头画面怎样到电脑

这是最直观的数据流，可以拆成 6 个组块。

### 5.1 组块 1：摄像头线程拿到原始帧

IMVF 启动后，每个摄像头对应一个 `im_vf_camera_thread`（SDK 文件 `components/imvf/src/camera/im_vf_camera.c`）。它从摄像头驱动取到原始帧后：

- 填好 `im_vf_frame_t`；
- 设置 `camera_id`、`frame_type = IM_VF_FRAME_CAM_RAW`；
- 设置 640×480、NV12、stride 和 Y/UV 虚拟地址；
- 调用 `im_vf_push_camera_frame()` 发布到 IMVF 图。

### 5.2 组块 2：IMVF 订阅者决定是否把帧交给回调

应用通过 `im_vf_subscribe()` 注册了两个订阅者（`ogc_uvc_service.c:515` 到 `:543`）：

```c
cfg.stream_id = slot->stream_id;
cfg.frame_type = slot->i2d_rotated ?
                 IM_VF_FRAME_I2D : IM_VF_FRAME_CAM_RAW;
cfg.delivery = IM_VF_DELIVERY_REF_SHORT;
cfg.target_fps = 0U;
cfg.frame_cb = ogc_uvc_frame_cb;
```

IMVF 的 `im_vf_subscriber_due()` 用 `target_fps` 判断这次帧是否到时间交付；当 `target_fps == 0` 时不过滤，直接交付（SDK 文件 `components/imvf/src/core/im_vf_subscriber.c:3` 到 `:18`）。`IM_VF_DELIVERY_REF_SHORT` 会短暂持有帧引用后调用回调，回调必须尽快返回（`im_vf_subscriber.c:77` 到 `:92`）。

当前代码的关键点是：

- 订阅在主机打开视频流之前创建，因此代码固定使用 `cfg.target_fps = 0U`；
- IMVF 不再按空闲帧率节流，摄像头帧会持续交付给回调；
- 回调自己根据 `s_accept_frames`、`s_stream_on`、`s_preview_mode` 决定是否拼图，并在 `ogc_uvc_frame_cb()` 内对 SC035 帧做 AI 输入节流；
- 摄像头流本身按 `stream->camera.fps = UVC_FPS`（30 fps）采集，所以之前“常规启动只有 5 fps”的静态结论已经不成立。

> UVC 描述符声明 30 fps，IMVF 摄像头和订阅也不再按 5 fps 节流。但最终实际输出帧率仍取决于双路同步、JPEG 编码、USB 传输和主机拉流速度，必须以上板测量或 `cam status` 的 `fps` 字段为准。

### 5.3 组块 3：帧回调把两路画面拼到同一张画布

`ogc_uvc_frame_cb()` 在 `ogc_uvc_service.c:371`：

1. 检查 `slot`、`frame`、Y/UV 地址是否有效；
2. 检查摄像头 ID、NV12 格式、640×480 尺寸、stride 是否匹配；
3. 如果 `s_accept_frames` 为假，直接返回；
4. 获取 `s_canvas_mutex`；
5. 调用 `ogc_uvc_blit_image()` 把当前帧写入画布；
6. 对 SC035（CIM0）原始帧，按计数节流后调用 `ogc_gesture_submit_frame(frame)`；
7. `slot->generation++`，标记 `layout_valid = true`；
8. 释放 `s_canvas_mutex`，唤醒 `uvc-app` 线程。

`ogc_uvc_blit_image()` 在 `ogc_uvc_service.c:660`，`ogc_uvc_blit_mirrored()` 在 `:699`：

- SC035 槽位使用 `UVC_TRANSFORM_MIRROR_H`，由 `ogc_uvc_blit_mirrored()` 对 Y 和 UV 行做水平镜像；
- GC0308 槽位在 IMVF 图中开启 I2D 旋转（`stream->i2d.rotation = IM_VF_ROT_270`），帧到达回调时已经是 480×640 的 `IM_VF_FRAME_I2D`，`ogc_uvc_blit_image()` 直接拷贝 Y 和 UV；
- 如果未开启 I2D，`ogc_uvc_blit_image()` 仍按原始尺寸直接拷贝，但当前 DUAL 配置会为 GC0308 开启 I2D。

画布里的坐标关系：

- SC035 原始坐标 `(x, y)` 写到画布 `(x, y + 40)`，再水平镜像；
- GC0308 原始 640×480 旋转后成为 480×640，写到画布 `(640 + x', y')`；
- 画布是 `1120 × 640`，`s_canvas` 指向静态内存，JPEG 缓冲也是静态内存（`ogc_uvc_service.c:111` 到 `:114`）。

### 5.4 组块 4：UVC 工作线程等待“两路都更新”

`uvc-app` 在 `ogc_uvc_worker()` 的循环里调用 `ogc_uvc_compose_and_send()`（`ogc_uvc_service.c:973`）。它先调用 `ogc_uvc_compose_round()`（`:732`）：

- 加锁 `s_canvas_mutex`；
- 遍历两个激活槽位；
- 每个槽位的 `generation` 和 `consumed_generation` 比较；
- 只有两个槽位都有新帧时，才把两个 `consumed_generation` 更新到当前 `generation`；
- 返回 `s_active_slots`；否则返回 0。

因此双摄不是“哪路来就发哪路”，而是**两路都准备好才发一帧拼接画面**。如果某一路掉帧，整个拼接输出会等待。

### 5.5 组块 5：叠加框、JPEG 编码

`ogc_uvc_compose_and_send()` 取得两路新帧后：

1. 再加一次 `s_canvas_mutex`；
2. 调用 `ogc_uvc_draw_gesture_overlay()`；
3. 调用 `ogc_uvc_encode_jpeg()`；
4. 释放锁。

`ogc_uvc_draw_gesture_overlay()`（`ogc_uvc_service.c:796`）：

- 从 `s_overlay` 取一份手势结果快照；
- 如果关闭了叠加、没有激活槽位、布局无效，或第一个激活槽位不是 CIM0，就不画；
- 人物框用绿色，2 像素线宽；
- 手势框用红色，3 像素线宽；
- 调用 `im_vf_osd_draw_box()` 在画布上画框。

注意：AI 返回的框坐标是 **SC035 原始 640×480 坐标系**；左侧 SC035 画面在显示时做了水平镜像，所以 `ogc_uvc_draw_one_box()` 会把 `x` 坐标翻转后再偏移到画布（`:760` 到 `:791`）。右侧 GC0308 不画 AI 框。

此外，当前 `ogc_uvc_compose_and_send()` 会在叠加手势框之后调用 `ogc_uvc_update_fps()` 和 `ogc_uvc_draw_fps_overlay()`，在画布右上角绘制 `fps:xx` 字样。`fps` 值来自最近 3 秒窗口的拼接输出循环统计（在 JPEG 编码前更新），也会通过 `cam status` 打印；因此画面右上角的 `fps:xx` 是实测输出循环帧率，不是 UVC 描述符里的 30 fps 常量。

`ogc_uvc_encode_jpeg()`（`:948`）使用 `im_vf_jpege_encode_frame()`，QP 固定为 30，输出缓冲 384 KiB。

### 5.6 组块 6：USB 发送和完成回调

如果是预览模式（`s_preview_mode == true`），编码后只增加 `s_frames` 并打印日志，不通过 USB 发送（`:1007` 到 `:1012`）。

正常 UVC 模式下：

1. `flush_dcache_force()` 刷新 JPEG 缓冲的 D-Cache，保证 USB 控制器读到最新数据；
2. 填写 `struct uvc_buffer`：指向 `s_jpeg_buffer`，设置长度、完成回调 `ogc_uvc_buffer_complete`、时间戳；
3. 设置 `s_buffer_busy = true`；
4. 调用 `gadget_uvc_write(&s_uvc_buffer, 1U, UINT32_MAX)`；
5. 等待 `s_buffer_busy` 清零，最长等待 2 秒（`UVC_TX_TIMEOUT_MS`）。

USB 栈一侧：

- `gadget_uvc_write()` 把 buffer 放进 UVC 视频队列（SDK 文件 `code/middleware/usb/gadget/uvc_uac1/f_uvc.c`）；
- UVC 视频编码器按 USB 请求把 JPEG 拆开发送；
- 当 `buf->bytesused == buf->length` 时，标记 `UVC_BUF_STATE_DONE`，调用 `buf->complete(buf)`（SDK 文件 `code/middleware/usb/gadget/uvc_uac1/uvc_video.c`）；
- 应用回调 `ogc_uvc_buffer_complete()` 只有在状态为 DONE 时才 `s_frames++`，然后清除 `s_buffer_busy` 并唤醒工作线程（`ogc_uvc_service.c:316` 到 `:329`）。

所以 `cam status` 里的 `frames` 含义是：

- 正常 UVC 模式：成功完成 USB 传输的帧数；
- 预览模式：完成 JPEG 编码的预览帧数（不是主机接收帧数）。

### 5.7 主机侧控制回调

电脑侧通过 USB 控制传输影响设备状态：

| USB 回调 | 触发时机 | 代码行为 |
| --- | --- | --- |
| `ogc_uvc_connect_cb` | USB 连接/断开 | 更新 `s_connected`；断开时清 `s_stream_on`；唤醒工作线程 |
| `ogc_uvc_format_cb` | 主机协商格式 | 只接受 MJPEG、1120×640；否则状态置 ERROR |
| `ogc_uvc_stream_cb` | 主机开/关视频流 | 更新 `s_stream_on`；唤醒工作线程 |

对应源码：`ogc_uvc_service.c:270`、`:283`、`:305`。

工作线程只有在 `s_stream_on` 为真且格式有效（或处于 preview 模式）时才执行拼接/发送；否则进入 `WAIT_USB` 并每 20 ms 轮询（`:1071` 到 `:1085`）。

## 6. 主线 B：SC035 画面怎样变成人物/手势识别和语音

这条线与主线 A 共用 SC035 摄像头，但用的是**未镜像、未旋转、未拼接的原始 640×480 NV12 帧**。

### 6.1 组块 1：谁把帧交给 AI

在 `ogc_uvc_frame_cb()` 里，只有满足下面条件才提交给手势服务：

```c
frame->frame_type == IM_VF_FRAME_CAM_RAW &&
slot->camera_index == OGC_CAMERA_INDEX_CIM0
```

并且还要经过计数节流：

- 代码固定使用 `UVC_GESTURE_SUBMIT_EVERY_FRAMES = 2U`；
- 因此每 2 个 SC035 回调提交一次 AI 输入；
- 按 30 fps 摄像头回调计算，AI 输入约为 15 Hz；这个节流不再区分流开/空闲。

对应源码：`ogc_uvc_service.c:50` 到 `:52`、`:430` 到 `:447`。

`ogc_gesture_submit_frame()` 在 `ai-camera-hub/src/ogc_gesture_service.c:1606`：

1. 检查帧类型、NV12、640×480、stride、Y/UV 地址；
2. 计算 UV 偏移并确认数据范围；
3. 打开 FPU 上下文保存（`CONFIG_SAVE_FPU_CONTEXT`）；
4. 获取 `s_frame_mutex`；
5. 用 `im_vf_img_copy_payload()` 把 460800 字节复制到 `s_pending_frame`；
6. 记录时间戳和递增序号；
7. 释放锁并返回。

注意：回调里调用 `submit_frame` 时，外层还持有 `s_canvas_mutex`；`submit_frame` 内部再拿 `s_frame_mutex`。锁顺序是 `canvas -> frame`。

### 6.2 组块 2：双缓冲“最新帧”机制

手势服务有两块静态缓冲区（`ogc_gesture_service.c:151` 到 `:152`）：

- `s_pending_frame`：摄像头回调写入的“最新帧”；
- `s_work_frame`：手势线程正在处理的“工作帧”。

工作线程每轮（`:1455` 到 `:1473`）：

- 拿 `s_frame_mutex`；
- 比较 `s_pending_sequence` 和 `s_work_sequence`；
- 如果有新帧，交换两个指针，并把工作序号、时间戳更新；
- 释放锁。

效果：

- 摄像头可以一直覆盖“最新帧”；
- AI 处理慢时，中间帧会丢失，但不会排队积压；
- 线程总是拿最新可用帧，而不是处理一堆过期帧。

没有新帧时，线程进入 `WAIT_FRAME`，等待 `submit_frame()` 唤醒（`:1475` 到 `:1485`），避免空转占满 CPU。

### 6.3 组块 3：手势线程初始化

`ogc_gesture_worker()` 在 `ogc_gesture_service.c:1178`：

1. 清零统计状态；
2. 启用 FPU 和 Ingenic AIE 向量扩展；
3. `tnpu_init()`；
4. `ogc_gesture_audio_open()`：
   - `audio_init()`；
   - 获取 `pwma-playback` 设备；
   - 打开 16 kHz、16 bit、单声道音频流；
   - 环形缓冲 160×100 帧，启动预填充 320 帧；
5. 加载两个模型接口：
   - `personDet`，`det_size = 320`，`reid_topk = 3`；
   - `gestureDet`，`det_size = 160`，`reid_topk = 0`；
6. 发布空 overlay，状态变成 `WAIT_FRAME`；
7. 如果启动时请求了 TTS，则进入 `LOADING_TTS`，执行 `ogc_gesture_tts_init()`，成功后生成固定语音缓存，失败则设置 `s_tts_enabled = false`；
8. 完成 TTS 初始化（成功或降级）后，状态回到 `WAIT_FRAME`，等待 UVC 图送帧。

两个模型接口都从同一个嵌入的合并模型 `s10_multi_person_ges_reid.mgk` 创建（`ogc_gesture_service.c:965` 到 `:1028`），模型路径通过 `IM_INCBIN` 编进固件。

### 6.4 组块 4：每帧识别流程

工作线程拿到一帧后（`ogc_gesture_service.c:1487` 到 `:1572`）：

1. 构造 `IVSFrame`：640×480、NV12、`data = s_work_frame`、时间戳来自 UVC 帧；
2. 运行人物检测 `ogc_gesture_run_person()`：
   - `preProcessSync`；
   - `processAsync`；
   - `getResult`；
   - 读取 `headperson_count`；
   - `ogc_gesture_select_person_rois()` 选出最多 3 个人物框，按面积从大到小排序；
   - 释放结果 `releaseResult`；
3. 如果没有人物或人物检测失败：
   - 把当前手势类别设为 `-1`；
   - 调用 `ogc_gesture_observe_hand(-1, 0.0f, ...)`，让去抖状态有机会释放；
   - 发布“只有人物框、没有手势框”或空 overlay；
   - 计帧并继续；
4. 对每个人物 ROI：
   - `ogc_gesture_update_roi()` 把人物框设置给手势检测接口；
   - `ogc_gesture_run_hand()` 在同一帧上运行手势模型；
   - 取 `class_id` 和 `confidence` 最高的一次结果；
5. 选出手势最高置信度的结果后：
   - 发布 overlay：人物框、手势框、类别、置信度；
   - 调用 `ogc_gesture_observe_hand()` 做确认、冷却和 TTS；
6. 每 30 帧打印一次 `gesture: person=... class=... conf=...` 日志。

### 6.5 组块 5：从“识别到”到“真的触发语音”的去抖状态机

`ogc_gesture_observe_hand()` 在 `ogc_gesture_service.c:1069`。它不是一个简单的“看到 OK 就说话”，而是有几层防误触：

| 规则 | 值 | 代码位置 |
| --- | ---: | --- |
| 有效类别 | OK = 18，STOP = 14 | `:44` 到 `:45` |
| 最低置信度 | 0.50 | `:46` |
| 确认次数 | 2 次 | `:47` |
| 确认累计窗口 | 700 ms | `:48` |
| 释放/解锁时间 | 700 ms 没再看到 | `:49` |
| 全局冷却 | 3000 ms | `:50` |

流程可以这样理解：

```text
看到有效 OK/STOP（置信度 >= 0.50）
    |
    +-- 如果已经 latch（已经触发过，还没释放）
    |       -> 只刷新 last_seen，直接返回
    |
    +-- 如果距上次看到 <= 700 ms
    |       -> confirmations++
    |  否则
    |       -> confirmations = 1
    |
    +-- 距离上次任意触发 < 3000 ms -> 不触发
    |
    +-- confirmations < 2 -> 不触发
    |
    +-- 触发：清零 confirmations、置 latch、事件计数 +1
            -> 选文字：OK="欧克"，STOP="似道蒲"
            -> TTS 未启用则只计数不说话
            -> 否则调用 ogc_gesture_speak_text()
```

如果连续 700 ms 没再看到该手势，confirmations 清零、latch 解除。也就是说：

- 只闪一下：不会说；
- 在 700 ms 内连续两次有效检测：才会触发；
- 触发后一直保持手势：不会重复触发；
- 放下手势 700 ms 后再做，且已经过了 3 秒全局冷却：可以再次触发；
- OK 和 STOP 共享同一个 3 秒冷却时间。

### 6.6 组块 6：TTS 合成和播放

`ogc_gesture_speak_text()` 在 `ogc_gesture_service.c:728`，执行时整个 gesture 线程会进入 `SPEAKING`，暂时不处理新帧：

1. 重置音频 session 和 PCM 统计；
2. 设置 `s_speaking = true`、`s_state = GESTURE_STATE_SPEAKING`；
3. 如果调用方传入了固定语音缓存且命中（`cache->ready`、帧数非零、音色和增益匹配），直接复用缓存 PCM；否则更新 TTS 参数（音色、增益）并调用 `tts_process(handle, text, strlen(text))` 合成；
4. TTS 输出 PCM 帧时，`ogc_gesture_audio_frame_out()` 把帧追加到动态分配的 `session->pcm`（`:455` 到 `:516`）；
5. 合成结束后检查是否有错误、是否收到最后一帧、PCM 是否非空；
6. `ogc_gesture_pcm_apply_gain(..., 4U)` 把 PCM 放大 4 倍并做 int16 饱和截断；
7. `board_audio_speaker_enable(true)` 打开扬声器功放；
8. 把整段 PCM 写入 PWMA 音频流；如果流满，等待音频事件；
9. 写够 320 帧预填充后启动播放；PCM 之后补齐到 DMA period 边界并追加一个周期的静音保护，避免循环 DMA 末尾 underrun；
10. 通过 `audio_stream_position_get()` 等播放位置到达 `drain_frame`（PCM 总帧数 + 尾部补齐，不含最后的静音保护周期），最长等待 `GESTURE_AUDIO_DRAIN_TIMEOUT_MS = 2000 ms`，然后 `audio_stream_stop(..., AUDIO_STOP_MODE_DROP)`；
11. `board_audio_speaker_enable(false)`；
12. 成功则 `s_tts_runs++`，记录 `gesture: spoken text=...`；失败则记录 `TTS playback failed`；
13. `s_speaking = false`，状态回到 `RUNNING`。

为什么 OK 的文字不是 `"OK"` 而是 `"欧克"`：源码注释说明，随固件提供的中文声学模型会把 ASCII 的 `"OK"` 当成空发音，所以使用对应中文发音 `"欧克"`；STOP 同理使用 `"似道蒲"`（`ogc_gesture_service.c:175` 到 `:180`）。

TTS 资源路径：

- `/data/tts/tts_model.bin`
- `/data/tts/tts_resource.bin`

如果 `/data` 挂载失败，TTS 初始化失败，代码会打印 `TTS unavailable`，设置 `s_tts_enabled = false`，但视频继续工作（`:1273` 到 `:1295`）。

### 6.7 手势线程占用期间的相互影响

因为 `ogc_gesture_speak_text()` 在 gesture 线程同步执行：

- 说话期间，gesture 线程不再处理新的 AI 帧；
- UVC 线程完全独立，视频流可以继续；
- 摄像头回调仍会覆盖 `s_pending_frame` 中的最新帧；
- 说完后，gesture 线程取到的会是“最新那一帧”，中间的旧帧自然被丢弃。

这是“视频”和“语音”不会互相阻塞的关键设计，也是为什么 `s_pending_frame` 只需要一块而不是一个大队列。

## 7. 控制命令：串口怎样影响运行时

命令处理在 `main.c` 的 `ai_camera_cam_command()`、`ai_camera_gesture_command()`、`ai_camera_voice_command()`，由 Shell 任务调用。

| 命令 | 调用链 | 效果 |
| --- | --- | --- |
| `cam start` | `ai_camera_start()` -> `ogc_uvc_start(DUAL)` | 未启动时启动 UVC 和 gesture；已启动时直接返回 |
| `cam stop` | `ogc_uvc_stop()` | 停止 uvc 线程、清理 USB/IMVF/JPEG，再停止 gesture 线程 |
| `cam status` | `ogc_uvc_status()` | 打印模式、分辨率、状态、实测 `fps`、手势类别/置信度、`frames`、boxes/TTS 开关 |
| `cam preview-on` | `ogc_uvc_preview_start()` | 要求 uvc 线程已存在；设置预览模式并唤醒；只编码计数，不发给 USB |
| `cam preview-off` | `ogc_uvc_preview_stop()` | 清预览和流开关 |
| `gesture test [ok\|stop]` | `ogc_gesture_request_test()` | 让 gesture 线程播报 OK 或 STOP 测试语音 |
| `gesture image [path] [--confirm]` | `ogc_gesture_test_image*()` | 读一张 NV12 文件，按 10 帧批处理取最佳结果，可选强制确认触发 TTS |
| `gesture status` | `ogc_gesture_status()` | 打印 GESTURE/TTS 状态、确认计数、语音次数 |
| `voice <text...>` | `ogc_gesture_request_speak()` | 把文字放入测试请求，gesture 线程下一轮播报 |

对应源码：`main.c:79`、`:125`、`:216`、`:253`。

几个命令细节：

- `cam start` 使用 `s_camera_started` 做幂等保护（`main.c:51` 到 `:65`）；
- `cam stop` 会先停 UVC，再停 gesture（`ogc_uvc_service.c:1204` 到 `:1234`）；
- `gesture test` 如果模型尚未 ready，会尝试启动摄像头并最多等 12 秒（`main.c:146` 到 `:165`）；
- `gesture image` 默认读 `/data/ai/ok_w640_h480_5.nv12`（`ogc_gesture_service.c:55` 到 `:63`）；
- `gesture image --confirm` 会对同一张图连续调用两次 `observe_hand()`，用来绕过需要两次确认的去抖逻辑，方便测试；
- `voice` 最多拼接 95 个字符，超出会打印 `voice text too long`（`main.c:218` 到 `:237`）；
- `voice` 如果当前正在说话、TTS 被禁用、线程不在或状态为 ERROR，会返回不可用；`gesture test` 在 gesture 线程不存在或状态为 ERROR 时返回不可用，TTS 未启用时仍会接收请求但不会实际发声。

## 8. 并发和共享状态：谁写、谁读、靠什么保护

### 8.1 任务清单

| 任务/回调 | 创建者 | 主要职责 | 栈/备注 |
| --- | --- | --- | --- |
| `main` | SDK `core_v1_init` | 挂载 `/data`、启动 UVC、空循环 | 4 KiB（`main/core_v1/init.c:42`） |
| `uvc-app` | `ogc_uvc_start` | 拼图、叠加、JPEG、USB 发送 | 12 KiB（`ogc_uvc_service.c:1191`） |
| `gesture-app` | `ogc_gesture_start` | TNPU、模型、音频、TTS、手势逻辑 | 128 KiB（`ogc_gesture_service.c:42`、`:1692`） |
| IMVF 摄像头线程 | `im_vf_graph_start` | 每路摄像头取帧并发布 | 16 KiB/路（`ogc_uvc_service.c:64`、`:504`） |
| Shell 任务 | SDK Shell | 解析 `cam`/`gesture`/`voice` | 4 KiB（生成的 `sdk_config.h` 中 `CONFIG_MIDDLEWARE_SHELL_TASK_STACK_SIZE`） |
| USB 回调 | USB Gadget 栈 | 连接、格式、流、发送完成 | 由 USB 栈线程/中断上下文调用 |

### 8.2 共享数据和保护方式

| 共享对象 | 写者 | 读者 | 保护 | 必须保持的条件 |
| --- | --- | --- | --- | --- |
| `s_canvas` 画布 | `ogc_uvc_frame_cb`、`ogc_uvc_compose_and_send` | `uvc-app` 编码 | `s_canvas_mutex` | 始终是 1120×640 NV12；只有两路都有新帧才消费 |
| `s_pending_frame` / `s_work_frame` | 摄像头回调写 pending；gesture 线程交换 | gesture 线程 | `s_frame_mutex` | 每次复制完整 460800 字节；工作线程只处理最新帧 |
| `s_overlay` | gesture 线程 | UVC 线程 | `os_enter_critical` / `os_exit_critical` | 只有 `person_valid` / `hand_valid` 为真时使用对应框；当前只有发布方通过 `ogc_gesture_publish_overlay()` 在临界区内写入，UVC 侧通过 `ogc_gesture_overlay_get()` 在临界区内拷贝快照 |
| `s_stream_on`、`s_format_valid`、`s_preview_mode`、`s_accept_frames` | USB 回调、UVC 线程 | UVC 线程、帧回调 | `volatile` 简单标志 | 关闭时不再让新帧进入已销毁的图 |
| `s_tts_handle`、`s_speaking`、`s_audio_session` | gesture 线程、Shell 查询 | gesture 线程/Shell | 主要靠单写者 + 标志 | 说话时不能同时重新初始化 TTS |
| `s_frames`、`s_ok_events`、`s_tts_runs` 等 | UVC/gesture 线程、USB 完成回调 | Shell 状态打印 | `volatile` | 诊断计数，不保证跨字段快照完全一致 |

### 8.3 锁顺序

目前能看到的锁顺序是：

```text
s_canvas_mutex
    -> s_frame_mutex          （帧回调里复制 AI 帧）
    -> 临界区                 （UVC 线程读取 overlay）
```

没有看到 `s_frame_mutex -> s_canvas_mutex` 的反向获取，因此静态上不存在明显的锁顺序反转。但这只是源码静态观察，不能替代并发压力测试。

### 8.4 内存量级（帮助理解为什么要先启动 AI）

按源码常量计算：

| 缓冲区 | 大小 |
| --- | ---: |
| 1120×640 NV12 画布 | 1,075,200 字节 |
| 画布 cache padding | 128 KiB（`UVC_CANVAS_CACHE_PADDING`） |
| JPEG 输出缓冲 | 384 KiB |
| 手势双帧缓冲 | 2 × 460,800 = 921,600 字节 |
| 音频环形缓冲 | 160 × 100 × 2 = 32,000 字节（16 bit 单声道） |
| FreeRTOS 配置堆 | 524,288 字节（`CONFIG_OS_FREERTOS_TOTAL_HEAP_SIZE`） |

这些是源码常量和配置值，不是运行时实测占用；静态数组在 BSS/静态存储区，FreeRTOS 堆大小只是任务/队列等动态分配的一部分。它足以说明：摄像头帧、JPEG、模型和 TTS workspace 都是大块内存，初始化顺序会影响堆碎片。

## 9. 异常和降级路径

### 9.1 `/data` 挂载失败

- `ai_camera_data_mount()` 失败时，`main()` 只打印 warning（`main.c:278` 到 `:281`）；
- 摄像头仍会启动；
- gesture 线程仍能加载 TNPU 和模型；
- TTS 在 gesture 线程启动阶段初始化时，读取 `/data/tts/*.bin` 失败，打印 `gesture: TTS unavailable ret=...`，设置 `s_tts_enabled = false`；
- 视频继续输出，`cam status` 会显示 `tts=OFF`。

### 9.2 UVC 启动失败

`ogc_uvc_start()` 的失败路径（`ogc_uvc_service.c:1167` 到 `:1184`）：

- 记录 `s_error`；
- 状态置 `UVC_STATE_ERROR`；
- 释放画布/JPEG 指针；
- 停止 gesture 线程；
- 返回错误给 `ai_camera_start()`。

如果 `uvc-app` 线程已经创建成功，但线程内部 `ogc_uvc_open_all()` 失败（比如摄像头打不开）：

- 状态置 `UVC_STATE_ERROR`；
- 线程退出并清理 IMVF/JPEG；
- `main` 的 `s_camera_started` 仍然为 `true`，因为 `ogc_uvc_start()` 在线程创建后就返回成功了；
- 此时直接 `cam start` 会因 `s_camera_started` 为真而返回，不一定能重启；需要 `cam stop` 清状态后再 `cam start`。

### 9.3 USB 发送错误

`ogc_uvc_compose_and_send()` 的返回处理（`ogc_uvc_service.c:1013` 到 `:1034`）：

- `-ENOTCONN` / `-ENOLINK`：视为当前流无效，返回 `IM_ERR_INVALID_STATE`，工作线程继续循环；
- 其他 `gadget_uvc_write` 错误：返回 `IM_ERR_IO`，工作线程置 ERROR 并退出；
- 等待发送完成超过 2 秒：返回 `IM_ERR_TIMEOUT`，工作线程睡 5 ms 后重试；
- 主机中途关闭流：`s_stream_on` 变 false，等待循环退出并返回 `IM_ERR_INVALID_STATE`。

### 9.4 识别失败

- 人物检测返回负数：清人物/手势状态、发布空 overlay、计帧并继续处理下一帧；
- 人物检测返回 0（没有人）：清手势类别、调用 `observe_hand(-1)` 释放 latch、发布空 overlay；
- 某个 ROI 更新失败或手势检测失败：跳过该 ROI，不影响其他 ROI；
- 所有 ROI 都没有手势：只发布人物框，不触发 TTS。

这些路径的设计目标是“识别失败尽量不影响视频”。

### 9.5 一个需要留意的静态错误路径

`ogc_gesture_worker()` 在音频打开失败时：

```c
ret = ogc_gesture_audio_open(audio);
if (ret != IM_OK) {
    s_error = ret;
    s_state = GESTURE_STATE_ERROR;
    IM_LOGE(...);
    return;   // 直接 return，没有 goto cleanup
}
```

对应 `ogc_gesture_service.c:1229` 到 `:1234`。

此时前面已经 `tnpu_init()` 成功，但直接 `return` 跳过了函数末尾的 `cleanup:`，因此没有执行 `tnpu_deinit()`，也没有走模型/音频资源清理。这是一个源码可见的异常清理缺口，属于静态风险，不是本次实测结果。

### 9.6 重复 `cam stop` / `cam start` 时重新初始化 TTS

`ogc_gesture_start()` 会复位 `s_tts_start_requested`、`s_tts_started` 和 `s_tts_init_done`。`ogc_uvc_start()` 调用 `ogc_gesture_start_with_tts()`，worker 会在进入等待帧状态前完成 TTS 初始化；启动流程用 `ogc_gesture_wait_tts_ready()` 等待结果。初始化失败时视频仍继续运行，并将 `s_tts_enabled` 置为 `false`。

## 10. 离线诊断路径

### 10.1 `gesture test`

`main.c:137` 到 `:165`：

1. 如果模型还没 ready，调用 `ai_camera_start()`；
2. 最多等 12 秒，直到 `ogc_gesture_test_image_ready()` 为真；
3. 调用 `ogc_gesture_request_test(trigger)`；
4. gesture 线程下一轮检查 `s_test_requested`，根据 trigger 选择 `"欧克"`、`"似道蒲"` 或用户文本；
5. 如果 `s_tts_enabled`，同步调用 `ogc_gesture_speak_text()`。

### 10.2 `gesture image`

`ogc_gesture_test_image_request()` 在 `ogc_gesture_service.c:1983`：

1. 记录图片路径、是否 `--confirm`；
2. 设置请求序号和 `s_test_image_requested`；
3. Shell 任务轮询等待 gesture 线程完成（每 20 ms 睡一次）；
4. gesture 线程读入 460800 字节 NV12 文件到 `s_work_frame`；
5. 同一张图循环跑 10 次 personDet + gestureDet（每轮睡 100 ms），取最佳手势；
6. 发布 overlay，调用一次 `observe_hand()`；
7. 如果带 `--confirm`，再调用一次 `observe_hand()`，从而满足两次确认并触发 TTS；
8. 返回 `IM_OK`、`IM_ERR_NOT_FOUND` 或 `IM_ERR_IO`。

这个路径用于验证模型和 TTS，不依赖实时摄像头画面；默认图片路径是 `/data/ai/ok_w640_h480_5.nv12`，正常 UVC/实时识别不需要这个文件。

### 10.3 `voice`

`main.c:216` 到 `:243`：

- 拼接参数为文本；
- 调用 `ogc_gesture_request_speak(text)`；
- 该函数只设置 `s_test_text`、`s_test_trigger = SAY`、`s_test_requested = true`；
- 真正的 TTS 合成和播放发生在 gesture 线程下一轮循环。

## 11. “已经存在”不等于“正在运行”：运行现实矩阵

| 组件 | 源码存在 | 构建条件 | 运行时是否被选中/调用 | 证据/限制 |
| --- | --- | --- | --- | --- |
| 应用 `main()` | 是 | `CONFIG_AI_CAMERA_HUB=y` 且 `SDK_APP_DIR=ai-camera-hub` | 是，SDK main 线程调用 | 现有 `build.ninja` 包含 `ai-camera-hub/src/main.c.obj`；未上板 |
| `ogc_uvc_service.c` | 是 | UVC + 两路 sensor + IMVF camera/JPEGE/OSD | 是，`main` 默认启动 DUAL | 源码 `main.c:58`；未上板 |
| `ogc_gesture_service.c` | 是 | multi-obj + TTS + TNPU + camera + audio + SC035 + YAFFS | 是，DUAL 启动时启动 | 宏条件在 `ogc_gesture_service.c:21` 到 `:32`；编译配置满足 |
| `ogc_camera.c` | 是 | 两路 sensor 驱动配置 | 是，UVC 打开摄像头时调用 | `ogc_uvc_open_all()` 循环注册两个槽位 |
| `ogc_fill_light.c` | 是 | 始终加入源文件 | **否**：没有任何调用者、Shell 命令或自动路径 | 全仓搜索只有定义和头文件，没有调用 `ogc_fill_light_set()` |
| `cam` / `gesture` / `voice` | 是 | `CONFIG_MIDDLEWARE_SHELL=y` | 是，Shell 启动时通过弱符号钩子注册 | `im_shell_cmd.c:573` + `main.c:253` |
| 合并检测模型 | 是 | CMake 找到 `.mgk` 文件 | 是，编译进固件并在 gesture 线程使用 | `IM_INCBIN` + `CMakeLists.txt:43`；未上板 |
| TTS 模型/资源 | 是 | `data.yaffs2` 打包 | 运行时从 `/data/tts` 读取；没有 `/data` 则降级 | `build.py:67` 到 `:91` + `ogc_gesture_service.c:60` 到 `:61` |
| `cam preview-on` | 是 | Shell 命令存在 | 需要 uvc 线程已经创建；只编码不发送 | `ogc_uvc_service.c:1251` |

## 12. 源码和 README/注释不一致或需要特别小心的地方

### 12.1 “30 fps” 是声明值和采集目标，不等于实测输出值

README 写“输出 MJPEG、30 fps”，代码也定义了 `UVC_FPS = 30` 并写进 UVC 描述符和两路摄像头流配置。当前实现中：

- IMVF 订阅固定 `cfg.target_fps = 0U`，不再按空闲帧率节流；
- 两路摄像头都按 `stream->camera.fps = UVC_FPS`（30 fps）采集；
- 回调里对 SC035 帧按 `UVC_GESTURE_SUBMIT_EVERY_FRAMES = 2` 做 AI 输入节流；
- 实际输出帧率还会受双路同步、JPEG 编码、USB 传输和主机拉流影响。

因此常规启动下不再有“5 fps 订阅节流”的限制；但也不能只凭描述符认为实际就是 30 fps，应以 `cam status` 的 `fps` 字段或上板测量为准。

### 12.2 AI 输入帧率受“每 2 帧”节流

`ogc_uvc_frame_cb()` 对 SC035 提交 AI 帧的规则是：

- 固定每 2 个 SC035 回调提交一次；
- 按 30 fps 摄像头回调计算，AI 输入约为 15 Hz；
- 这个节流是显式设计，不是队列积压。

如果实际摄像头交付低于 30 fps，AI 输入频率也会按比例下降；如果 CPU 或模型处理更慢，gesture 线程仍只取最新帧，不会排队积压。

### 12.3 `cam status` 的 frames 在预览模式下也会增长

README 说 `frames` 持续增长表示主机已经真正开始接收视频。代码里：

- 正常模式：`s_frames++` 在 UVC buffer DONE 回调；
- 预览模式：`s_frames++` 在 JPEG 编码完成后（`ogc_uvc_service.c:1007` 到 `:1012`），并不经过 USB。

所以判断主机接收时，要先确认不是 `PREVIEW` 状态。

### 12.4 TTS 在 IMVF/I2D 分配之前初始化

`ogc_uvc_start()` 先调用 `ogc_gesture_start_with_tts()`，等待 TTS 完成工作区、模型副本、vocoder 子模块和固定语音缓存初始化后，再分配 IMVF 摄像头帧与 I2D 池。这样注释中的“先预留 TTS”与实际顺序一致，避免 vocoder 在后续大块缓冲分配后初始化失败。

### 12.5 手势可调参数目前只有 API，没有 Shell 命令入口

`ogc_gesture_service.h` 暴露了 `ogc_gesture_set_tts_enabled()`、`ogc_gesture_set_overlay_enabled()`、`ogc_gesture_set_min_confidence()`、`ogc_gesture_set_voice_id()`、`ogc_gesture_set_output_gain()`，但当前 `main.c` 的 Shell 命令只覆盖 `cam`、`gesture test/image/status` 和 `voice`，没有调用这些 setter。因此默认行为是：

- `s_tts_enabled = true`、`s_overlay_enabled = true`；
- 手势阈值固定使用 `0.50`；
- 音色和输出增益使用静态默认值。

如果后续要开放阈值、叠加或音量调节，需要增加 Shell 命令或板级调用入口；仅修改这些 API 的默认值不会自动生效。

### 12.6 补光灯模块是“编译进来但未接线”

`ogc_fill_light.c` 提供 `ogc_fill_light_set()`，控制 CON3 上的 IRLED（PB23）和 WLED（PB26），但它：

- 没有被 `main.c` 调用；
- 没有对应 Shell 命令；
- 没有在识别或 UVC 流程中自动开启。

所以当前应用启动后不会自动打开补光灯；除非未来在其他地方调用这个 API。

## 13. 如果出问题，先看哪里

| 现象 | 优先检查 | 对应代码/日志 |
| --- | --- | --- |
| 电脑看不到摄像头 | Boot 是否包含应用；USB 是否连接；UVC 是否启动 | `uvc: DUAL IMVF pipeline ready, waiting for host stream`；`cam status` |
| `cam status` 一直是 `WAIT USB` | 主机是否打开摄像头；`connect_cb`/`stream_cb` 是否触发 | `ogc_uvc_service.c:270`、`:305`、`:1071` |
| 状态是 `ERROR` | 看串口错误；摄像头打不开、格式不支持、USB 发送失败 | `uvc: ... failed ret=...`、`compose/send failed` |
| 视频不动或 `frames` 不涨 | 是否处于 `PREVIEW`；是否两路都有新帧；USB 是否完成 | `compose_round` 需要两路 generation 都变化；`buffer_complete` 只对 DONE 计数 |
| 画面有但没有人/手势框 | 是否只打开 CIM0；模型是否 ready；overlay 是否启用；日志有没有 person 结果 | `gesture: ready for UVC frames`；`gesture: person=...` |
| 识别到了但不说话 | `/data` 是否挂载；TTS 是否 enabled；是否满足 2 次确认/3 秒冷却；是否正在说话 | `gesture: TTS unavailable`；`gesture: OK confirmed`；`gesture status` |
| `voice`/`gesture test` 返回不可用 | TTS 是否加载；是否正在 speaking；gesture 是否 ERROR；线程是否存在 | `ogc_gesture_request_speak()`、`ogc_gesture_request_test()` |
| 说话声音异常/没有声音 | TTS workspace 是否分配；PCM 是否非空；PWMA 音频流是否启动；功放是否打开 | `gesture: TTS synth...`、`audio playback...`、`TTS playback failed` |
| 摄像头启动失败 | I2C1、供电 GPIO、传感器地址/复位、驱动配置 | `camera: initialize camera GPIOs failed`、`camera: register I2C device ... failed`、`uvc: board camera register ... failed` |

日志中几个有用的分界点：

- `gesture: worker started`
- `gesture: TNPU ready, opening audio`
- `gesture: audio ready`
- `gesture: loading person and hand models`
- `gesture: ready for UVC frames`
- `gesture: TTS ready`
- `uvc: DUAL IMVF pipeline ready, waiting for host stream`
- `gesture: OK confirmed confidence=...`
- `gesture: spoken text=...`
- `gesture: worker cleanup state=... error=...`

## 14. 推荐阅读顺序

不要按目录顺序读，按“控制入口 -> 数据主干 -> 细节”的顺序：

1. `ai-camera-hub/src/main.c`
   - 先看 `:269` 的 `main()`；
   - 再看 `:27` 的挂载和 `:51` 的启动；
   - 最后看 `:79` 到 `:265` 的 Shell 命令。
2. `ai-camera-hub/src/ogc_uvc_service.c`
   - `:1128` 启动、`:1204` 停止；
   - `:1039` UVC 工作线程；
   - `:371` 帧回调；
   - `:973` 拼接、叠加、编码、发送。
3. `ai-camera-hub/src/ogc_gesture_service.c`
   - `:1178` gesture 工作线程；
   - `:1069` 去抖和触发；
   - `:728` TTS 合成播放；
   - `:1606` 帧复制和双缓冲；
   - `:1661` 线程启动、`:1755` 停止。
4. `ai-camera-hub/src/ogc_camera.c`
   - `:200` 两路摄像头注册和板级配置。
5. `ai-camera-hub/CMakeLists.txt` 和 `config/G32S103_OpenGestureCam_defconfig`
   - 理解哪些代码会被编进固件，哪些资源进入 Boot/Data。
6. SDK 的 `main/core_v1/init.c`、`components/imvf/src/core/im_vf_subscriber.c`
   - 理解 SDK 启动顺序和 IMVF 订阅交付。
7. 暂时可以跳过：
   - `code/third_party/` 的第三方库实现；
   - `docs/` 里的静态文档站；
   - `tools/imde/` 的构建器内部；
   - `components/` 中与 UVC/手势/TTS 无关的组件；
   - `ogc_fill_light.c` 可以最后再看，因为它当前没有调用入口。

## 15. 自测题

先自己回答，再看下面的参考答案。

1. 开机后，真正负责把摄像头帧拷进 1120×640 画布的是谁？`main()` 的循环负责什么？
2. 为什么 AI 只使用 SC035，而不使用 GC0308？这个判断在源码哪一行？
3. 为什么 SC035 在画布左侧的 y 坐标是 40，而 GC0308 放在 x=640、y=0？
4. 一个 OK 手势需要满足哪些条件才会触发语音？
5. 如果 `/data` 没有挂载，视频和语音分别会发生什么？
6. `s_frames` 在哪里增加？为什么预览模式下它不能证明电脑收到了视频？
7. UVC 描述符写 30 fps，当前 IMVF 订阅是否还会把输出限制在 5 fps？如果实际帧率低于 30 fps，应该看哪里？
8. 如果 `uvc-app` 在打开摄像头时失败，直接执行 `cam start` 为什么不一定能恢复？应该先做什么？

### 参考答案

1. IMVF 摄像头线程负责取原始帧；SC035 走 `ogc_uvc_blit_mirrored()` 水平镜像，GC0308 在 I2D 旋转后走 `ogc_uvc_blit_image()` 直接拷贝，帧回调把它们写入 1120×640 画布。`main()` 的循环只调用两个空 `poll()` 并睡 1000 ms，不搬运视频帧。
2. 因为帧回调里明确判断 `slot->camera_index == OGC_CAMERA_INDEX_CIM0`，而 CIM0 对应 SC035；见 `ogc_uvc_service.c:430` 到 `:447`。
3. SC035 原始 640×480，画布高 640，所以垂直居中，上下各留 `(640-480)/2 = 80` 行的一半，即 y=40；GC0308 旋转成 480×640 后放在右侧，正好从 x=640 开始。
4. 类别为 OK（18），置信度 >= 0.50；在 700 ms 窗口内累计两次确认；距上次任意手势触发至少 3000 ms；TTS 没有被禁用；且没有被 latch 阻止重复触发。
5. `/data` 挂载失败只打印 warning，摄像头/UVC 仍会继续启动；TTS 初始化失败，`s_tts_enabled=false`，视频继续，语音不可用。
6. 正常 UVC 模式在 `ogc_uvc_buffer_complete()` 且状态为 DONE 时增加；预览模式在 `ogc_uvc_compose_and_send()` 编码后直接增加，不经过 USB，所以预览模式下的 `frames` 不能证明主机收到视频。
7. 当前实现不会降到 5 fps：`ogc_uvc_subscribe_slot()` 固定 `cfg.target_fps = 0U`，IMVF 不按订阅帧率过滤；摄像头流按 30 fps 配置。实际输出仍受双路同步、JPEG 编码、USB 传输和主机拉流限制，需要看 `cam status` 的 `fps`、画面右上角的 `fps:xx` 或上板测量。
8. `ogc_uvc_start()` 在线程创建成功后就返回成功，`main` 把 `s_camera_started` 设为 true；如果线程后来打开摄像头失败，状态变成 ERROR，但 `s_camera_started` 仍为 true，`cam start` 直接返回。应先 `cam stop` 清理并复位 `s_camera_started`，再 `cam start`。

## 16. 一页总结

```text
构建：defconfig + SDK_APP_DIR -> 5 个应用源文件 + 检测模型 -> Boot 镜像
       + data/tts -> YAFFS2 Data 镜像

启动：SPL -> core_v1_init -> Shell 注册 + FreeRTOS -> main
      main -> 挂载 /data -> ogc_uvc_start(DUAL)
      -> 先启动 gesture-app 并完成模型/音频/TTS ready
      -> 创建 uvc-app -> 打开两路摄像头 -> IMVF 图启动
      -> TTS 已加载 /data/tts，等待视频帧

视频：SC035 原始 640×480 NV12 + GC0308 原始 640×480 NV12
      -> IMVF 摄像头线程 -> 帧回调
      -> 左镜像/右旋转 -> 1120×640 画布
      -> AI overlay + fps 叠字 -> JPEG(QP30) -> USB UVC -> 电脑

识别：SC035 原始帧按节流复制到 pending
      -> gesture-app 双缓冲取最新帧
      -> personDet -> 最多 3 个人物 ROI -> gestureDet
      -> 取最高置信度 -> 700ms/2 次确认 + 3s 冷却
      -> OK/STOP -> TTS -> PWMA 扬声器

并发：uvc-app 管画布和 USB；gesture-app 管模型和音频；
      s_canvas_mutex 保护画布；s_frame_mutex 保护 AI 最新帧；
      s_overlay 用临界区保护；main 只负责启动和空循环。
```
