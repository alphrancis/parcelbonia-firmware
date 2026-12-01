// Link.h - framed, CRC-checked messages over any Arduino Stream
// (HardwareSerial, SoftwareSerial, ESP32 Serial2 ...). Non-blocking.
//
//   Link esp(Serial);
//   esp.send(E_READINGS, &r, sizeof r);
//   while (esp.poll()) { switch (esp.cmd()) { ... esp.payload() / esp.length() ... } }
//
// Bytes that are not part of a frame (boot text, debug prints) are skipped: a frame only
// starts at 0xA5, which never appears in ASCII text. A half-received frame is dropped if
// the next byte does not arrive within 100 ms, so a glitch can never wedge the receiver.
#pragma once
#include <Arduino.h>
#include "Protocol.h"

class Link {
 public:
  explicit Link(Stream& port) : _port(port) {}

  // Send one frame. Returns false if the payload is too long.
  bool send(uint8_t cmd, const void* payload = nullptr, uint8_t len = 0);
  bool send1(uint8_t cmd, uint8_t b) { return send(cmd, &b, 1); }

  // Read available bytes. Returns true when a complete, valid frame is ready
  // (call again in a loop until it returns false to drain the buffer).
  bool poll();

  uint8_t cmd() const { return _buf[1]; }
  const uint8_t* payload() const { return _buf + 2; }
  uint8_t length() const { return _buf[0] - 1; }      // payload length

  // Copy the payload into a struct; false if the frame is shorter than the struct.
  template <class T>
  bool read(T& out) const {
    if (length() < sizeof(T)) return false;
    memcpy(&out, payload(), sizeof(T));
    return true;
  }

  uint32_t lastRxMs() const { return _lastFrameMs; }   // millis() of last good frame
  uint16_t crcErrors() const { return _crcErrors; }
  uint32_t lastByteMs() const { return _lastByteMs; }   // millis() of the last byte read

  // Feed one byte (used by poll(); public so it can be unit-tested without a Stream).
  bool feed(uint8_t b);

 private:
  enum State : uint8_t { WAIT_START, WAIT_LEN, IN_BODY, WAIT_CRC };
  Stream& _port;
  State _state = WAIT_START;
  uint8_t _buf[2 + PB_MAX_PAYLOAD];   // LEN, CMD, payload
  uint8_t _pos = 0;
  uint32_t _lastByteMs = 0, _lastFrameMs = 0;
  uint16_t _crcErrors = 0;
};
