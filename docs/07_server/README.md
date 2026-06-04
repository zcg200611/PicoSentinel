# 上位服务器说明

服务端运行在 Linux 系统上，源码位于 `server/`。服务端不参与板端推理，只负责视频转发、报警接收、数据库保存和网页展示。

## 目标链路

```text
板端 RTSP
  rtsp://172.32.0.93:8554/live/0
    ↓
MediaMTX path: luckfox0
    ↓
WebRTC: http://服务器IP:8889/luckfox0
HLS:    http://服务器IP:8888/luckfox0
    ↓
浏览器视频窗口
```

```text
板端 MQTT publish
  topic: luckfox/security/events
    ↓
FastAPI MQTT worker
    ↓
SQLite: server/data/security.db
    ↓
FastAPI WebSocket: /ws/events
    ↓
浏览器报警列表
```

## 初始端口

| 服务 | 端口 | 说明 |
| --- | --- | --- |
| MediaMTX RTSP | `8554` | 上位服务器可继续对外提供 RTSP |
| MediaMTX HLS | `8888` | 浏览器 HLS 页面 |
| MediaMTX WebRTC | `8889` | 浏览器 WebRTC 页面 |
| MediaMTX WebRTC ICE UDP | `8189/udp` | WebRTC 数据通道 |
| FastAPI | `8000` | 网页、API、WebSocket |
| MQTT broker | `1883` | 板端报警上报 |

## 已知版本兼容

当前 `server/mediamtx/mediamtx.yml` 按 MediaMTX `v1.11.3` 编写：

- `hlsAllowOrigin: '*'`
- `webrtcAllowOrigin: '*'`

如果升级到较新 MediaMTX 版本，需要重新核对配置文件字段。

## MQTT broker 要求

FastAPI 后端默认连接：

```text
172.32.0.100:1883
```

当前 M8 联调使用 Windows Mosquitto，Linux 服务端通过 USB 网络访问 `172.32.0.100:1883`。

如果 broker 部署在 Linux 服务端本机，可安装 mosquitto：

```sh
sudo apt install -y mosquitto mosquitto-clients
sudo systemctl enable --now mosquitto
```

broker 未启动时，FastAPI 仍能提供网页和 API，MQTT worker 会按 `5s → 10s → 20s → 40s → 60s` 退避重试连接。

## 板端 MQTT 配置

板端 `security-terminal.ini` 需要配置：

```ini
enable_mqtt = true
mqtt_host = <MQTT broker IP>
mqtt_port = 1883
mqtt_topic = luckfox/security/events
mqtt_client_id = luckfox-ai-security-001
device_id = luckfox-001
```

当前 M8 联调配置：

```ini
enable_mqtt = true
mqtt_host = 172.32.0.100
mqtt_port = 1883
mqtt_topic = luckfox/security/events
mqtt_client_id = luckfox-ai-security-001
device_id = luckfox-001
```

当前板端每个检测目标发布一条 JSON。FastAPI 后端写入 SQLite 后，通过 `/ws/events` 推送给网页。

## 板端 RTSP 地址

当前 MediaMTX 配置里显式写入板端 RTSP 地址：

```yaml
paths:
  luckfox0:
    source: rtsp://172.32.0.93:8554/live/0
```

如果板端 IP 变化，需要修改 `server/mediamtx/mediamtx.yml` 中的 `paths.luckfox0.source`。

## MQTT 报警消息格式

topic:

```text
luckfox/security/events
```

payload:

```json
{
  "device_id": "luckfox-001",
  "event_time": "2026-06-04T14:30:05+08:00",
  "label": "person",
  "score": 0.78,
  "bbox": {"x": 76, "y": 0, "width": 198, "height": 240},
  "frame_index": 120,
  "sequence": 120,
  "image_path": "/opt/luckfox-ai-security/logs/events/event_20260604_143005_frame120_seq120.jpg",
  "serial_status": "ok"
}
```

## 后续功能路线

1. 多设备管理：设备表、设备在线状态、按设备过滤视频和报警。
2. 报警截图：板端本地保存后，通过 HTTP 上传到服务端。
3. 录像回放：使用 MediaMTX record 或独立录像进程保存片段。
4. 用户登录：FastAPI 登录接口、会话或 JWT。
5. 远程配置阈值：服务端保存配置，板端轮询或 MQTT 下发。
6. systemd 自启动：MediaMTX、MQTT broker、FastAPI、板端 APP 分别托管。
