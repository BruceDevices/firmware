#include "c5_companion_parser.h"

#include <string.h>

namespace {

void copyBounded(const char *src, size_t srcLen, char *dst, size_t dstCap) {
    if (!dst || dstCap == 0) return;
    if (!src || srcLen == 0) {
        dst[0] = '\0';
        return;
    }
    const size_t n = (srcLen < (dstCap - 1U)) ? srcLen : (dstCap - 1U);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool tokenEquals(const char *s, size_t len, const char *lit) {
    if (!s || !lit) return false;
    const size_t litLen = strlen(lit);
    return len == litLen && memcmp(s, lit, litLen) == 0;
}

bool tokenContainsCsvItem(const char *s, size_t len, const char *item) {
    if (!s || !item) return false;
    const size_t itemLen = strlen(item);
    if (itemLen == 0 || len < itemLen) return false;

    size_t start = 0;
    while (start <= len) {
        size_t end = start;
        while (end < len && s[end] != ',') end++;
        if ((end - start) == itemLen && memcmp(s + start, item, itemLen) == 0) return true;
        start = end + 1U;
    }
    return false;
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    return -1;
}

char toUpperHex(int v) {
    return (v < 10) ? static_cast<char>('0' + v) : static_cast<char>('A' + (v - 10));
}

bool parseStrictMac(const char *s, size_t len, char outStr[18], uint64_t &outKey) {
    if (!s || len != 17U) return false;
    uint64_t key = 0;
    for (size_t byteIdx = 0; byteIdx < 6U; byteIdx++) {
        const size_t pos = byteIdx * 3U;
        if (byteIdx > 0 && s[pos - 1U] != ':') return false;
        const int hi = hexVal(s[pos]);
        const int lo = hexVal(s[pos + 1U]);
        if (hi < 0 || lo < 0) return false;
        outStr[pos] = toUpperHex(hi);
        outStr[pos + 1U] = toUpperHex(lo);
        if (byteIdx < 5U) outStr[pos + 2U] = ':';
        key = (key << 8U) | static_cast<uint64_t>((hi << 4) | lo);
    }
    outStr[17] = '\0';
    outKey = key;
    return true;
}

bool parseStrictUint32(const char *s, size_t len, uint32_t &out) {
    if (!s || len == 0) return false;
    uint32_t val = 0;
    for (size_t i = 0; i < len; i++) {
        const char c = s[i];
        if (c < '0' || c > '9') return false;
        const uint32_t digit = static_cast<uint32_t>(c - '0');
        if (val > (0xFFFFFFFFUL - digit) / 10UL) return false;
        val = val * 10UL + digit;
    }
    out = val;
    return true;
}

bool parseStrictInt32(const char *s, size_t len, int32_t &out) {
    if (!s || len == 0) return false;
    size_t idx = 0;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        idx = 1U;
    } else if (s[0] == '+') {
        return false;
    }
    if (idx >= len) return false;

    uint32_t mag = 0;
    const uint32_t limit = neg ? 2147483648UL : 2147483647UL;
    for (; idx < len; idx++) {
        const char c = s[idx];
        if (c < '0' || c > '9') return false;
        const uint32_t digit = static_cast<uint32_t>(c - '0');
        if (mag > (limit - digit) / 10UL) return false;
        mag = mag * 10UL + digit;
    }
    if (neg) {
        out = (mag == 2147483648UL) ? (-2147483647L - 1L) : -static_cast<int32_t>(mag);
    } else {
        out = static_cast<int32_t>(mag);
    }
    return true;
}

bool isValidTokenAscii(const char *s, size_t len, size_t maxLen) {
    if (!s || len == 0 || len > maxLen) return false;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c <= 0x20U || c > 0x7EU) return false;
    }
    return true;
}

void sanitizeDisplaySsid(const char *src, size_t srcLen, char *out, size_t outCap) {
    if (!out || outCap == 0) return;
    size_t w = 0;
    for (size_t i = 0; i < srcLen && (w + 1U) < outCap; i++) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        out[w++] = (c >= 0x20U && c <= 0x7EU) ? static_cast<char>(c) : ' ';
    }
    out[w] = '\0';
}

bool nextTabField(const char *line, size_t len, size_t &cursor, const char *&field, size_t &fieldLen) {
    if (cursor > len) return false;
    const size_t start = cursor;
    size_t end = start;
    while (end < len && line[end] != '\t') end++;
    field = line + start;
    fieldLen = end - start;
    cursor = (end < len) ? (end + 1U) : (len + 1U);
    return true;
}

} // namespace

int32_t wifiChannelToFrequencyMhz(int32_t ch) {
    if (ch >= 1 && ch <= 13) return 2407 + (5 * ch);
    if (ch == 14) return 2484;
    if (ch >= 32 && ch <= 177) return 5000 + (5 * ch);
    return 0;
}

const char *c5EncToWigleAuth(const char *enc) {
    if (!enc || enc[0] == '\0') return "UNKNOWN";
    if (strcmp(enc, "OPEN") == 0) return "OPEN";
    if (strcmp(enc, "WEP") == 0) return "WEP";
    if (strcmp(enc, "WPA") == 0 || strcmp(enc, "WPA_PSK") == 0) return "WPA_PSK";
    if (strcmp(enc, "WPA2") == 0 || strcmp(enc, "WPA2_PSK") == 0) return "WPA2_PSK";
    if (strcmp(enc, "WPA_WPA2") == 0 || strcmp(enc, "WPA_WPA2_PSK") == 0) return "WPA_WPA2_PSK";
    if (strcmp(enc, "WPA2_ENT") == 0 || strcmp(enc, "WPA2_ENTERPRISE") == 0) return "WPA2_ENTERPRISE";
    if (strcmp(enc, "WPA3") == 0 || strcmp(enc, "WPA3_PSK") == 0) return "WPA3_PSK";
    if (strcmp(enc, "WPA2_WPA3") == 0 || strcmp(enc, "WPA2_WPA3_PSK") == 0) return "WPA2_WPA3_PSK";
    if (strcmp(enc, "WAPI") == 0 || strcmp(enc, "WAPI_PSK") == 0) return "WAPI_PSK";
    if (strcmp(enc, "OWE") == 0) return "OWE";
    return "UNKNOWN";
}

void sanitizeWigleCsvSsid(const char *src, char *out, size_t outCap) {
    if (!out || outCap == 0) return;
    if (!src) {
        out[0] = '\0';
        return;
    }
    size_t w = 0;
    for (size_t i = 0; src[i] != '\0' && i < C5P_MAX_SSID_LEN; i++) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c == '"') {
            if (w + 2U >= outCap) break;
            out[w++] = '"';
            out[w++] = '"';
        } else if (c >= 0x20U && c <= 0x7EU) {
            if (w + 1U >= outCap) break;
            out[w++] = static_cast<char>(c);
        } else {
            if (w + 1U >= outCap) break;
            out[w++] = ' ';
        }
    }
    out[w] = '\0';
}

C5LineType parseC5PlusLine(const char *line, size_t len, C5ParsedLine &out) {
    out = C5ParsedLine{};
    if (!line) {
        out.type = C5LineType::Malformed;
        return out.type;
    }

    while (len > 0 && (line[len - 1U] == '\r' || line[len - 1U] == '\n')) len--;
    if (len == 0) {
        out.type = C5LineType::Empty;
        return out.type;
    }
    if (len > C5P_MAX_LINE_LEN || line[0] != '@') {
        out.type = C5LineType::Malformed;
        return out.type;
    }
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        if (c != '\t' && (c < 0x20U || c > 0x7EU)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
    }

    size_t cursor = 0;
    const char *tag = nullptr;
    size_t tagLen = 0;
    if (!nextTabField(line, len, cursor, tag, tagLen)) {
        out.type = C5LineType::Malformed;
        return out.type;
    }

    if (tokenEquals(tag, tagLen, "@OK")) {
        const char *f1 = nullptr;
        size_t f1Len = 0;
        if (!nextTabField(line, len, cursor, f1, f1Len) || f1Len == 0) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        if (tokenEquals(f1, f1Len, "C5P")) {
            const char *ver = nullptr;
            const char *chip = nullptr;
            const char *bands = nullptr;
            size_t verLen = 0, chipLen = 0, bandsLen = 0;
            if (!nextTabField(line, len, cursor, ver, verLen) ||
                !nextTabField(line, len, cursor, chip, chipLen) ||
                !nextTabField(line, len, cursor, bands, bandsLen) || cursor <= len || verLen == 0 ||
                chipLen == 0 || bandsLen == 0) {
                out.type = C5LineType::Malformed;
                return out.type;
            }
            copyBounded(ver, verLen, out.protoVer, sizeof(out.protoVer));
            copyBounded(chip, chipLen, out.chip, sizeof(out.chip));
            copyBounded(bands, bandsLen, out.bands, sizeof(out.bands));
            out.supports2g = tokenContainsCsvItem(bands, bandsLen, "2G");
            out.supports5g = tokenContainsCsvItem(bands, bandsLen, "5G");
            out.type = C5LineType::HelloOk;
            return out.type;
        }

        if (!isValidTokenAscii(f1, f1Len, sizeof(out.ackCmd) - 1U)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        if (cursor <= len) {
            // Optional trailing value (e.g. @OK\tJSON\t0) must also be non-empty without extra empty tabs
            const char *val = nullptr;
            size_t valLen = 0;
            if (!nextTabField(line, len, cursor, val, valLen) || valLen == 0 || cursor <= len) {
                out.type = C5LineType::Malformed;
                return out.type;
            }
        }
        copyBounded(f1, f1Len, out.ackCmd, sizeof(out.ackCmd));
        out.type = C5LineType::AckOk;
        return out.type;
    }

    if (tokenEquals(tag, tagLen, "@AP")) {
        const char *bssid = nullptr;
        const char *chStr = nullptr;
        const char *rssiStr = nullptr;
        const char *enc = nullptr;
        size_t bssidLen = 0, chLen = 0, rssiLen = 0, encLen = 0;
        if (!nextTabField(line, len, cursor, bssid, bssidLen) ||
            !nextTabField(line, len, cursor, chStr, chLen) ||
            !nextTabField(line, len, cursor, rssiStr, rssiLen) ||
            !nextTabField(line, len, cursor, enc, encLen)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        // The 5th tab before <SSID> is mandatory even when <SSID> is empty (hidden AP).
        if (cursor > len) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        const char *ssid = line + cursor;
        const size_t ssidLen = len - cursor;
        // SSID must not contain raw unescaped tabs in TSV mode.
        for (size_t i = 0; i < ssidLen; i++) {
            if (ssid[i] == '\t') {
                out.type = C5LineType::Malformed;
                return out.type;
            }
        }

        int32_t ch = 0;
        int32_t rssi = 0;
        if (!parseStrictMac(bssid, bssidLen, out.ap.bssid, out.ap.bssidKey) ||
            !parseStrictInt32(chStr, chLen, ch) || !parseStrictInt32(rssiStr, rssiLen, rssi) ||
            !isValidTokenAscii(enc, encLen, sizeof(out.ap.enc) - 1U)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }

        const int32_t freqMhz = wifiChannelToFrequencyMhz(ch);
        if (freqMhz <= 0 || rssi < -127 || rssi > 0) {
            out.type = C5LineType::Malformed;
            return out.type;
        }

        out.ap.channel = ch;
        out.ap.freqMhz = freqMhz;
        out.ap.rssi = rssi;
        copyBounded(enc, encLen, out.ap.enc, sizeof(out.ap.enc));
        sanitizeDisplaySsid(ssid, ssidLen, out.ap.ssid, sizeof(out.ap.ssid));
        out.type = C5LineType::ApRecord;
        return out.type;
    }

    if (tokenEquals(tag, tagLen, "@DONE")) {
        const char *cntStr = nullptr;
        size_t cntLen = 0;
        uint32_t count = 0;
        if (!nextTabField(line, len, cursor, cntStr, cntLen) || cursor <= len ||
            !parseStrictUint32(cntStr, cntLen, count)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        out.doneCount = count;
        out.type = C5LineType::ScanDone;
        return out.type;
    }

    if (tokenEquals(tag, tagLen, "@ERR")) {
        const char *code = nullptr;
        size_t codeLen = 0;
        if (!nextTabField(line, len, cursor, code, codeLen) ||
            !isValidTokenAscii(code, codeLen, sizeof(out.errCode) - 1U)) {
            out.type = C5LineType::Malformed;
            return out.type;
        }
        copyBounded(code, codeLen, out.errCode, sizeof(out.errCode));
        if (cursor <= len) {
            const char *detail = line + cursor;
            const size_t detailLen = len - cursor;
            copyBounded(detail, detailLen, out.errDetail, sizeof(out.errDetail));
        }
        out.type = C5LineType::Error;
        return out.type;
    }

    out.type = C5LineType::Malformed;
    return out.type;
}

C5LineType parseC5PlusLineZ(const char *line, C5ParsedLine &out) {
    if (!line) {
        out = C5ParsedLine{};
        out.type = C5LineType::Malformed;
        return out.type;
    }
    return parseC5PlusLine(line, strlen(line), out);
}

void C5LineAccumulator::reset() {
    _buf[0] = '\0';
    _len = 0;
    _overflow = false;
    _badChar = false;
}

bool C5LineAccumulator::feedByte(char c, C5ParsedLine &out) {
    if (c == '\r') return false;
    if (c == '\n') {
        if (_overflow || _badChar) {
            out = C5ParsedLine{};
            out.type = C5LineType::Malformed;
            reset();
            return true;
        }
        _buf[_len] = '\0';
        parseC5PlusLine(_buf, _len, out);
        reset();
        return true;
    }

    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc != '\t' && (uc < 0x20U || uc > 0x7EU)) {
        _badChar = true;
        return false;
    }

    if (_overflow) return false;
    // SPEC.md §1: max 240 bytes including '\n', so payload before '\n' is at most 239 bytes.
    if (_len >= (C5P_MAX_LINE_LEN - 1U)) {
        _overflow = true;
        return false;
    }
    _buf[_len++] = c;
    return false;
}
