#if !defined(LITE_VERSION)
#include "karr_parser.h"
#include <string.h>

namespace {

const char KARR_BASE32_ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

bool isUpperHexDigit(uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }

bool isBase32Char(uint8_t c) {
    if (c == 0) return false;
    return strchr(KARR_BASE32_ALPHABET, c) != nullptr;
}

// ^[0123456789ABCDEFGHJKMNPQRSTVWXYZ]{13}$
bool matchesBase32Name(const uint8_t *s, size_t n) {
    if (n != KARR_NAME_FIELD_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if (!isBase32Char(s[i])) return false;
    }
    return true;
}

bool hasUnitPrefix(const uint8_t *s, size_t n) {
    if (n < 3 || s[2] != ' ') return false;
    return (s[0] == 'D' && s[1] == 'R') || (s[0] == 'Q' && s[1] == 'T');
}

// ^(DR|QT) [A-F0-9]{7,8}$
bool matchesPrefixName(const uint8_t *s, size_t n) {
    if (n != 10 && n != 11) return false;
    if (!hasUnitPrefix(s, n)) return false;
    for (size_t i = 3; i < n; i++) {
        if (!isUpperHexDigit(s[i])) return false;
    }
    return true;
}

} // namespace

bool karrParsePayload(const uint8_t *payload, size_t len, KarrTelemetry &out) {
    memset(&out, 0, sizeof(out));
    out.modeIndex = -1;

    if (payload == nullptr || len < 5) return false;

    size_t offset = 0;
    if (len == 26) {
        offset = KARR_NAME_FIELD_LEN;

        uint8_t name[KARR_NAME_FIELD_LEN];
        memcpy(name, payload, KARR_NAME_FIELD_LEN);
        size_t nameLen = KARR_NAME_FIELD_LEN;

        if (hasUnitPrefix(name, nameLen)) {
            if (nameLen > 11) nameLen = 11;
            if (!isUpperHexDigit(name[nameLen - 1]) && nameLen > 10) nameLen = 10;
        }

        if (!matchesBase32Name(name, nameLen) && !matchesPrefixName(name, nameLen)) return false;

        memcpy(out.name, name, nameLen);
        out.name[nameLen] = '\0';
    }

    const uint8_t b0 = payload[offset];
    const uint8_t b1 = payload[offset + 1];
    const uint8_t b2 = payload[offset + 2];
    const uint8_t b3 = payload[offset + 3];
    const uint8_t b4 = payload[offset + 4];

    const int unitTypeCalc = ((b0 & 0xC0) >> 6) + ((b1 & 0xC0) >> 4);
    if (unitTypeCalc == 0) return false;

    const uint8_t vinBytes[5] = {
        static_cast<uint8_t>(b0 & 0x3F),
        static_cast<uint8_t>(b1 & 0x3F),
        static_cast<uint8_t>(b2 & 0x3F),
        static_cast<uint8_t>(b3 & 0x3F),
        static_cast<uint8_t>(b4 & 0x3F),
    };
    for (size_t i = 0; i < sizeof(vinBytes); i++) {
        if (vinBytes[i] < '0' || vinBytes[i] > '9') return false;
    }

    out.unitTypeIndex = static_cast<int8_t>(unitTypeCalc - 1);

    const int modeCalc = ((b2 & 0xC0) >> 6) + ((b3 & 0x40) >> 4);
    if (modeCalc != 0) {
        out.modeIndex = static_cast<int8_t>(modeCalc - 1);
        out.armed = ((b3 & 0x80) >> 7) == 1;
        out.snowMode = ((b4 & 0x40) >> 6) == 1;
        out.eliteMode = ((b4 & 0x80) >> 7) == 1;
    }

    memcpy(out.vin, vinBytes, sizeof(vinBytes));
    out.vin[5] = '\0';

    if (len > offset + 5) {
        out.hasBattery = true;
        out.batteryRaw = payload[offset + 5];
    }

    if (len >= offset + 12) {
        const int32_t latRaw = static_cast<int32_t>(payload[offset + 6]) |
                               (static_cast<int32_t>(payload[offset + 7]) << 8) |
                               (static_cast<int32_t>(payload[offset + 8]) << 16);
        const int32_t lonRaw = static_cast<int32_t>(payload[offset + 9]) |
                               (static_cast<int32_t>(payload[offset + 10]) << 8) |
                               (static_cast<int32_t>(payload[offset + 11]) << 16);
        if (latRaw != 0 && lonRaw != 0) {
            out.hasLocation = true;
            out.latitudeE6 = latRaw * 100 - 90000000;
            out.longitudeE6 = lonRaw * 100 - 180000000;
        }
    }

    if (len == offset + 13) {
        const uint8_t b12 = payload[offset + 12];
        out.debugMode = (b12 & 0x01) == 0x01;
        out.encrypted = (b12 & 0x02) == 0x02;
    }

    return true;
}

const char *karrModeName(int modeIndex) {
    switch (modeIndex) {
        case KARR_MODE_INSTALLER: return "INSTALLER";
        case KARR_MODE_DEALER: return "DEALER";
        case KARR_MODE_USER: return "USER";
        case KARR_MODE_NO_SALE: return "NO_SALE";
        case KARR_MODE_BCA: return "BCA";
        case KARR_MODE_VALET: return "VALET";
        case KARR_MODE_BOOTLOAD: return "BOOTLOAD";
        default: return "UNSET";
    }
}

double karrBatteryVolts(uint8_t raw) { return (raw * 60.0) / 1000.0; }

#endif
