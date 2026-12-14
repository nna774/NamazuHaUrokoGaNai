#pragma once
// リアルタイム計測震度（FIRストリーミング）。
// tools/jismo/realtime.py の写経。係数は JmaFirTaps.h（tools/gen_fir_header.py で生成）。
//
// 使い方: 100Hzで push(galX,galY,galZ) を呼び続け、
// 適宜 currentIntensity() で移動窓の計測震度を得る。
//
// 内部配列（約30KB）は呼び出し側が確保して渡す。ESP32ではIRAMの32bitヒープに
// 置くため、配列へはl32i/s32iでしかアクセスしない。floatのlsi/ssiもIRAMでは
// LoadStoreErrorになるので、floatのビット列をuint32_tとして読み書きする（#285）。

#include <cstdint>

#include "JmaFirTaps.h"

class Shindo {
 public:
  static constexpr int kSampleRateHz = 100;
  static constexpr int kWindowSamples = 60 * kSampleRateHz;  // 60秒 = 6000
  static constexpr int kExceedSamples = 30;                  // 0.3秒ぶん = 30

  static constexpr int kHistWords = 3 * kJmaFirNumTaps;
  static constexpr int kCompositeWords = kWindowSamples;

  // hist は kHistWords 語、composite は kCompositeWords 語。
  // どちらも4バイト境界に揃い、Shindo より長く生きていること。
  Shindo(uint32_t* hist, uint32_t* composite);

  // 1サンプル（gal単位）を投入。フィルタ後の合成加速度[gal]を返す。
  float push(float galX, float galY, float galZ);

  // 移動窓の現在の計測震度（気象庁丸め後）。データ不足なら 0。
  float currentIntensity();

  // currentIntensity() が窓のデータから計算した値を返せるか（0 埋めでないか）。
  bool hasIntensity() const { return compCount_ >= kExceedSamples; }

  // 直近のフィルタ後合成加速度ピーク[gal]（クールダウン管理などに）。
  float lastComposite() const { return lastComposite_; }

  // 起動直後のフィルタ過渡が抜けたか（抜けるまで震度は0を返す）。
  bool warmedUp() const { return seen_ > kWarmupSamples; }

 private:
  // 段差応答は numtaps サンプルで通過しきる。それ+1秒ぶんを捨てる。
  static constexpr int kWarmupSamples = kJmaFirNumTaps + kSampleRateHz;

  float firStep(int axis, float sample);

  // 各軸のFIR履歴（循環バッファ）。軸ごとにkJmaFirNumTaps個ずつ並ぶ。
  uint32_t* hist_;
  int histPos_[3];

  // フィルタ後合成加速度の移動窓（循環バッファ）。
  uint32_t* composite_;
  int compPos_;
  int compCount_;

  long seen_;  // 投入サンプル総数（ウォームアップ判定用）
  float lastComposite_;
};
