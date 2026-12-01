#include "KeypadInput.h"

static const char KEYMAP[16] = {'1', '2', '3', 'A', '4', '5', '6', 'B',
                                '7', '8', '9', 'C', '*', '0', '#', 'D'};

KeypadInput::KeypadInput(const uint8_t rows[4], const uint8_t cols[4]) {
  memcpy(_rows, rows, 4);
  memcpy(_cols, cols, 4);
}

void KeypadInput::begin() {
  for (uint8_t i = 0; i < 4; i++) {
    pinMode(_rows[i], INPUT);
    pinMode(_cols[i], INPUT_PULLUP);
  }
}

void KeypadInput::sleepPins() {
  for (uint8_t i = 0; i < 4; i++) {
    pinMode(_rows[i], INPUT);
    pinMode(_cols[i], INPUT_PULLUP);   // pull-ups hold the lines; no row is driven -> no current
  }
}

int8_t KeypadInput::scan() {
  int8_t found = -1;
  for (uint8_t r = 0; r < 4; r++) {
    pinMode(_rows[r], OUTPUT);
    digitalWrite(_rows[r], LOW);
    delayMicroseconds(30);           // long keypad wires: let the column settle
    for (uint8_t c = 0; c < 4; c++)
      if (digitalRead(_cols[c]) == LOW) found = r * 4 + c;
    pinMode(_rows[r], INPUT);
  }
  return found;
}

// Debounce that tolerates a worn / scratchy key (membrane keypads): a key counts once it has
// been seen for PRESS_MS, and short drop-outs during the press (< RELEASE_MS) do not restart
// that time. The old "stable for 20 ms" rule never fired for a key that flickers, so worn keys
// (often the bottom row) were missed. One event per press: the key must be released for
// RELEASE_MS before it can count again.
static const uint8_t PRESS_MS = 10, RELEASE_MS = 40;

char KeypadInput::getKey() {
  int8_t raw = scan();
  uint32_t now = millis();
  if (raw >= 0) {
    if (raw != _lastRaw) {                       // a different key: start timing it
      _lastRaw = raw;
      _changedAt = now;
    }
    _lastSeen = now;
    if (_stable < 0 && now - _changedAt >= PRESS_MS) {
      _stable = raw;                             // pressed: report it once
      return KEYMAP[raw];
    }
  } else if (_lastRaw >= 0 && now - _lastSeen >= RELEASE_MS) {
    _lastRaw = -1;                               // really released (not just a flicker)
    _stable = -1;
  }
  return 0;
}
