# 部署说明

本目录记录如何把程序部署到 Luckfox Pico Ultra W。

## 初期部署方式

推荐先用 `scp` 或 U 盘复制文件到板子上，确认能手动运行后，再做自启动。

示例路径：

```text
/opt/luckfox-ai-security/
├── bin/
├── models/
├── config/
├── test_images/
└── logs/
```

## 推荐部署内容

```text
/opt/luckfox-ai-security/bin/security-terminal
/opt/luckfox-ai-security/config/security-terminal.ini
/opt/luckfox-ai-security/models/security_detect.rknn
/opt/luckfox-ai-security/models/security_labels.txt
/opt/luckfox-ai-security/logs/
```

当前部署脚本会复制 binary、配置、RKNN 模型、标签文件和测试图片：

```sh
sh scripts/deploy/deploy_to_board.sh
```

板子未配置免密时，`ssh/scp` 会提示输入 root 密码。

初期先手动运行：

```sh
LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:$LD_LIBRARY_PATH \
  /opt/luckfox-ai-security/bin/security-terminal \
  /opt/luckfox-ai-security/config/security-terminal.ini
```

如果出现下面错误，先检查标签文件是否真的在板端：

```text
failed to load labels: /opt/luckfox-ai-security/models/security_labels.txt
```

检查命令：

```sh
ls -l /opt/luckfox-ai-security/models/
cat /opt/luckfox-ai-security/models/security_labels.txt
```

确认能手动运行后，再启用自启动服务。

## 自启动方式

当前板端系统是 `init.d`，后续优先补 `/etc/init.d/luckfox-ai-security`。

## 后续可选方式

- 打包进 rootfs overlay
- 集成进 Luckfox SDK 构建流程
