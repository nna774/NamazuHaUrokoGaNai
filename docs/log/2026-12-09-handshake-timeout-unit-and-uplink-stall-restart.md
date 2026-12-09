# 回線の一時断でdevice2がTLSハンドシェイク待ちのWDT、device1は沈黙したまま。ハンドシェイク締切の単位バグと送信途絶時の自己再起動

2026-12-09 15:36にdevice2 (fw=05300ab) のcoredumpが回収され
(`coredump/0002/05300ab-00001796798209986572.bin`)、15:44にdevice1 (fw=5913e34) の欠測が通知された。

## 何が起きたか

- S3のbatch到着時刻を見ると、**2台が同時に詰まっている**。15:33:40〜15:34:25に両機とも45秒前後の空白、
  最後の到着も1号機15:35:12・2号機15:35:11。機体ではなく回線(家のAPかその上流)の一時断。
- device2はcoredumpの`reset_reason=TASK_WDT`・起動15:36:24と回収時刻が整合し、今回の再起動そのもの。
  S3の`ota/adxl355/05300ab.elf`で解決すると、`uploader`が`Uploader::postBatch`(18038バイト)→
  `WiFiClientSecure::connect`→`start_ssl_client:277`の`vTaskDelay(2)`で止まり、IDLE0上の
  `task_wdt_isr`→`abort()`。[09-15](2026-09-15-device2-postbatch-tls-handshake-wdt.md)・
  [11-04](2026-11-04-device1-postbatch-tls-wdt-twice-ota-5913e34.md)と同型。15:35:09〜15:37:01のデータを失った。
- device1は再起動しておらず(`boot_epoch`は11日前のまま)、device2が戻った後も20分近く沈黙が続いた。

## なぜWDTで死ぬのか: ハンドシェイク締切の単位バグ

`WiFiClientSecure::setHandshakeTimeout()`は**秒**を取って内部で1000倍する。batch-uplinkの`Uploader`は
`handshakeTimeoutMs_`(既定3000)をそのまま渡しており、**実際の上限は3000秒=50分**だった。
[2026-08-29の予算導入](2026-08-29-device2-wdt-timeout-budget-implementation.md)以来、ハンドシェイクの締切は
一度も効いていなかったことになる。11-04のログの「予算が入った状態でWDTが先に発火している」は誤りで、
予算が入っていなかった。

`start_ssl_client()`はノンブロッキングソケットで`mbedtls_ssl_handshake()`が`WANT_READ`を返すたびに
`vTaskDelay(2)`して回るだけなので、往復が詰まると抜けず、`uploader`が20秒餌をやれずにパニックする。
本線のOTA取得(`main.cpp`)とpiezoは`setHandshakeTimeout(4)`と秒で渡していて正しい。

修正は[nna774/batch-uplink#33](https://github.com/nna774/batch-uplink/pull/33)(ミリ秒を切り上げて秒に直す)。
タグを打ってこのレポの`platformio.ini`/`build_lambda.sh`の版を上げ、OTAするまでは効かない。
Electabuzzも同じ`Uploader`を使っているので同じく上げる。

## なぜdevice1は送らなくなったのか(未確定)

TLSで詰まったならdevice2と同じく20秒で落ちるはずで、落ちていない以上`uploader`は餌をやりながら
回っている。いちばん怪しいのは`connectWifi()`の空回り(WiFi未接続→`WiFi.begin()`→20秒待って`FAILED`を
繰り返す)。電源断の可能性も遠隔では区別できない。再起動後の`reset_reason`が`POWERON`なら電源断。

どちらでも、いまの作りでは送信が長時間通らないことに何も反応しない。リモート再起動は
バッチ送信の応答ヘッダで届くので、送れない状態では外から再起動させる手段も無い。

## 決めたこと

- batch-uplink側の単位バグを直す(上記PR)。
- 本線に**送信途絶時の自己再起動**を入れた。送るもの(RAMキューかspill)があるのに
  `kUplinkStallRestartSeconds`(600秒)の間`pump()`が1本も送れなければ、リモート再起動と同じ経路
  (spillへ退避→`ESP.restart()`)で再起動する。キューが空の間は送れなくても途絶とはみなさない。
  10分にしたのは、`pump()`のバックオフ上限(60秒)や`connectWifi()`の20秒待ちを何周か許し、
  短い回線断では再起動しないため。
- piezo(device3)の`piezo_main.cpp`には入れていない。

## 次に可能なこと

- batch-uplinkのタグ後に版を上げてdevice1/2へOTAし、次の回線断でWDTではなく
  穏当な失敗(バックオフ)に落ちるかを見る。
- device1を再起動したら`reset_reason`で電源断かどうかを確定する。
