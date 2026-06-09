# 应用 APP 说明

本目录记录板端 C/C++ 检测程序设计。

## 当前 APP 职责

1. 读取配置文件。
2. 加载 RKNN 模型。
3. 读取测试图片或摄像头图像。
4. 执行预处理。
5. 调用 NPU 推理。
6. 执行后处理。
7. 输出 fire/smoke 检测结果。
8. RTSP/H.264 实时推流。
9. 在推流画面上叠加 `FPS/DET/ALM` HUD 和检测框。
10. 保存检测事件 JPEG，预留 GPIO、MQTT、喇叭声音播放接口。

## 当前运行模式

当前主运行模式是 `camera + rtsp`：

- 摄像头输入：RKMPI/VI，`576x324`，`30fps`。
- ISP 色彩：rkaiq 加载 `/etc/iqfiles` 中的 SC3336 IQ 文件。
- 推流：RKMPI/VENC H.264 + Rockchip librtsp。
- 推理：后台异步执行 `NV12→RGB → RKNN`，避免阻塞 30fps 推流主循环。
- 叠加：每帧在 VI 原生帧 Y 平面绘制 HUD 和检测框。

## 推荐模块划分

- `main.cpp`：程序入口。
- `config.*`：读取配置。
- `runtime.*`：串联 APP 主流程，按输入模式调度检测和告警。
- `image_source.*`：封装单张图片输入，后续扩展摄像头输入。
- `detector.*`：封装 RKNN 模型加载和推理。
- `alarm.*`：统一处理保存图片、GPIO、MQTT、喇叭告警。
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
      2. async detect      → 后台 NV12→RGB + NPU 推理（间隔提交）
      3. alarm.handle()    → 检测完成后处理告警
      4. streamer.push()   → RTSP 推流
          ├─ 直通路径: VI 原生帧 → HUD/框 → VENC
          └─ fallback: NV12 copy → HUD/框 → VENC/MJPEG
```

## 当前模块状态

| 模块 | 当前状态 | 下一步 |
| --- | --- | --- |
| 图片输入 | ✅ stb_image 加载 | — |
| 摄像头输入（V4L2） | ✅ /dev/video11 NV12 采集 fallback | 当前主路径使用 VI |
| 摄像头输入（VI） | ✅ rkaiq + RKMPI VI 硬件采集 | 当前使用中 |
| rkaiq ISP 3A | ✅ AWB/AE/CCM 加载 SC3336 IQ | — |
| RKNN 检测 | ✅ fire/smoke：rknn_init → preprocess → rknn_run → postprocess | 板端精度和耗时待复测 |
| VENC H.264 编码 | ✅ gop=1 all-intra 硬件编码 | — |
| RTSP 推流 | ✅ Rockchip librtsp，`576x324@30fps` | 长时间稳定性测试 |
| MJPEG/HTTP | ✅ libjpeg NV12→JPEG 推流 | — |
| 软件 WB 修正 | ✅ U/V 通道偏移修正（fallback 路径） | — |
| HUD 显示 | ✅ FPS/DET/ALM，每帧叠加，画面不闪 | — |
| 告警保存 | ✅ 保存带检测框和时间戳的 JPEG 图片到 `save_dir` | 后续云端上传 |
| GPIO | 已接入 | `/dev/gpiochip1` line `0`，低电平点亮 LED，异步脉冲待板端验证 |
| MQTT | 已接入 | 发布到 `luckfox/security/events`，网页链路已验证 |
| 音频 | 预留接口 | 板端接入扬声器后实现 |

## 目录说明

- `app/src/`：源码。
- `app/include/`：头文件。
- `app/assets/`：运行资源。
- `app/logs/`：运行日志，本目录不建议提交大量日志文件。
