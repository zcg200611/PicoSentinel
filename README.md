# Luckfox Pico Ultra W 边缘 AI 安防检测终端

这是一个面向 Luckfox Pico Ultra W / RV1106 的边缘 AI 安防检测终端。当前已跑通板端 RKMPI/VI 摄像头输入、rkaiq ISP 色彩校准、RKNN 推理、RTSP/H.264 30fps 推流、每帧 HUD/检测框叠加、检测事件本地保存、MQTT 报警上报、GPIO LED 本地告警，以及 Linux 上位服务器 WebRTC/HLS 视频展示和报警网页。

当前工程已完成边缘端和服务端的核心闭环。模型侧已接入 `person/fire/smoke` 三类 `320x320` RKNN，person 在板端验证正常；fire/smoke 已确认存在训练图分布与 SC3336/rkaiq 摄像头输出分布不一致的问题，需要使用板端实拍数据重新训练或微调后继续推进。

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

## 当前系统状态

- 文档层：已建立总体架构、板卡、环境、模型、APP、部署、测试文档目录。
- 模型层：✅ 自训练 YOLOv8n person/fire/smoke 模型已转换为 RKNN INT8 raw-head 模型，当前主线输入 `320x320`。
- 应用 APP 层：✅ C++ detector 已接入 RKNN Runtime，支持 RKMPI/VI 实时摄像头输入和 RTSP 推流。
- 推流层：✅ rkaiq + RKMPI/VI + VENC + librtsp 已验证，`576x324`、`30fps`，VLC 和网页可观看。
- 显示层：✅ 直通路径每帧叠加 `FPS/DET/ALM` HUD 和检测框，稳定不闪。
- 告警层：✅ 检测事件保存为本地 JPEG，图片带检测框和时间戳。
- MQTT 层：✅ 板端发布到 `luckfox/security/events`，Windows Mosquitto `172.32.0.100:1883` 已验证。
- GPIO 层：✅ GPIO32 对应 `/dev/gpiochip1` line `0`，低电平点亮 LED；异步脉冲不阻塞 30fps 推流。
- 服务端层：✅ `server/` 已跑通 `RTSP → MediaMTX → WebRTC/HLS` 和 `MQTT → FastAPI → SQLite → WebSocket → 网页报警列表`。
- 网页层：✅ `http://192.168.126.128:8000` 已验证视频画面和报警列表。
- 部署层：✅ 提供交叉编译脚本和板端部署脚本，部署路径 `/opt/luckfox-ai-security/`。
- 自启动：✅ 开机启动 Wi-Fi 和程序的用户脚本已编写成功。
- 当前限制：⚠️ person 检测在板端有效；fire/smoke 经板端摄像头域后 ONNX 输出已明显衰减，需要采集板端实拍样本重新训练。
- Git：已初始化仓库，构建产物、日志、大模型文件和 SDK 目录默认不提交。

核心说明入口：

- [总体架构](docs/00_architecture/README.md)
- [开发路线图](docs/ROADMAP.md)
- [项目日志](docs/PROJECT_LOG.md)
- [上位服务器说明](docs/07_server/README.md)
- [模型说明](docs/03_model/README.md)
- [APP 说明](docs/04_app/README.md)
- [部署说明](docs/05_deploy/README.md)

## 当前运行链路

```text
SC3336 摄像头
  ↓
Luckfox Pico Ultra W / RV1106
  ↓
RKMPI/VI + rkaiq + RKNN person/fire/smoke 推理
  ├── RTSP: rtsp://172.32.0.93:8554/live/0
  ├── 本地 JPEG: /opt/luckfox-ai-security/logs/events
  ├── GPIO LED: /dev/gpiochip1 line 0，低电平有效
  └── MQTT: luckfox/security/events → 172.32.0.100:1883
       ↓
Linux 上位服务器
  ├── MediaMTX → WebRTC/HLS
  └── FastAPI → SQLite → WebSocket → Web
       ↓
浏览器: http://192.168.126.128:8000
```

## 常用验证入口

- 板端 RTSP：`rtsp://172.32.0.93:8554/live/0`
- 上位服务器 Web：`http://192.168.126.128:8000`
- MediaMTX WebRTC：`http://192.168.126.128:8889/luckfox0`
- MediaMTX HLS：`http://192.168.126.128:8888/luckfox0`
- MQTT broker：`172.32.0.100:1883`
- MQTT topic：`luckfox/security/events`
- 板端配置：`config/app/security-terminal.ini`

## 已验证开发路线

1. 使用 Luckfox SDK 交叉编译 APP。
2. 使用 `camera_device = rkmpi` 走 rkaiq + RKMPI/VI 摄像头链路。
3. 使用 `backend = rtsp` 走 RKMPI/VENC H.264 推流。
4. 使用 VLC 打开 `rtsp://172.32.0.93:8554/live/0` 验证实时画面。
5. 当前 RKNN 类别为 `fire`、`smoke` 和 `person`。person 已在板端正常检出，fire/smoke 需要板端实拍数据重新训练后继续验证。
6. 使用 `server/` 在 Linux 上位服务器部署 MediaMTX、FastAPI、SQLite、WebSocket 和网页。
7. 后续推进板端摄像头域数据采集、fire/smoke 重新训练、长期稳定性、用户登录、录像回放和远程配置。

## SDK 和普通 Linux 镜像的区别

普通 Linux 镜像主要用于“让板子启动并运行系统”；Luckfox SDK 更像是“给这块板子做开发和定制系统的工具箱”。

它通常会提供：

- 交叉编译工具链：在 PC 上编译能在 RV1106 板子上运行的 C/C++ 程序。
- 板级系统构建能力：定制内核、驱动、rootfs、启动脚本。
- 硬件相关库和示例：摄像头、ISP、NPU、RKNN Runtime、GPIO 等。
- 打包烧录工具：生成适合 Luckfox Pico Ultra W 的固件或文件系统。

当前板端 APP 已经依赖 SDK 里的摄像头、ISP、NPU、RKMPI/VENC 和 RKNN Runtime 相关头文件与库。后续修改摄像头、编码、GPIO 或 NPU 推理路径时，需要优先参考 Luckfox SDK 与 Rockchip 示例。

## 当前模型边界

- 当前 RKNN 来自自训练 person/fire/smoke YOLOv8n，类别顺序为 `fire`、`smoke`、`person`。
- 当前主线模型输入分辨率为 `320x320`，摄像头输出为 `576x324`。
- 320×320 三类模型经 70 张校准图量化后，person 在板端验证到 `score=0.919`。
- fire/smoke 的问题发生在 RKNN 之前：同一张训练图直接输入 ONNX 可检出 fire，经板端 SC3336/rkaiq 摄像头管道后再输入 ONNX，fire/smoke 分数下降到接近 0。
- 当前代码已提供摄像头域训练采样功能：`enable_sample_image`、`sample_dir`、`sample_interval_seconds`。
- 日志、告警图片、训练采样图片和 MQTT 上报都需要限频，避免长期运行写爆 eMMC 或数据库。

## 已确认方向

- 板端 APP：C/C++。
- 当前模型类别：`fire`、`smoke`、`person`。
- 当前稳定检测目标：`person`。
- 待重新训练目标：`fire`、`smoke`。
- 告警方式：保存图片、GPIO LED、MQTT。
- 服务端方式：MediaMTX、FastAPI、SQLite、WebSocket、MQTT。
- 后期扩展：多设备管理、报警截图上传、录像回放、用户登录、远程配置阈值、喇叭声音播放。

## 下一步

项目暂停前建议后续从以下方向恢复：

- 开启 `enable_sample_image = true`，采集板端 SC3336/rkaiq 摄像头域样本。
- 用板端实拍 fire/smoke/person/negative 样本重新训练或微调 `320x320` 三类模型。
- 重新导出 ONNX，并用板端实拍样本重新做 RKNN INT8 校准。
- 复测 fire/smoke 召回率、误报率、多人检测效果、推理耗时和 30fps 推流稳定性。
- 增加长时间运行测试，继续观察内存、CPU、eMMC 写入和网络重连。
- 固化 systemd/init.d 自启动部署文档。
- 扩展多设备管理、报警截图上传、录像回放、用户登录和远程配置阈值。
