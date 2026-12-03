#ifndef __KARR_PARSER_H__
#define __KARR_PARSER_H__
#if !defined(LITE_VERSION)

#include <stddef.h>
#include <stdint.h>

// Decoder for the telemetry that KARR Security vehicle units broadcast in the
// manufacturer-specific data of their BLE advertisements.
// Port of BlePayloadParser.kt from KARR Scan (https://github.com/0xD34D/KARR_Scan).
//
// Accepted payloads are either 13 bytes of telemetry, or 26 bytes where the
// first 13 bytes carry the unit name and the remaining 13 the telemetry.

// The decoder never reads past this many bytes of the payload, so callers may
// keep only the first KARR_PAYLOAD_MAX_READ bytes and pass the real length.
#define KARR_PAYLOAD_MAX_READ 26
#define KARR_NAME_FIELD_LEN 13

enum KarrMode : int8_t {
    KARR_MODE_INSTALLER = 0,
    KARR_MODE_DEALER = 1,
    KARR_MODE_USER = 2,
    KARR_MODE_NO_SALE = 3,
    KARR_MODE_BCA = 4,
    KARR_MODE_VALET = 5,
    KARR_MODE_BOOTLOAD = 6,
    KARR_MODE_UNSET = 7
};

struct KarrTelemetry {
    char name[KARR_NAME_FIELD_LEN + 1]; // empty unless the payload is the 26-byte form
    char vin[6];                        // last 5 digits of the VIN
    int8_t unitTypeIndex;               // 0..14
    int8_t modeIndex;                   // -1 when not reported, otherwise 0..6
    bool armed;
    bool snowMode;
    bool eliteMode;
    bool debugMode;
    bool encrypted;
    bool hasBattery;
    uint8_t batteryRaw; // volts = batteryRaw * 0.06
    bool hasLocation;
    int32_t latitudeE6;  // degrees * 1e6
    int32_t longitudeE6; // degrees * 1e6
};

// payload: the manufacturer data bytes (at least min(len, KARR_PAYLOAD_MAX_READ) readable)
// len: the real length of the manufacturer data
// Returns false when the payload is not a valid KARR telemetry frame.
bool karrParsePayload(const uint8_t *payload, size_t len, KarrTelemetry &out);

// Mode label as shown by KARR Scan ("INSTALLER", "USER", ... "UNSET").
const char *karrModeName(int modeIndex);

// Battery voltage in volts for a raw battery byte.
double karrBatteryVolts(uint8_t raw);

#endif
#endif
