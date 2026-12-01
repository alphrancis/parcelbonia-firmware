// Solenoid.h - lock solenoid with hard safety limits.
// Hardware: SOL_EN HIGH -> 2N2222 (Q7) pulls AO3401 (Q6) gate low -> VBAT on solenoid.
// The coil is rated for short pulses, so the class enforces:
//   * maximum on-time  (default 5 s, can never be exceeded)
//   * cool-down time   (default 3 s before it may fire again)
#pragma once
#include <Arduino.h>
#include "Interval.h"

class Solenoid {
 public:
  explicit Solenoid(uint8_t pin, uint32_t maxOnMs = 5000, uint32_t coolDownMs = 3000);

  void begin();
  // Unlock for durationMs (clamped to maxOnMs). Returns false if still cooling down.
  bool unlock(uint32_t durationMs);
  void lock();       // immediate off
  void update();     // call every loop()

  bool isUnlocked() const { return _on; }
  bool canFire() const;

 private:
  uint8_t _pin;
  uint32_t _maxOn;
  uint32_t _coolDown;
  bool _on = false;
  Timeout _onTimer;
  uint32_t _lastOff = 0;
  bool _everFired = false;
};
