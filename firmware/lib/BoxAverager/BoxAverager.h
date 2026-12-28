#pragma once
// オーバーサンプリングの読みを、読んだ時刻で固定幅の箱に振り分けて平均する。
// 読みの回数で箱を区切ると、取りこぼした分だけ箱が実時間より伸びる（#289）。
// Arduino に依存しないので firmware/test/run.sh でホストテストできる。

#include <cstdint>

class BoxAverager {
 public:
  struct Output {
    int32_t x, y, z;
    int64_t endUs;     // 箱の終端（push に渡した時計の時刻）
    uint16_t reads;    // 平均した読みの数。埋めた箱は0
    bool filled;       // 読みが1つも無く、直前の値で埋めた箱
    bool gapBefore;    // 直前に埋めきれない欠落があり、時刻の格子が途切れた
  };

  // maxFillBoxes を超える空箱の連続は埋めずに格子を張り直し、次の出力に gapBefore を立てる。
  BoxAverager(int64_t periodUs, uint32_t maxFillBoxes)
      : periodUs_(periodUs), maxFillBoxes_(maxFillBoxes) {}

  // tUs は単調増加の時計で渡すこと。箱が閉じるたびに emit(const Output&) を呼ぶ。
  template <class Emit>
  void push(int64_t tUs, int32_t x, int32_t y, int32_t z, Emit&& emit) {
    if (!started_) {
      started_ = true;
      boxStartUs_ = tUs;
    }
    if (tUs < boxStartUs_) tUs = boxStartUs_;
    int64_t k = (tUs - boxStartUs_) / periodUs_;
    if (k >= 1) {
      emitCurrent(emit);
      int64_t empty = k - 1;
      if (empty > static_cast<int64_t>(maxFillBoxes_)) {
        boxStartUs_ = tUs;
        gapPending_ = true;
      } else {
        for (int64_t i = 0; i < empty; ++i) {
          Output o = last_;
          o.endUs = boxStartUs_ + (i + 2) * periodUs_;
          o.reads = 0;
          o.filled = true;
          o.gapBefore = false;
          emit(o);
        }
        boxStartUs_ += k * periodUs_;
      }
    }
    accX_ += x;
    accY_ += y;
    accZ_ += z;
    ++reads_;
  }

 private:
  template <class Emit>
  void emitCurrent(Emit& emit) {
    Output o;
    o.x = static_cast<int32_t>(accX_ / reads_);
    o.y = static_cast<int32_t>(accY_ / reads_);
    o.z = static_cast<int32_t>(accZ_ / reads_);
    o.endUs = boxStartUs_ + periodUs_;
    o.reads = static_cast<uint16_t>(reads_);
    o.filled = false;
    o.gapBefore = gapPending_;
    gapPending_ = false;
    accX_ = accY_ = accZ_ = 0;
    reads_ = 0;
    last_ = o;
    emit(o);
  }

  int64_t periodUs_;
  uint32_t maxFillBoxes_;
  bool started_ = false;
  bool gapPending_ = false;
  int64_t boxStartUs_ = 0;
  int64_t accX_ = 0, accY_ = 0, accZ_ = 0;
  uint32_t reads_ = 0;
  Output last_{};
};
