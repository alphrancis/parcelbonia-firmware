// LcdDisplay.h - 16x2 HD44780 LCD behind a PCF8574 I2C backpack (no external library).
// The common LiquidCrystal_I2C library waits up to 1 s inside begin(); this driver keeps
// every wait <= 50 ms (guideline) and finds the backpack at any PCF8574/PCF8574A address (0x20-0x27, 0x38-0x3F) by itself.
// The LCD's 5 V comes from a MOSFET (UI_PWR_EN), so after power-up begin() must run again.
#pragma once
#include <Arduino.h>

class LcdDisplay {
 public:
  LcdDisplay() {}

  bool begin();                         // probe all backpack addresses, init 4-bit mode; false if absent
  bool present() const { return _addr != 0; }
  uint8_t address() const { return _addr; }

  void print(uint8_t row, const char* text);   // writes a full 16-char row (pads with spaces)
  void clear();
  void backlight(bool on);
  void end();                           // release I2C before the LCD rail is switched off

 private:
  void cmd(uint8_t c);
  void data(uint8_t d);
  void send(uint8_t v, uint8_t rs);
  void write4(uint8_t nibble);
  void expander(uint8_t v);
  uint8_t _addr = 0;
  uint8_t _bl = 0x08;                   // backlight bit on the PCF8574
  char _shown[2][17] = {{0}, {0}};      // skip rewriting unchanged rows (no flicker)
};
