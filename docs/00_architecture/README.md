# 总体架构

本项目按“文档层、模型层、应用 APP 层”推进。当前已跑通 RV1106 板端摄像头、RKNN person 检测、RTSP 推流和 HUD/检测框叠加。后续主要工作是告警输出、自启动和 fire 自定义模型。

## 三层职责

```text
文档层 docs/
  记录板卡信息、SDK 环境、模型路线、APP 设计、部署和测试方法。

模型层 models/ + scripts/model/
  管理原始模型、ONNX 中间模型、RKNN 板端模型、标签文件和转换脚本。

应用 APP 层 app/ + config/
  运行在板端，负责读取配置、输入图像、调用检测器、触发告警和输出日志。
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
| `detector.*` | RKNN Runtime 推理 + YOLOv8 raw-head 后处理 | 接入 fire 自定义模型后更新类别映射 |
| `streamer.*` | H.264 VENC 编码 + RTSP/MJPEG 推流 | 长时间稳定性调优 |
| `alarm.*` | 告警输出总入口 | 接入真实保存、GPIO、MQTT、音频播放 |

## 资源约束策略

- 默认输入尺寸从 `320x320` 开始。
- 当前只可靠检测 COCO `person`，`fire` 需要自定义模型。
- 主进程内使用后台异步推理任务，避免 `NV12→RGB` 和 RKNN 推理阻塞 30fps 推流主循环。
- 告警图片、日志和 MQTT 上报都做限频，减少 eMMC 写入和误报风暴。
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
8. `M7`：告警保存、GPIO、MQTT、音频、自启动和长时间稳定运行。
