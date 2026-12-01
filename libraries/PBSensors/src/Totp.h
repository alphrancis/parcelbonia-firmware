// Totp.h - RFC 6238 time-based one-time code (HMAC-SHA1, 30 s step, 6 digits).
// The rider code shown on the website / app is generated from the same 20-byte secret,
// so the master can check it offline using only the DS3231 time.
// SHA-1 is implemented here (no library) and kept small for the ATmega328P.
#pragma once
#include <Arduino.h>

class Sha1 {
 public:
  void begin();
  void write(const uint8_t* data, uint16_t len);
  void write(uint8_t b) { write(&b, 1); }
  void finish(uint8_t out[20]);

 private:
  void block();
  uint32_t _h[5];
  uint8_t _buf[64];
  uint8_t _fill;
  uint32_t _bytes;
};

class Totp {
 public:
  // key must stay valid (static storage); stepS = 30, digits = 6 for the rider code.
  // noZero = true: digits 1-9 only (base-9 digits + 1), for keypads without a working 0.
  //   Must match the website (totp.js) and the app, which use the same rule.
  Totp(const uint8_t* key, uint8_t keyLen, uint16_t stepS = 30, uint8_t digits = 6,
       bool noZero = false);

  uint32_t slot(uint32_t unixTime) const { return unixTime / _step; }
  uint32_t codeForSlot(uint32_t slot) const;
  uint32_t code(uint32_t unixTime) const { return codeForSlot(slot(unixTime)); }

  // Accepts the codes of slots [now-window .. now+window] (tolerates RTC drift).
  // Returns the matching slot in matchedSlot so the caller can block re-use.
  bool verify(uint32_t code, uint32_t unixTime, uint8_t window, uint32_t& matchedSlot) const;

 private:
  const uint8_t* _key;
  uint8_t _keyLen;
  uint16_t _step;
  uint8_t _digits;
  bool _noZero;
};
