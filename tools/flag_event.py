#!/usr/bin/env python3
"""確定済みイベントに人工地震（テスト等）フラグを立てる/降ろす・メモを付ける・
複数デバイスのイベントを同一地震として相互リンクする・速報のみのイベントを
人力で確定扱いに昇格させる、手元用CLI。

ダッシュボードの読み取りAPIは認証なし・参照専用なので、書き込み（フラグ操作）は
手元マシンからAWS認証情報で DynamoDB を直接更新するこのツールで行う。

人工地震フラグを立てたイベントは、イベント一覧の既定では隠れ（「全件」表示にした
ときだけ非該当と同じように薄く出る）、詳細ページで「人工地震（テスト等）」と表示される。
震度などの値や確定/未確定の状態は変えない。

`confirm`は逆に、cloud_confirmedに届かず一覧の既定で隠れている速報のみの
イベントを、事後解析等で人力が「本物の地震」と判断した後に既定表示へ出す
（`manual`フィールドを立てる。`promote_event.py`が新規イベント作成時に
立てるのと同じ値で、既存のイベントを後から昇格させる版）。

使い方（AWS認証情報とリージョンは通常のboto3の解決に従う）:

    export NAMZ_EVENTS_TABLE=namz-events   # or pass --table

    # 単体で立てる / 降ろす
    python flag_event.py mark   0001-59462454
    python flag_event.py unmark 0001-59462454

    # 複数イベントをまとめて立てる / 降ろす（スペース区切りで並べる）
    python flag_event.py mark 0001-59462454 0001-59470001 0002-12345678

    # 指定イベント（含む）より前の同一デバイスのイベントを全部人工地震にする
    #   例: memo「0001-59462454 以前は全部人工地震」
    python flag_event.py mark --before 0001-59462454

    # 確定済みイベントだけを対象にする（未確定は既定フィルタで元々隠れているので
    # わざわざ人工地震にする必要がない、という運用向け）
    python flag_event.py mark --before 0001-59462454 --confirmed-only

    # 現在フラグの立っているイベントを一覧
    python flag_event.py list

    # 同じ地震について複数デバイスのイベントを相互リンクする（3件以上も可、和集合で束ねる）
    python flag_event.py relate 0001-59462454 0002-59462111 0003-59462999

    # リンクを外す（指定した組み合わせだけ解除。他の関連は残る）
    python flag_event.py unrelate 0001-59462454 0002-59462111

    # 事後解析の判定を付ける（detection_events.csv と同じ語彙。消すなら unverdict）
    python flag_event.py verdict critical 0001-59616930 0002-59616930
    python flag_event.py unverdict 0001-59616930

    # 速報のみ(cloud_confirmed=false)で終わったイベントを、人力で「本物の地震」と
    # 判断した後に一覧の既定表示へ昇格させる（`manual`フィールドを立てる。
    # promote_event.pyが新規イベント作成時に立てるのと同じ値で、既存イベントを
    # 後から昇格させる用）
    python flag_event.py confirm 0001-59462454
    python flag_event.py unconfirm 0001-59462454
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from pathlib import Path

import boto3

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "lambda"))  # common
import awsenv  # noqa: E402
from common.events import VERDICTS, is_pointer  # noqa: E402  判定の語彙は events.py を単一の出所にする

# device_id は4桁ゼロ埋めだが、テスト機・展示機は uint32 上限付近(10桁)を使う。
EVENT_ID_RE = re.compile(r"\d{4,10}-\d{1,16}")


def _table(name: str):
    # 手順書は AWS_REGION、boto3 が見るのは AWS_DEFAULT_REGION。ここで吸収する。
    awsenv.ensure_region()
    return boto3.resource("dynamodb").Table(name)


def _device_of(eid: str) -> int:
    return int(eid.split("-", 1)[0])


def _scan_all(table) -> list[dict]:
    out: list[dict] = []
    kwargs: dict = {}
    while True:
        resp = table.scan(**kwargs)
        out.extend(i for i in resp.get("Items", []) if not is_pointer(i))
        lek = resp.get("LastEvaluatedKey")
        if not lek:
            break
        kwargs["ExclusiveStartKey"] = lek
    return out


def _set_field(table, eid: str, field: str, value: bool) -> None:
    table.update_item(
        Key={"event_id": eid},
        UpdateExpression="SET #f = :v",
        ExpressionAttributeNames={"#f": field},
        ExpressionAttributeValues={":v": bool(value)},
    )


def _targets(table, eid: str, before: bool, confirmed_only: bool = False) -> list[str]:
    """操作対象の event_id 一覧を決める。

    before=False なら指定 eid のみ。before=True なら、指定 eid と同一デバイスで
    onset_us が指定イベント以下（=それ以前に始まった）のものを全部返す。

    confirmed_only=True なら、そのうち確定済み（cloud_confirmed）のものだけに絞る。
    未確定（checked かつ未確定）のイベントは一覧の既定フィルタで元々隠れているため、
    人工地震フラグを立てる意味があるのは実質確定済みだけ、という運用のためのオプション。
    """
    if not before:
        if confirmed_only:
            ref = table.get_item(Key={"event_id": eid}).get("Item")
            if ref is not None and not ref.get("cloud_confirmed"):
                return []
        return [eid]
    ref = table.get_item(Key={"event_id": eid}).get("Item")
    if ref is None:
        sys.exit(f"イベントが見つからない: {eid}")
    device = _device_of(eid)
    cutoff = int(ref.get("onset_us", 0))
    ids = [it["event_id"] for it in _scan_all(table)
           if int(it.get("device_id", _device_of(it["event_id"]))) == device
           and int(it.get("onset_us", 0)) <= cutoff
           and (not confirmed_only or it.get("cloud_confirmed"))]
    return sorted(ids)


def _confirm(prompt: str) -> bool:
    try:
        return input(f"{prompt} [y/N] ").strip().lower() in ("y", "yes")
    except EOFError:
        return False


def cmd_mark(args, value: bool):
    table = _table(args.table)
    for eid in args.event_id:
        if not EVENT_ID_RE.fullmatch(eid):
            sys.exit(f"event_id の書式が不正: {eid}")
    # 複数指定・--before の展開・確定済み絞り込みの結果を重複排除して束ねる。
    seen: set[str] = set()
    ids: list[str] = []
    for eid in args.event_id:
        for t in _targets(table, eid, args.before, args.confirmed_only):
            if t not in seen:
                seen.add(t)
                ids.append(t)
    ids.sort()
    if not ids:
        print("対象イベントが無い（確定済みに絞った結果 0 件の可能性）")
        return
    verb = "人工地震フラグを立てる" if value else "人工地震フラグを降ろす"
    # --before は複数件を一気に書き換える破壊的操作なので、対象を見せて確認を取る。
    # 単体でも --yes が無ければ確認する（誤ったidへの操作を防ぐ）。
    if not args.yes:
        print(f"以下の {len(ids)} 件に対して{verb}:")
        for eid in ids:
            print(f"  {eid}")
        if not _confirm("実行するか?"):
            sys.exit("中止した")
    for eid in ids:
        _set_field(table, eid, "artificial", value)
    print(f"{verb}: {len(ids)} 件 完了")


def cmd_confirm(args, value: bool):
    """速報のみ(cloud_confirmed=false)で終わったイベントを、事後解析などで人力で
    「本物の地震」と判断した後に一覧の既定表示へ出す（`manual`フィールドを立てる。
    `events.list_page`は`manual`を`cloud_confirmed`と同格に扱う）。
    """
    table = _table(args.table)
    for eid in args.event_id:
        if not EVENT_ID_RE.fullmatch(eid):
            sys.exit(f"event_id の書式が不正: {eid}")
    verb = "確定扱いにする(manual=true)" if value else "確定扱いを外す(manual=false)"
    for eid in args.event_id:
        _set_field(table, eid, "manual", value)
    print(f"{verb}: {len(args.event_id)} 件 完了")


def cmd_verdict(args, value: str | None):
    """事後解析の判定(good/warning/critical)をイベントに付ける/消す。

    `tools/detection_events.csv` の verdict 列と同じ値を入れること（語彙は共有する）。
    一覧の既定フィルタはこの値を見ない——埋没と判定したイベントも既定で出る。
    """
    table = _table(args.table)
    for eid in args.event_id:
        if not EVENT_ID_RE.fullmatch(eid):
            sys.exit(f"event_id の書式が不正: {eid}")
    for eid in args.event_id:
        if value is None:
            table.update_item(
                Key={"event_id": eid},
                UpdateExpression="REMOVE #v, #s",
                ExpressionAttributeNames={"#v": "verdict", "#s": "verdict_source"},
            )
        else:
            table.update_item(
                Key={"event_id": eid},
                UpdateExpression="SET #v = :v, #s = :s",
                ExpressionAttributeNames={"#v": "verdict", "#s": "verdict_source"},
                ExpressionAttributeValues={":v": value, ":s": args.source},
            )
    verb = f"判定を {value} にする" if value else "判定を削除する"
    print(f"{verb}: {len(args.event_id)} 件 完了")


def cmd_note(args):
    """任意のイベントに自由記述メモを付ける/消す。"""
    table = _table(args.table)
    if not EVENT_ID_RE.fullmatch(args.event_id):
        sys.exit(f"event_id の書式が不正: {args.event_id}")
    if args.clear:
        table.update_item(
            Key={"event_id": args.event_id},
            UpdateExpression="REMOVE #n",
            ExpressionAttributeNames={"#n": "note"},
        )
        print(f"メモを削除: {args.event_id}")
        return
    if not args.text:
        sys.exit("メモ本文が空。テキストを渡すか --clear で削除しろ")
    text = " ".join(args.text)
    table.update_item(
        Key={"event_id": args.event_id},
        UpdateExpression="SET #n = :v",
        ExpressionAttributeNames={"#n": "note"},
        ExpressionAttributeValues={":v": text},
    )
    print(f"メモを設定: {args.event_id}  「{text}」")


def _get_related(table, eid: str) -> list[str]:
    item = table.get_item(Key={"event_id": eid}).get("Item")
    if item is None:
        sys.exit(f"イベントが見つからない: {eid}")
    return list(item.get("related_events", []))


def cmd_relate(args):
    """複数のイベントを「同じ地震」として相互リンクする（対称・和集合）。

    手動でイベント化する運用が主なので、自動で他機の波形を確保する仕組み
    （検討したが保留）の代わりに、まず人力でリンクだけ張れるようにする。
    """
    table = _table(args.table)
    ids = args.event_id
    for eid in ids:
        if not EVENT_ID_RE.fullmatch(eid):
            sys.exit(f"event_id の書式が不正: {eid}")
    if len(ids) < 2:
        sys.exit("2件以上指定しろ")
    for eid in ids:
        others = {i for i in ids if i != eid}
        current = set(_get_related(table, eid))
        merged = sorted(current | others)
        table.update_item(
            Key={"event_id": eid},
            UpdateExpression="SET related_events = :v",
            ExpressionAttributeValues={":v": merged},
        )
    print(f"相互リンク: {len(ids)} 件 完了")


def cmd_unrelate(args):
    """指定した組み合わせだけリンクを解除する（他のイベントとのリンクは残る）。"""
    table = _table(args.table)
    ids = args.event_id
    for eid in ids:
        if not EVENT_ID_RE.fullmatch(eid):
            sys.exit(f"event_id の書式が不正: {eid}")
    if len(ids) < 2:
        sys.exit("2件以上指定しろ")
    idset = set(ids)
    for eid in ids:
        remaining = sorted(i for i in _get_related(table, eid) if i not in idset)
        table.update_item(
            Key={"event_id": eid},
            UpdateExpression="SET related_events = :v",
            ExpressionAttributeValues={":v": remaining},
        )
    print(f"リンク解除: {len(ids)} 件 完了")


def cmd_list(args):
    table = _table(args.table)
    items = [it for it in _scan_all(table) if it.get("artificial")]
    items.sort(key=lambda x: int(x.get("onset_us", 0)), reverse=True)
    if not items:
        print("人工地震フラグの立っているイベントはない")
        return
    print(f"人工地震フラグ: {len(items)} 件")
    for it in items:
        print(f"  {it['event_id']}  onset_us={int(it.get('onset_us', 0))}")


def main(argv=None):
    p = argparse.ArgumentParser(description="人工地震フラグの操作")
    default_table = os.environ.get("NAMZ_EVENTS_TABLE")
    p.add_argument("--table", default=default_table,
                   help="イベントのDynamoDBテーブル名（既定: 環境変数 NAMZ_EVENTS_TABLE）")
    sub = p.add_subparsers(dest="cmd", required=True)

    for name, help_ in (("mark", "人工地震フラグを立てる"), ("unmark", "人工地震フラグを降ろす")):
        s = sub.add_parser(name, help=help_)
        s.add_argument("event_id", nargs="+",
                       help="対象の event_id（スペース区切りで複数指定可）")
        s.add_argument("--before", action="store_true",
                       help="指定イベント（含む）より前の同一デバイスのイベントを全部対象にする"
                            "（複数指定した各イベントそれぞれに適用し、和集合を取る）")
        s.add_argument("--confirmed-only", action="store_true",
                       help="確定済み（cloud_confirmed）イベントだけを対象にする"
                            "（未確定は一覧の既定で元々隠れているため）")
        s.add_argument("--yes", "-y", action="store_true",
                       help="確認プロンプトを省略する")

    sub.add_parser("list", help="人工地震フラグの立っているイベントを一覧")

    sn = sub.add_parser("note", help="イベントに自由記述メモを付ける/消す")
    sn.add_argument("event_id", help="対象の event_id")
    sn.add_argument("text", nargs="*", help="メモ本文（複数語はスペース連結）")
    sn.add_argument("--clear", action="store_true", help="メモを削除する")

    for name, help_ in (("relate", "複数イベントを同じ地震として相互リンクする"),
                        ("unrelate", "指定した組み合わせのリンクを解除する")):
        sr = sub.add_parser(name, help=help_)
        sr.add_argument("event_id", nargs="+",
                        help="対象の event_id を2件以上（スペース区切り）")

    sv = sub.add_parser("verdict", help="事後解析の判定(good/warning/critical)を付ける")
    sv.add_argument("value", choices=VERDICTS, help="判定。detection_events.csv と同じ語彙")
    sv.add_argument("event_id", nargs="+", help="対象の event_id（スペース区切りで複数指定可）")
    sv.add_argument("--source", default="human", choices=("human", "auto"),
                    help="誰が判定したか（既定: human）")

    su = sub.add_parser("unverdict", help="事後解析の判定を削除する")
    su.add_argument("event_id", nargs="+", help="対象の event_id（スペース区切りで複数指定可）")

    for name, help_ in (("confirm", "速報のみのイベントを人力で確定扱いにする(manual=true)"),
                        ("unconfirm", "confirmで立てたmanualフラグを降ろす")):
        sc = sub.add_parser(name, help=help_)
        sc.add_argument("event_id", nargs="+",
                        help="対象の event_id（スペース区切りで複数指定可）")

    args = p.parse_args(argv)
    if not args.table:
        sys.exit("テーブル名が未指定。--table か環境変数 NAMZ_EVENTS_TABLE を設定しろ")

    if args.cmd == "mark":
        cmd_mark(args, True)
    elif args.cmd == "unmark":
        cmd_mark(args, False)
    elif args.cmd == "list":
        cmd_list(args)
    elif args.cmd == "note":
        cmd_note(args)
    elif args.cmd == "relate":
        cmd_relate(args)
    elif args.cmd == "unrelate":
        cmd_unrelate(args)
    elif args.cmd == "verdict":
        cmd_verdict(args, args.value)
    elif args.cmd == "unverdict":
        cmd_verdict(args, None)
    elif args.cmd == "confirm":
        cmd_confirm(args, True)
    elif args.cmd == "unconfirm":
        cmd_confirm(args, False)


if __name__ == "__main__":
    main()
