// Battery.h - 4S Li-ion pack voltage through the R14/R15 divider (100k / 20k -> x6.0) on A6.
// ADC reference = AVCC = the 3.3 V buck output. Measure the real 3.3 V once with a
// multimeter and pass it as vrefMv for best accuracy.
#pragma once
#include <Arduino.h>

class Battery {
 public:
  Battery(uint8_t pin, float dividerRatio = 6.0f, uint16_t vrefMv = 3300,
          uint16_t emptyMv = 12800, uint16_t fullMv = 16800, uint16_t lowMv = 13800);

  uint16_t readMv();            // averages 8 ADC samples (~1 ms)
  uint16_t lastMv() const { return _mv; }
  uint8_t percent() const;      // linear estimate between empty and full
  bool isLow() const { return _mv > 0 && _mv < _low; }

 private:
  uint8_t _pin;
  float _ratio;
  uint16_t _vref, _empty, _full, _low;
  uint16_t _mv = 0;
};
