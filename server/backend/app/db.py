"""
Luckfox AI Security — SQLite 数据库操作

职责：
  - 初始化报警事件表 alarm_events
  - 写入新的报警事件
  - 查询报警事件列表（按时间倒序）
  - 规范化 bbox 字段（兼容 {w, h} 和 {width, height} 两种格式）
"""

import json
import sqlite3
from pathlib import Path
from typing import Any


# ============================================================
# 数据库路径：server/data/security.db
# ============================================================
DATA_DIR = Path(__file__).resolve().parents[2] / "data"
DB_PATH = DATA_DIR / "security.db"


def get_connection() -> sqlite3.Connection:
    """
    获取 SQLite 数据库连接。
    check_same_thread=False 允许 FastAPI 在不同线程中访问同一个连接。
    row_factory=sqlite3.Row 使查询结果可通过字段名访问。
    """
    DATA_DIR.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(DB_PATH, check_same_thread=False)
    conn.row_factory = sqlite3.Row
    return conn


def init_db() -> None:
    """
    初始化数据库：创建 alarm_events 表（如果不存在）。
    表中字段与 MQTT 消息中的字段对应。
    """
    with get_connection() as conn:
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS alarm_events (
                id INTEGER PRIMARY KEY AUTOINCREMENT,   -- 自增主键
                device_id TEXT NOT NULL,                 -- 设备标识（如 luckfox-001）
                event_time TEXT NOT NULL,                -- 事件时间（ISO8601）
                label TEXT NOT NULL,                     -- 检测类别（person/fire）
                score REAL NOT NULL,                     -- 置信度（0~1）
                bbox_json TEXT NOT NULL,                 -- 检测框坐标（JSON 字符串）
                frame_index INTEGER,                     -- 板端帧序号
                sequence INTEGER,                        -- 板端推流序列号
                image_path TEXT,                         -- 告警截图路径
                serial_status TEXT,                      -- 板端串口状态
                raw_json TEXT NOT NULL,                  -- MQTT 原始消息（调试用）
                created_at TEXT DEFAULT CURRENT_TIMESTAMP  -- 入库时间
            )
            """
        )
        # 按事件时间建立索引，加速按时间倒序查询
        conn.execute(
            """
            CREATE INDEX IF NOT EXISTS idx_alarm_events_time
            ON alarm_events(event_time)
            """
        )


def normalize_bbox(value: Any) -> dict[str, Any]:
    """
    规范化 bbox 字段。

    板端可能发送 {x, y, w, h}（旧格式）或 {x, y, width, height}（新格式）。
    统一输出 {x, y, width, height}，方便前端渲染。
    """
    if not isinstance(value, dict):
        return {}
    return {
        "x": value.get("x"),
        "y": value.get("y"),
        "width": value.get("width", value.get("w")),
        "height": value.get("height", value.get("h")),
    }


def insert_alarm_event(payload: dict[str, Any]) -> dict[str, Any]:
    """
    将一条报警事件写入数据库。

    参数：
      payload : MQTT 消息解析后的 JSON 字典

    返回：
      包含自增 id 的完整记录字典
    """
    bbox = normalize_bbox(payload.get("bbox"))
    record = {
        "device_id": str(payload.get("device_id") or "luckfox-001"),
        "event_time": str(payload.get("event_time") or ""),
        "label": str(payload.get("label") or ""),
        "score": float(payload.get("score") or 0.0),
        "bbox": bbox,
        "frame_index": payload.get("frame_index"),
        "sequence": payload.get("sequence"),
        "image_path": payload.get("image_path"),
        "serial_status": payload.get("serial_status"),
    }

    with get_connection() as conn:
        cursor = conn.execute(
            """
            INSERT INTO alarm_events (
                device_id, event_time, label, score, bbox_json,
                frame_index, sequence, image_path, serial_status, raw_json
            )
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            """,
            (
                record["device_id"],
                record["event_time"],
                record["label"],
                record["score"],
                json.dumps(record["bbox"], ensure_ascii=False),
                record["frame_index"],
                record["sequence"],
                record["image_path"],
                record["serial_status"],
                json.dumps(payload, ensure_ascii=False),
            ),
        )
        record["id"] = cursor.lastrowid
    return record


def list_alarm_events(limit: int = 100) -> list[dict[str, Any]]:
    """
    查询最近的事件列表（按 id 倒序）。

    参数：
      limit : 最大返回条数（1~500）

    返回：
      事件字典列表，bbox_json 字段已反序列化为 dict
    """
    limit = max(1, min(limit, 500))
    with get_connection() as conn:
        rows = conn.execute(
            """
            SELECT id, device_id, event_time, label, score, bbox_json,
                   frame_index, sequence, image_path, serial_status, created_at
            FROM alarm_events
            ORDER BY id DESC
            LIMIT ?
            """,
            (limit,),
        ).fetchall()

    events: list[dict[str, Any]] = []
    for row in rows:
        item = dict(row)
        item["bbox"] = json.loads(item.pop("bbox_json") or "{}")
        events.append(item)
    return events
