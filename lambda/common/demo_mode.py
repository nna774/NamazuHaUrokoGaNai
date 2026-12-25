"""展示など、人が揺することを前提に動かすデバイスの「デモ機」属性。

立っている間、そのデバイスのイベントは最初から人工地震として記録し、速報・確定報と
欠測監視の Slack 通知を出さない。受信・検知・波形保存は通常どおり動く。

`watchdog_mute` と違い、バッチを受信しても自動では解除しない。
"""

from __future__ import annotations

import os

import boto3

from batch_uplink import devices

_table_cache = None


def _table():
    global _table_cache
    if _table_cache is None:
        _table_cache = boto3.resource("dynamodb").Table(os.environ["NAMZ_DEVICES_TABLE"])
    return _table_cache


def is_demo(item: dict | None) -> bool:
    """デバイス台帳の項目がデモ機か（副作用なし）。"""
    return bool(item and item.get("demo_mode"))


def is_demo_device(device_id: int) -> bool:
    """台帳を引いてデモ機か判定する。引けなければ本物の地震を黙らせないよう False を返す。"""
    try:
        return is_demo(devices.get_device(device_id))
    except Exception as e:  # noqa: BLE001
        print(f"demo_mode lookup failed: {e!r}")
        return False


def enable(device_id: int) -> None:
    _table().update_item(
        Key={"device_id": device_id},
        UpdateExpression="SET demo_mode = :t",
        ExpressionAttributeValues={":t": True},
    )


def disable(device_id: int) -> None:
    _table().update_item(
        Key={"device_id": device_id},
        UpdateExpression="REMOVE demo_mode",
    )
