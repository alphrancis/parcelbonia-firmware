#include "LoadCell.h"

LoadCell::LoadCell(uint8_t dt, uint8_t sck, float scale) : _dt(dt), _sck(sck), _scale(scale) {}

void LoadCell::begin() { powered(false); }

void LoadCell::powered(bool on) {
  _powered = on;
  _have = false;
  if (on) {
    pinMode(_dt, INPUT);
    digitalWrite(_sck, LOW);       // SCK LOW = HX711 active
    pinMode(_sck, OUTPUT);
    _lastSample = millis();
  } else {
    digitalWrite(_sck, LOW);       // rail is cut: drive nothing into the HX711
    pinMode(_sck, INPUT);
    pinMode(_dt, INPUT);
  }
}

bool LoadCell::ok() const { return _powered && _have && millis() - _lastSample < 1000; }

// Noise-hardened read (no hardware changes possible on this board):
//  - SCK rising edge is SOFT: the pin is released to its internal pull-up instead of driven
//    HIGH, so the long SCK wire does not ring and the HX711 sees one clock, not two.
//  - The sign bit (bit 23) is unreliable on this wiring. The load cell never gets near full
//    scale (+-1M of +-8.4M counts), so bits 23 and 22 must agree: decode as 23-bit signed.
void LoadCell::sckHigh() { pinMode(_sck, INPUT_PULLUP); }
void LoadCell::sckLow()  { digitalWrite(_sck, LOW); pinMode(_sck, OUTPUT); }

int32_t LoadCell::readRaw() {
  // 24 bits MSB first + 1 extra pulse = channel A, gain 128 for the next conversion
  uint32_t v = 0;
  uint8_t sreg = SREG;
  noInterrupts();                  // SCK HIGH > 60 us would power the HX711 down
  for (uint8_t i = 0; i < 24; i++) {
    sckHigh();
    delayMicroseconds(10);         // slow pull-up edge needs time to rise
    v = (v << 1) | digitalRead(_dt);
    sckLow();
    delayMicroseconds(10);
  }
  sckHigh();
  delayMicroseconds(10);
  sckLow();
  SREG = sreg;
  _lastRaw24 = v;
  v &= 0x7FFFFFUL;                         // drop the unreliable sign bit
  if (v & 0x400000UL) v |= 0xFF800000UL;   // sign-extend from bit 22
  return (int32_t)v;
}

// Extra clock pulses make the HX711 run out of bits early -> the rest read as 1s.
bool LoadCell::corrupted(uint32_t raw24) {
  raw24 &= 0x7FFFFFUL;
  if (raw24 == 0x7FFFFFUL || raw24 == 0) return true;   // stuck line
  uint8_t ones = 0;
  while (ones < 23 && ((raw24 >> ones) & 1)) ones++;
  return ones >= 7;                                       // 1-in-128 chance if real
}

int32_t LoadCell::median5() const {
  int32_t b[5];
  memcpy(b, _hist, sizeof b);
  for (uint8_t i = 1; i < 5; i++)
    for (uint8_t j = i; j > 0 && b[j - 1] > b[j]; j--) { int32_t t = b[j]; b[j] = b[j - 1]; b[j - 1] = t; }
  return b[2];
}

void LoadCell::update() {
  if (!_powered || digitalRead(_dt) != LOW) return;   // no sample ready yet
  int32_t raw = readRaw();
  if (corrupted(_lastRaw24)) return;                  // throw away noisy reads
  _lastSample = millis();

  // median of the last 5 good reads kills single spikes, then a light low-pass
  if (!_have) { for (uint8_t i = 0; i < 5; i++) _hist[i] = raw; }
  memmove(_hist, _hist + 1, 4 * sizeof(int32_t));
  _hist[4] = raw;
  int32_t m = median5();
  if (!_have) { _avg = m; _have = true; }
  else _avg += (m - _avg) / 4;

  if (_taring) {
    _tareSum += m;
    if (++_taring > 8) {
      _offset = (int32_t)(_tareSum / 8);
      _tareSum = 0;
      _taring = 0;
      _avg = _offset;
    }
  }
}

int32_t LoadCell::grams() const {
  if (!_have || _scale == 0) return 0;
  return (int32_t)((_avg - _offset) / _scale);
}
