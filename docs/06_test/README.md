# 测试说明

本目录记录测试图片、测试命令和预期输出。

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
RKMPI/VI frame: 576x324 stride=576 ...
RKMPI/VENC H.264: chn=7 576x324 ... color_gamut=BT601 ...
RTSP: direct VI frame path enabled ...

# 推流状态（每个帧打印 1 次或每 150 帧打印）
RTSP frame: encoded=150 seq=359 nalu=I len=7144 ...
RTSP stats: push=150 send_ok=150 get_ok=150 tx=150 ...

# 检测结果
frame 100: detections=2 seq=337
  person score=0.78 box=(76,0 498x323)
```

## 验证清单

- [ ] rkaiq 启动成功（日志含 `rk_aiq_uapi_sysctl_start success`）
- [ ] 相机画面色彩正常（无偏绿/偏紫）
- [ ] VLC 打开 `rtsp://172.32.0.93:8554/live/0` 可见实时画面
- [ ] 检测框正确（位置/大小合理）
- [ ] 推流稳定无中断
- [ ] 信号退出（Ctrl-C）干净（日志含 `camera loop stopped by signal`）

## 常见问题

| 问题 | 原因 | 解决 |
| --- | --- | --- |
| `RK_MPI_VI_EnableChn failed: 0xa0088017` | VI 未初始化 dev/pipe | 检查 VI dev init 顺序，确认没有其他进程占用 VI |
| `can't load library 'librkaiq.so'` | LD_LIBRARY_PATH 缺 `/oem/usr/lib` | `export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib` |
| 画面偏绿 | rkaiq 未启动或 iq_dir 为空 | 确认日志含 `rk_aiq_uapi_sysctl_start success` |
| VLC 卡在第一帧 | IDR 帧缺失 | 确认 VENC 配置 gop=1 all-intra |
| RKSockServer bind failed | rkipc 已在运行 | `killall -9 rkipc` |
| `/dev/video11` 设备忙 | 上一个进程未释放 | `fuser /dev/video11` 找到 PID 并 kill |

## 测试图片目录

- `test_images/raw/`：原始测试图片。
- `test_images/expected/`：期望结果说明或标注。
- `test_images/results/`：程序实际输出结果。
