#!/usr/bin/env python3
"""デバイスを展示用の「デモ機」にする/戻す手元用CLI。

デモ機のイベントは最初から人工地震として記録され、速報・確定報・欠測の Slack 通知が
出ない（lambda/common/demo_mode.py）。`mute_device.py` の mute と違い、バッチを受信しても
解除されない。展示が終わって観測に戻す時は off を忘れないこと。

使い方（AWS認証情報とリージョンは通常のboto3の解決に従う）:

    export NAMZ_DEVICES_TABLE=namazu-devices   # or pass --table

    python demo_device.py on 4294967294
    python demo_device.py off 4294967294
    python demo_device.py list
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import awsenv  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "lambda"))
from batch_uplink import devices  # noqa: E402
from common import demo_mode  # noqa: E402


def _require_known(device_id: int) -> None:
    # update_item は無い項目を作ってしまうので、IDの打ち間違いをここで止める。
    if devices.get_device(device_id) is None:
        sys.exit(f"デバイスが見つからない（一度も送信していない?）: device {device_id}")


def main(argv=None):
    p = argparse.ArgumentParser(description="デバイスのデモ機属性の操作")
    p.add_argument("--table", default=os.environ.get("NAMZ_DEVICES_TABLE"),
                   help="デバイスのDynamoDBテーブル名（既定: 環境変数 NAMZ_DEVICES_TABLE）")
    sub = p.add_subparsers(dest="cmd", required=True)
    for name, help_ in (("on", "デモ機にする"), ("off", "通常の観測機に戻す")):
        s = sub.add_parser(name, help=help_)
        s.add_argument("device_id", type=int, help="対象デバイスID")
    sub.add_parser("list", help="デモ機を一覧")

    args = p.parse_args(argv)
    if not args.table:
        sys.exit("テーブル名が未指定。--table か環境変数 NAMZ_DEVICES_TABLE を設定しろ")
    # 共有モジュールは環境変数からしかテーブル名を取らない。
    os.environ["NAMZ_DEVICES_TABLE"] = args.table
    awsenv.ensure_region()

    if args.cmd == "list":
        ids = sorted(int(it["device_id"]) for it in devices.list_devices() if demo_mode.is_demo(it))
        print("\n".join(f"device {i}" for i in ids) or "デモ機はない")
        return
    _require_known(args.device_id)
    if args.cmd == "on":
        demo_mode.enable(args.device_id)
        print(f"デモ機にした: device {args.device_id}")
    else:
        demo_mode.disable(args.device_id)
        print(f"通常の観測機に戻した: device {args.device_id}")


if __name__ == "__main__":
    main()
