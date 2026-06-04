"""
Luckfox AI Security — MQTT 报警订阅工作线程

职责：
  - 在独立线程中运行 paho-mqtt 客户端
  - 订阅板端报警 topic（luckfox/security/events）
  - 收到 JSON 消息后通过回调投递给 asyncio 事件循环
  - broker 不可用时指数退避重连（5s → 10s → 20s → 40s → 60s 封顶）

线程模型：
  MQTT 工作线程（独立线程）
    → on_message 收到消息
    → on_event 回调（同步）
    → run_async_callback（跨线程投递到 asyncio 事件循环）
    → handle_alarm_payload（异步执行）
"""

import asyncio
import json
import os
import sys
import threading
from concurrent.futures import Future
from collections.abc import Callable
from typing import Any

import paho.mqtt.client as mqtt


# ============================================================
# 配置：从环境变量读取，提供合理的默认值
#   LUCKFOX_MQTT_HOST : MQTT broker 地址（默认 127.0.0.1）
#   LUCKFOX_MQTT_PORT : MQTT broker 端口（默认 1883）
#   LUCKFOX_MQTT_TOPIC: 订阅的 topic（默认 luckfox/security/events）
# ============================================================
MQTT_HOST = os.getenv("LUCKFOX_MQTT_HOST", "127.0.0.1")
MQTT_PORT = int(os.getenv("LUCKFOX_MQTT_PORT", "1883"))
MQTT_TOPIC = os.getenv("LUCKFOX_MQTT_TOPIC", "luckfox/security/events")
MQTT_RETRY_DELAYS = (5.0, 10.0, 20.0, 40.0, 60.0)


def is_success_reason(reason_code: object) -> bool:
    """
    检查 MQTT 连接是否成功。
    兼容 paho-mqtt 2.x 的 ReasonCode 对象和旧版的 int。
    """
    return reason_code == 0 or str(reason_code) == "Success"


class MqttAlarmWorker:
    """
    MQTT 报警订阅工作线程。

    在独立后台线程中运行 paho-mqtt 客户端，
    收到板端的报警 JSON 消息后通过回调函数投递给 FastAPI 主循环。
    """

    def __init__(self, on_event: Callable[[dict[str, Any]], None]) -> None:
        """
        初始化 MQTT 工作器。

        on_event: 收到报警事件时的回调函数（在 MQTT 线程中同步调用）
        """
        self._on_event = on_event
        self._client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="luckfox-server")
        self._thread: threading.Thread | None = None
        self._stop_event = threading.Event()

    def start(self) -> None:
        """启动 MQTT 工作线程（如果尚未启动）"""
        if self._thread and self._thread.is_alive():
            return

        self._client.on_connect = self._on_connect
        self._client.on_message = self._on_message
        self._stop_event.clear()
        self._thread = threading.Thread(target=self._run, name="mqtt-alarm-worker", daemon=True)
        self._thread.start()

    def stop(self) -> None:
        """停止 MQTT 工作线程"""
        self._stop_event.set()
        self._client.disconnect()

    def _run(self) -> None:
        """
        MQTT 工作线程主循环。

        连接 broker → 订阅 topic → 持续接收消息。
        如果 broker 不可用或连接中断，按指数退避策略自动重连。
        """
        retry_index = 0
        while not self._stop_event.is_set():
            try:
                self._client.connect(MQTT_HOST, MQTT_PORT, keepalive=30)
                retry_index = 0
                print(
                    f"MQTT worker connected: host={MQTT_HOST} port={MQTT_PORT} topic={MQTT_TOPIC}",
                    file=sys.stderr,
                )
                # 进入 paho 的主循环，阻塞运行直到断开
                self._client.loop_forever(retry_first_connection=True)
            except OSError as exc:
                # broker 连接失败（如 Connection refused），按退避策略等待重试
                delay = MQTT_RETRY_DELAYS[min(retry_index, len(MQTT_RETRY_DELAYS) - 1)]
                print(
                    f"MQTT worker warning: broker unavailable at {MQTT_HOST}:{MQTT_PORT}: {exc}; retry in {delay:.0f}s",
                    file=sys.stderr,
                )
                retry_index += 1
                self._stop_event.wait(delay)
            except Exception as exc:
                # 其他异常同样退避重试
                delay = MQTT_RETRY_DELAYS[min(retry_index, len(MQTT_RETRY_DELAYS) - 1)]
                print(f"MQTT worker warning: {exc}; retry in {delay:.0f}s", file=sys.stderr)
                retry_index += 1
                self._stop_event.wait(delay)
            finally:
                try:
                    self._client.disconnect()
                except Exception:
                    pass

    def _on_connect(self, client: mqtt.Client, userdata: object, flags: object,
                    reason_code: mqtt.ReasonCode, properties: object) -> None:
        """
        MQTT 连接成功后的回调。
        连接成功时订阅配置的报警 topic。qos=1 确保消息至少送达一次。
        """
        if is_success_reason(reason_code):
            client.subscribe(MQTT_TOPIC, qos=1)
            print(f"MQTT worker subscribed: {MQTT_TOPIC}", file=sys.stderr)
        else:
            print(f"MQTT worker warning: connect reason={reason_code}", file=sys.stderr)

    def _on_message(self, client: mqtt.Client, userdata: object, msg: mqtt.MQTTMessage) -> None:
        """
        收到 MQTT 消息时的回调。
        解析 JSON payload 后调用 on_event 回调。
        """
        try:
            payload = json.loads(msg.payload.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            return
        if isinstance(payload, dict):
            self._on_event(payload)


def run_async_callback(loop: asyncio.AbstractEventLoop,
                       callback: Callable[[dict[str, Any]], Any],
                       payload: dict[str, Any]) -> None:
    """
    跨线程投递异步回调。

    在 MQTT 工作线程中无法直接 await 异步函数。
    通过 asyncio.run_coroutine_threadsafe 将回调投递到主事件循环中执行。

    参数：
      loop     : asyncio 事件循环（主线程的）
      callback : 异步回调函数（如 handle_alarm_payload）
      payload  : 传递给回调函数的参数
    """
    future = asyncio.run_coroutine_threadsafe(callback(payload), loop)

    def log_result(done: Future[Any]) -> None:
        """异步任务完成后的回调，记录可能的异常"""
        try:
            done.result()
        except Exception as exc:
            print(f"MQTT worker warning: event handler failed: {exc}", file=sys.stderr)

    future.add_done_callback(log_result)
