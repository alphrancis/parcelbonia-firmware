// Pins.h - SLAVE (5 V Arduino Pro Mini, U2). Matches embedded.kicad_sch / built PCB.
#pragma once
#include <Arduino.h>

namespace Pin {
// link to master (through BSS138 shifter U7)
constexpr uint8_t LINK_RX    = 0;   // RXI  <- master D6
constexpr uint8_t LINK_TX    = 1;   // TXO  -> master D5
constexpr uint8_t SLAVE_WAKE = 2;   // INT0 <- master D4 (LOW = wake)

// outputs
constexpr uint8_t SOL_EN     = 3;   // HIGH = unlock (Q7 -> Q6, VBAT)
constexpr uint8_t HX_PWR_EN  = 4;   // LOW  = HX711 powered (Q3, P-MOSFET)
constexpr uint8_t UI_PWR_EN  = 13;  // LOW  = LCD powered  (Q2, P-MOSFET)
constexpr uint8_t LED_EN     = A2;  // LOW  = LED strip on (Q4, P-MOSFET)
constexpr uint8_t FAN_EN     = A3;  // LOW  = fan on       (Q5, P-MOSFET)

// HX711 load cell
constexpr uint8_t HX_DT      = A1;
constexpr uint8_t HX_SCK     = 6;

// 4x4 keypad
constexpr uint8_t KP_R1 = A0, KP_R2 = 11, KP_R3 = 12, KP_R4 = 10;
constexpr uint8_t KP_C1 = 5, KP_C2 = 7, KP_C3 = 8, KP_C4 = 9;

// LCD (I2C)
constexpr uint8_t LCD_SDA    = A4;
constexpr uint8_t LCD_SCL    = A5;
}  // namespace Pin
