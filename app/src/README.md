# 板端 APP 源码目录

这里放 C/C++ 主程序。

当前已经建立最小骨架：

- `main.cpp`：程序入口。
- `config.cpp`：读取 INI 配置。
- `detector.cpp`：RKNN 检测器占位。
- `alarm.cpp`：图片保存、GPIO、MQTT、音频告警占位。

建议第一版先实现单张图片检测，再接入摄像头实时检测。
