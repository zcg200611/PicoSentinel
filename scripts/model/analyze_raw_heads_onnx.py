#!/usr/bin/env python3
"""Analyze YOLOv8 raw-head ONNX class output distribution for one image."""

import argparse
from pathlib import Path

import numpy as np


def parse_size(value: str) -> tuple[int, int]:
    parts = value.lower().split("x")
    if len(parts) != 2:
        raise argparse.ArgumentTypeError("size must be WIDTHxHEIGHT")
    return int(parts[0]), int(parts[1])


def load_labels(path: Path) -> list[str]:
    labels = []
    with path.open("r", encoding="utf-8") as handle:
        for line in handle:
            label = line.strip()
            if label:
                labels.append(label)
    if not labels:
        raise ValueError(f"empty labels file: {path}")
    return labels


def resize_channel(src: np.ndarray, dst_w: int, dst_h: int, channel_index: int) -> np.ndarray:
    src_h, src_w, _ = src.shape
    dst = np.empty((dst_h, dst_w), dtype=np.uint8)
    scale_x = float(src_w) / float(dst_w)
    scale_y = float(src_h) / float(dst_h)

    for dy in range(dst_h):
        sy = dy * scale_y
        sy0 = int(sy)
        sy1 = min(sy0 + 1, src_h - 1)
        fy = sy - sy0
        for dx in range(dst_w):
            sx = dx * scale_x
            sx0 = int(sx)
            sx1 = min(sx0 + 1, src_w - 1)
            fx = sx - sx0

            top = (
                float(src[sy0, sx0, channel_index]) * (1.0 - fx)
                + float(src[sy0, sx1, channel_index]) * fx
            )
            bottom = (
                float(src[sy1, sx0, channel_index]) * (1.0 - fx)
                + float(src[sy1, sx1, channel_index]) * fx
            )
            dst[dy, dx] = int(top * (1.0 - fy) + bottom * fy)
    return dst


def letterbox_rgb(rgb: np.ndarray, target_w: int, target_h: int) -> tuple[np.ndarray, float, int, int]:
    src_h, src_w, channels = rgb.shape
    if channels != 3:
        raise ValueError("expected RGB image with 3 channels")

    scale = min(float(target_w) / float(src_w), float(target_h) / float(src_h))
    new_w = int(round(src_w * scale))
    new_h = int(round(src_h * scale))
    pad_left = (target_w - new_w) // 2
    pad_top = (target_h - new_h) // 2

    resized = np.empty((new_h, new_w, 3), dtype=np.uint8)
    for channel_index in range(3):
        resized[:, :, channel_index] = resize_channel(rgb, new_w, new_h, channel_index)

    out = np.full((target_h, target_w, 3), 114, dtype=np.uint8)
    out[pad_top:pad_top + new_h, pad_left:pad_left + new_w, :] = resized
    return out, scale, pad_left, pad_top


def sigmoid(values: np.ndarray) -> np.ndarray:
    return 1.0 / (1.0 + np.exp(-values))


def class_tensor(output: np.ndarray, class_count: int) -> np.ndarray:
    array = np.asarray(output)
    if array.ndim == 4 and array.shape[0] == 1 and array.shape[1] == class_count:
        return array[0]
    if array.ndim == 4 and array.shape[0] == 1 and array.shape[-1] == class_count:
        return np.transpose(array[0], (2, 0, 1))
    raise ValueError(f"unsupported class output shape: {array.shape}")


def build_input(letterboxed: np.ndarray, input_name: str, input_shape, input_type: str) -> np.ndarray:
    del input_name
    shape = [dim if isinstance(dim, int) else None for dim in input_shape]
    is_nchw = len(shape) == 4 and shape[1] == 3
    is_nhwc = len(shape) == 4 and shape[-1] == 3
    if not is_nchw and not is_nhwc:
        raise ValueError(f"unsupported ONNX input shape: {input_shape}")

    if "float" in input_type:
        data = letterboxed.astype(np.float32) / 255.0
    elif "uint8" in input_type:
        data = letterboxed.astype(np.uint8)
    elif "int8" in input_type:
        data = np.clip(np.rint(letterboxed.astype(np.float32)) - 128, -128, 127).astype(np.int8)
    else:
        raise ValueError(f"unsupported ONNX input type: {input_type}")

    if is_nchw:
        data = np.transpose(data, (2, 0, 1))[None, :, :, :]
    else:
        data = data[None, :, :, :]
    return data


def print_stats(outputs: list[np.ndarray], labels: list[str], threshold: float) -> None:
    if len(outputs) != 6:
        raise ValueError(f"expected 6 raw-head outputs, got {len(outputs)}")

    strides = [8, 16, 32]
    for scale_index in range(3):
        cls = class_tensor(outputs[scale_index * 2 + 1], len(labels))
        _, grid_h, grid_w = cls.shape
        scores = sigmoid(cls)
        best_class = np.argmax(scores, axis=0)
        best_score = np.max(scores, axis=0)
        kept_count = int(np.count_nonzero(best_score >= threshold))
        neutral_count = int(np.count_nonzero(best_score <= 0.5001))

        print(
            f"onnx raw head scale {scale_index} "
            f"stride={strides[scale_index]} "
            f"points={grid_h * grid_w} "
            f"neutral_best={neutral_count} "
            f"kept_by_threshold={kept_count}"
        )
        for class_id, label in enumerate(labels):
            class_scores = scores[class_id]
            class_logits = cls[class_id]
            print(
                f"  {label}: "
                f"logit_min={float(np.min(class_logits)):.6f} "
                f"logit_max={float(np.max(class_logits)):.6f} "
                f"logit_mean={float(np.mean(class_logits)):.6f} "
                f"score_max={float(np.max(class_scores)):.6f} "
                f"score_mean={float(np.mean(class_scores)):.6f} "
                f"score_ge_025={int(np.count_nonzero(class_scores >= 0.25))} "
                f"score_ge_threshold={int(np.count_nonzero(class_scores >= threshold))} "
                f"best_count={int(np.count_nonzero(best_class == class_id))}"
            )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--onnx", required=True, type=Path, help="raw-head ONNX model")
    parser.add_argument("--image", required=True, type=Path, help="RGB image, JPG or PNG")
    parser.add_argument("--labels", default=Path("models/labels/security_labels.txt"), type=Path)
    parser.add_argument("--size", default="320x320", type=parse_size)
    parser.add_argument("--threshold", default=0.51, type=float)
    args = parser.parse_args()

    try:
        from PIL import Image
        import onnxruntime as ort
    except ImportError as error:
        print(f"import failed: {error}")
        print("install dependencies: pip install pillow onnxruntime numpy")
        return 1

    labels = load_labels(args.labels)
    target_w, target_h = args.size

    image = Image.open(args.image).convert("RGB")
    rgb = np.asarray(image, dtype=np.uint8)
    letterboxed, scale, pad_left, pad_top = letterbox_rgb(rgb, target_w, target_h)

    session = ort.InferenceSession(str(args.onnx), providers=["CPUExecutionProvider"])
    input_meta = session.get_inputs()[0]
    input_data = build_input(letterboxed, input_meta.name, input_meta.shape, input_meta.type)
    outputs = session.run(None, {input_meta.name: input_data})

    print(f"image={args.image} orig={rgb.shape[1]}x{rgb.shape[0]} model={target_w}x{target_h}")
    print(f"letterbox scale={scale:.8f} pad_left={pad_left} pad_top={pad_top}")
    print(f"onnx={args.onnx}")
    print(f"input name={input_meta.name} shape={input_meta.shape} type={input_meta.type}")
    print(f"labels={labels}")
    print_stats(outputs, labels, args.threshold)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
