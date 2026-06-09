---
name: m10-model-conclusion
description: M10 person/fire/smoke 三类模型最终结论 — 320x320 正常, 416x416 因 INT8 量化动态范围不足失败
metadata:
  type: project
---

M10 三类模型部署测试最终结论 (2026-06-09)：

**成功方案**: 320×320 输入 + normal/channel INT8 量化 + 70 张校准图
- RKNN: `security_detect_320_normal_70.rknn` SHA256 `ce74e963b59e3a727f2272dda7c1b2941b48eeb6a2a9387b21f8b6ad433ea58c`
- person 检测分数 0.893~0.919，检测框合理，30fps 推流稳定
- 标签: fire/smoke/person

**失败方案**: 416×416 三种量化策略均无法正常工作
- normal/1cal: score=0.50 全画面 fire 误报
- normal/70cal: 低于 0.51 阈值无检出
- mmse/70cal: scale 2 层 logit 塌缩到 zero_point

**关键修复**: NC1HWC2 反量化越界 SIGSEGV — 当 cls 通道数 (3) 不能被 C2=16 整除时触发。修复方法: `logical_channels = std::min(info.channels, storage_c1 * storage_c2)`

**Why**: 416 模型中间特征图(52×52)比 320(40×40)大 69%，INT8 量化后 sigmoid 输出无法有效分布，导致塌缩到 0.50 或全部负值。此问题无法通过板端调优解决。

**How to apply**: M10 交付使用 320×320 模型。如需 416 需优化训练策略或使用更高位宽量化。
