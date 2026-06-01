# 总体架构

本项目按“文档层、模型层、应用 APP 层”推进。当前阶段先把边界搭清楚，后续每次只替换一小块实现，方便在内存较小的 Luckfox Pico Ultra W 上定位问题。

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
  ├── detector.detect() → NPU 推理（每 N 帧一次）
  ├── alarm.handle_event() → GPIO/保存图片
  └── streamer.push() → 推流到客户端
      ├── 直通路径：VI 原生帧 → VENC（零拷贝，无 HUD）
      └── 拷贝路径：NV12 copy → 画框 → VENC（有 HUD）
  ↓
信号退出或达到最大帧数
```

## APP 模块边界

| 模块 | 当前职责 | 后续替换点 |
| --- | --- | --- |
| `config.*` | 读取 ini 配置 | 增加参数校验和默认值说明 |
| `runtime.*` | 串联主流程 | 增加实时循环、信号退出、状态码 |
| `image_source.*` | 抽象图片/摄像头输入 | ✅ RKMPI/VI + rkaiq 硬件加速路径 |
| `detector.*` | ✅ RKNN Runtime 推理 + 预/后处理 | 板端实测调优 |
| `streamer.*` | ✅ H.264 VENC 编码 + RTSP/MJPEG 推流 | 直通路径检测框叠加 |
| `alarm.*` | 告警输出总入口 | 接入文件保存、GPIO、MQTT、音频播放 |

## 资源约束策略

- 默认输入尺寸从 `320x320` 开始。
- 第一阶段只做 `person` 和 `fire` 两类。
- 主程序保持单进程，先避免复杂多线程。
- 告警图片、日志和 MQTT 上报都做限频，减少 eMMC 写入和误报风暴。
- 板端只部署 `.rknn`、标签文件、可执行程序和配置文件，不放训练数据和大模型源文件。
- 推流采用 VI→VENC 零拷贝直通路径，CPU 不参与帧数据拷贝。

## 当前里程碑

1. `M0` ✅：仓库、目录、Git、文档骨架。
2. `M1` ✅：APP 可在 PC/虚拟机编译运行，能读取配置并走完整占位流程。
3. `M2` ✅：板端手动部署，确认程序可执行、配置路径正确。
4. `M3` ✅：YOLOv8n → RKNN 转换，C++ detector 集成 RKNN Runtime（预/后处理完整）。
5. `M4` ✅：摄像头实时输入跑通（V4L2 + NV12 采集）。
6. `M5` ✅：RTSP 推流 + rkaiq ISP 色彩校准（VI→VENC 直通路径）。
7. `M6`：检测框叠加、告警保存、GPIO、MQTT、自启动稳定运行。
