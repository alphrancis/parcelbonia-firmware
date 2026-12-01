// KeypadInput.h - 4x4 matrix keypad, scanned without a library.
// One row at a time is driven LOW (the others float as INPUT); columns are INPUT_PULLUP,
// so a pressed key pulls its column LOW. Non-blocking, 20 ms debounce, one event per press.
// (Hardware-tested with tests/keypad_test.)
#pragma once
#include <Arduino.h>

class KeypadInput {
 public:
  KeypadInput(const uint8_t rows[4], const uint8_t cols[4]);

  void begin();
  char getKey();          // call every loop(); returns the key once per press, 0 otherwise
  void sleepPins();       // rows + columns INPUT (no current while sleeping)

 private:
  int8_t scan();
  uint8_t _rows[4], _cols[4];
  int8_t _lastRaw = -1, _stable = -1;   // _lastRaw = candidate key being pressed
  uint32_t _changedAt = 0;              // candidate first seen
  uint32_t _lastSeen = 0;               // candidate last seen (gaps shorter than RELEASE_MS ignored)
};
