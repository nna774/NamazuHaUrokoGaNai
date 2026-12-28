// NamazuHaUrokoGaNai ファームウェア本体。
//
// Core1: 測定タスク（100Hzサンプリング + リアルタイム震度 + 検知）
// Core0: 送信タスク（バッチPOST / NTP / リトライ・バックフィル / WiFi再接続 / OTA更新）
//
// NAMZ_SENSOR_TEST を定義してビルドすると WiFi/送信を行わず
// シリアルに "t_us,x,y,z" を出すだけ（tools/capture_serial.py 用・Phase1）。

#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <time.h>

#include <cmath>
#if ESP_IDF_VERSION_MAJOR >= 5
#include <esp_memory_utils.h>
#else
#include <soc/soc_memory_types.h>
#endif

#include "Batch.h"
#include "BoxAverager.h"
#include "CoredumpQueue.h"
#include "DeviceIdentity.h"
#include "Display.h"
#include "NamzWire.h"
#include "PullOta.h"
#ifdef NAMZ_SENSOR_FAKE
#include "FakeSensor.h"
#elif defined(NAMZ_SENSOR_ADXL355)
#include "Adxl355.h"
#elif defined(NAMZ_SENSOR_LSM6DSO)
#include "Lsm6dso.h"
#else
#include "Iis3dhhc.h"
#endif
#include "Shindo.h"
#ifdef NAMZ_TLS_ALLOC_PROBE
#include "TlsAllocProbe.h"
#endif
#include "TimeSync.h"
#include "TlsMemPool.h"
#include "Uploader.h"
#include "config.h"

static SPIClass gSpi(VSPI);
// センサはビルド時に選ぶ（-DNAMZ_SENSOR_ADXL355 / -DNAMZ_SENSOR_LSM6DSO）。CSが別ピンなので、比較のため
// 両方を同じバスにぶら下げたままファームだけ焼き分けてもよい。
#ifdef NAMZ_SENSOR_FAKE
// 実センサ無しでパイプラインだけ確認する結合試験用(FakeSensor.h参照)。
// CSピンはSPIを使わないFakeSensorでは意味を持たないが、gSpi.begin()の
// 引数として要る。
static constexpr int kPinCsSensor = kPinCsIis3dhhc;
static constexpr const char* kSensorName = "FAKE";
static FakeSensor gSensor;
#elif defined(NAMZ_SENSOR_ADXL355)
static constexpr int kPinCsSensor = kPinCsAdxl355;
static constexpr const char* kSensorName = "ADXL355";
static Adxl355 gSensor(gSpi, kPinCsSensor, kSpiClockHz);
#elif defined(NAMZ_SENSOR_LSM6DSO)
static constexpr int kPinCsSensor = kPinCsLsm6dso;
static constexpr const char* kSensorName = "LSM6DSO";
static Lsm6dso gSensor(gSpi, kPinCsSensor, kSpiClockHz);
#else
static constexpr int kPinCsSensor = kPinCsIis3dhhc;
static constexpr const char* kSensorName = "IIS3DHHC";
static Iis3dhhc gSensor(gSpi, kPinCsSensor, kSpiClockHz);
#endif
static Shindo* gShindo;
static Display gDisplay;

// 表示用の共有状態（測定タスクが書き、loopが読む）。
static volatile float gDispIntensity = 0.0f;
static volatile float gDispPeakGal = 0.0f;
static volatile uint32_t gLastShakeMs = 0;  // 瞬時合成加速度がしきい値を超えた最終時刻
// OTA更新中フラグ（uploaderTask/Core0が書き、loop/Core1が読む）。trueの間は
// loop()が震度画面の代わりにgDisplay.renderOtaUpdating()を出す。
static volatile bool gOtaInProgress = false;

// バックログの最古データの経過秒数（uploaderTask/Core0が書き、loop/Core1が読む）。
// 元はloop()から直接Uploader::oldestQueuedStartUs()を呼んでいたが、これは
// LittleFSのspillディレクトリを読む（内部でloadOldestSpillPath()を叩く）ため、
// uploaderTask側のpump()（同じくspillを読む）と別コアから同時に走ると
// LittleFS内部の整合性チェックが壊れてパニックする実機バグを踏んだ
// （2026-08-10、docs/log/2026-08-10-littlefs-loop-uploader-race.md）。
// Uploaderへのmutex持ち込みではなく、他の表示用共有状態と同じ
// 「1書き手・1読み手のvolatile」パターンに合わせてLittleFSアクセスを
// Core0側だけに一本化する。
static volatile uint32_t gBacklogAgeS = 0;

// ボタン長押しによる緊急手動再起動フラグ（gOtaInProgressとは逆方向、
// loop/Core1が書きuploaderTask/Core0が読む。config.hのkRebootHoldConfirmMs/
// kRebootHoldTriggerMs参照）。
// - gManualRebootArmed    : 確認画面に入った時点でtrueにし、Core0へキューの
//   先回り退避を指示する。キャンセルされても一方向のまま戻さない
//   （flushToSpill()は空キューならほぼ無償なので、Core0側で毎周呼び続けても無害）。
// - gManualRebootConfirmed: さらに閾値を超えて押し続けたらtrueにし、
//   リモート再起動と同じrestartRequestedの仕組みに合流させて実際に再起動する。
static volatile bool gManualRebootArmed = false;
static volatile bool gManualRebootConfirmed = false;

// デバイス識別情報・秘密・エンドポイントURL。setup()の先頭でNVSからロードする
// （旧secrets.h。コンパイル時に埋め込まない理由はdocs/ota.md §2参照）。
static DeviceIdentity gIdentity;

#ifndef NAMZ_SENSOR_TEST
// バッチ送信のレスポンスヘッダで気づく2つの仕組みが乗る（Uploaderは「指定した
// ヘッダの値を読んで返す」だけの汎用API、意味づけは呼び出し側=ここが持つ）。
// - X-Namz-Restart: リモート再起動要求（docs/remote_restart.md）。ingestが
//   立てるのはtools/request_restart.pyで要求した直後の1回だけ（一回性）。
// - X-Namz-Ota-Version: pull型OTA更新許可（docs/ota.md §2）。
//   tools/request_ota.pyで立てた値をデバイスのビルドバージョンと一致するまで
//   ingestが返し続ける（一回性ではない、消費しない）。
static constexpr const char* kRestartHeader = "X-Namz-Restart";
static constexpr const char* kOtaVersionHeader = "X-Namz-Ota-Version";
// batch-uplink v2.0.0以降、watchResponseHeadersはnullptr終端の配列（argv方式）。
// 本数を別引数で渡す必要はない。
static constexpr const char* kWatchedHeaders[] = {kRestartHeader, kOtaVersionHeader, nullptr};

// リクエスト側に乗せて送るヘッダ（batch-uplink v1.6.0のextraRequestHeaders）。
// 今動いているビルド版数(kFwVersion)をingestへ渡し、devicesテーブルに記録させる。
// サーバ側からも「今どのバージョンが動いているか」を見えるようにするための
// 汎用ヘッダで、X-Namz-Ota-Versionの停滞検知が「原因不明」で止まっていた問題
// （docs/ota.md §2 未決事項1）に対する外部可観測性を与える。
static constexpr const char* kFwVersionHeader = "X-Namz-Fw-Version";
// 起動からの経過(us、esp_timer_get_time())を毎バッチ乗せる（docs/uptime.md §2.2）。
// センサ値ではなく「今のプロセスの状態」なのでwireトレイラーではなくヘッダで運ぶ。
// サーバはraw/に保存せず、その場でboot_epoch_usの逆算にだけ使う。
static constexpr const char* kUptimeHeader = "X-Namz-Uptime-Us";
static char sUptimeBuf[24];  // int64 usを文字列化するバッファ（uploaderTaskが毎周更新）
// ヒープ空き容量(docs/design.md「送信の信頼性」未定事項4)。TLS接続使い回し
// (v1.7.0)がバックフィル中の断片化にどう効くか、実機のシリアルログ無しでも
// サーバ側から追えるようにするための可観測性。maxblockは空き合計より断片化の
// 兆候を直接示す(連続TLSハンドシェイクは大きな連続ブロックを要求するため)。
static constexpr const char* kHeapFreeHeader = "X-Namz-Heap-Free";
static constexpr const char* kHeapMaxblockHeader = "X-Namz-Heap-Maxblock";
static char sHeapFreeBuf[16];
static char sHeapMaxblockBuf[16];
// 起動してから今までの最小空きヒープ(ESP.getMinFreeHeap())。free_heapは瞬間値
// なので、一時的にしか出ないスローリークの兆候を見逃す。生涯最小値ならリーク
// があれば必ず反映される（docs/log/2026-08-30-esp32-hidden-features-survey.md）。
static constexpr const char* kHeapMinfreeHeader = "X-Namz-Heap-Minfree";
static char sHeapMinfreeBuf[16];

// 未送信バックログ件数(spill=LittleFS退避済み・ram=RAMキュー内)。OLED表示・
// backlogAgeS計算(下のgUploader->spillCount()/ramQueued()呼び出し箇所参照)では
// 既に使っているが、これまではデバイス本体の画面にしか出ておらずサーバ側
// （dashboard・watchdog）からは今の滞留量が見えなかった。2systemを分けて送るのは
// heap free/maxblockと同じ理由——spillが多いのは電源断からの復旧中、ramが多いのは
// 今まさに送信が詰まっている、で意味が違うため合算すると見分けが付かなくなる。
static constexpr const char* kSpillCountHeader = "X-Namz-Spill-Count";
static constexpr const char* kRamQueuedHeader = "X-Namz-Ram-Queued";
static char sSpillCountBuf[16];
static char sRamQueuedBuf[16];

// 直前の再起動理由(esp_reset_reason())。WDT panic説（docs/log/2026-08-08-
// wdt-panic-hypothesis.md）とヒープ枯渇説を実機データで切り分けるための可観測性。
// 起動時に1回だけ確定し以後変わらない値だが、kExtraRequestHeaderValues[]の要素は
// 静的初期化時にポインタの値をコピーして持つだけなので、単純な`const char*`変数を
// 後からsetup()で別の文字列リテラルへ差し替えても配列側には反映されない
// （sUptimeBuf等と違い固定アドレスのバッファではないため）。同じ「固定アドレスの
// 中身だけ書き換える」やり方に揃え、バッファへコピーする。
static constexpr const char* kResetReasonHeader = "X-Namz-Reset-Reason";
static char sResetReasonBuf[16] = "UNKNOWN";

static const char* resetReasonToString(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    default: return "UNKNOWN";
  }
}

// Values側は実行時に書き換わる枠がある(sUptimeBuf・sHeapFreeBuf・sHeapMaxblockBuf)
// ので配列自体はconstexprにできない（Uploaderは値をコピーせずポインタを保持するので、
// 指す先の内容だけ書き換えればよい）。batch-uplink v2.0.0以降、namesはnullptr終端
// （argv方式、本数の上限は無い）。valuesは同じ本数ぶん並べるだけで終端は不要
// （ループはnamesの終端で止まる）。
static const char* kExtraRequestHeaderNames[] = {kFwVersionHeader, kUptimeHeader,
                                                  kHeapFreeHeader, kHeapMaxblockHeader,
                                                  kHeapMinfreeHeader,
                                                  kResetReasonHeader, kSpillCountHeader,
                                                  kRamQueuedHeader, nullptr};
static const char* kExtraRequestHeaderValues[] = {kFwVersion, sUptimeBuf,
                                                   sHeapFreeBuf, sHeapMaxblockBuf,
                                                   sHeapMinfreeBuf,
                                                   sResetReasonBuf, sSpillCountBuf,
                                                   sRamQueuedBuf};

// RTC memory（WDTパニック等のソフトリセットでは消えず、電源断でのみ消える）に
// 「gUploader->pump()呼び出し直前の状態」を記録しておく診断用途。次回起動時に
// inFlightがtrueのまま残っていれば「前回はpump()の途中で終わった=送信で詰まって
// いた」と分かり、詰まっていた瞬間のheap/wifi/backlog状態ごとcoredump通知に
// 相乗りさせられる(docs/log/2026-09-15-device2-postbatch-tls-handshake-wdt.md)。
// pump()の内部(接続確立/TLSハンドシェイクの区別)はUploader(batch-uplink)側に
// あって外から見えないため、「pump()呼び出しの前後」という粒度に留まる。
struct RtcPumpTrace {
  uint32_t magic;
  bool inFlight;
  uint64_t startedUs;  // timesync::isSynced()なら絶対時刻[us]、未同期なら0
  uint32_t heapFreeBytes;
  uint32_t heapMaxblockBytes;
  int wifiStatus;
  uint32_t spillCount;
  uint32_t ramQueued;
};
static constexpr uint32_t kRtcPumpTraceMagic = 0x4e415a50;  // "NAZP"
RTC_NOINIT_ATTR RtcPumpTrace gRtcPumpTrace;
// 直近で生きていた壁時計。coredumpの「クラッシュ時刻」として次回起動時に読む。
struct RtcLastAlive {
  uint32_t magic;
  uint64_t us;
};
static constexpr uint32_t kRtcLastAliveMagic = 0x4e414c56;  // "NALV"
RTC_NOINIT_ATTR RtcLastAlive gRtcLastAlive;
// coredump本体を送る際の /coredump へのPOSTに乗せる追加ヘッダ名（値はsetup()で組む）。
static constexpr const char* kPumpTraceHeader = "X-Namz-Pump-Trace";

// spillも満杯なら最古のバッチから捨てる（無制限にRAMへ積み増してクラッシュするのを防ぐ）。
// gIdentity（NVS由来）が要るので静的初期化ではなくsetup()内で構築する。
static Uploader* gUploader = nullptr;

struct AlertMsg {
  uint64_t us;
  float intensity;
  float peak;
};

static QueueHandle_t gBatchQueue;  // Batch*
static QueueHandle_t gAlertQueue;  // AlertMsg

// --- Batchバッファの固定プール（docs/log/2026-08-10-batch-ram-pool.md）---
// namzwire::newBatch()(=Batchの内部malloc)を毎バッチ回すと、RAMキューに積まれた
// Batch(約18KB、送信完了まで数十秒〜数分居座る)が一般ヒープの中でアドレスを
// 転々と変え、malloc(18032)がMALLOC_CAP_8BITの最大連続空きブロック不足で詰まる
// 事象を実機で確認した。TlsMemPoolでTLSの一時確保に対して行ったのと同じ対策
// （頻発する固定サイズ確保を専用プールへ隔離し、一般ヒープにその挙動をさせない）
// をBatchバッファにも適用する。batch-uplink v2.4.0で追加された、呼び出し側が
// 用意した領域を借りる版のBatchコンストラクタ(Batch.h、外部バッファ+解放
// コールバック)を使う。
//
// XXX: これで隔離できるのはBatch本体だけ。断片化しうるmalloc(18032)のもう一方、
// batch-uplink Uploader::pump()内のspill読み込み用バッファ(malloc(len)→POST→
// free()、こちらは`firmware/`側からは手が出せない)はまだ未対応のまま残っている。
// また実機確認できたのはspillが空の定常状態のみで、spillに未送信分が大量に
// 溜まった状態からの復旧局面（過去に実際に詰まった状況そのもの）はまだ未検証
// （docs/log/2026-08-10-batch-ram-pool.md）。「これで直った」と早合点しないこと。
//
// スロット数はkMaxRamBatchesちょうど（+1で組み立て中の1本ぶん）に抑える。
// 以前の並行セッションの試み(docs/log/2026-08-10-newbatch-buffer-pool-handoff.md
// 「続報3」)は「組み立て中1+gBatchQueue深さ4+kMaxRamBatches」の合計(当時7本
// =126448B)で確保し、実機でsamplingTaskの生成失敗によるパニック再起動ループを
// 踏んだ——isolatedなプローブ(pool_probe_main.cpp)での検証はDisplay/TFT_eSPIの
// フォント読み込み等、本番firmwareが食う分を見落としており、実機の余裕は
// 見た目より少なかった。今回はgBatchQueue分は数えず小さめに確保し、キュー内
// 滞留ぶんは素朴なmalloc版へのフォールバックに任せる（安全側）。
static constexpr size_t kBatchRecordBytes =
#ifdef NAMZ_SENSOR_ADXL355
    3 * sizeof(int32_t);
#else
    3 * sizeof(int16_t);
#endif
static constexpr size_t kBatchBufferBytes =
    kWireHeaderSize + kBatchSamples * kBatchRecordBytes + namzwire::kMaxTrailerBytes;
static constexpr size_t kBatchPoolSlots = kMaxRamBatches + 1;

static uint8_t* sBatchPool = nullptr;  // malloc(kBatchPoolSlots * kBatchBufferBytes)
static QueueHandle_t gBufferPool;      // uint8_t*（sBatchPoolの各スロット先頭を積む）

static void releaseBatchBufferToPool(void* ctx, uint8_t* buf) {
  QueueHandle_t pool = static_cast<QueueHandle_t>(ctx);
  xQueueSendToBack(pool, &buf, 0);
}

// namzwire::newBatch()相当だが、プールから借りる版。プールが尽きた場合は
// nullptrを返す。呼び出し側(samplingTask)の既存の「メモリ不足なら次サンプルで
// 再挑戦」経路にそのまま乗せるためで、素朴なmalloc版へは逃げない——
// 2026-08-11、実機でこのフォールバックが一般ヒープ(MALLOC_CAP_8BIT)を
// 破壊しDNS解決まで巻き添えにする事象を確認した
// （docs/log/2026-08-11-batch-pool-fallback-heap-corruption.md）。
// この機体は8bit側の最大連続ブロックが17396バイト前後で頭打ちになりやすく、
// フォールバックが要求する容量(18KB級)を恒常的に下回るため、フォールバック
// 自体もほぼ確実に失敗し続ける——「無駄な失敗mallocを繰り返しながら結局
// 同じサンプルを捨てる」だけで、ヒープを汚す分だけ今の素通しより害がある。
static Batch* newPooledBatch(uint32_t capacitySamples, uint8_t sampleFormat) {
  uint8_t* buf = nullptr;
  if (!gBufferPool || xQueueReceive(gBufferPool, &buf, 0) != pdTRUE) {
    return nullptr;
  }
  return new Batch(buf, kBatchBufferBytes, capacitySamples,
                   namzwire::sampleBytes(sampleFormat), kWireHeaderSize,
                   namzwire::kMaxTrailerBytes, releaseBatchBufferToPool, gBufferPool);
}

// setup()の先頭、Display/SPI/センサ初期化(TFT_eSPIのフォント読み込み等でヒープを
// 消費する)より前、起動直後の最も断片化していない時点で呼ぶこと。malloc失敗時は
// sBatchPool=nullptrのまま返り、newPooledBatch()は自動的に素朴なmalloc版へ
// フォールバックする（クラッシュしない、pooling効果が無くなるだけ）。
static void setupBatchPool() {
  sBatchPool = static_cast<uint8_t*>(malloc(kBatchPoolSlots * kBatchBufferBytes));
  if (!sBatchPool) {
    Serial.printf(
        "[pool] batch buffer pool malloc failed (%u slots x %u B), pooling disabled\n",
        (unsigned)kBatchPoolSlots, (unsigned)kBatchBufferBytes);
    return;
  }
  gBufferPool = xQueueCreate(kBatchPoolSlots, sizeof(uint8_t*));
  for (size_t i = 0; i < kBatchPoolSlots; ++i) {
    uint8_t* slot = sBatchPool + i * kBatchBufferBytes;
    xQueueSendToBack(gBufferPool, &slot, 0);
  }
  Serial.printf(
      "[pool] batch buffer pool: %u slots x %u B = %u B free_heap=%u maxblock_8bit=%u\n",
      (unsigned)kBatchPoolSlots, (unsigned)kBatchBufferBytes,
      (unsigned)(kBatchPoolSlots * kBatchBufferBytes), (unsigned)ESP.getFreeHeap(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}
#endif

// Shindoの配列(約30KB)は、8bitヒープに使えず余っているIRAMの32bitヒープへ置く（#285）。
// MALLOC_CAP_32BITはIRAMが足りないとDRAMから確保するので、置き場所を確かめて止める。
static uint32_t* allocIramWords(size_t count, const char* what) {
  void* p = heap_caps_malloc(count * sizeof(uint32_t), MALLOC_CAP_32BIT);
  if (!esp_ptr_in_iram(p)) {
    Serial.printf("[shindo] %s (%u B) not in IRAM: %p, largest 32bit block=%u\n", what,
                  (unsigned)(count * sizeof(uint32_t)), p,
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_32BIT));
    Serial.flush();
    abort();
  }
  return static_cast<uint32_t*>(p);
}

static void setupShindo() {
  uint32_t* hist = allocIramWords(Shindo::kHistWords, "hist");
  uint32_t* composite = allocIramWords(Shindo::kCompositeWords, "composite");
  gShindo = new Shindo(hist, composite);
  Serial.printf("[shindo] arrays in IRAM: hist=%p composite=%p\n", hist, composite);
}

static TaskHandle_t gSamplingTask;
static esp_timer_handle_t gSampleTimer;

// --- 100Hz タイマー: 測定タスクを起こす ---
static void IRAM_ATTR onSampleTimer(void*) {
  vTaskNotifyGiveFromISR(gSamplingTask, nullptr);
}

// --- 測定タスク（Core1）---
static void samplingTask(void*) {
  esp_task_wdt_add(nullptr);

  Batch* cur = nullptr;
  int sinceIntensity = 0;
  float holdSeconds = 0.0f;
  float cooldown = 0.0f;
  // 組み立て中のバッチの期間に評価した震度の最大。NaNは未評価。
  float batchIntensityMax = NAN;

  // XXX(2026-08-10 診断用・恒久化するなら整理すること): newBatch()詰まり検知。
  // 実機でRAMキューにバッチが溜まった状態から新しいバッチが二度と完成しない
  // 現象を観測した(docs/log/2026-08-10-ota-tls-pool-race.md周辺の追加調査、
  // internetを断って再現)。「メモリ不足なら次サンプルで再挑戦」の分岐は
  // 仕様上ログを出さないため、詰まっても外から気付けなかった。
  uint32_t sBatchAllocFailCount = 0;
  uint32_t sBatchAllocLastLogMs = 0;

  // 読んだ時刻で10msの箱に振り分けて平均する（#289）。2秒未満の停止は直前の値で埋め、
  // 時刻の格子を保つ。lambda/common/store.py の BATCH_GAP_TOLERANCE_US 未満の隙間は
  // 読む側で詰められるので、そこまでは埋めておかないと時刻がずれる。
  BoxAverager box(kSamplePeriodUs, 2 * kSampleRateHz);
#ifndef NAMZ_SENSOR_TEST
  uint32_t batchReads = 0;
  uint32_t batchFilled = 0;

  auto shipBatch = [&]() {
    if (!std::isnan(batchIntensityMax)) {
      int16_t i10 = static_cast<int16_t>(std::lround(batchIntensityMax * 10.0f));
      namzwire::addTrailer(*cur, kTrailerIntensityMax, &i10, sizeof(i10));
    }
    batchIntensityMax = NAN;
    Serial.printf("[sampling] batch: samples=%u reads=%u filled=%u\n",
                  (unsigned)cur->recordCount(), (unsigned)batchReads, (unsigned)batchFilled);
    batchReads = 0;
    batchFilled = 0;
    // ヘッダはここで書く。sample_count が確定するのが「積み終えた後」だから。
    // Batch はワイヤ形式を知らないので、この一手だけがNAMZ形式を作っている。
    namzwire::fillHeader(*cur, gSensor.sensorType(), gSensor.scaleMgPerLsb(),
                         kSampleRateHz, gIdentity.deviceId);
    if (xQueueSend(gBatchQueue, &cur, 0) != pdTRUE) {
      // 送信タスクが詰まっている: uploaderに直接渡す代わりに破棄回避のため待たない。
      // batchQueueは十分な深さを持たせている前提。溢れたら最古を諦める。
      // XXX(2026-08-10 診断用・恒久化するなら整理すること): この経路は
      // Uploaderへ一度も渡らないままバッチを握りつぶすため、droppedCount()
      // にもカウントされずログも一切無い、完全にサイレントな喪失経路だった。
      // newBatch stuck診断と同じ調査(internetを断って再現)の一環で、
      // 実際に踏まれているか確認するためログを足す。
      Serial.printf(
          "[sampling] gBatchQueue full, dropping oldest queued batch "
          "(uploaderTask stuck too long?)\n");
      Batch* dropped = nullptr;
      if (xQueueReceive(gBatchQueue, &dropped, 0) == pdTRUE) delete dropped;
      xQueueSend(gBatchQueue, &cur, 0);
    }
    cur = nullptr;
  };
#endif

  auto onSample = [&](const BoxAverager::Output& o) {
    AccelSample raw{o.x, o.y, o.z};
    // 箱の終端の壁時計。箱が閉じたことは次の箱の最初の読みで知るので、その分さかのぼる。
    uint64_t ts = timesync::nowUs() - static_cast<uint64_t>(esp_timer_get_time() - o.endUs);

#ifdef NAMZ_SENSOR_TEST
    // Phase1: 平均後の100Hzサンプル(LSB)を出す
    Serial.printf("%llu,%d,%d,%d\n", (unsigned long long)ts,
                  (int)raw.x, (int)raw.y, (int)raw.z);
    return;
#else
    // NTP同期前はタイムスタンプが無効(1970年)になるのでサンプルを捨てる。
    // 起動直後の数秒ぶんを失うだけで、24/365運用では無視できる。
    if (!timesync::isSynced()) return;

    // --- バッチ蓄積 ---
    if (cur == nullptr) {
      cur = newPooledBatch(kBatchSamples, gSensor.sampleFormat());
      // nullptr: プール枯渇。非nullでもvalid()==false: プール外の異常
      // （現状は起こらないはずだが、newPooledBatch()の契約上ここも見ておく）。
      // どちらも同じ「メモリ不足: 次サンプルで再挑戦」経路に落とす。
      if (!cur || !cur->valid()) {
        delete cur;
        cur = nullptr;
        ++sBatchAllocFailCount;
        uint32_t nowMs = millis();
        if (nowMs - sBatchAllocLastLogMs >= 1000) {
          sBatchAllocLastLogMs = nowMs;
          Serial.printf(
              "[sampling] newBatch stuck: %u consecutive fails, heap_free=%u "
              "maxblock_8bit=%u\n",
              (unsigned)sBatchAllocFailCount, (unsigned)ESP.getFreeHeap(),
              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        }
      } else {
        sBatchAllocFailCount = 0;  // 回復したので次の詰まりに備えてリセット
        cur->begin(ts);
        // 温度はバッチ先頭の1点だけ載せる。架台の熱ドリフトは分〜時間の時定数で
        // 動くので、30秒に1点あれば傾きは追える。
        uint16_t temp = 0;
        if (gSensor.readTemperatureRaw(temp)) {
          namzwire::addTrailer(*cur, kTrailerSensorTemp, &temp, sizeof(temp));
        }
      }
    }
    if (cur) {
      namzwire::addSample(*cur, raw.x, raw.y, raw.z);
      if (cur->isFull()) shipBatch();
    }

    // --- リアルタイム震度 & 検知 ---
    float gx = lsbToGal(raw.x, gSensor.scaleMgPerLsb());
    float gy = lsbToGal(raw.y, gSensor.scaleMgPerLsb());
    float gz = lsbToGal(raw.z, gSensor.scaleMgPerLsb());
    float comp = gShindo->push(gx, gy, gz);

    // 瞬時の揺れ判定と表示用ピーク（減衰エンベロープ）
    if (comp >= kDispActiveGal) gLastShakeMs = millis();
    gDispPeakGal = comp > gDispPeakGal ? comp : gDispPeakGal * 0.99f;

    const float dt = 1.0f / kSampleRateHz;
    if (cooldown > 0) cooldown -= dt;

    if (++sinceIntensity >= kSampleRateHz / 4) {  // 0.25秒ごと
      sinceIntensity = 0;
      float intensity = gShindo->currentIntensity();
      gDispIntensity = intensity;  // 表示用に共有
      if (gShindo->hasIntensity() &&
          (std::isnan(batchIntensityMax) || intensity > batchIntensityMax)) {
        batchIntensityMax = intensity;
      }
      if (intensity >= kAlertIntensity) {
        holdSeconds += 0.25f;
        if (holdSeconds >= kAlertHoldSeconds && cooldown <= 0) {
          AlertMsg m{ts, intensity, gShindo->lastComposite()};
          xQueueSend(gAlertQueue, &m, 0);
          cooldown = kAlertCooldownSeconds;
        }
      } else {
        holdSeconds = 0.0f;
      }
    }
#endif
  };

  for (;;) {
    // タイマー通知待ち（読み周期 = 出力周期/kOversample）
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    esp_task_wdt_reset();

    AccelSample rd;
    if (!gSensor.read(rd)) continue;
    box.push(esp_timer_get_time(), rd.x, rd.y, rd.z, [&](const BoxAverager::Output& o) {
#ifndef NAMZ_SENSOR_TEST
      // 格子が途切れたら、途切れる前のサンプルだけでバッチを閉じる。
      if (o.gapBefore && cur) shipBatch();
      if (o.filled) {
        ++batchFilled;
      } else {
        batchReads += o.reads;
      }
#endif
      onSample(o);
    });
  }
}

#ifndef NAMZ_SENSOR_TEST
static void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  // 再接続はこの関数(WiFi.status()を見てループから呼び直す)が一手に引き受ける。
  // フレームワーク組み込みのauto-reconnectを有効なままにすると、こちらの
  // WiFi.begin()呼び直しと競合し、arduino-esp32 3.x系では
  // "sta is connecting, cannot set config"で再接続不能になったまま固まる
  // （docs/log/2026-09-01-pioarduino-arduino3-poc.md）。
  WiFi.setAutoReconnect(false);
  WiFi.begin(gIdentity.wifiSsid.c_str(), gIdentity.wifiPass.c_str());
  Serial.print("[wifi] connecting");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(250);
    // 最大20秒ブロックするので、ウォッチドッグ(10秒)に登録済みのタスクから
    // 呼ばれると待っているだけで panic する。未登録タスクから呼ばれた場合は
    // ESP_ERR_NOT_FOUND が返るだけで無害。
    esp_task_wdt_reset();
    Serial.print('.');
  }
  Serial.printf("\n[wifi] %s\n",
                WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "FAILED");
#ifdef NAMZ_DNS_CHECKPOINT_ENABLED
  // NamazuHaUrokoGaNai診断: DHCPが配ったDNSサーバがconnectWifi()直後の時点で
  // 何になっているかを見る(docs/log/2026-09-01-pioarduino-arduino3-poc.md、
  // hostByName()失敗時にdns0=dns1=8.8.4.4という期待値とズレた値が出た件の切り分け)。
  // 普段は無効、ビルドフラグ-DNAMZ_DNS_CHECKPOINT_ENABLED=1で有効化する。
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[namz-dns] connectWifi() done: dns0=%s dns1=%s\n",
                  WiFi.dnsIP(0).toString().c_str(), WiFi.dnsIP(1).toString().c_str());
  }
#endif
}

// --- OTA更新の安全な停止・再開（docs/ota.md）---
// フラッシュ書き込み中はキャッシュが無効になり両コアの命令フェッチが止まるため、
// 100Hzの測定タイマーは転送中に確実に取りこぼす。転送開始時点で一旦止め、RAMキュー
// のバッチはLittleFSへ退避してから焼く（電源断・パニックでも失わないようにする）。
static void pauseSamplingForOta() {
  Serial.println("[ota] start: pausing sampling, flushing queue to spill");
  gOtaInProgress = true;  // loop()に震度画面から更新中画面への切り替えを伝える
  esp_timer_stop(gSampleTimer);
  // タイマーを止めるとsamplingTaskへの通知も止まり、自分でesp_task_wdt_reset()を
  // 呼べなくなる。転送が終わる（成功時は再起動、失敗時はresumeSamplingで再開）まで
  // ウォッチドッグの監視対象から一時的に外す。
  esp_task_wdt_delete(gSamplingTask);
  // gBatchQueueは通常batchDrainTaskが即座に吸い出すので既に空のはずだが、
  // ここでも明示的に空にしておく（enqueue()はmutexで守られているので
  // batchDrainTaskと同時に呼んでも安全。上のESP.restart()前と同じ保険）。
  Batch* b = nullptr;
  while (xQueueReceive(gBatchQueue, &b, 0) == pdTRUE) gUploader->enqueue(b);
  size_t flushed = gUploader->flushToSpill();
  Serial.printf("[ota] flushed %u batch(es) to spill\n", (unsigned)flushed);
  // ingest向けの使い回し接続を閉じてからOTA取得へ進む。開けたままだと、
  // これから張るOTA先(CloudFront)向けの新規TLS接続と2本同時に生きてしまい、
  // TlsMemPool(単一TLS接続前提でサイズを見積もった固定プール)を超えうる
  // （batch-uplink v2.9.0でUploader::closeConnection()を公開して対応）。
  gUploader->closeConnection();
}

// 成功時はESP.restart()するのでここは通らない。失敗時は測定を止めたままに
// しないよう再開する。
static void resumeSamplingAfterOtaFailure(const char* reason) {
  Serial.printf("[ota] %s: resuming sampling\n", reason);
  esp_task_wdt_add(gSamplingTask);
  esp_timer_start_periodic(gSampleTimer, kReadPeriodUs);
  gOtaInProgress = false;  // 失敗して測定を再開したので震度画面に戻す
}

// --- OTA更新の待ち受け（HTTPS pull、外出先からの更新・無人運用向け。docs/ota.md §2）---
// 手元から tools/request_ota.py で許可したバージョンを、リモート再起動要求と同じ
// 経路（バッチ送信レスポンスへの便乗、X-Namz-Ota-Version）で知る。再起動要求と
// 違い「消費しない」——ターゲットは「あるべき状態」なので、デバイスが実際にその
// バージョンで起動するまで照合し続けてよい。取得・書き込み失敗時の自然な
// リトライにもなる。ヘッダは gUploader->lastResponseHeaderValue() 経由で読む
// （batch-uplink v1.5.0 で複数ヘッダ監視に対応した）。

// firmware/certs/amazon_root_ca1.pem を platformio.ini の board_build.embed_txtfiles
// でリンクしたバイナリの先頭/終端（config.h参照）。
extern const uint8_t amazon_root_ca1_pem_start[] asm("_binary_certs_amazon_root_ca1_pem_start");
extern const uint8_t amazon_root_ca1_pem_end[] asm("_binary_certs_amazon_root_ca1_pem_end");

// OTA本体を取得して書き込む。安全停止(pauseSamplingForOta)は呼び出し側の責務。
// 成功時はtrueを返す（呼び出し側がESP.restart()する）。失敗時はfalseを返す
// （呼び出し側がresumeSamplingAfterOtaFailureを呼ぶ）。
//
// TLS検証の経緯（実機で2段階の失敗を踏んでいる。docs/ota.md §2）:
// 1. ESP-IDFの低レベルAPI(esp_https_ota_begin/perform/finish +
//    esp_http_client_config_t.crt_bundle_attach)で試したが、device2実機で
//    "Failed to attach bundle" のままTLSハンドシェイクが常に失敗した。
// 2. Arduino-ESP32の`HTTPUpdate`（`WiFiClientSecure`+`HTTPClient`経由）に
//    切り替えたが、`setInsecure()`を呼ばない既定CAバンドル検証も同じ理由で
//    失敗した（"start_ssl_client: -1"）——PlatformIO Arduinoフレームワークの
//    ビルドでは、既定CAバンドルの実体を生成するesp-idf側のcmakeステップが
//    走らず、空のままリンクされていると見られる。
// 結論として、`namazu.dark-kuins.net`実機で証明書チェーンを確認
// (`openssl s_client -showcerts`)し、ルートCA(Amazon Root CA 1)を1本だけ
// `setCACert()`で明示指定する方式にした。これはUploaderの`setInsecure()`
// より厳格（正規のTLS検証）。
static bool performPullOta(const String& targetVersion) {
  char url[256];
  snprintf(url, sizeof(url), "%s/ota/%s/%s.bin", gIdentity.otaBaseUrl.c_str(), kOtaEnv,
           targetVersion.c_str());
  Serial.printf("[ota-pull] fetching %s\n", url);

  WiFiClientSecure client;
  client.setCACert(reinterpret_cast<const char*>(amazon_root_ca1_pem_start));
  // 既定120秒のままだとハンドシェイク中にWDT(20秒)が先に発火する
  // (docs/log/2026-08-31-device2-ota-pull-wdt-panic.md)。Uploaderと同じ4秒。
  client.setHandshakeTimeout(4);

  String err;
  if (!pullota::fetchAndWrite(client, url, err)) {
    Serial.printf("[ota-pull] failed: %s\n", err.c_str());
    return false;
  }
  Serial.println("[ota-pull] write OK, restarting");
  Serial.flush();
  return true;
}

// 失敗後に間を置かず取得を再試行すると、ヘッダ値は次の成功バッチPOSTまで
// 更新されないため（Uploaderがキャッシュする値なので）、この関数はuploaderTask
// のループで毎回呼ばれ続ける。バックオフ無しだと1周(50ms+ネットワーク待ち)ごとに
// 取得を試み、測定タイマーが止まったまま(pauseSamplingForOta中)になり続けて
// 実測が止まる（実機で踏んだ。docs/ota.md §2）。
static constexpr int64_t kOtaRetryBackoffUs = 60LL * 1000000LL;  // 1分

// バージョン不一致を見つけたら、安全停止→取得→(成功なら再起動/失敗なら復旧)まで
// 一息に行う。uploaderTaskのループでバッチ送信レスポンスを見た時に呼ぶ。
//
// 時刻源は esp_timer_get_time()（int64 us、事実上折り返さない）。以前は millis()
// （uint32 ms、約49.7日で折り返す）で「加算した期限」と「今」を直接比較しており、
// 49.7日境界をまたぐ最大60秒の窓でバックオフが早期満了と誤判定されうるバグが
// あった（稼働時間トレイラーの調査の副産物。docs/uptime.md §5）。
static void checkAndPerformPullOta(const String& target) {
  static int64_t sNextAttemptUs = 0;
  if (target.length() == 0 || target == kFwVersion) return;
  int64_t now = esp_timer_get_time();
  if (now < sNextAttemptUs) return;  // 直近の失敗からバックオフ中
  Serial.printf("[ota-pull] update available: %s -> %s\n", kFwVersion, target.c_str());
  pauseSamplingForOta();
  if (performPullOta(target)) {
    esp_task_wdt_reset();
    delay(200);
    ESP.restart();
  } else {
    resumeSamplingAfterOtaFailure("pull failed");
    sNextAttemptUs = now + kOtaRetryBackoffUs;
  }
}

// --- 吸い出しタスク（Core0）---
// gBatchQueue(深さ4、drop-oldest)からUploaderへ渡すだけの薄いタスク。送信タスクと
// 分けている理由はCPU競合の解消ではなく、送信タスクがWiFi再接続・TLSハンドシェイクで
// 長時間ブロックする間もこちらは動き続けられるようにするため——分割前は同じループの
// 中に直列で書かれていたため、送信側の1行が長時間ブロックすると後ろの吸い出し処理に
// プログラムカウンタが物理的に到達できず、その間gBatchQueueが溢れてUploaderに届く
// 前にデータが失われ続けた（2026-08-07 device1で実測70分間、docs/design.md参照）。
// portMAX_DELAYでブロック待ちする間はCPUを使わないので、常時稼働でも実害はない。
// task watchdogには登録しない——このタスクは「新しいバッチが来るまで待つ」のが
// 正常状態で、OTA中(サンプリング停止)等でいくらでも長く無応答になりうるため、
// 待機自体をハング扱いされると困る。Uploader::enqueue()自体はmutexで守られており
// 送信タスク側のpump()/flushToSpill()と安全に並行できる（batch-uplink側の変更、
// docs/log/2026-08-11-uploader-task-split-design.md）。
// enqueue()直後にflushToSpill()を毎回呼び、RAMキューに積んだ端から即座に
// LittleFSへ退避する（常時spill化）。組み立て完了〜送信成功までRAM上にしか
// 無い区間をほぼ無くし、WDTパニック等の瞬時再起動でその区間のバッチが消える
// 窓を塞ぐのが狙い（docs/log/2026-08-30-esp32-hidden-features-survey.mdの
// RTC memory検討から派生）。docs/design.md「送信の信頼性」の検討済み案一覧に
// 「常時spill化」は一度保留と記録されているが、あれは別問題（2026-08-07の
// 70分ブロッキング、既にタイムアウト予算で対処済み）への対症療法として
// 見送られたもので、瞬時パニックでのRAM損失はタイムアウト予算では塞げない
// 別の窓。健全時に常時LittleFS I/Oが乗るコストは変わらず残る——採用未確定な
// ため既定では無効にし、build_flags の NAMZ_ALWAYS_SPILL で切り替える（専用env
// ではなく環境変数トグル、`NAMZ_ALWAYS_SPILL=1 pio run -e esp32dev`。理由は
// firmware/flags_from_env.py、docs/log/2026-09-07-always-spill-env-var-toggle.md）。
// flushToSpill()はファイルI/Oのみでネットワークを触らないため、このタスクを
// 分けた本来の目的（送信タスクのブロックに巻き込まれない）は損なわない。
static void batchDrainTask(void*) {
  for (;;) {
    Batch* b = nullptr;
    if (xQueueReceive(gBatchQueue, &b, portMAX_DELAY) == pdTRUE) {
      gUploader->enqueue(b);
#ifdef NAMZ_ALWAYS_SPILL
      gUploader->flushToSpill();
#endif
    }
  }
}

// --- 送信タスク（Core0）---
static void uploaderTask(void*) {
  esp_task_wdt_add(nullptr);
  uint32_t lastResync = 0;
  bool restartRequested = false;  // サーバからのリモート再起動要求（docs/remote_restart.md）

  // このタスクは1周の中でネットワーク待ちを何度もする。DNS解決だけで最大15秒
  // ブロックしうる(上のwatchdog設定コメント参照)ため、ウォッチドッグは20秒に
  // 上げてある（実機で10秒時代にpanic再起動を確認した）。それでも単発の呼び出しが
  // 積み重なれば超えうるので、タスクはハングしておらずソケットを待っているだけと
  // 分かっている前提で、ブロックしうる呼び出しの前後に明示的に餌をやる。ここを
  // 削ると回線が詰まった時に限って再起動する。
  //
  // gBatchQueueの吸い出しはbatchDrainTaskの専任（上記コメント参照）。ここでは
  // 触らない——このタスクが長時間ブロックしても、吸い出しは止まらない。
  for (;;) {
    esp_task_wdt_reset();
    if (timesync::isSynced()) {
      gRtcLastAlive.magic = kRtcLastAliveMagic;
      gRtcLastAlive.us = timesync::nowUs();
    }

    // WiFi再接続
    if (WiFi.status() != WL_CONNECTED) {
      connectWifi();
      esp_task_wdt_reset();
    }
    // NTP再同期（間接: SNTPが自動pollするので明示不要だが接続回復時に備え）
    if (millis() - lastResync > kNtpResyncSeconds * 1000UL) {
      lastResync = millis();
    }

    // alertQueue -> 即時送信
    AlertMsg m;
    while (xQueueReceive(gAlertQueue, &m, 0) == pdTRUE) {
      // 速報の本文は地震計固有なのでここで組む（Uploader は運びかたしか知らない）。
      char json[256];
      int n = snprintf(json, sizeof(json),
                       "{\"device_id\":%u,\"detected_at_us\":%llu,"
                       "\"realtime_intensity\":%.2f,\"peak_gal\":%.3f,"
                       "\"kind\":\"device_prompt\"}",
                       (unsigned)gIdentity.deviceId, (unsigned long long)m.us,
                       m.intensity, m.peak);
      bool ok = gUploader->sendAlert(json, n);
      esp_task_wdt_reset();
      Serial.printf("[alert] I=%.1f peak=%.2fgal sent=%d\n", m.intensity, m.peak, ok);
    }

    // 送信直前に稼働時間・ヒープヘッダを更新（Uploaderは値をコピーせずポインタを
    // 保持するため、pump()がPOSTする直前の値を確実に使わせるにはこの位置で書く
    // 必要がある）。
    snprintf(sUptimeBuf, sizeof(sUptimeBuf), "%lld", (long long)esp_timer_get_time());
    snprintf(sHeapFreeBuf, sizeof(sHeapFreeBuf), "%u", (unsigned)ESP.getFreeHeap());
    snprintf(sHeapMaxblockBuf, sizeof(sHeapMaxblockBuf), "%u", (unsigned)ESP.getMaxAllocHeap());
    snprintf(sHeapMinfreeBuf, sizeof(sHeapMinfreeBuf), "%u", (unsigned)ESP.getMinFreeHeap());
    snprintf(sSpillCountBuf, sizeof(sSpillCountBuf), "%u", (unsigned)gUploader->spillCount());
    snprintf(sRamQueuedBuf, sizeof(sRamQueuedBuf), "%u", (unsigned)gUploader->ramQueued());
    gRtcPumpTrace.magic = kRtcPumpTraceMagic;
    gRtcPumpTrace.inFlight = true;
    gRtcPumpTrace.startedUs = timesync::isSynced() ? timesync::nowUs() : 0;
    gRtcPumpTrace.heapFreeBytes = (uint32_t)ESP.getFreeHeap();
    gRtcPumpTrace.heapMaxblockBytes = (uint32_t)ESP.getMaxAllocHeap();
    gRtcPumpTrace.wifiStatus = (int)WiFi.status();
    gRtcPumpTrace.spillCount = (uint32_t)gUploader->spillCount();
    gRtcPumpTrace.ramQueued = (uint32_t)gUploader->ramQueued();
    gUploader->pump();
    gRtcPumpTrace.inFlight = false;
    esp_task_wdt_reset();
#ifdef NAMZ_TLS_ALLOC_PROBE
    tlsallocprobe::printIfChanged();
#endif

    // バックログ年齢の表示用値をここ(Core0)で計算してpublishする。
    // loop()(Core1)から直接呼ぶとLittleFSへ別コアから同時アクセスすることになり
    // 実機でパニックを踏んだ(上のgBacklogAgeS宣言のコメント参照)。
    {
      uint64_t oldestUs;
      uint32_t backlogAgeS = 0;
      if ((gUploader->spillCount() + gUploader->ramQueued()) > 0 && timesync::isSynced() &&
          gUploader->oldestQueuedStartUs(oldestUs)) {
        uint64_t nowUs = timesync::nowUs();
        backlogAgeS = nowUs > oldestUs ? (uint32_t)((nowUs - oldestUs) / 1000000ULL) : 0;
      }
      gBacklogAgeS = backlogAgeS;
    }

    // リモート再起動要求: バッチ送信のレスポンスヘッダで気づいたら、RAMキューを
    // LittleFSへ退避してからすぐ再起動する（OTAのotaOnStartと同じ安全策。
    // 通信を待たないので数秒で落とせる）。退避済みデータはUploaderの不変条件
    // 「2xxが返るまで捨てない」どおり、再起動後の通常のバックフィルで送信が続く。
    if (!restartRequested && gUploader->lastResponseHeaderValue(kRestartHeader) == "1") {
      restartRequested = true;
      Serial.println("[uploader] restart requested by server, flushing queue to spill");
    }
    // 緊急手動再起動（ボタン長押し。docs/log/2026-08-08-emergency-reboot-button.md）。
    // 確認画面に入った時点(gManualRebootArmed)で先回り退避を始め、閾値を超えて
    // 押し続けた確定(gManualRebootConfirmed)でrestartRequestedに合流させる。
    // リモート再起動と同じ「2xxが返るまで捨てない」不変条件のまま安全に再起動する。
    if (!restartRequested && gManualRebootArmed) {
      gUploader->flushToSpill();
    }
    if (!restartRequested && gManualRebootConfirmed) {
      restartRequested = true;
      Serial.println("[uploader] manual reboot confirmed via button hold, flushing queue to spill");
    }
    if (restartRequested) {
      // gBatchQueueは通常batchDrainTaskが即座に吸い出すので既に空のはずだが、
      // 再起動直前の保険として明示的にも空にしておく（enqueue()はmutexで守られて
      // いるのでbatchDrainTaskと同時に呼んでも安全）。
      Batch* b = nullptr;
      while (xQueueReceive(gBatchQueue, &b, 0) == pdTRUE) gUploader->enqueue(b);
      gUploader->flushToSpill();
      if (gUploader->ramQueued() == 0) {
        Serial.println("[uploader] queue flushed to spill, restarting now");
        Serial.flush();
        esp_task_wdt_reset();
        delay(200);
        ESP.restart();
      }
    }

    // pull型OTA更新の確認（docs/ota.md §2）。同じバッチ送信レスポンスヘッダで
    // 気づく。不一致なら取得〜書き込みまで一息に行い、完了までここでブロック
    // する（performPullOta内でWDTを養う）。
    checkAndPerformPullOta(gUploader->lastResponseHeaderValue(kOtaVersionHeader));

    delay(50);
  }
}
#endif

// NamazuHaUrokoGaNai診断: setup()の要所でヒープ断片化状況を打点する
// (docs/log/2026-09-01-pioarduino-arduino3-poc.md、maxblock_8bit崩壊の犯人捜しで
// 導入)。普段は無効(何もしない)、ビルドフラグ-DNAMZ_HEAP_CHECKPOINT_ENABLED=1で
// 有効化する。
#ifdef NAMZ_HEAP_CHECKPOINT_ENABLED
#define NAMZ_HEAP_CHECKPOINT(label)                                                     \
  Serial.printf("[namz-heap] %-24s free=%u maxblock_8bit=%u\n", label,                  \
                (unsigned)ESP.getFreeHeap(),                                            \
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT))
#else
#define NAMZ_HEAP_CHECKPOINT(label) ((void)0)
#endif

void setup() {
  Serial.begin(kSerialBaud);
  delay(200);
  Serial.printf("\n[boot] NamazuHaUrokoGaNai fw=%s env=%s\n", kFwVersion, kOtaEnv);
  NAMZ_HEAP_CHECKPOINT("setup start");
  // WiFi/Uploaderより前、mbedTLSが一度も呼ばれていないうちにフックする
  // （後から差し替えても、既にそれ以前の呼び出しで確保済みの分は追えない）。
  // mbedtls_platform_set_calloc_free()はグローバルフック1系統しか持てないため、
  // 計測プローブ(素通しラッパー)と本番プールは排他——プローブ有効時はプールを
  // 使わない(理由・設計はTlsMemPool.h参照)。
#ifdef NAMZ_TLS_ALLOC_PROBE
  tlsallocprobe::install();
#else
  tlsmempool::install();
#endif
  NAMZ_HEAP_CHECKPOINT("after tlsmempool");
#ifndef NAMZ_SENSOR_TEST
  // WiFi/identity未ロードでも動く、ネットワーク非依存のローカルflash操作のみ。
  // coredumpパーティションは単一image・次のパニックで上書きされる仕様なので、
  // 何よりも先にLittleFSへ退避してから空ける
  // (docs/log/2026-08-29-coredump-auto-upload-plan.md)。
  // 前回起動の最終生存時刻を取り出して即座に無効化する(今回の起動の値と混ぜない)。
  const uint64_t prevAliveUs = gRtcLastAlive.magic == kRtcLastAliveMagic ? gRtcLastAlive.us : 0;
  gRtcLastAlive.magic = 0;
  coredumpqueue::captureIfPresent(kCoredumpQueueDir, kMaxCoredumpFiles, prevAliveUs);

  // Display/SPI/センサ初期化(フォント読み込み等でヒープを消費する)より前、
  // 起動直後の最も断片化していない時点で確保する。理由はsetupBatchPool()の
  // コメント参照。
  setupBatchPool();
  NAMZ_HEAP_CHECKPOINT("after setupBatchPool");
  // resetReasonToString/sResetReasonBufはUploaderへ送るヘッダ用で、ネットワーク
  // 送信の無いsensortestビルドには存在しない（上のkExtraRequestHeaderNames等と
  // 同じ#ifndefで囲まれている）。
  snprintf(sResetReasonBuf, sizeof(sResetReasonBuf), "%s",
           resetReasonToString(esp_reset_reason()));
  Serial.printf("[boot] reset_reason=%s\n", sResetReasonBuf);
#endif

  setupShindo();
  NAMZ_HEAP_CHECKPOINT("after setupShindo");

  // デバイス識別情報・秘密・エンドポイントURLをNVSからロードする（docs/ota.md §2）。
  // 失敗時はdeviceId=0のまま返る。表示のIDだけはこの時点で使うが、実際に
  // 空のまま進めてよいかは下のガード（NAMZ_SENSOR_TEST以外）でチェックする。
  loadDeviceIdentity(gIdentity);
  gDisplay.begin(gIdentity.deviceId);
  pinMode(kPinButtonFlip, INPUT_PULLUP);

  gSpi.begin(kPinSck, kPinMiso, kPinMosi, kPinCsSensor);
  if (!gSensor.begin()) {
    Serial.printf("[sensor] %s not found! (ID mismatch)\n", kSensorName);
#ifdef NAMZ_SENSOR_LSM6DSO
    // 0x6C 以外なら型番違い（旧品 LSM6DS0 は 0x68）か配線不良。
    Serial.printf("[sensor] WHO_AM_I=0x%02X\n", gSensor.whoAmI());
#endif
  } else {
    Serial.printf("[sensor] %s ready\n", kSensorName);
  }

  // watchdog: 20秒。WDT APIは ESP-IDF のメジャーバージョンで異なる。
  //
  // 元は10秒だったが、`WiFi.hostByName()`(WiFiGeneric.cpp)内部のDNS解決待ちが
  // 最大15秒ブロックしうる(`waitStatusBits(WIFI_DNS_DONE_BIT, 15000)`、コメントに
  // "real internal timeout in lwip library is 14[s]"とある)と実機で確認した
  // （2026-08-09、docs/log/2026-08-09-device1-outage-reboot-loop-and-data-loss.md）。
  // このDNS待ちはHTTPClientの接続タイムアウト(5秒)にもUploaderのTLSハンドシェイク
  // タイムアウト(4秒、batch-uplink v2.2.0)にも守られていない別枠のブロッキングで、
  // コード側から制御できない。DNSキャッシュが切れて再解決が要る瞬間だけ10秒の
  // WDTより先に詰まりパニック再起動していた（パニックはflushToSpill()を経由
  // しないためRAM上のバッチを毎回失う）。DNS最悪ケース(15秒)に余裕を持って
  // 収まるよう20秒に上げる。
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t wdt = {.timeout_ms = 20000, .idle_core_mask = 0, .trigger_panic = true};
  esp_task_wdt_reconfigure(&wdt);
#else
  esp_task_wdt_init(20, true);  // 旧API: timeout[秒], panic
#endif

#ifndef NAMZ_SENSOR_TEST
  // WiFi/HMAC/送信先が空のまま進むと不定動作になる（未プロビジョニング）。
  // tools/provision_device.py provision-h --id N → pio run -e provision -t upload
  // を先にやれ（docs/ota.md §2）。
  if (gIdentity.deviceId == 0 || gIdentity.wifiSsid.length() == 0 ||
      gIdentity.hmacSecret.length() == 0 || gIdentity.ingestUrl.length() == 0) {
    for (;;) {
      Serial.println("[boot] device identity not provisioned in NVS. halting.");
      delay(5000);
    }
  }

  gBatchQueue = xQueueCreate(4, sizeof(Batch*));
  gAlertQueue = xQueueCreate(4, sizeof(AlertMsg));
  connectWifi();
  NAMZ_HEAP_CHECKPOINT("after connectWifi");
  timesync::begin(kNtpServer1, kNtpServer2,
                  static_cast<uint64_t>(kNtpStepThresholdSeconds) * 1000000ULL);
  NAMZ_HEAP_CHECKPOINT("after timesync::begin");

  // coredumpキューのアップロードは、Uploader/task起動より前のこの時点で行う。
  // main.cppがsetup()冒頭でinstallしたTlsMemPool(mbedTLS用固定プール)は
  // 「単一TLS接続前提」で見積もっており(OTAがgUploader->closeConnection()して
  // からCloudFrontへ張り直すのと同じ制約)、gUploader生成前ならcoredump送信用の
  // TLS接続だけが存在する状態を保てる。新しいtaskは作らず同期呼び出しにする
  // (docs/log/2026-08-29-coredump-auto-upload-plan.md)。WiFi接続に失敗していれば
  // 何もせず、次回起動での再試行に委ねる。
  // 前回起動でgUploader->pump()が戻らないまま終わった(=送信で詰まっていた)場合、
  // その時点の状態(RtcPumpTrace)をcoredump通知に相乗りさせるヘッダを組む。読んだら
  // 一度きりの報告とみなしてすぐinFlightを下ろす——このRTC値はLittleFSの退避と
  // 違いここでの送信に失敗しても再試行できないため、ベストエフォート
  // (docs/log/2026-09-15-device2-postbatch-tls-handshake-wdt.md)。
  static char sPumpTraceHeaderBuf[160];
  const char* pumpTraceHeaderValue = nullptr;
  if (gRtcPumpTrace.magic == kRtcPumpTraceMagic && gRtcPumpTrace.inFlight) {
    snprintf(sPumpTraceHeaderBuf, sizeof(sPumpTraceHeaderBuf),
             "started_us=%llu;heap_free=%u;heap_maxblock=%u;wifi=%d;spill=%u;ram_queued=%u",
             (unsigned long long)gRtcPumpTrace.startedUs, (unsigned)gRtcPumpTrace.heapFreeBytes,
             (unsigned)gRtcPumpTrace.heapMaxblockBytes, gRtcPumpTrace.wifiStatus,
             (unsigned)gRtcPumpTrace.spillCount, (unsigned)gRtcPumpTrace.ramQueued);
    pumpTraceHeaderValue = sPumpTraceHeaderBuf;
    gRtcPumpTrace.inFlight = false;
  }

  if (WiFi.status() == WL_CONNECTED) {
    coredumpqueue::drainToCloud(kCoredumpQueueDir, gIdentity.ingestUrl.c_str(),
                                gIdentity.hmacSecret.c_str(), gIdentity.deviceId, kFwVersion,
                                reinterpret_cast<const char*>(amazon_root_ca1_pem_start),
                                kCoredumpPerFileTimeoutMs, kCoredumpTotalBudgetMs,
                                kPumpTraceHeader, pumpTraceHeaderValue);
  }
  NAMZ_HEAP_CHECKPOINT("after coredump drain");

  // ingest/alert先はLambda Function URL直（*.lambda-url.ap-northeast-1.on.aws、
  // CloudFrontを介さない）。openssl s_clientで実機のチェーンを確認したところ
  // leaf -> Amazon RSA 2048 M01 -> Amazon Root CA 1 で、OTA用に埋め込み済みの
  // 同じルートCAで検証できる（ドメインは別だがどちらもAWS/ACM発行のため）。
  // maxSpillReadBytes: 退避ファイルは常にkBatchBufferBytes以下(Batchプールの
  // スロットサイズと同じ実体、docs/log/2026-08-10-ota-tls-pool-race.md)。
  // 都度malloc/freeによる断片化(TLS・Batchバッファに続く3つ目のmalloc(18032))
  // を避けるため固定バッファを使い回させる(batch-uplink v2.10.0)。
  // discardSpillOn400: 電源断等でLittleFSに0バイト/途中で切れた退避ファイルが
  // でき、それを送ろうとするとwire.parse()に通らずingestが常に400を返す実機
  // バグを踏んだ(docs/log/2026-08-11-spill-quarantine-on-400.md)。従来はpump()が
  // 成功時にしかremoveSpill()しないため同じファイルを永遠にリトライし続け、
  // それより新しい退避データがキュー全体で先へ進めなくなっていた。ingestが
  // 実際にHTTP 400を返した回だけ「もう二度と成功しない」とみなして即座に
  // 捨てる(batch-uplink v2.12.0)。
  gUploader = new Uploader(gIdentity.ingestUrl.c_str(), gIdentity.alertUrl.c_str(),
                           gIdentity.hmacSecret.c_str(), gIdentity.deviceId,
                           kMaxRamBatches, kSpillDir, /*dropOldestWhenFull=*/true,
                           kWatchedHeaders,
                           kExtraRequestHeaderNames, kExtraRequestHeaderValues,
                           reinterpret_cast<const char*>(amazon_root_ca1_pem_start),
                           kBatchBufferBytes, /*discardSpillOn400=*/true);
  gUploader->begin();
  NAMZ_HEAP_CHECKPOINT("after Uploader begin");

  // batchDrainTaskは送信タスクより優先度を上げておく——新しいバッチが来た瞬間に
  // 確実に先へ進めることを保証するため（送信タスクは大半ネットワーク待ちで
  // ブロックしているのでほぼ影響しないが、CPUを使う場面が万一あっても吸い出しを
  // 優先させたい）。スタックはTLS/HTTPClientを一切使わないので送信タスク(12288)
  // より小さくてよいが、LittleFSのspill書き込み(enqueue()がRAM満杯時に呼ぶ)分の
  // 余裕は見ておく。
  if (xTaskCreatePinnedToCore(batchDrainTask, "batchDrain", 4096, nullptr, 2, nullptr, 0) !=
      pdPASS) {
    for (;;) {
      Serial.println("[boot] BUG: batchDrainTask creation failed (heap exhausted?). halting.");
      delay(5000);
    }
  }

  if (xTaskCreatePinnedToCore(uploaderTask, "uploader", 12288, nullptr, 1, nullptr, 0) != pdPASS) {
    // 戻り値未チェックのままだと、失敗時に後続コードが不定ハンドルへ通知を送り
    // 分かりにくいアサートで落ちる（前例: docs/log/2026-08-10-batch-ram-pool.md）。
    for (;;) {
      Serial.println("[boot] BUG: uploaderTask creation failed (heap exhausted?). halting.");
      delay(5000);
    }
  }
#endif

  // バッチ1本のRAM量はセンサのサンプル幅で倍違う（int16 18KB / int32 36KB）。
  // kMaxRamBatches が実機のヒープに収まっているかを起動時に見えるようにしておく。
  Serial.printf("[mem] free heap %u maxblock %u, batch %u B x %u\n",
                ESP.getFreeHeap(), ESP.getMaxAllocHeap(),
                (unsigned)(kBatchSamples * (gSensor.sampleFormat() == 1 ? 12 : 6)),
                (unsigned)kMaxRamBatches);

  // 測定タスクは Core1 に高優先度で固定
  if (xTaskCreatePinnedToCore(samplingTask, "sampling", 8192, nullptr, 10, &gSamplingTask, 1) !=
      pdPASS) {
    // 戻り値未チェックのままだと、gSamplingTaskが不定のままonSampleTimer()の
    // vTaskNotifyGiveFromISR()が呼ばれ分かりにくいアサートで落ちる
    // （前例: docs/log/2026-08-10-newbatch-buffer-pool-handoff.md 続報3）。
    for (;;) {
      Serial.println("[boot] BUG: samplingTask creation failed (heap exhausted?). halting.");
      delay(5000);
    }
  }

  // 読み取りタイマー（1kHz = 出力100Hz × オーバーサンプル10）
  const esp_timer_create_args_t targs = {
      .callback = &onSampleTimer, .arg = nullptr,
      .dispatch_method = ESP_TIMER_TASK, .name = "sample", .skip_unhandled_events = true};
  esp_timer_create(&targs, &gSampleTimer);
  esp_timer_start_periodic(gSampleTimer, kReadPeriodUs);
}

void loop() {
  // 測定/送信はタスク側。loopはボタンとTFT表示だけ担う。
  static bool prevPressed = false;
  static uint32_t sessStart = 0;
  static bool active = false;
  static int tick = 0;

#ifdef NAMZ_PANIC_TEST_MS
  // coredump自動送信の実機動作確認用(docs/log/2026-08-30-
  // coredump-auto-upload-implementation-wrapup.md「未了」)。起動から
  // NAMZ_PANIC_TEST_MSミリ秒経過したら意図的にabort()し、ESP-IDFの
  // coredump-to-flashへ書かせる。予備基板専用のビルドフラグで、通常の
  // env(esp32dev/adxl355等)には効かない——本番機に混入させないこと。
  {
    static bool triggered = false;
    if (!triggered && millis() > (NAMZ_PANIC_TEST_MS)) {
      triggered = true;
      Serial.println("[panic-test] triggering deliberate abort() now");
      Serial.flush();
      abort();
    }
  }
#endif

#ifndef NAMZ_SENSOR_TEST
  // ボタン長押しでの緊急手動再起動（config.hのkRebootHoldConfirmMs/
  // kRebootHoldTriggerMs参照）。
  //
  // 画面反転は元の挙動どおり押した瞬間(press edge)に常に行う。離した瞬間
  // (release edge)を条件に入れると、離す瞬間の接点バウンスでrelease edgeが
  // 複数回検出され、反転が偶数回起きて相殺され「効かなくなる」不具合を実機で
  // 踏んだ（press edgeなら旧実装と同じで実績あり）。confirm閾値に達して
  // 確認画面(黄)へ入る時にもう一度toggleFlip()し、押し始めの反転を打ち消す
  // （今の画面を見たまま押し始めるため、押す前後で向きが変わって見えると
  // 分かりづらいと指摘を受けた。打ち消すまでの一瞬だけ反転して見えるのは許容）。
  //
  // 押し続けてconfirm閾値を超えたら確認画面に切り替え、その時点で
  // uploaderTask(Core0)へキューの先回り退避を指示する(gManualRebootArmed)。
  // さらにtrigger閾値まで押し続けたら実際の再起動を指示する
  // (gManualRebootConfirmed)。確認画面に入った後でも、trigger閾値に達する前に
  // 離せば即座にキャンセルして通常表示に戻す（既にflushしていても実害は無い）。
  static uint32_t pressStartMs = 0;
  static bool rebootArmed = false;  // 確認画面(黄)を出すべきか。離せば即falseに戻す
  bool pressed = digitalRead(kPinButtonFlip) == LOW;
  uint32_t nowMsButton = millis();
  uint32_t holdMs = 0;
  if (pressed && !prevPressed) {
    pressStartMs = nowMsButton;
    rebootArmed = false;
    gDisplay.toggleFlip();
  }
  if (pressed) {
    holdMs = nowMsButton - pressStartMs;
    if (!rebootArmed && holdMs >= kRebootHoldConfirmMs) {
      rebootArmed = true;
      gManualRebootArmed = true;
      // 押し始めのtoggleFlip()を打ち消し、確認画面(黄)は押す前の向きで出す
      // （押しっぱなしの画面を見ている最中に反転すると分かりづらいと指摘を受けた。
      // 打ち消すまでの一瞬だけ反転して見えるのは許容）。
      gDisplay.toggleFlip();
    }
    if (rebootArmed && holdMs >= kRebootHoldTriggerMs) {
      gManualRebootConfirmed = true;
    }
  }
  if (!pressed && prevPressed) {
    rebootArmed = false;  // 確認画面のまま離したらキャンセル、通常表示に戻す
  }
  prevPressed = pressed;
#else
  // ボタン押下エッジで画面反転
  bool pressed = digitalRead(kPinButtonFlip) == LOW;
  if (pressed && !prevPressed) gDisplay.toggleFlip();
  prevPressed = pressed;
#endif

  // 継続ステートの算出（瞬時の揺れベース）
  uint32_t now = millis();
  uint32_t sinceShake = now - gLastShakeMs;  // 最後に瞬時しきい値を超えてからの経過[ms]
  bool shakingNow = sinceShake < kShakeHangoverMs;
  if (shakingNow && !active) { active = true; sessStart = now; }
  if (active && sinceShake > kDispCloseSeconds * 1000UL) active = false;

  // 継続ステートを画面全体の背景色で表す（遠目でも判別できるように）。
  // idle=暗い紺 / closing=橙 / active=赤。文字色はDisplay側で背景から自動選択。
  // Stringではなく固定バッファ+snprintfにしているのは、ここが250msごとに回る
  // loop()のホットパスで、String同士の連結は都度ヒープを確保・解放するため
  // （このプロジェクトの他の頻更新値=sUptimeBuf等と同じ流儀。断片化調査の一環、
  // docs/log/2026-08-10-display-string-heap-churn.md参照）。
  char status[24];
  uint16_t bg;
  if (active && shakingNow) {
    snprintf(status, sizeof(status), "ACTIVE %lus", (unsigned long)((now - sessStart) / 1000));
    bg = TFT_RED;
  } else if (active) {
    uint32_t elapsed = sinceShake / 1000;
    uint32_t left = elapsed >= kDispCloseSeconds ? 0 : kDispCloseSeconds - elapsed;
    snprintf(status, sizeof(status), "closing %lus", (unsigned long)left);
    bg = TFT_ORANGE;
  } else {
    snprintf(status, sizeof(status), "idle");
    bg = TFT_NAVY;
  }

  // 描画は約500msごと（ボタンは250msごとに見る）
  if (++tick % 2 == 0) {
    // 日時（表示用にJST=UTC+9h。データ経路はUTCのまま触らない）。
    char clock[20];
    if (timesync::isSynced()) {
      time_t t = (time_t)(timesync::nowUs() / 1000000ULL) + 9 * 3600;
      struct tm tmv;
      gmtime_r(&t, &tmv);
      snprintf(clock, sizeof(clock), "%02d/%02d %02d:%02d:%02d", tmv.tm_mon + 1,
               tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    } else {
      snprintf(clock, sizeof(clock), "--/-- --:--:--");
    }
#ifdef NAMZ_SENSOR_TEST
    gDisplay.render(gDispIntensity, gDispPeakGal, false, "", 0, 0, status, bg, clock);
#else
    if (rebootArmed) {
      // ボタン長押し中: 確認画面（黄）に切り替え、あと何秒でtrigger閾値に
      // 達するかを出す。trigger閾値到達後はCore0が退避完了を待っているだけ
      // なので「REBOOTING」に切り替える。
      bool confirmed = holdMs >= kRebootHoldTriggerMs;
      uint32_t remainMs = confirmed ? 0 : (kRebootHoldTriggerMs - holdMs);
      uint32_t remainSeconds = (remainMs + 999) / 1000;  // 切り上げでカウントダウン表示
      gDisplay.renderRebootHold(clock, confirmed, remainSeconds);
    } else if (gOtaInProgress) {
      // OTA転送中は測定タイマーが止まっており震度・WiFi・バックログの値が
      // 意味を持たないため、震度画面の代わりに更新中であることだけを大きく出す。
      gDisplay.renderOtaUpdating(clock);
    } else {
      bool wifi = WiFi.status() == WL_CONNECTED;
      char ip[16] = "";
      if (wifi) {
        IPAddress addr = WiFi.localIP();
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", addr[0], addr[1], addr[2], addr[3]);
      }
      uint32_t backlog = gUploader->spillCount() + gUploader->ramQueued();
      // backlogAgeSはuploaderTask(Core0)が計算してpublishした値を読むだけ。
      // ここでUploader::oldestQueuedStartUs()を直接呼ぶとLittleFSへ別コアから
      // 同時アクセスすることになりパニックを踏む(gBacklogAgeS宣言のコメント参照)。
      gDisplay.render(gDispIntensity, gDispPeakGal, wifi, ip, backlog, gBacklogAgeS,
                      status, bg, clock);
    }
#endif
  }
  vTaskDelay(pdMS_TO_TICKS(250));
}
