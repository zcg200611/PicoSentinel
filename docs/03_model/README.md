# 模型说明

本目录记录 AI 模型选择、转换和测试流程。

## 推荐模型路线

```text
PyTorch / 其他原始模型
        ↓
ONNX 模型
        ↓
RKNN 模型
        ↓
板端 RKNN Runtime 推理
```

## 小内存开发板建议

- 优先使用 nano 级模型。
- 当前 person/fire/smoke 模型输入尺寸为 `320x320`。
- 当前模型检测 `fire`、`smoke` 和 `person`。
- 优先选择单模型方案，先不要同时加载多个模型。
- 量化优先使用 int8，降低内存和算力压力。
- 板端只保留最终 `.rknn` 文件和标签文件。
- 测试图片不要放太大，建议 JPG/PNG 控制在几百 KB 以内。

## 目录对应关系

- `models/original/`：原始模型，如 `.pt`、`.tflite`。
- `models/onnx/`：中间 ONNX 模型。
- `models/rknn/`：板端使用的 RKNN 模型。
- `models/labels/`：类别标签文件。

## 建议模型记录表

后续每换一次模型，都在这里补一行，避免忘记模型来源和转换参数。

| 字段 | 已投入使用 |
| --- | --- |
| 原始模型 | 320 版本 PT 未入库；当前仓库保留 `models/original/person_fire_smoke_yolov8n_416_best.pt` |
| ONNX | `models/onnx/person_fire_smoke_yolov8n_320_best_raw.onnx` (由 `person_fire_smoke_yolov8n_320_best.onnx` 裁剪 DFL 后生成，6 个 raw head 输出) |
| RKNN | `models/rknn/security_detect_320_normal_70.rknn` (INT8量化，raw head 输出) |
| 输入尺寸 | `320x320` |
| 类别 | `fire` (class 0), `smoke` (class 1), `person` (class 2) |
| 量化 | `int8` (asymmetric_affine) |
| 转换工具 | `rknn-toolkit2==2.3.2` + `onnx==1.18.0` |
| 转换脚本 | `scripts/model/export_yolov8_raw_onnx.py` / `scripts/model/onnx_to_rknn.py` / `scripts/model/convert_onnx_to_rknn.sh` |
| RKNN内部内存 | 以转换日志为准 |
| RKNN权重内存 | 以转换日志为准 |

## 当前模型判定

当前已完成自训练 person/fire/smoke `320x320` 模型的 raw-head ONNX 导出和 RV1106 INT8 RKNN 转换。PT 元数据和 ONNX metadata 确认类别顺序：

```text
0 fire
1 smoke
2 person
```

注意事项：

- RKNN 模型输出 YOLOv8 DFL 之前的 raw head：`bbox_s8/cls_s8/bbox_s16/cls_s16/bbox_s32/cls_s32`。
- C++ 后处理负责 DFL softmax、grid/stride 解码、按类别通道选择 `fire/smoke/person`、坐标反算和 NMS。
- 当前 INT8 量化使用 `test_images/calibration/person_fire_smoke_all3/` 中的 70 张图片作为校准集。
- 板端曾出现 `failed to load labels: /opt/luckfox-ai-security/models/security_labels.txt`，这是部署文件缺失或路径不一致问题，不是模型推理问题。
- 板端曾出现 `Gather:/model.22/dfl/... unsupported indices dtype`，因此 DFL 已从 ONNX/RKNN 图中移除。
- 板端曾出现 3 类模型在 `NC1HWC2` 输出格式下反量化越界的问题，`detector.cpp` 已按逻辑通道数限制读取。

## 后处理注意事项

不同 YOLO 或 SSD 模型的输出张量格式不同，不能只看 `.rknn` 文件名判断后处理代码。接入真实模型前需要确认：

- 模型输入排列是 `NCHW` 还是 `NHWC`。
- 输入像素格式是 `RGB` 还是 `BGR`。
- 输出是否已经包含 NMS。
- 坐标是归一化坐标还是输入图尺寸坐标。
- 类别 ID 是否和 `models/labels/security_labels.txt` 一致。

## person/fire/smoke 转换命令

```sh
python3 scripts/model/export_yolov8_raw_onnx.py \
  models/onnx/person_fire_smoke_yolov8n_320_best.onnx \
  --output models/onnx/person_fire_smoke_yolov8n_320_best_raw.onnx

python3 scripts/model/onnx_to_rknn.py \
  models/onnx/person_fire_smoke_yolov8n_320_best_raw.onnx \
  --output models/rknn/security_detect_320_normal_70.rknn \
  --size 320x320 \
  --dataset test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt \
  --max-images 70 \
  --quantized-algorithm normal \
  --quantized-method channel
```

当前 70 张校准图片的本地列表为：

```text
test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt
```

原始 Windows 路径列表保留为：

```text
test_images/calibration/person_fire_smoke_all3/rknn_calibration_windows.txt
```

当前重新生成的 RKNN 文件：

```text
models/rknn/security_detect_320_normal_70.rknn
SHA256: ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c
```

M10 模型结果：

| RKNN | 输入 | 量化 | SHA256 |
| --- | --- | --- | --- |
| `models/rknn/security_detect_320_normal_70.rknn` | `320x320` | `normal/channel` | `ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c` |
| `models/rknn/security_detect.rknn` | `416x416` | `normal/channel` | `62b6e17700a5eaf5879edbe7cbb38625cf304edc0afb5aa32257e58e4aadbb49` |
| `models/rknn/security_detect_416_mmse_channel.rknn` | `416x416` | `mmse/channel` | `afbd33ee9750a3ac0038ea21d901d643af3b30c68cdbbd69fc62a30aec0ea052` |

`rknn-toolkit2 2.3.2` 的 `RKNN.config()` 未提供 `asymmetric_quantized_u8` 配置项。当前工程通过 `--quantized-algorithm`、`--quantized-method` 和 `--optimization-level` 做可复现实验。

M10 已收敛到 `320x320 normal/channel` 模型。416 方案在板端表现为全画面误报和分数集中在 `0.50` 附近，已停止作为主线。

416 mmse 变体：

```sh
python3 scripts/model/onnx_to_rknn.py \
  models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx \
  --output models/rknn/security_detect_416_mmse_channel.rknn \
  --size 416x416 \
  --dataset test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt \
  --max-images 70 \
  --quantized-algorithm mmse \
  --quantized-method channel
```

320 normal 回退模型：

```sh
python3 scripts/model/onnx_to_rknn.py \
  models/onnx/person_fire_smoke_yolov8n_320_best_raw.onnx \
  --output models/rknn/security_detect_320_normal_70.rknn \
  --size 320x320 \
  --dataset test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt \
  --max-images 70 \
  --quantized-algorithm normal \
  --quantized-method channel
```

板端复测重点：

- RKNN 是否加载为 `320x320` 输入。
- 6 路输出是否为 `bbox_s8/cls_s8/...`，其中 `cls_s*` 通道数为 3。
- raw-head 诊断日志里的 `fire_score_max`、`smoke_score_max`、`person_score_max` 是否不再集中停在 `0.50` 附近。
- VLC/网页检测框左上角是否显示 `fire`、`smoke` 或 `person`。
- 记录三类目标的召回率、误报率、推理耗时和推流帧率。
- M10 满速检测配置使用 `detect_interval_frames = 1`。deepseek 报告中的 `infer_ms = 228-238ms` 对应单路推理上限约 `4.2-4.4fps`，达到 `10fps` 需要模型单次推理耗时不超过 `100ms`。
