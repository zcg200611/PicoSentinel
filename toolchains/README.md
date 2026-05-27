# Toolchains

这里放 CMake 交叉编译工具链文件。

当前提供 `rv1106.cmake.example` 作为模板。使用时建议复制一份本地文件：

```sh
cp toolchains/rv1106.cmake.example toolchains/rv1106.cmake
```

然后按你的 Luckfox SDK 实际路径修改 `RV1106_TOOLCHAIN_ROOT` 或通过环境变量传入。

`toolchains/rv1106.cmake` 可以提交，也可以作为本机配置保留；如果路径带有个人机器信息，建议不要提交。
