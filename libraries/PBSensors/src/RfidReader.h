// RfidReader.h - MFRC522 (RC522) card reader on SPI, powered from the switched Q1 rail.
// Uses the "MFRC522" library (GithubCommunity) for the radio protocol.
// While the rail is off, every SPI line and RST are released (INPUT) so nothing
// back-powers the module through its I/O pins.
#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <MFRC522.h>

class RfidReader {
 public:
  RfidReader(uint8_t ssPin, uint8_t rstPin, uint8_t sckPin = 13, uint8_t mosiPin = 11,
             uint8_t misoPin = 12);

  void begin();                  // starts unpowered
  void powered(bool on);         // call when the shared rail is switched; init happens in update()
  bool ready() const { return _ready; }
  bool alive();                  // VersionReg answers (wiring / power check)

  // Non-blocking: true once per new card. The same card is not reported again until it has
  // been away for repeatMs.
  bool poll(uint8_t* uid, uint8_t& len);
  void update();                 // finishes the power-up (needs ~50 ms after the rail turns on)

 private:
  MFRC522 _mfrc;
  uint8_t _ss, _rst, _sck, _mosi, _miso;
  bool _powered = false, _ready = false;
  uint32_t _onAt = 0, _lastSeen = 0, _lastPoll = 0;
  uint8_t _lastUid[10];
  uint8_t _lastLen = 0;
};
