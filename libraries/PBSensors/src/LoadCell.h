// LoadCell.h - HX711 24-bit ADC + load cell (no external library), powered via HX_PWR_EN.
// Reads only when the HX711 says a sample is ready (DOUT LOW) -> never blocks.
// grams = (raw - offset) / scale. Offset comes from tare(), scale from calibration
// (put a known weight on, read rawAverage(), scale = (raw - offset) / grams).
#pragma once
#include <Arduino.h>

class LoadCell {
 public:
  LoadCell(uint8_t dtPin, uint8_t sckPin, float scale);

  void begin();
  void powered(bool on);         // call when HX_PWR_EN is switched
  void update();                 // call every loop(): takes a sample when one is ready
  bool ok() const;               // a sample arrived in the last second

  int32_t grams() const;         // filtered net weight
  int32_t rawAverage() const { return _avg; }
  void tare() { _taring = 1; }   // zero over the next 8 samples (~0.8 s at 10 SPS)
  bool taring() const { return _taring != 0; }
  void setOffset(int32_t o) { _offset = o; }
  int32_t offset() const { return _offset; }
  void setScale(float s) { _scale = s; }

 private:
  int32_t readRaw();
  void sckHigh();
  void sckLow();
  static bool corrupted(uint32_t raw24);
  int32_t median5() const;
  uint8_t _dt, _sck;
  float _scale;
  int32_t _offset = 0, _avg = 0;
  int64_t _tareSum = 0;
  uint8_t _taring = 0;           // 0 = idle, 1..8 = samples collected + 1
  bool _powered = false, _have = false;
  uint32_t _lastSample = 0;
  uint32_t _lastRaw24 = 0;
  int32_t _hist[5] = {0};
};
