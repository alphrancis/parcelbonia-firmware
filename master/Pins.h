// Pins.h - MASTER (3.3 V Arduino Pro Mini, U3). Matches embedded.kicad_sch / built PCB.
#pragma once
#include <Arduino.h>

namespace Pin {
// ESP-01 on the hardware UART (also the J10 programming header)
constexpr uint8_t ESP_RX_IN   = 0;   // RXI <- ESP TX (via R2)
constexpr uint8_t ESP_TX_OUT  = 1;   // TXO -> ESP RX (via R1)
constexpr uint8_t ESP_WAKE    = 2;   // INT0 <- ESP GPIO2 / SW3 button (LOW = wake)

constexpr uint8_t REED        = 3;   // INT1, door reed switch
constexpr uint8_t SLAVE_WAKE  = 4;   // -> slave D2 (LOW = wake)
constexpr uint8_t LINK_RX     = 5;   // SoftwareSerial RX <- slave TXO
constexpr uint8_t LINK_TX     = 6;   // SoftwareSerial TX -> slave RXI
constexpr uint8_t IR_OUT      = 7;   // IR obstacle sensor output
constexpr uint8_t REED_PWR    = 8;   // powers the reed switch only while reading
constexpr uint8_t RFID_PWR_EN = 9;   // LOW = RFID + DFPlayer + IR powered (Q1, P-MOSFET)

// RC522 RFID (SPI)
constexpr uint8_t RC_SS       = 10;
constexpr uint8_t RC_MOSI     = 11;
constexpr uint8_t RC_MISO     = 12;
constexpr uint8_t RC_SCK      = 13;
constexpr uint8_t RC_RST      = A0;

constexpr uint8_t RTC_PWR     = A1;  // HIGH = DS3231 powered (pin supplies it directly)
constexpr uint8_t DF_TX       = A2;  // SoftwareSerial TX -> DFPlayer RX (via R4)
constexpr uint8_t RTC_SDA     = A4;
constexpr uint8_t RTC_SCL     = A5;
constexpr uint8_t BAT_SENSE   = A6;  // analog only; 100k/20k divider -> x6.0

constexpr uint8_t UNUSED[]    = {A3};
}  // namespace Pin
