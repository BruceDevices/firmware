#pragma once

#include <stddef.h>
#include <stdint.h>

// Neutral C5+ companion protocol (CC0 1.0) zero-heap TSV parser and 2.4/5 GHz channel helpers.
// Pure C++17 with fixed stack buffers only (no Arduino / String dependencies) so it compiles
// identically on all target SoCs and in host unit tests.

static constexpr size_t C5P_MAX_LINE_LEN = 240;
static constexpr size_t C5P_MAX_SSID_LEN = 32;
static constexpr size_t C5P_CSV_SSID_BUF_LEN = (C5P_MAX_SSID_LEN * 2) + 1;

enum class C5LineType : uint8_t {
    Empty = 0,
    HelloOk,
    AckOk,
    ApRecord,
    ScanDone,
    Error,
    Malformed,
};

struct C5ApInfo {
    char bssid[18];
    uint64_t bssidKey;
    int32_t channel;
    int32_t freqMhz;
    int32_t rssi;
    char enc[16];
    char ssid[C5P_MAX_SSID_LEN + 1];
};

struct C5ParsedLine {
    C5LineType type = C5LineType::Empty;
    char protoVer[12] = {0};
    char chip[24] = {0};
    char bands[16] = {0};
    bool supports2g = false;
    bool supports5g = false;
    char ackCmd[16] = {0};
    char errCode[24] = {0};
    char errDetail[48] = {0};
    uint32_t doneCount = 0;
    C5ApInfo ap = {{0}, 0, 0, 0, 0, {0}, {0}};
};

// Converts an IEEE 802.11 2.4 GHz (1..14) or 5 GHz (32..177) channel number to center frequency
// in MHz for WiGLE CSV 1.6 output. Returns 0 for invalid channel numbers.
int32_t wifiChannelToFrequencyMhz(int32_t ch);

// Maps a C5+ encryption token (OPEN, WEP, WPA, WPA2, WPA_WPA2, WPA2_ENT, WPA3, WPA2_WPA3, WAPI,
// OWE, UNKNOWN) to the WiGLE AuthMode token (without outer brackets).
const char *c5EncToWigleAuth(const char *enc);

// Sanitizes an SSID for inclusion inside a double-quoted RFC 4180 / WiGLE CSV field: control
// bytes (\r, \n, \t, <0x20, 0x7F) become spaces and '"' is escaped as '""'.
void sanitizeWigleCsvSsid(const char *src, char *out, size_t outCap);

// Parses a single CR/LF-stripped C5+ TSV response line into `out` with zero heap allocations.
C5LineType parseC5PlusLine(const char *line, size_t len, C5ParsedLine &out);
C5LineType parseC5PlusLineZ(const char *line, C5ParsedLine &out);

// Streaming byte-by-byte line accumulator enforcing the 240-byte C5+ line discipline and full-line
// discard on overflow so truncated tails can never be misinterpreted as a new frame.
class C5LineAccumulator {
public:
    C5LineAccumulator() { reset(); }

    void reset();
    // Feeds one byte from UART. Returns true when a complete line ended (`\n`) and `out` is filled.
    bool feedByte(char c, C5ParsedLine &out);

private:
    char _buf[C5P_MAX_LINE_LEN + 1];
    size_t _len = 0;
    bool _overflow = false;
    bool _badChar = false;
};
