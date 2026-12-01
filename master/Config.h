// Config.h - MASTER settings that are not pins.
#pragma once
#include <Arduino.h>

namespace Cfg {
// ---- rider code (TOTP) ---------------------------------------------------------------------
// RFC 6238, HMAC-SHA1, 30 s step, 6 digits. SAME secret as the website (totp.js) and the app.
// Base32: ZV7J7I36YOBOIV7PLARMTPXVKYPJ5TWE
const uint8_t RIDER_SECRET[20] = {
    0xCD, 0x7E, 0x9F, 0xA3, 0x7E, 0xC3, 0x82, 0xE4, 0x57, 0xEF,
    0x58, 0x22, 0xC9, 0xBE, 0xF5, 0x56, 0x1E, 0x9E, 0xCE, 0xC4,
};
constexpr uint8_t  TOTP_WINDOW      = 1;      // accept previous / next 30 s code (clock drift)
constexpr uint8_t  CODE_DIGITS      = 6;
constexpr uint8_t  MAX_WRONG_CODES  = 3;      // 3 wrong codes in a row ...
constexpr uint8_t  LOCKOUT_S        = 30;     // ... = keypad locked, LCD counts down 30 s
constexpr uint16_t CODE_IDLE_MS     = 15000;  // half-typed code is cleared after this

// ---- door / parcel -------------------------------------------------------------------------
constexpr uint16_t UNLOCK_MAX_MS    = 5000;   // solenoid on-time cap (coil limit, Solenoid class)
constexpr int32_t  PARCEL_MIN_G     = 50;     // weight change that counts as a parcel
constexpr uint16_t PARCEL_STABLE_MS = 1500;   // IR + weight must agree this long to log delivered/retrieved
constexpr uint16_t SETTLE_MS        = 2500;   // wait after the door closes before judging
constexpr uint8_t  ENROLL_DEFAULT_S = 30;
constexpr uint16_t CAL_WEIGHT_G     = 500;    // MAINTENANCE: B = zero scale (D is dead),
                                              // C = calibrate with this known weight on the scale

// ---- defaults until the website sends its config (kept in EEPROM afterwards) ----------------
constexpr uint16_t LOG_INTERVAL_S   = 180;    // 3-minute data log (guideline)
constexpr uint8_t  AUTO_LOCK_S      = 10;     // window to open the door after an unlock
constexpr int16_t  FAN_ON_C10       = 400;    // fan on at >= 40.0 C
constexpr int16_t  FAN_OFF_C10      = 370;    // fan off at <= 37.0 C

// ---- timing -----------------------------------------------------------------------------------
constexpr uint16_t READINGS_MS      = 2000;   // live dashboard
constexpr uint16_t SLAVE_POLL_MS    = 1000;   // S_READ
constexpr uint32_t RTC_READ_MS      = 60000;  // DS3231 time + temperature (RTC powered ~10 ms)
constexpr uint16_t BATTERY_MS       = 10000;
constexpr uint16_t TIME_REQ_MS      = 30000;  // ask the ESP for NTP time while the clock is unset
constexpr uint16_t BUTTON_MIN_MS    = 60;     // shorter LOW = ESP wake pulse / bounce
constexpr uint16_t BUTTON_HOLD_MS   = 2000;   // hold = SLEEP
constexpr uint32_t MIN_VALID_UNIX   = 1735689600UL;   // 2025-01-01: older = clock not set
constexpr uint16_t CARD_INFO_MS     = 10000;  // E_CARD_INFO (count + CRC) to the ESP
constexpr uint16_t LCD_REDRAW_MS    = 5000;   // safety redraw: both LCD rows re-sent
constexpr uint8_t  LCD_GAP_MS       = 10;     // min gap between two LCD frames to the slave
constexpr uint16_t LOG_RETRY_MS     = 1000;   // E_LOG re-sent until the ESP ACKs it ...
constexpr uint8_t  LOG_RETRIES      = 3;      // ... at most this many times


// ---- DFPlayer tracks: SD card /mp3/0001.mp3 ... -------------------------------------------
enum Track : uint8_t {
  TRACK_GRANTED = 1,   // "Welcome" / door unlocked
  TRACK_DENIED  = 2,   // wrong card or code
  TRACK_PARCEL  = 3,   // "Parcel received, thank you"
  TRACK_BEEP    = 4,   // short beep: key press / mode change
  TRACK_ALERT   = 5,   // door forced / lockout
};
constexpr uint32_t DOOR_OPEN_WARN_MS = 10000UL;   // door still open this long -> play 0003.mp3
constexpr uint8_t VOLUME = 30;             // 0..30 (30 = max)

// ---- EEPROM layout --------------------------------------------------------------------------
constexpr uint16_t EE_CARDS  = 0;           // CardStore (223 bytes)
constexpr uint16_t EE_CONFIG = 256;         // 'C' + Config struct
constexpr uint16_t EE_VOLUME = 300;         // 'V' + volume (website set-volume)
constexpr uint16_t EE_STAGE  = 512;         // CardStore staging area for a sync (220 bytes)
}  // namespace Cfg
