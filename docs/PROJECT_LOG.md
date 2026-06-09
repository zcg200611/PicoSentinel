# 项目日志

## 2026-06-04：上位服务器架构立项

### 已确认板端状态

- 板端硬件：Luckfox Pico Ultra W / RV1106 / SC3336。
- 摄像头链路：SC3336 → rkaiq → RKMPI/VI → VENC。
- 推流地址：`rtsp://172.32.0.93:8554/live/0`。
- 推流性能：`576x324@30fps`，RTSP 管道 `push/send_ok/get_ok/tx` 同步增长。
- 检测能力：当前 RKNN 模型类别包含 `fire`、`smoke` 和 `person`；板端稳定检出 `person`，`fire/smoke` 需要摄像头域样本重新训练。
- 画面叠加：左上角 `FPS/DET/ALM`，右上角日期时间到秒。
- 本地保存：检测到目标后保存 JPEG 到 `/opt/luckfox-ai-security/logs/events`，图片带检测框和时间戳。

### 新目标架构

```text
SC3336 摄像头
  ↓
Luckfox Pico Ultra
  ↓
板端推理、画框、报警判断
  ↓
RTSP 视频流：rtsp://板子IP:8554/live/0
  ↓
Linux 上位服务器 MediaMTX
  ↓
WebRTC / HLS
  ↓
浏览器网页显示视频

Luckfox Pico Ultra
  ↓
MQTT 上报报警信息
  ↓
FastAPI 后端
  ↓
SQLite 数据库
  ↓
WebSocket 推送
  ↓
网页实时显示报警、检测框、时间、类别、置信度、串口状态
```

### 本轮工程决策

- 新增 `server/` 目录，服务端源码与板端 `app/` 分离。
- 视频网页路径采用 `RTSP → MediaMTX → WebRTC`，保留 HLS 作为低兼容风险回退路径。
- 报警链路采用 `MQTT → FastAPI → SQLite → WebSocket → Web`。
- 初始设备 ID 固定为 `luckfox-001`。
- 初始 MediaMTX path 固定为 `luckfox0`。
- 初始网页直接嵌入 MediaMTX WebRTC 页面，后续再替换为自定义 WebRTC JS 播放器。
- 先写日志和交接文档，再进入板端 MQTT 发布实现。

### 当前边界

- 板端 MQTT 发布代码已接入，`config/app/security-terminal.ini` 已设置 `enable_mqtt = true` 和 `mqtt_host = 172.32.0.100`。
- 服务端已定义接收协议和数据库结构，板端真实 MQTT 事件已完成入库验证。
- M8 全链路已完成：板端推流、检测、告警、MQTT、MediaMTX、FastAPI、SQLite、WebSocket、网页视频和报警列表均已验证。
- 多设备管理、报警截图上传、录像回放、用户登录、远程配置阈值、systemd 自启动是后续里程碑。

### 下一步执行顺序

1. 固化服务端和板端启动流程。
2. 接入 GPIO 告警并做板端验证。
3. 做 MQTT 断网/重连测试。
4. 增加 systemd 服务：`luckfox-server.service`、`mediamtx.service`、`mosquitto.service`、板端 `luckfox-ai-security`。

## 2026-06-04：服务端首次启动问题修复

### MediaMTX

- 启动版本：`v1.11.3`。
- 问题：`json: unknown field "hlsAllowOrigins"`。
- 原因：`v1.11.3` 使用单数 CORS 字段。
- 修复：
  - `hlsAllowOrigins` → `hlsAllowOrigin`
  - `webrtcAllowOrigins` → `webrtcAllowOrigin`

### FastAPI / MQTT

- FastAPI HTTP 服务可正常启动。
- MQTT worker 首次连接 `127.0.0.1:1883` 时，如果本机没有 MQTT broker，会出现 `ConnectionRefusedError`。
- 修复：MQTT worker 增加连接失败容错和退避重试，broker 未启动时不影响 FastAPI HTTP、网页和 WebSocket。
- 当前退避序列：`5s → 10s → 20s → 40s → 60s`，到 60 秒后收敛。
- 环境要求：Linux 服务器安装并启动 `mosquitto`，或通过环境变量指定远程 broker：

```sh
export LUCKFOX_MQTT_HOST=127.0.0.1
export LUCKFOX_MQTT_PORT=1883
```

### MediaMTX RTSP 源地址

- 当前 `server/mediamtx/mediamtx.yml` 显式写入 `rtsp://172.32.0.93:8554/live/0`。
- 如果板端 IP 变化，需要修改 `paths.luckfox0.source`。
- 后续可增加配置生成脚本，从 `LUCKFOX_BOARD_RTSP_URL` 生成 MediaMTX 配置，避免手动改 YAML。

## 2026-06-04：板端 MQTT 发布接入

### 修改范围

- `alarm.cpp` 实现轻量 MQTT 3.1.1 QoS0 publish。
- 不新增板端第三方 MQTT C/C++ 库，避免交叉编译和部署额外动态库。
- `security-terminal.ini` 的 MQTT topic 对齐服务端：`luckfox/security/events`。
- 新增 `device_id = luckfox-001`，用于 MQTT payload。

### MQTT payload

每个检测目标发布一条 JSON：

```json
{
  "device_id": "luckfox-001",
  "event_time": "2026-06-04T14:30:05+08:00",
  "label": "person",
  "score": 0.780000,
  "bbox": {"x": 76, "y": 0, "width": 198, "height": 240},
  "frame_index": 120,
  "sequence": 120,
  "image_path": "/opt/luckfox-ai-security/logs/events/event_20260604_143005_frame120_seq120.jpg",
  "serial_status": "ok"
}
```

### 联调要求

- MQTT broker 已启动，当前 M8 联调使用 Windows Mosquitto `172.32.0.100:1883`。
- 板端配置：

```ini
enable_mqtt = true
mqtt_host = 172.32.0.100
mqtt_port = 1883
mqtt_topic = luckfox/security/events
device_id = luckfox-001
```

- 验证路径：板端日志 `MQTT alarm publish` → FastAPI SQLite 入库 → WebSocket 推送 → 网页报警列表刷新。

## 2026-06-04：M8 服务端联调修复

### 当前服务端状态

| 组件 | 端口 | 状态 |
| --- | --- | --- |
| Mosquitto broker | `1883` | 已运行，pub/sub 收发成功 |
| MediaMTX | `8554/8888/8889` | 已运行，HLS/WebRTC 就绪 |
| FastAPI | `8000` | 已运行，HTTP/API/WebSocket 正常 |
| SQLite | — | 已创建 `server/data/security.db`，表就绪 |
| Web 页面 | `8000` | 可访问，报警列表 API 返回空数组 |

### MQTT worker 修复

- 问题位置：`server/backend/app/mqtt_worker.py`。
- 问题原因：paho-mqtt 2.x 的 `on_connect` 回调中，`reason_code` 是 `ReasonCode` 对象，不能直接 `int(reason_code)`。
- 修复：新增 `is_success_reason()`，兼容 `reason_code == 0` 和字符串 `Success`。

### 剩余联调项

1. 发送测试 MQTT 消息，检查 SQLite 入库。
2. 打开 `http://localhost:8000`，确认报警列表渲染。
3. 验证 WebSocket 推送，确认页面自动刷新。
4. 板端部署 `enable_mqtt = true`，验证板端 → MQTT → FastAPI 全链路。

## 2026-06-04：MQTT 到 FastAPI 入库调度修复

### 问题

- MQTT 消息已到达 FastAPI 进程。
- `server/backend/app/mqtt_worker.py` 使用 `loop.call_soon_threadsafe(callback, payload)` 调用 `handle_alarm_payload`。
- `handle_alarm_payload` 是 async 函数，直接调用只会创建 coroutine 对象，不会执行。
- 日志出现：`RuntimeWarning: coroutine 'handle_alarm_payload' was never awaited`。

### 修复

- 使用 `asyncio.run_coroutine_threadsafe(callback(payload), loop)`。
- 增加 done callback，若入库或 WebSocket 广播失败，会打印 `MQTT worker warning: event handler failed`。

### 下一步验证

1. 发送 MQTT 测试消息。
2. 检查 `server/data/security.db` 是否新增记录。
3. 刷新或打开 `http://localhost:8000`，确认报警列表渲染。
4. 保持页面打开，再发送 MQTT 消息，确认 WebSocket 自动刷新。

## 2026-06-04：M8 数据链路打通

### 已验证链路

```text
MQTT publish
  ↓
Mosquitto broker
  ↓
FastAPI MQTT worker subscribe
  ↓
SQLite insert
  ↓
GET /api/events
```

### 验证结果

- Mosquitto broker：`127.0.0.1:1883` 已运行。
- MQTT worker：已连接并订阅 `luckfox/security/events`。
- SQLite：`server/data/security.db` 已入库 `id=1`。
- API：`GET /api/events` 返回正确数据。
- 入库字段：`device_id=luckfox-001`、`label=person`、`score=0.85`、`serial_status=ok`。
- bbox 测试消息使用 `w/h` 字段，后端已归一化为 `width/height`，保证网页显示宽高。

### 视频页面问题

- 当前网页视频 iframe 显示 `localhost 拒绝连接`。
- 原因：页面默认用浏览器侧 `location.hostname` 生成 `http://localhost:8889/luckfox0`。如果浏览器和 MediaMTX 不在同一个网络命名空间或端口未转发，`localhost` 会指向错误位置。
- 修复：FastAPI 新增 `/api/config`，网页从该接口读取 WebRTC 地址。
- 可通过环境变量设置：

```sh
export LUCKFOX_WEBRTC_BASE_URL=http://<MediaMTX服务器IP>:8889
```

### 当前边界

- 板端还未重新部署 MQTT 版本。
- 板端 → MQTT → FastAPI 全链路未测。
- 视频画面 WebRTC/HLS 页面展示未完成验证。

## 2026-06-04：M8 服务端数据链路验证完成

### 已验证状态

| 组件 | 状态 |
| --- | --- |
| MediaMTX | `8554/8888/8889/1935` 已运行 |
| Mosquitto broker | `1883` 已运行 |
| FastAPI | `8000` 已运行 |
| MQTT → SQLite 链路 | 已入库 4 条事件 |
| `/api/config` | 返回 `webrtc_base_url: 192.168.126.128:8889` |
| Web 页面 | `http://192.168.126.128:8000` 可访问 |

### 数据字段

- 测试事件已进入 SQLite。
- `bbox` 字段已统一为 `width/height`。
- Web 页面应能显示 4 条报警记录。

### 当时板端联调准备

- `config/app/security-terminal.ini` 已设置 `enable_mqtt = true`。
- `config/app/security-terminal.ini` 当前已改为 `mqtt_host = 172.32.0.100`。
- 重新部署板端后，验证路径为：板端检测到 `person` → MQTT publish → Mosquitto broker → FastAPI subscribe → SQLite insert → Web 页面刷新。

### 当时边界

- 该阶段仍未完成板端新版配置、WebRTC/HLS 页面画面和 WebSocket 自动刷新验证。
- 后续验证结果见下一节 `M8 全系统联调完成`。

## 2026-06-04：M8 全系统联调完成

### 完成状态

| 层 | 组件 | 状态 |
| --- | --- | --- |
| 板端 | 30fps 推流 + 检测 + 告警 | 已完成 |
| 网络 | USB → Windows Mosquitto | 已完成，`172.32.0.100:1883` |
| 服务端 | MediaMTX WebRTC/HLS | 已完成 |
| 服务端 | FastAPI + MQTT Worker | 已完成 |
| 服务端 | SQLite + WebSocket | 已完成 |
| 网页 | 视频画面 + 报警列表 | 已完成 |

### 当前地址

- 板端 RTSP：`rtsp://172.32.0.93:8554/live/0`。
- MQTT broker：`172.32.0.100:1883`。
- FastAPI/Web 页面：`http://192.168.126.128:8000`。
- MediaMTX WebRTC：`http://192.168.126.128:8889/luckfox0`。
- MediaMTX HLS：`http://192.168.126.128:8888/luckfox0`。

### 结论

M8 目标闭环已完成：板端 RTSP 视频进入 MediaMTX 后在网页显示；板端检测事件通过 MQTT 进入 FastAPI，写入 SQLite，并通过 WebSocket 更新网页报警列表。

## 2026-06-04：M9 本地 GPIO 告警接入

### 当前背景

- 网页端基本功能已实现。
- RTSP 流上传运行 40 分钟无中断。
- 开机启动 Wi-Fi 和程序的用户脚本已编写成功。
- 下一步进入本地 GPIO 告警验证。

### GPIO 接线

| 项目 | 当前值 |
| --- | --- |
| GPIO | `GPIO32` |
| 程序配置 | `/dev/gpiochip1` line `0` |
| 外设 | LED |
| 有效电平 | 低电平点亮，`active_high = false` |

### 代码策略

- `alarm.cpp` 已从占位日志改为真实 GPIO character device 输出。
- 不引入 `libgpiod`，直接使用 Linux GPIO ioctl，避免新增交叉编译依赖。
- 检测到目标时，请求 GPIO line，输出告警有效电平 200ms，再恢复非告警电平并释放 line。

### 板端验证结果

| 测试项 | 状态 | 详情 |
| --- | --- | --- |
| 30fps 推流 | 已通过 | `push=send_ok=get_ok` 零失败 |
| Person 检测 | 已通过 | `score=0.86~0.89` 稳定检出 |
| 告警图片保存 | 已通过 | 板端 JPEG 带框和时间戳 |
| MQTT 发布 | 已通过 | `published=1` 每次命中触发 |
| 服务端入库 | 已通过 | 294 条已入库，WebSocket 推送 |
| GPIO LED | 已通过 | `/dev/gpiochip1` line `0` 低电平有效 |
| GPIO 脉冲阻塞 | 已修复 | 200ms sleep 已从主循环移到后台线程，推流恢复 `30fps` |

### 异步 GPIO 复测结果

- FPS 恢复：`fps=30.00`，同步阻塞已消除。
- GPIO 主线程调度正常：日志出现 `GPIO alarm pulse scheduled`。
- GPIO 后台脉冲正常：日志出现 `GPIO alarm pulse`。
- 无竞争报错：未出现 `GPIO alarm request failed` 或 `Device or resource busy`。
- MQTT 与 GPIO 同时触发时日志交替出现，互不干扰。

典型日志：

```text
GPIO alarm pulse scheduled: /dev/gpiochip1 line=0 active_high=false pulse_ms=200
GPIO alarm pulse: /dev/gpiochip1 line=0 active_high=false pulse_ms=200
MQTT alarm publish: 172.32.0.100:1883 topic luckfox/security/events published=1 detections=1
```

### 结论

M9 里程碑完成：MQTT + GPIO + 异步保护全部验证通过，推流保持 `30fps`。

## 2026-06-06：fire/smoke 模型接入与 RKNN 转换

### 输入模型

| 项目 | 路径 |
| --- | --- |
| PT | `models/original/fire_smoke_yolov8n_plus30.pt` |
| ONNX | `models/onnx/fire_smoke_yolov8n_plus30.onnx` |
| raw-head ONNX | `models/onnx/fire_smoke_yolov8n_plus30_raw.onnx` |
| RKNN | `models/rknn/security_detect.rknn` |

PT 元数据确认类别顺序：

```text
0 fire
1 smoke
```

`models/labels/security_labels.txt` 已同步为：

```text
fire
smoke
```

### 转换结果

- ONNX 输入：`1x3x640x640`。
- 原始 ONNX 输出：`output0 [1, 6, 8400]`。
- raw-head ONNX 输出：
  - `bbox_s8 [1, 64, 80, 80]`
  - `cls_s8 [1, 2, 80, 80]`
  - `bbox_s16 [1, 64, 40, 40]`
  - `cls_s16 [1, 2, 40, 40]`
  - `bbox_s32 [1, 64, 20, 20]`
  - `cls_s32 [1, 2, 20, 20]`
- RKNN 转换工具：`rknn-toolkit2 2.3.2`。
- INT8 量化已完成，输出覆盖 `models/rknn/security_detect.rknn`。
- 转换日志显示内部内存约 `2800KB`，权重内存约 `2973.56KB`。
- 当时量化校准集为 `test_images/raw` 中 1 张图片，后续已在 2026-06-09 改为 70 张校准图片重新转换。

### 代码修改

- `detector.cpp` 后处理已改为按类别通道动态解析，不再硬编码 COCO `person`。
- 只对标签名为 `person` 的框保留原全屏异常框过滤，避免误过滤大面积 `smoke`。
- 视频叠加层已在检测框左上角显示标签名。
- 告警 JPEG 已在检测框左上角显示标签名。
- `config/app/security-terminal.ini` 已改为 `input_width = 640`、`input_height = 640`。

### 待板端验证

- RKNN 初始化日志是否显示模型输入 `640x640`，输出 6 路且 `cls_s*` 通道数为 2。
- 推理耗时和 `detect_fps` 相比旧 320 person 模型的变化。
- RTSP/Web 页面检测框左上角是否显示 `fire` 或 `smoke`。
- MQTT payload 的 `label` 是否为 `fire` 或 `smoke`。
- fire/smoke 召回率、误报率和阈值是否需要调整。

## 2026-06-09：416x416 person/fire/smoke 模型重新量化

### 背景

- 416x416 三类 RKNN 曾出现检测分数集中在 `0.50` 附近、低阈值下输出大框的问题。
- 单张图片校准不足以覆盖三类目标和背景分布，INT8 量化范围不稳定。
- `detector.cpp` 已修复 3 类模型在 `NC1HWC2` 输出格式下的反量化越界问题，并增加 raw-head 诊断日志。

### 校准集结构

当前校准图片已从临时 `test_images/raw/` 整理到固定目录：

```text
test_images/calibration/person_fire_smoke_all3/
```

目录内容：

| 文件 | 说明 |
| --- | --- |
| `001_bothFireAndSmoke_*.jpg` 到 `060_bothFireAndSmoke_*.jpg` | 含 `fire`、`smoke`、`person` 的校准图片 |
| `061_negative_neitherFireNorSmoke_*.jpg` 到 `070_negative_neitherFireNorSmoke_*.jpg` | `fire=0`、`smoke=0`、`person=0` 的负样本 |
| `manifest.txt` | 原始来源和每张图的 `fire/smoke/person` 数量 |
| `rknn_calibration.txt` | Linux 本地相对路径校准列表 |
| `rknn_calibration_windows.txt` | 用户导入的 Windows 原始路径列表，保留用于溯源 |

实测计数：

```text
70 images
70 lines in rknn_calibration.txt
```

### RKNN 重新生成

执行命令：

```sh
python3 scripts/model/onnx_to_rknn.py \
  models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx \
  --output models/rknn/security_detect.rknn \
  --size 416x416 \
  --dataset test_images/calibration/person_fire_smoke_all3 \
  --max-images 70
```

转换结果：

- RKNN toolkit：`rknn-toolkit2 2.3.2`。
- 量化方式：INT8。
- 校准图片：70 张。
- `models/rknn/security_detect.rknn` 已重新生成。
- `RKNN.load_rknn()` 返回 `0`，文件可被 toolkit 正常加载。
- 转换日志显示内部内存约 `1183KB`，权重内存约 `2973.75KB`。

当前文件 SHA256：

| 文件 | SHA256 |
| --- | --- |
| `models/rknn/security_detect.rknn` | `62b6e17700a5eaf5879edbe7cbb38625cf304edc0afb5aa32257e58e4aadbb49` |
| `models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx` | `7a0c2100a326b51b5607c00d65c2db17b39bcb765baf00be994d1e493f1dafb2` |
| `models/onnx/person_fire_smoke_yolov8n_416_best.onnx` | `dd73ce1219c3b515b4c190f215d589a0dacf712cb830a1b09b5006ce38e6f765` |
| `models/labels/security_labels.txt` | `8e78bb6baa3ab091c694101a162a22d29a15473d10717a179c9eed7b55a41f80` |
| `test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt` | `83b691c4f34c5ca7163b462731cb29207ed25de157136209eaddcac5ed1c9606` |

### 交给 deepseek 的板端验证重点

- 部署新的 `models/rknn/security_detect.rknn`、`models/labels/security_labels.txt` 和配置文件。
- 确认 `/opt/luckfox-ai-security/config/security-terminal.ini` 中 `input_width = 416`、`input_height = 416`、`score_threshold = 0.51`。
- 启动日志必须显示 6 路 raw head 输出，分类头通道为 3。
- 观察 raw-head 诊断日志中的 `fire_score_max`、`smoke_score_max`、`person_score_max`。
- 确认分数不再集中停在 `0.50` 附近。
- 不通过把 `score_threshold` 降到 `0.50` 以下来判断模型有效性。
- 验证 RTSP 仍保持接近 `30fps`，`push/send_ok/get_ok/tx` 同步增长。
- 验证视频叠加、告警 JPEG、MQTT payload 中的标签为 `fire`、`smoke` 或 `person`。

## 2026-06-09：M10 模型质量二次分析与 A/B 量化方案

### 二次分析结论

- deepseek 报告显示 416x416 normal INT8 模型推流、RTSP、NC1HWC2 反量化均正常，但检测质量不达标。
- 320x320 三类模型此前在板端可正常检出 `person`，且单图校准情况下也能运行。
- 因此问题不在 RKMPI/VI、VENC、输入预处理、标签文件、NC1HWC2 反量化和基础后处理链路。
- 本地 ONNX Runtime 检查 `models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx`，正样本三类分数有分布，负样本大多接近 0；ONNX 本体没有表现为全类别固定 `0.50`。
- 当前问题范围收敛为：416x416 模型在 RV1106 INT8 normal 量化后分类输出动态范围不足，或 416 训练/导出版本对 INT8 更敏感。
- `rknn-toolkit2 2.3.2` 的 `RKNN.config()` 不提供 `asymmetric_quantized_u8` 选项；当前可执行的量化变量是 `quantized_algorithm`、`quantized_method`、`optimization_level`。

### 代码与工具修改

- `scripts/model/onnx_to_rknn.py` 新增参数：
  - `--quantized-algorithm`
  - `--quantized-method`
  - `--optimization-level`
- `scripts/model/onnx_to_rknn.py` 支持 `--dataset` 直接传入图片列表文件。
- 目录输入时图片按文件名排序，避免转换结果受文件系统遍历顺序影响。
- `app/src/runtime.cpp` 检测日志中的 `score` 改为 6 位小数，避免 `0.50014` 被日志显示成 `0.50` 后误判。

### 当前 A/B 模型

| 模型 | 输入 | 量化 | 用途 | SHA256 |
| --- | --- | --- | --- | --- |
| `models/rknn/security_detect.rknn` | `416x416` | `normal/channel` | 当前失败基线 | `62b6e17700a5eaf5879edbe7cbb38625cf304edc0afb5aa32257e58e4aadbb49` |
| `models/rknn/security_detect_416_mmse_channel.rknn` | `416x416` | `mmse/channel` | 验证 416 是否可通过量化算法修复 | `afbd33ee9750a3ac0038ea21d901d643af3b30c68cdbbd69fc62a30aec0ea052` |
| `models/rknn/security_detect_320_normal_70.rknn` | `320x320` | `normal/channel` | 稳定回退方案 | `ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c` |

三个 RKNN 文件 `RKNN.load_rknn()` 均返回 `0`。

### deepseek 下一轮验证顺序

1. 先测 `security_detect_416_mmse_channel.rknn`，配置 `input_width = 416`、`input_height = 416`、`score_threshold = 0.51`。
2. 如果 416 mmse 仍出现 `fire score` 约 `0.500xxx` 和全画面大框，停止继续调 416 阈值。
3. 再测 `security_detect_320_normal_70.rknn`，配置 `input_width = 320`、`input_height = 320`、`score_threshold = 0.51`。
4. 回传两组日志中的 raw-head 分数：
   - `fire_logit_max`
   - `fire_score_max`
   - `smoke_logit_max`
   - `smoke_score_max`
   - `person_logit_max`
   - `person_score_max`
5. 回传检测行，当前日志应显示 6 位小数，例如 `score=0.500124`。

### 判定标准

- 如果 416 mmse 正常：保留 416 输入，主模型切换为 `security_detect_416_mmse_channel.rknn`。
- 如果 416 mmse 失败但 320 normal 正常：M10 先使用 320 三类模型收敛，416 进入训练侧修复。
- 如果 320 normal 也失败：回看当前板端部署文件、配置和编译产物是否同步，因为历史板端验证已经证明 320 三类模型可正常检出 `person`。

## 2026-06-09：M10 收敛到 320x320 与满速推理配置

### 最终验收状态

deepseek 板端报告已确认 M10 收敛到 `320x320 normal/channel` 三类模型：

| 项目 | 结果 |
| --- | --- |
| 主线模型 | `models/rknn/security_detect_320_normal_70.rknn` |
| 输入尺寸 | `320x320` |
| 量化 | `normal/channel` |
| 校准图片 | 70 张 |
| SHA256 | `ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c` |
| person 检测 | `score=0.919` |
| 30fps 推流 | 通过 |
| NC1HWC2 SIGSEGV | 已修复 |

416 方案已停止作为主线。板端报告显示 416 INT8 模型存在全画面误报和分数集中在 `0.50` 附近的问题，原因归入 416 输入版本在 RV1106 INT8 下分类输出动态范围不足。

### 本次代码与配置修改

- `config/app/security-terminal.ini`：
  - `input_width = 320`
  - `input_height = 320`
  - `detect_interval_frames = 1`
- `app/src/runtime.cpp` 状态日志新增 `infer_limit_fps`：
  - 计算方式为 `1000 / infer_ms`。
  - 用于区分调度限制和模型单次推理耗时限制。
- 文档同步到 M10 最终状态，`docs/03_model/README.md`、`docs/04_app/config.md`、`docs/06_test/fire_smoke_rknn_validation.md` 均已改为 320 主线。

### 推理频率二次分析

当前主循环只维护一个后台 RKNN 推理任务。`detect_interval_frames = 1` 后，主循环每帧都会尝试提交检测；如果上一次推理仍未完成，则不会启动新的推理任务。因此这是当前架构下的满速提交配置。

deepseek 报告中的 `infer_ms = 228-238ms` 决定单路 RKNN 上限为：

```text
1000 / 238 = 4.20fps
1000 / 228 = 4.39fps
```

因此当前代码可以消除 `detect_interval_frames = 5` 带来的调度空窗，但不能把真实检测频率提升到 `10fps`。达到真实 `10fps` 需要单次推理耗时不超过 `100ms`，对应方案是更小输入、更小模型、训练侧剪枝/蒸馏、RKNN 侧进一步优化，或引入更深的多帧流水线并确认 RKNN Runtime 支持并发收益。

### 交给 deepseek 的下一轮验证项

- 启动日志确认：
  - `input size: 320x320`
  - `detect interval frames: 1`
  - 6 路 raw head 输出，其中分类头通道为 3。
- 状态日志确认：
  - `fps` 接近 `30fps`
  - `detect_fps`
  - `infer_ms`
  - `infer_limit_fps`
  - `RTSP stats: push/send_ok/get_ok/tx` 同步增长。
- 检测效果确认：
  - `person` 正常检出。
  - 视频检测框左上角显示标签名。
  - 告警 JPEG、MQTT payload、服务端入库字段中的 `label` 为 `person`、`fire` 或 `smoke`。

## 2026-06-09：M10 fire/smoke 失效根因与摄像头域采样

### 最终对比结果

deepseek 使用同一张 `059` 训练图片和同一套 ONNX 模型完成对比：

| 指标 | 原始训练图 → ONNX | 板端拍训练图 → ONNX | 结论 |
| --- | ---: | ---: | --- |
| `fire_score_max` | `0.743` | `0.000078` | fire 特征失效 |
| `person_score_max` | `0.664` | `0.366` | person 仍有轮廓响应 |
| `smoke_score_max` | `0.049` | `0.0005` | smoke 继续低响应 |
| `kept_by_threshold` | 13 个框 | 0 个框 | 阈值内目标全丢失 |

该对比证明问题发生在 RKNN 之前：同一张训练图经过 SC3336 sensor、rkaiq ISP、NV12、576x324 采集与重编码后，再输入 ONNX，fire/smoke 输出已经变成全负 logit。类别顺序、后处理、NMS、NC1HWC2 反量化和 RKNN 部署链路不再作为主排查方向。

### 工程处理

- `app/src/detector.cpp` raw-head 诊断日志强制使用 6 位小数，避免 `std::cout` 继承 `setprecision(2)` 后把低分显示成 `0.00`。
- raw-head 诊断新增：
  - `*_score_mean`
  - `*_score_ge_025`
  - `*_score_ge_threshold`
  - `*_best_count`
- 新增 `scripts/model/analyze_raw_heads_onnx.py`，用于 PC 端对同一张图片输出 ONNX raw-head 分布。
- 新增摄像头域训练采样配置：
  - `enable_sample_image`
  - `sample_dir`
  - `sample_interval_seconds`

采样图片由推理链路中的 RGB 帧保存，不画框、不加水印，用于重新训练和校准集扩充。

### 下一步训练建议

fire/smoke 需要加入板端真实摄像头域数据重新训练。样本应覆盖：

- 打火机近距离、远距离、偏画面边缘。
- 明火强光、弱光、暗背景、亮背景。
- 淡烟、浓烟、逆光烟雾。
- 单人、多人、侧身、背身、遮挡。
- 无火无烟负样本，包括灯光反光、白衣服、窗帘、墙面和屏幕画面。

重新训练后，校准集也必须包含板端实拍样本，避免 INT8 量化范围继续偏向原始训练图分布。

## 2026-06-09：ISP 管道导致 fire/smoke 检测失效 — 根因锁定

### 问题现象

- person 检测正常（score=0.919），但 fire/smoke 在所有测试中全负输出（`score < 0.001`）。
- 下调阈值到 0.25 仍无检出。
- 416×416 三种量化策略全部失败（normal/1cal → 0.50 塌缩, normal/70cal → 无检出, mmse/70cal → zero_point 塌缩）。
- 320×320 + 70 校准图对 person 有效，fire/smoke 仍无效。

### 排查过程

逐步验证了部署链路的每个环节：

| 环节 | 结论 |
|------|------|
| ONNX 类别顺序 (meta: {0:fire,1:smoke,2:person} = labels.txt) | ✅ 一致 |
| NC1HWC2 反量化（SIGSEGV 已修复） | ✅ 修复 |
| `postprocess_raw_heads` 遍历全部 3 类、无硬编码 class 0 过滤 | ✅ 正确 |
| `raw_output_at` NCHW 寻址 | ✅ 正确 |
| NV12→RGB BT.601 转换 | ✅ 正确 |
| letterbox + bilinear resize | ✅ 正确 |
| INT8 量化 (70 校准图) | ✅ 正常 |
| 板端 RKNN 输出 vs PC 端 ONNX 输出 | ✅ 一致 |

### 最终对比实验（2026-06-09 18:00）

将校准集中的 **059_bothFireAndSmoke_CV005143.jpg** 分别通过两条路径分析：

```
原始训练图 → ONNX:
  fire_score_max=0.743  (logit=+1.06) ✅
  person_score_max=0.664 ✅
  kept_by_threshold=13

同一张图 → 板端摄像头 ISP → 告警 JPEG → ONNX:
  fire_score_max=0.000078 (logit=-9.46) ❌
  person_score_max=0.366   (logit=-0.93) ⚠️
  kept_by_threshold=0
```

### 根因

**SC3336 ISP (rkaiq) 管道改变了图像像素分布。** 训练集中的原始图片经过摄像头 sensor 采集、ISP 自动白平衡/色彩校正/降噪后，像素值分布与训练数据不一致。Fire/smoke 依赖颜色和纹理特征，对像素变化敏感；person 依赖轮廓特征，受影响较小（score 从 0.664→0.366，降 45%）。

### 修复方向

1. 将板端实拍画面（经 ISP 处理后的图像）加入训练集重新训练
2. 或调整 rkaiq 3A 参数使 ISP 输出更接近训练数据分布
3. 重新训练后需同步更新校准集（包含板端实拍样本）

## 2026-06-09：项目暂停交接总结

### 已完成成果

板端核心链路已经完成：

- SC3336 摄像头经 rkaiq + RKMPI/VI 输入，输出 `576x324@30fps` NV12。
- RKMPI/VENC H.264 RTSP 推流稳定运行，VLC 和网页均可观看。
- VI→VENC 直通路径解决了早期 V4L2/CPU copy 色彩偏差和帧率不足问题。
- 异步推理链路已完成，主循环维持 `30fps` 推流。
- 每帧 HUD、检测框、右上角日期时间叠加稳定，不闪烁。
- 检测事件 JPEG 保存已完成，图片带框和时间戳。
- MQTT 上报已完成，板端直连 `172.32.0.100:1883` 发布 `luckfox/security/events`。
- GPIO32 LED 本地告警已完成，`/dev/gpiochip1` line `0`，低电平有效，异步脉冲不阻塞推流。
- 开机启动 Wi-Fi 和程序的用户脚本已编写成功。
- Linux 上位服务器 MVP 已完成：
  - MediaMTX：RTSP → WebRTC/HLS。
  - FastAPI：HTTP/API/WebSocket。
  - MQTT worker：订阅报警事件。
  - SQLite：报警事件入库。
  - Web 页面：视频画面和报警列表。

模型与检测链路已经完成：

- YOLOv8 raw-head ONNX 导出流程已建立。
- RV1106 RKNN INT8 转换流程已建立。
- `rknn_set_io_mem` 已确认必须复用 query 返回的原始 `rknn_tensor_attr`。
- `NC1HWC2` 三类模型反量化越界已修复。
- 后处理已支持 `fire`、`smoke`、`person` 多类别，不再硬编码 COCO `person`。
- NMS 按类别抑制，不会跨类别压框。
- 检测框左上角标签显示已完成。
- 当前 `320x320 normal/channel` 三类模型在板端可稳定检出 `person`，板端验证 `score=0.919`。

### 当前问题

fire/smoke 尚未在板端真实摄像头域稳定检出。已排除：

- 类别顺序错误。
- 后处理硬编码 class 0。
- NMS 只保留一个框。
- 坐标映射错误。
- `NC1HWC2` 反量化越界。
- RKNN 部署链路错误。
- 低阈值未覆盖的问题。

最终对比证明问题发生在 RKNN 之前：

```text
同一张 059 训练图片，同一套 ONNX 模型

原始训练图 → ONNX:
  fire_score_max=0.743
  person_score_max=0.664
  kept_by_threshold=13

板端拍训练图 → ONNX:
  fire_score_max=0.000078
  person_score_max=0.366
  kept_by_threshold=0
```

结论：训练图片分布与 SC3336/rkaiq 摄像头输出分布不一致。fire/smoke 依赖颜色、纹理、半透明边界和亮度分布，经 ISP 自动白平衡、色彩校正、降噪、曝光和二次成像后特征失效。person 主要依赖轮廓，仍保留部分响应。

### 已加入的恢复工具

- `scripts/model/analyze_raw_heads_onnx.py`：PC 端分析同一张图片的 ONNX raw-head 输出分布。
- raw-head 板端日志已改为 6 位小数，并增加：
  - `*_score_mean`
  - `*_score_ge_025`
  - `*_score_ge_threshold`
  - `*_best_count`
- 摄像头域训练采样功能已加入配置：

```ini
[alarm]
enable_sample_image = true
sample_dir = /opt/luckfox-ai-security/logs/samples
sample_interval_seconds = 5
```

采样图片来自推理链路中的 RGB 帧，不画框、不加水印，检测为空也保存，用于重新训练和 INT8 校准。

### 后续恢复路线

1. 开启 `enable_sample_image = true`，采集板端真实摄像头域样本。
2. 样本覆盖：
   - 打火机近距离、远距离、偏画面边缘。
   - 明火强光、弱光、暗背景、亮背景。
   - 淡烟、浓烟、逆光烟雾。
   - 单人、多人、侧身、背身、遮挡。
   - 无火无烟负样本：灯光反光、白衣服、窗帘、墙面、屏幕画面。
3. 用板端实拍样本重新训练或微调 `320x320` 三类模型。
4. 用板端实拍样本重新生成 RKNN INT8 校准集。
5. 重新部署后复测：
   - fire/smoke 召回率。
   - fire/smoke 误报率。
   - 多人检测数量。
   - `infer_ms`、`detect_fps`、`infer_limit_fps`。
   - RTSP `30fps` 长时间稳定性。
   - MQTT、GPIO、JPEG 保存和 Web 页面入库。

### GitHub 推送前注意

- 不提交板端日志、告警图片、训练采样图片、构建产物和 SDK 大目录。
- 保留 `models/labels/security_labels.txt`、模型转换脚本、文档和测试报告。
- 大模型文件如需公开，应确认仓库容量和授权；不公开时在 README 中说明模型文件需要自行放置。
