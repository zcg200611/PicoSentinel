# 应用 APP 说明

本目录记录板端 C/C++ 检测程序设计。

## 初版 APP 职责

1. 读取配置文件。
2. 加载 RKNN 模型。
3. 读取测试图片或摄像头图像。
4. 执行预处理。
5. 调用 NPU 推理。
6. 执行后处理。
7. 输出人像和火焰检测结果。
8. 保存告警图片。
9. 触发 GPIO 告警。
10. 发送 MQTT 告警。
11. 预留喇叭声音播放接口。

## 初期建议

先实现“单张图片检测”，再扩展到“摄像头实时检测”。这样更容易判断问题来自模型、图片、预处理还是摄像头。

## 推荐模块划分

- `main.cpp`：程序入口。
- `config.*`：读取配置。
- `runtime.*`：串联 APP 主流程，按输入模式调度检测和告警。
- `image_source.*`：封装单张图片输入，后续扩展摄像头输入。
- `detector.*`：封装 RKNN 模型加载和推理。
- `alarm.*`：统一处理保存图片、GPIO、MQTT、喇叭告警。
- `gpio_alarm.*`：GPIO 输出控制。
- `mqtt_alarm.*`：MQTT 上报。
- `audio_alarm.*`：后期喇叭播放。

## 当前 APP 流程（摄像头 + 推流模式）

```text
main.cpp
  读取配置
  创建 SecurityTerminalApp
    ↓
runtime.cpp
  初始化 Detector → ImageSource → Streamer
    主循环：
      1. source.read()    → 获取一帧（VI/V4L2）
      2. detector.detect() → NPU 推理（间隔执行）
      3. alarm.handle()    → 告警处理
      4. streamer.push()   → RTSP 推流
          ├─ 直通路径: VI 原生帧 → VENC（零拷贝）
          └─ fallback: NV12 copy → 画框/HUD → VENC
```

## 当前模块状态

| 模块 | 当前状态 | 下一步 |
| --- | --- | --- |
| 图片输入 | ✅ stb_image 加载 | — |
| 摄像头输入（V4L2） | ✅ /dev/video11 NV12 采集 | — |
| 摄像头输入（VI） | ✅ rkaiq + RKMPI VI 硬件采集 | 当前使用中 |
| rkaiq ISP 3A | ✅ AWB/AE/CCM 加载 SC3336 IQ | — |
| RKNN 检测 | ✅ 完整推理：rknn_init → preprocess → rknn_run → postprocess | 板端实测调优 |
| VENC H.264 编码 | ✅ gop=1 all-intra 硬件编码 | — |
| RTSP 推流 | ✅ Rockchip librtsp 服务器 | 直通路径检测框叠加 |
| MJPEG/HTTP | ✅ libjpeg NV12→JPEG 推流 | — |
| 软件 WB 修正 | ✅ U/V 通道偏移修正（fallback 路径） | — |
| HUD 显示 | ✅ FPS/DET/ALM/WB（fallback 路径叠加） | 直通路径叠加 |
| 告警保存 | 打印保存路径 | 保存检测框标注图片 |
| GPIO/MQTT/音频 | 预留接口 | 板端验证后逐个接入 |

## 目录说明

- `app/src/`：源码。
- `app/include/`：头文件。
- `app/assets/`：运行资源。
- `app/logs/`：运行日志，本目录不建议提交大量日志文件。
