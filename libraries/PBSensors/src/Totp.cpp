#include "Totp.h"

// ------------------------------- SHA-1 -----------------------------------------------------
static inline uint32_t rol(uint32_t x, uint8_t n) { return (x << n) | (x >> (32 - n)); }

void Sha1::begin() {
  _h[0] = 0x67452301UL; _h[1] = 0xEFCDAB89UL; _h[2] = 0x98BADCFEUL;
  _h[3] = 0x10325476UL; _h[4] = 0xC3D2E1F0UL;
  _fill = 0;
  _bytes = 0;
}

void Sha1::write(const uint8_t* data, uint16_t len) {
  while (len--) {
    _buf[_fill++] = *data++;
    _bytes++;
    if (_fill == 64) { block(); _fill = 0; }
  }
}

// 16-word rolling schedule (saves 256 bytes of RAM compared with w[80])
void Sha1::block() {
  uint32_t w[16];
  for (uint8_t i = 0; i < 16; i++)
    w[i] = ((uint32_t)_buf[i * 4] << 24) | ((uint32_t)_buf[i * 4 + 1] << 16) |
           ((uint32_t)_buf[i * 4 + 2] << 8) | _buf[i * 4 + 3];
  uint32_t a = _h[0], b = _h[1], c = _h[2], d = _h[3], e = _h[4];
  for (uint8_t i = 0; i < 80; i++) {
    if (i >= 16) {
      uint32_t t = w[(i + 13) & 15] ^ w[(i + 8) & 15] ^ w[(i + 2) & 15] ^ w[i & 15];
      w[i & 15] = rol(t, 1);
    }
    uint32_t f, k;
    if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999UL; }
    else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1UL; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCUL; }
    else             { f = b ^ c ^ d;                   k = 0xCA62C1D6UL; }
    uint32_t t = rol(a, 5) + f + e + k + w[i & 15];
    e = d; d = c; c = rol(b, 30); b = a; a = t;
  }
  _h[0] += a; _h[1] += b; _h[2] += c; _h[3] += d; _h[4] += e;
}

void Sha1::finish(uint8_t out[20]) {
  uint32_t bits = _bytes * 8;          // messages here are tiny: 32-bit length is enough
  uint8_t pad = 0x80;
  write(&pad, 1);
  pad = 0;
  while (_fill != 56) write(&pad, 1);
  uint8_t len[8] = {0, 0, 0, 0, (uint8_t)(bits >> 24), (uint8_t)(bits >> 16),
                    (uint8_t)(bits >> 8), (uint8_t)bits};
  write(len, 8);
  for (uint8_t i = 0; i < 5; i++) {
    out[i * 4]     = _h[i] >> 24;
    out[i * 4 + 1] = _h[i] >> 16;
    out[i * 4 + 2] = _h[i] >> 8;
    out[i * 4 + 3] = _h[i];
  }
}

// ------------------------------- TOTP ------------------------------------------------------
Totp::Totp(const uint8_t* key, uint8_t keyLen, uint16_t stepS, uint8_t digits, bool noZero)
    : _key(key), _keyLen(keyLen), _step(stepS), _digits(digits), _noZero(noZero) {}

uint32_t Totp::codeForSlot(uint32_t slot) const {
  // HMAC-SHA1(key, 8-byte big-endian counter); key <= 64 bytes so no pre-hash needed
  uint8_t counter[8] = {0, 0, 0, 0, (uint8_t)(slot >> 24), (uint8_t)(slot >> 16),
                        (uint8_t)(slot >> 8), (uint8_t)slot};
  uint8_t mac[20];
  Sha1 sha;

  sha.begin();                                       // inner: SHA1((K ^ ipad) || counter)
  for (uint8_t i = 0; i < 64; i++) sha.write((i < _keyLen ? _key[i] : 0) ^ 0x36);
  sha.write(counter, 8);
  sha.finish(mac);

  sha.begin();                                       // outer: SHA1((K ^ opad) || inner)
  for (uint8_t i = 0; i < 64; i++) sha.write((i < _keyLen ? _key[i] : 0) ^ 0x5C);
  sha.write(mac, 20);
  sha.finish(mac);

  uint8_t off = mac[19] & 0x0F;                      // dynamic truncation (RFC 4226)
  uint32_t bin = ((uint32_t)(mac[off] & 0x7F) << 24) | ((uint32_t)mac[off + 1] << 16) |
                 ((uint32_t)mac[off + 2] << 8) | mac[off + 3];
  if (_noZero) {                       // digits 1-9: next base-9 digit + 1, left to right
    uint32_t v = 0;
    for (uint8_t i = 0; i < _digits; i++) { v = v * 10 + (bin % 9) + 1; bin /= 9; }
    return v;
  }
  uint32_t mod = 1;
  for (uint8_t i = 0; i < _digits; i++) mod *= 10;
  return bin % mod;
}

bool Totp::verify(uint32_t code, uint32_t unixTime, uint8_t window, uint32_t& matchedSlot) const {
  uint32_t now = slot(unixTime);
  for (int8_t d = -(int8_t)window; d <= (int8_t)window; d++) {
    uint32_t s = now + d;
    if (codeForSlot(s) == code) { matchedSlot = s; return true; }
  }
  return false;
}
