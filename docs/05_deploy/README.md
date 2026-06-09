# 部署说明

## 当前部署结构

```text
/opt/luckfox-ai-security/
├── security-terminal          # 主程序（当前使用 scp 手动更新）
├── lib/                       # 动态库
│   ├── librknnmrt.so          # NPU 运行时
│   ├── librockit.so           # Rockchip MPI 框架
│   ├── librga.so              # RGA 硬件加速库
│   └── librockchip_mpp.so     # MPP 媒体处理库
├── config/
│   └── security-terminal.ini  # 配置文件
├── models/
│   ├── security_detect.rknn   # RKNN 模型
│   └── security_labels.txt    # 标签文件
├── test_images/               # 测试图片
└── logs/                      # 运行日志
```

注意 `librkaiq.so` 和 `librknnmrt.so` 也位于 `/oem/usr/lib/`（系统自带），运行前需要设置 `LD_LIBRARY_PATH` 包含 `/oem/usr/lib`。

## 手动部署命令

```sh
# 上传新编译的 binary
scp app/build-rv1106/security-terminal root@172.32.0.93:/opt/luckfox-ai-security/

# 上传配置文件
scp config/app/security-terminal.ini root@172.32.0.93:/opt/luckfox-ai-security/config/
```

## 板端运行

```sh
# 先杀掉旧进程
killall -9 security-terminal

# 运行（必须设置 LD_LIBRARY_PATH 包含 /oem/usr/lib，否则找不到 librkaiq.so）
export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib
/opt/luckfox-ai-security/security-terminal /opt/luckfox-ai-security/config/security-terminal.ini
```

## RTSP 推流地址

```
rtsp://172.32.0.93:8554/live/0
```

VLC 打开此地址即可查看实时画面。

当前已验证配置：

- 输入：RKMPI/VI，`576x324@30fps`
- ISP：rkaiq + `/etc/iqfiles`
- 推流：RKMPI/VENC H.264 + librtsp
- 叠加：每帧 HUD/检测框，`overlay_interval_frames = 1`
- 告警图片：检测到目标后保存 JPEG 到 `/opt/luckfox-ai-security/logs/events`，图片右上角带时间戳
- 模型：自训练 person/fire/smoke RKNN，输入 `320x320`

正常运行日志应包含：

```text
camera input: backend=RKMPI/VI ... fps=30 format=NV12
overlay interval frames: 1
RKMPI/VENC H.264: ... fps=30 bitrate=3072kbps ...
RTSP: direct VI frame path enabled ...
RTSP stats: push=300 send_ok=300 get_ok=300 tx=300 ...
saved alarm image: /opt/luckfox-ai-security/logs/events/event_...jpg detections=...
```

## 部署脚本

```sh
sh scripts/deploy/deploy_to_board.sh
```

脚本会复制 binary、配置、模型、标签文件和测试图片。板子使用密码 `luckfox`。

## 自启动

当前未配置开机自启动。后续补 `/etc/init.d/luckfox-ai-security`。
