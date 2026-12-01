#include "ReedSensor.h"

ReedSensor::ReedSensor(uint8_t sensePin, uint8_t gndPin, bool closedMeansDoorClosed,
                       uint16_t debounceMs)
    : _sense(sensePin), _gnd(gndPin), _closedMeansDoorClosed(closedMeansDoorClosed),
      _debounce(debounceMs) {}

void ReedSensor::begin() { disable(); }

void ReedSensor::enable() {
  digitalWrite(_gnd, LOW);
  pinMode(_gnd, OUTPUT);         // switched ground
  pinMode(_sense, INPUT_PULLUP);
  _enabled = true;
  _lastRaw = rawDoorOpen();      // not trusted yet: C12 is still charging
  _rawSince = _enabledAt = millis();   // _doorOpen keeps its previous value
}

void ReedSensor::disable() {
  pinMode(_sense, INPUT);        // pull-up off
  digitalWrite(_sense, LOW);
  pinMode(_gnd, INPUT);
  _enabled = false;
}

bool ReedSensor::rawDoorOpen() const {
  bool reedClosed = (digitalRead(_sense) == LOW);
  return _closedMeansDoorClosed ? !reedClosed : reedClosed;
}

void ReedSensor::update() {
  if (!_enabled) return;
  bool raw = rawDoorOpen();
  if (raw != _lastRaw) {
    _lastRaw = raw;
    _rawSince = millis();
  } else if (millis() - _enabledAt >= SETTLE_MS && millis() - _rawSince >= _debounce) {
    if (!_primed) { _primed = true; _doorOpen = raw; }      // boot: adopt silently
    else if (raw != _doorOpen) { _doorOpen = raw; _changed = true; }
  }
}

bool ReedSensor::changed() {
  bool c = _changed;
  _changed = false;
  return c;
}
