#include "ParcelCloud.h"

void pbLog(const String &s) {
  String o;
  o.reserve(s.length());
  for (char ch : s) if ((uint8_t)ch >= 0x20 && (uint8_t)ch < 0x7F) o += ch;
  Serial.println(o);       // the real print (must NOT call pbLog - that recursed forever)
}

static const uint32_t CRUMB_MAGIC = 0x50424352;   // "PBCR"
void crumb(const String &step) {
  uint32_t buf[10] = {CRUMB_MAGIC};               // magic + 36 characters
  char *t = (char *)(buf + 1);
  strncpy(t, step.c_str(), 35);
  ESP.rtcUserMemoryWrite(0, buf, sizeof buf);
}
String lastCrumb() {
  uint32_t buf[10];
  if (!ESP.rtcUserMemoryRead(0, buf, sizeof buf) || buf[0] != CRUMB_MAGIC) return "";
  char *t = (char *)(buf + 1);
  t[35] = 0;
  return String(t);
}

// ============================================================
//                         WifiManager
// ============================================================
void WifiManager::begin(const char *hostname, const char *apName, const char *apPass,
                        const char *defSsid, const char *defPass) {
  _apName = apName; _apPass = apPass;
  _defSsid = defSsid ? defSsid : ""; _defPass = defPass ? defPass : ""; _defHost = hostname;
  EEPROM.begin(sizeof(Cred));
  load();
  if (_cred.magic != MAGIC) useDefaults();                  // nothing saved yet (or old PBN1)
  if (!_cred.host[0]) strncpy(_cred.host, hostname, sizeof(_cred.host) - 1);
  WiFi.persistent(false);                 // we manage credentials ourselves
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);              // no modem sleep (Wi-Fi driver crashes)
  WiFi.setAutoReconnect(true);

  _server.on("/", HTTP_GET,  [this]() { handleRoot(); });
  _server.on("/save", HTTP_POST, [this]() { handleSave(); });
  _server.on("/reset", HTTP_POST, [this]() { handleReset(); });

  if (_cred.magic == MAGIC && strlen(_cred.ssid)) {
    pbLog(String("[WIFI] Saved network: ") + _cred.ssid);
    connect(_cred);
  } else {
    pbLog(F("[WIFI] No saved network -- starting setup hotspot"));
    startPortal();
  }
}

void WifiManager::load() {
  EEPROM.get(0, _cred);
  if (_cred.magic != MAGIC) memset(&_cred, 0, sizeof(_cred));
  _cred.ssid[32] = 0; _cred.pass[64] = 0; _cred.host[32] = 0;
}

void WifiManager::useDefaults() {
  memset(&_cred, 0, sizeof(_cred));
  strncpy(_cred.ssid, _defSsid.c_str(), sizeof(_cred.ssid) - 1);
  strncpy(_cred.pass, _defPass.c_str(), sizeof(_cred.pass) - 1);
  strncpy(_cred.host, _defHost.c_str(), sizeof(_cred.host) - 1);
  if (_cred.ssid[0]) _cred.magic = MAGIC;
}

void WifiManager::save(const Cred &c) {
  Cred w = c; w.magic = MAGIC;
  EEPROM.put(0, w);
  EEPROM.commit();
  pbLog(String("[WIFI] Saved to EEPROM: ") + w.ssid);
}

void WifiManager::connect(const Cred &c) {
  WiFi.disconnect();
  WiFi.hostname(c.host[0] ? c.host : _defHost.c_str());   // must come BEFORE WiFi.begin()
  WiFi.begin(c.ssid, c.pass);
  _t0 = millis();
  if (_state != PORTAL) _state = CONNECTING;
}

void WifiManager::tryNew(const String &ssid, const String &pass) {
  memset(&_pending, 0, sizeof(_pending));
  ssid.toCharArray(_pending.ssid, sizeof(_pending.ssid));
  pass.toCharArray(_pending.pass, sizeof(_pending.pass));
  memcpy(_pending.host, _cred.host, sizeof(_pending.host));   // website changes SSID only
  pbLog("[WIFI] Trying new network from website: " + ssid);
  WiFi.disconnect();
  WiFi.begin(_pending.ssid, _pending.pass);
  _t0 = millis();
  _state = TRYING_NEW;
}

void WifiManager::loop() {
  bool up = WiFi.status() == WL_CONNECTED;
  switch (_state) {
    case CONNECTING:
      if (up) {
        _state = ONLINE; _justUp = true;
        pbLog("[WIFI] Connected, IP " + WiFi.localIP().toString());
      } else if (millis() - _t0 > CONNECT_TIMEOUT) {
        pbLog(F("[WIFI] Can't connect -- starting setup hotspot (still retrying)"));
        startPortal();
      }
      break;

    case ONLINE:
      if (!up) { pbLog(F("[WIFI] Lost connection")); _state = CONNECTING; _t0 = millis(); }
      break;

    case TRYING_NEW:
      if (up) {                                     // new network works -> keep it
        save(_pending); _cred = _pending; _cred.magic = MAGIC;
        _result = 1; _state = ONLINE; _justUp = true;
        pbLog(F("[WIFI] New network OK"));
      } else if (millis() - _t0 > NEW_TIMEOUT) {    // failed -> back to the old one
        pbLog(F("[WIFI] New network failed -- reverting to saved one"));
        _result = -1;
        connect(_cred);
      }
      break;

    case PORTAL:
      _server.handleClient();
      if (up) {
        stopPortal();
        _state = ONLINE; _justUp = true;
        pbLog("[WIFI] Connected, IP " + WiFi.localIP().toString());
      }
      break;
  }
}

void WifiManager::startPortal() {
  if (_portalOn) { _state = PORTAL; return; }
  WiFi.mode(WIFI_AP_STA);                           // keep trying STA while hotspot is up
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.softAP(_apName.c_str(), _apPass.c_str());
  _server.begin();
  _portalOn = true;
  _state = PORTAL;
  pbLog("[WIFI] Hotspot '" + _apName + "' up -- open http://192.168.4.1");
}

void WifiManager::stopPortal() {
  if (!_portalOn) return;
  _server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);              // no modem sleep (Wi-Fi driver crashes)
  _portalOn = false;
  pbLog(F("[WIFI] Hotspot off"));
}

void WifiManager::handleRoot() {
  String opts;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) WiFi.scanNetworks(true);   // async scan, list shows on refresh
  for (int i = 0; i < n; i++) opts += "<option value='" + WiFi.SSID(i) + "'>";
  if (n >= 0) { WiFi.scanDelete(); WiFi.scanNetworks(true); }

  _server.send(200, "text/html",
    "<!doctype html><meta name=viewport content='width=device-width'>"
    "<style>body{font-family:sans-serif;max-width:340px;margin:30px auto;padding:0 16px}"
    "input,button{width:100%;padding:10px;margin:6px 0;box-sizing:border-box}</style>"
    "<h2>Parcelbonia Wi-Fi</h2><p>Saved: <b>" + String(_cred.ssid) + "</b><br>Hostname: <b>" +
    String(_cred.host) + "</b></p>"
    "<form method=post action=/save>"
    "<input name=s list=n placeholder='Wi-Fi name (2.4 GHz)' required><datalist id=n>" + opts + "</datalist>"
    "<input name=p type=password placeholder=Password>"
    "<input name=h maxlength=32 pattern='[A-Za-z0-9-]+' value='" + String(_cred.host) + "' placeholder=Hostname>"
    "<button>Save &amp; connect</button></form>"
    "<form method=post action=/reset onsubmit=\"return confirm('Erase saved Wi-Fi settings?')\">"
    "<button>Reset to default</button></form><p><small>Refresh to rescan networks.</small></p>");
}

void WifiManager::handleSave() {
  Cred c{};
  _server.arg("s").toCharArray(c.ssid, sizeof(c.ssid));
  _server.arg("p").toCharArray(c.pass, sizeof(c.pass));
  String in = _server.arg("h"), h;
  for (char ch : in) if (isalnum((unsigned char)ch) || ch == '-') h += ch;   // valid hostname chars only
  if (!h.length()) h = _defHost;
  h.toCharArray(c.host, sizeof(c.host));
  save(c); _cred = c; _cred.magic = MAGIC;
  _server.send(200, "text/html", "<h3>Saved. Connecting to " + String(c.ssid) +
               "...</h3><p>The hotspot turns off once it connects.</p>");
  connect(_cred);                                   // stays in PORTAL until connected
}

void WifiManager::handleReset() {
  Cred blank{};                                     // magic 0 = nothing saved
  EEPROM.put(0, blank);
  EEPROM.commit();
  useDefaults();
  pbLog(F("[WIFI] Saved settings erased - using the defaults"));
  _server.send(200, "text/html", "<h3>Settings erased.</h3><p>Connecting to the default network " +
               String(_cred.ssid) + "...</p>");
  if (_cred.ssid[0]) connect(_cred);
}

// ============================================================
//                        FirebaseClient
// ============================================================
void FirebaseClient::begin(const String &db, const String &key, const String &email, const String &pass) {
  _db = db; _key = key; _email = email; _pass = pass;
  newTls();
}

void FirebaseClient::newTls() {
  if (_tls) { _http.end(); _tls->stop(); }          // the HTTPClient must not keep the old one
  _tls.reset(new BearSSL::WiFiClientSecure);
  _tls->setInsecure();                               // no cert pinning (school project)
  _tls->setBufferSizes(_rxBuf, 512);                 // Google does not do MFLN: no 512 B buffers
}

// A new TLS connection allocates its buffers (~rx + 512 B + handshake state) in ONE piece each.
// With a fragmented heap that allocation fails and BearSSL crashes in the handshake
// (Exception in sendpld_buf). So: no new connection without a big enough free block; the
// request fails with -98 instead (rows go to the offline queue and are retried later).
bool FirebaseClient::roomForHandshake() {
  if (_tls->connected()) return true;              // reused connection: no new buffers
  uint32_t block = ESP.getMaxFreeBlockSize(), need = (uint32_t)_rxBuf + 3072;
  if (block >= need) return true;
  pbLog("[TLS] largest free block " + String(block) + " B < " + String(need) + " B - request postponed");
  return false;
}

// connection-level failures (negative codes) twice in a row with the 8 KB buffer: go to 16 KB
void FirebaseClient::noteResult(int code) {
  if (code > 0) { _connFails = 0; return; }
  if (code == -98) return;                         // postponed for memory, not a TLS failure
  if (++_connFails >= 2 && _rxBuf < 16384) {
    _rxBuf = 16384;
    _connFails = 0;
    pbLog(F("[TLS] connections failing with an 8 KB buffer - switching to 16 KB"));
    newTls();
  }
}

int FirebaseClient::post(const String &url, const String &body, const char *ct, String &out) {
  HTTPClient http;
  _tls->stop();                                      // leave the database server first
  http.setReuse(false);                              // one-off request, close afterwards
  http.useHTTP10(true);                              // no chunked reply: getString() got it cut off
  if (!roomForHandshake()) return -98;               // (sign-in always opens a new connection)
  if (!http.begin(*_tls, url)) return -99;
  http.addHeader("Content-Type", ct);
  http.setTimeout(2500);                            // < 3.2 s soft watchdog: see req()
  int code = http.POST(body);
  out = code > 0 ? http.getString() : http.errorToString(code);
  http.end();
  _tls->stop();
  noteResult(code);
  return code;
}

bool FirebaseClient::signIn() {
  crumb("sign-in");
  pbLog("[AUTH] Signing in (heap " + String(ESP.getFreeHeap()) + ")...");
  String out;
  String body = "{\"email\":\"" + _email + "\",\"password\":\"" + _pass + "\",\"returnSecureToken\":true}";
  int code = post("https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=" + _key,
                  body, "application/json", out);
  if (code != 200) {
    pbLog("[AUTH] Sign-in failed, code " + String(code) + " " + out.substring(0, 200));
    return false;
  }
  JsonDocument filter; filter["idToken"] = true; filter["refreshToken"] = true; filter["expiresIn"] = true;
  JsonDocument d;
  DeserializationError e = deserializeJson(d, out, DeserializationOption::Filter(filter));
  _idToken = d["idToken"] | "";
  _refresh = d["refreshToken"] | "";
  long exp = String(d["expiresIn"] | "3600").toInt();
  _expiresAt = millis() + (unsigned long)(exp - 300) * 1000UL;   // renew 5 min early
  if (!_idToken.length()) {                          // HTTP 200 but no token in the reply
    pbLog("[AUTH] Sign-in reply unreadable (" + String(e.c_str()) + ", " + String(out.length()) +
          " bytes, heap " + String(ESP.getFreeHeap()) + ")");
    return false;
  }
  pbLog(F("[AUTH] Signed in"));
  return true;
}

bool FirebaseClient::refreshToken() {
  String out;
  int code = post("https://securetoken.googleapis.com/v1/token?key=" + _key,
                  "grant_type=refresh_token&refresh_token=" + _refresh,
                  "application/x-www-form-urlencoded", out);
  if (code != 200) { pbLog("[AUTH] Refresh failed, code " + String(code)); return false; }
  JsonDocument filter; filter["id_token"] = true; filter["refresh_token"] = true; filter["expires_in"] = true;
  JsonDocument d; deserializeJson(d, out, DeserializationOption::Filter(filter));
  _idToken = d["id_token"] | "";
  _refresh = d["refresh_token"] | _refresh.c_str();
  long exp = String(d["expires_in"] | "3600").toInt();
  _expiresAt = millis() + (unsigned long)(exp - 300) * 1000UL;
  pbLog(F("[AUTH] Token refreshed"));
  return _idToken.length() > 0;
}

bool FirebaseClient::ready() {
  bool expired = (long)(millis() - _expiresAt) >= 0;
  if (_idToken.length() && !expired) return true;
  if ((long)(millis() - _nextAuthTry) < 0) return false;          // back-off after a failure
  _tls->stop();                                      // never sign in over the database connection
  bool ok = (_refresh.length() && refreshToken()) || signIn();
  if (!ok) { _idToken = ""; _nextAuthTry = millis() + 10000; pbLog(F("[AUTH] will retry in 10 s")); }
  return ok;
}

String FirebaseClient::get(const String &path, const String &query) { return req("GET", path, "", query); }

String FirebaseClient::req(const char *m, const String &path, const String &body, const String &query) {
  crumb(String(m) + " " + path.substring(path.length() > 28 ? path.length() - 28 : 0));
  _code = 0;
  if (!ready()) { _code = -401; return ""; }
  if (!roomForHandshake()) { _code = -98; return ""; }
  String out;
  String url = _db + path + ".json?auth=" + _idToken;
  if (query.length()) url += "&" + query;
  if (!_tls->connected()) _handshakes++;             // this request opens a new TLS connection
  // same HTTPClient + same host: begin() keeps the open connection, connect() reuses it
  if (!_http.begin(*_tls, url)) { _code = -99; return out; }
  _http.setReuse(true);
  // A TCP write waits for the ACK WITHOUT yielding, up to this timeout (core 3.1.2). The
  // soft watchdog fires after 3.2 s, so 5 s crashed the ESP on a slow Wi-Fi link.
  _http.setTimeout(2500);
  _code = _http.sendRequest(m, body);
  noteResult(_code);
  out = _code > 0 ? _http.getString() : "";
  if (_code != 200) {
    pbLog(String("[FB] ") + m + " " + path + " -- code " + _code + " " +
          (_code < 0 ? _http.errorToString(_code) : out.substring(0, 120)));
    if (_code == 401) _idToken = "";                  // force re-auth next time
    out = "";
    _http.end();
    if (_code < 0) _tls->stop();                      // broken connection: fresh one next time
    return out;
  }
  _http.end();                                        // keeps the connection open (keep-alive)
  return out;
}

// ============================================================
//                        OfflineQueue
// ============================================================
bool OfflineQueue::begin() {
  pbLog(F("[FS] mounting LittleFS")); Serial.flush();
  if (!LittleFS.begin()) {
    pbLog(F("[FS] Formatting LittleFS (first use, ~10 s)")); Serial.flush();
    LittleFS.format();
    pbLog(F("[FS] format done")); Serial.flush();
    if (!LittleFS.begin()) { pbLog(F("[FS] LittleFS failed")); return false; }
  }
  FSInfo info;
  LittleFS.info(info);
  pbLog("[FS] LittleFS " + String((unsigned long)info.usedBytes) + "/" +
                 String((unsigned long)info.totalBytes) +
                 " bytes, queued " + String(bytes()) + " bytes");
  return true;
}

size_t OfflineQueue::fileSize(const char *path) {
  if (!LittleFS.exists(path)) return 0;
  File f = LittleFS.open(path, "r"); size_t s = f.size(); f.close(); return s;
}

size_t OfflineQueue::bytes() { return fileSize(FILE_Q) + fileSize(FILE_NEW); }

bool OfflineQueue::hasData() { return bytes() > 0; }

bool OfflineQueue::add(const String &path, const String &json) {
  if (bytes() > MAX_BYTES) { pbLog(F("[FS] Queue full, log dropped")); return false; }
  // while flush() rewrites the queue file, new rows go to a side file (merged afterwards)
  File f = LittleFS.open(_flushing ? FILE_NEW : FILE_Q, "a");
  if (!f) return false;
  f.print(path); f.print('\t'); f.println(json);      // one record per line: path<TAB>json
  f.close();
  pbLog("[FS] Saved offline: " + path);
  return true;
}

int OfflineQueue::flush(FirebaseClient &fb, int maxItems, PrepareFn prepare, IdleFn idle) {
  crumb("queue flush");
  File in = LittleFS.open(FILE_Q, "r");
  if (!in) return 0;
  File rest = LittleFS.open(FILE_TMP, "w");
  _flushing = true;
  int sent = 0; bool failed = false;

  while (in.available()) {
    String line = in.readStringUntil('\n'); line.trim();
    if (!line.length()) continue;
    int tab = line.indexOf('\t');
    if (!failed && sent < maxItems && tab > 0) {
      String path = line.substring(0, tab), json = line.substring(tab + 1);
      if (!prepare || prepare(path, json)) {
        bool ok = fb.put(path, json);
        if (idle) idle();
        if (ok) { sent++; continue; }
        failed = true;                                 // keep this and everything after
      }
    }
    rest.println(line);
  }
  in.close();
  size_t left = rest.size();
  rest.close();

  LittleFS.remove(FILE_Q);                           // sent records are deleted
  if (left) LittleFS.rename(FILE_TMP, FILE_Q); else LittleFS.remove(FILE_TMP);
  _flushing = false;
  if (LittleFS.exists(FILE_NEW)) {                   // rows recorded while flushing
    File add = LittleFS.open(FILE_NEW, "r"), q = LittleFS.open(FILE_Q, "a");
    while (add.available()) { String l = add.readStringUntil('\n'); l.trim(); if (l.length()) q.println(l); }
    add.close(); q.close();
    LittleFS.remove(FILE_NEW);
  }
  if (sent) pbLog("[FS] Uploaded " + String(sent) + " offline logs, " + String(left) + " bytes left");
  return sent;
}

