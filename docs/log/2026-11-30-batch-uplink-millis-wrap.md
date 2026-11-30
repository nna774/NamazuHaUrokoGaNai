# 2026-11-30 batch-uplink の millis() 一周で送信が49.7日止まる不具合を v3.4.2 で直す

## 何が起きたか

Electabuzz device 1（batch-uplink v3.1.0）で 2026-11-29 18:44 JST、uptime がちょうど
2^32 ms（1193.046時間）に達した時点から送信が途絶えた。Electabuzz 側のセッションから
引き継ぎメモを受け取り、Namazu 側で修正した。

原因は `Uploader::pump()` のバックオフ判定 `if (now < nextAttemptMs_)`。送信に成功する
たびに `nextAttemptMs_ = now` が入るので、一周の直前には期限が 2^32 近くの値になっている。
`millis()` が0付近へ戻ると、次に一周するまで「バックオフ中」と判定され続ける。
Namazu の pin v3.4.1 にも同じコードが残っていた。

## 決めたこと

- batch-uplink に `MillisClock.h`（`batch_uplink::millisBefore()`、int32 の差の符号で比較）を
  足して判定を置き換え、v3.4.2 を切った（[batch-uplink#31](https://github.com/nna774/batch-uplink/pull/31)）。
  Uploader は Arduino 依存でホストでテストできないので、判定だけを切り出して
  一周境界の値をホストでテストする。代入側（`now + backoffMs_`）は剰余で正しく回るので
  触っていない。
- Namazu の pin を2箇所（`firmware/platformio.ini`・`terraform/build_lambda.sh`）とも
  v3.4.2 に揃えた。Python 側は無変更だが、版を揃える規約に従う。
- [uptime.md](../uptime.md) §5 の評価を訂正した。2026-08-07 に pull型OTAバックオフの
  同じ形の比較を見つけた時、「期限の加算が溢れて早く満了する」方向しか見ておらず
  「実害は小さい」としていた。実際は「`now` だけが一周して前の周の期限に追いつくまで
  止まる」方向があり、そちらが重い。当時の調査は `main.cpp` だけが対象で、
  batch-uplink 側の同じ形の判定は見ていなかった。

## Namazu で踏んでいたか

- 2026-11-30 時点で device 1/2 とも uptime 約2.76日（前回の再起動は TASK_WDT）。
  一周するのは 2027-01-16 頃で、それまでに OTA すれば踏まない。
- 過去に踏んでいれば数日単位の沈黙と watchdog の欠測通知が出たはずだが、そういう
  記録は無い。両機ともそれより短い間隔で再起動しており、49.7日連続稼働に達したことは
  たぶん無い。`boot_epoch_us` は最新値しか残らないので厳密には確かめられない。

## 残り

- device 1/2 への OTA 配信（`tools/publish_ota.sh` → `tools/request_ota.py`）。期限は 2027-01-16 頃。
- Electabuzz 側の pin 更新は Electabuzz のセッションで行う。
