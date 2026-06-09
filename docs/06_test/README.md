# 测试说明

本目录记录测试图片、测试命令和预期输出。

## 测试状态

| 里程碑 | 状态 | 报告 |
|--------|:----:|------|
| M5: RTSP 推流 + ISP 校准 | ✅ 已验证 | [TR-2026-0606-001](../test_report/TR-2026-0606-001.md) |
| M6: 30fps + 异步推理 + HUD | ✅ 已验证 | [TR-2026-0606-001](../test_report/TR-2026-0606-001.md) |
| M7: 告警图片保存 | ✅ 已验证 | [TR-2026-0606-001](../test_report/TR-2026-0606-001.md) |
| M8: 服务端 MVP | ✅ 已验证 | [TR-2026-0606-001](../test_report/TR-2026-0606-001.md) |
| M9: MQTT + GPIO | ✅ 已验证 | [TR-2026-0606-001](../test_report/TR-2026-0606-001.md) |
| M10: Person/Fire/Smoke 模型 | ⏳ 待板端验证 | [验证清单](fire_smoke_rknn_validation.md) |

当前 person/fire/smoke RKNN 板端验证清单见：

- [Person/Fire/Smoke RKNN 板端验证清单](fire_smoke_rknn_validation.md)
- [最新集成测试报告](../test_report/TR-2026-0606-001.md)

## 测试顺序

1. PC 端验证模型输入输出。
2. PC 端验证 ONNX 模型。
3. PC 端转换 RKNN。
4. 板端验证 RKNN 单张图片。
5. 板端验证摄像头实时画面。
6. 板端验证 RTSP 推流（VLC 查看）。
7. 长时间运行稳定性测试（>30分钟，观察推流是否中断）。

## 运行状态解读

程序运行时的关键日志：

```text
# 正常启动（rkaiq + VI + VENC + RTSP）
camera input: backend=RKMPI/VI dev=0 pipe=0 channel=0
RKAiq: sensor=m00_b_sc3336 4-0030 iq_dir=/etc/iqfiles
rk_aiq_uapi_sysctl_start success.
RKAiq: started with IQ directory /etc/iqfiles
detect interval frames: 5
overlay interval frames: 1
RKMPI/VI frame: 576x324 stride=576 ...
RKMPI/VENC H.264: chn=7 576x324 ... fps=30 bitrate=3072kbps ...
RTSP: direct VI frame path enabled ...

# 推流状态
status: frames=300 detected=28 alarms=... fps=29.97 detect_fps=2.8 ...
RTSP frame: encoded=300 seq=... nalu=I len=... ...
RTSP stats: push=300 send_ok=300 get_ok=300 tx=300 ...

# 检测结果（三类模型）
frame 100: detections=1 seq=100
  person score=0.78 box=(0,2 415x323)

frame 100: detections=2 seq=337
  fire score=0.78 box=(76,0 198x123)
  smoke score=0.73 box=(210,20 220x160)

# GPIO 异步脉冲（无阻塞）
GPIO alarm pulse scheduled: /dev/gpiochip1 line=0 active_high=false pulse_ms=200
GPIO alarm pulse: /dev/gpiochip1 line=0 active_high=false pulse_ms=200

# MQTT 发布
MQTT alarm publish: 172.32.0.100:1883 topic luckfox/security/events published=1 detections=1
```

## 验证清单（M5-M9 已验证项 ✅）

- [x] rkaiq 启动成功（日志含 `rk_aiq_uapi_sysctl_start success`）
- [x] 相机画面色彩正常（ISP 3A 自动校准）
- [x] VLC 打开 `rtsp://172.32.0.93:8554/live/0` 可见实时画面
- [x] 推流帧率 ~30fps（日志 `fps=30.00`）
- [x] RTSP 管道零失败（`push/send_ok/get_ok/tx` 同步增长）
- [x] 左上角 HUD 稳定不闪（`overlay interval frames: 1`）
- [x] 检测框正确（位置/大小合理）
- [x] 检测到目标后，本地生成 `/opt/luckfox-ai-security/logs/events/event_*.jpg`，右上角带时间戳
- [x] GPIO 脉冲异步执行，不阻塞推流
- [x] MQTT 发布成功（JSON payload 完整）
- [x] 服务端 SQLite 入库 + WebSocket 实时推送
- [x] 网页 WebRTC/HLS 视频 + 报警列表
- [x] 长时间运行稳定（>8 小时无中断）
- [x] 信号退出（Ctrl-C）干净（日志含 `camera loop stopped by signal`）

## 验证清单（M10 待验证项 ⏳）

- [x] person/fire/smoke 模型 ONNX → raw-head ONNX → RKNN 转换
- [x] person/fire/smoke 模型使用 70 张校准图重新生成 INT8 RKNN
- [ ] 板端加载 416×416 person/fire/smoke 模型
- [ ] 检测框左上角显示 person/fire/smoke 类别名
- [ ] MQTT payload 中 label 为 person、fire 或 smoke
- [ ] 告警图片含 person/fire/smoke 标注

## 常见问题

| 问题 | 原因 | 解决 |
| --- | --- | --- |
| `RK_MPI_VI_EnableChn failed: 0xa0088017` | VI 未初始化 dev/pipe | 检查 VI dev init 顺序，确认没有其他进程占用 VI |
| `can't load library 'librkaiq.so'` | LD_LIBRARY_PATH 缺 `/oem/usr/lib` | `export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib` |
| 画面偏绿 | rkaiq 未启动或 iq_dir 为空 | 确认日志含 `rk_aiq_uapi_sysctl_start success` |
| VLC 卡在第一帧 | IDR 帧缺失 | 确认 VENC 配置 gop=1 all-intra |
| 推流只有约 25fps | `NV12→RGB` 在主循环同步执行 | 确认当前版本后台异步执行 `NV12→RGB → RKNN` |
| HUD/检测框闪烁 | `overlay_interval_frames` 大于 1 | 设置 `overlay_interval_frames = 1` |
| 未保存检测图片 | `enable_save_image` 关闭或目录不可写 | 确认 `enable_save_image = true`，检查 `save_dir` 权限 |
| 没有 person/fire/smoke 检测 | 模型或标签文件未同步 | 检查 RKNN、`security_labels.txt` 和 `input_width/input_height` |
| GPIO 请求失败 Invalid argument | chip/line 配置错误 | RV1106 GPIO32 = chip1 line 0 |
| GPIO 导致降帧 | 同步 usleep 阻塞 | 已修复为异步线程，不阻塞主循环 |
| RKSockServer bind failed | rkipc 已在运行 | `killall -9 rkipc` |
| `/dev/video11` 设备忙 | 上一个进程未释放 | `fuser /dev/video11` 找到 PID 并 kill |

## 测试图片目录

- `test_images/raw/`：临时原始测试图片。
- `test_images/calibration/person_fire_smoke_all3/`：person/fire/smoke RKNN INT8 校准图片和列表。
- `test_images/expected/`：期望结果说明或标注。
- `test_images/results/`：程序实际输出结果。
