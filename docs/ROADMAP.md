# 开发路线图

## 当前快照（2026-06-09）

- `M0` 到 `M9` 已完成：板端 30fps RTSP、异步 RKNN 推理、HUD/检测框、本地 JPEG、MQTT、GPIO、自启动、Linux 服务端 Web 页面均已跑通。
- `M10` 暂停交接：person/fire/smoke 三类模型已接入，person 板端检测正常；fire/smoke 受训练图分布与 SC3336/rkaiq 摄像头输出分布不一致影响，当前未稳定检出。
- 恢复项目时优先做 `M11`：采集板端摄像头域样本，重新训练或微调 `320x320` 三类模型，并用板端实拍样本重新做 RKNN INT8 校准。

## M0：工程基础

- 初始化 Git 仓库。
- 固定目录结构和忽略规则。
- 明确文档层、模型层、应用 APP 层职责。

## M1：APP 最小闭环

- 读取配置文件。
- 支持 `image` 输入模式。
- 初始化检测器占位。
- 输出检测结果和告警占位。
- 能在开发机或 Linux 虚拟机完成 CMake 构建。

## M2：板端部署验证

- 使用 Luckfox SDK 工具链交叉编译。
- 部署到 `/opt/luckfox-ai-security/`。
- 手动运行程序并确认配置、模型、标签路径。
- 编写板端检查脚本，记录内存、存储、摄像头、网络状态。

## M3：模型接入 ✅ (已完成)

- 选型 YOLOv8n，COCO 预训练权重，320x320 输入。
- 导出 ONNX（opset 12），再裁剪为 DFL 之前的 6 个 raw head 输出。
- 转换为 RV1106 可用的 RKNN（INT8 量化）。
  - 移除 ONNX/RKNN 图中的 DFL，规避 RV1106 上 `Gather` int64 indices 运行失败。
  - 输出 `bbox_s8/cls_s8/bbox_s16/cls_s16/bbox_s32/cls_s32`。
- C++ detector 完整实现：stb_image 加载 → bilinear resize + letterbox → INT8 输入 → RKNN 推理 → DFL 后处理 → NMS → 坐标反算。
- 板端已交叉编译验证通过（ARM 32-bit, 294K, 链接 librknnmrt）。
- M3 当时仅 COCO person（class 0）可检；fire/smoke 后续已进入 M10 自定义模型阶段。

## M4：摄像头输入 ✅ (已完成)

- 确认摄像头设备和格式：SC3336 → ISP → NV12，当前输出 `576x324`。
- 当前使用 RKMPI/VI 后端（`camera_device = rkmpi`），不直接走 V4L2 主路径。
- VI 通道配置 `camera_fps = 30`，DMABUF 原生帧用于直通推流。
- 实时循环支持 `camera_max_frames = 0` 长运行、SIGINT/SIGTERM 退出和运行状态统计。

## M5：RTSP 推流 + ISP 色彩校准 ✅ (已完成)

- 实现 RKMPI VENC 硬件 H.264 编码（gop=1 all-intra 解决 RV1106 不支持 IDR 请求的问题）。
- 接入 Rockchip librtsp 轻量 RTSP 服务器，支持 VLC 等客户端实时观看。
- 解决 V4L2 采集链路色彩偏差问题：从 V4L2 → CPU copy → MMZ 改为 rkaiq + VI → VENC 直通路径。
- 集成 rkaiq 3A 引擎（AWB 自动白平衡、AE 自动曝光、CCM 色彩校正），加载 SC3336 IQ 校准文件。
- 实现 VI 设备初始化完整序列：Dev → Pipe → Channel（参照 Rockchip simple_vi_bind_venc_rtsp 示例）。
- 保留软件 WB 修正作为 fallback（CPU copy 路径的 U/V 通道偏移修正）。
- NV12 → RGB 转换 + JPEG 编码用于 MJPEG/HTTP 推流。
- RTSP 直通路径使用 VI 原生帧送 VENC，不走 CPU copy/MMZ fallback。

## M6：30fps 推流 + 异步推理 + HUD 叠加 ✅ (已完成)

- 推流配置 `fps = 30`、`bitrate_kbps = 3072`、`camera_fps = 30`。
- 板端验证 `push=300 send_ok=300 get_ok=300 tx=300`，推流管道零失败。
- 实测 RTSP 推流约 `29.97fps`，VLC 打开 `rtsp://172.32.0.93:8554/live/0` 可稳定观看。
- 推理改为后台异步任务：主循环只提交检测帧 NV12，后台执行 `NV12→RGB → RKNN`。
- 修复同步 `NV12→RGB` 阻塞主循环导致的 `~25fps` 问题。
- 直通路径每帧在 VI 原生帧 Y 平面叠加 `FPS/DET/ALM` HUD 和检测框，`overlay_interval_frames = 1`，画面不闪烁。

## M7：告警保存 ✅ (已完成)

- 保存告警图片或事件摘要，保存帧带检测框和时间戳。
- 保存路径 `/opt/luckfox-ai-security/logs/events`。
- 当前 `cooldown_seconds = 3`，避免连续写入 eMMC。

## M8：Linux 上位服务器 MVP ✅ (已完成)

- 新增 `server/`，与板端 `app/` 分离。
- 视频链路：板端 RTSP → MediaMTX → WebRTC/HLS → 浏览器。
- 报警链路：板端 MQTT → FastAPI → SQLite → WebSocket → 浏览器。
- 初始 path：`luckfox0`。
- 初始 MQTT topic：`luckfox/security/events`。
- 初始数据库：`server/data/security.db`。
- 初始网页展示：视频 iframe、报警时间、类别、置信度、检测框、串口状态。
- 当前 MQTT → broker → FastAPI → SQLite → WebSocket → 网页报警列表已打通。
- 当前 MQTT broker：Windows Mosquitto `172.32.0.100:1883`。
- bbox 字段已统一归一化为 `width/height`。
- `/api/config` 已返回 WebRTC 地址 `192.168.126.128:8889`，网页 `http://192.168.126.128:8000` 可访问。
- 网页视频画面和报警列表已完成联调验证。

## M9：板端 MQTT 上报 + GPIO + 自启动 ✅ (已完成)

- MQTT 上报代码已接入：板端直接用 MQTT 3.1.1 QoS0 发布 JSON，不依赖外部 MQTT C 库。
- 当前联调配置已打开 `enable_mqtt`，`mqtt_host = 172.32.0.100`。
- 板端检测到 `person` 后自动发布 MQTT，服务端入库并刷新网页已完成验证。
- 本地 GPIO 告警已验证：`/dev/gpiochip1` line `0`，低电平点亮 LED。
- GPIO 脉冲已改为异步执行，开启 GPIO 后推流恢复 `30fps`。
- MQTT 和 GPIO 同时触发互不干扰，无 `request failed` 或 `Device or resource busy`。
- 开机启动 Wi-Fi 和程序的用户脚本已编写成功。
- 后续长时间运行继续观察内存、CPU、eMMC 写入和网络重连。

## M10：person/fire/smoke 三类模型与摄像头域问题 ⚠️ (暂停交接点)

- 已接入自训练 person/fire/smoke 三类 YOLOv8n。
- 已裁剪为 6 路 raw-head ONNX，并转换 RV1106 INT8 RKNN。
- 当前主线模型：`models/rknn/security_detect_320_normal_70.rknn`。
- 当前类别顺序：`fire` (class 0), `smoke` (class 1), `person` (class 2)。
- `NC1HWC2` 三类输出反量化越界已修复。
- 后处理已改为按类别通道动态解析，不再硬编码 COCO `person`。
- VLC/网页检测框左上角已叠加类别名。
- 满速提交推理已接入：`detect_interval_frames = 1`。
- 当前板端结果：
  - `person` 已正常检出，板端验证 `score=0.919`。
  - `fire/smoke` 经板端摄像头域后分数接近 0，原因已锁定为训练图分布与 SC3336/rkaiq 摄像头输出分布不一致。
- 已新增摄像头域训练采样能力：
  - `enable_sample_image`
  - `sample_dir`
  - `sample_interval_seconds`

## M11：恢复后的模型数据闭环

- 开启训练采样，采集板端 SC3336/rkaiq 输出后的真实画面。
- 补充并标注 fire/smoke/person/negative 摄像头域样本。
- 使用板端实拍样本重新训练或微调 `320x320` 三类模型。
- 用板端实拍样本重新生成 RKNN INT8 校准集。
- 复测 fire/smoke 召回率、误报率、多人检测、推理耗时和 30fps 推流稳定性。

## M12：管理后台增强

- 多设备管理。
- 报警截图上传。
- 录像回放。
- 用户登录。
- 远程配置阈值。
- systemd/init.d 自启动文档固化。
