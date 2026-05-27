#!/usr/bin/env python3
"""把 YOLOv8 ONNX 裁剪为 DFL 之前的 raw head 输出。"""

import argparse
import sys
from pathlib import Path


RAW_OUTPUTS = [
    ("/model.22/cv2.0/cv2.0.2/Conv_output_0", "bbox_s8"),
    ("/model.22/cv3.0/cv3.0.2/Conv_output_0", "cls_s8"),
    ("/model.22/cv2.1/cv2.1.2/Conv_output_0", "bbox_s16"),
    ("/model.22/cv3.1/cv3.1.2/Conv_output_0", "cls_s16"),
    ("/model.22/cv2.2/cv2.2.2/Conv_output_0", "bbox_s32"),
    ("/model.22/cv3.2/cv3.2.2/Conv_output_0", "cls_s32"),
]


def main() -> int:
    parser = argparse.ArgumentParser(description="导出 YOLOv8 DFL 之前的 raw head ONNX")
    parser.add_argument("input", help="输入 YOLOv8 ONNX")
    parser.add_argument("--output", "-o", default="models/onnx/yolov8n_raw.onnx")
    args = parser.parse_args()

    try:
        import onnx
        from onnx import helper, shape_inference, utils
    except ImportError as error:
        print(f"Error: onnx import failed: {error}")
        return 1

    input_path = Path(args.input)
    output_path = Path(args.output)
    if not input_path.exists():
        print(f"Error: ONNX not found: {input_path}")
        return 1

    model = onnx.load(str(input_path))
    try:
        model = shape_inference.infer_shapes(model)
    except Exception as error:
        print(f"Error: shape inference failed: {error}")
        return 1

    value_info = {
        value.name: value
        for value in list(model.graph.value_info) + list(model.graph.output) + list(model.graph.input)
    }

    missing = [name for name, _ in RAW_OUTPUTS if name not in value_info]
    if missing:
        print("Error: raw head outputs not found:")
        for name in missing:
            print(f"  {name}")
        return 1

    # 先把目标张量追加为图输出，再用 extract_model 裁剪掉 DFL 及后续解码子图。
    # 裁剪前不重命名中间张量，否则原图中仍引用这些张量的节点会破坏拓扑检查。
    del model.graph.output[:]
    for tensor_name, _ in RAW_OUTPUTS:
        source_info = value_info[tensor_name]
        elem_type = source_info.type.tensor_type.elem_type
        dims = [dim.dim_value for dim in source_info.type.tensor_type.shape.dim]
        model.graph.output.append(helper.make_tensor_value_info(tensor_name, elem_type, dims))

    output_path.parent.mkdir(parents=True, exist_ok=True)
    temp_path = output_path.with_suffix(".tmp.onnx")
    onnx.save(model, str(temp_path))

    utils.extract_model(
        str(temp_path),
        str(output_path),
        input_names=[model.graph.input[0].name],
        output_names=[tensor_name for tensor_name, _ in RAW_OUTPUTS],
    )
    temp_path.unlink(missing_ok=True)

    final_model = onnx.load(str(output_path))
    for output, (tensor_name, output_name) in zip(final_model.graph.output, RAW_OUTPUTS):
        for node in final_model.graph.node:
            for index, value in enumerate(node.output):
                if value == tensor_name:
                    node.output[index] = output_name
        output.name = output_name
    onnx.checker.check_model(final_model)
    onnx.save(final_model, str(output_path))

    print(f"Raw ONNX saved: {output_path}")
    for output in final_model.graph.output:
        dims = [dim.dim_value for dim in output.type.tensor_type.shape.dim]
        print(f"  {output.name}: {dims}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
