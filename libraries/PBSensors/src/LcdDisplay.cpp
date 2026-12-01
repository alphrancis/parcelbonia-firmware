#include "LcdDisplay.h"
#include <Wire.h>

// PCF8574 -> HD44780 wiring used by the common blue backpacks:
// P0 = RS, P1 = RW, P2 = EN, P3 = backlight, P4..P7 = D4..D7
#define LCD_RS 0x01
#define LCD_EN 0x04

bool LcdDisplay::begin() {
  delay(50);                       // PCF8574 + HD44780 power-up (> 40 ms) BEFORE the probe;
                                   // probing first found no backpack right after the rail came on
  Wire.begin();
  Wire.setWireTimeout(3000, true); // a backpack holding SDA low can no longer hang the slave
  _addr = 0;
  // PCF8574 backpacks answer at 0x20-0x27, PCF8574A at 0x38-0x3F (set by A0-A2 jumpers).
  // Most common first: 0x27, 0x3F, then the rest.
  const uint8_t candidates[16] = {0x27, 0x3F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
                                  0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E};
  for (uint8_t i = 0; i < 16 && !_addr; i++) {
    Wire.beginTransmission(candidates[i]);
    if (Wire.endTransmission() == 0) _addr = candidates[i];
  }
  if (!_addr) return false;

  expander(_bl);
  write4(0x30); delay(5);          // datasheet 4-bit init sequence
  write4(0x30); delayMicroseconds(150);
  write4(0x30); delayMicroseconds(150);
  write4(0x20);                    // 4-bit mode
  cmd(0x28);                       // 2 lines, 5x8 font
  cmd(0x0C);                       // display on, cursor off
  cmd(0x06);                       // entry mode: increment
  clear();
  return true;
}

void LcdDisplay::end() {
  _addr = 0;
  _shown[0][0] = _shown[1][0] = 0;
}

void LcdDisplay::clear() {
  if (!_addr) return;
  cmd(0x01);
  delay(2);
  memset(_shown, 0, sizeof _shown);
}

void LcdDisplay::backlight(bool on) {
  _bl = on ? 0x08 : 0;
  if (_addr) expander(_bl);
}

void LcdDisplay::print(uint8_t row, const char* text) {
  if (!_addr || row > 1) return;
  char line[17];
  uint8_t i = 0;
  for (; i < 16 && text[i]; i++) line[i] = text[i];
  for (; i < 16; i++) line[i] = ' ';
  line[16] = 0;
  if (strcmp(line, _shown[row]) == 0) return;
  memcpy(_shown[row], line, 17);
  cmd(0x80 | (row ? 0x40 : 0x00));
  for (i = 0; i < 16; i++) data(line[i]);
}

void LcdDisplay::cmd(uint8_t c) { send(c, 0); if (c < 4) delay(2); }
void LcdDisplay::data(uint8_t d) { send(d, LCD_RS); }

void LcdDisplay::send(uint8_t v, uint8_t rs) {
  write4((v & 0xF0) | rs);
  write4(((v << 4) & 0xF0) | rs);
}

void LcdDisplay::write4(uint8_t nibble) {
  expander(nibble | _bl | LCD_EN);
  delayMicroseconds(1);
  expander((nibble | _bl) & ~LCD_EN);
  delayMicroseconds(50);
}

void LcdDisplay::expander(uint8_t v) {
  Wire.beginTransmission(_addr);
  Wire.write(v);
  Wire.endTransmission();
}
