#include "OutputSwitch.h"

OutputSwitch::OutputSwitch(uint8_t pin, bool activeLow, bool startOn)
    : _pin(pin), _activeLow(activeLow), _on(startOn), _startOn(startOn) {}

void OutputSwitch::begin() {
  _on = _startOn;
  // Write the level first, then make it an output, so the load never glitches.
  digitalWrite(_pin, (_on != _activeLow) ? HIGH : LOW);
  pinMode(_pin, OUTPUT);
}

void OutputSwitch::set(bool on) {
  _on = on;
  digitalWrite(_pin, (_on != _activeLow) ? HIGH : LOW);
}

void OutputSwitch::release() {
  pinMode(_pin, INPUT);
  digitalWrite(_pin, LOW);  // no internal pull-up
}
