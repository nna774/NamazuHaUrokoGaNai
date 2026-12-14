"""metrics.record_heap / latest_heap（CloudWatchを直接叩かずFakeClientで代替する）。"""

from datetime import datetime, timedelta, timezone

import pytest

from common import metrics


class FakeCloudWatchClient:
    """put_metric_data / get_metric_statisticsだけの最小スタブ。"""

    def __init__(self):
        self.calls: list[dict] = []
        # metric_name -> [Datapoint, ...] をテスト側で仕込む
        self.datapoints: dict[str, list[dict]] = {}

    def put_metric_data(self, Namespace, MetricData):  # noqa: N803
        self.calls.append({"Namespace": Namespace, "MetricData": MetricData})

    def get_metric_statistics(self, Namespace, MetricName, Dimensions,  # noqa: N803
                               StartTime, EndTime, Period, Statistics):  # noqa: N803
        self.calls.append({"MetricName": MetricName, "Dimensions": Dimensions})
        return {"Datapoints": self.datapoints.get(MetricName, [])}


@pytest.fixture
def client(monkeypatch):
    c = FakeCloudWatchClient()
    monkeypatch.setattr(metrics, "_client", lambda: c)
    return c


def test_record_heap_sends_both_metrics_with_device_dimension(client):
    metrics.record_heap(2, 123456, 45678)

    assert len(client.calls) == 1
    call = client.calls[0]
    assert call["Namespace"] == metrics.NAMESPACE
    by_name = {m["MetricName"]: m for m in call["MetricData"]}
    # minfree省略時(旧ファーム相当)はHeapMinFreeBytesを送らない。
    assert set(by_name) == {"HeapFreeBytes", "HeapMaxAllocBytes"}
    assert by_name["HeapFreeBytes"]["Value"] == 123456
    assert by_name["HeapMaxAllocBytes"]["Value"] == 45678
    for m in by_name.values():
        assert m["Dimensions"] == [{"Name": "DeviceId", "Value": "2"}]
        assert m["Unit"] == "Bytes"


def test_record_heap_includes_minfree_when_given(client):
    metrics.record_heap(2, 123456, 45678, 98765)

    by_name = {m["MetricName"]: m for m in client.calls[0]["MetricData"]}
    assert set(by_name) == {"HeapFreeBytes", "HeapMaxAllocBytes", "HeapMinFreeBytes"}
    assert by_name["HeapMinFreeBytes"]["Value"] == 98765
    assert by_name["HeapMinFreeBytes"]["Dimensions"] == [{"Name": "DeviceId", "Value": "2"}]
    assert by_name["HeapMinFreeBytes"]["Unit"] == "Bytes"


def test_latest_heap_returns_none_without_data(client):
    assert metrics.latest_heap(1) is None


def test_latest_heap_picks_the_newest_datapoint(client):
    now = datetime.now(timezone.utc)
    client.datapoints["HeapFreeBytes"] = [
        {"Timestamp": now - timedelta(minutes=5), "Average": 200000.0},
        {"Timestamp": now, "Average": 123456.0},  # 一番新しい
    ]
    client.datapoints["HeapMaxAllocBytes"] = [
        {"Timestamp": now, "Average": 45678.0},
    ]

    result = metrics.latest_heap(1)

    assert result["heap_free_bytes"] == 123456
    assert result["heap_maxblock_bytes"] == 45678
    assert result["heap_measured_at_us"] == int(now.timestamp() * 1e6)
    # HeapMinFreeBytesは未設定(旧ファーム相当) -> キー自体が無い。
    assert "heap_minfree_bytes" not in result


def test_latest_heap_includes_minfree_when_data_exists(client):
    now = datetime.now(timezone.utc)
    client.datapoints["HeapFreeBytes"] = [{"Timestamp": now, "Average": 123456.0}]
    client.datapoints["HeapMaxAllocBytes"] = [{"Timestamp": now, "Average": 45678.0}]
    client.datapoints["HeapMinFreeBytes"] = [{"Timestamp": now, "Average": 98765.0}]

    result = metrics.latest_heap(1)

    assert result["heap_minfree_bytes"] == 98765


def test_latest_heap_none_when_only_one_metric_has_data(client):
    client.datapoints["HeapFreeBytes"] = [
        {"Timestamp": datetime.now(timezone.utc), "Average": 100.0},
    ]
    # HeapMaxAllocBytesは未設定(空リスト扱い)

    assert metrics.latest_heap(1) is None


def test_record_backlog_sends_both_metrics_with_device_dimension(client):
    metrics.record_backlog(2, 3, 1)

    assert len(client.calls) == 1
    call = client.calls[0]
    assert call["Namespace"] == metrics.NAMESPACE
    by_name = {m["MetricName"]: m for m in call["MetricData"]}
    assert set(by_name) == {"SpillCount", "RamQueued"}
    assert by_name["SpillCount"]["Value"] == 3
    assert by_name["RamQueued"]["Value"] == 1
    for m in by_name.values():
        assert m["Dimensions"] == [{"Name": "DeviceId", "Value": "2"}]
        assert m["Unit"] == "Count"


def test_latest_backlog_returns_none_without_data(client):
    assert metrics.latest_backlog(1) is None


def test_latest_backlog_picks_the_newest_datapoint(client):
    now = datetime.now(timezone.utc)
    client.datapoints["SpillCount"] = [
        {"Timestamp": now - timedelta(minutes=5), "Average": 10.0},
        {"Timestamp": now, "Average": 3.0},  # 一番新しい
    ]
    client.datapoints["RamQueued"] = [
        {"Timestamp": now, "Average": 1.0},
    ]

    result = metrics.latest_backlog(1)

    assert result["spill_count"] == 3
    assert result["ram_queued"] == 1
    assert result["backlog_measured_at_us"] == int(now.timestamp() * 1e6)


def test_latest_backlog_none_when_only_one_metric_has_data(client):
    client.datapoints["SpillCount"] = [
        {"Timestamp": datetime.now(timezone.utc), "Average": 3.0},
    ]
    # RamQueuedは未設定(空リスト扱い)

    assert metrics.latest_backlog(1) is None


@pytest.mark.parametrize("raw,expected", [
    ("-0.6", -0.6),
    ("3.4", 3.4),
    ("", None),
    ("nan", None),
    ("inf", None),
    ("abc", None),
])
def test_parse_intensity(raw, expected):
    assert metrics.parse_intensity(raw) == expected


def test_record_intensity_sends_metric_with_device_dimension(client):
    metrics.record_intensity(2, -0.6)

    (datum,) = client.calls[0]["MetricData"]
    assert datum["MetricName"] == "DeviceIntensity"
    assert datum["Value"] == -0.6
    assert datum["Dimensions"] == [{"Name": "DeviceId", "Value": "2"}]


def test_latest_intensity_returns_none_without_data(client):
    assert metrics.latest_intensity(1) is None


def test_latest_intensity_picks_the_newest_maximum(client):
    now = datetime.now(timezone.utc)
    client.datapoints["DeviceIntensity"] = [
        {"Timestamp": now - timedelta(minutes=5), "Maximum": 1.2},
        {"Timestamp": now, "Maximum": -0.6},
    ]

    result = metrics.latest_intensity(1)

    assert result == {
        "device_intensity": -0.6,
        "device_intensity_measured_at_us": int(now.timestamp() * 1e6),
    }
