# Shindoの配列をfloatに戻し、IRAMの32bitヒープへ置いた

[#285](https://github.com/nna774/NamazuHaUrokoGaNai/issues/285)の実装。
[2026-08-11のint16化](2026-08-11-shindo-int16-compression.md)を巻き戻し、その時に
空けたかったDRAMは別の場所（IRAMの余り）から取る。

## 何を決めたか

- `Shindo`の`hist_`(3×511)と`composite_`(6000)をfloatに戻し、配列の実体は
  呼び出し側が確保してポインタで渡す形にした。`Shindo`本体（約50B）はDRAMに残る。
  IRAMは8/16bitアクセスで`LoadStoreError`になるので、1バイトのメンバを持つ
  オブジェクトごと置くことはできない。
- `main.cpp`の`setupShindo()`が`heap_caps_malloc(..., MALLOC_CAP_32BIT)`で
  確保し、**返ったポインタが`esp_ptr_in_iram()`でなければabortする**。

## なぜabortまでするか

ESP-IDFの`heap_caps_malloc`は優先度順にヒープを探す。IRAMは優先度0に
`MALLOC_CAP_32BIT`を持つが、DRAMも優先度1に同じcapを持つ。IRAMに入らなければ、
**エラーにならずDRAMから30KBを取る**。そうなると int16 版よりもDRAMを15KB多く
食い、[2026-08-11のプール枯渇](2026-08-11-batch-pool-fallback-heap-corruption.md)と
同じ種類の断片化を呼び戻す。だから黙って進めず、起動時に止める。

IRAMの余りは`.iram0.text`の後ろ（今のビルドで`_iram_text_end=0x40094900`、
`0x400A0000`までの約46KB）。コードが育てば減る。abortはその検知も兼ねる。
OTAにロールバックは無いので、**IRAMを食う変更（`IRAM_ATTR`の追加・
フレームワーク更新）を配る前は、テスト機で起動ログの`[shindo] arrays in IRAM`を
確かめること**。ここで止まる版を本番機に配ると、USBでしか戻せない。

## 確かめたこと

- esp32devの逆アセンブル。配列への書き込みは`s32i`か`ssi`だけで、8/16bitの
  load/storeは出ていない。コンストラクタのゼロ埋めは`volatile`経由で`s32i`の
  ループになり、`memset`が呼ばれるのはDRAM側の`histPos_`だけ。
- ホストg++で、float時代の実装（44838c2）と同じ入力を流して突き合わせた。
  合成地震8本（2〜23gal）・7680回の判定で`push()`/`currentIntensity()`とも
  完全一致した。同じ入力で現行のint16版は、閾値0.5を跨ぐ判定が2回ズレた。
- `esp32dev`・`adxl355`・`fake-sensor`・`fake-sensor-device2-profile`・`sensortest` のビルドと `firmware/test/run.sh`。IDF 5 の `pioarduino-fake-sensor` は `main.cpp` のコンパイルまで通った（リンクの手前で `PullOta.cpp` の既存の `WiFiClient` 未宣言エラーで止まる。CI 対象外の env で、この変更とは無関係）。

## 未確認（実機待ち）

- floatのload/store（`lsi`/`ssi`）がIRAMで例外にならないこと。ESP-IDFの
  LoadStoreErrorハンドラが代わりに処理するのは8/16bitだけなので、ソースからは
  確定できない。駄目なら最初の`push()`で即座に落ちる。
- 起動ログの`[shindo] arrays in IRAM: hist=0x4009.... composite=0x4009....`と、
  `maxblock_8bit`が約15KB増えるか。
