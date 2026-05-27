# Luckfox Pico Ultra W 边缘 AI 安防检测终端

这是一个面向 Luckfox Pico Ultra W / RV1106 的边缘 AI 安防检测项目框架。当前目标是先把工程分层搭好，后续逐步接入摄像头、RKNN 模型、检测逻辑、告警输出和板端自启动。

## 硬件约束

- 开发板：Luckfox Pico Ultra W
- 芯片：Rockchip RV1106
- 内存：256 MB RAM
- 存储：8 GB eMMC
- 网络：板载 Wi-Fi

因为内存较小，项目默认采用轻量方案：小模型、低分辨率输入、单进程主循环、日志限量保存。

## 项目分层

```text
.
├── docs/                 # 文档层：板卡、环境、模型、应用、部署、测试说明
├── models/               # 模型层：原始模型、ONNX、RKNN、标签文件
├── app/                  # 应用 APP 层：检测主程序源码、资源、运行日志目录
├── scripts/              # 脚本层：主机端、板端、模型转换、部署脚本
├── test_images/          # 测试图片层：原始测试图、预期结果、实际输出
├── config/               # 配置层：应用配置、systemd 配置样例
├── deploy/               # 部署层：rootfs overlay、自启动服务文件
└── third_party/          # 第三方 SDK 或依赖占位目录
```

## 当前框架状态

- 文档层：已建立总体架构、板卡、环境、模型、APP、部署、测试文档目录。
- 模型层：✅ YOLOv8n ONNX 已导出，RKNN INT8 已转换（9.1MB, 320x320），转换脚本就绪。
- 应用 APP 层：✅ C++ detector 已接入 RKNN Runtime（rknn_init/run/outputs_get + 预/后处理），host + RV1106 双平台编译通过。
- 部署层：已预留 systemd 服务文件和部署脚本。
- Git：已初始化仓库，构建产物、日志、大模型文件和 SDK 目录默认不提交。

核心说明入口：

- [总体架构](docs/00_architecture/README.md)
- [开发路线图](docs/ROADMAP.md)
- [模型说明](docs/03_model/README.md)
- [APP 说明](docs/04_app/README.md)
- [部署说明](docs/05_deploy/README.md)

## 推荐开发路线

1. 准备 Luckfox SDK，先理解它提供的交叉编译工具链、板级系统构建、摄像头/NPU/RKNN 运行库。
2. 用 C/C++ 写一个最小命令行 APP，先能读取配置并输出运行状态。
3. 先用测试图片跑通人像检测和火焰检测，不急着接摄像头。
4. 把模型转换为 RV1106 可用的 RKNN 格式。
5. 在板子上跑通单张图片检测和图片保存告警。
6. 再接入摄像头实时检测。
7. 逐步加入 GPIO 告警、MQTT 告警、日志、自启动服务。
8. 后期再接入喇叭，做声音播放告警。

## SDK 和普通 Linux 镜像的区别

普通 Linux 镜像主要用于“让板子启动并运行系统”；Luckfox SDK 更像是“给这块板子做开发和定制系统的工具箱”。

它通常会提供：

- 交叉编译工具链：在 PC 上编译能在 RV1106 板子上运行的 C/C++ 程序。
- 板级系统构建能力：定制内核、驱动、rootfs、启动脚本。
- 硬件相关库和示例：摄像头、ISP、NPU、RKNN Runtime、GPIO 等。
- 打包烧录工具：生成适合 Luckfox Pico Ultra W 的固件或文件系统。

所以你现在可以先不急着深入 SDK，第一阶段只需要知道：后续 C/C++ APP 要真正调用摄像头和 NPU，基本离不开 SDK 里的头文件、库和示例。

## 初期建议

- APP 层使用 C/C++，先做命令行程序。
- 模型优先选择 YOLOv5n / YOLOv8n / MobileNet-SSD 这类小模型。
- 第一阶段类别先聚焦 `person` 和 `fire`。
- 输入分辨率先从 320x320 开始，确认速度和内存后再调整。
- 不要一开始做复杂 Web 后台，先做单张图片检测更容易定位问题。
- 日志和告警图片写入 eMMC 要控制大小，避免长期运行写爆存储。

## 已确认方向

- 板端 APP：C/C++。
- 检测目标：人像检测、火焰检测。
- 告警方式：保存图片、GPIO、MQTT。
- 后期扩展：喇叭声音播放。

## 下一步

下一步建议先完成 C/C++ APP 的最小可运行版本：能读取配置、识别输入模式、加载模型路径配置，并预留 RKNN 推理、图片保存、GPIO、MQTT、喇叭告警接口。

当前最近目标是 `M1`：在开发机或 Linux 虚拟机完成 CMake 构建，并让程序用单张测试图片跑完整占位流程。
