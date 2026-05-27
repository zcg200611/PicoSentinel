#!/bin/sh
# Full pipeline: export YOLOv8n ONNX → convert to RKNN for RV1106
#
# Usage:
#   ./scripts/model/convert_onnx_to_rknn.sh                          # default 320x320
#   ./scripts/model/convert_onnx_to_rknn.sh --size 320x320 --dataset test_images/raw/

set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

ONNX_OUTPUT="${PROJECT_ROOT}/models/onnx/yolov8n.onnx"
RKNN_OUTPUT="${PROJECT_ROOT}/models/rknn/security_detect.rknn"
SIZE="${1:-320}"
DATASET="${2:-}"

echo "== Step 1: Export YOLOv8n → ONNX ($SIZE x $SIZE) =="
python3 "${SCRIPT_DIR}/export_yolov8_onnx.py" \
    --output "$ONNX_OUTPUT" \
    --imgsz "$SIZE"

echo ""
echo "== Step 2: Convert ONNX → RKNN =="
CONVERT_ARGS="--size ${SIZE}x${SIZE}"
if [ -n "$DATASET" ] && [ -d "$DATASET" ]; then
    CONVERT_ARGS="$CONVERT_ARGS --dataset $DATASET"
fi

python3 "${SCRIPT_DIR}/onnx_to_rknn.py" \
    "$ONNX_OUTPUT" \
    --output "$RKNN_OUTPUT" \
    $CONVERT_ARGS

echo ""
echo "== Done =="
echo "ONNX: $ONNX_OUTPUT"
echo "RKNN: $RKNN_OUTPUT"
