# 项目日志

## 2026-06-04：上位服务器架构立项

### 已确认板端状态

- 板端硬件：Luckfox Pico Ultra W / RV1106 / SC3336。
- 摄像头链路：SC3336 → rkaiq → RKMPI/VI → VENC。
- 推流地址：`rtsp://172.32.0.93:8554/live/0`。
- 推流性能：`576x324@30fps`，RTSP 管道 `push/send_ok/get_ok/tx` 同步增长。
- 检测能力：当前 RKNN 模型只可靠检测 COCO `person`。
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
