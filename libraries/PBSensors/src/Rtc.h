// Rtc.h - DS3231 real-time clock + its internal temperature sensor (used for the fan).
// The module's VCC comes straight from a master pin (RTC_PWR, A1), so it is powered only
// while being read; the coin cell keeps time in between.
// No external library: talks to the DS3231 registers over Wire.
#pragma once
#include <Arduino.h>

struct DateTime {
  uint16_t year;   // 2000..2099
  uint8_t month, day, hour, minute, second;
};

class Rtc {
 public:
  explicit Rtc(uint8_t powerPin, uint16_t bootMs = 5);

  void begin();            // starts unpowered
  void powerOn();
  void powerOff();         // also releases SDA/SCL so nothing back-powers the module
  bool isPowered() const { return _powered; }
  bool ready() const;      // powered and boot time passed

  bool read(DateTime& t);          // false if the DS3231 does not answer
  bool readUnix(uint32_t& unixTime);
  bool setUnix(uint32_t unixTime); // e.g. from NTP via the ESP
  bool readTempC10(int16_t& tempC10);   // 0.25 C resolution, x10
  bool lostPower(bool& lost);      // OSF flag: time invalid after the coin cell died

  static uint32_t toUnix(const DateTime& t);
  static void fromUnix(uint32_t unixTime, DateTime& t);

 private:
  bool readRegs(uint8_t reg, uint8_t* buf, uint8_t n);
  bool writeRegs(uint8_t reg, const uint8_t* buf, uint8_t n);
  uint8_t _pwr;
  uint16_t _boot;
  bool _powered = false;
  uint32_t _onAt = 0;
};
