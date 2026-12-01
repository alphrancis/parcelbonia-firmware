// =============================================================================
// Parcelbonia - MASTER (3.3 V Pro Mini, 8 MHz)  "the brain"
//
// Decides everything: modes, owner RFID access, rider code (TOTP) access, parcel
// detection, fan control, logging with DS3231 time, sleep / wake.
//   ESP (ESP32 now, ESP-01S later) : hardware Serial 9600, PBComm frames
//   slave (keypad, LCD, load cell, solenoid, LED, fan) : SoftwareSerial D5/D6, PBComm frames
//
// Modes (enum SystemMode + switch-case):
//   AUTO        normal operation: cards / rider code open the box, parcels are detected,
//               live readings every 2 s, data log every 3 min (RTC-stamped)
//   MAINTENANCE automatic operation paused; website reads sensors and switches outputs
//   SLEEP       slave + master in PWR_DOWN; wake = D2 LOW (ESP wake pin or SW3)
// Mode switching: SW3 (hardware interrupt INT0) and the website (via the ESP).
//   SW3 short press (>= 60 ms) = AUTO <-> MAINTENANCE, hold >= 2 s = SLEEP,
//   any press while asleep = wake -> AUTO. Only SW3 and the website (ESP wake pulse on D2)
//   wake the box; the door does not.
// No watchdog: the stock Pro Mini bootloader does not switch it off after a watchdog reset,
// so one timeout would reset the board in a loop (dead until power-cycled).
//
// Board: "Arduino Pro or Pro Mini", ATmega328P (3.3V, 8 MHz).
// Flash with the ESP removed (it shares the UART).
// =============================================================================
#include <avr/sleep.h>
#include <EEPROM.h>
#include <SoftwareSerial.h>
#include <PBSensors.h>   // sensor library (all sensors + I/O devices)
#include <PBComm.h>      // communication protocol library
#include "Pins.h"
#include "Config.h"

// ---------------------------------------------------------------- devices
SoftwareSerial slaveSerial(Pin::LINK_RX, Pin::LINK_TX);
Link esp(Serial);
Link slave(slaveSerial);

OutputSwitch rail(Pin::RFID_PWR_EN, /*activeLow=*/true, /*startOn=*/true);  // RFID+IR+DFPlayer
// TESTED ON THE BOX: this reed reads inverted (contact open when the door is closed),
// so false is correct here. Judge it on the LCD (live), not the website while asleep.
ReedSensor door(Pin::REED, Pin::REED_PWR, /*closedMeansDoorClosed=*/false);
IrSensor ir(Pin::IR_OUT);
Battery battery(Pin::BAT_SENSE);
Rtc rtc(Pin::RTC_PWR);
RfidReader rfid(Pin::RC_SS, Pin::RC_RST);
DfPlayer audio(Pin::DF_TX);
CardStore cards(Cfg::EE_CARDS, Cfg::EE_STAGE);
Totp rider(Cfg::RIDER_SECRET, sizeof(Cfg::RIDER_SECRET), 30, Cfg::CODE_DIGITS, /*noZero=*/true);

// ---------------------------------------------------------------- state
SystemMode mode = MODE_AUTO;
ModeReason sleepReason = BY_REMOTE;

Config cfg = {Cfg::LOG_INTERVAL_S, Cfg::AUTO_LOCK_S, Cfg::FAN_ON_C10, Cfg::FAN_OFF_C10};

// clock: DS3231 read once a minute, seconds in between counted with millis()
uint32_t clockBase = 0, clockBaseMs = 0;
bool clockOk = false;
int16_t tempC10 = 0;

// slave
SlaveSnapshot snap = {0, 1, 0, 0, 1, 0};
bool fanWanted = false;
char lcdShown[2][17];
uint32_t slaveEpoch = 0;               // frames older than this (before the last wake) don't count
bool slaveUp = false;                  // cleared when the slave goes silent or the box sleeps
uint32_t lastSReadMs = 0, lastLcdMs = 0;
bool ledOverride = false;              // website set-state led wins until the door changes
int8_t ledSent = -1;                   // LED state last sent (-1 = unknown, resend)

// data log: RTC-aligned, re-sent until the ESP confirms it
uint32_t nextLogUnix = 0;
Readings lastLog;
uint8_t logTries = 0;                  // 0 = nothing waiting for an ACK
uint32_t logSentMs = 0;
uint8_t volume = Cfg::VOLUME;

// door / access flow (AUTO)
enum Flow : uint8_t { FLOW_IDLE, FLOW_UNLOCKED, FLOW_OPEN, FLOW_CHECK };
enum Actor : uint8_t { ACT_NONE, ACT_RIDER, ACT_OWNER, ACT_REMOTE };
Flow flow = FLOW_IDLE;
Actor actor = ACT_NONE;
Timeout flowTimer;
int32_t weightBefore = 0;
bool irBefore = false;
bool parcelInside = false;

// keypad code entry
char code[Cfg::CODE_DIGITS + 1];
uint8_t codeLen = 0;
uint32_t lastKeyMs = 0;
uint8_t wrongCodes = 0;
Timeout lockout;
uint32_t lastUsedSlot = 0;

// enrolment + LCD message overlay (two rows; msgTop empty = keep the normal top row)
Timeout enrollTimer;
Timeout messageTimer;
char msgTop[17];
char message[17];

// MAINTENANCE: input tests started from the website + outputs saved on entry
Timeout rfidTest, keypadTest;
uint8_t testSecs = 30;
char typed[17];
uint8_t typedLen = 0;
bool savedFan = false;
uint8_t snapCount = 0;                 // counts S_SNAPSHOT replies (fresh-reading wait)
// SW3 mode button
volatile bool buttonEdge = false;
bool buttonDown = false;
uint32_t buttonAt = 0;
bool waitRelease = false;              // after a wake: ignore D2 until released + 300 ms
uint32_t ignoreButtonUntil = 0;

// periodic jobs
Interval readingsTick(Cfg::READINGS_MS);
Interval slaveTick(Cfg::SLAVE_POLL_MS);
Interval rtcTick(Cfg::RTC_READ_MS);
Interval batteryTick(Cfg::BATTERY_MS);
Interval timeReqTick(Cfg::TIME_REQ_MS);
Interval logTick(Cfg::LOG_INTERVAL_S * 1000UL);    // fallback only while the clock is unset
Interval cardInfoTick(Cfg::CARD_INFO_MS);
Interval lcdRedrawTick(Cfg::LCD_REDRAW_MS);
bool lowBatteryReported = false;

// ================================================================ helpers
uint32_t nowUnix() { return clockOk ? clockBase + (millis() - clockBaseMs) / 1000 : 0; }

// One short DS3231 session: time + temperature, then the module is unpowered again.
void readRtc() {
  rtc.powerOn();
  uint32_t t0 = millis();
  while (!rtc.ready() && millis() - t0 < 20) {}
  uint32_t t;
  bool lost = true;
  if (rtc.lostPower(lost)) {                   // DS3231 answered
    if (!lost && rtc.readUnix(t) && t >= Cfg::MIN_VALID_UNIX) {
      clockBase = t;
      clockBaseMs = millis();
      clockOk = true;
    } else if (lost) {
      clockOk = false;                         // coin cell died: time is invalid until NTP
    }
  }                                            // no answer: keep counting from the last read
  int16_t tc;
  if (rtc.readTempC10(tc)) tempC10 = tc;
  rtc.powerOff();
}

void setRtc(uint32_t t) {
  rtc.powerOn();
  uint32_t t0 = millis();
  while (!rtc.ready() && millis() - t0 < 20) {}
  bool ok = rtc.setUnix(t);
  rtc.powerOff();
  clockBase = t;
  clockBaseMs = millis();
  clockOk = ok && t >= Cfg::MIN_VALID_UNIX;
}

void sendEvent(EventType type, const void* data = nullptr, uint8_t len = 0) {
  EventMsg e;
  memset(&e, 0, sizeof e);
  e.type = type;
  e.unixTime = nowUnix();
  if (len > sizeof e.data) len = sizeof e.data;
  if (len) memcpy(e.data, data, len);
  esp.send(E_EVENT, &e, sizeof e);
}

void sendUidEvent(EventType type, const uint8_t* uid, uint8_t len) {
  uint8_t d[1 + PB_UID_MAX];
  d[0] = len;
  memcpy(d + 1, uid, len);
  sendEvent(type, d, len + 1);
}

void sendModeState(bool awake, ModeReason reason, bool changed = true) {
  ModeState s = {(uint8_t)mode, (uint8_t)awake, (uint8_t)reason, nowUnix(), (uint8_t)changed};
  esp.send(E_MODE_STATE, &s, sizeof s);
}

void sendCardInfo() {
  CardInfo c = {cards.count(), cards.crc(), slave.crcErrors(), esp.crcErrors()};
  esp.send(E_CARD_INFO, &c, sizeof c);
}

void sendSlaveMode() {
  uint8_t sm = mode;
  slave.send(S_SET_MODE, &sm, 1);
}

void slaveActuate(DeviceId dev, uint16_t value) {
  uint8_t p[3] = {dev, (uint8_t)value, (uint8_t)(value >> 8)};
  slave.send(S_ACTUATE, p, 3);
}

// Only sends rows that changed, and at most one LCD frame per LCD_GAP_MS: a row that is not
// sent now stays "not shown" and goes out on a later loop (no burst into the slave's buffer).
// force = wait for the gap instead (used once before sleeping).
void lcd(uint8_t row, const char* text, bool force = false) {
  char line[17];
  strncpy(line, text, 16);
  line[16] = 0;
  if (strcmp(line, lcdShown[row]) == 0) return;
  while (millis() - lastLcdMs < Cfg::LCD_GAP_MS) { if (!force) return; }
  lastLcdMs = millis();
  strcpy(lcdShown[row], line);
  uint8_t p[17];
  p[0] = row;
  uint8_t n = strlen(line);
  memcpy(p + 1, line, n);
  slave.send(S_LCD_TEXT, p, n + 1);
}

// ---- tiny text builders (snprintf would pull in ~1.5 KB of vfprintf; flash is full) ----
// Each returns the end of what it wrote; buffers are 24 bytes, the LCD shows the first 16.
char* putP(char* p, PGM_P s) { strcpy_P(p, s); return p + strlen(p); }
char* putN(char* p, int32_t v) { ltoa(v, p, 10); return p + strlen(p); }
char* putC10(char* p, int16_t c10) {          // 297 -> "29.7"
  if (c10 < 0) { *p++ = '-'; c10 = -c10; }
  p = putN(p, c10 / 10);
  *p++ = '.';
  *p++ = '0' + c10 % 10;
  *p = 0;
  return p;
}

// ---- flash-string versions: every fixed LCD text lives in flash, not RAM ----
void lcd(uint8_t row, const __FlashStringHelper* f, bool force = false) {
  char b[17];
  strncpy_P(b, (PGM_P)f, 16);
  b[16] = 0;
  lcd(row, b, force);
}

void showMessage(const char* text, uint16_t ms);
void showMessage(const __FlashStringHelper* f, uint16_t ms) {
  char b[17];
  strncpy_P(b, (PGM_P)f, 16);
  b[16] = 0;
  showMessage(b, ms);
}

void showMessage(const char* text, uint16_t ms) {
  msgTop[0] = 0;
  strncpy(message, text, 16);
  message[16] = 0;
  messageTimer.start(ms);
}

void showMessage2(const char* top, const char* bottom, uint32_t ms) {
  strncpy(msgTop, top, 16);
  msgTop[16] = 0;
  strncpy(message, bottom, 16);
  message[16] = 0;
  messageTimer.start(ms);
}

void showMessage2(const __FlashStringHelper* top, const char* bottom, uint32_t ms) {
  char b[17];
  strncpy_P(b, (PGM_P)top, 16);
  b[16] = 0;
  showMessage2(b, bottom, ms);
}

uint8_t secondsLeft(const Timeout& t) {
  uint32_t e = t.elapsed() / 1000;
  return e >= testSecs ? 0 : testSecs - e;
}

Readings buildReadings() {
  Readings r;
  r.unixTime = nowUnix();
  r.weightG = snap.weightG;
  r.batteryMv = battery.lastMv();
  r.tempC10 = tempC10;
  r.doorOpen = door.isDoorOpen();
  r.irBlocked = ir.isBlocked();
  r.locked = snap.locked;
  r.ledOn = snap.ledOn;
  r.fanOn = snap.fanOn;
  r.lcdOn = snap.lcdOn;
  r.mode = mode;
  r.batteryPct = battery.percent();
  r.flags = (clockOk ? RF_RTC_OK : 0) | (slaveAlive() ? RF_SLAVE_OK : 0) |
            (parcelInside ? RF_PARCEL : 0) | (slaveAlive() && snap.scaleOk ? RF_SCALE_OK : 0);
  return r;
}

// millis() stands still in PWR_DOWN, so a frame from before the sleep would still look
// recent right after a wake: only frames received since slaveEpoch count.
bool slaveAlive() {
  uint32_t t = slave.lastRxMs();
  return t && t >= slaveEpoch && millis() - t < 3000;
}

void sendReadings(uint8_t cmd) {
  Readings r = buildReadings();
  esp.send(cmd, &r, sizeof r);
}

// ---- config kept in EEPROM so the website's settings survive a reset without Wi-Fi
void loadConfig() {
  if (EEPROM.read(Cfg::EE_CONFIG) != 'C') return;
  Config c;
  EEPROM.get(Cfg::EE_CONFIG + 1, c);
  if (c.logIntervalS >= 30 && c.autoLockS >= 3) cfg = c;
}

void saveConfig() {
  EEPROM.update(Cfg::EE_CONFIG, 'C');
  EEPROM.put(Cfg::EE_CONFIG + 1, cfg);    // put() uses update(): unchanged bytes not rewritten
}

void loadVolume() {
  if (EEPROM.read(Cfg::EE_VOLUME) == 'V' && EEPROM.read(Cfg::EE_VOLUME + 1) <= 30)
    volume = EEPROM.read(Cfg::EE_VOLUME + 1);
}

// ================================================================ access flow (AUTO)
void resetCode() { codeLen = 0; code[0] = 0; }

void unlock(Actor who) {
  weightBefore = snap.weightG;
  irBefore = ir.isBlocked();
  actor = who;
  // the coil may only be on 5 s (Solenoid class), so the website's auto-lock time is capped
  uint16_t pulse = cfg.autoLockS * 1000UL > Cfg::UNLOCK_MAX_MS ? Cfg::UNLOCK_MAX_MS
                                                              : cfg.autoLockS * 1000U;
  slaveActuate(DEV_SOLENOID, pulse);
  flow = FLOW_UNLOCKED;
  flowTimer.start(pulse + 1000UL);             // door must be pulled open while unlatched
  audio.play(Cfg::TRACK_GRANTED);
}

void endFlow() {
  flow = FLOW_IDLE;
  actor = ACT_NONE;
  flowTimer.stop();
}

void lockNow() {
  slaveActuate(DEV_SOLENOID, 0);                // LED follows the door (ledControl)
}

void submitCode() {
  if (lockout.running()) return;
  if (!clockOk) {
    showMessage(F("Clock not set"), 3000);
    sendEvent(EV_PIN_DENIED);
    audio.play(Cfg::TRACK_DENIED);
    resetCode();
    return;
  }
  uint32_t value = strtoul(code, nullptr, 10);
  uint32_t slot;
  bool ok = codeLen == Cfg::CODE_DIGITS &&
            rider.verify(value, nowUnix(), Cfg::TOTP_WINDOW, slot) && slot > lastUsedSlot;
  resetCode();
  if (ok) {
    lastUsedSlot = slot;                       // a code works once ("expires after use")
    wrongCodes = 0;
    sendEvent(EV_PIN_OK);
    showMessage(F("Pull door open"), 5000);
    unlock(ACT_RIDER);
  } else {
    sendEvent(EV_PIN_DENIED);
    audio.play(Cfg::TRACK_DENIED);
    if (++wrongCodes >= Cfg::MAX_WRONG_CODES) {
      wrongCodes = 0;
      lockout.start(Cfg::LOCKOUT_S * 1000UL);
      messageTimer.stop();                     // show the countdown straight away
      uint8_t s = Cfg::LOCKOUT_S;
      sendEvent(EV_LOCKOUT, &s, 1);
      audio.play(Cfg::TRACK_ALERT);
    } else {
      char t[24];
      char* e = putN(putP(t, PSTR("Wrong code ")), wrongCodes);
      *e++ = '/';
      putN(e, Cfg::MAX_WRONG_CODES);
      showMessage(t, 2000);
    }
  }
}

void handleKeyAuto(char k) {
  lastKeyMs = millis();
  // rider code only with the door CLOSED (and nothing else going on)
  if (door.isDoorOpen()) { resetCode(); showMessage(F("Close door first"), 2000); return; }
  if (lockout.running() || flow != FLOW_IDLE) return;
  audio.play(Cfg::TRACK_BEEP);
  // Every key works (same keys as the MAINTENANCE keypad test on the LCD):
  //   0-9 = digit    A or * = delete last digit    B or D = clear all
  //   C or # = submit (6 digits also submit by themselves)
  if (k == 'A' || k == '*') { if (codeLen) code[--codeLen] = 0; return; }
  if (k == 'B' || k == 'D') { resetCode(); return; }
  if (k == 'C' || k == '#') { if (codeLen) submitCode(); return; }
  if (k < '0' || k > '9') return;
  if (codeLen < Cfg::CODE_DIGITS) { code[codeLen++] = k; code[codeLen] = 0; }
  if (codeLen == Cfg::CODE_DIGITS) submitCode();
}

void handleCard(const uint8_t* uid, uint8_t len) {
  if (enrollTimer.running()) {                 // website asked to enrol the next card
    enrollTimer.stop();
    if (cards.add(uid, len)) {
      sendUidEvent(EV_ENROLLED, uid, len);
      showMessage(F("Card enrolled"), 3000);
      audio.play(Cfg::TRACK_GRANTED);
    } else {
      sendUidEvent(EV_CARD_FULL, uid, len);
      showMessage(F("Card memory full"), 3000);
      audio.play(Cfg::TRACK_DENIED);
    }
    return;
  }
  if (mode == MODE_MAINTENANCE) {              // never unlocks in MAINTENANCE
    if (!rfidTest.running()) { showMessage(F("Start reader test"), 2000); return; }
    bool known = cards.contains(uid, len);
    uint8_t d[2 + PB_UID_MAX];
    d[0] = len;
    memcpy(d + 1, uid, len);
    d[1 + len] = known;
    sendEvent(EV_RFID_SCAN, d, len + 2);
    char hex[17];
    uint8_t n = len > 8 ? 8 : len;             // 8 bytes = 16 hex digits fit on one row
    for (uint8_t i = 0; i < n * 2; i++) {
      uint8_t v = (i & 1) ? uid[i / 2] & 0x0F : uid[i / 2] >> 4;
      hex[i] = v < 10 ? '0' + v : 'A' - 10 + v;
    }
    hex[n * 2] = 0;
    showMessage2(known ? F("Card: ENROLLED") : F("Card: NOT ENROLL"), hex, 4000);
    rfidTest.start(testSecs * 1000UL);         // keep scanning while cards are tested
    audio.play(known ? Cfg::TRACK_GRANTED : Cfg::TRACK_BEEP);
    return;
  }
  // owner card only with the door CLOSED
  if (door.isDoorOpen()) { showMessage(F("Close door first"), 2000); return; }
  if (flow != FLOW_IDLE) return;
  if (cards.contains(uid, len)) {
    sendUidEvent(EV_RFID_OK, uid, len);
    showMessage(F("Welcome!"), 3000);
    unlock(ACT_OWNER);
  } else {
    sendUidEvent(EV_RFID_DENIED, uid, len);
    showMessage(F("Unknown card"), 2000);
    audio.play(Cfg::TRACK_DENIED);
  }
}

// door state machine; also called in MAINTENANCE only to keep `parcelInside` honest
void runFlow() {
  bool opened = false, closed = false;
  if (door.changed()) {
    if (door.isDoorOpen()) { opened = true; resetCode(); sendEvent(EV_DOOR_OPENED); }
    else                   { closed = true; sendEvent(EV_DOOR_CLOSED); }
  }

  // door left open too long: play 0003.mp3 once per opening
  static uint32_t openSince = 0;
  static bool openWarned = false;
  if (opened || !door.isDoorOpen()) { openSince = millis(); openWarned = false; }
  else if (!openWarned && millis() - openSince >= Cfg::DOOR_OPEN_WARN_MS) {
    openWarned = true;
    audio.play(Cfg::TRACK_PARCEL);              // 0003.mp3
  }

  switch (flow) {
    case FLOW_IDLE:
      if (opened) {                            // opened without an unlock
        weightBefore = snap.weightG;
        irBefore = ir.isBlocked();
        actor = ACT_NONE;
        sendEvent(EV_FORCED_OPEN);
        audio.play(Cfg::TRACK_ALERT);
        flow = FLOW_OPEN;
      }
      break;

    case FLOW_UNLOCKED:
      if (opened) {
        flow = FLOW_OPEN;
        flowTimer.stop();
      } else if (flowTimer.expired()) {
        sendEvent(EV_UNLOCK_TIMEOUT);
        lockNow();
        endFlow();
      }
      break;

    case FLOW_OPEN:
      if (closed) {
        lockNow();                             // relock only after the door reports closed
        flow = FLOW_CHECK;
        flowTimer.start(Cfg::SETTLE_MS);       // let the load cell settle
      }
      break;

    case FLOW_CHECK:
      if (door.isDoorOpen()) { flow = FLOW_OPEN; break; }   // reopened before we judged
      if (!flowTimer.expired()) break;
      {
        int32_t delta = snap.weightG - weightBefore;
        bool added = delta >= Cfg::PARCEL_MIN_G || (ir.isBlocked() && !irBefore);
        bool removed = delta <= -Cfg::PARCEL_MIN_G || (!ir.isBlocked() && irBefore);
        // feedback only: delivered / retrieved rows come from parcelWatch() (IR + weight)
        if (actor == ACT_RIDER) {
          if (added) {
            showMessage(F("Thank you!"), 3000);
            audio.play(Cfg::TRACK_PARCEL);
          } else {
            sendEvent(EV_NO_PARCEL);
            showMessage(F("No parcel seen"), 3000);
          }
        } else if (removed) {
          showMessage(F("Parcel collected"), 3000);
        }
      }
      endFlow();
      break;
  }
}

// Parcel presence from the sensors -> deliveries log.
//   Delivered: IR occupied AND load cell > 0 g
//   Retrieved: IR clear AND load cell back under PARCEL_MIN_G
// Each must hold for PARCEL_STABLE_MS so a flicker does not log a row.
void parcelWatch() {
  static uint32_t since = 0;
  bool occupied = ir.isBlocked() && snap.weightG > 0;
  bool empty = !ir.isBlocked() && snap.weightG < Cfg::PARCEL_MIN_G;
  bool want = parcelInside ? !empty : occupied;
  if (want == parcelInside) { since = millis(); return; }
  if (millis() - since < Cfg::PARCEL_STABLE_MS) return;
  parcelInside = want;
  int32_t w = snap.weightG;
  sendEvent(want ? EV_PARCEL_IN : EV_PARCEL_REMOVED, &w, sizeof w);
}

// ================================================================ screens
void updateLcd() {
  // AUTO top row: door state first, then parcel state (IR sees it, or a delivery was logged)
  bool parcel = parcelInside || ir.isBlocked();
  const __FlashStringHelper* top = mode == MODE_MAINTENANCE ? F("MAINTENANCE")
                                  : door.isDoorOpen() ? F("Door is OPEN")
                                  : parcel ? F("Parcel inside") : F("Parcelbonia");
  if (messageTimer.running() && !messageTimer.expired()) {
    if (msgTop[0]) lcd(0, msgTop); else lcd(0, top);
    lcd(1, message);
    return;
  }

  char line[24];
  if (mode == MODE_MAINTENANCE && rfidTest.running()) {
    strcpy_P(putN(putP(line, PSTR("Reader test ")), secondsLeft(rfidTest)), PSTR("s"));
    lcd(0, line);
    lcd(1, F("Tap a card"));
    return;
  }
  if (mode == MODE_MAINTENANCE && keypadTest.running()) {
    strcpy_P(putN(putP(line, PSTR("Keypad test ")), secondsLeft(keypadTest)), PSTR("s"));
    lcd(0, line);
    if (typedLen) lcd(1, typed); else lcd(1, F("Press any key"));
    return;
  }
  lcd(0, top);
  if (enrollTimer.running()) {
    lcd(1, F("Tap card to add"));
  } else if (mode == MODE_MAINTENANCE) {
    if (slaveAlive() && !snap.scaleOk) strcpy_P(line, PSTR("Scale: NO DATA"));   // HX711 silent
    else strcpy_P(putC10(putP(putN(line, snap.weightG), PSTR("g ")), tempC10), PSTR("C"));
    lcd(1, line);
  } else if (lockout.running()) {
    uint32_t left = Cfg::LOCKOUT_S - lockout.elapsed() / 1000;   // countdown, updates each second
    strcpy_P(putN(putP(line, PSTR("Wait ")), left), PSTR("s"));
    lcd(1, line);
  } else if (codeLen) {
    strcpy_P(line, PSTR("Code: "));
    for (uint8_t i = 0; i < codeLen; i++) line[6 + i] = '*';
    line[6 + codeLen] = 0;
    lcd(1, line);
  } else if (door.isDoorOpen()) {
    lcd(1, F("Please close it"));
  } else {
    lcd(1, F("Tap card / code"));
  }
}

// ================================================================ outputs that follow sensors
// AUTO + MAINTENANCE: interior LED on while the door is open, off when it is closed.
// Sent on every change, and re-sent every 3 s if the slave reports a different state.
// A website set-state led overrides it until the door state changes next.
void ledControl() {
  static bool lastDoor = false;
  static uint32_t lastSent = 0;
  bool want = door.isDoorOpen();
  if (want != lastDoor) { lastDoor = want; ledOverride = false; }
  if (ledOverride) return;
  if (ledSent != (int8_t)want || (want != (bool)snap.ledOn && slaveAlive() && millis() - lastSent > 3000)) {
    ledSent = want;
    lastSent = millis();
    slaveActuate(DEV_LED, want);
  }
}

void fanControl() {
  static uint32_t lastSent = 0;
  bool want = fanWanted;
  if (tempC10 >= cfg.fanOnC10) want = true;
  else if (tempC10 <= cfg.fanOffC10) want = false;      // hysteresis band in between
  // send on a change, or re-send every 3 s if the slave's state does not match yet
  if (want != fanWanted || (want != (bool)snap.fanOn && millis() - lastSent > 3000)) {
    fanWanted = want;
    lastSent = millis();
    slaveActuate(DEV_FAN, want);
  }
}

// ================================================================ ESP messages
void handleEsp() {
  while (esp.poll()) {
    const uint8_t* p = esp.payload();
    uint8_t n = esp.length();
    uint8_t cmd = esp.cmd();
    uint8_t result = 1;
    switch (cmd) {
      case E_PING:
        esp.send(E_PONG);
        continue;
      case E_ACK:                              // ESP confirms it stored the data-log row
        if (n >= 2 && p[0] == E_LOG && p[1]) logTries = 0;
        continue;
      case E_SET_MODE:
        if (n >= 1 && p[0] <= MODE_SLEEP) setMode((SystemMode)p[0], BY_REMOTE);
        break;
      case E_SENSOR_CHECK: {
        uint8_t sid = n >= 1 ? p[0] : (uint8_t)SEN_ALL;
        readRtc();                             // fresh temperature
        battery.readMv();
        uint8_t before = snapCount;            // fresh weight / lock state from the slave
        slave.send(S_READ);
        uint32_t t0 = millis();
        while (snapCount == before && millis() - t0 < 300) handleSlave();
        sendReadings(E_READINGS);
        sendEvent(EV_SENSOR_CHECK, &sid, 1);
        char t[24];
        switch (sid) {
          case SEN_PRESENCE: strcpy_P(t, ir.isBlocked() ? PSTR("IR: BLOCKED") : PSTR("IR: clear")); break;
          case SEN_WEIGHT:
            if (!snap.scaleOk) strcpy_P(t, PSTR("Scale: NO DATA"));
            else strcpy_P(putN(putP(t, PSTR("Weight ")), snap.weightG), PSTR(" g"));
            break;
          case SEN_DOOR:     strcpy_P(t, door.isDoorOpen() ? PSTR("Door: OPEN") : PSTR("Door: closed")); break;
          case SEN_BATTERY: {                  // "Bat 15.21V 80%"
            uint16_t mv = battery.lastMv();
            char* e = putN(putP(t, PSTR("Bat ")), mv / 1000);
            *e++ = '.';
            *e++ = '0' + (mv % 1000) / 100;
            *e++ = '0' + (mv % 100) / 10;
            strcpy_P(putN(putP(e, PSTR("V ")), battery.percent()), PSTR("%"));
            break;
          }
          case SEN_TEMP:     strcpy_P(putC10(putP(t, PSTR("Temp ")), tempC10), PSTR("C")); break;
          default:           strcpy_P(t, PSTR("All sensors read")); break;
        }
        showMessage2(F("Sensor check"), t, 3000);
        break;
      }
      case E_ACTUATE:
        if (n >= 3) {
          uint16_t v = p[1] | (p[2] << 8);
          if (p[0] == DEV_SOLENOID && v && mode == MODE_AUTO && flow == FLOW_IDLE) {
            sendEvent(EV_REMOTE_UNLOCK);       // "Unlock remotely" button
            showMessage(F("Remote unlock"), 3000);
            unlock(ACT_REMOTE);
          } else if (p[0] == DEV_SPEAKER) {
            if (v) audio.play(v); else audio.stop();
          } else if (p[0] == DEV_VOLUME) {
            volume = v > 30 ? 30 : v;
            audio.volume(volume);
            EEPROM.update(Cfg::EE_VOLUME, 'V');
            EEPROM.update(Cfg::EE_VOLUME + 1, volume);
          } else if (p[0] >= DEV_SOLENOID && p[0] <= DEV_LCD) {
            if (p[0] == DEV_FAN) fanWanted = v;
            if (p[0] == DEV_LED) ledOverride = true;
            slaveActuate((DeviceId)p[0], v);
          } else result = 0;
        } else result = 0;
        break;
      case E_LCD_MSG: {                        // row(1) + text; ESP sends row 0 then row 1
        if (n < 1) { result = 0; break; }
        char t[17];
        uint8_t m = n - 1 > 16 ? 16 : n - 1;
        memcpy(t, p + 1, m);
        t[m] = 0;
        if (p[0] == 0) { strcpy(msgTop, t); message[0] = 0; }
        else strcpy(message, t);
        if (!msgTop[0]) strcpy(msgTop, " ");   // website text owns both rows
        // stays until replaced in MAINTENANCE, 10 s in AUTO
        messageTimer.start(mode == MODE_MAINTENANCE ? 600000UL : 10000UL);
        break;
      }
      case E_TEST:                             // MAINTENANCE reader / keypad test
        if (mode != MODE_MAINTENANCE || n < 1) { result = 0; break; }
        testSecs = (n >= 2 && p[1]) ? p[1] : 30;
        rfidTest.stop();
        keypadTest.stop();
        messageTimer.stop();
        if (p[0] == TEST_RFID) rfidTest.start(testSecs * 1000UL);
        if (p[0] == TEST_KEYPAD) { result = 0; break; }   // keypad test is on the LCD only now
        {
          uint8_t d[2] = {p[0], (uint8_t)(p[0] != TEST_STOP)};
          sendEvent(EV_TEST, d, 2);
        }
        audio.play(Cfg::TRACK_BEEP);
        break;
      case E_TIME:
        if (n >= 4) {
          uint32_t t;
          memcpy(&t, p, 4);
          if (t >= Cfg::MIN_VALID_UNIX) {
            uint32_t mine = nowUnix();
            // only write the DS3231 when it is unset or off by more than 2 s
            if (!clockOk || (mine > t ? mine - t : t - mine) > 2) setRtc(t);
          }
        }
        break;
      case E_CONFIG:
        if (n >= sizeof(Config)) {
          Config c;
          memcpy(&c, p, sizeof c);
          if (c.logIntervalS >= 30 && c.autoLockS >= 3 && c.fanOffC10 < c.fanOnC10) {
            cfg = c;
            saveConfig();
            logTick.setPeriod(cfg.logIntervalS * 1000UL);
            nextLogUnix = 0;                   // re-align to the new interval
          } else result = 0;
        }
        break;
      // transactional sync: staged, committed only if count + CRC match (else old list kept)
      case E_CARD_SYNC:     if (n >= 2) cards.beginSync(p[0], p[1]); else result = 0; break;
      case E_CARD_ADD:
        if (n >= 1 && p[0] + 1 <= n) result = cards.syncing() ? cards.stage(p + 1, p[0]) : cards.add(p + 1, p[0]);
        else result = 0;
        break;
      case E_CARD_DEL:      if (n >= 1 && p[0] + 1 <= n) result = cards.remove(p + 1, p[0]); break;
      case E_CARD_SYNC_END: result = cards.commit(); sendCardInfo(); break;
      case E_ENROLL:
        enrollTimer.start((n >= 1 && p[0] ? p[0] : Cfg::ENROLL_DEFAULT_S) * 1000UL);
        if (!rfid.ready()) showMessage(F("RFID not ready"), 3000);
        audio.play(Cfg::TRACK_BEEP);
        break;
      default:
        continue;                              // unknown: no ACK
    }
    uint8_t ack[2] = {cmd, result};
    esp.send(E_ACK, ack, 2);
  }
}

// ================================================================ slave messages
void handleSlave() {
  while (slave.poll()) {
    if (!slaveUp) {                            // first frame after a silence / wake:
      slaveUp = true;                          // slave (re)started, it lost the screen + mode
      memset(lcdShown, 0, sizeof lcdShown);
      ledSent = -1;
      sendSlaveMode();
    }
    switch (slave.cmd()) {
      case S_SNAPSHOT:
        slave.read(snap);
        snapCount++;
        break;
      case S_KEY: {
        char k = slave.payload()[0];
        if (mode == MODE_AUTO) {
          handleKeyAuto(k);
        } else if (mode == MODE_MAINTENANCE) {
          // Keypad test on the LCD only: every key in MAINTENANCE is shown on the box (no
          // website start, nothing sent over Wi-Fi). B and C keep their scale jobs.
          audio.play(Cfg::TRACK_BEEP);
          if (k == 'B') {                      // scale tools (B = zero, C = calibrate); D is dead
            slave.send(S_TARE);
            showMessage2(F("Key B: zero"), "Scale zeroed", 3000);
          } else if (k == 'C') {
            uint16_t g = Cfg::CAL_WEIGHT_G;
            slave.send(S_CALIBRATE, &g, 2);
            showMessage2(F("Key C: calibrate"), "Calibrated", 3000);
          } else {
            if (typedLen == 16) { memmove(typed, typed + 1, 15); typedLen = 15; }
            typed[typedLen++] = k;
            typed[typedLen] = 0;
            showMessage2(F("Keypad test"), typed, 5000);   // last 16 keys pressed
          }
        }
        break;
      }
      default: break;
    }
  }
}

// ================================================================ mode switching
void enterMaintenance() {
  savedFan = fanWanted;                        // remember the output the website may change
  typedLen = 0;                                // LCD keypad test starts empty
  typed[0] = 0;
  rfidTest.stop();
  keypadTest.stop();
}

void leaveMaintenance() {                      // back to exactly how AUTO left them
  rfidTest.stop();
  keypadTest.stop();
  enrollTimer.stop();
  messageTimer.stop();
  slaveActuate(DEV_SOLENOID, 0);               // always locked again
  ledOverride = false;                         // LED follows the door again
  ledSent = -1;
  fanWanted = savedFan;
  slaveActuate(DEV_FAN, savedFan);
  slaveActuate(DEV_LCD, 1);                    // LCD powered again if it was switched off
  memset(lcdShown, 0, sizeof lcdShown);        // redraw the AUTO screen
}

void setMode(SystemMode m, ModeReason reason) {
  // same mode: confirm it (the ESP waits for that) but flag it as "no change" -> no log row
  if (m == mode) { sendModeState(true, reason, false); return; }
  if (mode == MODE_MAINTENANCE) leaveMaintenance();
  if (m == MODE_MAINTENANCE) enterMaintenance();
  if (m == MODE_SLEEP) {                       // handled by the SLEEP case in loop()
    sleepReason = reason;
    mode = MODE_SLEEP;
    return;
  }
  if (flow != FLOW_IDLE) { lockNow(); endFlow(); }
  resetCode();
  mode = m;
  sendSlaveMode();
  sendModeState(true, reason);
  audio.play(Cfg::TRACK_BEEP);
}

void isrButton() { buttonEdge = true; }
void isrWake() { detachInterrupt(digitalPinToInterrupt(Pin::ESP_WAKE)); }   // LOW level: once

// SW3 on D2 (shared with the ESP wake pin). FALLING interrupt marks the press,
// the loop measures how long it stays LOW.
void handleButton() {
  bool low = digitalRead(Pin::ESP_WAKE) == LOW;
  // after a wake: the wake press / pulse (and its bounce) must not count as a press
  if (waitRelease) {
    if (low) return;
    waitRelease = false;
    ignoreButtonUntil = millis() + 300;
  }
  if ((int32_t)(millis() - ignoreButtonUntil) < 0) { buttonEdge = false; return; }
  if (buttonEdge && !buttonDown) {
    buttonEdge = false;
    buttonDown = true;
    buttonAt = millis();
  }
  if (!buttonDown) return;
  uint32_t held = millis() - buttonAt;
  if (low && held >= Cfg::BUTTON_HOLD_MS) {
    buttonDown = false;
    setMode(MODE_SLEEP, BY_BUTTON);
  } else if (!low) {
    buttonDown = false;
    if (held >= Cfg::BUTTON_MIN_MS)            // shorter = ESP's wake pulse or bounce
      setMode(mode == MODE_AUTO ? MODE_MAINTENANCE : MODE_AUTO, BY_BUTTON);
  }
}

void pulseSlaveWake(uint8_t ms) {              // slave INT0 (LOW level) through the shifter
  digitalWrite(Pin::SLAVE_WAKE, LOW);
  delay(ms);
  digitalWrite(Pin::SLAVE_WAKE, HIGH);
}

// Wake handshake: pulse D4, then S_PING until the slave answers (<= 500 ms per try,
// pulses of 20 / 50 / 100 ms). Only then the screen is redrawn and the mode sent, so no
// frame lands in the slave's buffer while it is still inside lcd.begin().
bool wakeSlave() {
  static const uint8_t PULSE_MS[3] = {20, 50, 100};
  slaveEpoch = millis();
  slaveUp = false;
  for (uint8_t a = 0; a < 3; a++) {
    pulseSlaveWake(PULSE_MS[a]);
    uint32_t t0 = millis(), ping = 0;
    while (millis() - t0 < 500) {
      if (millis() - ping >= 60) { ping = millis(); slave.send(S_PING); }
      while (slave.poll()) {
        if (slave.cmd() == S_PONG || slave.cmd() == S_ACK || slave.cmd() == S_SNAPSHOT) {
          slaveUp = true;
          memset(lcdShown, 0, sizeof lcdShown);
          ledSent = -1;
          sendSlaveMode();
          lastLcdMs = millis();                // first LCD row >= 10 ms after S_SET_MODE
          return true;
        }
      }
    }
  }
  return false;
}

void peripheralsOn() {
  ADCSRA |= _BV(ADEN);
  rail.on();
  rfid.powered(true);
  ir.powered(true);
  audio.powered(true);
  audio.volume(volume);
  door.enable();                               // keeps the last door state, settles 100 ms
  // SoftwareSerial sets its pins only in the constructor, not in begin(): peripheralsOff()
  // made them inputs, so restore them here or nothing reaches the slave after a wake
  digitalWrite(Pin::LINK_TX, HIGH);            // UART idle level
  pinMode(Pin::LINK_TX, OUTPUT);
  pinMode(Pin::LINK_RX, INPUT_PULLUP);
  slaveSerial.begin(9600);
}

void peripheralsOff() {
  audio.powered(false);                        // DF_TX LOW/INPUT before the rail goes off
  rfid.powered(false);                         // SPI + RST released
  ir.powered(false);
  rail.off();                                  // Q1: RFID + IR + DFPlayer unpowered
  door.disable();                              // reed: zero current
  rtc.powerOff();                              // DS3231 on its coin cell, I2C released
  slaveSerial.end();
  pinMode(Pin::LINK_TX, INPUT);                // shifter pull-up holds the line idle
  pinMode(Pin::LINK_RX, INPUT);
  ADCSRA &= ~_BV(ADEN);                        // ADC off
}

// A real wake holds D2 LOW for milliseconds (SW3 press, or the ESP's 20 ms pulse).
// The ESP8266 boot ROM also sends its boot text out of GPIO2 (UART1 TX) every time the ESP
// resets: bits of ~13 us, never LOW for more than ~150 us in a row. Wake only on a
// continuous LOW of >= 3 ms, seen within 10 ms of the interrupt.
bool realWake() {
  uint32_t t0 = micros(), lowSince = 0;
  bool low = false;
  while (micros() - t0 < 10000) {
    if (digitalRead(Pin::ESP_WAKE) == LOW) {
      if (!low) { low = true; lowSince = micros(); }
      else if (micros() - lowSince >= 3000) return true;
    } else low = false;
  }
  return false;
}

void goToSleep() {
  if (flow != FLOW_IDLE) { lockNow(); endFlow(); }
  resetCode();
  enrollTimer.stop();
  rfidTest.stop();
  keypadTest.stop();
  messageTimer.stop();
  audio.stopNow();                             // music stops anyway when Q1 goes off
  // the text first, THEN the mode: the slave must still be awake to show it
  lcd(0, F("Sleeping..."), true);
  lcd(1, F(""), true);
  delay(Cfg::LCD_GAP_MS);
  // MODE_SLEEP: the slave powers its loads (LCD included) down. Sent until it ACKs
  // (3 tries x 300 ms), so one lost frame cannot leave the slave awake with the LCD on.
  bool acked = false;
  uint32_t t0;
  for (uint8_t i = 0; i < 3 && !acked; i++) {
    sendSlaveMode();
    t0 = millis();
    while (!acked && millis() - t0 < 300)
      while (slave.poll()) if (slave.cmd() == S_ACK && slave.payload()[0] == S_SET_MODE) acked = true;
  }
  sendModeState(false, sleepReason);
  Serial.flush();

  // SW3 still held after the 2 s hold: wait until D2 has been HIGH for 200 ms without a
  // bounce, or a bouncing contact fires the LOW-level wake interrupt at once
  t0 = millis();
  while (millis() - t0 < 200) if (digitalRead(Pin::ESP_WAKE) == LOW) t0 = millis();
  buttonDown = false;

  peripheralsOff();
  slaveUp = false;

  // ---- PWR_DOWN with BOD disabled; wake = LOW level on INT0 (D2: SW3 or ESP) only ----
  detachInterrupt(digitalPinToInterrupt(Pin::ESP_WAKE));
  do {
    set_sleep_mode(SLEEP_MODE_PWR_DOWN);
    sleep_enable();
    cli();
    EIFR = _BV(INTF0);
    attachInterrupt(digitalPinToInterrupt(Pin::ESP_WAKE), isrWake, LOW);
    sleep_bod_disable();                       // must be immediately before sleep_cpu()
    sei();
    sleep_cpu();
    sleep_disable();
  } while (!realWake());                       // ESP boot noise on GPIO2: back to sleep
  // ---- awake ----
  peripheralsOn();
  waitRelease = true;                          // handleButton ignores D2 until released + 300 ms
  buttonEdge = false;
  EIFR = _BV(INTF0);
  attachInterrupt(digitalPinToInterrupt(Pin::ESP_WAKE), isrButton, FALLING);

  readRtc();                                   // millis() stood still while asleep
  nextLogUnix = 0;                             // next data log on the next RTC boundary
  mode = MODE_AUTO;
  sendModeState(true, BY_WAKE);                // the ESP is waiting for this
  if (!clockOk) esp.send(E_TIME_REQ);
  if (!wakeSlave()) sendEvent(EV_SLAVE_FAIL);  // loop() keeps retrying every 3 s
  audio.play(Cfg::TRACK_BEEP);
  readingsTick.reset();
  logTick.reset();
  lcdRedrawTick.reset();
}

// ================================================================ data log
// Every logIntervalS on the RTC (:00, :03, :06 ... for 3 min): no drift, and no restart of the
// interval after a wake. Only while the clock is unset is the millis() timer used.
void sendLog() {
  lastLog = buildReadings();
  esp.send(E_LOG, &lastLog, sizeof lastLog);
  logTries = 1;
  logSentMs = millis();
}

void logJob() {
  uint32_t iv = cfg.logIntervalS;
  if (clockOk) {
    uint32_t now = nowUnix();
    if (!nextLogUnix || nextLogUnix > now + iv) nextLogUnix = (now / iv + 1) * iv;
    else if (now >= nextLogUnix) { sendLog(); nextLogUnix = (now / iv + 1) * iv; }
    logTick.reset();
  } else if (logTick.ready()) {
    sendLog();
  }
  // not confirmed by the ESP: the same frame again (same unixTime: the ESP drops duplicates)
  if (logTries && millis() - logSentMs >= Cfg::LOG_RETRY_MS) {
    if (logTries > Cfg::LOG_RETRIES) logTries = 0;
    else { esp.send(E_LOG, &lastLog, sizeof lastLog); logTries++; logSentMs = millis(); }
  }
}

// DFPlayer commands block interrupts ~10 ms: only send when no slave frame can be arriving
bool audioQuiet() {
  return !slaveSerial.available() && millis() - slave.lastByteMs() >= 20 && millis() - lastSReadMs >= 50;
}

// ================================================================ setup / loop
void setup() {
  Serial.begin(9600);
  digitalWrite(Pin::SLAVE_WAKE, HIGH);
  pinMode(Pin::SLAVE_WAKE, OUTPUT);
  pinMode(Pin::ESP_WAKE, INPUT);               // R13 external pull-up
  PBPower::parkPins(Pin::UNUSED, sizeof Pin::UNUSED);   // A3

  rail.begin();
  rtc.begin();
  door.begin();
  ir.begin();
  rfid.begin();
  audio.begin();
  cards.begin();
  loadConfig();
  loadVolume();
  logTick.setPeriod(cfg.logIntervalS * 1000UL);
  peripheralsOn();

  attachInterrupt(digitalPinToInterrupt(Pin::ESP_WAKE), isrButton, FALLING);

  readRtc();
  battery.readMv();
  sendModeState(true, BY_BOOT);
  if (!clockOk) esp.send(E_TIME_REQ);
  wakeSlave();                                 // in case the slave was left asleep
  sendCardInfo();
}

void loop() {
  handleEsp();
  handleSlave();
  handleButton();

  door.update();
  ir.update();
  rfid.update();
  audio.update(audioQuiet());

  uint8_t uid[PB_UID_MAX], len;
  if (mode != MODE_SLEEP && rfid.poll(uid, len)) handleCard(uid, len);

  switch (mode) {
    case MODE_AUTO:
      runFlow();
      parcelWatch();
      if (codeLen && millis() - lastKeyMs > Cfg::CODE_IDLE_MS) resetCode();
      if (lockout.expired()) showMessage(F("Try again"), 2000);
      if (enrollTimer.expired()) showMessage(F("Enroll timeout"), 2000);
      ledControl();
      fanControl();
      break;

    case MODE_MAINTENANCE:
      // automatic operation paused: no unlocking, no fan thermostat.
      // Door changes are still reported so the dashboard stays live; the LED follows the door.
      if (door.changed()) sendEvent(door.isDoorOpen() ? EV_DOOR_OPENED : EV_DOOR_CLOSED);
      ledControl();
      if (enrollTimer.expired()) showMessage(F("Enroll timeout"), 2000);
      if (rfidTest.expired()) {
        uint8_t d[2] = {TEST_RFID, 0};
        sendEvent(EV_TEST, d, 2);
        showMessage(F("Reader test done"), 2000);
      }
      if (keypadTest.expired()) {
        uint8_t d[2] = {TEST_KEYPAD, 0};
        sendEvent(EV_TEST, d, 2);
        showMessage(F("Keypad test done"), 2000);
      }
      break;

    case MODE_SLEEP:
      goToSleep();                             // returns after the wake interrupt
      return;
  }

  if (lcdRedrawTick.ready()) memset(lcdShown, 0, sizeof lcdShown);   // safety redraw
  updateLcd();

  if (slaveTick.ready()) { slave.send(S_READ); lastSReadMs = millis(); }
  // slave silent (e.g. still asleep after a wake): pulse its wake line again every 3 s
  static uint32_t lastSlaveWake = 0;
  if (!slaveAlive()) {
    slaveUp = false;
    if (millis() - lastSlaveWake > 3000) {
      lastSlaveWake = millis();
      pulseSlaveWake(20);
      slave.send(S_PING);                      // the reply triggers the redraw in handleSlave
    }
  }
  if (readingsTick.ready()) sendReadings(E_READINGS);
  logJob();
  if (cardInfoTick.ready()) sendCardInfo();
  if (rtcTick.ready()) readRtc();
  if (!clockOk && timeReqTick.ready()) esp.send(E_TIME_REQ);
  if (batteryTick.ready()) {
    battery.readMv();
    if (battery.isLow() && !lowBatteryReported) {
      uint16_t mv = battery.lastMv();
      sendEvent(EV_LOW_BATTERY, &mv, 2);
    }
    lowBatteryReported = battery.isLow();
  }
}
