// Interval.h - non-blocking timing helpers (no delay() anywhere in Parcelbonia).
#pragma once
#include <Arduino.h>

// Fires every `period` ms:   if (blink.ready()) { ... }
class Interval {
 public:
  explicit Interval(uint32_t periodMs) : _period(periodMs), _last(millis()) {}
  bool ready() {
    uint32_t now = millis();
    if (now - _last >= _period) {  // unsigned math: safe across millis() rollover
      _last = now;
      return true;
    }
    return false;
  }
  void reset() { _last = millis(); }
  void setPeriod(uint32_t periodMs) { _period = periodMs; }

 private:
  uint32_t _period;
  uint32_t _last;
};

// One-shot timeout:   t.start(5000); ... if (t.expired()) { ... }
class Timeout {
 public:
  void start(uint32_t durationMs) {
    _start = millis();
    _duration = durationMs;
    _running = true;
  }
  void stop() { _running = false; }
  bool running() const { return _running; }
  // true once, at the moment the timeout passes
  bool expired() {
    if (_running && millis() - _start >= _duration) {
      _running = false;
      return true;
    }
    return false;
  }
  uint32_t elapsed() const { return millis() - _start; }

 private:
  uint32_t _start = 0;
  uint32_t _duration = 0;
  bool _running = false;
};
