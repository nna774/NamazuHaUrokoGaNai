"""デモ機属性: イベントが人工地震で記録され、速報・確定報・欠測の通知が出ないこと。"""

import json
import os
import types

os.environ.setdefault("NAMZ_BUCKET", "test-bucket")
os.environ.setdefault("NAMZ_DEVICES_TABLE", "test-devices")
os.environ.setdefault("NAMZ_EVENTS_TABLE", "test-events")
os.environ.setdefault("AWS_DEFAULT_REGION", "ap-northeast-1")

import pytest  # noqa: E402

from common import demo_mode, events  # noqa: E402
from detect import handler as detect  # noqa: E402
from ingest import handler as ingest  # noqa: E402
from watchdog import handler as watchdog  # noqa: E402

DEVICE = 4294967294
ONSET_US = 1_798_242_450_000_000


class FakeEventsTable:
    def __init__(self):
        self.items = {}

    def get_item(self, Key):
        item = self.items.get(Key["event_id"])
        return {"Item": dict(item)} if item else {}

    def put_item(self, Item):
        self.items[Item["event_id"]] = dict(Item)

    def scan(self, **_):
        return {"Items": [dict(i) for i in self.items.values()]}

    def update_item(self, Key, UpdateExpression, ExpressionAttributeNames=None,
                    ExpressionAttributeValues=None):
        item = self.items[Key["event_id"]]
        if "waveform_prefix" in UpdateExpression:
            item["waveform_prefix"] = ExpressionAttributeValues[":wp"]
        else:
            item[ExpressionAttributeNames["#n"]] = ExpressionAttributeValues[":v"]

    def only_event(self):
        [item] = [i for i in self.items.values() if not events.is_pointer(i)]
        return item


@pytest.fixture
def table(monkeypatch):
    fake = FakeEventsTable()
    monkeypatch.setattr(events, "_table", lambda: fake)
    return fake


@pytest.fixture
def sent(monkeypatch):
    calls = []
    notifier = types.SimpleNamespace(notify=lambda title, *a, **k: calls.append(title))
    monkeypatch.setattr(ingest.notify, "from_env", lambda: notifier)
    return calls


def _set_demo(monkeypatch, value):
    monkeypatch.setattr(demo_mode.devices, "get_device",
                        lambda did: {"device_id": did, "demo_mode": value})


def _alert():
    body = json.dumps({"device_id": DEVICE, "detected_at_us": ONSET_US,
                       "realtime_intensity": 5.0, "peak_gal": 200.0}).encode()
    return ingest._handle_alert(body, str(DEVICE))


def _confirm(monkeypatch):
    monkeypatch.setattr(detect.event_backfill, "copy_event_waveforms", lambda *a: None)
    monkeypatch.setattr(detect.event_backfill, "put_meta", lambda *a: None)
    monkeypatch.setattr(detect, "_quicklook_url", lambda *a: None)
    detect._confirm(DEVICE, types.SimpleNamespace(
        onset_us=ONSET_US, max_intensity=5.0, peak_gal=200.0, a0=100.0))


def test_is_demo():
    assert demo_mode.is_demo({"demo_mode": True}) is True
    assert demo_mode.is_demo({"device_id": 1}) is False
    assert demo_mode.is_demo(None) is False


def test_lookup_failure_is_treated_as_normal_device(monkeypatch):
    def boom(_):
        raise RuntimeError("dynamodb down")
    monkeypatch.setattr(demo_mode.devices, "get_device", boom)
    assert demo_mode.is_demo_device(1) is False


@pytest.mark.parametrize("demo", [True, False])
def test_alert(monkeypatch, table, sent, demo):
    _set_demo(monkeypatch, demo)
    assert _alert()["statusCode"] == 200
    assert table.only_event().get("artificial", False) is demo
    assert len(sent) == (0 if demo else 1)


@pytest.mark.parametrize("demo", [True, False])
def test_confirm(monkeypatch, table, sent, demo):
    _set_demo(monkeypatch, demo)
    _confirm(monkeypatch)
    item = table.only_event()
    assert item["cloud_confirmed"] is True
    assert item["waveform_prefix"]
    assert item.get("artificial", False) is demo
    assert len(sent) == (0 if demo else 1)


@pytest.mark.parametrize("demo", [True, False])
def test_watchdog_offline(monkeypatch, sent, demo):
    monkeypatch.setattr(watchdog.event_backfill, "backfill_pending_events", lambda *a: None)
    monkeypatch.setattr(watchdog.quake_scan, "get_state", lambda: {})
    monkeypatch.setattr(watchdog.quake_scan, "evaluate_stuck", lambda *a: None)
    monkeypatch.setattr(watchdog.devices, "mark_offline_notified", lambda *a: None)
    monkeypatch.setattr(watchdog.devices, "list_devices", lambda: [
        {"device_id": DEVICE, "last_ingest_at_us": 1, "last_batch_start_us": 1, "demo_mode": demo}])
    watchdog.handler({}, None)
    assert sent == ([] if demo else ["デバイス欠測"])
