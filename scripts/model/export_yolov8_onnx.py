#!/usr/bin/env python3
"""Export YOLOv8n to ONNX format for RKNN conversion."""

import argparse
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description="Export YOLOv8n to ONNX")
    parser.add_argument("--output", "-o", default="models/onnx/yolov8n.onnx")
    parser.add_argument("--imgsz", type=int, default=320, help="Input size (square)")
    parser.add_argument("--opset", type=int, default=12, help="ONNX opset version")
    args = parser.parse_args()

    try:
        from ultralytics import YOLO
    except ImportError:
        print("Error: ultralytics not installed. Run: pip install ultralytics")
        return 1

    output_path = Path(args.output)
    output_path.parent.mkdir(parents=True, exist_ok=True)

    print(f"Downloading YOLOv8n and exporting to ONNX...")
    print(f"  imgsz={args.imgsz}, opset={args.opset}")

    model = YOLO("yolov8n.pt")
    success = model.export(format="onnx", imgsz=args.imgsz, opset=args.opset)

    exported = Path("yolov8n.onnx")
    if exported.exists():
        exported.rename(output_path)
        print(f"ONNX model saved to: {output_path}")
    else:
        print("Error: ONNX export did not produce expected file")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
