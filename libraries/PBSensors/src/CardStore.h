// CardStore.h - owner RFID cards kept in the master's EEPROM (the offline card database).
// The website is the master copy: the ESP syncs every active card UID down to here, so a
// card still opens the box with Wi-Fi or the ESP down. Survives power loss and resets.
//
// EEPROM layout (starting at `base`):
//   [0..1] magic 0x50 0x43 ("PC")   [2] reserved
//   then CARDS_MAX slots of 11 bytes: len(1) + uid(10)   (len 0 = empty slot)
// A second area of the same size (`stageBase`) holds a list while it is being synced, so a
// sync that loses a frame can never delete a card (transactional sync).
#pragma once
#include <Arduino.h>

class CardStore {
 public:
  static const uint8_t CARDS_MAX = 20;
  static const uint8_t UID_MAX = 10;

  CardStore(uint16_t base, uint16_t stageBase) : _base(base), _stage(stageBase) {}

  void begin();                                   // formats the area on first use
  bool contains(const uint8_t* uid, uint8_t len) const;
  bool add(const uint8_t* uid, uint8_t len);      // false if full or invalid (true if already there)
  bool remove(const uint8_t* uid, uint8_t len);
  void clear();
  uint8_t count() const;
  uint8_t crc() const;                            // pbCardsCrc-compatible: sum of per-card CRC-8

  // Transactional full-list sync:
  //   beginSync(count, crc)  - expected list size + CRC (from E_CARD_SYNC)
  //   stage(uid, len)        - each card (E_CARD_ADD), written to the staging area only
  //   commit()               - the staged list replaces the real one only if count + CRC
  //                            match; otherwise the old list is kept and false is returned
  void beginSync(uint8_t count, uint8_t crc);
  bool syncing() const { return _syncing; }
  bool stage(const uint8_t* uid, uint8_t len);
  bool commit();

  static uint16_t size() { return 3 + (uint16_t)CARDS_MAX * (1 + UID_MAX); }

 private:
  int8_t find(const uint8_t* uid, uint8_t len) const;
  uint16_t slotAddr(uint8_t i) const { return _base + 3 + (uint16_t)i * (1 + UID_MAX); }
  uint16_t stageAddr(uint8_t i) const { return _stage + (uint16_t)i * (1 + UID_MAX); }
  uint16_t _base, _stage;
  bool _syncing = false;
  uint8_t _wantCount = 0, _wantCrc = 0, _n = 0, _crc = 0;
  bool _overflow = false;
};
