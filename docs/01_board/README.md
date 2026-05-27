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

板端当前可见节点：

```text
/dev/video0
/dev/video1
/dev/video2
/dev/video4
/dev/video5
/dev/video6
/dev/video9
/dev/video10
/dev/video13
/dev/video14
/dev/video15
/dev/video18
/dev/video19
```

`/dev/video0` 当前枚举结果为 `Video Capture Multiplanar`，支持 Bayer RAW / 灰度格式：

```text
RG10 / BA10 / GB10 / BG10 / Y10
64x64 - 2304x1296, step 8/8
```

这说明 M4 摄像头输入不能直接按普通 RGB/YUYV 摄像头读取。需要优先参考 Luckfox SDK media 示例，走 VI/ISP 链路拿到可推理的 RGB/NV12 帧。

优先参考路径：

```text
~/luckfox-pico/media/samples/example/vi/sample_vi.c
~/luckfox-pico/media/samples/example/common/sample_comm_vi.c
~/luckfox-pico/media/samples/example/common/isp3.x/sample_comm_isp.c
~/luckfox-pico/media/isp/release_camera_engine_rkaiq_rv1106_arm-rockchip830-linux-uclibcgnueabihf/rkisp_demo/
```
