# person_fire_smoke_all3 calibration set

This directory is the reproducible INT8 calibration set for the 416x416 person/fire/smoke RKNN model.

## Contents

- `001_bothFireAndSmoke_*.jpg` to `060_bothFireAndSmoke_*.jpg`: images containing `fire`, `smoke`, and `person`.
- `061_negative_neitherFireNorSmoke_*.jpg` to `070_negative_neitherFireNorSmoke_*.jpg`: negative images with `fire=0`, `smoke=0`, and `person=0`.
- `manifest.txt`: original source path and per-image object counts.
- `rknn_calibration.txt`: Linux local relative-path list used for reproducible conversion.
- `rknn_calibration_windows.txt`: original imported Windows path list kept for traceability.

## Conversion

```sh
python3 scripts/model/onnx_to_rknn.py \
  models/onnx/person_fire_smoke_yolov8n_416_best_raw.onnx \
  --output models/rknn/security_detect.rknn \
  --size 416x416 \
  --dataset test_images/calibration/person_fire_smoke_all3 \
  --max-images 70
```

Current calibration list:

```text
test_images/calibration/person_fire_smoke_all3/rknn_calibration.txt
SHA256: 83b691c4f34c5ca7163b462731cb29207ed25de157136209eaddcac5ed1c9606
```

Current RKNN:

```text
models/rknn/security_detect.rknn
SHA256: 62b6e17700a5eaf5879edbe7cbb38625cf304edc0afb5aa32257e58e4aadbb49
```
