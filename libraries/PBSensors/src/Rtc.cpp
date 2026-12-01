#include "Rtc.h"
#include <Wire.h>

static const uint8_t DS3231_ADDR = 0x68;
static uint8_t bcd2bin(uint8_t v) { return (v & 0x0F) + 10 * (v >> 4); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

Rtc::Rtc(uint8_t powerPin, uint16_t bootMs) : _pwr(powerPin), _boot(bootMs) {}

void Rtc::begin() {
  digitalWrite(_pwr, LOW);
  pinMode(_pwr, OUTPUT);
  powerOff();
}

void Rtc::powerOn() {
  digitalWrite(_pwr, HIGH);
  Wire.begin();
  Wire.setClock(100000);
  Wire.setWireTimeout(3000, true);  // never hang the loop if the module is missing
  _powered = true;
  _onAt = millis();
}

void Rtc::powerOff() {
  Wire.end();
  // SDA/SCL: input, no pull-up -> no current into the unpowered module
  pinMode(SDA, INPUT);
  digitalWrite(SDA, LOW);
  pinMode(SCL, INPUT);
  digitalWrite(SCL, LOW);
  digitalWrite(_pwr, LOW);
  _powered = false;
}

bool Rtc::ready() const { return _powered && millis() - _onAt >= _boot; }

bool Rtc::readRegs(uint8_t reg, uint8_t* buf, uint8_t n) {
  if (!ready()) return false;
  Wire.beginTransmission(DS3231_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(DS3231_ADDR, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

bool Rtc::writeRegs(uint8_t reg, const uint8_t* buf, uint8_t n) {
  if (!ready()) return false;
  Wire.beginTransmission(DS3231_ADDR);
  Wire.write(reg);
  for (uint8_t i = 0; i < n; i++) Wire.write(buf[i]);
  return Wire.endTransmission() == 0;
}

bool Rtc::read(DateTime& t) {
  uint8_t r[7];
  if (!readRegs(0x00, r, 7)) return false;
  t.second = bcd2bin(r[0] & 0x7F);
  t.minute = bcd2bin(r[1] & 0x7F);
  t.hour = bcd2bin(r[2] & 0x3F);  // 24 h mode (setUnix always writes 24 h)
  t.day = bcd2bin(r[4] & 0x3F);
  t.month = bcd2bin(r[5] & 0x1F);
  t.year = 2000 + bcd2bin(r[6]);
  return true;
}

bool Rtc::readUnix(uint32_t& unixTime) {
  DateTime t;
  if (!read(t)) return false;
  unixTime = toUnix(t);
  return true;
}

bool Rtc::setUnix(uint32_t unixTime) {
  DateTime t;
  fromUnix(unixTime, t);
  uint8_t r[7] = {bin2bcd(t.second), bin2bcd(t.minute), bin2bcd(t.hour), 1,
                  bin2bcd(t.day),    bin2bcd(t.month),  bin2bcd(t.year - 2000)};
  if (!writeRegs(0x00, r, 7)) return false;
  // control: oscillator on battery (EOSC=0), INTCN=1, no square wave
  uint8_t ctrl = 0x1C;
  if (!writeRegs(0x0E, &ctrl, 1)) return false;
  uint8_t status;
  if (!readRegs(0x0F, &status, 1)) return false;
  status &= ~0x80;  // clear OSF: time is valid now
  return writeRegs(0x0F, &status, 1);
}

bool Rtc::readTempC10(int16_t& tempC10) {
  uint8_t r[2];
  if (!readRegs(0x11, r, 2)) return false;
  int16_t quarter = ((int8_t)r[0]) * 4 + (r[1] >> 6);  // 0.25 C steps
  tempC10 = quarter * 10 / 4;
  return true;
}

bool Rtc::lostPower(bool& lost) {
  uint8_t status;
  if (!readRegs(0x0F, &status, 1)) return false;
  lost = status & 0x80;
  return true;
}

// ---- unix time <-> calendar (UTC, 2000..2099) ---------------------------------
uint32_t Rtc::toUnix(const DateTime& t) {
  static const uint16_t cumDays[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  uint16_t y = t.year - 2000;
  uint32_t days = y * 365UL + (y + 3) / 4 + cumDays[t.month - 1] + t.day - 1;
  if (t.month > 2 && (y % 4) == 0) days++;
  return 946684800UL + days * 86400UL + t.hour * 3600UL + t.minute * 60UL + t.second;
}

void Rtc::fromUnix(uint32_t unixTime, DateTime& t) {
  uint32_t secs = unixTime - 946684800UL;  // since 2000-01-01
  t.second = secs % 60; secs /= 60;
  t.minute = secs % 60; secs /= 60;
  t.hour = secs % 24;
  uint32_t days = secs / 24;
  uint16_t y = 0;
  while (true) {
    uint16_t len = (y % 4 == 0) ? 366 : 365;
    if (days < len) break;
    days -= len;
    y++;
  }
  t.year = 2000 + y;
  static const uint8_t mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  uint8_t m = 0;
  while (true) {
    uint8_t len = mdays[m] + ((m == 1 && y % 4 == 0) ? 1 : 0);
    if (days < len) break;
    days -= len;
    m++;
  }
  t.month = m + 1;
  t.day = days + 1;
}
