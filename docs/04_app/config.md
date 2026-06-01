# APP 配置说明

配置样例位于 `config/app/security-terminal.ini`。

## model

| 字段 | 说明 |
| --- | --- |
| `path` | 板端 RKNN 模型路径 |
| `labels` | 标签文件路径 |
| `input_width` / `input_height` | 模型输入尺寸，初期建议 `320x320` |
| `score_threshold` | 置信度阈值 |
| `nms_threshold` | NMS 阈值 |

## input

| 字段 | 说明 |
| --- | --- |
| `mode` | `image` 或 `camera`，板端实时检测默认使用 `camera` |
| `image_path` | 单张图片测试路径 |
| `camera_device` | 摄像头设备节点，Luckfox RV1106 当前使用 ISP NV12 节点 `/dev/video14` |
| `camera_width` / `camera_height` | 摄像头采集尺寸，当前 `/dev/video14` 使用 `576x324` |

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
| `camera_max_frames` | 摄像头最多处理帧数，`0` 表示不限帧，使用 Ctrl-C 或服务停止退出 |
| `frame_interval_ms` | 每帧间隔，降低 CPU/NPU 和内存压力 |
| `status_interval_frames` | 每隔多少帧输出一次实时处理状态 |
| `detect_interval_frames` | 每隔多少帧运行一次检测，非检测帧只推流 |
