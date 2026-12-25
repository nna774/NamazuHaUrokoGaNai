#pragma once
// LSM6DSO / LSM6DSOX (STMicroelectronics) の加速度部だけを使うSPIドライバ。
// ライブラリ非依存でレジスタ直叩き。ジャイロは電源断のまま使わない。
//
// 主要仕様（ST データシート DS12140 / DS13108 参照）:
//   - フルスケール ±2g 固定、16bit -> 0.061 mg/LSB
//   - ODR 1.66kHz + LPF2(ODR/10≈166Hz)。100Hzちょうどの ODR は無いので、
//     本システムの1kHz読み(config.h kReadPeriodUs)より速く回して最新値を拾う
//   - SPI モード0/3 両対応、最大10MHz。読み出しは MSB=1
//   - DSO と DSOX は加速度・温度のレジスタ配置と WHO_AM_I(0x6C) が共通

#include <Arduino.h>
#include <SPI.h>

#include "AccelSensor.h"

class Lsm6dso : public AccelSensor {
 public:
  Lsm6dso(SPIClass& spi, int csPin, uint32_t clockHz)
      : spi_(spi), cs_(csPin), clockHz_(clockHz) {}

  bool begin() override;
  bool read(AccelSample& out) override;
  float scaleMgPerLsb() const override { return 0.061f; }
  uint8_t sensorType() const override { return 2; /* kSensorLsm6dso */ }
  uint8_t sampleFormat() const override { return 0; /* int16 */ }
  bool readTemperatureRaw(uint16_t& out) override;

  uint8_t whoAmI();

 private:
  // レジスタ
  static constexpr uint8_t kWhoAmI = 0x0F;
  static constexpr uint8_t kWhoAmIValue = 0x6C;
  static constexpr uint8_t kCtrl1Xl = 0x10;
  static constexpr uint8_t kCtrl3C = 0x12;
  static constexpr uint8_t kCtrl4C = 0x13;
  static constexpr uint8_t kCtrl8Xl = 0x17;
  static constexpr uint8_t kOutTempL = 0x20;
  static constexpr uint8_t kOutXLA = 0x28;
  static constexpr uint8_t kReadBit = 0x80;

  // CTRL3_C: BDU=1 / IF_INC=1。SW_RESET は bit0。
  static constexpr uint8_t kCtrl3CSwReset = 0x01;
  static constexpr uint8_t kCtrl3CValue = 0x44;
  // CTRL4_C: I2C_disable=1。SPI専用で使う時にI2Cブロックが誤反応しないようにする。
  static constexpr uint8_t kCtrl4CValue = 0x04;
  // CTRL8_XL: HPCF_XL=001 -> LPF2 カットオフ ODR/10。HPFは使わない。
  // 低域処理は気象庁法のFIRの仕事で、センサ側で位相をいじると tools/backtest.py の照合が壊れる。
  static constexpr uint8_t kCtrl8XlValue = 0x20;
  // CTRL1_XL: ODR_XL=1000(1.66kHz) / FS_XL=00(±2g) / LPF2_XL_EN=1。
  // LPF2 で1kHz読みのナイキスト(500Hz)より上を落とし、折り返しノイズを防ぐ。
  static constexpr uint8_t kCtrl1XlValue = 0x82;

  uint8_t readReg(uint8_t reg);
  void writeReg(uint8_t reg, uint8_t val);
  void readRegs(uint8_t reg, uint8_t* buf, size_t len);
  void select() { digitalWrite(cs_, LOW); }
  void deselect() { digitalWrite(cs_, HIGH); }

  SPIClass& spi_;
  int cs_;
  uint32_t clockHz_;
  SPISettings settings_;
};
