// ParcelCloud.h — ESP-01S (ESP8266) network side. Same API as the ESP32 version. of the communication library
//   WifiManager    : Wi-Fi credentials + hostname in EEPROM, STA mode, setup hotspot after
//                    10 s without a connection, change-from-website
//   FirebaseClient : Firebase Auth (email/password) + RTDB REST
//   OfflineQueue   : LittleFS log buffer while offline, flushed to Firebase when back online
#ifndef PARCEL_CLOUD_H
#define PARCEL_CLOUD_H

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>

// Debug output shares the UART with the master: printable ASCII only (a 0xA5 byte would look
// like a frame start; the master's Link would resync, but there is no reason to risk it).
void pbLog(const String &s);

// Breadcrumb in RTC memory (survives a watchdog reset): the step the ESP is about to run.
// Printed at the next boot if the ESP was reset by a watchdog or a crash.
void crumb(const String &step);
String lastCrumb();
#include <EEPROM.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

// ======================= Wi-Fi =======================
class WifiManager {
public:
  enum State { CONNECTING, ONLINE, TRYING_NEW, PORTAL };

  void begin(const char *hostname, const char *apName, const char *apPass,
             const char *defSsid = "", const char *defPass = "");   // default used if EEPROM empty
  void loop();                                   // call every loop (non-blocking)
  bool online() const { return _state == ONLINE && WiFi.status() == WL_CONNECTED; }
  State state() const { return _state; }
  String ssid() const { return String(_cred.ssid); }
  String hostname() const { return String(_cred.host); }
  bool portalOn() const { return _portalOn; }

  void tryNew(const String &ssid, const String &pass);   // switch network, falls back if it fails
  int  takeResult() { int r = _result; _result = 0; return r; }   // 1 ok, -1 failed, 0 none
  bool justConnected() { bool j = _justUp; _justUp = false; return j; }

private:
  struct Cred { uint32_t magic; char ssid[33]; char pass[65]; char host[33]; };
  static const uint32_t MAGIC = 0x50424E32;      // "PBN2" (PBN1 had no hostname: re-initialised)
  static const unsigned long CONNECT_TIMEOUT = 10000, NEW_TIMEOUT = 20000;

  Cred _cred{}, _pending{};
  State _state = CONNECTING;
  unsigned long _t0 = 0;
  int _result = 0;
  bool _justUp = false, _portalOn = false;
  String _apName, _apPass, _defSsid, _defPass, _defHost;
  ESP8266WebServer _server{80};

  void load();
  void save(const Cred &c);
  void connect(const Cred &c);
  void startPortal();
  void stopPortal();
  void handleRoot();
  void handleSave();
  void handleReset();
  void useDefaults();
};

// ===================== Firebase ======================
class FirebaseClient {
public:
  void begin(const String &dbUrl, const String &apiKey, const String &email, const String &pass);
  bool ready();                                  // signs in / refreshes token when needed
  String get(const String &path, const String &query = "");   // query e.g. orderBy="$key"&limitToLast=5
  bool put(const String &path, const String &json)   { req("PUT", path, json);   return _code == 200; }
  bool patch(const String &path, const String &json) { req("PATCH", path, json); return _code == 200; }
  bool del(const String &path)                       { req("DELETE", path, "");  return _code == 200; }
  bool push(const String &path, const String &json)  { req("POST", path, json);  return _code == 200; }
  int  lastCode() const { return _code; }
  bool signedIn() const { return _idToken.length() > 0; }
  const String &token() const { return _idToken; }
  const String &dbUrl() const { return _db; }
  uint32_t handshakes() const { return _handshakes; }   // new TLS connections since boot
  void invalidateToken() { _idToken = ""; }

private:
  String _db, _key, _email, _pass, _idToken, _refresh;
  unsigned long _expiresAt = 0, _nextAuthTry = 0;
  int _code = 0;
  // ONE HTTPClient for the whole life of the connection. A new HTTPClient per request starts
  // with _canReuse = false, so it re-connected - a full TLS handshake - on EVERY request
  // (1-3 s each, ~10 KB contiguous heap): the cause of the watchdog resets and the slowness.
  HTTPClient _http;
  uint32_t _handshakes = 0;
  std::unique_ptr<BearSSL::WiFiClientSecure> _tls;   // the ONE TLS connection (RAM: ~20 KB).
                                                     // Kept open to the database between polls;
                                                     // closed before every sign-in (other server).

  String req(const char *method, const String &path, const String &body, const String &query = "");
  bool signIn();
  bool refreshToken();
  int  post(const String &url, const String &body, const char *contentType, String &out);
  // TLS receive buffer: 8 KB leaves ~8 KB more heap than 16 KB. Firebase replies are small;
  // if connections keep failing (a record bigger than 8 KB), it switches back to 16 KB.
  uint16_t _rxBuf = 8192;
  uint8_t  _connFails = 0;
  void newTls();
  void noteResult(int code);
  bool roomForHandshake();      // false = not enough contiguous heap for a new TLS connection
};

// =================== Offline queue ===================
class OfflineQueue {
public:
  bool begin();                                  // mounts LittleFS (formats on first use)
  bool add(const String &path, const String &json);
  bool hasData();
  // Uploads up to maxItems with PUT (each queued path already ends in its own key, so a retry
  // after a lost reply overwrites instead of duplicating). prepare(path, json) may fill in a
  // missing timestamp and returns false to keep a line for later; idle() runs between
  // requests so master frames are read while the ESP waits on HTTPS.
  typedef bool (*PrepareFn)(String &path, String &json);
  typedef void (*IdleFn)();
  int  flush(FirebaseClient &fb, int maxItems, PrepareFn prepare = nullptr, IdleFn idle = nullptr);
  size_t bytes();
private:
  static constexpr const char *FILE_Q   = "/queue.log";
  static constexpr const char *FILE_TMP = "/queue.tmp";
  static constexpr const char *FILE_NEW = "/queue.new";   // rows added DURING a flush
  bool _flushing = false;
  size_t fileSize(const char *path);
  static const size_t MAX_BYTES = 150000;        // ~150 KB of the 256 KB FS
};

#endif
