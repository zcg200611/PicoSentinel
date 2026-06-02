# 板端 APP 源码目录

这里放 C/C++ 主程序。

当前 APP 已接入板端实时检测链路：

- `main.cpp`：程序入口。
- `config.cpp`：读取 INI 配置。
- `runtime.cpp`：摄像头主循环、异步推理、RTSP 推流调度。
- `image_source.cpp`：RKMPI/VI、V4L2 和图片输入。
- `detector.cpp`：RKNN 检测器和 YOLOv8 raw-head 后处理。
- `alarm.cpp`：检测帧 JPEG 保存、GPIO、MQTT、音频告警接口。

检测到目标后，当前会按 `save_dir` 保存带红色检测框的 JPEG 图片。
