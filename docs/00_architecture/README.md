# 总体架构

本项目按“板端检测层、上位服务器层、网页展示层”推进。当前已跑通 RV1106 板端摄像头、RKNN 推理、RTSP 推流、HUD/检测框叠加、检测事件本地保存，以及 Linux 上位服务器 WebRTC/HLS 视频显示和 MQTT 报警网页展示。person 检测已在板端验证正常；fire/smoke 的当前问题已收敛为训练图分布与 SC3336/rkaiq 摄像头输出分布不一致。

## 三层职责

```text
文档层 docs/
  记录板卡信息、SDK 环境、模型路线、APP 设计、部署和测试方法。

模型层 models/ + scripts/model/
  管理原始模型、ONNX 中间模型、RKNN 板端模型、标签文件和转换脚本。

应用 APP 层 app/ + config/
  运行在板端，负责读取配置、输入图像、调用检测器、触发告警和输出日志。

上位服务器层 server/
  运行在 Linux 服务器，负责视频协议转换、报警接收、数据库保存和网页展示。
```

## 应用主流程（摄像头 + 推流模式）

```text
启动程序
  ↓
读取 config/app/security-terminal.ini
  ↓
初始化 Detector（RKNN NPU）
  ↓
初始化 ImageSource（rkaiq + RKMPI/VI 或 V4L2）
  ↓
启动 Streamer（RTSP/H.264 VENC 或 MJPEG/HTTP）
  ↓
主循环（每帧）:
  source.read() → 从 VI 获取帧（DMABUF）
  ├── 后台任务：NV12 → RGB → detector.detect()（每 N 帧提交一次）
  ├── alarm.handle_event() → GPIO/保存图片/MQTT（检测完成后触发）
  └── streamer.push() → 推流到客户端
      ├── 直通路径：VI 原生帧 → Y 平面 HUD/框 → VENC → RTSP
      └── 拷贝路径：NV12 copy → HUD/框 → VENC/MJPEG
  ↓
信号退出或达到最大帧数
```

## APP 模块边界

| 模块 | 当前职责 | 后续替换点 |
| --- | --- | --- |
| `config.*` | 读取 ini 配置 | 增加参数校验和默认值说明 |
| `runtime.*` | 串联主流程、异步推理、状态统计、HUD/框调度 | 告警事件去重和保存 |
| `image_source.*` | 图片/V4L2/RKMPI VI 输入，rkaiq 3A 初始化 | 摄像头参数校验 |
| `detector.*` | RKNN Runtime 推理 + YOLOv8 raw-head 后处理 | 重新训练后的 fire/smoke 精度验证 |
| `streamer.*` | H.264 VENC 编码 + RTSP/MJPEG 推流 | 长时间稳定性调优 |
| `alarm.*` | 告警输出总入口 | 接入真实保存、GPIO、MQTT、音频播放 |

## 上位服务器流程

```text
板端 RTSP: rtsp://172.32.0.93:8554/live/0
  ↓
MediaMTX path: luckfox0
  ↓
WebRTC: http://服务器IP:8889/luckfox0
HLS:    http://服务器IP:8888/luckfox0
  ↓
浏览器视频显示

板端 MQTT: luckfox/security/events
  ↓
Windows Mosquitto: 172.32.0.100:1883
  ↓
FastAPI MQTT worker
  ↓
SQLite: server/data/security.db
  ↓
WebSocket: /ws/events
  ↓
浏览器报警列表
```

## 服务端模块边界

| 模块 | 当前职责 | 后续替换点 |
| --- | --- | --- |
| `server/mediamtx/` | 拉取板端 RTSP，输出 WebRTC/HLS | 多设备 path、录像配置 |
| `server/backend/app/main.py` | FastAPI、网页、API、WebSocket | 用户登录、设备管理、远程配置 |
| `server/backend/app/db.py` | SQLite 初始化和报警事件读写 | 数据迁移、分页查询 |
| `server/backend/app/mqtt_worker.py` | 订阅 `luckfox/security/events` | MQTT 鉴权、断线重连日志 |

## 资源约束策略

- 当前 person/fire/smoke 模型输入尺寸为 `320x320`。
- 当前检测类别为 `fire`、`smoke` 和 `person`。
- 当前稳定检出类别为 `person`；fire/smoke 需要板端摄像头域数据重新训练。
- 主进程内使用后台异步推理任务，避免 `NV12→RGB` 和 RKNN 推理阻塞 30fps 推流主循环。
- 告警图片、日志和 MQTT 上报都做限频，减少 eMMC 写入、数据库写入和误报风暴。
- 板端只部署 `.rknn`、标签文件、可执行程序和配置文件，不放训练数据和大模型源文件。
- 推流采用 VI→VENC 直通路径；只有 HUD/检测框会写 Y 平面，UV 色度保持 ISP 原样输出。

## 当前里程碑

1. `M0` ✅：仓库、目录、Git、文档骨架。
2. `M1` ✅：APP 可在 PC/虚拟机编译运行，能读取配置并走完整占位流程。
3. `M2` ✅：板端手动部署，确认程序可执行、配置路径正确。
4. `M3` ✅：YOLOv8n → RKNN 转换，C++ detector 集成 RKNN Runtime（预/后处理完整）。
5. `M4` ✅：摄像头实时输入跑通（RKMPI/VI + NV12）。
6. `M5` ✅：RTSP 推流 + rkaiq ISP 色彩校准（VI→VENC 直通路径）。
7. `M6` ✅：30fps RTSP、异步推理、每帧 HUD/检测框叠加。
8. `M7` ✅：检测事件本地 JPEG 保存，图片带检测框和时间戳。
9. `M8` ✅：Linux 上位服务器 MVP，MediaMTX WebRTC/HLS + FastAPI/MQTT/SQLite/WebSocket，网页视频画面和报警列表已验证。
