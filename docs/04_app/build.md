# 构建说明

当前 APP 使用 CMake 管理 C/C++ 工程。

## PC 本机验证

如果 PC 上安装了 C++ 编译器，可以运行：

```sh
sh scripts/host/build_host.sh
```

Windows 上需要额外安装一种 C++ 编译环境，例如：

- Visual Studio Build Tools
- MinGW-w64
- LLVM/Clang

如果从仓库根目录运行，程序会自动查找 `config/app/security-terminal.ini`：

```sh
./app/build-host/security-terminal
```

也可以显式指定配置文件：

```sh
./app/build-host/security-terminal config/app/security-terminal.ini
```

## 板端交叉编译

真正部署到 Luckfox Pico Ultra W 时，需要使用 Luckfox SDK 提供的 RV1106 交叉编译工具链。

后续拿到 SDK 后，可以补充 toolchain 文件，例如：

```sh
cp toolchains/rv1106.cmake.example toolchains/rv1106.cmake
# 修改 toolchains/rv1106.cmake 或设置 RV1106_TOOLCHAIN_ROOT
sh scripts/host/build_rv1106.sh
```

## 当前状态

当前源码只是最小骨架，RKNN、GPIO、MQTT、音频播放还没有接真实库。

本轮在当前 Windows 共享目录中尝试过 CMake 配置，但系统没有可用的 C++ 编译器，CMake 默认选择 `NMake Makefiles` 后提示找不到 `nmake`。请在已经安装编译器的 Linux 虚拟机或 Luckfox SDK 环境中执行上面的构建命令。
