// Protocol.h - message format shared by master, slave and ESP (ESP-01S or ESP32).
// Frame:  0xA5 | LEN | CMD | payload[LEN-1] | CRC8
//   LEN  = 1 + payload length (CMD byte included), payload max PB_MAX_PAYLOAD
//   CRC8 = Dallas/Maxim CRC-8 over LEN, CMD and payload
// All multi-byte fields are little-endian (AVR, ESP8266 and ESP32 are all little-endian,
// so the packed structs below are sent as raw bytes).
//
// Website modes (CpE 414 guideline) and the messages that serve them:
//   AUTO        live dashboard  -> E_READINGS every 2 s while awake
//               data logging    -> E_LOG every logInterval (default 3 min), RTC-stamped
//               events          -> E_EVENT (door, parcel, RFID, rider code ...), RTC-stamped
//   MAINTENANCE sensor check    -> ESP sends E_SENSOR_CHECK, master replies E_READINGS
//               actuator control-> ESP sends E_ACTUATE(device, value), master replies E_ACK
//   SLEEP       sleep command   -> ESP sends E_SET_MODE(MODE_SLEEP); master tells the slave,
//                                  replies E_MODE_STATE(SLEEP) and both enter PWR_DOWN
//               wake command    -> ESP pulls its wake pin LOW (hardware interrupt, master D2),
//                                  master wakes the slave and sends E_MODE_STATE(AUTO, awake)
//               sleep log       -> ESP stores start / wake / duration (RTC time from master)
#pragma once
#include <Arduino.h>

#define PB_FRAME_START 0xA5
#define PB_MAX_PAYLOAD 24
#define PB_UID_MAX     10      // MFRC522 UIDs are 4, 7 or 10 bytes

// ---- modes: enum + switch-case in every main .ino (guideline) --------------------------
enum SystemMode : uint8_t {
  MODE_AUTO        = 0,
  MODE_MAINTENANCE = 1,
  MODE_SLEEP       = 2,
};

// why the mode changed (lets the ESP decide who writes the sleep log)
enum ModeReason : uint8_t {
  BY_BOOT   = 0,   // master just powered up / reset
  BY_BUTTON = 1,   // SW3 mode button on the board
  BY_REMOTE = 2,   // website / app via the ESP
  BY_WAKE   = 3,   // woke from SLEEP (D2 interrupt: ESP wake pulse or SW3)
  BY_DOOR   = 4,   // woke from SLEEP because the door was opened (INT1, reed)
  BY_WATCHDOG = 5, // master restarted by its watchdog (treated like BY_BOOT)
};

// ---- output devices the website can switch -----------------------------------------------
enum DeviceId : uint8_t {
  DEV_SOLENOID = 1,  // value: unlock ms (0 = lock)
  DEV_LED      = 2,  // value: 0/1
  DEV_FAN      = 3,  // value: 0/1
  DEV_LCD      = 4,  // value: 0/1 (backlight + power)
  DEV_SPEAKER  = 5,  // value: track number (0 = stop)
  DEV_VOLUME   = 6,  // value: DFPlayer volume 0..30 (saved in the master's EEPROM)
};

// ---- sensors the website can read on request (MAINTENANCE sensor check) ------------------
enum SensorId : uint8_t {
  SEN_ALL      = 0,
  SEN_PRESENCE = 1,  // IR
  SEN_WEIGHT   = 2,  // load cell
  SEN_DOOR     = 3,  // reed
  SEN_BATTERY  = 4,
  SEN_TEMP     = 5,  // DS3231
};

// ---- master <-> slave --------------------------------------------------------------------
enum SlaveCmd : uint8_t {
  // master -> slave
  S_PING       = 0x01,
  S_ACTUATE    = 0x10,  // payload: DeviceId(1) + value(2)
  S_LCD_TEXT   = 0x14,  // payload: row(1) + text (<= 16 chars, no terminator)
  S_READ       = 0x16,  // request a SlaveSnapshot
  S_TARE       = 0x17,  // zero the load cell (box must be empty)
  S_SET_MODE   = 0x18,  // payload: SystemMode (slave enters PWR_DOWN on MODE_SLEEP)
  S_CALIBRATE  = 0x19,  // payload: known weight in grams (uint16) now on the scale
  // slave -> master
  S_PONG       = 0x81,
  S_KEY        = 0x82,  // payload: key char
  S_SNAPSHOT   = 0x83,  // payload: SlaveSnapshot
  S_ACK        = 0x8F,  // payload: cmd(1) + ok(1)
};

// ---- master <-> ESP ------------------------------------------------------------------------
enum EspCmd : uint8_t {
  // both directions
  E_PING         = 0x01,
  E_PONG         = 0x81,
  // master -> ESP
  E_READINGS     = 0x20,  // payload: Readings  (live dashboard / sensor check)
  E_LOG          = 0x21,  // payload: Readings  (periodic data log)
  E_EVENT        = 0x22,  // payload: EventMsg
  E_MODE_STATE   = 0x23,  // payload: ModeState
  E_TIME_REQ     = 0x24,  // master's RTC is not set: please send E_TIME
  E_CARD_INFO    = 0x25,  // payload: CardInfo, every 10 s + after each card change
  E_ACK          = 0x8F,  // payload: cmd(1) + result(1). Both directions: the ESP
                          // acknowledges E_LOG with E_ACK{E_LOG,1} once the row is stored
  // ESP -> master
  E_SET_MODE     = 0xA0,  // payload: SystemMode
  E_SENSOR_CHECK = 0xA1,  // payload: SensorId
  E_ACTUATE      = 0xA2,  // payload: DeviceId(1) + value(2)
  E_LCD_MSG      = 0xA3,  // payload: row(1) + text (<= 16 chars). Row 0 then row 1 = 32-char message
  E_TIME         = 0xA4,  // payload: unix time(4) UTC, from NTP -> sets the RTC
  E_CONFIG       = 0xA5,  // payload: Config
  E_CARD_SYNC    = 0xA6,  // payload: count(1) + pbCardsCrc(1) of the whole list. Starts a
                          // transactional sync: the master stages the cards that follow
  E_CARD_ADD     = 0xA7,  // payload: len(1) + uid[len]
  E_CARD_DEL     = 0xA8,  // payload: len(1) + uid[len]
  E_ENROLL       = 0xA9,  // payload: seconds(1) - next scanned card is reported as EV_ENROLLED
  E_CARD_SYNC_END= 0xAA,  // end of the list: the staged list replaces the EEPROM list ONLY
                          // if count + CRC match E_CARD_SYNC (E_ACK result 1), else E_ACK 0
  E_TEST         = 0xAB,  // MAINTENANCE input test: target(1) TestTarget + seconds(1)
};

enum TestTarget : uint8_t {
  TEST_STOP   = 0,
  TEST_RFID   = 1,   // reader becomes a scanner: UID shown on LCD + website, no unlocking
  TEST_KEYPAD = 2,   // every key shown on LCD + website
};

enum EventType : uint8_t {
  EV_DOOR_OPENED     = 1,
  EV_DOOR_CLOSED     = 2,
  EV_PARCEL_IN       = 3,   // data: weight delta grams (int32)
  EV_PARCEL_REMOVED  = 4,   // data: weight delta grams (int32)
  EV_RFID_OK         = 5,   // data: len + uid
  EV_RFID_DENIED     = 6,   // data: len + uid
  EV_PIN_OK          = 7,   // rider TOTP accepted
  EV_PIN_DENIED      = 8,
  EV_LOW_BATTERY     = 9,   // data: mV (uint16)
  EV_ENROLLED        = 10,  // data: len + uid
  EV_REMOTE_UNLOCK   = 11,
  EV_FORCED_OPEN     = 12,  // door opened while locked
  EV_NO_PARCEL       = 13,  // rider opened + closed but nothing was detected
  EV_KEY             = 14,  // data: key char (MAINTENANCE keypad test only)
  EV_LOCKOUT         = 15,  // too many wrong codes; data: seconds (uint8)
  EV_UNLOCK_TIMEOUT  = 16,  // unlocked but the door was never opened
  EV_RFID_SCAN       = 17,  // data: len + uid + enrolled(1)  (reader test, no unlock)
  EV_CARD_FULL       = 18,  // enroll failed, card memory full
  EV_SENSOR_CHECK    = 19,  // data: SensorId (website "Check" button answered)
  EV_TEST            = 20,  // data: TestTarget + running(1)  (test started / ended)
  EV_SLAVE_FAIL      = 21,  // slave did not answer the wake handshake
};

// One snapshot of every sensor and output state.
struct __attribute__((packed)) Readings {
  uint32_t unixTime;    // DS3231 time (UTC); 0 = clock not set
  int32_t  weightG;     // load cell, grams (net, after tare)
  uint16_t batteryMv;   // A6 divider
  int16_t  tempC10;     // DS3231 temperature x10
  uint8_t  doorOpen;    // reed
  uint8_t  irBlocked;   // IR sensor (parcel present)
  uint8_t  locked;      // 1 = solenoid de-energised (locked)
  uint8_t  ledOn;
  uint8_t  fanOn;
  uint8_t  lcdOn;
  uint8_t  mode;        // SystemMode
  uint8_t  batteryPct;
  uint8_t  flags;       // RF_* bits
};
enum ReadingFlags : uint8_t {
  RF_RTC_OK   = 0x01,   // clock valid
  RF_SLAVE_OK = 0x02,   // slave answered in the last few seconds
  RF_PARCEL   = 0x04,   // master believes a parcel is in the box
  RF_SCALE_OK = 0x08,   // HX711 load cell is answering
  RF_SIM_WEIGHT = 0x10, // weight is SIMULATED (demo mode), not measured
};

struct __attribute__((packed)) SlaveSnapshot {
  int32_t weightG;
  uint8_t locked;
  uint8_t ledOn;
  uint8_t fanOn;
  uint8_t lcdOn;
  uint8_t scaleOk;      // HX711 answering
};

struct __attribute__((packed)) EventMsg {
  uint8_t  type;        // EventType
  uint32_t unixTime;    // RTC time of the event (0 = clock not set)
  uint8_t  data[13];
};

struct __attribute__((packed)) ModeState {
  uint8_t  mode;        // SystemMode
  uint8_t  awake;
  uint8_t  reason;      // ModeReason
  uint32_t unixTime;
  uint8_t  changed;     // 0 = same-mode confirmation only (the ESP writes no log row)
};

struct __attribute__((packed)) CardInfo {
  uint8_t  count;       // cards in the master's EEPROM
  uint8_t  crc;         // pbCardsCrc over those cards
  uint16_t slaveCrcErrors;  // frames dropped by CRC on the master<->slave link
  uint16_t espCrcErrors;    // frames dropped by CRC on the master<->ESP link
};

struct __attribute__((packed)) Config {
  uint16_t logIntervalS;  // data log period (website: 180/240/300 s)
  uint8_t  autoLockS;     // window to open the door after an unlock (5/10/30 s)
  int16_t  fanOnC10;      // fan ON at/above this temperature x10
  int16_t  fanOffC10;     // fan OFF at/below this temperature x10
};

static_assert(sizeof(Readings) <= PB_MAX_PAYLOAD, "Readings too big for one frame");
static_assert(sizeof(EventMsg) <= PB_MAX_PAYLOAD, "EventMsg too big for one frame");
static_assert(sizeof(SlaveSnapshot) <= PB_MAX_PAYLOAD, "SlaveSnapshot too big");

inline uint8_t pbCrc8(const uint8_t* data, uint8_t len) {
  uint8_t crc = 0;
  while (len--) {
    uint8_t b = *data++;
    for (uint8_t i = 0; i < 8; i++) {
      uint8_t mix = (crc ^ b) & 0x01;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      b >>= 1;
    }
  }
  return crc;
}

// CRC of a card list that does not depend on the order of the cards (the master's EEPROM
// slots and the ESP's list are not in the same order): sum of pbCrc8(len + uid) per card.
inline uint8_t pbCardCrc(const uint8_t* uid, uint8_t len) {
  uint8_t crc = pbCrc8(&len, 1);
  // continue the same CRC over the uid bytes
  while (len--) {
    uint8_t b = *uid++;
    for (uint8_t i = 0; i < 8; i++) {
      uint8_t mix = (crc ^ b) & 0x01;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      b >>= 1;
    }
  }
  return crc;
}
// pbCardsCrc = (uint8_t) sum of pbCardCrc() over every card (0 for an empty list)
