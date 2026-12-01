// LowPower.h - small power helpers shared by master and slave.
// (Sleep itself comes in piece 7, using avr/sleep.h with a LOW-level interrupt wake.)
#pragma once
#include <Arduino.h>

namespace PBPower {

// Unused digital pins: INPUT_PULLUP so they never float (floating inputs waste current).
inline void parkPins(const uint8_t* pins, uint8_t count) {
  for (uint8_t i = 0; i < count; i++) pinMode(pins[i], INPUT_PULLUP);
}

}  // namespace PBPower
