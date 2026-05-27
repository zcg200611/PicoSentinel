# 开发环境说明

本目录记录 PC 端和板端开发环境。

## PC 端环境

建议使用 Linux 主机或 WSL2 进行交叉编译和模型转换。

需要记录：

- 操作系统版本
- Luckfox SDK 路径
- 交叉编译工具链路径
- RKNN Toolkit / RKNN Toolkit Lite 版本
- OpenCV 版本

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

需要记录：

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
