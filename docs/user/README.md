# Luckfox AI Security — 用户操作手册

## 目录

1. [环境概述](#1-环境概述)
2. [硬件接线](#2-硬件接线)
3. [网络拓扑](#3-网络拓扑)
4. [服务端操作](#4-服务端操作)
5. [板端操作](#5-板端操作)
6. [部署流程](#6-部署流程)
7. [日志查看](#7-日志查看)
8. [常见故障排查](#8-常见故障排查)

---

## 1. 环境概述

### 组件清单

| 组件 | 角色 | 系统 |
|------|------|------|
| Luckfox Pico Ultra W (RV1106) | 板端：摄像头采集 + NPU 检测 + RTSP 推流 | Linux (Buildroot) |
| Linux 虚拟机 (VMware) | 服务端：FastAPI + MediaMTX + SQLite | Ubuntu 22.04 |
| Windows 宿主机 | MQTT broker (mosquitto) 中介 | Windows 10/11 |

### 端口分配

| 端口 | 组件 | 用途 |
|------|------|------|
| 1883 | Mosquitto | MQTT broker（宿主机） |
| 8000 | FastAPI | 报警管理 Web 页面 + API |
| 8554 | MediaMTX | RTSP 接收（拉取板端流） |
| 8888 | MediaMTX | HLS 播放 |
| 8889 | MediaMTX | WebRTC 播放 |
| 1935 | MediaMTX | RTMP 播放 |

---

## 2. 硬件接线

### 摄像头

SC3336 传感器通过 FPC 排线连接至板端 CSI 接口。

### GPIO LED（告警指示灯）

| GPIO | 引脚 | 说明 |
|------|------|------|
| GPIO1_A0 (pin 32) | `/dev/gpiochip1` line 0 | LED 正极（串联 220Ω 电阻） |
| GND | 任意 GND 引脚 | LED 负极 |

配置在 `config/app/security-terminal.ini`：
```ini
[alarm]
enable_gpio = true
gpio_chip = /dev/gpiochip1
gpio_line = 0
active_high = false    ; 低电平点亮
```

检测到目标时 LED 闪烁 200ms（异步线程执行，不阻塞推流）。当前 person 检测已验证；fire/smoke 需要重新训练后继续验证。

---

## 3. 网络拓扑

```
┌──────────────────┐        USB (RNDIS)        ┌──────────────────┐
│  Luckfox 板端     │◄─────────────────────────►│  Windows 宿主机   │
│  172.32.0.93/16   │      172.32.0.100/16      │  10.14.59.134    │
│  WiFi: 10.14.59.x │                           │  Mosquitto :1883 │
└────────┬─────────┘                           └────────┬─────────┘
         │                                               │
         │  RTSP :8554          VMware NAT               │
         └──────────────────┬────────────────────────────┘
                            │
                    ┌───────▼────────┐
                    │  Linux VM      │
                    │  192.168.126.128│
                    │  FastAPI :8000  │
                    │  MediaMTX :8889 │
                    └────────────────┘
```

**数据流**：
1. 板端 RTSP → MediaMTX → WebRTC/HLS → 浏览器
2. 板端 MQTT → 宿主机 Mosquitto → VM FastAPI → SQLite + WebSocket → 浏览器

---

## 4. 服务端操作

所有操作在 Linux 虚拟机上执行。

### 4.1 启动全部服务

```bash
# 1. 确保宿主机 Mosquitto 已运行（Windows 服务或手动启动）

# 2. 启动 MediaMTX
cd ~/luckfox-ai-security/server/mediamtx
./mediamtx_bin mediamtx.yml &>/tmp/mediamtx.log &

# 3. 启动 FastAPI
cd ~/luckfox-ai-security/server/backend
source .venv/bin/activate
export LUCKFOX_WEBRTC_BASE_URL=http://192.168.126.128:8889
export LUCKFOX_MQTT_HOST=172.32.0.100
nohup python3 -m uvicorn app.main:app --host 0.0.0.0 --port 8000 > /tmp/fastapi.log 2>&1 &
```

### 4.2 停止全部服务

```bash
pkill -f mediamtx_bin
pkill -f uvicorn
```

### 4.3 重启服务

```bash
# 重启 FastAPI 仅
pkill -f uvicorn; sleep 1
cd ~/luckfox-ai-security/server/backend
source .venv/bin/activate
export LUCKFOX_WEBRTC_BASE_URL=http://192.168.126.128:8889
export LUCKFOX_MQTT_HOST=172.32.0.100
nohup python3 -m uvicorn app.main:app --host 0.0.0.0 --port 8000 > /tmp/fastapi.log 2>&1 &
```

### 4.4 查看服务端日志

```bash
# FastAPI 日志
tail -f /tmp/fastapi.log

# MediaMTX 日志
tail -f /tmp/mediamtx.log
```

### 4.5 检查 API

```bash
# 健康检查
curl http://localhost:8000/health

# 查看报警事件
curl http://localhost:8000/api/events?limit=5 | python3 -m json.tool

# 查看视频流配置
curl http://localhost:8000/api/config | python3 -m json.tool
```

### 4.6 宿主机 Mosquitto 操作

```powershell
# Windows 管理员 PowerShell
# 启动
Start-Service mosquitto

# 停止
Stop-Service mosquitto

# 测试发布
mosquitto_pub -h 127.0.0.1 -t "luckfox/security/events" -m "{\"test\":1}"

# 测试订阅
mosquitto_sub -h 127.0.0.1 -t "luckfox/security/events"
```

Mosquitto 配置文件（`C:\Program Files\mosquitto\mosquitto.conf`）：
```
listener 1883 0.0.0.0
allow_anonymous true
```

---

## 5. 板端操作

通过 SSH 连接板端（密码：`luckfox`）：

```bash
ssh root@172.32.0.93
```

### 5.1 启动/停止程序

```bash
# 手动启动
cd /opt/luckfox-ai-security
export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib
./security-terminal config/security-terminal.ini

# 后台启动
./security-terminal config/security-terminal.ini >> /tmp/app_startup.log 2>&1 &

# 停止
killall security-terminal
```

### 5.2 查看板端日志

```bash
# 实时日志
tail -f /tmp/app_startup.log

# 只看告警相关
tail -f /tmp/app_startup.log | grep -E "fire|smoke|alarm|GPIO|MQTT|RTSP stats"

# 只看状态统计
tail -f /tmp/app_startup.log | grep "status:"

# 只看推流统计
tail -f /tmp/app_startup.log | grep "RTSP stats"
```

### 5.3 自启动

程序开机自启由 `/etc/init.d/S99_user_startup` 管理：

```bash
# 手动触发启动
/etc/init.d/S99_user_startup start

# 手动触发停止
/etc/init.d/S99_user_startup stop

# 查看自启日志
cat /tmp/user_startup.log
```

自启流程：WiFi 连接 → NTP 时间同步 → 杀死 rkipc → 启动 security-terminal

### 5.4 Wi-Fi 管理

```bash
# 查看 Wi-Fi 状态
ip addr show wlan0

# 手动连接
killall wpa_supplicant 2>/dev/null
wpa_supplicant -B -i wlan0 -c /etc/wpa_supplicant.conf
udhcpc -i wlan0 -q -n -t 8

# 查看 Wi-Fi 配置
cat /etc/wpa_supplicant.conf
```

### 5.5 板端文件系统

| 路径 | 说明 |
|------|------|
| `/opt/luckfox-ai-security/security-terminal` | 可执行文件 |
| `/opt/luckfox-ai-security/config/security-terminal.ini` | 配置文件 |
| `/opt/luckfox-ai-security/lib/` | 运行时动态库 |
| `/opt/luckfox-ai-security/models/` | RKNN 模型 + 标签文件 |
| `/opt/luckfox-ai-security/logs/events/` | 告警图片 |
| `/opt/luckfox-ai-security/logs/samples/` | 摄像头域训练采样图片 |
| `/tmp/app_startup.log` | 运行日志 |
| `/tmp/user_startup.log` | 自启动日志 |
| `/etc/init.d/S99_user_startup` | 自启动脚本 |

---

## 6. 部署流程

### 6.1 交叉编译

在 Linux 虚拟机上执行：

```bash
# 编译 RV1106 板端程序
cd ~/luckfox-ai-security
./scripts/host/build_rv1106.sh

# 产物位置
ls -la app/build-rv1106/security-terminal
```

### 6.2 部署到板端

```bash
# 停止板端程序
ssh root@172.32.0.93 "killall security-terminal"

# 复制二进制
scp app/build-rv1106/security-terminal root@172.32.0.93:/opt/luckfox-ai-security/security-terminal

# 复制配置文件（如有修改）
scp config/app/security-terminal.ini root@172.32.0.93:/opt/luckfox-ai-security/config/security-terminal.ini

# 重启程序
ssh root@172.32.0.93 "cd /opt/luckfox-ai-security && \
  export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib && \
  ./security-terminal config/security-terminal.ini >> /tmp/app_startup.log 2>&1 &"
```

### 6.3 全量部署（含首次安装）

```bash
# 将整个项目推送到板端
ssh root@172.32.0.93 "mkdir -p /opt/luckfox-ai-security/{config,lib,models,logs/events,test_images}"

# 复制文件
scp app/build-rv1106/security-terminal root@172.32.0.93:/opt/luckfox-ai-security/
scp config/app/security-terminal.ini root@172.32.0.93:/opt/luckfox-ai-security/config/
scp models/rknn/security_detect.rknn root@172.32.0.93:/opt/luckfox-ai-security/models/
scp models/labels/security_labels.txt root@172.32.0.93:/opt/luckfox-ai-security/models/
scp -r app/lib/* root@172.32.0.93:/opt/luckfox-ai-security/lib/
scp etc/init.d/S99_user_startup root@172.32.0.93:/etc/init.d/

# 设置权限
ssh root@172.32.0.93 "chmod +x /opt/luckfox-ai-security/security-terminal; \
  chmod +x /etc/init.d/S99_user_startup"
```

### 6.4 配置项速查

关键配置在 `config/app/security-terminal.ini`：

```ini
[model]
score_threshold = 0.51      ; 检测阈值（sigmoid 量化后需 >0.5）

[input]
camera_device = rkmpi       ; 使用 RKMPI/VI 后端（或 v4l2）
camera_width = 576          ; 采集分辨率
camera_height = 324
camera_fps = 30

[alarm]
enable_mqtt = true           ; 启用 MQTT 上报
mqtt_host = 172.32.0.100     ; Mosquitto broker 地址（宿主机 USB IP）
mqtt_topic = luckfox/security/events
enable_gpio = true           ; 启用 GPIO LED 闪烁
gpio_chip = /dev/gpiochip1
gpio_line = 0
cooldown_seconds = 3         ; 告警图片保存冷却
enable_sample_image = false  ; 摄像头域训练采样，默认关闭
sample_dir = /opt/luckfox-ai-security/logs/samples
sample_interval_seconds = 5

[stream]
backend = rtsp               ; 推流后端
bitrate_kbps = 3072          ; H.264 码率
fps = 30                     ; 推流帧率
gop = 1                      ; 全部 I 帧（RV1106 不支持 IDR 请求）

[runtime]
detect_interval_frames = 1   ; 满速提交推理
overlay_interval_frames = 1  ; 每帧叠加 HUD
time_zone = CST-8            ; 时区
```

---

## 7. 日志查看

### 7.1 日志文件汇总

| 日志 | 位置 | 内容 |
|------|------|------|
| 板端运行日志 | 板端 `/tmp/app_startup.log` | 状态、检测、告警、GPIO、MQTT、推流 |
| 板端自启日志 | 板端 `/tmp/user_startup.log` | WiFi 连接、时间同步、程序启动 |
| 服务端日志 | VM `/tmp/fastapi.log` | HTTP 请求、WebSocket、MQTT 连接 |
| MediaMTX 日志 | VM `/tmp/mediamtx.log` | RTSP 拉流、WebRTC 连接 |

### 7.2 日志解读

**板端状态行**（每 10 帧打印一次）：
```
status: frames=5500 detected=530 alarms=60 fps=30.00 detect_fps=2.90 infer_ms=255
  └─────┬──────┘└───┬───┘└──┬──┘└──┬──┘└──────┬──────┘└────┬───┘
     总帧数      已检测帧  告警次数 推流fps  推理频率    单次推理耗时
```

当前日志还会打印 `infer_limit_fps`，计算方式为 `1000 / infer_ms`。它表示单路 RKNN 推理在当前模型和板端上的理论上限。

**检测行**：
```
frame 5550: detections=1 seq=5550 infer_ms=414.20
  person score=0.82 box=(0,2 312x320)
  └──类别──┘└──置信度─┘└───检测框坐标───┘
```

**raw-head 诊断行**：
```text
raw head scale 1 stride=16 neutral_best=... candidates=...
  fire_score_max=... smoke_score_max=... person_score_max=...
```

`*_score_max` 用于判断类别通道是否有响应。当前已确认：训练图直接输入 ONNX 时 fire 有响应；同一张图经板端摄像头管道后再输入 ONNX，fire/smoke 分数接近 0。

**训练采样行**：
```text
saved sample image: /opt/luckfox-ai-security/logs/samples/sample_...jpg size=576x324
```

采样图片不画框、不加水印，用于重新训练。

**GPIO 行**（异步，主线程不阻塞）：
```
GPIO alarm pulse scheduled: /dev/gpiochip1 line=0 active_high=false pulse_ms=200    ← 主线程调度
GPIO alarm pulse: /dev/gpiochip1 line=0 active_high=false pulse_ms=200               ← 后台线程执行
```

**MQTT 行**：
```
MQTT alarm publish: 172.32.0.100:1883 topic luckfox/security/events published=1 detections=1
  └────── broker 地址 ──────┘└────────── topic ─────────────┘└── 成功数 ─┘└── 目标数 ─┘
```

**推流统计行**（每 50 帧打印一次）：
```
RTSP stats: push=10950 send_ok=10950 get_ok=10950 tx=10950 empty=0 get_fail=0 tx_fail=0
  └─── VENC 送入 ─┘└── 发送成功 ─┘└── 取出成功 ─┘└── RTSP 发送 ─┘ 全部为 0 说明无丢失
```

---

## 8. 常见故障排查

### 8.1 板端 SSH 连接不上

```bash
# 检查 USB 网络
ping 172.32.0.93

# 如果不通，检查板子电源灯是否亮
# 重新插拔 USB 线或重新上电
```

### 8.2 视频流打不开

```bash
# 1. 检查板端推流
ssh root@172.32.0.93 "tail -3 /tmp/app_startup.log | grep RTSP"
# 应看到 push=send_ok=get_ok 数值递增

# 2. 检查 MediaMTX 是否在运行
ps aux | grep mediamtx

# 3. 检查 MediaMTX 端口
ss -tlnp | grep -E "8554|8888|8889"
```

### 8.3 MQTT 消息不显示在网页

```bash
# 1. 检查宿主机 Mosquitto 是否运行
# Windows: Get-Service mosquitto

# 2. 检查板端 MQTT 日志
ssh root@172.32.0.93 "tail -5 /tmp/app_startup.log | grep MQTT"
# 正常: MQTT alarm publish: ... published=1
# 异常: MQTT: connect failed ...

# 3. 检查服务端 MQTT Worker
tail -5 /tmp/fastapi.log
# 正常: MQTT worker subscribed: luckfox/security/events
# 异常: MQTT worker warning: broker unavailable

# 4. 测试消息通路（从 VM 手动发布）
mosquitto_pub -h 172.32.0.100 -t "luckfox/security/events" -m '{"test":1}'
curl -s http://localhost:8000/api/events?limit=1 | python3 -m json.tool
```

### 8.4 GPIO LED 不亮

```bash
# 1. 检查日志
ssh root@172.32.0.93 "tail -5 /tmp/app_startup.log | grep GPIO"
# 正常: GPIO alarm pulse: /dev/gpiochip1 line=0 ...
# 异常: GPIO alarm request failed: Invalid argument → 检查芯片和引脚号

# 2. 检查配置
ssh root@172.32.0.93 "grep -A4 enable_gpio /opt/luckfox-ai-security/config/security-terminal.ini"
# 确保 gpio_chip = /dev/gpiochip1, gpio_line = 0, active_high = false
```

### 8.5 板端程序崩溃

```bash
# 查看最后的日志
ssh root@172.32.0.93 "tail -20 /tmp/app_startup.log"

# 重新启动
ssh root@172.32.0.93 "cd /opt/luckfox-ai-security && \
  export LD_LIBRARY_PATH=/opt/luckfox-ai-security/lib:/oem/usr/lib && \
  nohup ./security-terminal config/security-terminal.ini >> /tmp/app_startup.log 2>&1 &"

# 如果是新版代码问题，回退到旧版
# 重新编译部署旧分支
```

### 8.6 推流 FPS 下降（低于 30）

```bash
# 正常应在 29.9~30.0 之间
ssh root@172.32.0.93 "tail -3 /tmp/app_startup.log | grep status"

# 如果 fps=28+ 且 GPIO 启用，检查是否为同步 GPIO 问题
# GPIO 脉冲已在后台线程执行，不应阻塞主循环
# 如有异常，检查是否还有其他同步 I/O 操作
```

### 8.7 NTP 时间同步失败

```bash
# 时间不正确会影响告警图片文件名和 MQTT 时间戳
ssh root@172.32.0.93 "ntpd -n -q -p ntp.aliyun.com && hwclock -w"

# 或在自启脚本中修改 NTP 服务器
vi /etc/init.d/S99_user_startup
```

### 8.8 网页访问白屏 / 不显示内容

```bash
# 1. 检查 FastAPI 是否运行
curl http://localhost:8000/health

# 2. 检查 API 配置返回
curl http://localhost:8000/api/config

# 3. 检查网页控制台（浏览器 F12）是否有报错
# 常见：跨域问题（CORS）、WebRTC 端口不通
```

### 8.9 fire/smoke 检测不到

当前根因已经锁定：训练图分布和板端 SC3336/rkaiq 摄像头输出分布不一致。已完成的对比结论：

```text
原始训练图 → ONNX:
  fire_score_max=0.743

同一张图 → 板端摄像头 ISP → JPEG → ONNX:
  fire_score_max=0.000078
```

这说明问题发生在 RKNN 之前，不是类别顺序、后处理、NMS、NC1HWC2 反量化或阈值问题。恢复该方向时应先采集板端摄像头域样本：

```ini
[alarm]
enable_sample_image = true
sample_dir = /opt/luckfox-ai-security/logs/samples
sample_interval_seconds = 5
```

采集完成后，用板端实拍样本重新训练或微调模型，并把这些样本加入 RKNN INT8 校准集。

---

> 版本：v1.1 | 最后更新：2026-06-09 | 对应 M10 暂停交接状态
