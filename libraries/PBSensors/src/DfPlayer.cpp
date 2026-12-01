#include "DfPlayer.h"

void DfPlayer::begin() { powered(false); }

void DfPlayer::powered(bool on) {
  _powered = on;
  if (on) {
    digitalWrite(_pin, HIGH);        // UART idle level
    pinMode(_pin, OUTPUT);
    _onAt = millis();
    _volSent = false;
  } else {
    digitalWrite(_pin, LOW);         // no current into the unpowered module's RX
    pinMode(_pin, INPUT);
    _pending = 0;
    _stopPending = false;
  }
}

void DfPlayer::update(bool quiet) {
  if (!_powered || !quiet || millis() - _onAt < _boot) return;
  if (!_volSent) { command(0x06, _volume); _volSent = true; return; }   // one command per call
  if (_stopPending) { command(0x16, 0); _stopPending = false; return; }
  if (_pending) { command(0x12, _pending); _pending = 0; }   // 0x12 = play /mp3/NNNN
}

void DfPlayer::play(uint16_t track) {
  if (!_powered) return;
  _stopPending = false;
  _pending = track;              // a newer request replaces an unsent one
}

void DfPlayer::stop() {
  _pending = 0;
  if (_powered) _stopPending = true;
}

void DfPlayer::stopNow() {
  _pending = 0;
  _stopPending = false;
  if (_powered && millis() - _onAt >= _boot) command(0x16, 0);
}

void DfPlayer::volume(uint8_t v) {
  _volume = v > 30 ? 30 : v;
  _volSent = false;
}

// 7E FF 06 CMD 00 P_hi P_lo CS_hi CS_lo EF   (no feedback requested)
void DfPlayer::command(uint8_t cmd, uint16_t param) {
  uint8_t f[10] = {0x7E, 0xFF, 0x06, cmd, 0x00, (uint8_t)(param >> 8), (uint8_t)param, 0, 0, 0xEF};
  uint16_t sum = 0;
  for (uint8_t i = 1; i < 7; i++) sum += f[i];
  uint16_t cs = (uint16_t)(0 - sum);
  f[7] = cs >> 8;
  f[8] = cs;
  for (uint8_t i = 0; i < 10; i++) writeByte(f[i]);
}

// 9600 8N1 bit-bang: 104.2 us per bit. Direct port writes (~0.25 us) keep the timing exact;
// digitalWrite() would add ~4 us per bit at 8 MHz.
void DfPlayer::writeByte(uint8_t b) {
  volatile uint8_t* out = portOutputRegister(digitalPinToPort(_pin));
  uint8_t mask = digitalPinToBitMask(_pin);
  uint8_t sreg = SREG;
  noInterrupts();
  *out &= ~mask;                                   // start bit
  delayMicroseconds(104);
  for (uint8_t i = 0; i < 8; i++) {
    if ((b >> i) & 1) *out |= mask; else *out &= ~mask;
    delayMicroseconds(103);                        // ~1 us of loop overhead per bit
  }
  *out |= mask;                                    // stop bit
  SREG = sreg;
  delayMicroseconds(104);
}
