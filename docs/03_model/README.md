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
- 输入尺寸先用 320x320。
- 当前模型只可靠检测 `person`。
- `fire` 需要自定义训练或导入包含火焰类别的模型后再接入。
- 优先选择单模型方案，先不要同时加载多个模型。
- 量化优先使用 int8，降低内存和算力压力。
- 如果后续要加入烟雾检测，可以再扩展 `smoke` 类别。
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
| 原始模型 | `models/original/yolov8n.pt` (6.3MB, COCO 80类预训练) |
| ONNX | `models/onnx/yolov8n_raw.onnx` (由 `yolov8n.onnx` 裁剪 DFL 后生成，6 个 raw head 输出) |
| RKNN | `models/rknn/security_detect.rknn` (INT8量化，raw head 输出) |
| 输入尺寸 | `320x320` |
| 类别 | `person` (COCO class 0) |
| 量化 | `int8` (asymmetric_affine) |
| 转换工具 | `rknn-toolkit2==2.3.2` + `onnx==1.18.0` |
| 转换脚本 | `scripts/model/export_yolov8_raw_onnx.py` / `scripts/model/onnx_to_rknn.py` / `scripts/model/convert_onnx_to_rknn.sh` |
| RKNN内部内存 | raw head 模型约 700KB |
| RKNN权重内存 | raw head 模型约 3.1MB |

## 当前 M3 判定

当前 COCO person 检测已通过板端验证。现用模型是 COCO 80 类 YOLOv8n，`person` 对应 COCO class 0。

注意事项：

- `models/labels/security_labels.txt` 里虽然预留了 `fire`，但当前 COCO 模型不能做可靠火焰检测。
- RKNN 模型输出 YOLOv8 DFL 之前的 raw head：`bbox_s8/cls_s8/bbox_s16/cls_s16/bbox_s32/cls_s32`。
- C++ 后处理负责 DFL softmax、grid/stride 解码、class 0 person 过滤、坐标反算和 NMS。
- 板端曾出现 `failed to load labels: /opt/luckfox-ai-security/models/security_labels.txt`，这是部署文件缺失或路径不一致问题，不是模型推理问题。
- 板端曾出现 `Gather:/model.22/dfl/... unsupported indices dtype`，因此 DFL 已从 ONNX/RKNN 图中移除。

## 后处理注意事项

不同 YOLO 或 SSD 模型的输出张量格式不同，不能只看 `.rknn` 文件名判断后处理代码。接入真实模型前需要确认：

- 模型输入排列是 `NCHW` 还是 `NHWC`。
- 输入像素格式是 `RGB` 还是 `BGR`。
- 输出是否已经包含 NMS。
- 坐标是归一化坐标还是输入图尺寸坐标。
- 类别 ID 是否和 `models/labels/security_labels.txt` 一致。

## fire 接入要求

当前不能通过修改标签文件启用 fire。要加入 fire 检测，需要同时满足：

- 模型训练集或来源模型包含 `fire` 类。
- 导出的 ONNX/RKNN 输出类别通道包含 `fire` 对应 class id。
- `models/labels/security_labels.txt` 的顺序与模型类别顺序一致。
- `detector.cpp` 后处理从当前的 class 0 person 过滤，改为按目标类别列表解析 `person` 和 `fire`。
- 单张图片和摄像头模式分别验证 fire 的召回率、误报率和阈值。
