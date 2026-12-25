#include "Lsm6dso.h"

bool Lsm6dso::begin() {
  pinMode(cs_, OUTPUT);
  deselect();
  settings_ = SPISettings(clockHz_, MSBFIRST, SPI_MODE3);

  if (whoAmI() != kWhoAmIValue) {
    return false;
  }

  // 電源を切らずに再起動した場合の残留設定を消す。リセット完了で SW_RESET が自動で0に戻る。
  writeReg(kCtrl3C, kCtrl3CSwReset);
  for (int i = 0; i < 10 && (readReg(kCtrl3C) & kCtrl3CSwReset); ++i) {
    delay(1);
  }

  writeReg(kCtrl3C, kCtrl3CValue);
  writeReg(kCtrl4C, kCtrl4CValue);
  writeReg(kCtrl8Xl, kCtrl8XlValue);
  writeReg(kCtrl1Xl, kCtrl1XlValue);
  delay(10);
  return true;
}

uint8_t Lsm6dso::whoAmI() { return readReg(kWhoAmI); }

bool Lsm6dso::readTemperatureRaw(uint16_t& out) {
  // 符号付き16bit、256 LSB/℃、0=25℃。IIS3DHHC と同じ換算式なので、
  // ℃への換算は lambda/common/wire.py 側で共有し、ここではビット列のまま送る。
  uint8_t buf[2];
  readRegs(kOutTempL, buf, sizeof(buf));
  out = static_cast<uint16_t>(buf[0] | (buf[1] << 8));
  return true;
}

bool Lsm6dso::read(AccelSample& out) {
  uint8_t buf[6];
  readRegs(kOutXLA, buf, sizeof(buf));
  out.x = static_cast<int16_t>(buf[0] | (buf[1] << 8));
  out.y = static_cast<int16_t>(buf[2] | (buf[3] << 8));
  out.z = static_cast<int16_t>(buf[4] | (buf[5] << 8));
  return true;
}

uint8_t Lsm6dso::readReg(uint8_t reg) {
  uint8_t v = 0;
  readRegs(reg, &v, 1);
  return v;
}

void Lsm6dso::writeReg(uint8_t reg, uint8_t val) {
  spi_.beginTransaction(settings_);
  select();
  spi_.transfer(reg);  // 書き込みは MSB=0
  spi_.transfer(val);
  deselect();
  spi_.endTransaction();
}

void Lsm6dso::readRegs(uint8_t reg, uint8_t* buf, size_t len) {
  spi_.beginTransaction(settings_);
  select();
  spi_.transfer(kReadBit | reg);
  for (size_t i = 0; i < len; ++i) {
    buf[i] = spi_.transfer(0x00);
  }
  deselect();
  spi_.endTransaction();
}
