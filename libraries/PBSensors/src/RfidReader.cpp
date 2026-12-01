#include "RfidReader.h"

RfidReader::RfidReader(uint8_t ss, uint8_t rst, uint8_t sck, uint8_t mosi, uint8_t miso)
    : _mfrc(ss, rst), _ss(ss), _rst(rst), _sck(sck), _mosi(mosi), _miso(miso) {}

void RfidReader::begin() { powered(false); }

void RfidReader::powered(bool on) {
  if (on == _powered) return;
  _powered = on;
  _ready = false;
  if (on) {
    _onAt = millis();
  } else {
    SPI.end();
    pinMode(_ss, INPUT); pinMode(_rst, INPUT);
    pinMode(_sck, INPUT); pinMode(_mosi, INPUT); pinMode(_miso, INPUT);
  }
}

void RfidReader::update() {
  if (!_powered || _ready || millis() - _onAt < 50) return;   // let the rail settle
  digitalWrite(_ss, HIGH);
  pinMode(_ss, OUTPUT);
  SPI.begin();
  _mfrc.PCD_Init();          // library: hard reset, <= 50 ms
  _ready = true;
}

bool RfidReader::alive() {
  if (!_ready) return false;
  uint8_t v = _mfrc.PCD_ReadRegister(MFRC522::VersionReg);
  return v != 0x00 && v != 0xFF;
}

bool RfidReader::poll(uint8_t* uid, uint8_t& len) {
  if (!_ready) return false;
  uint32_t now = millis();
  if (now - _lastPoll < 100) return false;          // 10 polls/s is plenty
  _lastPoll = now;

  if (!_mfrc.PICC_IsNewCardPresent() || !_mfrc.PICC_ReadCardSerial()) return false;
  uint8_t n = _mfrc.uid.size;
  if (n > 10) n = 10;
  bool same = (n == _lastLen) && memcmp(_mfrc.uid.uidByte, _lastUid, n) == 0;
  bool repeat = same && now - _lastSeen < 2000;
  _lastSeen = now;
  memcpy(_lastUid, _mfrc.uid.uidByte, n);
  _lastLen = n;
  _mfrc.PICC_HaltA();
  _mfrc.PCD_StopCrypto1();
  if (repeat) return false;                         // card still held on the reader
  memcpy(uid, _mfrc.uid.uidByte, n);
  len = n;
  return true;
}
