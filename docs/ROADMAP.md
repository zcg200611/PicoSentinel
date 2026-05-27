# 开发路线图

## M0：工程基础

- 初始化 Git 仓库。
- 固定目录结构和忽略规则。
- 明确文档层、模型层、应用 APP 层职责。

## M1：APP 最小闭环

- 读取配置文件。
- 支持 `image` 输入模式。
- 初始化检测器占位。
- 输出检测结果和告警占位。
- 能在开发机或 Linux 虚拟机完成 CMake 构建。

## M2：板端部署验证

- 使用 Luckfox SDK 工具链交叉编译。
- 部署到 `/opt/luckfox-ai-security/`。
- 手动运行程序并确认配置、模型、标签路径。
- 编写板端检查脚本，记录内存、存储、摄像头、网络状态。

## M3：模型接入 ✅ (已完成)

- 选型 YOLOv8n，COCO 预训练权重，320x320 输入。
- 导出 ONNX（opset 12，输出 [1, 84, 2100]）。
- 转换为 RV1106 可用的 RKNN（INT8 量化，9.1MB）。
  - DFL Transpose 修复（2-Transpose → 1-Transpose）。
  - BBox 归一化 + Sigmoid bake-in 保证 INT8 量化精度。
  - 4D reshape [1,84,N]→[1,84,N,1] 规避 zero-copy bug。
- C++ detector 完整实现：stb_image 加载 → bilinear resize + letterbox → NCHW 归一化 → RKNN 推理 → 后处理 → NMS → 坐标反算。
- 板端已交叉编译验证通过（ARM 32-bit, 294K, 链接 librknnmrt）。
- 当前仅 COCO person（class 0）可检，fire 后续加自定义模型。

## M4：摄像头输入

- 确认摄像头设备节点和格式。
- 先抓取单帧保存，再接入实时检测。
- 控制帧率，避免 256 MB RAM 下内存压力过高。

## M5：告警和自启动

- 保存告警图片或事件摘要。
- 接入 GPIO 告警。
- 接入 MQTT 上报。
- 接入 systemd 或 init.d 自启动。
- 长时间运行测试，观察内存、CPU、eMMC 写入和网络重连。
