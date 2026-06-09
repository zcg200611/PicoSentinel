# 开发环境说明

本目录记录 PC 端和板端开发环境。

## PC 端环境

当前构建环境已稳定，建议后续记录 SDK 更新后的版本变化。

## PC 端环境（当前已验证）

- **操作系统**: Linux 6.8.0-x 虚拟机
- **Luckfox SDK 路径**: `/home/e1525/luckfox-pico/`
- **交叉编译工具链**: `/home/e1525/luckfox-pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf`
- **工具链前缀**: `arm-rockchip830-linux-uclibcgnueabihf-`
- **CMake 工具链文件**: `toolchains/rv1106.cmake`（设置 `RV1106_TOOLCHAIN_ROOT`）
- **RKNN SDK**: 1.6.0（`librknnmrt.so`，RV1106 专用运行时）
- **Rockit SDK**: git-4720dc10a (2024-04-30)
- **rkaiq 版本**: AIQ v5.0x5.0 (2024-2-18)
- **ISP 驱动**: rkisp-vir0
- **板端内核**: Linux 5.10.160

## 关键第三方库位置

| 库 | 板端路径 | 说明 |
| --- | --- | --- |
| `librknnmrt.so` | `/oem/usr/lib/` | RV1106 NPU 运行时 |
| `librkaiq.so` | `/oem/usr/lib/` | ISP 3A 算法库 |
| `librockit.so` | `/oem/usr/lib/` | Rockchip MPI 框架 |
| `librtsp.a` | `third_party/rtsp/lib/` | RTSP 服务器静态库 |
| IQ 校准文件 | `/etc/iqfiles/sc3336_*.json` | SC3336 传感器校准 |

## Luckfox SDK 是什么

普通 Linux 镜像负责让板子启动和运行；SDK 负责让开发者能“为这块板子编译程序、定制系统、调用硬件能力”。

对本项目来说，SDK 后续主要用于：

- 编译 C/C++ 板端 APP。
- 找到 RV1106 对应的交叉编译器。
- 使用 RKNN Runtime 调用 NPU。
- 参考摄像头、GPIO、音频等示例。
- 必要时定制 rootfs 或自启动服务。

初学阶段可以先把 SDK 理解为“官方给你的开发工具箱”，不用一开始就理解所有构建细节。

## 建议环境变量

后续在 Linux 虚拟机中可以按实际 SDK 路径设置：

```sh
export LUCKFOX_SDK_ROOT=/path/to/luckfox-pico
export RV1106_TOOLCHAIN_ROOT=/path/to/toolchain
export RV1106_TOOLCHAIN_PREFIX=arm-rockchip830-linux-uclibcgnueabihf
```

具体 toolchain 路径需要以你的 SDK 实际目录为准。可以先在 SDK 目录中搜索：

```sh
find "$LUCKFOX_SDK_ROOT" -name '*g++' | grep -E 'rv1106|rockchip|uclibc|gnueabi'
```

找到后再复制并修改 `toolchains/rv1106.cmake.example`。

## 板端环境

当前板端运行链路已验证：

- 输入：RKMPI/VI，`576x324@30fps`，NV12。
- ISP：rkaiq 加载 `/etc/iqfiles` 中的 SC3336 IQ 文件。
- 推流：RKMPI/VENC H.264 + Rockchip librtsp，VLC 地址 `rtsp://172.32.0.93:8554/live/0`。
- 推理：RKNN Runtime 1.6.0，后台异步执行 `NV12→RGB → RKNN`。
- 叠加：每帧绘制 `FPS/DET/ALM` HUD 和检测框。
- 当前检测目标：`fire`、`smoke`、`person`，模型输入尺寸 `320x320`。

后续继续记录：

- 固件版本
- 内核版本
- 可用内存
- 摄像头是否可用
- NPU/RKNN runtime 是否可用

## 常用检查命令

```sh
uname -a
free -h
df -h
ip addr
ls /dev/video*
```
