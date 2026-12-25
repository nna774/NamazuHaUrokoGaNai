# バッチ ワイヤフォーマット v2

ESP32 → ingest Lambda に送るバイナリ。リトルエンディアン。

```
[ヘッダ 32B][サンプル列 N*3*幅][トレイラー(TLV, 可変・省略可)]
```

- **v1**: ヘッダ + サンプル列
- **v2**: 後ろに TLV トレイラーが付き**うる**。付かないバッチも v2 として正しい

## ヘッダ (32 bytes, packed)

| offset | type   | field           | 説明 |
|--------|--------|-----------------|------|
| 0      | u32    | magic           | `0x4E414D5A` (`"NAMZ"`) |
| 4      | u8     | version         | `1` = トレイラー無し / `2` = 付きうる |
| 5      | u8     | sensor_type     | 0=IIS3DHHC, 1=ADXL355, 2=LSM6DSO, ...（帯域の意味は下記） |
| 6      | u8     | sample_format   | 0=int16, 1=int32（将来20bitセンサ用） |
| 7      | u8     | axes            | サンプルの軸数。既存の加速度センサは`3`固定 |
| 8      | u64    | batch_start_us  | バッチ先頭サンプルの UNIX時刻 [µs] |
| 16     | u32    | sample_rate_mhz | サンプルレート [milli-Hz]（100Hz→100000） |
| 20     | u32    | sample_count    | サンプル数 N |
| 24     | f32    | scale_mg_per_lsb| 1 LSB あたりの mg（milli-g） |
| 28     | u32    | device_id       | デバイス識別子 |

### sensor_type の採番済み一覧

| 値 | 名前 | 状態 |
|---|---|---|
| 0 | IIS3DHHC | 実装済み・稼働中（`kSensorIis3dhhc`） |
| 1 | ADXL355 | 実装済み・稼働中（`kSensorAdxl355`。[docs/adxl355.md](adxl355.md)） |
| 2 | LSM6DSO | ドライバ実装済み・実機で読み出し確認済み（`kSensorLsm6dso`。`firmware/lib/Lsm6dso/`、LSM6DSOXも同じ値。展示機用） |
| 128 | PIEZO | 実装済み・稼働中（`SENSOR_TYPE_PIEZO`。device_id=3。[docs/piezo.md §7](piezo.md#7-phase1クラウド統合)） |
| 255 | FAKE | 結合試験用ダミー、実装済み（`firmware/lib/FakeSensor/`。本番機には含めないため`SensorType`enumには入れず直値`255`で定義） |

### sensor_type の帯域

`sensor_type`(u8)は加速度センサチップの型番だけでなく、「加速度ではない・
校正しない生値センサ」も同じフィールドに乗せる帯域を切ってある。ピエゾ実験機
(device_id=3)で実装済み・稼働中（[docs/piezo.md §7](piezo.md#7-phase1クラウド統合)）:

- `0〜127`: 加速度センサチップ（gal校正対象。`config.h`の`SensorType`enumと対応）
- `128〜249`: 加速度ではない・非校正の生値センサ（例: `SENSOR_TYPE_PIEZO=128`）
- `250〜254`: 予約（未使用。`255`の`FAKE`と隣接する帯を空けておく）
- `255`: `FAKE`（結合試験用ダミー、既存）

detect Lambda等の物理量前提ロジックは、`128〜249`の範囲なら震度計算をスキップ
する（実装済み）。**単純な「128以上ならスキップ」ではない**——`255`の`FAKE`は
IIS3DHHCと同じ換算でgal相当の値を実際に送る結合試験用センサ
（`firmware/lib/FakeSensor/FakeSensor.h`）で、震度計算パイプライン自体を
end-to-endで試す用途なので従来通り計算に掛ける。「センサの素性で読み手が
分岐を変える」設計は
[トレーラーの節](#トレーラー-v2省略可)の考え方と矛盾するように見えるが、
`sensor_type`は元々センサの素性そのものを表すフィールドなので、そこにgal校正の
可否という**センサの素性から決まる性質**を帯域として乗せるのは筋が異なる
（トレーラーの型で分岐しない、はTLV項目の話）。

## ペイロード

`sample_format` が int16 なら `int16_t data[N][axes]`、int32 なら `int32_t data[N][axes]`。
既存の加速度センサは`axes=3`固定でx,y,zの順。
サンプル `i` の時刻は `batch_start_us + round(i * 1e9 / sample_rate_mhz)` [µs]。

物理量への変換: `accel_mg = raw_lsb * scale_mg_per_lsb`。
gal (cm/s²) へは `accel_gal = accel_mg * 0.980665`。
非校正の生値センサ(`sensor_type >= 128`)にはこの変換の意味が無い（[§sensor_typeの帯域](#sensor_type-の帯域)参照）。

## トレイラー (v2〜・省略可)

サンプル列の直後から末尾まで、TLV を並べる。1件は:

| type   | field   | 説明 |
|--------|---------|------|
| u16    | type    | 項目の種別 |
| u16    | len     | value のバイト長 |
| u8[len]| value   | 中身 |

**種別はセンサに紐付けない。** 「`sensor_type` が ADXL355 だから温度がある」ではなく
「温度の TLV があれば温度がある」と読む。センサの素性と容器の形は別の話であり、
前者に後者を従わせるとパーサが全機種の癖を知らないと読めなくなる。

読み手は**知らない `type` を `len` ぶん読み飛ばして次へ進む**。だから項目を足しても
古い読み手は壊れない。トレイラーの有無・長さは
`len(payload) - sample_count * 3 * 幅` から判る。

| type | 名前 | value | 説明 |
|------|------|-------|------|
| 1 | `sensor_temp` | u16 | センサ内蔵温度の**生値**。バッチ先頭時点の1点 |
| 2 | `intensity_max` | i16 | バッチの期間にデバイスが評価したリアルタイム震度の最大の**10倍**（-0.6なら-6）。1度も評価していなければ付けない |

`intensity_max`の震度は60秒移動窓・0.25秒ごとの評価なので、値はバッチの期間より前の
揺れも含む。ファームの震度計算が平常か（静置時のベースライン）を遠隔で見るための値で、
ingestが`namazu-device-temp`へ記録する。

温度を生値のまま送るのは、℃への換算定数をファームに焼くと、間違っていた時に
全機再書き込みになるため。換算は `lambda/common/wire.py` の `adxl355_temp_c()` で行う。

```
温度[℃] = 25 + (raw - 1885) / (-9.05)
```

**1885 は ADXL355 の値で、1852 は ADXL359 のもの**。ADI のデモコード
(`ADuCM360_demo_adxl355_pmdz`)が 1852 を使っているので取り違えやすい。出典は Linux の
`drivers/iio/accel/adxl355_core.c`（チップ別に書き分けられている）。

公称値であって校正値ではないので**絶対値は当てにならない**。ドリフトとの相関を見る
用途（相対変化）にのみ使うこと。

1点で足りるのは、追いたい架台の熱ドリフトが分〜時間の時定数で動くため。
30秒に1点でもナイキストに十分な余裕がある。

### 互換性

- トレイラーが付いても**古い読み手は壊れない**。サンプル列の長さは
  `sample_count` から決まるので、余剰バイトは読まれずに捨てられる。
- したがってファームを先に v2 にしてもクラウド側の事故は起きない。
- HMAC は body 全体に掛かるのでトレイラーも署名対象になる。

## 認証

HTTP ヘッダ `X-Namz-Signature: hex(HMAC_SHA256(secret, body))` を付ける。
`X-Namz-Device: <device_id>` も付与し、ingest 側で device_id→secret を引く。

## アラート（デバイス速報）

検知タスクが即時に投げる軽量 JSON。バッチとは別エンドポイント/別パス。

```json
{
  "device_id": 1,
  "detected_at_us": 1720000000000000,
  "realtime_intensity": 2.3,
  "peak_gal": 12.4,
  "kind": "device_prompt"
}
```
