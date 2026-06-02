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

当前已稳定使用的编译方式：

```sh
# 设置工具链路径（按实际 SDK 路径）
export RV1106_TOOLCHAIN_ROOT=/home/e1525/luckfox-pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf

# 配置并编译
cmake -S app -B app/build-rv1106 -DCMAKE_TOOLCHAIN_FILE=toolchains/rv1106.cmake
cmake --build app/build-rv1106
```

一键脚本：

```sh
sh scripts/host/build_rv1106.sh
```

当前验证过的板端运行能力：

- RKMPI/VI 输入：`576x324@30fps`。
- RKMPI/VENC H.264 推流：`fps=30`，`bitrate_kbps=3072`。
- RKNN 推理：后台异步执行，不阻塞推流主循环。
- HUD/检测框：每帧叠加，30fps 下画面不闪。
- 检测类别：当前模型实际使用 COCO `person`；`fire` 需要替换或训练自定义 RKNN 模型。

## CMake 编译说明

当前 CMake 会根据编译器前缀自动判断是否启用 RKNN/RKMPI/rkaiq：
- 交叉编译（arm-rockchip830-linux-* 前缀）→ `USE_RKNN USE_RKMPI` 启用，链接 `librknnmrt.so`、`librkaiq.so`、`librockit.so` 等
- 本机编译（x86_64）→ 仅编译测试骨架，不链接 RKMPI/RKNN 库

## 跨平台依赖

| 依赖 | Host (x86_64) | RV1106 交叉编译 |
| --- | --- | --- |
| RKNN | ❌ 头文件存在，不链接实际库 | ✅ librknnmrt.so |
| RKMPI/Rockit | ❌ | ✅ librockit.so |
| rkaiq | ❌ | ✅ librkaiq.so |
| MPP (VENC) | ❌ | ✅ librockchip_mpp.so |
| RGA | ❌ | ✅ librga.so |
| libjpeg | ✅ 系统库 | ✅ 系统库 |
| librtsp | ❌ | ✅ third_party/rtsp/lib/librtsp.a |
