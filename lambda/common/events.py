"""イベントの DynamoDB 管理。

デバイス速報とクラウド確定報を同一イベントに突合し、さらに**セッション方式**で
連続する揺れを1イベントにマージする。新しい onset が直近イベントの活動から
MERGE_GAP_US 以内なら、新規作成せずそのイベントを延長する（物理的な onset 時刻で
判定するので、後から走る detect も同じセッションに合流する）。
"""

from __future__ import annotations

import os
from decimal import Decimal

import boto3

# 新規セッションの event_id を作る際の時刻粒度[us]（読みやすさのため）。
BUCKET_US = 30_000_000  # 30秒
# 直近イベントの活動終端から onset がこの時間[us]以内なら同一セッションに延長する。
MERGE_GAP_US = 60_000_000  # 60秒
# デバイスごとの最新イベントを指すポインタ項目の event_id 接頭辞。イベント本体と同じテーブルに置く。
LATEST_POINTER_PREFIX = "latest#"

# 事後解析の判定（`tools/detection_events.csv` の verdict 列と同じ語彙を使う。
# 語彙を分けると対応表が要るので揃える）。
#   good     … probable detection 以上（揺れが見えた）
#   warning  … 微妙／要検討・境界線上
#   critical … 完全埋没
VERDICTS = ("good", "warning", "critical")

_table_cache = None


def _table():
    global _table_cache
    if _table_cache is None:
        _table_cache = boto3.resource("dynamodb").Table(os.environ["NAMZ_EVENTS_TABLE"])
    return _table_cache


def event_id(device_id: int, onset_us: int) -> str:
    """新規セッションの event_id（デバイス-30秒バケット）。"""
    return f"{device_id:04d}-{onset_us // BUCKET_US:d}"


def latest_pointer_id(device_id: int) -> str:
    """デバイスごとの最新イベントを指すポインタ項目のキー。"""
    return f"{LATEST_POINTER_PREFIX}{device_id:04d}"


def is_pointer(item: dict) -> bool:
    return str(item.get("event_id", "")).startswith(LATEST_POINTER_PREFIX)


def _last_us(item: dict) -> int:
    return int(item.get("last_us", item.get("onset_us", 0)))


def _latest_event(device_id: int) -> dict | None:
    """このデバイスの最新イベント（last_us が最大のもの）。

    ポインタ項目から GetItem で引く。ポインタが無いか指す先が消えているときだけ全件 scan で探し、ポインタを作り直す。
    """
    ptr = _table().get_item(Key={"event_id": latest_pointer_id(device_id)}).get("Item")
    if ptr:
        target = _table().get_item(Key={"event_id": ptr["latest_event_id"]}).get("Item")
        if target:
            return target
    items = [i for i in _scan_all() if int(i.get("device_id", -1)) == device_id]
    if not items:
        return None
    latest = max(items, key=_last_us)
    _put_pointer(device_id, latest["event_id"])
    return latest


def _put_pointer(device_id: int, eid: str) -> None:
    _table().put_item(Item={"event_id": latest_pointer_id(device_id), "latest_event_id": eid})


def _advance_pointer(device_id: int, item: dict, latest: dict | None) -> None:
    """item が latest 以降まで続いていればポインタを item に向ける。"""
    # WiFi断後のバックフィルで過去の onset が新規セッションになることがあるので、無条件には向けない。
    if latest is None or _last_us(item) >= _last_us(latest):
        _put_pointer(device_id, item["event_id"])


def _assign(device_id: int, onset_us: int) -> tuple[str, dict | None]:
    """onset を合流させるセッションの id（既存か新規）と、判定に使った最新イベントを返す。"""
    latest = _latest_event(device_id)
    if latest:
        o = int(latest.get("onset_us", 0))
        last = int(latest.get("last_us", o))
        if o - MERGE_GAP_US <= onset_us <= last + MERGE_GAP_US:
            return latest["event_id"], latest  # 同一セッションに延長
    return event_id(device_id, onset_us), latest  # 新規セッション


def effective_intensity(item: dict) -> float:
    """表示に使う計測震度。確定済みならFFTの confirmed_intensity、
    未確定なら速報を含む max_intensity。一覧・詳細で同じ値を使うための単一ルール。"""
    if item.get("cloud_confirmed") and item.get("confirmed_intensity") is not None:
        return float(item["confirmed_intensity"])
    return float(item.get("max_intensity", 0))


def _record(device_id, onset_us, intensity, peak_gal,
            device_prompt=False, cloud_confirmed=False, waveform_prefix=None,
            confirmed_intensity=None, artificial=False):
    """イベントを作成/延長（get→merge→put）。(event_id, 直前のitem or None) を返す。

    単一デバイス・低頻度運用では並行更新はまず起きないため、条件付き更新でなく
    素直な read-modify-write にしている。
    """
    eid, latest = _assign(device_id, onset_us)
    tbl = _table()
    prev = tbl.get_item(Key={"event_id": eid}).get("Item")

    item = prev or {
        "event_id": eid,
        "onset_us": Decimal(str(onset_us)),
        "last_us": Decimal(str(onset_us)),
        "device_id": device_id,
        "max_intensity": Decimal("0"),
        "peak_gal": Decimal("0"),
        "device_prompt": False,
        "cloud_confirmed": False,
    }
    item["device_id"] = device_id
    # onset はセッションの最初、last_us は最新の活動時刻
    item["onset_us"] = min(Decimal(str(onset_us)), Decimal(str(item.get("onset_us", onset_us))))
    item["last_us"] = max(Decimal(str(onset_us)), Decimal(str(item.get("last_us", onset_us))))
    item["max_intensity"] = max(Decimal(str(intensity)), Decimal(str(item.get("max_intensity", 0))))
    item["peak_gal"] = max(Decimal(str(peak_gal)), Decimal(str(item.get("peak_gal", 0))))
    if device_prompt:
        item["device_prompt"] = True
    if cloud_confirmed:
        item["cloud_confirmed"] = True
    if waveform_prefix is not None:
        item["waveform_prefix"] = waveform_prefix
    if confirmed_intensity is not None:
        # クラウドFFTの権威値。セッション内の最大を保持。
        item["confirmed_intensity"] = max(
            Decimal(str(confirmed_intensity)),
            Decimal(str(item.get("confirmed_intensity", 0))))
    if artificial:
        item["artificial"] = True

    tbl.put_item(Item=item)
    _advance_pointer(device_id, item, latest)
    return eid, prev


def record_device_prompt(device_id, onset_us, intensity, peak_gal, artificial=False):
    """デバイス速報を記録。(event_id, is_new_session) を返す。"""
    eid, prev = _record(device_id, onset_us, intensity, peak_gal, device_prompt=True,
                        artificial=artificial)
    return eid, prev is None


def record_cloud_detection(device_id, onset_us, intensity, peak_gal, waveform_prefix=None,
                           artificial=False):
    """クラウド確定報を記録。(event_id, newly_confirmed) を返す。intensityはFFTの権威値。"""
    eid, prev = _record(device_id, onset_us, intensity, peak_gal,
                        cloud_confirmed=True, waveform_prefix=waveform_prefix,
                        confirmed_intensity=intensity, artificial=artificial)
    newly_confirmed = not (prev and prev.get("cloud_confirmed"))
    return eid, newly_confirmed


def record_manual_event(device_id, onset_us, intensity, peak_gal,
                         waveform_prefix=None, note=None, verdict=None):
    """手動で raw→events に昇格したイベントを記録する。

    `manual` フラグを立て、評価済み(`checked`)として一覧の既定にも出す（既定フィルタは
    manual を確定と同格に扱う）。自動確定ではないので `cloud_confirmed` は立てない。
    セッションマージはせず onset から決まる固定 id を使う（再実行は同じ id に上書き=冪等）。

    verdict を渡すと事後解析の判定も一緒に記録する（`set_verdict` 参照）。
    """
    eid = event_id(device_id, onset_us)
    tbl = _table()
    prev = tbl.get_item(Key={"event_id": eid}).get("Item")
    item = prev or {
        "event_id": eid,
        "device_id": device_id,
        "device_prompt": False,
        "cloud_confirmed": False,
    }
    item["device_id"] = device_id
    item["onset_us"] = Decimal(str(onset_us))
    item["last_us"] = max(Decimal(str(onset_us)), Decimal(str(item.get("last_us", onset_us))))
    item["max_intensity"] = Decimal(str(intensity))
    item["peak_gal"] = Decimal(str(peak_gal))
    item["manual"] = True
    item["checked"] = True
    if waveform_prefix is not None:
        item["waveform_prefix"] = waveform_prefix
    if note is not None:
        item["note"] = note
    if verdict is not None:
        _validate_verdict(verdict)
        item["verdict"] = verdict
        item["verdict_source"] = "human"
    tbl.put_item(Item=item)
    _advance_pointer(device_id, item, _latest_event(device_id))
    return eid


def set_note(eid: str, note: str | None) -> None:
    """イベントに自由記述メモを付ける/消す（note=None または "" で削除）。どのイベントにも付く。"""
    if note:
        set_field(eid, "note", note)
    else:
        _table().update_item(
            Key={"event_id": eid},
            UpdateExpression="REMOVE #n",
            ExpressionAttributeNames={"#n": "note"},
        )


def get_event(eid: str) -> dict | None:
    return _table().get_item(Key={"event_id": eid}).get("Item")


def set_field(eid: str, name: str, value) -> None:
    """任意フィールドを1つ更新する（通知済みクラスの記録など）。"""
    _table().update_item(
        Key={"event_id": eid},
        UpdateExpression="SET #n = :v",
        ExpressionAttributeNames={"#n": name},
        ExpressionAttributeValues={":v": value},
    )


def set_artificial(eid: str, value: bool = True) -> None:
    """人工地震（テスト等で意図的/事故的に揺らしたもの）フラグを立てる/降ろす。

    立てると一覧の既定では隠れ（全件表示でのみ出る）、詳細で「人工地震(テスト等)」
    と表示される。確定/未確定は変えない（震度などの値はそのまま残す）。
    """
    set_field(eid, "artificial", bool(value))


def _validate_verdict(verdict: str) -> None:
    if verdict not in VERDICTS:
        raise ValueError(f"verdict は {'/'.join(VERDICTS)} のいずれか: {verdict!r}")


def set_verdict(eid: str, verdict: str | None, source: str = "human") -> None:
    """事後解析の判定を記録する（verdict=None で削除）。

    `checked`（detectが評価したか）や `cloud_confirmed`（自動確定したか）とは別物で、
    **人（またはスクリプト）が波形を見て出した結論**を持つ。`docs/post_hoc_detection.md`
    の手順3.5で `tools/detection_events.csv` に書く verdict と同じ値を入れること。

    `source` は "human"（人が判定した）か "auto"（一次判定が自動で付けた）。**一覧の
    既定フィルタはこの値を見ていない**——埋没を隠すかどうかは表示側の判断で、
    機械が陰性を大量に保存し始めた時に初めて必要になる（→ docs/auto_judge.md）。
    """
    if verdict is None:
        _table().update_item(
            Key={"event_id": eid},
            UpdateExpression="REMOVE #v, #s",
            ExpressionAttributeNames={"#v": "verdict", "#s": "verdict_source"},
        )
        return
    _validate_verdict(verdict)
    _table().update_item(
        Key={"event_id": eid},
        UpdateExpression="SET #v = :v, #s = :s",
        ExpressionAttributeNames={"#v": "verdict", "#s": "verdict_source"},
        ExpressionAttributeValues={":v": verdict, ":s": source},
    )


def set_waveform_prefix(eid: str, prefix: str) -> None:
    """波形を events/ へ保存したことを記録（フラグは変えない）。"""
    _table().update_item(
        Key={"event_id": eid},
        UpdateExpression="SET waveform_prefix = :wp",
        ExpressionAttributeValues={":wp": prefix},
    )


def recent_events(limit: int = 50) -> list[dict]:
    """最近のイベントを新しい順で返す（全件 scan）。"""
    items = _scan_all()
    items.sort(key=lambda x: int(x.get("onset_us", 0)), reverse=True)
    return items[:limit]


def _scan_all() -> list[dict]:
    """イベント全件を scan（ページネーション込み。ポインタ項目は除く）。"""
    out: list[dict] = []
    kwargs: dict = {}
    while True:
        resp = _table().scan(**kwargs)
        out.extend(i for i in resp.get("Items", []) if not is_pointer(i))
        lek = resp.get("LastEvaluatedKey")
        if not lek:
            break
        kwargs["ExclusiveStartKey"] = lek
    return out


def list_page(page: int = 0, size: int = 20, show_all: bool = False,
              device_id: int | None = None,
              min_intensity: float | None = None) -> tuple[list[dict], int]:
    """新しい順に並べた page ページ目(0始まり)の size 件と、（フィルタ後の）総件数を返す。

    show_all=False（既定）では「確定済み or 未評価(pending)」だけ出し、detectが評価して
    確定しなかったイベント（速報は来たが地震でなかった = checked かつ未確定）と、
    人工地震（artificial）としてフラグ付けしたものを隠す。

    **`verdict` では絞らない。** 事後解析で「完全埋没」と判定したイベントも既定で出す——
    「調べたが何も見えなかった」は「まだ調べていない」と区別されるべき記録で、隠すと
    その区別が消えるため（→ docs/auto_judge.md、docs/log/2026-09-06-event-verdict.md）。

    device_id を指定すると、そのデバイスのイベントだけに絞る（既定は全デバイス。
    波形と違いイベントは混ぜても壊れないので、絞り込みは任意）。

    min_intensity を指定すると、表示震度(effective_intensity)がそれ以上のものだけに絞る
    （「震度n以上」は階級の下限、例: 震度3以上なら 2.5 を渡す）。

    件数が数千規模までは全件 scan+ソートで十分。それ以上に育ったら
    時刻レンジGSIでの本格ページングに移行する。
    """
    items = _scan_all()
    if device_id is not None:
        items = [it for it in items if int(it.get("device_id", -1)) == device_id]
    if not show_all:
        items = [it for it in items
                 if (it.get("cloud_confirmed") or it.get("manual") or not it.get("checked"))
                 and not it.get("artificial")]
    if min_intensity is not None:
        items = [it for it in items if effective_intensity(it) >= min_intensity]
    items.sort(key=lambda x: int(x.get("onset_us", 0)), reverse=True)
    start = max(0, page) * size
    return items[start:start + size], len(items)
