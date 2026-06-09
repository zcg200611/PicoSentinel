# 放置标签文件

标签文件用于把模型输出类别 ID 映射成人类可读名称。

当前 `security_labels.txt` 对应 person/fire/smoke 三类模型：

```text
fire
smoke
person
```

标签顺序必须和模型类别 ID 一致。当前 `person_fire_smoke_yolov8n_320_best.onnx` metadata 确认：

```text
0 fire
1 smoke
2 person
```

通用示例：

```text
person
vehicle
fire
smoke
```
