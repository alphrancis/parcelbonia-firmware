// PBComm.h - Parcelbonia COMMUNICATION PROTOCOL LIBRARY (OOP).
// Guideline: "Communication protocol library", separate from the sensor library.
//   Protocol.h : frame format, command IDs, device/sensor IDs, SystemMode enum, payload structs
//   Link       : framed send/receive over any Stream with CRC-8 (master<->slave, master<->ESP)
#pragma once
#include <Arduino.h>
#include "Protocol.h"
#include "Link.h"
