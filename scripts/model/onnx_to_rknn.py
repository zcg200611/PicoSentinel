#!/usr/bin/env python3
"""
YOLOv8 ONNX → RKNN 模型转换脚本（目标平台：RV1106 / Luckfox Pico Ultra W）

本脚本基于 LdDl/rv1106-yolov8 (https://github.com/LdDl/rv1106-yolov8) 修改，
处理 RV1106 NPU 的几个特殊限制：
  1. 不支持的 Transpose 排列（修复 DFL 双 Transpose 为单 Transpose）
  2. INT8 量化 + 非对称仿射量化参数
  3. 边界框坐标归一化 + Sigmoid 烘焙到 ONNX 图中
  4. 3D→4D 输出 reshape（解决 zero-copy bug）

环境要求：
  pip install rknn-toolkit2 onnx onnxslim ultralytics

用法：
  python onnx_to_rknn.py yolov8n.onnx                        # 自动检测尺寸
  python onnx_to_rknn.py yolov8n.onnx --size 320x320         # 指定输入尺寸
  python onnx_to_rknn.py yolov8n.onnx --dataset images/      # 用真实图片目录校准
  python onnx_to_rknn.py yolov8n.onnx --dataset list.txt     # 用图片列表校准
  python onnx_to_rknn.py yolov8n.onnx -o output.rknn         # 指定输出路径
"""

import argparse
import sys
import tempfile
from pathlib import Path

# ---- 支持的平台列表 ----
# RV1106 只支持 INT8 量化模型（不支持 FP16/BF16）
SUPPORTED_PLATFORMS = {
    "rv1106": {"int8_only": True, "description": "Luckfox Pico Ultra W"},
}


# ============================================================================
# DFL（Distribution Focal Loss）Transpose 修复
# ============================================================================
#
# 背景知识 — YOLOv8 的 DFL 结构：
#   DFL 是 YOLOv8 检测头中的最后一层，负责把 64 个边界框特征值
#   解码为 4 个坐标值 (cx, cy, w, h)。
#
#   在 ONNX opset ≤ 12 时，DFL 导出为：
#     Reshape → Transpose(perm=[0,3,1,2]) → Softmax
#     → Transpose(perm=[0,3,2,1]) → Conv(arange weights)
#
#   问题：
#     RV1106 NPU 不支持 Transpose(perm=[0,3,1,2]) 也不支持 [0,3,2,1]。
#     opset 19 风格的 DFL 只用一次 Transpose(perm=[0,2,1,3])，
#     这个排列 RV1106 是支持的。
#
# 修复策略：
#   把两次 Transpose + 中间 Softmax 替换为：
#     Transpose(perm=[0,2,1,3]) → Softmax(axis=1)
#
#   两个版本计算等价（输入 [1,4,16,N] → 输出 Conv 看到的形状相同），
#   但修复版只用一个 Transpose，避免了 NPU 不支持的排列。
#
def fix_dfl_transpose(model) -> bool:
    """
    将 YOLOv8 DFL 的 2-Transpose 模式替换为 RV1106 兼容的 1-Transpose 模式。

    参数:
        model: ONNX ModelProto（会被原地修改）

    返回:
        True 如果找到并修复了 DFL 模式，False 表示模型不含此模式
    """
    from onnx import helper

    graph = model.graph

    # ---- 构建查找表，方便在图里快速定位节点 ----
    # nodes_by_output: 张量名 → 产生该张量的节点
    nodes_by_output = {}
    for node in graph.node:
        for out in node.output:
            nodes_by_output[out] = node

    # nodes_by_input: 张量名 → 消费该张量的节点列表
    nodes_by_input = {}
    for node in graph.node:
        for inp in node.input:
            nodes_by_input.setdefault(inp, []).append(node)

    def get_perm(node):
        """从 Transpose 节点中提取 perm 属性"""
        for a in node.attribute:
            if a.name == 'perm':
                return list(a.ints)
        return None

    dfl_transpose1 = None   # 第一个 Transpose([0,3,1,2])
    dfl_transpose2 = None   # 第二个 Transpose([0,3,2,1])
    dfl_softmax = None      # 中间的 Softmax

    # ---- 搜索 DFL 的 2-Transpose 模式 ----
    # 查找链：Transpose([0,3,1,2]) → Softmax → Transpose([0,3,2,1]) → Conv
    for node in graph.node:
        if node.op_type != 'Transpose':
            continue
        perm = get_perm(node)
        if perm != [0, 3, 1, 2]:
            continue
        # 只在 DFL 相关的节点中搜索（避免误匹配其他 Transpose）
        if 'dfl' not in node.name.lower():
            continue

        # 找这个 Transpose 后面跟着的 Softmax
        consumers = nodes_by_input.get(node.output[0], [])
        softmax = next((n for n in consumers if n.op_type == 'Softmax'), None)
        if softmax is None:
            continue

        # 找 Softmax 后面跟着的 Transpose([0,3,2,1])
        consumers2 = nodes_by_input.get(softmax.output[0], [])
        transpose2 = next((n for n in consumers2 if n.op_type == 'Transpose'), None)
        if transpose2 is None or get_perm(transpose2) != [0, 3, 2, 1]:
            continue

        # 确认后面有 Conv 节点（DFL 的加权求和）
        consumers3 = nodes_by_input.get(transpose2.output[0], [])
        conv = next((n for n in consumers3 if n.op_type == 'Conv'), None)
        if conv is None:
            continue

        dfl_transpose1 = node
        dfl_softmax = softmax
        dfl_transpose2 = transpose2
        break

    if dfl_transpose1 is None:
        return False  # 没有找到 DFL 模式，可能已经修复过

    print("  Found DFL 2-Transpose pattern — fixing for RV1106")

    # ---- 构建替换节点 ----
    # 新 Transpose: 输入相同，perm 改为 [0,2,1,3]（RV1106 支持）
    dfl_input = dfl_transpose1.input[0]
    new_tr_out = f"{dfl_input}_transpose_fixed"
    new_transpose = helper.make_node(
        'Transpose', inputs=[dfl_input], outputs=[new_tr_out],
        perm=[0, 2, 1, 3], name="dfl_transpose_fixed"
    )

    # 新 Softmax: 输出连接到原 Transpose2 的输出（保持下游连接）
    new_sm_out = dfl_transpose2.output[0]
    new_softmax = helper.make_node(
        'Softmax', inputs=[new_tr_out], outputs=[new_sm_out],
        axis=1, name="dfl_softmax_fixed"
    )

    # ---- 在原图中替换节点 ----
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

    # 清空并重新赋值（Python 处理 protobuf 的特殊方式）
    del graph.node[:]
    graph.node.extend(new_graph_nodes)
    return True


# ============================================================================
# 检查 ONNX 输出是否已经包含 Sigmoid 激活
# ============================================================================
#
# YOLOv8 的不同导出版本可能已经对类别分数应用了 Sigmoid。
# 这个函数沿输出节点往前追溯，检查是否存在 Sigmoid 节点。
#
# 为什么要检查？
#   如果模型中已有 Sigmoid，我们就不需要再加一个（避免双重 sigmoid 导致分数被压低）。
#   如果模型中没有 Sigmoid，我们需要手动添加（确保分数在 0~1 范围内）。
#
def has_output_sigmoid(onnx_path: Path) -> bool:
    """
    从 ONNX 模型的输出节点前向追溯，检查是否已有 Sigmoid 操作。

    参数:
        onnx_path: ONNX 文件路径

    返回:
        True 如果输出路径上已有 Sigmoid 节点
    """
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

        # BFS 追溯：从输出节点往回走，只穿过 Reshape/Transpose/Concat
        visited = set()
        queue = [node]
        while queue:
            n = queue.pop()
            if n.name in visited:
                continue
            visited.add(n.name)
            if n.op_type == 'Sigmoid':
                return True
            # 只追溯不会改变语义的"通路"节点
            if n.op_type in ('Reshape', 'Transpose', 'Concat'):
                for inp in n.input:
                    if inp in nodes_by_output:
                        queue.append(nodes_by_output[inp])
    return False


# ============================================================================
# YOLOv8 输出修正（INT8 量化适配 + zero-copy bug 规避）
# ============================================================================
#
# 这个函数对 ONNX 输出做三件事：
#
# 1. 拆分边界框和类别通道
#    YOLOv8 输出 [1, 84, N] 其中前 4 通道是边界框 (cx,cy,w,h)，
#    后 80 通道是 COCO 类别分数。拆开后可以分别处理。
#
# 2. 边界框坐标归一化
#    ONNX 输出的是网格坐标（范围 0~input_size），除以输入尺寸
#    归一化到 [0,1] 范围。这样 INT8 量化的动态范围更充分利用。
#    → 相当于在 ONNX 图中插入 Mul(bbox, [1/w, 1/h, 1/w, 1/h])
#
# 3. 类别分数 Sigmoid
#    YOLOv8 的类别输出是原始 logit（未经过激活函数），需要用
#    Sigmoid 转为概率分数。如果模型中已有 Sigmoid 则跳过。
#
# 4. 3D → 4D reshape
#    [1, C, N] → [1, C, N, 1]
#    RV1106 的 zero-copy 输出接口在某些驱动版本下无法正确处理
#    3 维输出，加上第 4 维（长度为 1）可以规避这个 bug。
#
def fix_yolov8_for_rv1106(onnx_path: Path, width: int, height: int,
                          skip_sigmoid: bool = False) -> Path | None:
    """
    修正 YOLOv8 ONNX 输出，适配 RV1106 INT8 量化。

    参数:
        onnx_path:   输入 ONNX 文件路径
        width:       模型输入宽度（如 320）
        height:      模型输入高度（如 320）
        skip_sigmoid: 如果模型中已有 Sigmoid 则设为 True

    返回:
        修正后的 ONNX 文件路径，如果无需修正则返回 None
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
    nodes_to_add = []           # 新增的节点（Split, Sigmoid, Concat, Reshape 等）
    initializers_to_add = []    # 新增的常量（split 大小、归一化因子、reshape 形状）

    for output in graph.output:
        shape = output.type.tensor_type.shape
        dims = [d.dim_value for d in shape.dim]

        # 只处理 3 维输出 [1, C, N] 且是 YOLO 检测输出（C > 4, N > 100）
        if len(dims) != 3 or dims[0] != 1 or dims[1] <= 4 or dims[2] <= 100:
            new_outputs.append(output)
            continue

        num_features = dims[1]           # 总通道数（84 = 4 bbox + 80 class）
        num_classes = num_features - 4   # 类别数（COCO = 80）
        num_predictions = dims[2]        # 预测框数量（2100 = 40²+20²+10²）

        print(f"  Fixing output '{output.name}': {dims}")
        print(f"    {num_classes} classes, {num_predictions} predictions")

        bbox_name = f"{output.name}_bbox"
        class_name = f"{output.name}_class"

        # ---- (1) 拆分 bbox(4ch) 和 class(80ch) ----
        # opset < 13: Split 的 split 参数是属性
        # opset ≥ 13: Split 的 split 参数是输入张量（支持动态切分）
        if opset_version >= 13:
            # 新写法：分割大小作为输入张量传入
            split_sizes = np.array([4, num_classes], dtype=np.int64)
            split_sizes_tensor = numpy_helper.from_array(
                split_sizes, f"{output.name}_split_sizes")
            initializers_to_add.append(split_sizes_tensor)
            split_node = helper.make_node(
                'Split', inputs=[output.name, split_sizes_tensor.name],
                outputs=[bbox_name, class_name], axis=1,
                name=f"split_{output.name}")
        else:
            # 旧写法：分割大小作为属性
            split_node = helper.make_node(
                'Split', inputs=[output.name],
                outputs=[bbox_name, class_name], axis=1,
                split=[4, num_classes], name=f"split_{output.name}")
        nodes_to_add.append(split_node)

        # ---- (2) 边界框归一化 ----
        # 归一化因子: [1/width, 1/height, 1/width, 1/height]
        # 作用：cx∈[0,320] → cx/320 ∈ [0,1]
        bbox_scale = np.array([[[
            1.0 / width, 1.0 / height, 1.0 / width, 1.0 / height
        ]]], dtype=np.float32).transpose(0, 2, 1)  # 变形为 [1, 4, 1]

        bbox_scale_tensor = numpy_helper.from_array(
            bbox_scale, f"{output.name}_bbox_scale")
        initializers_to_add.append(bbox_scale_tensor)

        bbox_norm_name = f"{output.name}_bbox_norm"
        mul_node = helper.make_node(
            'Mul', inputs=[bbox_name, bbox_scale_tensor.name],
            outputs=[bbox_norm_name],
            name=f"normalize_bbox_{output.name}")
        nodes_to_add.append(mul_node)

        # ---- (3) 类别分数 Sigmoid ----
        if skip_sigmoid:
            class_final_name = class_name  # 模型已有，直接使用
            print("    Sigmoid already in graph — skipping")
        else:
            class_final_name = f"{output.name}_class_sigmoid"
            nodes_to_add.append(helper.make_node(
                'Sigmoid', inputs=[class_name],
                outputs=[class_final_name],
                name=f"sigmoid_class_{output.name}"))
            print("    Adding Sigmoid to class scores")

        # ---- (4) 合并并 reshape 为 4D ----
        concat_name = f"{output.name}_concat"
        nodes_to_add.append(helper.make_node(
            'Concat', inputs=[bbox_norm_name, class_final_name],
            outputs=[concat_name], axis=1,
            name=f"concat_{output.name}"))

        # [1, C, N] → [1, C, N, 1]（规避 zero-copy bug）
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

        # 更新输出声明：新输出是 4 维的
        new_outputs.append(helper.make_tensor_value_info(
            reshaped_name, output.type.tensor_type.elem_type, new_shape))
        modified = True

    if not modified:
        return None

    # 把新增的节点和常量追加到图的原节点后面
    graph.node.extend(nodes_to_add)
    graph.initializer.extend(initializers_to_add)
    # 替换输出
    del graph.output[:]
    graph.output.extend(new_outputs)

    temp_dir = Path(tempfile.gettempdir())
    fixed_path = temp_dir / f"{onnx_path.stem}_normalized_4d.onnx"
    onnx.save(model, str(fixed_path))
    print(f"  Saved fixed ONNX to: {fixed_path}")
    return fixed_path


# ---- 辅助函数：获取 ONNX 模型的输入尺寸 ----
def get_onnx_input_size(onnx_path: Path) -> tuple[int, int]:
    """从 ONNX 模型文件中读取输入张量的宽高（W, H）"""
    import onnx
    model = onnx.load(str(onnx_path))
    input_shape = model.graph.input[0].type.tensor_type.shape.dim
    # NCHW 格式：dim[3]=W, dim[2]=H
    return input_shape[3].dim_value, input_shape[2].dim_value


# ---- 辅助函数：解析 "WxH" 格式的尺寸字符串 ----
def parse_size(size_str: str) -> tuple[int, int]:
    """解析 '320x320' 或 '320' 格式的尺寸为 (width, height)"""
    if 'x' in size_str:
        parts = size_str.lower().split('x')
        return int(parts[0]), int(parts[1])
    size = int(size_str)
    return size, size


# ============================================================================
# 主流程：ONNX→RKNN 转换的完整流水线
# ============================================================================
#
# 转换步骤：
#   Step 1 - onnxslim 简化图结构（合并冗余节点）
#   Step 2 - 修复 DFL Transpose（RV1106 兼容性）
#   Step 3 - 修正输出（拆分+归一化+Sigmoid+4D reshape）
#   Step 4 - 加载 ONNX 到 rknn-toolkit2
#   Step 5 - INT8 量化构建（build）
#   Step 6 - 导出 .rknn 文件
#
def main():
    parser = argparse.ArgumentParser(description="Convert ONNX to RKNN for RV1106")
    parser.add_argument("onnx_model", help="Path to ONNX model")
    parser.add_argument("--output", "-o", help="Output RKNN path (default: same name .rknn)")
    parser.add_argument("--size", help="Input size WxH, auto-detected if omitted")
    parser.add_argument("--dataset", help="Calibration dataset directory or image list")
    parser.add_argument("--max-images", type=int, default=50,
                        help="Max calibration images (default: 50)")
    parser.add_argument("--platform", default="rv1106")
    parser.add_argument("--quantized-algorithm", default="normal",
                        choices=["normal", "mmse", "kl_divergence", "gdq"],
                        help="RKNN quantized_algorithm (default: normal)")
    parser.add_argument("--quantized-method", default="channel",
                        help="RKNN quantized_method (default: channel)")
    parser.add_argument("--optimization-level", type=int, default=3,
                        help="RKNN optimization_level (default: 3)")
    args = parser.parse_args()

    if args.platform not in SUPPORTED_PLATFORMS:
        print(f"Unsupported platform: {args.platform}")
        return 1

    onnx_path = Path(args.onnx_model)
    if not onnx_path.exists():
        print(f"Error: ONNX file not found: {onnx_path}")
        return 1

    # 确定输入尺寸
    if args.size:
        width, height = parse_size(args.size)
    else:
        width, height = get_onnx_input_size(onnx_path)
        print(f"Auto-detected input size: {width}x{height}")

    # 导入验证
    try:
        from rknn.api import RKNN
    except ImportError:
        print("Error: rknn-toolkit2 not installed. Run: pip install rknn-toolkit2")
        return 1

    rknn_path = Path(args.output) if args.output else onnx_path.with_suffix(".rknn")

    print(f"Converting: {onnx_path}")
    print(f"Platform: {args.platform}  Size: {width}x{height}")

    # 创建 RKNN 对象并配置
    # mean_values/std_values: 不做归一化（图像数据已经是 [0,255] uint8 → int8）
    rknn = RKNN(verbose=True)
    rknn.config(mean_values=[[0, 0, 0]], std_values=[[255, 255, 255]],
                quantized_algorithm=args.quantized_algorithm,
                quantized_method=args.quantized_method,
                optimization_level=args.optimization_level,
                target_platform=args.platform)
    print(f"Quantization: algorithm={args.quantized_algorithm} "
          f"method={args.quantized_method} optimization_level={args.optimization_level}")

    onnx_to_load = onnx_path

    # =====================================================================
    # Step 1: onnxslim — 简化 ONNX 图，合并冗余常量折叠
    # =====================================================================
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

    # =====================================================================
    # Step 2: 修复 DFL Transpose（RV1106 NPU 不支持某些排列）
    # =====================================================================
    dfl_fixed_path = None
    import onnx as _onnx
    print("Checking DFL head...")
    dfl_model = _onnx.load(str(onnx_to_load))
    if fix_dfl_transpose(dfl_model):
        dfl_fixed_path = Path(tempfile.gettempdir()) / f"{onnx_path.stem}_dfl_fixed.onnx"
        _onnx.save(dfl_model, str(dfl_fixed_path))
        onnx_to_load = dfl_fixed_path

    # =====================================================================
    # Step 3: 修正 YOLOv8 输出（拆分/归一化/Sigmoid/4D reshape）
    # =====================================================================
    fixed_path = None
    print("Fixing YOLOv8 output for RV1106 INT8...")
    skip_sigmoid = has_output_sigmoid(onnx_to_load)
    fixed_path = fix_yolov8_for_rv1106(onnx_to_load, width, height, skip_sigmoid)
    if fixed_path:
        onnx_to_load = fixed_path

    # =====================================================================
    # Step 4: 加载修改后的 ONNX 到 rknn-toolkit2
    # =====================================================================
    # load_onnx 内部会做 ONNX Runtime 推理来折叠常量、优化图结构
    print("Loading ONNX...")
    ret = rknn.load_onnx(model=str(onnx_to_load))
    if ret != 0:
        print(f"Failed to load ONNX: {ret}")
        return 1

    # =====================================================================
    # Step 5: 构建 RKNN 模型（INT8 量化）
    # =====================================================================
    # 量化需要校准数据集（dataset）：给模型喂一些代表性图片，
    # 统计每一层的激活值范围，据此确定最优的 INT8 量化 scale/zero_point。
    # 如果没有提供真实校准集，用随机噪声图片代替（效果会差，仅用于测试）。
    print("Building RKNN (INT8)...")
    import numpy as np
    from PIL import Image

    dataset_file = onnx_path.parent / "_dataset.txt"  # 校准图片列表文件
    temp_images = []   # 临时生成的随机校准图（用完删除）
    images = []

    if args.dataset:
        dataset_path = Path(args.dataset)
        if dataset_path.is_file():
            ds = []
            for line in dataset_path.read_text().splitlines():
                image_path = line.strip()
                if not image_path or image_path.startswith("#"):
                    continue
                ds.append(Path(image_path))
        else:
            ds = sorted(dataset_path.glob("*.jpg")) \
                + sorted(dataset_path.glob("*.jpeg")) \
                + sorted(dataset_path.glob("*.png"))
        images = ds[:args.max_images] if args.max_images > 0 else ds
        if not images:
            print(f"Error: No images in {args.dataset}")
            return 1
        missing = [img for img in images if not img.exists()]
        if missing:
            print("Error: Calibration image paths not found:")
            for img in missing[:20]:
                print(f"  {img}")
            if len(missing) > 20:
                print(f"  ... {len(missing) - 20} more")
            return 1
    else:
        # 没有校准集时用随机图片（不建议用于生产环境）
        print("No dataset provided — using 3 random images as calibration")
        for i in range(3):
            arr = np.random.randint(0, 256, (height, width, 3), dtype=np.uint8)
            img = Image.fromarray(arr)
            p = onnx_path.parent / f"_calib_{i}.png"
            img.save(p)
            images.append(p)
            temp_images.append(p)

    # 把校准图片路径写入 dataset 文件
    with open(dataset_file, "w") as f:
        for img in images:
            f.write(f"{img.resolve()}\n")
    print(f"  {len(images)} calibration images")

    # do_quantization=True → INT8 量化
    ret = rknn.build(do_quantization=True, dataset=str(dataset_file))

    # 清理临时文件
    dataset_file.unlink(missing_ok=True)
    for p in temp_images:
        p.unlink(missing_ok=True)

    if ret != 0:
        print(f"Build failed: {ret}")
        return 1

    # =====================================================================
    # Step 6: 导出 .rknn 文件
    # =====================================================================
    print(f"Exporting: {rknn_path}")
    ret = rknn.export_rknn(str(rknn_path))
    if ret != 0:
        print(f"Export failed: {ret}")
        return 1

    # 释放 RKNN 资源
    rknn.release()

    # 清理中间临时 ONNX 文件
    for p in [fixed_path, dfl_fixed_path, simplified_path]:
        if p and p.exists():
            p.unlink()

    print(f"Done → {rknn_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
