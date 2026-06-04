# Luckfox AI Security Server

本目录是 Linux 上位服务器源码。当前目标是跑通：

- 板端 RTSP → MediaMTX → WebRTC/HLS → 浏览器视频显示。
- 板端 MQTT 报警 → FastAPI → SQLite → WebSocket → 浏览器报警列表。

## 目录

```text
server/
├── backend/              # FastAPI 后端
├── mediamtx/             # MediaMTX 配置
├── systemd/              # 后续 systemd 服务文件
└── README.md
```

## 当前固定地址

| 项目 | 值 |
| --- | --- |
| 板端 RTSP | `rtsp://172.32.0.93:8554/live/0` |
| MediaMTX path | `luckfox0` |
| WebRTC 页面 | `http://服务器IP:8889/luckfox0` |
| HLS 页面 | `http://服务器IP:8888/luckfox0` |
| FastAPI 页面 | `http://服务器IP:8000/` |
| MQTT topic | `luckfox/security/events` |

当前 M8 联调服务器地址：

```text
http://192.168.126.128:8000
```

## 启动顺序

1. 启动板端 `security-terminal`。
2. 启动 MQTT broker。当前 M8 联调使用 Windows Mosquitto `172.32.0.100:1883`。
3. 启动 MediaMTX，使用 `server/mediamtx/mediamtx.yml`。
4. 启动 FastAPI 后端。
5. 浏览器打开 FastAPI 页面。

## MQTT broker

当前 M8 联调 broker：

```text
172.32.0.100:1883
```

如果 broker 部署在 Linux 服务端本机，可安装并启动 mosquitto：

```sh
sudo apt update
sudo apt install -y mosquitto mosquitto-clients
sudo systemctl enable --now mosquitto
```

如果 broker 没有启动，FastAPI HTTP 服务仍可运行；后台 MQTT worker 会按 `5s → 10s → 20s → 40s → 60s` 退避重试连接，并在日志中打印 warning。

## 环境变量

服务端环境变量示例见 [server/.env.example](./.env.example)。

```sh
export LUCKFOX_MQTT_HOST=172.32.0.100
export LUCKFOX_MQTT_PORT=1883
export LUCKFOX_MQTT_TOPIC=luckfox/security/events
export LUCKFOX_STREAM_PATH=luckfox0
export LUCKFOX_WEBRTC_BASE_URL=http://192.168.126.128:8889
export LUCKFOX_HLS_BASE_URL=http://192.168.126.128:8888
```

板端 RTSP 地址当前写在 [server/mediamtx/mediamtx.yml](./mediamtx/mediamtx.yml)：

```yaml
source: rtsp://172.32.0.93:8554/live/0
```

如果板端 IP 变化，需要同步修改该字段。后续可以增加配置生成脚本，从 `LUCKFOX_BOARD_RTSP_URL` 生成 `mediamtx.yml`。

网页视频 iframe 从 `/api/config` 读取 WebRTC 地址。若浏览器不是在 MediaMTX 所在机器本机打开，不要使用 `localhost`，需要设置：

```sh
export LUCKFOX_WEBRTC_BASE_URL=http://<MediaMTX服务器IP>:8889
```

## FastAPI 本地运行

```sh
cd server/backend
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
uvicorn app.main:app --host 0.0.0.0 --port 8000
```

## MediaMTX 本地运行

```sh
mediamtx server/mediamtx/mediamtx.yml
```

当前配置兼容 MediaMTX `v1.11.3`：

- HLS CORS 字段使用 `hlsAllowOrigin`。
- WebRTC CORS 字段使用 `webrtcAllowOrigin`。
- 最新 MediaMTX 文档中的 `hlsAllowOrigins`、`webrtcAllowOrigins` 不兼容 `v1.11.3`。

浏览器验证：

```text
http://服务器IP:8889/luckfox0
http://服务器IP:8888/luckfox0
```

如果 FastAPI 页面显示 `localhost 拒绝连接`，说明 iframe 正在访问浏览器本机的 `localhost:8889`，需要按上面的 `LUCKFOX_WEBRTC_BASE_URL` 改为 MediaMTX 所在服务器 IP。

## MQTT 测试消息

```sh
mosquitto_pub -h 127.0.0.1 -t luckfox/security/events -m '{
  "device_id":"luckfox-001",
  "event_time":"2026-06-04T14:30:05+08:00",
  "label":"person",
  "score":0.78,
  "bbox":{"x":76,"y":0,"width":198,"height":240},
  "frame_index":120,
  "sequence":120,
  "image_path":"/opt/luckfox-ai-security/logs/events/event_20260604_143005_frame120_seq120.jpg",
  "serial_status":"ok"
}'
```
