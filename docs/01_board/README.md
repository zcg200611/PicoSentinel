# 板卡说明

本目录记录 Luckfox Pico Ultra W / RV1106 的硬件信息。

建议后续补充：

- 串口连接方式
- 默认登录账号和密码
- Wi-Fi 配置方式
- 摄像头型号和接口
- eMMC 分区信息
- GPIO 引脚用途
- 供电方式

## 当前已知信息

| 项目 | 内容 |
| --- | --- |
| 开发板 | Luckfox Pico Ultra W |
| SoC | RV1106 |
| RAM | 256 MB |
| 存储 | 8 GB eMMC |
| 网络 | Wi-Fi |
| 静态 IP | `172.32.0.93` |
| 登录用户 | `root`，当前未配置免密 |
| 自启动系统 | `init.d` |
| SDK 路径 | `~/luckfox-pico` |
| SDK media 路径 | `~/luckfox-pico/media` |
| 摄像头 | SC3336 3MP |

## 摄像头节点

板端当前可见节点（通过 media-ctl -d /dev/media1 -p 查看完整拓扑）：

| 节点 | 用途 |
| --- | --- |
| `/dev/video11` | rkisp_mainpath — ISP 主路径输出 NV12（V4L2 fallback 可用） |
| `/dev/video14` | rkisp_mainpath_4x4sampling — 降采样路径 |
| `/dev/v4l-subdev2` | SC3336 传感器控制（exposure/gain） |
| `/dev/v4l-subdev3` | rkisp-isp-subdev — ISP 子设备 |
| `/dev/video19` | rkisp-statistics — ISP 3A 统计数据 |
| `/dev/video20` | rkisp-input-params — ISP 3A 参数输入 |
| `/dev/video0` | rkcif-mipi-lvds — Bayer RAW 直出 |

当前程序使用 **RKMPI/VI 后端**（`camera_device = rkmpi`），通过 VI 获取 DMABUF 原生帧，不直接从 V4L2 节点取流。V4L2 路径保留为 fallback。

## ISP 管线拓扑

```text
SC3336 sensor (SBGGR10_1X10/2304x1296)
  → rkcif-mipi-lvds → rkisp-isp-subdev
      → rkisp_mainpath (/dev/video11, NV12)
      → rkisp_mainpath_4x4sampling (/dev/video14)
      → rkisp-statistics (/dev/video19, 给 rkaiq 3A)
      → rkisp-input-params (/dev/video20, 从 rkaiq 写入)
```

## rkaiq ISP 3A

程序启动时通过 `rk_aiq_uapi2_sysctl_init/prepare/start` 初始化 ISP 3A：
- AWB 自动白平衡（消除偏色）
- AE 自动曝光（适配环境亮度）
- CCM 色彩校正矩阵（校准传感器色彩）
- IQ 文件：`/etc/iqfiles/sc3336_CMK-OT2119-PC1_30IRC-F16.json`

## 当前视频参数

| 项目 | 当前值 |
| --- | --- |
| 后端 | RKMPI/VI |
| 采集分辨率 | `576x324` |
| 采集帧率 | `30fps` |
| 像素格式 | NV12 (`RK_FMT_YUV420SP`) |
| 推流路径 | VI 原生帧 → Y 平面 HUD/框 → VENC → RTSP |
| RTSP 地址 | `rtsp://172.32.0.93:8554/live/0` |

## GPIO 告警

当前本地告警验证接线：

| 项目 | 当前值 |
| --- | --- |
| 输出设备 | `/dev/gpiochip1` |
| 输出 line offset | `0` |
| 外设 | LED |
| 有效电平 | 低电平点亮，`active_high = false` |
| 程序行为 | 检测到目标后异步输出 200ms 告警脉冲 |

代码使用 Linux GPIO character device ioctl 请求单条 line，不依赖 `libgpiod`。当前板端验证 `GPIO32` 对应 `/dev/gpiochip1` line `0`。GPIO 脉冲在线程中异步执行，避免 200ms 脉冲阻塞 30fps 推流主循环。

## I2C 设备

| 设备 | 总线 | 地址 | 用途 |
| --- | --- | --- | --- |
| SC3336 | i2c-4 | 0x30 | 图像传感器 |
| mis5001 | i2c-4 | 0x31 | 音频/电源管理 |
| gt911 | i2c-3 | 0x14 | 触摸（未使用） |
