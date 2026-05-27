#!/usr/bin/env python3
"""
Convert ONNX model to RKNN format for RV1106 (Luckfox Pico Ultra W).

Based on LdDl/rv1106-yolov8 (https://github.com/LdDl/rv1106-yolov8).
Handles RV1106-specific quirks: DFL transpose fix, bbox normalization,
sigmoid bake-in, 3D→4D reshape for zero-copy bug workaround.

Requirements:
    pip install rknn-toolkit2

Usage:
    python onnx_to_rknn.py yolov8n.onnx --dataset images/  # with calibration
    python onnx_to_rknn.py yolov8n.onnx --size 320x320     # override size
"""

import argparse
import sys
import tempfile
from pathlib import Path

SUPPORTED_PLATFORMS = {
    "rv1106": {"int8_only": True, "description": "Luckfox Pico Ultra W"},
}


def fix_dfl_transpose(model) -> bool:
    """
    Replace DFL 2-Transpose pattern (opset <=12) with 1-Transpose (opset 19 style).

    RV1106 NPU doesn't support Transpose with perm=[0,3,1,2] or [0,3,2,1],
    but supports perm=[0,2,1,3].
    """
    from onnx import helper

    graph = model.graph

    nodes_by_output = {}
    for node in graph.node:
        for out in node.output:
            nodes_by_output[out] = node

    nodes_by_input = {}
    for node in graph.node:
        for inp in node.input:
            nodes_by_input.setdefault(inp, []).append(node)

    def get_perm(node):
        for a in node.attribute:
            if a.name == 'perm':
                return list(a.ints)
        return None

    dfl_transpose1 = None
    dfl_transpose2 = None
    dfl_softmax = None

    for node in graph.node:
        if node.op_type != 'Transpose':
            continue
        perm = get_perm(node)
        if perm != [0, 3, 1, 2]:
            continue
        if 'dfl' not in node.name.lower():
            continue

        consumers = nodes_by_input.get(node.output[0], [])
        softmax = next((n for n in consumers if n.op_type == 'Softmax'), None)
        if softmax is None:
            continue

        consumers2 = nodes_by_input.get(softmax.output[0], [])
        transpose2 = next((n for n in consumers2 if n.op_type == 'Transpose'), None)
        if transpose2 is None or get_perm(transpose2) != [0, 3, 2, 1]:
            continue

        consumers3 = nodes_by_input.get(transpose2.output[0], [])
        conv = next((n for n in consumers3 if n.op_type == 'Conv'), None)
        if conv is None:
            continue

        dfl_transpose1 = node
        dfl_softmax = softmax
        dfl_transpose2 = transpose2
        break

    if dfl_transpose1 is None:
        return False

    print("  Found DFL 2-Transpose pattern — fixing for RV1106")

    dfl_input = dfl_transpose1.input[0]

    new_tr_out = f"{dfl_input}_transpose_fixed"
    new_transpose = helper.make_node(
        'Transpose', inputs=[dfl_input], outputs=[new_tr_out],
        perm=[0, 2, 1, 3], name="dfl_transpose_fixed"
    )

    new_sm_out = dfl_transpose2.output[0]
    new_softmax = helper.make_node(
        'Softmax', inputs=[new_tr_out], outputs=[new_sm_out],
        axis=1, name="dfl_softmax_fixed"
    )

    nodes_to_remove = {dfl_transpose1.name, dfl_softmax.name, dfl_transpose2.name}
    new_graph_nodes = []
    inserted = False
    for node in graph.node:
        if node.name in nodes_to_remove:
            if not inserted:
                new_graph_nodes.extend([new_transpose, new_softmax])
                inserted = True
            continue
        new_graph_nodes.append(node)

    del graph.node[:]
    graph.node.extend(new_graph_nodes)
    return True


def has_output_sigmoid(onnx_path: Path) -> bool:
    """Check if the ONNX model already has Sigmoid on class scores."""
    import onnx
    model = onnx.load(str(onnx_path))
    graph = model.graph

    nodes_by_output = {}
    for node in graph.node:
        for out in node.output:
            nodes_by_output[out] = node

    for output in graph.output:
        node = nodes_by_output.get(output.name)
        if node is None:
            continue
        visited = set()
        queue = [node]
        while queue:
            n = queue.pop()
            if n.name in visited:
                continue
            visited.add(n.name)
            if n.op_type == 'Sigmoid':
                return True
            if n.op_type in ('Reshape', 'Transpose', 'Concat'):
                for inp in n.input:
                    if inp in nodes_by_output:
                        queue.append(nodes_by_output[inp])
    return False


def fix_yolov8_for_rv1106(onnx_path: Path, width: int, height: int,
                          skip_sigmoid: bool = False) -> Path | None:
    """
    Fix YOLOv8 ONNX for RV1106 INT8 quantization:
    1. Split bbox and class channels
    2. Normalize bbox coords (divide by image size)
    3. Apply Sigmoid to class scores (if not already in graph)
    4. Concat back
    5. Reshape [1, C, N] → [1, C, N, 1] (zero-copy bug workaround)
    """
    import onnx
    from onnx import helper, TensorProto, numpy_helper
    import numpy as np

    model = onnx.load(str(onnx_path))
    graph = model.graph

    opset_imports = {op.domain or "": op.version for op in model.opset_import}
    opset_version = opset_imports.get("", 11)
    modified = False

    new_outputs = []
    nodes_to_add = []
    initializers_to_add = []

    for output in graph.output:
        shape = output.type.tensor_type.shape
        dims = [d.dim_value for d in shape.dim]

        if len(dims) != 3 or dims[0] != 1 or dims[1] <= 4 or dims[2] <= 100:
            new_outputs.append(output)
            continue

        num_features = dims[1]
        num_classes = num_features - 4
        num_predictions = dims[2]
        print(f"  Fixing output '{output.name}': {dims}")
        print(f"    {num_classes} classes, {num_predictions} predictions")

        bbox_name = f"{output.name}_bbox"
        class_name = f"{output.name}_class"

        if opset_version >= 13:
            split_sizes = np.array([4, num_classes], dtype=np.int64)
            split_sizes_tensor = numpy_helper.from_array(
                split_sizes, f"{output.name}_split_sizes")
            initializers_to_add.append(split_sizes_tensor)
            split_node = helper.make_node(
                'Split', inputs=[output.name, split_sizes_tensor.name],
                outputs=[bbox_name, class_name], axis=1,
                name=f"split_{output.name}")
        else:
            split_node = helper.make_node(
                'Split', inputs=[output.name],
                outputs=[bbox_name, class_name], axis=1,
                split=[4, num_classes], name=f"split_{output.name}")
        nodes_to_add.append(split_node)

        # Normalize bbox: cx/w, cy/h, w/w, h/h → range 0–1
        bbox_scale = np.array([[[
            1.0 / width, 1.0 / height, 1.0 / width, 1.0 / height
        ]]], dtype=np.float32).transpose(0, 2, 1)

        bbox_scale_tensor = numpy_helper.from_array(
            bbox_scale, f"{output.name}_bbox_scale")
        initializers_to_add.append(bbox_scale_tensor)

        bbox_norm_name = f"{output.name}_bbox_norm"
        mul_node = helper.make_node(
            'Mul', inputs=[bbox_name, bbox_scale_tensor.name],
            outputs=[bbox_norm_name],
            name=f"normalize_bbox_{output.name}")
        nodes_to_add.append(mul_node)

        if skip_sigmoid:
            class_final_name = class_name
            print("    Sigmoid already in graph — skipping")
        else:
            class_final_name = f"{output.name}_class_sigmoid"
            nodes_to_add.append(helper.make_node(
                'Sigmoid', inputs=[class_name],
                outputs=[class_final_name],
                name=f"sigmoid_class_{output.name}"))
            print("    Adding Sigmoid to class scores")

        concat_name = f"{output.name}_concat"
        nodes_to_add.append(helper.make_node(
            'Concat', inputs=[bbox_norm_name, class_final_name],
            outputs=[concat_name], axis=1,
            name=f"concat_{output.name}"))

        # 4D reshape for zero-copy bug workaround
        new_shape = [dims[0], dims[1], num_predictions, 1]
        shape_tensor = helper.make_tensor(
            f"{output.name}_shape_4d", TensorProto.INT64,
            [len(new_shape)], new_shape)
        initializers_to_add.append(shape_tensor)

        reshaped_name = f"{output.name}_4d"
        nodes_to_add.append(helper.make_node(
            'Reshape', inputs=[concat_name, shape_tensor.name],
            outputs=[reshaped_name],
            name=f"reshape_{output.name}_to_4d"))

        new_outputs.append(helper.make_tensor_value_info(
            reshaped_name, output.type.tensor_type.elem_type, new_shape))
        modified = True

    if not modified:
        return None

    graph.node.extend(nodes_to_add)
    graph.initializer.extend(initializers_to_add)
    del graph.output[:]
    graph.output.extend(new_outputs)

    temp_dir = Path(tempfile.gettempdir())
    fixed_path = temp_dir / f"{onnx_path.stem}_normalized_4d.onnx"
    onnx.save(model, str(fixed_path))
    print(f"  Saved fixed ONNX to: {fixed_path}")
    return fixed_path


def get_onnx_input_size(onnx_path: Path) -> tuple[int, int]:
    import onnx
    model = onnx.load(str(onnx_path))
    input_shape = model.graph.input[0].type.tensor_type.shape.dim
    return input_shape[3].dim_value, input_shape[2].dim_value


def parse_size(size_str: str) -> tuple[int, int]:
    if 'x' in size_str:
        parts = size_str.lower().split('x')
        return int(parts[0]), int(parts[1])
    size = int(size_str)
    return size, size


def main():
    parser = argparse.ArgumentParser(description="Convert ONNX to RKNN for RV1106")
    parser.add_argument("onnx_model", help="Path to ONNX model")
    parser.add_argument("--output", "-o", help="Output RKNN path")
    parser.add_argument("--size", help="Input size WxH, auto-detected if omitted")
    parser.add_argument("--dataset", help="Calibration dataset directory")
    parser.add_argument("--max-images", type=int, default=50,
                        help="Max calibration images (default: 50)")
    parser.add_argument("--platform", default="rv1106")
    args = parser.parse_args()

    if args.platform not in SUPPORTED_PLATFORMS:
        print(f"Unsupported platform: {args.platform}")
        return 1

    onnx_path = Path(args.onnx_model)
    if not onnx_path.exists():
        print(f"Error: ONNX file not found: {onnx_path}")
        return 1

    if args.size:
        width, height = parse_size(args.size)
    else:
        width, height = get_onnx_input_size(onnx_path)
        print(f"Auto-detected input size: {width}x{height}")

    try:
        from rknn.api import RKNN
    except ImportError:
        print("Error: rknn-toolkit2 not installed")
        return 1

    rknn_path = Path(args.output) if args.output else onnx_path.with_suffix(".rknn")

    print(f"Converting: {onnx_path}")
    print(f"Platform: {args.platform}  Size: {width}x{height}")

    rknn = RKNN(verbose=True)
    rknn.config(mean_values=[[0, 0, 0]], std_values=[[255, 255, 255]],
                target_platform=args.platform)

    onnx_to_load = onnx_path

    # Step 1: onnxslim
    simplified_path = None
    try:
        import onnxslim
        import onnx as _onnx
        print("Simplifying ONNX...")
        model_proto = _onnx.load(str(onnx_path))
        n_before = len(model_proto.graph.node)
        simplified = onnxslim.slim(model_proto)
        simplified_path = Path(tempfile.gettempdir()) / f"{onnx_path.stem}_simplified.onnx"
        _onnx.save(simplified, str(simplified_path))
        onnx_to_load = simplified_path
        print(f"  onnxslim: {n_before} → {len(simplified.graph.node)} nodes")
    except Exception as e:
        print(f"  onnxslim skipped: {e}")

    # Step 2: Fix DFL for RV1106
    dfl_fixed_path = None
    import onnx as _onnx
    print("Checking DFL head...")
    dfl_model = _onnx.load(str(onnx_to_load))
    if fix_dfl_transpose(dfl_model):
        dfl_fixed_path = Path(tempfile.gettempdir()) / f"{onnx_path.stem}_dfl_fixed.onnx"
        _onnx.save(dfl_model, str(dfl_fixed_path))
        onnx_to_load = dfl_fixed_path

    # Step 3: Fix YOLOv8 output for INT8 + zero-copy bug
    fixed_path = None
    print("Fixing YOLOv8 output for RV1106 INT8...")
    skip_sigmoid = has_output_sigmoid(onnx_to_load)
    fixed_path = fix_yolov8_for_rv1106(onnx_to_load, width, height, skip_sigmoid)
    if fixed_path:
        onnx_to_load = fixed_path

    # Step 4: Load ONNX
    print("Loading ONNX...")
    ret = rknn.load_onnx(model=str(onnx_to_load))
    if ret != 0:
        print(f"Failed to load ONNX: {ret}")
        return 1

    # Step 5: Build RKNN (always INT8 for RV1106)
    print("Building RKNN (INT8)...")
    import numpy as np
    from PIL import Image

    dataset_file = onnx_path.parent / "_dataset.txt"
    temp_images = []
    images = []

    if args.dataset:
        ds = list(Path(args.dataset).glob("*.jpg")) + list(Path(args.dataset).glob("*.png"))
        images = ds[:args.max_images] if args.max_images > 0 else ds
        if not images:
            print(f"Error: No images in {args.dataset}")
            return 1
    else:
        print("No dataset provided — using 3 random images as calibration")
        for i in range(3):
            arr = np.random.randint(0, 256, (height, width, 3), dtype=np.uint8)
            img = Image.fromarray(arr)
            p = onnx_path.parent / f"_calib_{i}.png"
            img.save(p)
            images.append(p)
            temp_images.append(p)

    with open(dataset_file, "w") as f:
        for img in images:
            f.write(f"{img.resolve()}\n")
    print(f"  {len(images)} calibration images")

    ret = rknn.build(do_quantization=True, dataset=str(dataset_file))

    dataset_file.unlink(missing_ok=True)
    for p in temp_images:
        p.unlink(missing_ok=True)

    if ret != 0:
        print(f"Build failed: {ret}")
        return 1

    # Step 6: Export
    print(f"Exporting: {rknn_path}")
    ret = rknn.export_rknn(str(rknn_path))
    if ret != 0:
        print(f"Export failed: {ret}")
        return 1

    rknn.release()

    for p in [fixed_path, dfl_fixed_path, simplified_path]:
        if p and p.exists():
            p.unlink()

    print(f"Done → {rknn_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
