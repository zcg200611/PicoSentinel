# Luckfox Pico Ultra W 边缘 AI 安防检测终端

这是一个面向 Luckfox Pico Ultra W / RV1106 的边缘 AI 安防检测终端。当前已跑通板端 RKMPI/VI 摄像头输入、rkaiq ISP 色彩校准、RKNN person 检测、RTSP/H.264 推流、每帧 HUD/检测框叠加和检测事件本地保存。下一阶段扩展 Linux 上位服务器：MediaMTX 承接 RTSP 并输出 WebRTC/HLS，FastAPI 通过 MQTT 接收报警并推送到网页。

## 硬件约束

- 开发板：Luckfox Pico Ultra W
- 芯片：Rockchip RV1106
- 内存：256 MB RAM
- 存储：8 GB eMMC
- 网络：板载 Wi-Fi

因为内存较小，项目默认采用轻量方案：小模型、低分辨率输入、VI→VENC 直通推流、异步推理、日志限量保存。

## 项目分层

```text
.
├── docs/                 # 文档层：板卡、环境、模型、应用、部署、测试说明
├── models/               # 模型层：原始模型、ONNX、RKNN、标签文件
├── app/                  # 应用 APP 层：检测主程序源码、资源、运行日志目录
├── server/               # 上位服务器：MediaMTX 配置、FastAPI、SQLite、WebSocket、网页
├── scripts/              # 脚本层：主机端、板端、模型转换、部署脚本
├── test_images/          # 测试图片层：原始测试图、预期结果、实际输出
├── config/               # 配置层：应用配置、systemd 配置样例
├── deploy/               # 部署层：rootfs overlay、自启动服务文件
└── third_party/          # 第三方 SDK 或依赖占位目录
```

## 当前框架状态

- 文档层：已建立总体架构、板卡、环境、模型、APP、部署、测试文档目录。
- 模型层：✅ YOLOv8n COCO person 模型已转换为 RKNN INT8 raw-head 模型，输入 `320x320`。
- 应用 APP 层：✅ C++ detector 已接入 RKNN Runtime，支持 RKMPI/VI 实时摄像头输入和 RTSP 推流。
- 推流层：✅ rkaiq + RKMPI/VI + VENC + librtsp 已验证，`576x324`、`30fps`、VLC 可观看。
- 显示层：✅ 直通路径每帧叠加 `FPS/DET/ALM` HUD 和检测框，稳定不闪。
- 告警层：✅ 检测事件保存为本地 JPEG，图片带检测框和时间戳。
- 服务端层：已建立 `server/` 初始骨架，规划 `RTSP → MediaMTX → WebRTC/HLS` 和 `MQTT → FastAPI → SQLite → WebSocket`。
- 部署层：✅ 提供交叉编译脚本和板端部署脚本，部署路径 `/opt/luckfox-ai-security/`。
- Git：已初始化仓库，构建产物、日志、大模型文件和 SDK 目录默认不提交。

核心说明入口：

- [总体架构](docs/00_architecture/README.md)
- [开发路线图](docs/ROADMAP.md)
- [项目日志](docs/PROJECT_LOG.md)
- [上位服务器说明](docs/07_server/README.md)
- [模型说明](docs/03_model/README.md)
- [APP 说明](docs/04_app/README.md)
- [部署说明](docs/05_deploy/README.md)

## 推荐开发路线

1. 使用 Luckfox SDK 交叉编译 APP。
2. 使用 `camera_device = rkmpi` 走 rkaiq + RKMPI/VI 摄像头链路。
3. 使用 `backend = rtsp` 走 RKMPI/VENC H.264 推流。
4. 使用 VLC 打开 `rtsp://172.32.0.93:8554/live/0` 验证实时画面。
5. 当前检测目标为 COCO `person`。火焰检测需要替换为包含 `fire` 类的自定义模型。
6. 使用 `server/` 在 Linux 上位服务器部署 MediaMTX、FastAPI、SQLite、WebSocket 和网页。
7. 后续逐步完善 MQTT 上报、GPIO、音频、systemd 自启动、用户登录、录像回放和远程配置。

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
- 当前模型只可靠输出 `person`，`models/labels/security_labels.txt` 中的 `fire` 是预留标签。
- 输入分辨率使用 `320x320`，摄像头输出使用 `576x324`。
- Web 后台从轻量服务端开始：MediaMTX 负责视频协议转换，FastAPI 负责报警数据和网页。
- 日志和告警图片写入 eMMC 要控制大小，避免长期运行写爆存储。

## 已确认方向

- 板端 APP：C/C++。
- 当前检测目标：COCO `person`。
- 待接入检测目标：`fire` 自定义模型。
- 告警方式：保存图片、GPIO、MQTT。
- 服务端方式：MediaMTX、FastAPI、SQLite、WebSocket、MQTT。
- 后期扩展：多设备管理、报警截图上传、录像回放、用户登录、远程配置阈值、喇叭声音播放。

## 下一步

下一步建议推进服务端 MVP 和板端 MQTT：

- 验证 MediaMTX 拉取 `rtsp://172.32.0.93:8554/live/0` 并通过 WebRTC 展示。
- 启动 FastAPI 和 MQTT broker，用测试消息验证 SQLite 入库和 WebSocket 推送。
- 修改板端 `alarm.cpp`，将检测事件发布到 `luckfox/security/events`。
- 接入包含 `fire` 类的自定义 RKNN 模型，并更新后处理类别映射。
- 增加长时间运行测试和 systemd 自启动脚本。
