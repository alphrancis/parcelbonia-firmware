// =============================================================================
// Parcelbonia - SLAVE (5 V Pro Mini, 16 MHz)  "the I/O executor"
//
// Does what the master says and reports what it sees:
//   inputs : 4x4 keypad (each press -> S_KEY), HX711 load cell (S_SNAPSHOT on S_READ)
//   outputs: solenoid lock (5 s max, 3 s cool-down), interior LED, fans, 16x2 LCD
//   power  : LCD rail (Q2) and HX711 rail (Q3) are MCU-controlled; PWR_DOWN sleep
//
// Modes (enum SystemMode + switch-case): the slave has no automatic behaviour of its own,
// so AUTO and MAINTENANCE both execute commands; SLEEP = everything off + PWR_DOWN.
// Wake: master pulls D2 LOW (INT0, LOW level) through the level shifter, then pings until
// the slave answers S_PONG (wake handshake) before it sends the mode and the LCD rows.
// The slave keeps both LCD rows in RAM and redraws them itself whenever the LCD comes back
// (re-init retried every 1 s), so a lost frame can never leave the screen blank.
// No watchdog (stock Pro Mini bootloader: a watchdog reset would loop forever).
//
// Board: "Arduino Pro or Pro Mini", ATmega328P (5V, 16 MHz).
// Flash through J12 while the master is held in reset (it shares the slave's RX line).
// =============================================================================
#include <avr/sleep.h>
#include <EEPROM.h>
#include <Wire.h>
#include <PBSensors.h>   // sensor library (all sensors + I/O devices)
#include <PBComm.h>      // communication protocol library
#include "Pins.h"

// load-cell calibration: raw counts per gram. Calibrate in MAINTENANCE mode:
// empty box -> keypad B (zero; D is dead), 500 g on the scale -> keypad C. Stored in EEPROM.
const float DEFAULT_SCALE = 420.0f;

// ---------------------------------------------------------------- devices
Link master(Serial);

OutputSwitch led(Pin::LED_EN, /*activeLow=*/true);
OutputSwitch fan(Pin::FAN_EN, /*activeLow=*/true);
OutputSwitch lcdPower(Pin::UI_PWR_EN, /*activeLow=*/true, /*startOn=*/true);
OutputSwitch hxPower(Pin::HX_PWR_EN, /*activeLow=*/true, /*startOn=*/true);
Solenoid lockCoil(Pin::SOL_EN);   // 5 s max on-time, 3 s cool-down

const uint8_t KP_ROWS[4] = {Pin::KP_R1, Pin::KP_R2, Pin::KP_R3, Pin::KP_R4};
const uint8_t KP_COLS[4] = {Pin::KP_C1, Pin::KP_C2, Pin::KP_C3, Pin::KP_C4};
KeypadInput keypad(KP_ROWS, KP_COLS);
LcdDisplay lcd;
LoadCell scale(Pin::HX_DT, Pin::HX_SCK, DEFAULT_SCALE);

SystemMode mode = MODE_AUTO;
bool saveTareWhenDone = false;
char rows[2][17] = {"Parcelbonia", "Starting..."};   // what the LCD should show (redraw source)
uint32_t lcdRetryMs = 0;

// EEPROM: 'T' + offset(int32) at 0, 'S' + scale(float) at 8
const uint16_t EE_TARE = 0, EE_SCALE = 8;

// ---------------------------------------------------------------- helpers
void sendSnapshot() {
  SlaveSnapshot s;
  s.weightG = scale.grams();
  s.locked = !lockCoil.isUnlocked();
  s.ledOn = led.isOn();
  s.fanOn = fan.isOn();
  s.lcdOn = lcdPower.isOn();
  s.scaleOk = scale.ok();
  master.send(S_SNAPSHOT, &s, sizeof s);
}

void ack(uint8_t cmd, bool ok) {
  uint8_t a[2] = {cmd, (uint8_t)ok};
  master.send(S_ACK, a, 2);
}

void redraw() {
  lcd.print(0, rows[0]);
  lcd.print(1, rows[1]);
}

void lcdOn(bool on) {
  if (on == lcdPower.isOn() && (!on || lcd.present())) return;
  if (on) {
    lcdPower.on();
    if (lcd.begin()) redraw();      // waits 50 ms for the backpack BEFORE probing it
    lcdRetryMs = millis();
  } else {
    lcd.end();
    Wire.end();
    pinMode(Pin::LCD_SDA, INPUT);   // no pull-ups into the unpowered backpack
    pinMode(Pin::LCD_SCL, INPUT);
    lcdPower.off();
  }
}

void actuate(uint8_t dev, uint16_t value) {
  switch (dev) {
    case DEV_SOLENOID:
      if (value) ack(S_ACTUATE, lockCoil.unlock(value));   // false while cooling down
      else { lockCoil.lock(); ack(S_ACTUATE, true); }
      return;
    case DEV_LED: led.set(value); break;
    case DEV_FAN: fan.set(value); break;
    case DEV_LCD: lcdOn(value); break;
    default: ack(S_ACTUATE, false); return;
  }
  ack(S_ACTUATE, true);
}

// ---------------------------------------------------------------- sleep
void isrWake() { detachInterrupt(digitalPinToInterrupt(Pin::SLAVE_WAKE)); }

void goToSleep() {
  lockCoil.lock();
  led.off();
  fan.off();
  lcdOn(false);
  scale.powered(false);
  hxPower.off();
  keypad.sleepPins();
  ADCSRA &= ~_BV(ADEN);
  Serial.flush();

  set_sleep_mode(SLEEP_MODE_PWR_DOWN);
  sleep_enable();
  cli();
  EIFR = _BV(INTF0);
  attachInterrupt(digitalPinToInterrupt(Pin::SLAVE_WAKE), isrWake, LOW);
  sleep_bod_disable();              // must be immediately before sleep_cpu()
  sei();
  sleep_cpu();
  sleep_disable();
  // ---- awake (master pulsed D2 LOW) ----

  ADCSRA |= _BV(ADEN);
  hxPower.on();
  scale.powered(true);
  keypad.begin();
  lcdOn(true);
  mode = MODE_AUTO;
}

// ---------------------------------------------------------------- master commands
void handleMaster() {
  while (master.poll()) {
    const uint8_t* p = master.payload();
    uint8_t n = master.length();
    switch (master.cmd()) {
      case S_PING:
        master.send(S_PONG);
        break;
      case S_READ:
        sendSnapshot();
        break;
      case S_ACTUATE:
        if (n >= 3) actuate(p[0], p[1] | (p[2] << 8));
        break;
      case S_LCD_TEXT:
        if (n >= 1) {
          char t[17];
          uint8_t m = n - 1 > 16 ? 16 : n - 1;
          memcpy(t, p + 1, m);
          t[m] = 0;
          if (p[0] <= 1) strcpy(rows[p[0]], t);     // kept for the self-redraw
          if (lcdPower.isOn()) lcd.print(p[0], t);   // LCD may be switched off for a test
        }
        break;
      case S_TARE:
        scale.tare();
        saveTareWhenDone = true;
        ack(S_TARE, true);
        break;
      case S_CALIBRATE:
        if (n >= 2) {
          uint16_t g = p[0] | (p[1] << 8);
          float s = g ? (float)(scale.rawAverage() - scale.offset()) / g : 0;
          if (s > 1.0f || s < -1.0f) {
            scale.setScale(s);
            EEPROM.update(EE_SCALE, 'S');
            EEPROM.put(EE_SCALE + 1, s);
            ack(S_CALIBRATE, true);
          } else ack(S_CALIBRATE, false);      // nothing on the scale?
        }
        break;
      case S_SET_MODE:
        if (n >= 1 && p[0] <= MODE_SLEEP) mode = (SystemMode)p[0];
        ack(S_SET_MODE, true);
        break;
      default: break;
    }
  }
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(9600);
  pinMode(Pin::SLAVE_WAKE, INPUT);  // held HIGH by the shifter, master pulls LOW

  lockCoil.begin();
  led.begin();
  fan.begin();
  lcdPower.begin();
  hxPower.begin();
  keypad.begin();
  scale.begin();
  scale.powered(true);

  if (EEPROM.read(EE_SCALE) == 'S') {
    float s;
    EEPROM.get(EE_SCALE + 1, s);
    scale.setScale(s);
  }
  if (EEPROM.read(EE_TARE) == 'T') {
    int32_t o;
    EEPROM.get(EE_TARE + 1, o);
    scale.setOffset(o);
  } else {
    scale.tare();                   // very first boot: assume the box is empty
    saveTareWhenDone = true;
  }

  lcdOn(true);                      // shows rows[] ("Parcelbonia / Starting...")
}

void loop() {
  handleMaster();

  // LCD rail on but no backpack answered (not powered yet, glitch): retry every 1 s and
  // redraw the last two rows from RAM - does not depend on the master resending them
  if (mode != MODE_SLEEP && lcdPower.isOn() && !lcd.present() && millis() - lcdRetryMs >= 1000) {
    lcdRetryMs = millis();
    if (lcd.begin()) redraw();
  }

  switch (mode) {
    case MODE_AUTO:
    case MODE_MAINTENANCE: {
      char k = keypad.getKey();
      if (k) master.send(S_KEY, &k, 1);
      scale.update();
      lockCoil.update();            // auto-locks when the pulse time is over
      if (saveTareWhenDone && !scale.taring()) {
        saveTareWhenDone = false;
        int32_t o = scale.offset();
        EEPROM.update(EE_TARE, 'T');
        EEPROM.put(EE_TARE + 1, o);
      }
      break;
    }
    case MODE_SLEEP:
      goToSleep();
      break;
  }
}
