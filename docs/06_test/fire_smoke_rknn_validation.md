# Person/Fire/Smoke RKNN 板端验证清单

> 当前状态：M10 已收敛到 `320x320 normal/channel` 三类模型。
>
> 416 方案在板端表现为全画面误报和分数集中在 `0.50` 附近，已停止作为主线。NC1HWC2 反量化越界问题已在 `detector.cpp` 修复。
>
> 详见 [TR-2026-0606-001 M10 测试记录](../test_report/TR-2026-0606-001.md#39-firesmokeperson-三类模型部署测试-m10)。

本清单交给 deepseek 执行板端部署和验证。Codex 只负责代码、模型转换、配置和文档。

## 1. 本次交付物

| 文件 | 用途 | SHA256 |
| --- | --- | --- |
| `app/build-rv1106/security-terminal` | 板端主程序 | `53c5112380940766a21836f72ede9b592958d2b1c23038b5984ebca5db139a5f` |
| `models/rknn/security_detect_320_normal_70.rknn` | 320x320 normal/channel 主线 RKNN | `ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c` |
| `models/rknn/security_detect.rknn` | 416x416 normal/channel 归档 RKNN | `62b6e17700a5eaf5879edbe7cbb38625cf304edc0afb5aa32257e58e4aadbb49` |
| `models/rknn/security_detect_416_mmse_channel.rknn` | 416x416 mmse/channel 归档 RKNN | `afbd33ee9750a3ac0038ea21d901d643af3b30c68cdbbd69fc62a30aec0ea052` |
| `models/labels/security_labels.txt` | 类别标签 | `8e78bb6baa3ab091c694101a162a22d29a15473d10717a179c9eed7b55a41f80` |
| `models/onnx/person_fire_smoke_yolov8n_416_best.onnx` | 原始 ONNX | `dd73ce1219c3b515b4c190f215d589a0dacf712cb830a1b09b5006ce38e6f765` |
| `models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx` | 6 路 raw-head ONNX | `7a0c2100a326b51b5607c00d65c2db17b39bcb765baf00be994d1e493f1dafb2` |
| `test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt` | 70 张 INT8 校准图片列表 | `83b691c4f34c5ca7163b462731cb29207ed25de157136209eaddcac5ed1c9606` |

`security_labels.txt` 内容必须为：

```text
fire
smoke
person
```

本次 RKNN 使用 70 张图片重新量化：

```text
test_images/calibration/person_fire_smoke_all3/
```

其中 `001_bothFireAndSmoke_*.jpg` 到 `060_bothFireAndSmoke_*.jpg` 为含目标图片，`061_negative_neitherFireNorSmoke_*.jpg` 到 `070_negative_neitherFireNorSmoke_*.jpg` 为负样本。`rknn_calibration_windows.txt` 是导入时的 Windows 路径列表，只用于溯源；Linux 复现使用 `rknn_calibration.txt` 和当前目录图片。

## 1.1. M10 模型结论

按以下结论部署验证，不继续通过降低阈值验证 416 模型：

| RKNN | 配置尺寸 | score_threshold | 结论 |
| --- | --- | ---: | --- |
| `security_detect_320_normal_70.rknn` | `320x320` | `0.51` | M10 主线 |
| `security_detect.rknn` | `416x416` | `0.51` | 归档 |
| `security_detect_416_mmse_channel.rknn` | `416x416` | `0.51` | 归档 |

判定：

- 320 normal 需要稳定检出 `person`，板端报告目标分数为 `0.893-0.919`。
- 416 模型不作为 M10 主线继续调试。
- 当前任务是将推理调度改为满速检测，并记录真实 `detect_fps` 与 `infer_limit_fps`。

## 2. 配置期望

板端配置文件 `/opt/luckfox-ai-security/config/security-terminal.ini` 中必须确认：

```ini
[model]
path = /opt/luckfox-ai-security/models/security_detect.rknn
labels = /opt/luckfox-ai-security/models/security_labels.txt
input_width = 320
input_height = 320
score_threshold = 0.51
nms_threshold = 0.45

[runtime]
detect_interval_frames = 1
overlay_interval_frames = 1

[alarm]
enable_save_image = true
enable_sample_image = false
sample_dir = /opt/luckfox-ai-security/logs/samples
sample_interval_seconds = 5
enable_gpio = true
gpio_chip = /dev/gpiochip1
gpio_line = 0
active_high = false
enable_mqtt = true
mqtt_host = 172.32.0.100
mqtt_topic = luckfox/security/events
```

## 3. 启动日志检查

启动后必须记录这些日志片段：

```text
model: /opt/luckfox-ai-security/models/security_detect.rknn
input size: 320x320
labels path: /opt/luckfox-ai-security/models/security_labels.txt
```

RKNN 输出必须为 6 路 raw head，且分类头通道为 3：

```text
outputs: 6
output[0] ... dims=[1, 64, 40, 40]
output[1] ... dims=[1, 3, 40, 40]
output[2] ... dims=[1, 64, 20, 20]
output[3] ... dims=[1, 3, 20, 20]
output[4] ... dims=[1, 64, 10, 10]
output[5] ... dims=[1, 3, 10, 10]
```

相机与推流仍需保持：

```text
camera input: backend=RKMPI/VI ... fps=30 format=NV12
overlay interval frames: 1
RKMPI/VENC H.264: ... fps=30 bitrate=3072kbps
RTSP: direct VI frame path enabled
```

## 4. 检测日志检查

使用行人、火焰和烟雾素材分别测试。日志中必须出现 `person`、`fire` 或 `smoke` 标签：

```text
frame 1000: detections=1 seq=1000 infer_ms=...
  person score=... box=(x,y wxh)
```

```text
frame 1234: detections=1 seq=1234 infer_ms=...
  fire score=... box=(x,y wxh)
```

```text
frame 2345: detections=1 seq=2345 infer_ms=...
  smoke score=... box=(x,y wxh)
```

首次运行需要保留 raw-head 诊断日志，重点检查三类最大分数：

```text
raw head scale 0 stride=8 neutral_best=... candidates=... fire_logit_max=... fire_score_max=... smoke_logit_max=... smoke_score_max=... person_logit_max=... person_score_max=...
raw head scale 1 stride=16 neutral_best=... candidates=... fire_logit_max=... fire_score_max=... smoke_logit_max=... smoke_score_max=... person_logit_max=... person_score_max=...
raw head scale 2 stride=32 neutral_best=... candidates=... fire_logit_max=... fire_score_max=... smoke_logit_max=... smoke_score_max=... person_logit_max=... person_score_max=...
```

检查标准：

- `fire_score_max`、`smoke_score_max`、`person_score_max` 不应长期集中在 `0.50` 附近。
- `score_threshold` 保持 `0.51` 进行第一轮验证。
- 不使用低于 `0.50` 的阈值判断模型有效性。
- 检测行中的 `score` 应记录 6 位小数，用于区分 `0.500000`、`0.500124` 和真实高置信分数。
- 如果出现接近全屏的大框，回传该帧前后 50 行日志和 raw-head 诊断日志。

记录以下数据：

| 场景 | 样本数 | 检出数 | 误报数 | 平均 score | 平均 infer_ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 行人正面 |  |  |  |  |  |
| 行人侧身/背身 |  |  |  |  |  |
| 明火近距离 |  |  |  |  |  |
| 明火远距离 |  |  |  |  |  |
| 烟雾近距离 |  |  |  |  |  |
| 烟雾远距离 |  |  |  |  |  |
| 无火无烟背景 |  |  |  |  |  |

## 5. 视频叠加检查

打开：

```text
rtsp://172.32.0.93:8554/live/0
http://192.168.126.128:8000
```

必须确认：

- 左上角 HUD 稳定，不闪烁。
- 检测框位置合理。
- 检测框左上角显示 `person`、`fire` 或 `smoke`。
- 右上角时间仍精确到秒。
- 画面颜色正常。

## 6. 告警图片检查

检测到目标后检查：

```text
/opt/luckfox-ai-security/logs/events/event_*.jpg
```

必须确认：

- 图片可打开。
- 图片右上角有时间戳。
- 检测框左上角显示 `person`、`fire` 或 `smoke`。
- 框位置和视频叠加一致。

## 7. MQTT / 服务端检查

板端日志必须出现：

```text
MQTT alarm publish: 172.32.0.100:1883 topic luckfox/security/events published=1 detections=1
```

服务端入库字段必须检查：

| 字段 | 期望 |
| --- | --- |
| `device_id` | `luckfox-001` |
| `label` | `person`、`fire` 或 `smoke` |
| `score` | 与板端日志接近 |
| `bbox.width` / `bbox.height` | 非 0 |
| `image_path` | 有告警图片时为板端本地路径 |
| `serial_status` | `ok` |

网页必须自动刷新报警列表，列表类别显示 `person`、`fire` 或 `smoke`。

## 8. GPIO 回归检查

检测到 `person`、`fire` 或 `smoke` 时，LED 必须低电平点亮并闪烁。日志必须成对出现：

```text
GPIO alarm pulse scheduled: /dev/gpiochip1 line=0 active_high=false pulse_ms=200
GPIO alarm pulse: /dev/gpiochip1 line=0 active_high=false pulse_ms=200
```

不得出现：

```text
GPIO alarm request failed
Device or resource busy
```

## 9. 性能回归检查

person/fire/smoke 模型输入为 `320x320`。当前配置 `detect_interval_frames = 1` 表示满速提交检测；真实 `detect_fps` 由单次 `infer_ms` 决定。记录这些状态行：

```text
status: frames=... detected=... alarms=... fps=... detect_fps=... infer_ms=... infer_limit_fps=... frame_ms=...
RTSP stats: push=... send_ok=... get_ok=... tx=... empty=0 get_fail=0 tx_fail=0
```

通过标准：

- RTSP 推流 `fps` 保持接近 `30fps`。
- `push/send_ok/get_ok/tx` 同步增长。
- `empty=0`、`get_fail=0`、`tx_fail=0`。
- MQTT 和 GPIO 同时触发时推流无明显卡顿。
- deepseek 当前报告的 `infer_ms = 228-238ms` 对应 `infer_limit_fps = 4.2-4.4`。如果目标是真实 `10fps` 检测，单次推理必须不超过 `100ms`。

记录表：

| 时长 | fps | detect_fps | 平均 infer_ms | infer_limit_fps | push/send/get/tx | get_fail | tx_fail |
| --- | ---: | ---: | ---: | ---: | --- | ---: | ---: |
| 1 分钟 |  |  |  |  |  |  |  |
| 10 分钟 |  |  |  |  |  |  |  |
| 40 分钟 |  |  |  |  |  |  |  |

## 10. 失败日志回传要求

如果任一项失败，回传以下内容：

- 启动后前 80 行日志。
- 第一次检测到 `person`、`fire` 或 `smoke` 前后 50 行日志。
- 一段 `status:` 与 `RTSP stats:` 连续日志。
- Web 页面截图。
- VLC 或网页中检测框截图。
- `/opt/luckfox-ai-security/logs/events/` 中最新 JPEG 文件名和截图。
- 服务端 `/api/events` 返回的最新一条事件 JSON。

## 11. 摄像头域训练采样

当前 fire/smoke 失效的根因已收敛为训练图片分布和 SC3336/rkaiq 摄像头输出分布不一致。采集训练数据时开启：

```ini
[alarm]
enable_sample_image = true
sample_dir = /opt/luckfox-ai-security/logs/samples
sample_interval_seconds = 5
```

采样逻辑：

- 保存被送入推理链路的 RGB 帧。
- 不画检测框。
- 不加时间戳水印。
- 检测为空也保存，便于收集负样本。
- 文件名格式为 `sample_{YYYYMMDD_HHMMSS}_frame{帧号}_seq{序号}.jpg`。

deepseek 回传样本时保留以下场景：

- 打火机近距离、远距离、偏画面边缘。
- 明火强光、弱光、暗背景、亮背景。
- 淡烟、浓烟、逆光烟雾。
- 单人、多人、侧身、背身、遮挡。
- 无火无烟负样本，包括灯光反光、白衣服、窗帘、墙面和屏幕画面。
