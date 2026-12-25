# 2026-12-07 LSM6DSO(X) ドライバと展示機の方針

## 決めたこと

- 届いた基板のシルク表記は「LSM6DSX」（当初「LSM6DXS」と誤記していたのを12-26に訂正）。ST にその型番は無く、**LSM6DSOX** の略記と判断した。
  DSOX は DSO に機械学習コアを足したもので、加速度・温度のレジスタ配置と WHO_AM_I(0x6C) が
  共通なので、`sensor_type=2`(LSM6DSO) をそのまま使い、ドライバも共用する
  (`firmware/lib/Lsm6dso/`)。旧品 LSM6DS0(数字のゼロ、0x68) とは別物で、取り違えたら
  起動時のシリアルに WHO_AM_I を出すので分かる。
- **ODR は 1.66kHz + LPF2(ODR/10≈166Hz)**。100Hz ちょうどの ODR が無く、こちらは
  1kHz で読んで10個平均する(`kOversample`)。LPF2 を掛けないと LPF1 の帯域(ODR/2≈833Hz)の
  ノイズが 1kHz 読みのナイキスト(500Hz)を超えて折り返す。HPF は使わない(気象庁 FIR と
  `tools/backtest.py` の照合を壊さないため。ADXL355 と同じ方針)。
- ±2g 固定・0.061 mg/LSB・int16。バッチ長・RAM本数は IIS3DHHC 機と同じ既定値でよい。
- CS は 1号機と同じ GPIO33。ADXL355 を別 CS にしたのは同じバスで比較するためで、
  展示機は単独の機体なので 1号機と同じ配線にして配線図を使い回せるようにした。
  → 12-26に覆した。ピンは [2026-12-26のログ](2026-12-26-lsm6dso-bringup.md) を参照。
- 温度は IIS3DHHC と同じ式(符号付き16bit・256 LSB/℃・0=25℃)なので `wire.py` で共有。
- CI の firmware-build に `lsm6dso` を足した。実機投入前でも、ほかの変更でドライバや
  `#if` 分岐が腐らないようにするため。

## 展示機の運用方針（未実装）

最初は普通の観測点(device_id=4 を払い出す)として自宅で動かし、展示に出す前に
「デモ機」属性を入れる。人工地震フラグを後付けするだけでは足りない——Slack 通知は
ingest/detect がイベントを作った時点で飛ぶので、揺すられるたびに通知が鳴る。
デバイス単位の属性で、イベント作成時に `artificial` を立てて通知を抑止し、欠測通知は
`watchdog_mute` で止める想定。

## 次にやること

1. `pio run -e lsm6dso-sensortest -t upload` で WHO_AM_I と静穏時ノイズを確かめる
2. `provision_device.py add --sensor lsm6dso` で払い出し、サーバ側 apply 後に焼く
3. 展示前にデモ機属性を実装する

なお、このマシンの PlatformIO の Python 環境に `intelhex` が入っておらず、esp32dev を含む
全 env のビルドが bootloader 生成で落ちていた。`~/.platformio/penv` に pip で入れて解消した。
