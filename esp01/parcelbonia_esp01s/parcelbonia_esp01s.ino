// =============================================================================
// Parcelbonia - ESP-01S bridge
//
// master Pro Mini  <-- PBComm frames, Serial 9600 -->  ESP-01S  <-- HTTPS -->  Firebase RTDB
//                  <-- wake pulse on GPIO2 (PCB trace to master D2, INT0; shared with SW3)
//
// ESP-01S notes:
//   * one UART: debug text shares the line with the master link (ASCII only; the master
//     ignores everything that is not a CRC-valid frame). Set DEBUG 0 to silence it.
//   * ~40 KB RAM: one TLS connection, website changes are polled every second.
//   * GPIO2 must be HIGH at boot (R13 pull-up does that); it is only ever pulled LOW.
//
// Database contract (devices/PB-01, see PARCELBONIA_SOFTWARE.md section 3):
//   mode                 "AUTO" | "MAINTENANCE" | "SLEEP"   website writes the request, ESP the actual
//   power                {awake, changedAt, reason}         reason boot|watchdog|dashboard|button|wake|door
//   live/...             sensors, actuators (+ speaker), inputs, status, heartbeat (RTC), espSeen (NTP)
//   live/lastCommand     {id, type, ok, err, ts}            result of the last website command
//   logs                 data log: PERIODIC every 3 min (RTC-aligned) + door/parcel/mode/... rows
//   access               RFID + keypad only
//   irLog / weightLog    Periodic (with every data log) + Changed rows
//   sleepLog             {start, wake, duration, source, wokeBy}   written only by the ESP
//   deliveries, cards, config, commands
//
// Every row the ESP writes gets ts = the master's DS3231 time (fallback: NTP; if neither is
// valid the row waits in LittleFS and its ts is filled in when a clock arrives). Rows are
// written with PUT under a key made once ("<tsMs>_<seq>"), so an upload retried after a
// lost reply overwrites itself instead of making a duplicate.
//
// Board: "Generic ESP8266 Module", Flash Size "1MB (FS:256KB OTA:~374KB)" - LittleFS is used.
// Libraries: ArduinoJson v7, PBComm (Parcelbonia). Plug into the ESP-01 socket (no wiring).
// Flash: hold SW1 (GPIO0), tap SW2 (reset), upload via J11; hold the master in reset.
// =============================================================================
#include <PBComm.h>          // communication protocol library (same frames as master/slave)
#include "ParcelCloud.h"     // Wi-Fi manager, Firebase client, LittleFS offline queue
#include <time.h>
#include "Secrets.h"         // API_KEY, FB_EMAIL, FB_PASS (git-ignored)

// ================= CONFIG =================
const char  *WIFI_SSID = "DORM-1ST_2.4G";            // default network (used if none saved)
const char  *WIFI_PASS = "BABES1209";
const char  *HOSTNAME  = "parcelbonia-esp";
const char  *AP_NAME   = "Parcelbonia-Setup";        // hotspot when Wi-Fi fails
const char  *AP_PASS   = "parcel1234";
const String DB_URL    = "https://parcelbonia-default-rtdb.asia-southeast1.firebasedatabase.app";
const String DEV       = "/devices/PB-01";
#define PIN_WAKE   2          // GPIO2 -> master D2 (pulled LOW briefly; otherwise INPUT, never HIGH)
#define POLL_MS    1000       // mode + commands (no live streams on the ESP-01S)
#define DEBUG      1          // 0 = no debug text on the master line
#define USE_FS     1          // LittleFS offline queue (needs the FS:256KB flash layout)
#define SLOW_MS    10000      // config + cards
#define FLUSH_MS   3000       // offline queue upload
#define TIME_MS    3600000UL  // push NTP time to the master every hour (and after every wake)
#define SEEN_MS    30000      // live/espSeen heartbeat (also while the master sleeps)
#define ACK_MS     1500       // wait for the master's E_ACK to a website command
#define CARD_ACK_MS 2000      // wait for E_ACK to E_CARD_SYNC_END
#define WEIGHT_STEP_G 20      // weightLog "Changed" threshold
#define LIVE_REFRESH_MS 10000 // live/* is uploaded on a change, else at most this often
// ==========================================

#if DEBUG
  #define DBG(x) pbLog(String(x))
#else
  #define DBG(x)
#endif

const char *UNKNOWN_TS = "__TS__";        // placeholder in a queued row until a clock is known

WifiManager    wifi;
FirebaseClient fb;
OfflineQueue   queue;
Link           master(Serial);

// what the master last told us
SystemMode deviceMode = MODE_AUTO;
bool       awake = false;                 // true once the master is heard (any frame)
bool       asleepKnown = false;           // the master REPORTED that it went to sleep (only then
                                          // a wake pulse is sent; at power-up it is awake)
Readings   last{};
bool       haveReadings = false;
uint32_t   masterUnix = 0;                // last valid RTC time from the master ...
unsigned long masterUnixAt = 0;           // ... and millis() when it arrived
unsigned long tAsleepAt = 0;              // millis() of the last awake=0 report
bool       inMaster = false;              // handleMaster() running (no re-entry)
uint32_t   framesIn = 0;                  // valid frames received from the master (diagnostics)
uint8_t    lastFrameCmd = 0;

// last E_ACK from the master
uint8_t ackCmd = 0, ackResult = 0;

String lastWebMode;                       // last /mode value acted on
unsigned long tModeSent = 0, tWakeFail = 0;
unsigned long tPoll = 0, tSlow = 0, tFlush = 0, tTime = 0, tSeen = 0;
bool announced = false;
int  wifiResult = 0;
uint32_t bootId = 0, seq = 0;             // row keys: "<tsMs>_<seq>"

// sleep log (persisted in /sleep.txt as key \t start \t source)
String sleepKey, sleepStart, sleepSource;
bool   wakeRequested = false;             // a website wake / mode request is waiting

String sentConfig;                        // last Config sent (as text) - resend only on change
bool   pendingCollect = false;            // parcel collected while offline -> fix deliveries later
String pendingEnroll;                     // "UID1,UID2" enrolled on the box, not yet saved in Firebase

// cards: ESP list (Firebase + pending enrolments, cached in /cards.txt) vs the master's EEPROM
String cardList;
bool   cardsTrusted = false;              // list came from Firebase (now or an earlier boot)
uint8_t nullCards = 0;                    // consecutive "null" /cards reads
bool   haveCardInfo = false;
CardInfo mCards{};                        // what the master reports
bool   cardSyncOn = false;
uint8_t cardSyncTries = 0;
unsigned long cardSyncAt = 0;
String cardSyncList;
bool   holdCards = true;                  // after boot/wake: wait for the first readings + 500 ms
unsigned long cardsFreeAt = 0;

// change detection for irLog / weightLog (stable for 2 readings)
int8_t  irLogged = -1, irCand = -1;  uint8_t irCandN = 0;
bool    wKnown = false; int32_t wLogged = 0, wCand = 0; uint8_t wCandN = 0;
uint32_t lastLogUnix = 0; unsigned long lastLogMs = 0;   // E_LOG duplicate filter
String   liveSig;                         // values of the last live/* upload (change detection)
unsigned long tLive = 0;
bool     forceLive = false;               // next readings are uploaded even if unchanged

// ================= helpers =================
String q(const String &s) {               // JSON string literal
  String o = "\"";
  for (char c : s) { if (c == '"' || c == '\\') o += '\\'; if ((uint8_t)c >= 0x20) o += c; }
  return o + "\"";
}
const char *modeName(uint8_t m) { return m == MODE_SLEEP ? "SLEEP" : m == MODE_MAINTENANCE ? "MAINTENANCE" : "AUTO"; }
int modeFromName(const String &s) { return s == "AUTO" ? MODE_AUTO : s == "MAINTENANCE" ? MODE_MAINTENANCE : s == "SLEEP" ? MODE_SLEEP : -1; }
const char *tf(bool b) { return b ? "true" : "false"; }

bool ntpOk() { return time(nullptr) > 1735689600; }

String msStr(uint64_t v) {
  char b[21]; int i = 20; b[i] = 0;
  do { b[--i] = '0' + v % 10; v /= 10; } while (v);
  return String(b + i);
}

// Now in unix ms: master RTC (counted on with the ESP's millis), then NTP, 0 = unknown.
uint64_t nowMs() {
  if (masterUnix) return (uint64_t)masterUnix * 1000 + (millis() - masterUnixAt);
  if (ntpOk()) { timeval tv; gettimeofday(&tv, nullptr); return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000; }
  return 0;
}
uint64_t ntpMs() {
  if (!ntpOk()) return 0;
  timeval tv; gettimeofday(&tv, nullptr);
  return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void noteMasterTime(uint32_t t) {
  if (t > 1735689600UL) { masterUnix = t; masterUnixAt = millis(); }
}

// Timestamp for a box row: the master's RTC time of the event, else now (RTC/NTP), else the
// placeholder (the row is then queued and stamped later). Never Firebase server time.
String tsFrom(uint32_t unixT) {
  if (unixT > 1735689600UL) return String(unixT) + "000";
  uint64_t n = nowMs();
  return n ? msStr(n) : String(UNKNOWN_TS);
}
String liveTs(const String &T) { return T == UNKNOWN_TS ? String("{\".sv\":\"timestamp\"}") : T; }
String espTs() { uint64_t n = ntpMs(); return n ? msStr(n) : String("{\".sv\":\"timestamp\"}"); }

String uidHex(const uint8_t *uid, uint8_t len) {
  String s;
  char b[3];
  for (uint8_t i = 0; i < len; i++) { sprintf(b, "%02X", uid[i]); s += b; }
  return s;
}
uint8_t hexToUid(const String &hex, uint8_t *out) {
  uint8_t n = 0;
  for (uint8_t i = 0; i + 1 < hex.length() && n < PB_UID_MAX; i += 2)
    out[n++] = strtoul(hex.substring(i, i + 2).c_str(), nullptr, 16);
  return n;
}

void handleMaster();
void pump() { if (!inMaster) handleMaster(); }   // read master frames between HTTPS calls

// Append-only row under its own key: PUT now, or keep it in LittleFS until online.
// Returns true when the row is safe (in Firebase or in the queue).
bool recordKey(const String &path, const String &key, const String &json) {
  String full = DEV + path + "/" + key;
  if (json.indexOf(UNKNOWN_TS) < 0 && wifi.online() && fb.ready()) {
    bool ok = fb.put(full, json);
    pump();
    if (ok) { DBG("[ESP] logged " + path); return true; }
    DBG("[ESP] log " + path + " FAILED, code " + String(fb.lastCode()) + " -> kept offline");
  }
  return queue.add(full, json);              // LittleFS, uploaded when Firebase is back
}
bool record(const String &path, const String &T, const String &json) {
  if (T == UNKNOWN_TS)                       // key made later, when a clock is known
    return queue.add(DEV + path + "/@" + String(bootId) + ":" + String(millis()) + ":" + String(seq++), json);
  return recordKey(path, T + "_" + String(seq++), json);
}

// Queue hook: stamps rows that were stored without a clock. Same boot: ts = now - age.
// Earlier boot (age unknown): ts = now, flagged tsApprox.
bool prepareRow(String &path, String &json) {
  int at = path.lastIndexOf("/@");
  if (at < 0) return true;
  uint64_t now = nowMs();
  if (!now) return false;                    // still no clock: keep it
  String tag = path.substring(at + 2);
  int c1 = tag.indexOf(':'), c2 = tag.indexOf(':', c1 + 1);
  if (c1 < 0 || c2 < 0) return false;
  uint32_t boot = strtoul(tag.substring(0, c1).c_str(), nullptr, 10);
  uint32_t ms = strtoul(tag.substring(c1 + 1, c2).c_str(), nullptr, 10);
  uint64_t ts = now;
  String stamp;
  if (boot == bootId && millis() - ms < now) { ts = now - (millis() - ms); stamp = msStr(ts); }
  else stamp = msStr(ts) + ",\"tsApprox\":true";
  json.replace(UNKNOWN_TS, stamp);
  path = path.substring(0, at + 1) + msStr(ts) + "_" + tag.substring(c2 + 1);
  return true;
}

// Live state: only useful online, newest wins.
void live(const String &path, const String &json) {
  if (wifi.online() && fb.ready()) { fb.patch(DEV + path, json); pump(); }
}

void lastCommand(const String &id, const String &type, bool ok, const char *err) {
  if (!(wifi.online() && fb.ready())) return;
  fb.put(DEV + "/live/lastCommand", "{\"id\":" + q(id) + ",\"type\":" + q(type) + ",\"ok\":" + tf(ok) +
         ",\"err\":" + (err ? q(err) : String("null")) + ",\"ts\":" + espTs() + "}");
}

// Wait for the master's E_ACK to `cmd`: 1 ok, 0 refused, -1 no answer.
int waitAck(uint8_t cmd, unsigned long ms = ACK_MS) {
  unsigned long t0 = millis();
  while (millis() - t0 < ms) {
    handleMaster();
    if (ackCmd == cmd) return ackResult;
    delay(2);
  }
  return -1;
}
void sendToMaster(uint8_t cmd, const void *p = nullptr, uint8_t n = 0) {
  ackCmd = 0;
  master.send(cmd, p, n);
}

// Wake pulse with confirmation: 20 / 35 / 50 ms (all < 60 ms, so an awake master never takes
// one for a button press), each followed by up to 1.5 s waiting for awake=1.
// Silent for 10 s since boot: it may be asleep without the ESP knowing (it slept while the
// ESP was not hearing it). Only used for a website request, never on its own at boot.
bool silentMaster() { return !awake && !framesIn && millis() > 10000; }

bool wakeMaster() {
  crumb("wakeMaster");
  if (awake || !(asleepKnown || silentMaster())) return awake;  // only a sleeping / silent master
  unsigned long since = millis() - tAsleepAt;
  if (since < 300) delay(300 - since);       // the master needs a moment to really sleep
  static const uint8_t PULSE[3] = {20, 35, 50};
  for (uint8_t i = 0; i < 3 && !awake; i++) {
    DBG("[ESP] wake pulse " + String(PULSE[i]) + " ms -> master D2");
    pinMode(PIN_WAKE, OUTPUT);
    digitalWrite(PIN_WAKE, LOW);
    delay(PULSE[i]);
    pinMode(PIN_WAKE, INPUT);
    unsigned long t0 = millis();
    while (!awake && millis() - t0 < 1500) { handleMaster(); delay(2); }
  }
  if (!awake) DBG(F("[ESP] master did not wake"));
  return awake;
}

// returns: 1 sent + confirmed, 0 refused, -1 no answer, -2 could not wake
int sendSetMode(int m) {
  if (m < 0) return 0;
  if ((asleepKnown || silentMaster()) && m != MODE_SLEEP) {   // asleep (or silent): wake it first
    wakeRequested = true;
    // A master that REPORTED sleeping and did not wake = failure. A merely silent one may be
    // awake with its reports lost (master TX -> ESP RX): send the mode anyway, it obeys.
    if (!wakeMaster() && asleepKnown) { tWakeFail = millis(); return -2; }
  }
  if (asleepKnown) return 1;                 // SLEEP while asleep: nothing to do
  // awake, or not heard from yet (ESP just started): just send it, the ACK tells us
  uint8_t b = m;
  sendToMaster(E_SET_MODE, &b, 1);
  tModeSent = millis();
  DBG(String("[ESP] -> master MODE ") + modeName(m));
  return waitAck(E_SET_MODE);
}

// ================= files =================
String loadFile(const char *path) {
  File f = LittleFS.open(path, "r");
  if (!f) return "";
  String s = f.readString(); f.close(); return s;
}
void saveFile(const char *path, const String &s) {
  File f = LittleFS.open(path, "w");
  if (f) { f.print(s); f.close(); }
}

// ================= cards (online list -> LittleFS cache -> master EEPROM) =================
bool listHas(const String &list, const String &uid) {
  return ("," + list + ",").indexOf("," + uid + ",") >= 0;
}
String listAdd(const String &list, const String &uid) {
  if (!uid.length() || listHas(list, uid)) return list;
  return list.length() ? list + "," + uid : uid;
}
String listRemove(const String &list, const String &uid) {
  String s = "," + list + ",";
  s.replace("," + uid + ",", ",");
  if (s.length() <= 2) return "";
  return s.substring(1, s.length() - 1);
}

// count + order-independent CRC of a "UID1,UID2" list (same as the master's CardStore::crc)
void listInfo(const String &list, uint8_t &count, uint8_t &crc) {
  count = 0; crc = 0;
  int start = 0;
  while (start < (int)list.length()) {
    int comma = list.indexOf(',', start);
    if (comma < 0) comma = list.length();
    uint8_t uid[PB_UID_MAX];
    uint8_t n = hexToUid(list.substring(start, comma), uid);
    if (n) { count++; crc += pbCardCrc(uid, n); }
    start = comma + 1;
  }
}

// Transactional sync: E_CARD_SYNC{count,crc}, E_CARD_ADD..., E_CARD_SYNC_END -> E_ACK.
void sendCardFrames(const String &list) {
  uint8_t head[2];
  listInfo(list, head[0], head[1]);
  ackCmd = 0;
  master.send(E_CARD_SYNC, head, 2);
  delay(25);
  int start = 0;
  while (start < (int)list.length()) {
    int comma = list.indexOf(',', start);
    if (comma < 0) comma = list.length();
    uint8_t p[1 + PB_UID_MAX];
    p[0] = hexToUid(list.substring(start, comma), p + 1);
    if (p[0]) { master.send(E_CARD_ADD, p, p[0] + 1); delay(25); }  // pace: master UART buffer
    start = comma + 1;
  }
  master.send(E_CARD_SYNC_END);
  cardSyncAt = millis();
  DBG("[ESP] cards -> master (try " + String(cardSyncTries) + "): " + (list.length() ? list : String("(none)")));
}

void startCardSync() {
  crumb("card sync");
  cardSyncList = cardList;
  cardSyncTries = 1;
  cardSyncOn = true;
  sendCardFrames(cardSyncList);
}

void cardSyncDone(bool ok) {                     // E_ACK to E_CARD_SYNC_END, or timeout
  if (!cardSyncOn) return;
  if (ok) { cardSyncOn = false; DBG(F("[ESP] master committed the card list")); return; }
  if (cardSyncTries < 3) { cardSyncTries++; sendCardFrames(cardSyncList); return; }
  cardSyncOn = false;
  haveCardInfo = false;                          // try again after the next E_CARD_INFO (10 s)
  DBG(F("[ESP] card sync failed 3x - retry later"));
}

// Compare the master's EEPROM (count + CRC from E_CARD_INFO) with our list; sync on mismatch.
void checkCards() {
  if (!awake || !haveCardInfo || cardSyncOn) return;
  if (holdCards && (!cardsFreeAt || millis() < cardsFreeAt)) return;
  holdCards = false;
  uint8_t n, crc;
  listInfo(cardList, n, crc);
  if (n == mCards.count && crc == mCards.crc) return;
  // never strip the master's cards with a list we have no reason to trust
  if (!cardsTrusted || n > 20) return;
  DBG("[ESP] cards differ (box " + String(mCards.count) + "/" + String(mCards.crc, HEX) +
      ", list " + String(n) + "/" + String(crc, HEX) + ") -> sync");
  startCardSync();
}

// Write a freshly enrolled card to Firebase. Kept in /enroll.txt and retried until it works,
// and meanwhile it stays in the list sent to the master (so a sync never deletes it).
bool saveEnrolledCard(const String &uid, const String &T) {
  if (!(wifi.online() && fb.ready())) return false;
  bool ok = fb.patch(DEV + "/cards/" + uid, "{\"uid\":" + q(uid) + ",\"name\":\"New card\",\"owner\":\"\",\"active\":true,\"addedAt\":" + liveTs(T) + "}");
  DBG("[ESP] card " + uid + " -> Firebase " + (ok ? "saved" : "FAILED, code " + String(fb.lastCode()) + " (will retry)"));
  return ok;
}

void retryPendingEnroll() {
  String rest = pendingEnroll;
  int start = 0;
  while (start < (int)rest.length()) {
    int comma = rest.indexOf(',', start);
    if (comma < 0) comma = rest.length();
    String uid = rest.substring(start, comma);
    if (saveEnrolledCard(uid, tsFrom(0))) pendingEnroll = listRemove(pendingEnroll, uid);
    start = comma + 1;
  }
  saveFile("/enroll.txt", pendingEnroll);
}

void pollCards() {
  String raw = fb.get(DEV + "/cards");
  pump();
  if (fb.lastCode() != 200) return;              // failed read: no change
  raw.trim();
  JsonDocument doc;
  String list;
  if (!raw.length() || raw == "null") {
    // empty: only believe it after 3 reads in a row (30 s), so one odd reply can't wipe the box
    if (++nullCards < 3 && cardList.length()) return;
  } else {
    nullCards = 0;
    if (deserializeJson(doc, raw)) return;
    for (JsonPair kv : doc.as<JsonObject>()) {
      bool active = kv.value()["active"] | true;
      if (active) list = listAdd(list, kv.key().c_str());
    }
    saveFile("/cardnames.json", raw);            // names for the access log, offline too
  }
  // a card that was enrolled on the box but is not in Firebase yet must not be deleted
  int start = 0;
  while (start < (int)pendingEnroll.length()) {
    int comma = pendingEnroll.indexOf(',', start);
    if (comma < 0) comma = pendingEnroll.length();
    list = listAdd(list, pendingEnroll.substring(start, comma));
    start = comma + 1;
  }
  cardsTrusted = true;
  if (list != cardList) {
    cardList = list;
    saveFile("/cards.txt", list);
    checkCards();
  }
}

String cardName(const String &uid) {
  String raw = loadFile("/cardnames.json");
  JsonDocument d;
  if (raw.length() && !deserializeJson(d, raw)) {
    const char *n = d[uid]["name"] | (const char *)nullptr;
    if (n) return n;
  }
  return "Card " + uid;
}

// ================= config (website -> master) =================
void pollConfig() {
  String raw = fb.get(DEV + "/config");
  pump();
  if (fb.lastCode() != 200 || !raw.length() || raw == "null") return;
  JsonDocument d;
  if (deserializeJson(d, raw)) return;
  Config c;
  c.logIntervalS = (uint16_t)((d["logIntervalMs"] | 180000) / 1000);
  c.autoLockS = d["autoLockSeconds"] | 10;
  // website: fan {auto, onAt, offAt} (older format: thresholdC / hysteresisC)
  JsonVariant fan = d["fan"];
  float onAt  = fan["onAt"]  | (fan["thresholdC"] | 40.0f);
  float offAt = fan["offAt"] | (onAt - (fan["hysteresisC"] | 3.0f));
  bool autoFan = fan["auto"] | true;
  if (!autoFan) { onAt = 99.0f; offAt = 98.0f; }   // thermostat never switches it on
  c.fanOnC10 = (int16_t)lroundf(onAt * 10);
  c.fanOffC10 = (int16_t)lroundf(offAt * 10);
  String txt = String(c.logIntervalS) + "/" + c.autoLockS + "/" + c.fanOnC10 + "/" + c.fanOffC10;
  if (txt == sentConfig || !awake) return;
  sendToMaster(E_CONFIG, &c, sizeof c);
  int ack = waitAck(E_CONFIG);
  // only remember it once the master answered; a lost frame is retried on the next poll.
  // A refusal (invalid values) is remembered too, so it is not re-sent every poll.
  if (ack >= 0) sentConfig = txt;
  DBG("[ESP] config -> master: " + txt + (ack == 1 ? " (ok)" : ack == 0 ? " (refused)" : " (no ack, will retry)"));
}

void sendTime() {
  if (!ntpOk() || !awake) return;                // retried right after the next wake
  uint32_t t = time(nullptr);
  master.send(E_TIME, &t, 4);
  tTime = millis();
}

// ================= master -> Firebase =================
String hex2(uint8_t v) { char b[3]; sprintf(b, "%02X", v); return b; }

void irRow(const String &T, uint8_t v, const char *ev) {
  record("/irLog", T, "{\"ts\":" + T + ",\"value\":" + String(v) + ",\"event\":" + q(ev) + "}");
}
void weightRow(const String &T, int32_t g, int32_t deltaG, bool sim, const char *ev) {
  record("/weightLog", T, "{\"ts\":" + T + ",\"value\":" + String(g / 1000.0f, 3) + ",\"delta\":" +
         String(deltaG / 1000.0f, 3) + ",\"simulated\":" + tf(sim) + ",\"event\":" + q(ev) + "}");
}

void onReadings(const Readings &r) {
  noteMasterTime(r.unixTime);
  last = r;
  haveReadings = true;
  awake = true;                           // readings only come from an awake master
  asleepKnown = false;
  deviceMode = (SystemMode)r.mode;        // the master's current mode, every 2 s
  if (holdCards && !cardsFreeAt) cardsFreeAt = millis() + 500;   // first readings after wake/boot
  String T = tsFrom(r.unixTime);
  if (sleepKey.length()) {                // a sleep row is still open but the box is awake
    extern void closeSleep(const String &, const char *);
    closeSleep(T, "unknown");
  }
  String L = liveTs(T);
  bool sim = r.flags & RF_SIM_WEIGHT;

  // the values only (no timestamps): an unchanged box is uploaded every 10 s, not every 2 s
  String sig = String(r.irBlocked) + "," + String(r.weightG) + "," + String(r.doorOpen) + "," +
               String(r.batteryPct) + "," + String(r.tempC10) + "," + String(r.locked) + String(r.ledOn) +
               String(r.fanOn) + "," + String(r.flags) + "," + String(r.mode) + "," +
               String(haveCardInfo ? mCards.count : 255) + String(haveCardInfo ? mCards.crc : 0);
  bool upload = forceLive || sig != liveSig || !tLive || millis() - tLive >= LIVE_REFRESH_MS;

  String j = "{";
  j += "\"sensors/presence\":{\"value\":" + String(r.irBlocked) + ",\"ts\":" + L + "},";
  j += "\"sensors/weight\":{\"value\":" + String(r.weightG / 1000.0f, 3) + ",\"simulated\":" + tf(sim) + ",\"ts\":" + L + "},";
  j += "\"sensors/door\":{\"value\":" + String(r.doorOpen) + ",\"ts\":" + L + "},";
  j += "\"sensors/battery\":{\"value\":" + String(r.batteryPct) + ",\"mv\":" + String(r.batteryMv) +
       ",\"low\":" + tf(r.batteryMv && r.batteryMv < 13800) + ",\"ts\":" + L + "},";
  j += "\"sensors/temperature\":{\"value\":" + String(r.tempC10 / 10.0f, 1) + ",\"ts\":" + L + "},";
  j += "\"actuators/lock\":{\"state\":" + String(tf(!r.locked)) + ",\"ts\":" + L + "},";
  j += "\"actuators/led\":{\"state\":" + String(tf(r.ledOn)) + ",\"ts\":" + L + "},";
  j += "\"actuators/fan\":{\"state\":" + String(tf(r.fanOn)) + ",\"ts\":" + L + "},";
  j += "\"status\":{\"clockOk\":" + String(tf(r.flags & RF_RTC_OK)) +
       ",\"slaveOk\":" + tf(r.flags & RF_SLAVE_OK) +
       ",\"parcelInside\":" + tf(r.flags & RF_PARCEL) +
       ",\"scaleOk\":" + tf(r.flags & RF_SCALE_OK) +
       ",\"boxClock\":" + (r.unixTime > 1735689600UL ? String(r.unixTime) + "000" : String("0")) +
       ",\"cardsCrc\":" + (haveCardInfo ? q(hex2(mCards.crc)) : String("null")) +
       ",\"cardsCount\":" + (haveCardInfo ? String(mCards.count) : String("null")) +
       ",\"queuedBytes\":" + String((unsigned long)queue.bytes()) +
       ",\"crcErrors\":{\"slave\":" + String(mCards.slaveCrcErrors) + ",\"esp\":" + String(mCards.espCrcErrors) + "}},";
  j += "\"heartbeat\":" + L + "}";
  if (upload && ESP.getFreeHeap() < 6000) {      // low memory: skip, the next readings retry
    DBG("[ESP] low heap " + String(ESP.getFreeHeap()) + " - live upload skipped");
    upload = false;
  }
  if (upload) {
    live("/live", j);
    liveSig = sig;
    tLive = millis();
    forceLive = false;
  }

  // irLog "Changed": a new IR value seen in 2 readings in a row
  if (irLogged < 0) irLogged = r.irBlocked;
  else if (r.irBlocked != irLogged) {
    if (r.irBlocked == irCand) irCandN++; else { irCand = r.irBlocked; irCandN = 1; }
    if (irCandN >= 2) { irRow(T, r.irBlocked, "Changed"); irLogged = r.irBlocked; irCandN = 0; }
  } else irCandN = 0;
  // weightLog "Changed": more than 20 g away from the last logged value, stable for 2 readings
  if (!wKnown) { wKnown = true; wLogged = r.weightG; }
  else if (abs(r.weightG - wLogged) > WEIGHT_STEP_G) {
    if (wCandN && abs(r.weightG - wCand) <= WEIGHT_STEP_G / 2) wCandN++; else { wCand = r.weightG; wCandN = 1; }
    if (wCandN >= 2) { weightRow(T, r.weightG, r.weightG - wLogged, sim, "Changed"); wLogged = r.weightG; wCandN = 0; }
  } else wCandN = 0;
}

// Data-log row: sensor values + what happened. Periodic rows: type PERIODIC, source device.
bool logRow(const String &T, const Readings &r, const String &event, const char *type, uint8_t mode) {
  bool periodic = !event.length();
  return record("/logs", T, "{\"ts\":" + T + ",\"event\":" + q(periodic ? String("Periodic log") : event) +
         ",\"source\":" + (periodic ? "\"device\"" : "\"event\"") + ",\"type\":" + q(type) +
         ",\"mode\":" + q(modeName(mode)) + ",\"sensors\":{\"presence\":" + String(r.irBlocked) +
         ",\"weight\":" + String(r.weightG / 1000.0f, 3) + ",\"door\":" + String(r.doorOpen) +
         ",\"battery\":" + String(r.batteryPct) + "},\"temperature\":" + String(r.tempC10 / 10.0f, 1) +
         (r.flags & RF_SIM_WEIGHT ? ",\"weightSimulated\":true" : "") + "}");
}

void onLog(const Readings &r) {
  uint8_t ack[2] = {E_LOG, 1};
  // the master re-sends until it sees the ACK: a repeat (same RTC second) is only ACKed
  bool dup = r.unixTime ? r.unixTime == lastLogUnix : (lastLogMs && millis() - lastLogMs < 3500);
  if (dup) { master.send(E_ACK, ack, 2); return; }
  noteMasterTime(r.unixTime);
  last = r;
  String T = tsFrom(r.unixTime);
  if (!logRow(T, r, "", "PERIODIC", r.mode)) return;   // not stored: no ACK, the master re-sends
  lastLogUnix = r.unixTime;
  lastLogMs = millis();
  master.send(E_ACK, ack, 2);              // stored (Firebase or LittleFS): stop re-sending
  irRow(T, r.irBlocked, "Periodic");
  irLogged = r.irBlocked;
  weightRow(T, r.weightG, wKnown ? r.weightG - wLogged : 0, r.flags & RF_SIM_WEIGHT, "Periodic");
  wKnown = true; wLogged = r.weightG;
  DBG("[ESP] 3-min log row");
}

void access(const String &T, const String &event, const String &person, const String &method,
            const String &result, const String &uid = "") {
  record("/access", T, "{\"ts\":" + T + ",\"event\":" + q(event) + ",\"person\":" + q(person) +
         ",\"method\":" + q(method) + ",\"result\":" + q(result) +
         (uid.length() ? ",\"uid\":" + q(uid) : String("")) + "}");
}

void markCollected(const String &T) {               // newest "Delivered" deliveries -> Retrieved
  String raw = fb.get(DEV + "/deliveries", "orderBy=%22ts%22&limitToLast=10");
  if (fb.lastCode() == 400) raw = fb.get(DEV + "/deliveries", "orderBy=%22%24key%22&limitToLast=10");   // no index
  pump();
  if (fb.lastCode() != 200) { pendingCollect = true; return; }
  pendingCollect = false;
  JsonDocument d;
  if (!raw.length() || raw == "null" || deserializeJson(d, raw)) return;
  for (JsonPair kv : d.as<JsonObject>()) {
    String st = kv.value()["status"] | "Delivered";
    if (st == "Delivered" || st == "In box") {
      fb.patch(DEV + "/deliveries/" + kv.key().c_str(), "{\"status\":\"Retrieved\",\"retrievedAt\":" + liveTs(T) + "}");
      pump();
    }
  }
}

// Delivery IDs 001, 002 ... Counter kept in LittleFS; when online, Firebase decides
// (deliveries cleared on the website -> back to 001; local file lost -> continue).
String nextDeliveryId() {
  uint32_t n = loadFile("/delivery.txt").toInt() + 1;
  if (wifi.online() && fb.ready()) {
    String raw = fb.get(DEV + "/deliveries", "orderBy=%22%24key%22&limitToLast=1");
    pump();
    if (fb.lastCode() == 200) {
      JsonDocument d;
      if (!raw.length() || raw == "null") { if (!queue.bytes()) n = 1; }
      else if (!deserializeJson(d, raw))
        for (JsonPair kv : d.as<JsonObject>()) {
          uint32_t fbNo = kv.value()["seq"] | 0;
          if (fbNo + 1 > n) n = fbNo + 1;
        }
    }
  }
  saveFile("/delivery.txt", String(n));
  char id[8]; snprintf(id, sizeof id, "%03lu", (unsigned long)n);
  return id;
}

void speakerLive(uint8_t track, const char *source, const String &T) {
  live("/live/actuators/speaker", "{\"track\":" + String(track) + ",\"source\":" + q(source) + ",\"ts\":" + liveTs(T) + "}");
}

// Routing (section 8): RFID + keypad -> access; everything else -> logs (one row per event).
void onEvent(const EventMsg &e) {
  crumb("onEvent " + String(e.type));
  noteMasterTime(e.unixTime);
  String T = tsFrom(e.unixTime);
  bool cardEvent = e.type == EV_RFID_OK || e.type == EV_RFID_DENIED || e.type == EV_RFID_SCAN ||
                   e.type == EV_ENROLLED || e.type == EV_CARD_FULL;
  String uid = (cardEvent && e.data[0] && e.data[0] <= PB_UID_MAX) ? uidHex(e.data + 1, e.data[0]) : "";
  int32_t grams; memcpy(&grams, e.data, 4);
  const char *type = "EVENT";
  String event;                          // text of the access / data-log row
  String person, method, result;         // set = access-log row
  uint8_t track = 0;                     // sound the master played for this event

  switch (e.type) {
    case EV_DOOR_OPENED:  type = "DOOR_OPENED"; event = "Door opened"; break;
    case EV_DOOR_CLOSED:  type = "DOOR_CLOSED"; event = "Door closed"; break;
    case EV_PARCEL_IN:
      type = "PARCEL_IN"; track = 3;
      event = "Parcel delivered (" + String(abs(grams) / 1000.0f, 2) + " kg)";
      {
        String id = nextDeliveryId();
        record("/deliveries", T, "{\"ts\":" + T + ",\"weight\":" + String(abs(grams) / 1000.0f, 3) +
               ",\"status\":\"Delivered\",\"parcelId\":\"" + id + "\",\"seq\":" + String(id.toInt()) +
               (last.flags & RF_SIM_WEIGHT ? ",\"weightSimulated\":true" : "") + "}");
      }
      break;
    case EV_PARCEL_REMOVED:
      type = "PARCEL_REMOVED"; event = "Parcel retrieved";
      if (wifi.online() && fb.ready()) markCollected(T); else pendingCollect = true;
      break;
    case EV_RFID_OK:
      type = "RFID_OK"; track = 1;
      event = "Access granted - unlocked"; person = cardName(uid); method = "RFID"; result = "Granted";
      live("/live/inputs/rfid", "{\"uid\":" + q(uid) + ",\"name\":" + q(person) + ",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_RFID_DENIED:
      type = "RFID_DENIED"; track = 2;
      event = "Unknown card " + uid; person = "Unknown"; method = "RFID"; result = "Denied";
      live("/live/inputs/rfid", "{\"uid\":" + q(uid) + ",\"name\":\"Unknown card\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_ENROLLED:
      type = "ENROLLED"; track = 1;
      event = "Card enrolled " + uid; person = "Owner"; method = "RFID"; result = "Granted";
      // the master already stored it in EEPROM; keep it in every list we send back
      cardList = listAdd(cardList, uid);
      saveFile("/cards.txt", cardList);
      if (!saveEnrolledCard(uid, T)) {
        pendingEnroll = listAdd(pendingEnroll, uid);
        saveFile("/enroll.txt", pendingEnroll);
      }
      live("/live/inputs/rfid", "{\"uid\":" + q(uid) + ",\"name\":\"New card\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_CARD_FULL:
      type = "CARD_FULL"; track = 2;
      event = "Enroll failed: card memory full"; person = "Owner"; method = "RFID"; result = "Denied";
      live("/live/inputs/rfid", "{\"uid\":" + q(uid) + ",\"name\":\"Card memory full (20)\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_PIN_OK:
      type = "PIN_OK"; track = 1;
      event = "Rider code accepted - unlocked"; person = "Rider"; method = "Keypad"; result = "Granted";
      live("/live/inputs/keypad", "{\"key\":\"******\",\"result\":\"Accepted\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_PIN_DENIED:
      type = "PIN_DENIED"; track = 2;
      event = "Wrong rider code"; person = "Unknown"; method = "Keypad"; result = "Denied";
      live("/live/inputs/keypad", "{\"key\":\"******\",\"result\":\"Denied\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_LOCKOUT:
      type = "LOCKOUT"; track = 5;
      event = "Keypad locked " + String(e.data[0]) + " s (too many wrong codes)";
      person = "Unknown"; method = "Keypad"; result = "Denied";
      break;
    case EV_RFID_SCAN: {
      bool enrolled = e.data[0] && e.data[0] < sizeof(e.data) - 1 && e.data[1 + e.data[0]];
      type = "RFID_SCAN";
      event = "Reader test: card " + uid + (enrolled ? " (enrolled)" : " (not enrolled)");
      live("/live/inputs/rfid", "{\"uid\":" + q(uid) + ",\"name\":" +
           q(enrolled ? "Test OK - " + cardName(uid) : String("Test OK - not enrolled")) + ",\"ts\":" + liveTs(T) + "}");
      break;
    }
    case EV_TEST: {
      bool running = e.data[1];
      const char *what = e.data[0] == TEST_RFID ? "Reader" : e.data[0] == TEST_KEYPAD ? "Keypad" : "Input";
      type = "TEST"; event = String(what) + " test " + (running ? "started" : "ended");
      if (e.data[0] == TEST_RFID)
        live("/live/inputs/rfid", String("{\"uid\":\"\",\"name\":") + q(running ? "Scanner on - tap a card" : "Scanner off") + ",\"ts\":" + liveTs(T) + "}");
      else if (e.data[0] == TEST_KEYPAD)
        live("/live/inputs/keypad", String("{\"key\":\"\",\"result\":") + q(running ? "Test on - press keys" : "Test off") + ",\"ts\":" + liveTs(T) + "}");
      break;
    }
    case EV_KEY:
      type = "KEY"; event = "Keypad test: key " + String((char)e.data[0]);
      live("/live/inputs/keypad", "{\"key\":" + q(String((char)e.data[0])) + ",\"result\":\"Pressed\",\"ts\":" + liveTs(T) + "}");
      break;
    case EV_SENSOR_CHECK: {
      const char *names[] = {"All sensors", "Parcel presence", "Load cell", "Door switch", "Battery", "Temperature"};
      type = "SENSOR_CHECK"; event = String("Sensor check: ") + (e.data[0] <= 5 ? names[e.data[0]] : "Sensor");
      break;
    }
    case EV_LOW_BATTERY: {
      uint16_t mv; memcpy(&mv, e.data, 2);
      type = "LOW_BATTERY"; event = "Low battery (" + String(mv / 1000.0f, 2) + " V)";
      break;
    }
    case EV_REMOTE_UNLOCK: type = "REMOTE_UNLOCK"; event = "Unlocked remotely (dashboard)"; break;
    case EV_FORCED_OPEN:   type = "FORCED_OPEN"; track = 5; event = "Door opened while locked"; break;
    case EV_NO_PARCEL:     type = "NO_PARCEL"; event = "Rider closed the door - no parcel detected"; break;
    case EV_UNLOCK_TIMEOUT: type = "UNLOCK_TIMEOUT"; event = "Unlocked but door not opened - relocked"; break;
    case EV_SLAVE_FAIL:    type = "SLAVE_FAIL"; event = "Slave did not wake"; break;
    default:               event = "Event " + String(e.type); break;
  }

  if (method.length()) {
    access(T, event, person, method, result, uid);
  } else {
    Readings snap = last;                // sensor values at that moment
    if (e.type == EV_DOOR_OPENED || e.type == EV_FORCED_OPEN) snap.doorOpen = 1;
    if (e.type == EV_DOOR_CLOSED) snap.doorOpen = 0;
    logRow(T, snap, event, type, deviceMode);
  }
  if (track) speakerLive(track, "event", T);
  DBG(String("[ESP] event ") + type);
}

// ================= sleep log =================
void saveSleep() { saveFile("/sleep.txt", sleepKey.length() ? sleepKey + "\t" + sleepStart + "\t" + sleepSource : String("")); }

void openSleep(const String &T, const char *source) {
  sleepStart = T == UNKNOWN_TS ? String("0") : T;
  sleepSource = source;
  sleepKey = sleepStart + "_" + String(seq++);
  saveSleep();
  recordKey("/sleepLog", sleepKey, "{\"start\":" + sleepStart + ",\"source\":" + q(sleepSource) + "}");   // open row
}

// Close OUR row (known key) with wake, duration and who woke the box. Older rows that were
// left open are marked wokeBy "unknown" without a duration (no more 26-day "sleeps").
void closeSleep(const String &T, const char *wokeBy) {
  crumb("closeSleep");
  if (!sleepKey.length()) return;
  String key = sleepKey, wake = T == UNKNOWN_TS ? String("0") : T;
  sleepKey = "";                             // first: closeSleep must not run twice
  String dur = "null";
  long long s = atoll(sleepStart.c_str()), w = atoll(wake.c_str());
  if (s > 0 && w >= s) dur = String((long long)(w - s));
  recordKey("/sleepLog", key, "{\"start\":" + sleepStart + ",\"wake\":" + wake + ",\"duration\":" + dur +
            ",\"source\":" + q(sleepSource) + ",\"wokeBy\":" + q(wokeBy) + "}");
  saveSleep();
  if (!(wifi.online() && fb.ready())) return;
  String raw = fb.get(DEV + "/sleepLog", "orderBy=%22start%22&limitToLast=5");
  if (fb.lastCode() == 400) raw = fb.get(DEV + "/sleepLog", "orderBy=%22%24key%22&limitToLast=5");   // no index
  pump();
  JsonDocument d;
  if (fb.lastCode() != 200 || !raw.length() || raw == "null" || deserializeJson(d, raw)) return;
  for (JsonPair kv : d.as<JsonObject>()) {
    if (key == kv.key().c_str()) continue;
    if (!kv.value()["wake"].isNull() || !kv.value()["wokeBy"].isNull()) continue;
    fb.patch(DEV + "/sleepLog/" + kv.key().c_str(), "{\"wokeBy\":\"unknown\"}");
    pump();
  }
}

void onModeState(const ModeState &s) {
  crumb("onModeState");
  noteMasterTime(s.unixTime);
  String T = tsFrom(s.unixTime);
  bool boot = s.reason == BY_BOOT || s.reason == BY_WATCHDOG;
  const char *reason = s.reason == BY_BUTTON ? "button" : s.reason == BY_REMOTE ? "dashboard"
                     : s.reason == BY_WAKE ? "wake" : s.reason == BY_DOOR ? "door"
                     : s.reason == BY_WATCHDOG ? "watchdog" : "boot";
  bool wasAwake = awake;
  deviceMode = (SystemMode)s.mode;
  awake = s.awake;
  asleepKnown = !awake;
  if (!awake) tAsleepAt = millis();
  DBG(String("[ESP] master state ") + modeName(s.mode) + (awake ? " awake" : " ASLEEP") + " (" + reason + ")" +
      (s.changed ? "" : " - no change"));
  if (!s.changed && !boot) return;           // same-mode confirmation: no rows

  if (boot) {
    sentConfig = "";                         // master lost its RAM: resend config + time
    lastWebMode = "";                        // website mode is re-applied by pollMode()
    tTime = 0;
    holdCards = true; cardsFreeAt = 0; haveCardInfo = false;
  } else {
    lastWebMode = modeName(s.mode);          // device decided (button / wake): mirror it
    if (wifi.online() && fb.ready()) { fb.put(DEV + "/mode", q(lastWebMode)); pump(); }
  }

  forceLive = true;                          // next readings show the new mode at once
  live("/power", String("{\"awake\":") + tf(awake) + ",\"changedAt\":" + liveTs(T) + ",\"reason\":" + q(reason) + "}");

  const char *type = boot ? "BOOT" : !awake ? "SLEEP" : (s.reason == BY_WAKE || s.reason == BY_DOOR) ? "WAKE" : "MODE";
  String ev = !awake ? String("Went to sleep (") + reason + ")"
            : s.reason == BY_WAKE ? "Woke up" : s.reason == BY_DOOR ? "Woke up - door opened"
            : s.reason == BY_WATCHDOG ? "Master restarted by watchdog" : s.reason == BY_BOOT ? "Master started"
            : String("Mode changed to ") + modeName(s.mode) + " (" + reason + ")";
  Readings snap = last;
  snap.mode = s.mode;
  logRow(T, snap, ev, type, s.mode);

  if (!awake && (wasAwake || !sleepKey.length())) {        // just fell asleep
    if (sleepKey.length()) closeSleep(T, "unknown");      // stale row from before
    openSleep(T, s.reason == BY_BUTTON ? "button" : "dashboard");
    wakeRequested = false;
  } else if (awake && (!wasAwake || sleepKey.length())) {  // woke up (or master restarted)
    closeSleep(T, s.reason == BY_DOOR ? "door" : wakeRequested ? "dashboard" : boot ? "unknown" : "button");
    wakeRequested = false;
    tTime = 0;                               // E_TIME right after every wake
    sentConfig = "";                         // config re-sent on the next slow poll
    tSlow = 0;
    holdCards = true; cardsFreeAt = 0;       // cards only after the first readings + 500 ms
  }
}

void handleMaster() {
  if (inMaster) return;
  inMaster = true;
  while (master.poll()) {
    if (!framesIn) DBG("[ESP] master link OK: first frame 0x" + String(master.cmd(), HEX));
    framesIn++;
    lastFrameCmd = master.cmd();
    if (master.cmd() != E_MODE_STATE && !awake) {   // heard from it: it is awake
      awake = true;
      asleepKnown = false;
    }
    switch (master.cmd()) {
      case E_READINGS:   { Readings r; if (master.read(r)) onReadings(r); break; }
      case E_LOG:        { Readings r; if (master.read(r)) onLog(r); break; }
      case E_EVENT:      { EventMsg e; if (master.read(e)) onEvent(e); break; }
      case E_MODE_STATE: { ModeState s; if (master.read(s)) onModeState(s); break; }
      case E_CARD_INFO:  { if (master.read(mCards)) { haveCardInfo = true; checkCards(); } break; }
      case E_TIME_REQ:   sendTime(); break;
      case E_PING:       master.send(E_PONG); break;
      case E_ACK:
        if (master.length() >= 2) {
          ackCmd = master.payload()[0];
          ackResult = master.payload()[1];
          if (ackCmd == E_CARD_SYNC_END) cardSyncDone(ackResult);
          if (!ackResult) DBG(String("[ESP] master refused cmd 0x") + String(ackCmd, HEX));
        }
        break;
      default: break;
    }
  }
  inMaster = false;
}

// ================= website -> master =================
void pollMode() {
  String m = fb.get(DEV + "/mode");
  if (fb.lastCode() != 200) return;
  m.replace("\"", ""); m.trim();
  int want = modeFromName(m);
  if (want < 0) return;
  // first read after the ESP booted: the stored value is old, not a new request. Only a
  // CHANGE made on the website from now on is acted on (no wake pulse at boot).
  static bool firstRead = true;
  if (firstRead) {
    firstRead = false;
    lastWebMode = m;
    tModeSent = millis();
    DBG("[ESP] website mode at boot: " + m + " (not acted on)");
    return;
  }
  bool confirmed = (want == deviceMode) && (awake || want == MODE_SLEEP);
  static uint8_t retries = 0;
  if (m == lastWebMode) {
    // already asked; retry every 3 s until the master confirms (30 s after a failed wake),
    // at most 3 times: never keep overriding a mode chosen on the box (SW3)
    if (confirmed || millis() - tModeSent < 3000) return;
    if (tWakeFail && millis() - tWakeFail < 30000) return;
    if (retries >= 3) return;
    retries++;
    DBG("[ESP] master still " + String(modeName(deviceMode)) + ", retrying " + m + " (" + String(retries) + "/3)");
    if (retries == 3) DBG(F("[ESP] master never confirmed - giving up until the website mode changes"));
  } else {
    DBG("[ESP] website mode -> " + m);
    retries = 0;
  }
  lastWebMode = m;
  if (!confirmed) { tWakeFail = 0; sendSetMode(want); } else tModeSent = millis();
}

void pollCommands() {
  crumb("pollCommands");
  String raw = fb.get(DEV + "/commands");
  if (fb.lastCode() != 200 || !raw.length() || raw == "null") return;
  JsonDocument doc;
  if (deserializeJson(doc, raw)) return;
  for (JsonPair kv : doc.as<JsonObject>()) {
    String id = kv.key().c_str();
    String type = kv.value()["type"] | "", target = kv.value()["target"] | "";
    JsonVariant value = kv.value()["value"];
    DBG("[ESP] command " + type + " " + target);
    const char *err = nullptr;
    int r = 1;                                   // master answer (1 ok, 0 refused, -1 none)

    if (type == "sleep") {
      lastWebMode = "SLEEP"; fb.put(DEV + "/mode", "\"SLEEP\"");
      r = sendSetMode(MODE_SLEEP);
    } else if (type == "wake") {
      lastWebMode = "AUTO"; fb.put(DEV + "/mode", "\"AUTO\"");
      wakeRequested = true;
      r = sendSetMode(MODE_AUTO);                // wakes the master first if it is asleep
    } else if (type == "reconnect-wifi") {
      WiFi.reconnect();
    } else if (asleepKnown) {
      err = "asleep";                            // needs the master: answered, not dropped
    } else if (type == "enroll-card") {
      uint8_t s = 30;
      sendToMaster(E_ENROLL, &s, 1);
      r = waitAck(E_ENROLL);
      if (r == 1) live("/live/inputs/rfid", "{\"uid\":\"\",\"name\":\"Waiting for a card...\",\"ts\":" + liveTs(tsFrom(0)) + "}");
    } else if (type == "read-sensor") {
      uint8_t sid = target == "presence" ? SEN_PRESENCE : target == "weight" ? SEN_WEIGHT
                  : target == "door" ? SEN_DOOR : target == "battery" ? SEN_BATTERY
                  : target == "temperature" ? SEN_TEMP : SEN_ALL;
      forceLive = true;                          // upload the fresh reading even if unchanged
      sendToMaster(E_SENSOR_CHECK, &sid, 1);     // master answers with fresh E_READINGS
      r = waitAck(E_SENSOR_CHECK);
    } else if (type == "set-state") {
      bool on = value.is<bool>() ? value.as<bool>() : (value | 0) != 0;
      uint8_t dev = target == "lock" ? DEV_SOLENOID : target == "led" ? DEV_LED
                  : target == "fan" ? DEV_FAN : target == "lcd" ? DEV_LCD : 0;
      uint16_t v = (dev == DEV_SOLENOID) ? (on ? 3000 : 0) : on;
      if (!dev) err = "unknown_target";
      else { forceLive = true; uint8_t p[3] = {dev, (uint8_t)v, (uint8_t)(v >> 8)}; sendToMaster(E_ACTUATE, p, 3); r = waitAck(E_ACTUATE); }
    } else if (type == "play-sound" || type == "stop-sound" || type == "set-volume") {
      bool vol = type == "set-volume";
      int v = type == "stop-sound" ? 0 : (int)(value | 0);
      if (vol) v = v < 0 ? 0 : v > 30 ? 30 : v;
      else v = v < 0 ? 0 : v > 255 ? 255 : v;
      uint8_t p[3] = {(uint8_t)(vol ? DEV_VOLUME : DEV_SPEAKER), (uint8_t)v, 0};
      sendToMaster(E_ACTUATE, p, 3);
      r = waitAck(E_ACTUATE);
      if (r == 1 && !vol) speakerLive(v, "web", tsFrom(0));
      if (r == 1 && vol) live("/live/actuators/speaker", "{\"volume\":" + String(v) + "}");
    } else if (type == "message") {
      String text = value | "";
      text = text.substring(0, 32);                // 2 rows x 16 characters
      for (uint8_t row = 0; row < 2; row++) {
        String part = text.length() > row * 16 ? text.substring(row * 16, row * 16 + 16) : String("");
        uint8_t p[17];
        p[0] = row;
        memcpy(p + 1, part.c_str(), part.length());
        sendToMaster(E_LCD_MSG, p, part.length() + 1);
        r = waitAck(E_LCD_MSG);
        if (r != 1) break;
      }
      if (r == 1) live("/live/actuators/lcd", "{\"message\":" + q(text) + ",\"ts\":" + liveTs(tsFrom(0)) + "}");
    } else if (type == "test-input") {             // Maintenance: reader / keypad test
      if (deviceMode != MODE_MAINTENANCE) err = "wrong_mode";
      else {
        uint8_t t = target == "rfid" ? TEST_RFID : target == "keypad" ? TEST_KEYPAD : TEST_STOP;
        uint8_t secs = (value | 30);
        uint8_t p[2] = {t, secs ? secs : (uint8_t)30};
        sendToMaster(E_TEST, p, 2);
        r = waitAck(E_TEST);
      }
    } else {
      err = "unknown_command";
    }
    if (!err) err = r == 1 ? nullptr : r == 0 ? "refused" : r == -2 ? "no_wake" : "no_ack";
    lastCommand(id, type, !err, err);
    fb.del(DEV + "/commands/" + id);             // consumed
    pump();
  }
}

// Website edits config/wifi {ssid, password}. A non-empty password = "please switch".
void pollWifiConfig() {
  String raw = fb.get(DEV + "/config/wifi");
  if (fb.lastCode() != 200 || !raw.length() || raw == "null") return;
  JsonDocument d;
  if (deserializeJson(d, raw)) return;
  String ssid = d["ssid"] | "", pass = d["password"] | "";
  if (!ssid.length() || !pass.length()) return;
  fb.patch(DEV + "/config/wifi", "{\"status\":\"SWITCHING\"}");
  wifi.tryNew(ssid, pass);
}

void reportWifiResult() {
  if (!wifiResult) return;
  String st = wifiResult == 1 ? "CONNECTED" : "FAILED";
  if (fb.patch(DEV + "/config/wifi", "{\"password\":\"\",\"status\":" + q(st) + ",\"connectedSsid\":" + q(wifi.ssid()) +
               ",\"ip\":" + q(WiFi.localIP().toString()) + ",\"hostname\":" + q(wifi.hostname()) + "}"))
    wifiResult = 0;
}

void onOnline() {
  if (!fb.ready()) return;
  fb.patch(DEV + "/config/wifi", "{\"connectedSsid\":" + q(wifi.ssid()) + ",\"ip\":" + q(WiFi.localIP().toString()) +
           ",\"hostname\":" + q(wifi.hostname()) + "}");
  DBG("[ESP] online, offline rows waiting: " + String(queue.bytes()) + " bytes");
  announced = true;
  tSlow = 0;                                     // fetch config + cards right away
  tSeen = 0;
}

// ================= setup / loop =================
// Start-up checkpoints: each line is flushed before the step runs, so if the ESP ever
// restarts during start-up, the last line printed shows where.
void boot(const __FlashStringHelper *step) {
  Serial.print(F("[BOOT] "));
  Serial.println(step);
  Serial.flush();
}

void setup() {
  // The ESP's own firmware auto-connects to the last saved network at power-up, BEFORE this
  // sketch has done anything -> a big current burst during start-up. Stop that first; the
  // WifiManager starts Wi-Fi itself a moment later.
  WiFi.persistent(false);
  WiFi.setAutoConnect(false);
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  Serial.setRxBufferSize(1024);                          // BEFORE begin(): survives a slow HTTPS call
  Serial.begin(9600);                                    // master link (+ debug text)
  pinMode(PIN_WAKE, INPUT);
  delay(50);
  Serial.println();
  boot(F("Parcelbonia ESP-01S bridge, build esp01s-v21"));
  Serial.print(F("[BOOT] reset reason: "));
  Serial.println(ESP.getResetReason());
  {
    rst_info *ri = ESP.getResetInfoPtr();          // watchdog / crash: what was it doing?
    if (ri->reason == REASON_SOFT_WDT_RST || ri->reason == REASON_WDT_RST || ri->reason == REASON_EXCEPTION_RST) {
      Serial.print(F("[BOOT] !! last step before the reset: "));
      Serial.println(lastCrumb());
    }
  }
  crumb("boot");
  Serial.print(F("[BOOT] free heap: "));
  Serial.println(ESP.getFreeHeap());
  Serial.flush();
  bootId = ESP.random() & 0x7FFFFFFF;
  seq = ESP.random() % 1000;

  // flash check: the file system must lie inside the REAL chip, or writing it wipes the sketch
  uint32_t realSize = ESP.getFlashChipRealSize(), setSize = ESP.getFlashChipSize();
  Serial.printf("[BOOT] flash chip %u KB (real) / %u KB (Arduino setting), id %06X\r\n",
                (unsigned)(realSize / 1024), (unsigned)(setSize / 1024), (unsigned)ESP.getFlashChipId());
  Serial.flush();
  // is the program stored in flash readable and intact? (catches a bad chip / wrong flash mode)
  boot(F("checking program in flash (CRC)..."));
  boot(ESP.checkFlashCRC() ? F("flash CRC OK - program intact") : F("!! flash CRC FAILED - chip misreads"));
  boot(F("1/5 file system"));
  if (!USE_FS) {
    boot(F("file system skipped (USE_FS 0)"));
  } else if (realSize < setSize) {
    boot(F("!! flash chip smaller than the Flash Size setting - file system DISABLED"));
    boot(F("!! choose Tools > Flash Size to match the real size and re-upload"));
  } else {
    queue.begin();
  }
  cardList = loadFile("/cards.txt");                     // offline card database
  cardsTrusted = cardList.length() > 0;                  // came from Firebase on an earlier boot
  pendingEnroll = loadFile("/enroll.txt");
  String sl = loadFile("/sleep.txt");                    // sleep row still open from before a reset
  int t1 = sl.indexOf('\t'), t2 = sl.indexOf('\t', t1 + 1);
  if (t1 > 0 && t2 > t1) {
    sleepKey = sl.substring(0, t1); sleepStart = sl.substring(t1 + 1, t2); sleepSource = sl.substring(t2 + 1);
    asleepKnown = true;                                  // the master was asleep when the ESP reset
  }
  boot(F("2/5 wi-fi"));
  WiFi.forceSleepWake();
  delay(1);
  // Full transmit power (default 20.5 dBm): at 14 dBm the Wi-Fi joined but the HTTPS sign-in
  // to Google kept failing. If the ESP resets as the radio starts, fix the 3.3 V supply
  // (100-470 uF at the ESP-01S socket) instead of lowering this.
  WiFi.setOutputPower(20.5);
  // No modem sleep: the ESP stays awake anyway (only the Pro Minis sleep). Modem sleep during
  // TLS bursts is a known cause of Exception (2) crashes inside the Wi-Fi driver (lmac...),
  // and without it the website's mode / command requests are also answered faster.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  wifi.begin(HOSTNAME, AP_NAME, AP_PASS, WIFI_SSID, WIFI_PASS);
  boot(F("3/5 firebase"));
  fb.begin(DB_URL, API_KEY, FB_EMAIL, FB_PASS);
  boot(F("4/5 clock"));
  configTime(0, 0, "pool.ntp.org", "time.google.com");   // UTC
  boot(F("5/5 ready"));
  master.send(E_PING);
}

void loop() {
  crumb("loop: wifi");
  wifi.loop();
  crumb("loop: master");
  handleMaster();

  static unsigned long tPing = 0;
  // not heard from the master: ping every 2 s (serial data never wakes a sleeping master, so
  // this is safe; an awake master answers and a stale "asleep" from /sleep.txt is corrected)
  if (!awake && millis() - tPing > 2000) { tPing = millis(); master.send(E_PING); }

  static unsigned long tStatus = 0;              // diagnostics: what the ESP gets from the master
  if (millis() - tStatus > 5000) {
    tStatus = millis();
    DBG("[ESP] status: master frames " + String(framesIn) + " (last 0x" + String(lastFrameCmd, HEX) +
        ", " + (framesIn ? String((millis() - master.lastRxMs()) / 1000) + " s ago" : String("never")) +
        "), CRC errors " + String(master.crcErrors()) + ", master " + (awake ? "awake " : asleepKnown ? "asleep " : "not heard yet ") +
        modeName(deviceMode) + (haveReadings ? String(", door ") + (last.doorOpen ? "OPEN" : "closed") +
        ", IR " + String(last.irBlocked) : String("")) + ", wifi " + (wifi.online() ? "up " + String(WiFi.RSSI()) + " dBm" : "down") + ", firebase " +
        (fb.signedIn() ? "signed in" : "not signed in") + ", heap " + String(ESP.getFreeHeap()) +
        " (largest block " + String(ESP.getMaxFreeBlockSize()) + "), TLS handshakes " + String(fb.handshakes()));
  }

  int r = wifi.takeResult();
  if (r) wifiResult = r;
  if (wifi.justConnected()) announced = false;
  if (ntpOk() && awake && (tTime == 0 || millis() - tTime > TIME_MS)) sendTime();
  if (cardSyncOn && millis() - cardSyncAt > CARD_ACK_MS) cardSyncDone(false);   // no ACK: retry
  // (cards are compared whenever the master's E_CARD_INFO arrives, every 10 s)

  if (!wifi.online()) return;
  if (!announced) { onOnline(); return; }
  if (!fb.ready()) return;

  reportWifiResult();
  if (tSeen == 0 || millis() - tSeen > SEEN_MS) {          // "the box is online" (NTP time)
    tSeen = millis();
    fb.patch(DEV + "/live", "{\"espSeen\":" + espTs() + "}");
    pump();
  }
  if (millis() - tPoll > POLL_MS) {
    tPoll = millis();
    pollMode();
    pump();
    pollCommands();
    pump();
  }
  // the slow reads, ONE per pass (each still every SLOW_MS): never several HTTPS calls in a
  // row, so a website click waits at most one request before pollMode/pollCommands see it
  static uint8_t slowStep = 0;
  if (tSlow == 0 || millis() - tSlow > SLOW_MS / 4) {
    tSlow = millis();
    switch (slowStep++ & 3) {
      case 0: pollConfig(); break;
      case 1: if (pendingEnroll.length()) retryPendingEnroll(); pollCards(); break;
      case 2: pollWifiConfig(); break;
      case 3: if (pendingCollect) markCollected(tsFrom(0)); break;
    }
    pump();
  }
  if (millis() - tFlush > FLUSH_MS && queue.hasData()) { tFlush = millis(); queue.flush(fb, 2, prepareRow, pump); }
}
