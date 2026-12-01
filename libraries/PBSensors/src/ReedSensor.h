// ReedSensor.h - door reed switch with MCU-controlled power.
// Wiring (J6): reed between SENSE (D3, INT1) and GND_PIN (D8 "REED_PWR"), C12 0.1uF SENSE->GND.
// There is no external pull resistor, so:
//   enabled : GND_PIN = OUTPUT LOW (switched ground), SENSE = INPUT_PULLUP
//             reed closed -> SENSE LOW, reed open -> SENSE HIGH
//   disabled: GND_PIN = INPUT, SENSE = INPUT (no pull-up)  -> zero current
// A normally-open reed closes when the magnet is near, i.e. when the door is CLOSED.
#pragma once
#include <Arduino.h>

class ReedSensor {
 public:
  ReedSensor(uint8_t sensePin, uint8_t gndPin, bool closedMeansDoorClosed = true,
             uint16_t debounceMs = 30);

  void begin();     // starts disabled
  void enable();
  void disable();
  bool isEnabled() const { return _enabled; }

  // After enable() the raw pin is not trusted for SETTLE_MS (C12 charges through the
  // pull-up), and the previous door state is kept, so re-enabling after a wake never
  // reports a false "door opened". The very first enable (boot) adopts the settled state
  // silently instead of reporting it as a change.
  static const uint16_t SETTLE_MS = 100;
  void update();    // call every loop(); debounces with millis()
  bool isDoorOpen() const { return _doorOpen; }
  bool changed();   // true once after each debounced change

 private:
  bool rawDoorOpen() const;
  uint8_t _sense, _gnd;
  bool _closedMeansDoorClosed;
  uint16_t _debounce;
  bool _enabled = false;
  bool _doorOpen = false;
  bool _lastRaw = false;
  bool _changed = false;
  bool _primed = false;          // first state after boot known
  uint32_t _rawSince = 0, _enabledAt = 0;
};
