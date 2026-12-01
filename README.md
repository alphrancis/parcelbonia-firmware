# Parcelbonia Firmware

Firmware for the three boards of the Parcelbonia parcel box.

| Folder | Board | Arduino settings |
|---|---|---|
| `master/` | 3.3 V Pro Mini | "Arduino Pro or Pro Mini", ATmega328P (3.3V, 8 MHz) |
| `slave/` | 5 V Pro Mini | "Arduino Pro or Pro Mini", ATmega328P (5V, 16 MHz) |
| `esp01/parcelbonia_esp01s/` | ESP-01S | "Generic ESP8266 Module", Flash Size **1MB (FS:256KB OTA:~374KB)** |
| `libraries/` | shared | `PBComm` (protocol) and `PBSensors` (sensors) |

## Setup

1. Copy `libraries/PBComm` and `libraries/PBSensors` into `Documents/Arduino/libraries/`
   (replace any old copies).
2. Copy `esp01/parcelbonia_esp01s/Secrets.example.h` to `Secrets.h` in the same folder and
   fill in your Firebase API key, email and password.
3. Set your Wi-Fi name and password at the top of `parcelbonia_esp01s.ino`
   (`WIFI_SSID`, `WIFI_PASS`).
4. Put a CR2032 battery in the DS3231 clock module.
5. Flash **all three boards**. They must all run the same version or they won't talk to each other.

## Building from the command line

```
arduino-cli compile -b arduino:avr:pro:cpu=8MHzatmega328  --libraries libraries master
arduino-cli compile -b arduino:avr:pro:cpu=16MHzatmega328 --libraries libraries slave
arduino-cli compile -b esp8266:esp8266:generic:eesz=1M256  --libraries libraries esp01/parcelbonia_esp01s
```

The master is nearly full (~98 % of flash), so keep additions to it small.

## Using the box

- **Waking:** press SW3 or wake it from the website. Opening the door does not wake it.
- **Wi-Fi setup:** if the ESP can't connect within 10 s, it opens a hotspot
  (password `parcel1234`). Join it to pick a network or change the hostname.
- **Offline:** logs are stored on the ESP (about 16 h worth) and uploaded when Wi-Fi returns.
