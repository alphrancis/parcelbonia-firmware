// PBSensors.h - Parcelbonia SENSOR LIBRARY (the single library for all sensors and I/O devices).
// Guideline: "Sensor library (one library for all sensors)", OOP.
// Each Arduino .ino includes exactly two libraries:  <PBSensors.h>  and  <PBComm.h>.
//
//   timing   : Interval, Timeout
//   outputs  : OutputSwitch (MCU-controlled power / loads), Solenoid (5 s max, 3 s cool-down)
//   power    : PBPower::parkPins (disable unused pins)
//   master   : ReedSensor, IrSensor, Battery, Rtc (DS3231 + temperature), RfidReader (MFRC522),
//              DfPlayer (TX-only audio), CardStore (owner cards in EEPROM), Totp (rider code)
//   slave    : KeypadInput (4x4), LcdDisplay (16x2 I2C), LoadCell (HX711)
//
// Needs the "MFRC522" library (GithubCommunity) installed for RfidReader.
#pragma once
#include <Arduino.h>
#include "Interval.h"
#include "OutputSwitch.h"
#include "Solenoid.h"
#include "LowPower.h"
#include "ReedSensor.h"
#include "IrSensor.h"
#include "Battery.h"
#include "Rtc.h"
#include "RfidReader.h"
#include "DfPlayer.h"
#include "CardStore.h"
#include "Totp.h"
#include "KeypadInput.h"
#include "LcdDisplay.h"
#include "LoadCell.h"
