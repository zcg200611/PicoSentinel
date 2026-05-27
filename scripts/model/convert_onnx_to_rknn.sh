#!/bin/sh
# 完整流程：导出 YOLOv8n ONNX → 裁剪 raw head → 转换 RKNN
#
# Usage:
#   ./scripts/model/convert_onnx_to_rknn.sh                          # default 320x320
#   ./scripts/model/convert_onnx_to_rknn.sh --size 320x320 --dataset test_images/raw/

set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

ONNX_OUTPUT="${PROJECT_ROOT}/models/onnx/yolov8n.onnx"
RAW_ONNX_OUTPUT="${PROJECT_ROOT}/models/onnx/yolov8n_raw.onnx"
RKNN_OUTPUT="${PROJECT_ROOT}/models/rknn/security_detect.rknn"
SIZE="320"
DATASET="${PROJECT_ROOT}/test_images/raw"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --size)
            if [ "$#" -lt 2 ]; then
                echo "missing value for --size" >&2
                exit 1
            fi
            SIZE="$2"
            shift 2
            ;;
        --size=*)
            SIZE="${1#*=}"
            shift
            ;;
        --dataset)
            if [ "$#" -lt 2 ]; then
                echo "missing value for --dataset" >&2
                exit 1
            fi
            DATASET="$2"
            shift 2
            ;;
        --dataset=*)
            DATASET="${1#*=}"
            shift
            ;;
        *)
            SIZE="$1"
            shift
            ;;
    esac
done

echo "== Step 1: Export YOLOv8n → ONNX ($SIZE x $SIZE) =="
python3 "${SCRIPT_DIR}/export_yolov8_onnx.py" \
    --output "$ONNX_OUTPUT" \
    --imgsz "$SIZE"

echo ""
echo "== Step 2: Cut DFL and export raw head ONNX =="
python3 "${SCRIPT_DIR}/export_yolov8_raw_onnx.py" \
    "$ONNX_OUTPUT" \
    --output "$RAW_ONNX_OUTPUT"

echo ""
echo "== Step 3: Convert raw ONNX → RKNN =="
CONVERT_ARGS="--size ${SIZE}x${SIZE}"
if echo "$SIZE" | grep -q 'x'; then
    CONVERT_ARGS="--size ${SIZE}"
fi

if [ -n "$DATASET" ] && [ -d "$DATASET" ]; then
    CONVERT_ARGS="$CONVERT_ARGS --dataset $DATASET"
else
    echo "warning: calibration dataset not found, converter will use random images: $DATASET"
fi

python3 "${SCRIPT_DIR}/onnx_to_rknn.py" \
    "$RAW_ONNX_OUTPUT" \
    --output "$RKNN_OUTPUT" \
    $CONVERT_ARGS

echo ""
echo "== Done =="
echo "ONNX: $ONNX_OUTPUT"
echo "Raw ONNX: $RAW_ONNX_OUTPUT"
echo "RKNN: $RKNN_OUTPUT"
