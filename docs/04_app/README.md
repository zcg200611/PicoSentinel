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

## 当前 APP 流程

```text
main.cpp
  读取配置
  创建 SecurityTerminalApp
    ↓
runtime.cpp
  根据 input.mode 分发 image/camera
    ↓
image_source.cpp
  打开输入源并输出 ImageFrame
    ↓
detector.cpp
  当前为 RKNN 占位，后续接真实推理
    ↓
alarm.cpp
  根据检测结果触发保存图片、GPIO、MQTT、音频占位接口
```

## 当前占位和后续实现

| 模块 | 当前状态 | 下一步 |
| --- | --- | --- |
| 图片输入 | 已通过 stb_image.h 实现 RGB 加载（无 OpenCV 依赖），bilinear resize + letterbox + NCHW 归一化 | 可选：板端 RGA 硬件加速 resize |
| 摄像头输入 | 只打印设备路径 | M4：确认 `/dev/video*`，接 V4L2 |
| RKNN 检测 | ✅ 已完整实现：rknn_init 加载模型，preprocess + rknn_run + postprocess（bbox解码/NMS/坐标反算），区分 host/rv1106 编译 | 板端实测 person 检测效果 |
| 告警保存 | 打印保存路径 | 保存检测框标注图片 |
| GPIO/MQTT/音频 | 预留接口 | 板端验证后逐个接入 |

## 目录说明

- `app/src/`：源码。
- `app/include/`：头文件。
- `app/assets/`：运行资源。
- `app/logs/`：运行日志，本目录不建议提交大量日志文件。
