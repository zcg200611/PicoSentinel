# 测试说明

本目录记录测试图片、测试命令和预期输出。

## 测试顺序

1. PC 端验证模型输入输出。
2. PC 端验证 ONNX 模型。
3. PC 端转换 RKNN。
4. 板端验证 RKNN 单张图片。
5. 板端验证摄像头实时画面。
6. 长时间运行稳定性测试。

## 测试图片目录

- `test_images/raw/`：原始测试图片。
- `test_images/expected/`：期望结果说明或标注。
- `test_images/results/`：程序实际输出结果。
