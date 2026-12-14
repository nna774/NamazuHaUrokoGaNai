# Shindoの配列をfloatに戻し、IRAMの32bitヒープへ置いた

[#285](https://github.com/nna774/NamazuHaUrokoGaNai/issues/285)の実装。
[2026-08-11のint16化](2026-08-11-shindo-int16-compression.md)を巻き戻し、その時に
空けたかったDRAMは別の場所（IRAMの余り）から取る。

## 何を決めたか

- `Shindo`の`hist_`(3×511)と`composite_`(6000)をfloatの精度に戻し、配列の実体は
  呼び出し側が確保してポインタで渡す形にした。配列は`uint32_t`の語として持ち、
  floatとはレジスタ上でビット変換する（理由は次節）。`Shindo`本体（約50B）はDRAMに残る。
  IRAMは8/16bitアクセスで`LoadStoreError`になるので、1バイトのメンバを持つ
  オブジェクトごと置くことはできない。
- `main.cpp`の`setupShindo()`が`heap_caps_malloc(..., MALLOC_CAP_32BIT)`で
  確保し、**返ったポインタが`esp_ptr_in_iram()`でなければabortする**。

## IRAMはfloatのlsi/ssiも受け付けない

最初はfloat配列のまま置いたが、テスト機で`composite_`への`ssi`が
`LoadStoreError`（`EXCVADDR`=配列の先頭）になり、ウォームアップ明け（起動から
約6秒）でpanicを繰り返した。`l32i`/`s32i`で読み書きしていた`hist_`は通っていた。
ESP32のIRAMで通るのは汎用レジスタの32bit load/storeだけで、FPUの`lsi`/`ssi`は
8/16bitアクセスと同じ扱いになる（IDFのLoadStoreErrorハンドラも`lsi`/`ssi`は
処理しない）。そこで配列へのアクセスは`volatile uint32_t*`経由に限り、
逆アセンブルでIRAMへの`lsi`/`ssi`が残っていないことを確かめた。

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

- esp32dev/fake-sensorの逆アセンブル。IRAMの配列へのアクセスは`l32i`/`s32i`だけ。
  残る`lsi`/`ssi`はスタック上の局所変数向け。コンストラクタのゼロ埋めも`s32i`の
  ループで、`memset`が呼ばれるのはDRAM側の`histPos_`だけ。
- ホストg++で、float時代の実装（44838c2）と同じ入力を流して突き合わせた。
  合成地震8本（2〜23gal）・7680回の判定で`push()`/`currentIntensity()`とも
  完全一致した。同じ入力で現行のint16版は、閾値0.5を跨ぐ判定が2回ズレた。
- `esp32dev`・`adxl355`・`fake-sensor`・`fake-sensor-device2-profile`・`sensortest`の
  ビルドと`firmware/test/run.sh`。IDF 5の`pioarduino-fake-sensor`は`main.cpp`の
  コンパイルまで通った（リンクの手前で`PullOta.cpp`の既存の`WiFiClient`未宣言
  エラーで止まる。CI対象外のenvで、この変更とは無関係）。
- テスト機（fake-sensor）で2分間panicなし、POSTは全て200。起動ログは
  `[shindo] arrays in IRAM: hist=0x40094d14 composite=0x40096518`。

## DRAMの最大連続ブロックは増えなかった

テスト機で`-DNAMZ_HEAP_CHECKPOINT_ENABLED=1`を付け、masterと同じ条件で起動時の
ヒープを比べた。

| チェックポイント | master free / maxblock_8bit | この変更 free / maxblock_8bit |
|---|---|---|
| setup start | 280732 / 110580 | 295820 / 110580 |
| after setupBatchPool | 171196 / 57332 | 186284 / 57332 |
| after Uploader begin | 98044 / 38900 | 82904 / 38900 |

（`free`は`ESP.getFreeHeap()`でIRAMを含む。この変更では`setupShindo()`の後に
IRAMの30KBが減るので、`after Uploader begin`ではmasterより小さく見える。）

.bssが15KB減った分、8bitヒープの合計は確かに15KB増えた。しかし**最大連続ブロックは
どのチェックポイントでも1バイトも変わらなかった**。空いた15KBは`_heap_start`直後の
領域に付くが、そこは`TlsMemPool`・`Batch`プールが先に取っていき、最大ブロックを
持つ領域とは繋がっていない。#285が期待した「先頭の連続領域が約15KB広がる」は
起きていない。この変更で確実に得られるのは、震度の精度がfloatに戻ることと、
8bitヒープの合計（断片化の余裕）が15KB増えることの2つ。

## テレメトリの見え方が変わる

`X-Namz-Heap-Maxblock`（CloudWatchの`HeapMaxAllocBytes`）は
`ESP.getMaxAllocHeap()`＝`MALLOC_CAP_INTERNAL`の最大ブロックで、これまでは
IRAMの約45KBのブロック（45044）を指していた。この変更でIRAMの残りが小さくなり、
DRAM側のブロック（テスト機で31732）を指すようになる。**値が下がって見えても
退行ではない**。むしろ8bitヒープの実態に近い値になる。
