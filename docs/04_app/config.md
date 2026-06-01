# APP 配置说明

配置样例位于 `config/app/security-terminal.ini`。

## model

| 字段 | 说明 |
| --- | --- |
| `path` | 板端 RKNN 模型路径 |
| `labels` | 标签文件路径 |
| `input_width` / `input_height` | 模型输入尺寸 `320x320` |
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
| `iq_dir` | rkaiq ISP 3A 校准文件目录（`/etc/iqfiles`，为空则不启动 3A） |

## stream（推流配置）

| 字段 | 说明 |
| --- | --- |
| `enabled` | `true` / `false` 是否启用推流 |
| `backend` | `rtsp`（推荐）、`rkmpi`、`venc` 或 `http`（MJPEG） |
| `port` | RTSP 端口号 `8554` |
| `path` | RTSP 路径 `/live/0` |
| `fps` | 推流帧率 `15` |
| `bitrate_kbps` | H.264 码率 `1536` kbps |
| `gop` | GOP 大小（当前强制 gop=1 all-intra，此字段仅用于日志） |
| `venc_channel` | VENC 通道号 `7`（避免与 rkipc 冲突） |

## alarm

| 字段 | 说明 |
| --- | --- |
| `enable_save_image` | 是否保存告警图片或事件 |
| `save_dir` | 告警输出目录 |
| `cooldown_seconds` | 告警冷却时间，避免连续触发 |
| `enable_gpio` | 是否启用 GPIO |
| `enable_mqtt` | 是否启用 MQTT |

## runtime

| 字段 | 说明 |
| --- | --- |
| `camera_max_frames` | `0` 表示不限帧，Ctrl-C 退出 |
| `frame_interval_ms` | 帧间隔（0=不节流） |
| `status_interval_frames` | 每隔多少帧输出一次状态 |
| `detect_interval_frames` | 每隔多少帧运行一次检测 |
