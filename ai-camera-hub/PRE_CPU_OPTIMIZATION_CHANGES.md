# 优化前版本变更说明（相对 GitHub v1.0.1）

本分支 `ai-camera-hub/pre-cpu-optimization` 基于 GitHub `main` 的 v1.0.1
（`1442c70`）整理，作为后续 CPU 优化版本的对照基线。

本版本只包含手势触发参数、UVC 状态管理、构建发布链路和维护性方面的改进，
**不包含本轮 CPU 与热路径性能优化**。编译配置仍为 `-Os`，未启用 LTO，
也未切换到最快手势档位。

## 相对 v1.0.1 的改进

### 1. 手势触发参数支持运行时配置

将 OK 手势的确认次数、累积窗口和冷却时间从固定常量改为可配置参数，并保留
原有去抖机制，方便根据真实场景调整灵敏度与误触发之间的平衡。

| 参数 | v1.0.1 默认值 | 本版本默认值 | 可配置范围 |
| --- | --- | --- | --- |
| 确认次数 | 2 | 2 | 1..5 |
| 累积窗口 | 700 ms | 500 ms | 100..3000 ms |
| 冷却时间 | 3000 ms | 1500 ms | 0..10000 ms |

新增和更新的接口与命令：

- `include/ogc_gesture_service.h` 增加 `ogc_gesture_get/set_confirmations()`、
  `ogc_gesture_get/set_accumulate_ms()` 和
  `ogc_gesture_get/set_cooldown_ms()`。
- 串口 Shell 增加 `gesture config` 和
  `gesture set <confirmations> <accumulate_ms> <cooldown_ms>`。
- `gesture status` 显示当前动态确认目标，不再显示固定值。

说明：本版本默认参数为 `2 / 500ms / 1500ms`，仍不是最快档；`1 / 100ms / 0ms`
属于后续第二个优化版本。

### 2. 摄像头与 UVC 后台状态形成闭环

修复 `main.c` 中 `s_camera_started` 只反映命令调用、不反映后台线程实际状态的问题：

- 启动和停止路径检查 `ogc_uvc_worker_failed()` 与
  `ogc_uvc_background_active()`。
- `cam start` 检测到 UVC worker 已失败时，先清理旧状态再重新启动。
- `cam stop` 即使 `s_camera_started` 为假，也能清理仍在运行或处于失败状态的
  后台资源。
- 主循环检测到 worker 失败后只打印一次明确错误提示，避免重复刷屏。
- `s_camera_started` 与后台线程的实际运行状态保持一致。

### 3. 构建与发布产物口径统一

- `tools/build.py` 增加 `RELEASE_FILES` 作为 6 个正式发布物的唯一清单：
  `ai_camera_hub_boot.bin`、`data.yaffs2`、`nand_partitions.bin`、
  `g32s10_v1.bin`、`g32s10_v1.elf`、`g32s10_v1.map`。
- 增加 `INTERMEDIATE_FILES` 标记 `g32s10_v1_prelink.elf`、
  `g32s10_v1_prelink.map` 和 `spl_with_zero.bin`。
- 缺少任一正式发布物时构建脚本直接失败，避免发布不完整产物。
- 新增 `--publish-only` 选项，可只同步已有构建产物而不重新编译。
- 发布时清理 `artifacts/` 中遗留的中间产物；`SHA256SUMS.txt` 只覆盖 6 个
  正式发布物。
- `artifacts/` 移除上述 3 个中间产物，README 中的产物清单、校验值和串口命令
  同步更新。

### 4. 修正 NAND Boot 打包脚本的默认参数偏移

`tools/package_nand_boot.sh` 的默认 `parameter_offset` 从 `0x6800` 修正为
`0x7000`，与 defconfig、CMake 和 Python 打包脚本保持一致，避免直接使用
Shell 脚本打包时把分区表写到错误位置。

### 5. 其他维护性清理

- `.gitignore` 增加 `/out-old/`。
- 删除 `ogc_camera.c` 中 `gc0308_dvp_get_sensor_ops()` 已成功返回后的冗余
  恒真分支 `if (ret == IM_OK)`。
- README 同步更新正式发布物、中间产物、校验值和 Shell 命令说明。

## 明确未包含的 CPU 优化

以下内容属于后续第二个优化版本，本分支均未包含：

- `-O3` 编译优化（本版本仍为 `CONFIG_SDK_OPTIMIZATION_SIZE=y` / `-Os`）。
- LTO 链接时优化及 `-g0`。
- `include/ogc_fast_mem.h` 及 UVC/手势热路径的字宽内存拷贝、填充实现。
- UVC/手势热路径的 AIE 向量入口补充与循环优化。
- 手势识别最快档 `1 / 100ms / 0ms`。
