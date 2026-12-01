// IrSensor.h - IR obstacle sensor (FC-51 style, output LOW when something is in front).
// Powered from the switched RFID_3V3_SW rail (Q1). While that rail is off the output pin
// is left high-impedance, otherwise the MCU pull-up would back-power the module.
#pragma once
#include <Arduino.h>

class IrSensor {
 public:
  IrSensor(uint8_t outPin, bool activeLow = true, uint16_t settleMs = 200,
           uint16_t debounceMs = 50);

  void begin();                 // starts unpowered
  void powered(bool on);        // call when the shared rail is switched
  bool ready() const;           // rail on and settle time passed

  void update();                // call every loop()
  bool isBlocked() const { return _blocked; }   // something in front (parcel present)
  bool changed();

 private:
  uint8_t _pin;
  bool _activeLow;
  uint16_t _settle, _debounce;
  bool _powered = false;
  uint32_t _poweredAt = 0;
  bool _blocked = false, _lastRaw = false, _changed = false;
  uint32_t _rawSince = 0;
};
