// DfPlayer.h - DFPlayer Mini, TX-only (its TX and BUSY pins are not wired).
// Sends the raw 10-byte serial commands at 9600 baud by bit-banging one pin, so it does not
// need a second SoftwareSerial (which would steal the slave link's receive interrupt).
// Interrupts are paused for ~1 ms per byte only.
// Powered from the switched Q1 rail; it needs ~1.5 s after power-up before it accepts
// commands, so play() requests made earlier are held and sent when it is ready.
//
// SD card: folder /mp3 with 0001.mp3, 0002.mp3 ... (see Track in master Config.h)
#pragma once
#include <Arduino.h>

class DfPlayer {
 public:
  explicit DfPlayer(uint8_t txPin, uint16_t bootMs = 1500) : _pin(txPin), _boot(bootMs) {}

  void begin();                  // starts unpowered (pin LOW, no back-powering)
  void powered(bool on);
  // Sends a held command once the module has booted AND quiet is true. Each command turns
  // interrupts off for ~10 ms, which corrupts SoftwareSerial bytes arriving at that moment,
  // so the caller passes quiet = "no slave frame can be arriving now".
  void update(bool quiet = true);

  void play(uint16_t track);     // /mp3/000N.mp3 (queued, sent by update())
  void stop();                   // queued
  void stopNow();                // immediate (before sleep / power-off)
  void volume(uint8_t v);        // 0..30 (queued)
  uint8_t getVolume() const { return _volume; }

 private:
  void command(uint8_t cmd, uint16_t param);
  void writeByte(uint8_t b);
  uint8_t _pin;
  uint16_t _boot;
  bool _powered = false, _volSent = false;
  uint32_t _onAt = 0;
  uint8_t _volume = 22;
  uint16_t _pending = 0;         // track waiting to be sent (0 = none)
  bool _stopPending = false;
};
