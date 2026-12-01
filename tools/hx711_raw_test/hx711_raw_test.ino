// hx711_raw_test.ino - standalone HX711 check for the SLAVE board (not part of the firmware).
// Upload to the slave, open Serial Monitor at 115200. Unplug the master<->slave TX/RX wires
// while testing. Re-upload slave/slave.ino when done.
//
// Noise fix test (no hardware changes):
//  - SCK rising edge is made SLOW: the pin is released to its internal pull-up instead of
//    being driven HIGH, so the edge does not ring and the HX711 sees one clock, not two.
//  - Every reading is checked; obviously corrupted ones (the 000..0111..1 pattern that
//    extra clock pulses produce, or a stuck full-scale value) are rejected.
//  - Output: raw  status(OK/BAD)  filtered(median of the last 5 good readings)

const uint8_t HX_PWR_EN = 4;    // LOW = HX711 powered (P-MOSFET)
const uint8_t HX_DT     = A1;
const uint8_t HX_SCK    = 6;

inline void sckHigh() { pinMode(HX_SCK, INPUT_PULLUP); }                      // slow, soft edge
inline void sckLow()  { digitalWrite(HX_SCK, LOW); pinMode(HX_SCK, OUTPUT); }  // driven low

long readRaw() {
  uint32_t v = 0;
  noInterrupts();
  for (uint8_t i = 0; i < 24; i++) {
    sckHigh();
    delayMicroseconds(10);             // pull-up edge is slow: give it time (< 60 us!)
    v = (v << 1) | digitalRead(HX_DT);
    sckLow();
    delayMicroseconds(10);
  }
  sckHigh();                           // 25th pulse: channel A, gain 128
  delayMicroseconds(10);
  sckLow();
  interrupts();
  if (v & 0x800000UL) v |= 0xFF000000UL;
  return (long)v;
}

// Extra clock pulses make the chip run out of bits early -> the rest read as 1s.
// Real readings almost never end in a long run of 1s (or 0s from a stuck line).
bool looksCorrupted(long raw) {
  uint32_t u = (uint32_t)raw & 0xFFFFFFUL;
  if (u == 0x7FFFFFUL || u == 0x800000UL) return true;        // stuck at full scale
  uint8_t ones = 0;
  while (ones < 24 && (u >> ones) & 1) ones++;
  return ones >= 7;                                           // 1-in-128 chance if real
}

long median5(long* a) {
  long b[5];
  memcpy(b, a, sizeof b);
  for (uint8_t i = 1; i < 5; i++)
    for (uint8_t j = i; j > 0 && b[j - 1] > b[j]; j--) { long t = b[j]; b[j] = b[j - 1]; b[j - 1] = t; }
  return b[2];
}

void setup() {
  Serial.begin(115200);
  pinMode(HX_PWR_EN, OUTPUT);
  digitalWrite(HX_PWR_EN, LOW);   // power the HX711
  sckLow();
  pinMode(HX_DT, INPUT);
  delay(500);
  Serial.println(F("raw\tstatus\tfiltered"));
}

void loop() {
  static long good[5];
  static uint8_t nGood = 0, bad = 0, total = 0;
  static uint32_t waitStart = millis();

  if (digitalRead(HX_DT) != LOW) {
    if (millis() - waitStart > 1000) {
      Serial.println(F("NO DATA - HX711 not answering (check VCC, GND, DT, SCK)"));
      waitStart = millis();
    }
    return;
  }
  waitStart = millis();
  long raw = readRaw();
  bool isBad = looksCorrupted(raw);
  total++;
  if (isBad) bad++;
  else { memmove(good, good + 1, 4 * sizeof(long)); good[4] = raw; if (nGood < 5) nGood++; }

  Serial.print(raw);
  Serial.print(isBad ? F("\tBAD\t") : F("\tOK\t"));
  if (nGood == 5) Serial.print(median5(good)); else Serial.print('-');
  if (total == 50) {
    Serial.print(F("\t[bad ")); Serial.print(bad * 2); Serial.print(F("% of last 50]"));
    total = bad = 0;
  }
  Serial.println();
}
