#include "Solenoid.h"

Solenoid::Solenoid(uint8_t pin, uint32_t maxOnMs, uint32_t coolDownMs)
    : _pin(pin), _maxOn(maxOnMs), _coolDown(coolDownMs) {}

void Solenoid::begin() {
  digitalWrite(_pin, LOW);  // locked
  pinMode(_pin, OUTPUT);
  _on = false;
}

bool Solenoid::canFire() const {
  return !_on && (!_everFired || millis() - _lastOff >= _coolDown);
}

bool Solenoid::unlock(uint32_t durationMs) {
  if (!canFire()) return false;
  if (durationMs > _maxOn) durationMs = _maxOn;
  digitalWrite(_pin, HIGH);
  _on = true;
  _everFired = true;
  _onTimer.start(durationMs);
  return true;
}

void Solenoid::lock() {
  digitalWrite(_pin, LOW);
  if (_on) _lastOff = millis();
  _on = false;
  _onTimer.stop();
}

void Solenoid::update() {
  if (_onTimer.expired()) lock();
}
