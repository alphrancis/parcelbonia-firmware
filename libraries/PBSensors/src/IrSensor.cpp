#include "IrSensor.h"

IrSensor::IrSensor(uint8_t outPin, bool activeLow, uint16_t settleMs, uint16_t debounceMs)
    : _pin(outPin), _activeLow(activeLow), _settle(settleMs), _debounce(debounceMs) {}

void IrSensor::begin() { powered(false); }

void IrSensor::powered(bool on) {
  pinMode(_pin, INPUT);  // never a pull-up: the module has its own
  digitalWrite(_pin, LOW);
  _powered = on;
  _poweredAt = millis();
  if (!on) _blocked = false;
}

bool IrSensor::ready() const { return _powered && millis() - _poweredAt >= _settle; }

void IrSensor::update() {
  if (!ready()) return;
  bool raw = (digitalRead(_pin) == LOW) == _activeLow;
  if (raw != _lastRaw) {
    _lastRaw = raw;
    _rawSince = millis();
  } else if (raw != _blocked && millis() - _rawSince >= _debounce) {
    _blocked = raw;
    _changed = true;
  }
}

bool IrSensor::changed() {
  bool c = _changed;
  _changed = false;
  return c;
}
