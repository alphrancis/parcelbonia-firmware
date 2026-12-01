#include "Battery.h"

Battery::Battery(uint8_t pin, float dividerRatio, uint16_t vrefMv, uint16_t emptyMv,
                 uint16_t fullMv, uint16_t lowMv)
    : _pin(pin), _ratio(dividerRatio), _vref(vrefMv), _empty(emptyMv), _full(fullMv),
      _low(lowMv) {}

uint16_t Battery::readMv() {
  analogRead(_pin);  // first sample after switching channel is discarded
  uint32_t sum = 0;
  for (uint8_t i = 0; i < 8; i++) sum += analogRead(_pin);
  float pinMv = (sum / 8.0f) * _vref / 1023.0f;
  _mv = (uint16_t)(pinMv * _ratio + 0.5f);
  return _mv;
}

uint8_t Battery::percent() const {
  if (_mv <= _empty) return 0;
  if (_mv >= _full) return 100;
  return (uint8_t)((uint32_t)(_mv - _empty) * 100 / (_full - _empty));
}
