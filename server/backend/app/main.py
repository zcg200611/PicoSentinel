"""
Luckfox AI Security — FastAPI 服务端主入口

职责：
  - 提供 HTTP API：报警事件查询、视频流配置
  - 提供 WebSocket：实时推送报警事件到浏览器
  - 启动 MQTT 工作线程：订阅板端的报警消息

数据流：
  板端 MQTT publish → mosquitto broker → MQTT worker 线程
    → run_async_callback 跨线程投递 → handle_alarm_payload
    → SQLite 入库 → WebSocket 广播 → 网页渲染
"""

import asyncio
import os
from pathlib import Path
from typing import Any

from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles

from .db import init_db, insert_alarm_event, list_alarm_events
from .mqtt_worker import MqttAlarmWorker, run_async_callback


# ============================================================
# 路径与配置
#   STATIC_DIR    : 网页静态文件目录（index.html）
#   STREAM_PATH   : MediaMTX 的 stream path，默认 luckfox0
#   WEBRTC_BASE_URL : WebRTC 播放地址，由环境变量注入
# ============================================================
APP_DIR = Path(__file__).resolve().parent
STATIC_DIR = APP_DIR / "static"
STREAM_PATH = os.getenv("LUCKFOX_STREAM_PATH", "luckfox0")
WEBRTC_BASE_URL = os.getenv("LUCKFOX_WEBRTC_BASE_URL", "")
HLS_BASE_URL = os.getenv("LUCKFOX_HLS_BASE_URL", "")

# FastAPI 应用实例，挂载静态文件目录
app = FastAPI(title="Luckfox AI Security Server")
app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")

# 全局状态
active_websockets: set[WebSocket] = set()   # 当前已连接的 WebSocket 客户端集合
mqtt_worker: MqttAlarmWorker | None = None  # MQTT 工作线程


@app.on_event("startup")
async def startup() -> None:
    """
    应用启动时的初始化：
      1. 初始化 SQLite 数据库（建表）
      2. 创建 MQTT 工作线程并启动
    """
    init_db()
    loop = asyncio.get_running_loop()

    # on_mqtt_event 会在 MQTT 工作线程中被调用
    # 因此需要通过 run_async_callback 将回调投递到 asyncio 事件循环中执行
    def on_mqtt_event(payload: dict[str, Any]) -> None:
        run_async_callback(loop, handle_alarm_payload, payload)

    global mqtt_worker
    mqtt_worker = MqttAlarmWorker(on_mqtt_event)
    mqtt_worker.start()


@app.on_event("shutdown")
async def shutdown() -> None:
    """应用关闭时停止 MQTT 工作线程"""
    if mqtt_worker is not None:
        mqtt_worker.stop()


# ============================================================
# HTTP 路由
# ============================================================

@app.get("/")
async def index() -> FileResponse:
    """返回报警管理页面 (index.html)"""
    return FileResponse(STATIC_DIR / "index.html")


@app.get("/health")
async def health() -> dict[str, str]:
    """健康检查接口"""
    return {"status": "ok"}


@app.get("/api/config")
async def api_config() -> dict[str, str]:
    """
    返回视频播放配置给前端。
    前端根据此配置构造 WebRTC/HLS 播放 URL。
    """
    return {
        "stream_path": STREAM_PATH,
        "webrtc_base_url": WEBRTC_BASE_URL,
        "hls_base_url": HLS_BASE_URL,
    }


@app.get("/api/events")
async def api_events(limit: int = 100) -> list[dict[str, Any]]:
    """
    查询报警事件列表（按时间倒序，默认最近 100 条）。
    前端页面加载时调用此接口获取初始数据（snapshot）。
    """
    return list_alarm_events(limit)


@app.post("/api/events")
async def api_create_event(payload: dict[str, Any]) -> dict[str, Any]:
    """
    HTTP POST 创建报警事件（备用接口）。
    正常流程走 MQTT，此接口用于测试或手动录入。
    """
    event = await handle_alarm_payload(payload)
    return event


# ============================================================
# WebSocket：实时报警推送
# ============================================================

@app.websocket("/ws/events")
async def ws_events(websocket: WebSocket) -> None:
    """
    WebSocket 长连接。
      1. 客户端连接后立即推送 snapshot（最近 50 条事件）
      2. 后续有新的 alarm 事件时通过 broadcast_event 推送
      3. 客户端断开时自动从集合中移除
    """
    await websocket.accept()
    active_websockets.add(websocket)
    try:
        # 连接时发送当前已有的事件列表
        await websocket.send_json({"type": "snapshot", "events": list_alarm_events(50)})
        while True:
            # 保持连接，接收客户端的 ping（空消息）
            await websocket.receive_text()
    except WebSocketDisconnect:
        active_websockets.discard(websocket)


# ============================================================
# 报警事件处理核心逻辑
# ============================================================

async def handle_alarm_payload(payload: dict[str, Any]) -> dict[str, Any]:
    """
    处理一条报警消息：
      1. 写入 SQLite 数据库
      2. 通过 WebSocket 广播给所有连接的浏览器
    此函数可能在 MQTT 工作线程中被调用（通过 run_async_callback 投递）。
    """
    event = insert_alarm_event(payload)
    await broadcast_event(event)
    return event


async def broadcast_event(event: dict[str, Any]) -> None:
    """
    向所有已连接的 WebSocket 客户端广播一条报警事件。
    如果某个客户端已断开（send 抛 RuntimeError），将其从集合中移除。
    """
    closed: list[WebSocket] = []
    for websocket in active_websockets:
        try:
            await websocket.send_json({"type": "alarm", "event": event})
        except RuntimeError:
            # 客户端已断开连接，标记待移除
            closed.append(websocket)
    for websocket in closed:
        active_websockets.discard(websocket)
