// OutputSwitch.h - one GPIO that switches a load (MOSFET gate, power rail, LED driver).
// Handles active-LOW wiring (P-MOSFET high-side switches) so the rest of the code
// only ever says on() / off().
#pragma once
#include <Arduino.h>

class OutputSwitch {
 public:
  // activeLow = true  -> pin LOW turns the load ON (AO3401 P-MOSFET switches)
  // startOn           -> state applied in begin()
  OutputSwitch(uint8_t pin, bool activeLow, bool startOn = false);

  void begin();
  void on() { set(true); }
  void off() { set(false); }
  void set(bool on);
  void toggle() { set(!_on); }
  bool isOn() const { return _on; }

  // Release the pin (high-Z). Use before sleep only if an external
  // pull resistor already holds the load in the wanted state.
  void release();

 private:
  uint8_t _pin;
  bool _activeLow;
  bool _on;
  bool _startOn;
};
