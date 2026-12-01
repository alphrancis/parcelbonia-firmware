# Parcelbonia Firmware

Firmware for the three boards, updated to `PARCELBONIA_SOFTWARE.md` (§12 steps 1–3).
The starting point was `Downloads/parcelbonia_piece4/parcelbonia`.

| Folder | Board | Arduino settings |
|---|---|---|
| `master/` | 3.3 V Pro Mini | "Arduino Pro or Pro Mini", ATmega328P (3.3V, 8 MHz) |
| `slave/` | 5 V Pro Mini | "Arduino Pro or Pro Mini", ATmega328P (5V, 16 MHz) |
| `esp01/parcelbonia_esp01s/` | ESP-01S | "Generic ESP8266 Module", Flash Size **1MB (FS:256KB OTA:~374KB)** |
| `libraries/PBComm`, `libraries/PBSensors` | shared | the protocol and sensor libraries, **changed** (see below) |

## Before you upload

1. **Copy `libraries/PBComm` and `libraries/PBSensors` over the ones in
   `Documents/Arduino/libraries/`.** The Arduino IDE builds against those. The old copies
   don't have the new protocol (ModeState `changed`, `E_CARD_INFO`, staged card sync,
   `DEV_VOLUME`), and master, slave and ESP must all run the same protocol.
2. Flash **all three boards**. A new master with an old ESP (or the reverse) won't work.
3. `esp01/parcelbonia_esp01s/Secrets.h` was copied as is. It's git-ignored (see `.gitignore`).
4. Fit a CR2032 in the DS3231 (§4.1).

Command-line build (the same thing the IDE does):
```
arduino-cli compile -b arduino:avr:pro:cpu=8MHzatmega328  --libraries libraries master
arduino-cli compile -b arduino:avr:pro:cpu=16MHzatmega328 --libraries libraries slave
arduino-cli compile -b esp8266:esp8266:generic:eesz=1M256  --libraries libraries esp01/parcelbonia_esp01s
```
Last build: master 30168 / 30720 B flash (**98 %, only ~550 B left**), 888 B RAM free. Slave 31 %.

## What changed (by spec section)

**Protocol (PBComm):** `ModeState.changed`, reasons `BY_DOOR` / `BY_WATCHDOG`, `DEV_VOLUME = 6`,
`E_CARD_INFO` (count + CRC + link CRC-error counters), `E_CARD_SYNC` carries count + CRC,
`EV_SLAVE_FAIL`, `E_ACK` from the ESP for `E_LOG`, and `pbCardCrc()`: an order-independent list
CRC (sum of the CRC-8 of each card).

**Master**
- §6.3.4: data log aligned to the RTC (`nowUnix() % interval`). It uses `millis()` only while the clock is unset.
- §6.3.3: `E_LOG` is re-sent up to 3× at 1 s until the ESP ACKs it.
- §7.1: before sleeping, it waits until D2 has been HIGH for 200 ms.
- §7.2: after a wake, the button is ignored until D2 is released, plus 300 ms.
- §7.3: slave wake handshake (pulse 20/50/100 ms + `S_PING`, ≤ 500 ms per try). Only frames
  received since the wake count as "slave alive". LCD rows are sent ≥ 10 ms apart. Both rows are
  redrawn every 5 s. A failed handshake logs "Slave did not wake".
- §7.4: "Sleeping..." is shown first, then `S_SET_MODE(SLEEP)` is sent and the slave's ACK
  awaited (≤ 300 ms).
- §7.5: a same-mode request sends `changed = 0`.
- Battery sensing (BAT_SENSE, `Battery` class): **unchanged from the original** on request.
  The §7.6 changes (skip readings during a solenoid pulse, EMA smoothing, a measured vref)
  are not applied.
- §7.7: **no watchdog.** The stock Pro Mini bootloader (ATmegaBOOT, built without WATCHDOG_MODS)
  doesn't switch it off after a watchdog reset, so one timeout resets the board in a loop until
  it's power-cycled. Only add it back after flashing Optiboot onto both Pro Minis.
- §5: transactional card sync. Cards are staged in EEPROM at 512, and the commit happens only
  if count + CRC match.
- §9: the LED follows the door in AUTO **and** MAINTENANCE, and a website `set-state led`
  overrides it until the door state changes.
- Wake sources: **only SW3 and the website** (ESP pulse on D2). The door does **not** wake the
  box (open question 1 decided). The reed is switched off while asleep, as in the original.
- §9b: `DEV_VOLUME` (saved in EEPROM). DFPlayer commands are sent only in a quiet window, and
  music is stopped before sleep.
- `snprintf` was replaced with small text builders, because the master didn't fit otherwise.

**Slave:** the LCD waits 50 ms *before* probing the backpack, sets a Wire timeout, and retries
`begin()` every 1 s, redrawing its two rows from RAM. The comment now says zero = keypad **B**.

**ESP**
- §6.3.1, §6.3.2: `USE_FS 1`, RX buffer 1024, `handleMaster()` runs between HTTPS calls (also
  inside the queue flush).
- §6.3.5: every row is written with PUT under a key made once (`<tsMs>_<seq>`).
- §4.2: rows get the RTC time, falling back to NTP. With neither, the row waits in LittleFS
  with no `ts` and is stamped later. `{".sv":"timestamp"}` is never queued.
- §8: new routing. Access rows are RFID + keypad only. Everything else goes to logs with
  `type` + `mode`. `irLog`/`weightLog` get Periodic + Changed rows. No more `/events`.
  "Access granted - unlocked" replaces "Box opened".
- §7 ESP: wake with confirmation, up to 3 pulses. The sleep log is written only by the ESP,
  closes exactly its own row, and has `wokeBy`.
- §3.1: `live/lastCommand {id,type,ok,err,ts}`. A command for a sleeping master gets `err:"asleep"`.
- §9b: `play-sound` / `stop-sound` / `set-volume`, and `live/actuators/speaker`.
- §2, §4.1: `live/espSeen` every 30 s, plus `live/status.boxClock`, `cardsCrc`, `cardsCount`,
  `queuedBytes` and `crcErrors`.
- §5: the box's cards are compared with the ESP list every 10 s and re-synced on a mismatch
  (3 tries, 2 s ACK timeout). There's no sync right after a wake, and no sync from an
  untrusted or empty Firebase read.
- §6.2: hotspot after 10 s. The AP page edits the hostname and has "Reset to default"
  (EEPROM magic `PBN2`).

## Where this differs from the spec
- ESP wake pulses are **20 / 35 / 50 ms**, not 20 / 40 / 80. An 80 ms pulse is longer than the
  master's 60 ms button threshold and would toggle MAINTENANCE on an awake master.
- `enroll-card` now answers `err:"asleep"` like every other master command (it used to wake the box).
- Offline buffer: a 3-minute period writes 3 rows (logs + irLog + weightLog), about 450 B, so
  150 KB holds about 16 h of logs while offline. It's a safety net for outages, uploaded
  automatically when Wi-Fi is back.

## Not done here (§12 step 4: website/app)
TOTP port in the website/app (the spec's JS port checks out against its test vectors),
server-time offset, the `lastCommand` UI, removing website writes to `sleepLog`/`logs`/`access`,
the new log pages, `/secrets/riderTotp`, security rules + indexes (`sleepLog.start` and
`deliveries.ts` are used by the ESP; it falls back to `$key` without them), and `tools/cleanup.js`.
