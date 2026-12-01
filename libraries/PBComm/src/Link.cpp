#include "Link.h"

bool Link::send(uint8_t cmd, const void* payload, uint8_t len) {
  if (len > PB_MAX_PAYLOAD) return false;
  uint8_t frame[4 + PB_MAX_PAYLOAD];
  frame[0] = PB_FRAME_START;
  frame[1] = len + 1;
  frame[2] = cmd;
  if (len) memcpy(frame + 3, payload, len);
  frame[3 + len] = pbCrc8(frame + 1, len + 2);   // over LEN, CMD, payload
  _port.write(frame, len + 4);
  return true;
}

bool Link::poll() {
  while (_port.available()) {
    if (feed((uint8_t)_port.read())) return true;
  }
  return false;
}

bool Link::feed(uint8_t b) {
  uint32_t now = millis();
  if (_state != WAIT_START && now - _lastByteMs > 100) _state = WAIT_START;  // stale half-frame
  _lastByteMs = now;

  switch (_state) {
    case WAIT_START:
      if (b == PB_FRAME_START) _state = WAIT_LEN;
      return false;

    case WAIT_LEN:
      if (b == 0 || b > PB_MAX_PAYLOAD + 1) {          // impossible length
        _state = (b == PB_FRAME_START) ? WAIT_LEN : WAIT_START;
        return false;
      }
      _buf[0] = b;
      _pos = 1;
      _state = IN_BODY;
      return false;

    case IN_BODY:
      _buf[_pos++] = b;
      if (_pos == _buf[0] + 1) _state = WAIT_CRC;      // CMD + payload complete
      return false;

    case WAIT_CRC:
      _state = WAIT_START;
      if (pbCrc8(_buf, _buf[0] + 1) == b) {
        _lastFrameMs = now;
        return true;
      }
      _crcErrors++;
      return false;
  }
  return false;
}
