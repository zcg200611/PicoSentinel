# APP 配置说明

配置样例位于 `config/app/security-terminal.ini`。

## model

| 字段 | 说明 |
| --- | --- |
| `path` | 板端 RKNN 模型路径 |
| `labels` | 标签文件路径 |
| `input_width` / `input_height` | 模型输入尺寸，当前 person/fire/smoke 模型为 `320x320` |
| `score_threshold` | 置信度阈值（当前 `0.51`） |
| `nms_threshold` | NMS 阈值 |

## input

| 字段 | 说明 |
| --- | --- |
| `mode` | `image` 或 `camera` |
| `image_path` | 单张图片测试路径 |
| `camera_device` | `rkmpi`（RKMPI/VI 后端，推荐）或 `/dev/video11`（V4L2 后端） |
| `camera_width` / `camera_height` | 采集分辨率 `576x324` |
| `camera_channel` | VI 通道号（默认 0） |
| `camera_fps` | VI 输出帧率，当前 `30` |
| `iq_dir` | rkaiq ISP 3A 校准文件目录（`/etc/iqfiles`，为空则不启动 3A） |

## stream（推流配置）

| 字段 | 说明 |
| --- | --- |
| `enabled` | `true` / `false` 是否启用推流 |
| `backend` | `rtsp`（推荐）、`rkmpi`、`venc` 或 `http`（MJPEG） |
| `port` | RTSP 端口号 `8554` |
| `path` | RTSP 路径 `/live/0` |
| `fps` | 推流帧率 `30` |
| `bitrate_kbps` | H.264 码率 `3072` kbps |
| `gop` | GOP 大小（当前强制 gop=1 all-intra，此字段仅用于日志） |
| `venc_channel` | VENC 通道号 `7`（避免与 rkipc 冲突） |

## alarm

| 字段 | 说明 |
| --- | --- |
| `enable_save_image` | 是否保存检测事件图片 |
| `save_dir` | 检测事件 JPEG 输出目录 |
| `cooldown_seconds` | 图片保存冷却时间，当前 `3` 秒，避免连续写入 eMMC |
| `enable_sample_image` | 是否保存摄像头域训练采样图片，默认关闭 |
| `sample_dir` | 摄像头域训练采样 JPEG 输出目录 |
| `sample_interval_seconds` | 训练采样间隔，当前 `5` 秒 |
| `enable_gpio` | 是否启用 GPIO |
| `gpio_chip` | GPIO character device，当前 `/dev/gpiochip1` |
| `gpio_line` | GPIO line offset，当前 `0` |
| `active_high` | 告警有效电平，当前 `false`，表示低电平点亮 LED |
| `enable_mqtt` | 是否启用 MQTT |
| `mqtt_host` | MQTT broker 地址，当前 Windows Mosquitto `172.32.0.100` |
| `mqtt_port` | MQTT broker 端口，默认 `1883` |
| `mqtt_topic` | MQTT 报警 topic，当前 `luckfox/security/events` |
| `mqtt_client_id` | 板端 MQTT client id |
| `device_id` | 报警 payload 内的设备 ID，当前 `luckfox-001` |

## runtime

| 字段 | 说明 |
| --- | --- |
| `camera_max_frames` | `0` 表示不限帧，Ctrl-C 退出 |
| `frame_interval_ms` | 帧间隔（0=不节流） |
| `status_interval_frames` | 每隔多少帧输出一次状态 |
| `detect_interval_frames` | 每隔多少帧尝试提交一次检测，当前 `1` 表示满速提交 |
| `overlay_interval_frames` | HUD/检测框叠加间隔，当前 `1` 表示每帧叠加 |
| `time_zone` | HUD 日期时间使用的进程时区，当前 `CST-8` |

## 当前性能配置

当前板端验证通过的关键配置：

```ini
[input]
camera_device = rkmpi
camera_width = 576
camera_height = 324
camera_fps = 30

[stream]
backend = rtsp
fps = 30
bitrate_kbps = 3072

[runtime]
detect_interval_frames = 1
overlay_interval_frames = 1
time_zone = CST-8
```

实测结果：

- RTSP 推流约 `29.97fps`。
- `push/send_ok/get_ok/tx` 同步增长，推流零失败。
- person/fire/smoke `320x320` 三类模型已收敛，`score_threshold = 0.51`。
- 当前 M10 满速检测配置为 `detect_interval_frames = 1`。
- deepseek 报告中的 `infer_ms = 228-238ms` 对应单路推理上限约 `4.2-4.4fps`，真实达到 `10fps` 需要把单次推理耗时压到 `100ms` 以内。
