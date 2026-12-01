#include "CardStore.h"
#include <EEPROM.h>

// same CRC-8 as PBComm (Dallas/Maxim), over len + uid
static uint8_t cardCrc(uint8_t len, const uint8_t* uid) {
  uint8_t crc = 0;
  for (int8_t k = -1; k < (int8_t)len; k++) {
    uint8_t b = k < 0 ? len : uid[k];
    for (uint8_t i = 0; i < 8; i++) {
      uint8_t mix = (crc ^ b) & 0x01;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      b >>= 1;
    }
  }
  return crc;
}

void CardStore::begin() {
  if (EEPROM.read(_base) != 'P' || EEPROM.read(_base + 1) != 'C') {
    EEPROM.update(_base, 'P');
    EEPROM.update(_base + 1, 'C');
    EEPROM.update(_base + 2, 0);
    clear();
  }
}

int8_t CardStore::find(const uint8_t* uid, uint8_t len) const {
  if (len == 0 || len > UID_MAX) return -1;
  for (uint8_t i = 0; i < CARDS_MAX; i++) {
    uint16_t a = slotAddr(i);
    if (EEPROM.read(a) != len) continue;
    bool same = true;
    for (uint8_t j = 0; j < len && same; j++) same = EEPROM.read(a + 1 + j) == uid[j];
    if (same) return i;
  }
  return -1;
}

bool CardStore::contains(const uint8_t* uid, uint8_t len) const { return find(uid, len) >= 0; }

bool CardStore::add(const uint8_t* uid, uint8_t len) {
  if (len == 0 || len > UID_MAX) return false;
  if (find(uid, len) >= 0) return true;
  for (uint8_t i = 0; i < CARDS_MAX; i++) {
    uint16_t a = slotAddr(i);
    if (EEPROM.read(a) != 0) continue;
    for (uint8_t j = 0; j < len; j++) EEPROM.update(a + 1 + j, uid[j]);
    EEPROM.update(a, len);                       // length last: slot only valid once complete
    return true;
  }
  return false;
}

bool CardStore::remove(const uint8_t* uid, uint8_t len) {
  int8_t i = find(uid, len);
  if (i < 0) return false;
  EEPROM.update(slotAddr(i), 0);
  return true;
}

void CardStore::clear() {
  for (uint8_t i = 0; i < CARDS_MAX; i++) EEPROM.update(slotAddr(i), 0);   // update = no wear if already 0
}

uint8_t CardStore::count() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < CARDS_MAX; i++) if (EEPROM.read(slotAddr(i)) != 0) n++;
  return n;
}

uint8_t CardStore::crc() const {
  uint8_t sum = 0, uid[UID_MAX];
  for (uint8_t i = 0; i < CARDS_MAX; i++) {
    uint16_t a = slotAddr(i);
    uint8_t len = EEPROM.read(a);
    if (!len || len > UID_MAX) continue;
    for (uint8_t j = 0; j < len; j++) uid[j] = EEPROM.read(a + 1 + j);
    sum += cardCrc(len, uid);
  }
  return sum;
}

void CardStore::beginSync(uint8_t count, uint8_t crc) {
  _wantCount = count;
  _wantCrc = crc;
  _n = 0;
  _crc = 0;
  _overflow = false;
  _syncing = true;
}

bool CardStore::stage(const uint8_t* uid, uint8_t len) {
  if (!_syncing || len == 0 || len > UID_MAX) return false;
  if (_n >= CARDS_MAX) { _overflow = true; return false; }
  uint16_t a = stageAddr(_n);
  EEPROM.update(a, len);
  for (uint8_t j = 0; j < len; j++) EEPROM.update(a + 1 + j, uid[j]);
  _crc += cardCrc(len, uid);
  _n++;
  return true;
}

bool CardStore::commit() {
  if (!_syncing) return false;
  _syncing = false;
  if (_overflow || _n != _wantCount || _crc != _wantCrc) return false;   // keep the old list
  for (uint8_t i = 0; i < CARDS_MAX; i++) {
    uint16_t dst = slotAddr(i);
    if (i < _n) {
      uint16_t src = stageAddr(i);
      uint8_t len = EEPROM.read(src);
      bool same = EEPROM.read(dst) == len;
      for (uint8_t j = 0; j < len && same; j++) same = EEPROM.read(dst + 1 + j) == EEPROM.read(src + 1 + j);
      if (same) continue;                        // unchanged slot: no EEPROM wear
      EEPROM.update(dst, 0);                     // slot invalid while it is rewritten
      for (uint8_t j = 0; j < len; j++) EEPROM.update(dst + 1 + j, EEPROM.read(src + 1 + j));
      EEPROM.update(dst, len);
    } else {
      EEPROM.update(dst, 0);
    }
  }
  return true;
}
