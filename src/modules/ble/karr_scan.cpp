#if !defined(LITE_VERSION)
#include "karr_scan.h"
#include "core/display.h"
#include "core/radio_mem.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "modules/ble/BLE_Suite.h"
#include "modules/ble/ble_common.h"
#include "modules/ble/karr_parser.h"
#include <TinyGPS++.h>
#include <algorithm>
#include <esp_bt.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <globals.h>
#include <math.h>
#include <memory>
#include <new>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

namespace {

constexpr const char *KARR_TITLE = "KARR Scan";
constexpr const char *KARR_DIR = "/BruceKARR";
constexpr const char *KARR_HISTORY_FILE = "/BruceKARR/history.csv";
constexpr const char *KARR_HISTORY_TMP = "/BruceKARR/history.tmp";
constexpr const char *KARR_CSV_HEADER =
    "mac,name,rssi,unit_type,mode,mode_name,armed,snow,elite,vin,battery_v,latitude,longitude,"
    "location_source,debug,encrypted,first_seen_epoch,last_seen_epoch,first_seen,last_seen";
constexpr size_t KARR_CSV_FIELDS = 20;
constexpr size_t KARR_CSV_MIN_FIELDS = 18;

#if defined(BOARD_HAS_PSRAM)
constexpr size_t KARR_MAX_DEVICES = 1000;
#else
constexpr size_t KARR_MAX_DEVICES = 250;
#endif

constexpr size_t KARR_NAME_LEN = 24;
constexpr size_t KARR_ADDR_LEN = 18;
constexpr size_t KARR_MAX_MFG_RECORDS = 3;
constexpr UBaseType_t KARR_QUEUE_LEN = 16;
constexpr size_t KARR_MAX_DRAIN_PER_LOOP = 32;
constexpr uint32_t KARR_SAVE_INTERVAL_MS = 60000;
constexpr uint32_t KARR_REDRAW_INTERVAL_MS = 400;
constexpr uint32_t KARR_GPS_WAIT_MS = 10000;
constexpr uint32_t KARR_GPS_MAX_AGE_MS = 5000;
constexpr uint32_t KARR_LONG_PRESS_MS = 700;
constexpr size_t KARR_LINE_BUF = 160;
constexpr size_t KARR_CSV_LINE_MAX = 320;

//=============================================================================
// BLE callback -> UI task hand-off
//=============================================================================

struct KarrRawAdvert {
    char address[KARR_ADDR_LEN];
    char name[KARR_NAME_LEN];
    int8_t rssi;
    uint8_t mfgCount;
    uint16_t mfgLen[KARR_MAX_MFG_RECORDS];
    uint8_t mfg[KARR_MAX_MFG_RECORDS][KARR_PAYLOAD_MAX_READ];
};

StaticSemaphore_t g_queueMutexBuf;
SemaphoreHandle_t g_queueMutex = nullptr;
QueueHandle_t g_advQueue = nullptr;

bool startsWithUnitPrefix(const std::string &name) {
    return name.compare(0, 2, "QT") == 0 || name.compare(0, 2, "DR") == 0;
}

class KarrScanCallbacks : public NimBLEScanCallbacks {
public:
    void onResult(const NimBLEAdvertisedDevice *dev) override {
        if (dev == nullptr) return;

        const std::string name = dev->getName();
        if (!startsWithUnitPrefix(name)) return;

        const uint8_t count = dev->getManufacturerDataCount();
        if (count == 0) return;

        KarrRawAdvert rec;
        memset(&rec, 0, sizeof(rec));
        const std::string addr = dev->getAddress().toString();
        strncpy(rec.address, addr.c_str(), sizeof(rec.address) - 1);
        strncpy(rec.name, name.c_str(), sizeof(rec.name) - 1);
        rec.rssi = static_cast<int8_t>(dev->getRSSI());

        for (uint8_t i = 0; i < count && rec.mfgCount < KARR_MAX_MFG_RECORDS; i++) {
            const std::string data = dev->getManufacturerData(i);
            const size_t keep = std::min(data.size(), static_cast<size_t>(KARR_PAYLOAD_MAX_READ));
            memcpy(rec.mfg[rec.mfgCount], data.data(), keep);
            rec.mfgLen[rec.mfgCount] = static_cast<uint16_t>(std::min(data.size(), static_cast<size_t>(0xFFFF)));
            rec.mfgCount++;
        }

        if (g_queueMutex == nullptr) return;
        if (xSemaphoreTake(g_queueMutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
        if (g_advQueue != nullptr) xQueueSend(g_advQueue, &rec, 0);
        xSemaphoreGive(g_queueMutex);
    }
};

KarrScanCallbacks g_scanCallbacks;

void destroyAdvertQueue() {
    if (g_queueMutex == nullptr) return;
    xSemaphoreTake(g_queueMutex, portMAX_DELAY);
    QueueHandle_t q = g_advQueue;
    g_advQueue = nullptr;
    xSemaphoreGive(g_queueMutex);
    if (q != nullptr) vQueueDelete(q);
}

bool createAdvertQueue() {
    if (g_queueMutex == nullptr) g_queueMutex = xSemaphoreCreateMutexStatic(&g_queueMutexBuf);
    if (g_queueMutex == nullptr) return false;
    destroyAdvertQueue();
    QueueHandle_t q = xQueueCreate(KARR_QUEUE_LEN, sizeof(KarrRawAdvert));
    if (q == nullptr) return false;
    xSemaphoreTake(g_queueMutex, portMAX_DELAY);
    g_advQueue = q;
    xSemaphoreGive(g_queueMutex);
    return true;
}

//=============================================================================
// Memory: long-lived lists go to PSRAM when the board has it, so they never sit
// in the internal DMA RAM that the Bluetooth controller needs in one piece.
//=============================================================================

template <typename T> struct KarrAllocator {
    using value_type = T;
    KarrAllocator() noexcept = default;
    template <typename U> KarrAllocator(const KarrAllocator<U> &) noexcept {}

    T *allocate(size_t n) {
        if (n > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
        const size_t bytes = n * sizeof(T);
        void *p = nullptr;
        if (psramFound()) p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p == nullptr) p = malloc(bytes);
        if (p == nullptr) throw std::bad_alloc();
        return static_cast<T *>(p);
    }

    void deallocate(T *p, size_t) noexcept { free(p); }
};

template <typename T, typename U> bool operator==(const KarrAllocator<T> &, const KarrAllocator<U> &) noexcept {
    return true;
}
template <typename T, typename U> bool operator!=(const KarrAllocator<T> &, const KarrAllocator<U> &) noexcept {
    return false;
}

using KarrOrder = std::vector<uint16_t, KarrAllocator<uint16_t>>;

void logDmaBlock(const char *when) {
    Serial.printf(
        "[KARR] %s: largest DMA block %u bytes, free internal %u bytes\n",
        when,
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL))
    );
}

//=============================================================================
// Data model
//=============================================================================

struct KarrDevice {
    uint8_t mac[6];
    char name[KARR_NAME_LEN];
    char vin[6];
    int8_t rssi;
    int8_t unitTypeIndex;
    int8_t modeIndex;
    uint8_t batteryRaw;
    bool hasBattery : 1;
    bool armed : 1;
    bool snowMode : 1;
    bool eliteMode : 1;
    bool debugMode : 1;
    bool encrypted : 1;
    bool hasLocation : 1;
    bool locationFromGps : 1;
    bool live : 1;
    int32_t latitudeE6;
    int32_t longitudeE6;
    uint32_t firstSeen;
    uint32_t lastSeen;
    uint32_t seq;
};

using KarrDeviceList = std::vector<KarrDevice, KarrAllocator<KarrDevice>>;

uint32_t nowEpoch() {
    const time_t t = time(nullptr);
    return t > 0 ? static_cast<uint32_t>(t) : 0;
}

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseMac(const char *s, uint8_t out[6]) {
    if (s == nullptr || strlen(s) != 17) return false;
    for (int i = 0; i < 6; i++) {
        const int hi = hexNibble(s[i * 3]);
        const int lo = hexNibble(s[i * 3 + 1]);
        if (hi < 0 || lo < 0) return false;
        if (i < 5 && s[i * 3 + 2] != ':') return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

void formatMac(const uint8_t mac[6], char *out, size_t n) {
    snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void formatTime(uint32_t epoch, char *out, size_t n) {
    if (n == 0) return;
    const time_t t = static_cast<time_t>(epoch);
    struct tm tmv;
    if (localtime_r(&t, &tmv) == nullptr || strftime(out, n, "%Y-%m-%d %H:%M:%S", &tmv) == 0) {
        snprintf(out, n, "%lu", static_cast<unsigned long>(epoch));
    }
}

void formatCoordE6(int32_t v, int decimals, char *out, size_t n) {
    static const long pow10[] = {1, 10, 100, 1000, 10000, 100000, 1000000};
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    const long long a = v < 0 ? -static_cast<long long>(v) : static_cast<long long>(v);
    const long long div = pow10[6 - decimals];
    const long long q = (a + div / 2) / div;
    const long long base = pow10[decimals];
    const bool neg = v < 0 && q != 0;
    if (decimals == 0) {
        snprintf(out, n, "%s%lld", neg ? "-" : "", q);
    } else {
        snprintf(out, n, "%s%lld.%0*lld", neg ? "-" : "", q / base, decimals, q % base);
    }
}

void formatBattery(const KarrDevice &d, char *out, size_t n) {
    if (!d.hasBattery) {
        snprintf(out, n, "--");
        return;
    }
    const unsigned cv = static_cast<unsigned>(d.batteryRaw) * 6u;
    snprintf(out, n, "%u.%02uV", cv / 100u, cv % 100u);
}

bool batteryLow(const KarrDevice &d) { return d.hasBattery && static_cast<unsigned>(d.batteryRaw) * 6u < 1200u; }

void sanitizeName(const char *in, char *out, size_t n) {
    if (n == 0) return;
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < n; i++) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        out[j++] = (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?';
    }
    out[j] = '\0';
}

bool parseLongField(const char *s, long minV, long maxV, long &out) {
    if (s == nullptr || *s == '\0') return false;
    char *end = nullptr;
    const long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < minV || v > maxV) return false;
    out = v;
    return true;
}

bool parseULongField(const char *s, unsigned long &out) {
    if (s == nullptr || *s == '\0' || *s == '-') return false;
    char *end = nullptr;
    const unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') return false;
    out = v;
    return true;
}

// Parses "[-]digits[.digits]" into an integer scaled by 10^scale (rounded half away from zero).
// Avoids strtod, which keeps permanent heap buffers in newlib.
bool parseFixedField(const char *s, int scale, int64_t maxAbs, int64_t &out) {
    if (s == nullptr || *s == '\0' || scale < 0 || scale > 9) return false;
    bool neg = false;
    if (*s == '-' || *s == '+') {
        neg = (*s == '-');
        s++;
    }
    int64_t intPart = 0;
    int intDigits = 0;
    while (*s >= '0' && *s <= '9') {
        intPart = intPart * 10 + (*s - '0');
        if (intPart > 1000000000LL) return false;
        intDigits++;
        s++;
    }
    int64_t frac = 0;
    int fracDigits = 0;
    bool roundUp = false;
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            if (fracDigits < scale) {
                frac = frac * 10 + (*s - '0');
                fracDigits++;
            } else if (fracDigits == scale) {
                roundUp = (*s >= '5');
                fracDigits++;
            }
            s++;
        }
        if (fracDigits == 0 && intDigits == 0) return false;
    }
    if (intDigits == 0 && fracDigits == 0) return false;
    if (*s != '\0') return false;
    for (int i = std::min(fracDigits, scale); i < scale; i++) frac *= 10;
    int64_t pow = 1;
    for (int i = 0; i < scale; i++) pow *= 10;
    int64_t v = intPart * pow + frac + (roundUp ? 1 : 0);
    if (v > maxAbs) return false;
    out = neg ? -v : v;
    return true;
}

bool parseBoolField(const char *s) { return s != nullptr && s[0] == '1' && s[1] == '\0'; }

// In-place CSV split supporting quoted fields with "" escapes.
size_t splitCsv(char *line, char *fields[], size_t maxFields) {
    size_t n = 0;
    char *p = line;
    while (n < maxFields) {
        if (*p == '"') {
            p++;
            char *w = p;
            fields[n++] = w;
            while (*p != '\0') {
                if (*p == '"') {
                    if (p[1] == '"') {
                        *w++ = '"';
                        p += 2;
                        continue;
                    }
                    p++;
                    break;
                }
                *w++ = *p++;
            }
            while (*p != '\0' && *p != ',') p++;
            const bool more = (*p == ',');
            *w = '\0';
            if (!more) break;
            p++;
        } else {
            fields[n++] = p;
            while (*p != '\0' && *p != ',') p++;
            if (*p != ',') break;
            *p = '\0';
            p++;
        }
    }
    return n;
}

void writeCsvQuoted(char *out, size_t n, const char *s) {
    size_t j = 0;
    if (j + 1 < n) out[j++] = '"';
    for (size_t i = 0; s[i] != '\0' && j + 3 < n; i++) {
        if (s[i] == '"') out[j++] = '"';
        out[j++] = s[i];
    }
    if (j + 1 < n) out[j++] = '"';
    out[j < n ? j : n - 1] = '\0';
}

// Serializes one device as a CSV row (with trailing newline). Returns the length, or 0 on overflow.
size_t formatCsvDevice(const KarrDevice &d, char *line, size_t n) {
    char mac[KARR_ADDR_LEN], name[KARR_NAME_LEN * 2 + 3], batt[12] = "", lat[20] = "", lon[20] = "";
    char firstStr[24], lastStr[24];
    formatMac(d.mac, mac, sizeof(mac));
    writeCsvQuoted(name, sizeof(name), d.name);
    if (d.hasBattery) {
        const unsigned cv = static_cast<unsigned>(d.batteryRaw) * 6u;
        snprintf(batt, sizeof(batt), "%u.%02u", cv / 100u, cv % 100u);
    }
    if (d.hasLocation) {
        formatCoordE6(d.latitudeE6, 6, lat, sizeof(lat));
        formatCoordE6(d.longitudeE6, 6, lon, sizeof(lon));
    }
    formatTime(d.firstSeen, firstStr, sizeof(firstStr));
    formatTime(d.lastSeen, lastStr, sizeof(lastStr));
    const int len = snprintf(
        line,
        n,
        "%s,%s,%d,%d,%d,%s,%d,%d,%d,%s,%s,%s,%s,%s,%d,%d,%lu,%lu,%s,%s\n",
        mac,
        name,
        d.rssi,
        d.unitTypeIndex,
        d.modeIndex,
        karrModeName(d.modeIndex),
        d.armed ? 1 : 0,
        d.snowMode ? 1 : 0,
        d.eliteMode ? 1 : 0,
        d.vin,
        batt,
        lat,
        lon,
        d.hasLocation ? (d.locationFromGps ? "gps" : "device") : "",
        d.debugMode ? 1 : 0,
        d.encrypted ? 1 : 0,
        static_cast<unsigned long>(d.firstSeen),
        static_cast<unsigned long>(d.lastSeen),
        firstStr,
        lastStr
    );
    if (len <= 0 || static_cast<size_t>(len) >= n) return 0;
    return static_cast<size_t>(len);
}

// Parses one CSV row (modified in place). Returns false for malformed rows.
bool parseCsvDevice(char *line, KarrDevice &d) {
    char *fld[KARR_CSV_FIELDS];
    const size_t n = splitCsv(line, fld, KARR_CSV_FIELDS);
    if (n < KARR_CSV_MIN_FIELDS) return false;

    memset(&d, 0, sizeof(d));
    if (!parseMac(fld[0], d.mac)) return false;
    sanitizeName(fld[1], d.name, sizeof(d.name));

    long v = 0;
    if (!parseLongField(fld[2], -128, 127, v)) return false;
    d.rssi = static_cast<int8_t>(v);
    if (!parseLongField(fld[3], 0, 14, v)) return false;
    d.unitTypeIndex = static_cast<int8_t>(v);
    if (!parseLongField(fld[4], -1, 6, v)) return false;
    d.modeIndex = static_cast<int8_t>(v);
    d.armed = parseBoolField(fld[6]);
    d.snowMode = parseBoolField(fld[7]);
    d.eliteMode = parseBoolField(fld[8]);

    if (strlen(fld[9]) != 5) return false;
    for (int i = 0; i < 5; i++) {
        if (fld[9][i] < '0' || fld[9][i] > '9') return false;
    }
    memcpy(d.vin, fld[9], 6);

    int64_t centi = 0;
    if (parseFixedField(fld[10], 2, 10000, centi) && centi >= 0) {
        const int64_t raw = (centi + 3) / 6;
        if (raw <= 255) {
            d.hasBattery = true;
            d.batteryRaw = static_cast<uint8_t>(raw);
        }
    }

    int64_t lat = 0, lon = 0;
    if (parseFixedField(fld[11], 6, INT32_MAX, lat) && parseFixedField(fld[12], 6, INT32_MAX, lon)) {
        d.hasLocation = true;
        d.latitudeE6 = static_cast<int32_t>(lat);
        d.longitudeE6 = static_cast<int32_t>(lon);
        d.locationFromGps = strcmp(fld[13], "gps") == 0;
    }

    d.debugMode = parseBoolField(fld[14]);
    d.encrypted = parseBoolField(fld[15]);

    unsigned long first = 0, last = 0;
    if (!parseULongField(fld[16], first) || !parseULongField(fld[17], last)) return false;
    if (first > 0xFFFFFFFFUL || last > 0xFFFFFFFFUL) return false;
    d.firstSeen = static_cast<uint32_t>(first);
    d.lastSeen = static_cast<uint32_t>(last);
    d.live = false;
    return true;
}

// Reads one line (without CR/LF). Returns false at EOF with nothing read. Sets tooLong when truncated.
bool readLine(File &f, char *buf, size_t n, bool &tooLong) {
    size_t len = 0;
    bool any = false;
    tooLong = false;
    while (f.available() > 0) {
        const int c = f.read();
        if (c < 0) break;
        any = true;
        if (c == '\n') break;
        if (c == '\r') continue;
        if (len + 1 < n) buf[len++] = static_cast<char>(c);
        else tooLong = true;
    }
    buf[len] = '\0';
    return any;
}

//=============================================================================
// Optional GPS position (used when a unit does not report its own location)
//=============================================================================

class KarrGps {
public:
    ~KarrGps() { end(); }

    bool begin() {
        if (bruceConfigPins.gps_bus.rx == GPIO_NUM_NC) {
            displayWarning("GPS RX pin not set", true);
            return false;
        }
        ioExpander.turnPinOnOff(IO_EXP_GPS, HIGH);
#ifdef USE_BOOST
        hal_pmic_enable_otg();
#endif
        powered = true;
        releasePins();
        pinMode(bruceConfigPins.gps_bus.rx, INPUT);
        serial.begin(
            bruceConfigPins.gpsBaudrate, SERIAL_8N1, bruceConfigPins.gps_bus.rx, bruceConfigPins.gps_bus.tx
        );
        serialOpen = true;

        const uint32_t start = millis();
        uint32_t lastShown = UINT32_MAX;
        while (millis() - start < KARR_GPS_WAIT_MS) {
            if (serial.available() > 0) {
                running = true;
                gpsConnected = true;
                return true;
            }
            if (check(EscPress)) break;
            const uint32_t sec = (millis() - start) / 1000;
            if (sec != lastShown) {
                lastShown = sec;
                displayTextLine("Waiting GPS " + String(sec) + "s (ESC skip)");
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        end();
        displayWarning("No GPS, scanning without it", true);
        return false;
    }

    void poll() {
        if (!running) return;
        int budget = 512;
        while (budget-- > 0 && serial.available() > 0) gps.encode(static_cast<char>(serial.read()));
    }

    bool hasFix() {
        return running && gps.location.isValid() && gps.location.age() < KARR_GPS_MAX_AGE_MS;
    }

    int32_t latitudeE6() { return static_cast<int32_t>(lround(gps.location.lat() * 1e6)); }
    int32_t longitudeE6() { return static_cast<int32_t>(lround(gps.location.lng() * 1e6)); }

    void end() {
        if (serialOpen) {
            serial.end();
            serialOpen = false;
        }
        restorePins();
        if (powered) {
            ioExpander.turnPinOnOff(IO_EXP_GPS, LOW);
#ifdef USE_BOOST
            hal_pmic_disable_otg();
#endif
            powered = false;
        }
        if (running) gpsConnected = false;
        running = false;
    }

private:
    TinyGPSPlus gps;
    HardwareSerial serial = HardwareSerial(2);
    bool running = false;
    bool serialOpen = false;
    bool powered = false;
    bool rxPinReleased = false;

    static bool rxConflicts() {
        const int8_t rx = bruceConfigPins.gps_bus.rx;
        return bruceConfigPins.CC1101_bus.checkConflict(rx) || bruceConfigPins.NRF24_bus.checkConflict(rx) ||
               bruceConfigPins.W5500_bus.checkConflict(rx) || bruceConfigPins.LoRa_bus.checkConflict(rx) ||
               bruceConfigPins.SDCARD_bus.checkConflict(rx);
    }

    void releasePins() {
        rxPinReleased = false;
        if (rxConflicts()) {
            pinMode(bruceConfigPins.gps_bus.rx, INPUT);
            rxPinReleased = true;
        }
    }

    void restorePins() {
        if (!rxPinReleased) return;
        rxPinReleased = false;
        if (!rxConflicts()) return;
        const gpio_num_t rx = bruceConfigPins.gps_bus.rx;
        pinMode(rx, OUTPUT);
        if (rx == bruceConfigPins.CC1101_bus.cs || rx == bruceConfigPins.NRF24_bus.cs ||
            rx == bruceConfigPins.W5500_bus.cs || rx == bruceConfigPins.LoRa_bus.cs ||
            rx == bruceConfigPins.SDCARD_bus.cs) {
            digitalWrite(rx, HIGH);
        } else {
            digitalWrite(rx, LOW);
        }
    }
};

//=============================================================================
// Input (keyboard, encoder, 3-button and touch boards)
//=============================================================================

struct KarrInput {
    int move = 0;
    bool select = false;
    bool back = false;
    bool needsRedraw = false;
};

KarrInput readInput() {
    KarrInput in;
#ifdef HAS_3_BUTTONS
    if (EscPress && PrevPress) EscPress = false;
#endif
    if (check(EscPress)) {
        in.back = true;
        return in;
    }

#ifdef HAS_ENCODER
    const int32_t steps = drainRotarySteps();
    if (steps != 0) {
        check(PrevPress);
        check(NextPress);
        check(UpPress);
        check(DownPress);
        in.move = static_cast<int>(-steps);
        PrevPress = false;
        NextPress = false;
        UpPress = false;
        DownPress = false;
    } else
#endif
    {
        if (PrevPress || check(UpPress)) {
#if defined(HAS_KEYBOARD) || defined(HAS_ENCODER)
            check(PrevPress);
            in.move = -1;
#else
            const uint32_t t0 = millis();
            LongPress = true;
            while (PrevPress) {
                if (millis() - t0 > 200) {
                    tft.drawArc(
                        tftWidth / 2,
                        tftHeight / 2,
                        25,
                        15,
                        0,
                        std::min<uint32_t>(360, 360 * (millis() - (t0 + 200)) / 500),
                        getColorVariation(bruceConfig.priColor),
                        bruceConfig.bgColor
                    );
                    in.needsRedraw = true;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            LongPress = false;
            if (in.needsRedraw) {
                tft.drawArc(
                    tftWidth / 2, tftHeight / 2, 25, 15, 0, 360, bruceConfig.bgColor, bruceConfig.bgColor
                );
            }
            if (millis() - t0 > KARR_LONG_PRESS_MS) {
                in.back = true;
                return in;
            }
            check(PrevPress);
            in.move = -1;
#endif
        }
        if (check(NextPress) || check(DownPress)) in.move += 1;
    }

    if (check(SelPress)) in.select = true;
    return in;
}

//=============================================================================
// Screen layout helpers
//=============================================================================

struct KarrLayout {
    int x;
    int y0;
    int width;
    int cols;
    int rows;
    int lineH;
    int glyphH;
};

KarrLayout computeLayout() {
    KarrLayout l;
    const int charW = LW * FP;
    l.glyphH = LH * FP;
    l.lineH = l.glyphH + 2;
    l.x = BORDER_PAD_X;
    l.y0 = BORDER_PAD_Y + FM * LH + 4;
    l.width = tftWidth - 2 * BORDER_PAD_X;
    l.cols = std::max(1, l.width / charW);
    const int bottom = tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - 2;
    l.rows = std::max(1, (bottom - l.y0) / l.lineH);
    return l;
}

class RowWriter {
public:
    RowWriter(const KarrLayout &layout, int row, bool highlight)
        : l(layout), used(0), hl(highlight), y(layout.y0 + row * layout.lineH) {
        tft.setTextSize(FP);
        tft.setCursor(l.x, y);
    }

    int remaining() const { return l.cols - used; }

    void put(const char *text, int width, uint16_t color, bool rightAlign = false) {
        if (width <= 0 || used >= l.cols) return;
        width = std::min(width, l.cols - used);
        char buf[KARR_LINE_BUF];
        const int maxW = std::min(width, static_cast<int>(sizeof(buf)) - 1);
        const int len = std::min(static_cast<int>(strlen(text)), maxW);
        const int pad = maxW - len;
        int j = 0;
        if (rightAlign)
            for (int i = 0; i < pad; i++) buf[j++] = ' ';
        memcpy(buf + j, text, len);
        j += len;
        if (!rightAlign)
            for (int i = 0; i < pad; i++) buf[j++] = ' ';
        buf[j] = '\0';
        tft.setTextColor(hl ? bruceConfig.bgColor : color, hl ? bruceConfig.priColor : bruceConfig.bgColor);
        tft.print(buf);
        used += maxW;
    }

    void finish() {
        if (used < l.cols) put("", l.cols - used, bruceConfig.priColor);
        const int gap = l.lineH - l.glyphH;
        if (gap > 0) tft.fillRect(l.x, y + l.glyphH, l.width, gap, hl ? bruceConfig.priColor : bruceConfig.bgColor);
    }

private:
    const KarrLayout &l;
    int used;
    bool hl;
    int y;
};

void drawTextRow(const KarrLayout &l, int row, const char *text, uint16_t color, bool highlight = false) {
    RowWriter w(l, row, highlight);
    w.put(text, l.cols, color);
    w.finish();
}

const char *btControllerState() {
    switch (esp_bt_controller_get_status()) {
        case ESP_BT_CONTROLLER_STATUS_IDLE: return "off";
        case ESP_BT_CONTROLLER_STATUS_INITED: return "init";
        case ESP_BT_CONTROLLER_STATUS_ENABLED: return "on";
        default: return "?";
    }
}

bool bleMemoryOk() { return heap_caps_get_largest_free_block(MALLOC_CAP_DMA) >= RADIO_BLE_MIN_DMA_BLOCK; }

// Full-screen memory report for diagnosing Bluetooth start problems; waits for a key.
void showBleMemoryReport(const char *title) {
    const unsigned blockKb = static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024);
    const unsigned freeKb = static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    const unsigned needKb = static_cast<unsigned>(RADIO_BLE_MIN_DMA_BLOCK / 1024);
    const bool hostOn = NimBLEDevice::isInitialized();
    const char *ctrl = btControllerState();
    Serial.printf(
        "[KARR] %s: block %uKB (needs %uKB), free internal %uKB, NimBLE %s, controller %s\n",
        title,
        blockKb,
        needKb,
        freeKb,
        hostOn ? "on" : "off",
        ctrl
    );

    drawMainBorderWithTitle(KARR_TITLE);
    const KarrLayout l = computeLayout();
    char line[64];
    drawTextRow(l, 0, title, TFT_RED);
    snprintf(line, sizeof(line), "Largest block: %u KB (BLE needs %u)", blockKb, needKb);
    drawTextRow(l, 1, line, bruceConfig.priColor);
    snprintf(line, sizeof(line), "Free internal RAM: %u KB", freeKb);
    drawTextRow(l, 2, line, bruceConfig.priColor);
    snprintf(line, sizeof(line), "NimBLE: %s   Radio: %s", hostOn ? "on" : "off", ctrl);
    drawTextRow(l, 3, line, bruceConfig.priColor);
    if (l.rows > 5) drawTextRow(l, 5, "Press any button", bruceConfig.secColor);

    vTaskDelay(pdMS_TO_TICKS(300));
    check(AnyKeyPress);
    check(SelPress);
    check(EscPress);
    while (true) {
        if (check(SelPress) || check(EscPress) || check(AnyKeyPress) || check(NextPress) || check(PrevPress)) break;
#ifdef HAS_ENCODER
        if (drainRotarySteps() != 0) break;
#endif
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

//=============================================================================
// Application
//=============================================================================

enum class KarrView { List, Detail };

class KarrScanApp {
public:
    KarrScanApp() {
        // Trigger the C library's one-time time-zone setup now, before any radio is up.
        char warm[24];
        formatTime(nowEpoch(), warm, sizeof(warm));
        initStorage();
    }

    ~KarrScanApp() {
        if (dirty) saveHistory();
        // Free our memory before the Bluetooth stack releases its own, so the
        // stack's memory can merge back into one block for the next user.
        KarrDeviceList().swap(devices);
        if (releaseBle() && !bleMemoryOk()) showBleMemoryReport("BLE memory not recovered");
    }

    void menu() {
        int lastIndex = 0;
        while (!returnToMenu) {
            int action = -1;
            {
                // Scoped so the menu's allocations are released before a scan starts.
                std::vector<Option> opts;
                opts.reserve(5);
                opts.push_back({"Start Scan", [&action]() { action = 0; }});
                opts.push_back({"Scan + GPS", [&action]() { action = 1; }});
                opts.push_back({"History (" + String(devices.size()) + ")", [&action]() { action = 2; }});
                opts.push_back({"Clear History", [&action]() { action = 3; }});
                opts.push_back({"Main Menu", [&action]() { action = 4; }});

                const int idx = loopOptions(opts, MENU_TYPE_SUBMENU, KARR_TITLE, lastIndex);
                if (idx >= 0) lastIndex = idx;
            }

            if (action < 0 || action == 4) break;
            switch (action) {
                case 0: runScanner(false); break;
                case 1: runScanner(true); break;
                case 2: runHistory(); break;
                case 3: clearHistory(); break;
                default: break;
            }
        }
    }

private:
    KarrDeviceList devices;
    FS *fs = nullptr;
    String storageLabel = "none";
    bool dirty = false;
    bool saveErrorShown = false;
    uint32_t seqCounter = 0;

    //-------------------------------------------------------------------------
    // Storage
    //-------------------------------------------------------------------------

    void initStorage() {
        FS *candidate = nullptr;
        if (getFsStorage(candidate) && candidate != nullptr) {
            fs = candidate;
            storageLabel = (fs == &SD) ? "SD" : "LittleFS";
            loadHistory();
        }
    }

    void loadHistory() {
        devices.clear();
        if (fs == nullptr) return;

        if (!fs->exists(KARR_HISTORY_FILE) && fs->exists(KARR_HISTORY_TMP)) {
            fs->rename(KARR_HISTORY_TMP, KARR_HISTORY_FILE);
        }
        if (!fs->exists(KARR_HISTORY_FILE)) return;

        File f = fs->open(KARR_HISTORY_FILE, FILE_READ);
        if (!f) return;

        char line[KARR_CSV_LINE_MAX];
        bool tooLong = false;
        while (devices.size() < KARR_MAX_DEVICES && readLine(f, line, sizeof(line), tooLong)) {
            if (tooLong || line[0] == '\0' || strncmp(line, "mac,", 4) == 0) continue;
            KarrDevice d;
            if (parseCsvDevice(line, d) && findDevice(d.mac) < 0) devices.push_back(d);
        }
        f.close();

        std::sort(devices.begin(), devices.end(), [](const KarrDevice &a, const KarrDevice &b) {
            return a.lastSeen < b.lastSeen;
        });
        seqCounter = 0;
        for (auto &d : devices) d.seq = ++seqCounter;
    }

    bool ensureDir() {
        if (fs->exists(KARR_DIR)) return true;
        return fs->mkdir(KARR_DIR);
    }

    bool writeAll(File &f, const char *buf, size_t len) {
        return f.write(reinterpret_cast<const uint8_t *>(buf), len) == len;
    }

    bool saveHistory() {
        if (fs == nullptr) return false;
        if (!ensureDir()) return reportSaveError();

        File f = fs->open(KARR_HISTORY_TMP, FILE_WRITE);
        if (!f) return reportSaveError();

        const KarrOrder order = buildOrder(false);
        char line[KARR_CSV_LINE_MAX];
        bool ok = true;

        const int headerLen = snprintf(line, sizeof(line), "%s\n", KARR_CSV_HEADER);
        ok = headerLen > 0 && static_cast<size_t>(headerLen) < sizeof(line) &&
             writeAll(f, line, static_cast<size_t>(headerLen));

        for (uint16_t idx : order) {
            if (!ok) break;
            const size_t rowLen = formatCsvDevice(devices[idx], line, sizeof(line));
            if (rowLen == 0) continue;
            ok = writeAll(f, line, rowLen);
        }
        f.close();

        if (!ok) {
            fs->remove(KARR_HISTORY_TMP);
            return reportSaveError();
        }
        if (fs->exists(KARR_HISTORY_FILE) && !fs->remove(KARR_HISTORY_FILE)) return reportSaveError();
        if (!fs->rename(KARR_HISTORY_TMP, KARR_HISTORY_FILE)) return reportSaveError();

        dirty = false;
        saveErrorShown = false;
        return true;
    }

    bool reportSaveError() {
        Serial.println("[KARR] Failed to save history");
        if (!saveErrorShown) {
            saveErrorShown = true;
            displayError("History save failed");
            vTaskDelay(pdMS_TO_TICKS(800));
        }
        return false;
    }

    void clearHistory() {
        bool confirmed = false;
        std::vector<Option> confirm;
        confirm.push_back({"Cancel", []() {}});
        confirm.push_back({"Delete all", [&confirmed]() { confirmed = true; }});
        loopOptions(confirm, MENU_TYPE_SUBMENU, "Clear history?");
        if (!confirmed) return;

        devices.clear();
        devices.shrink_to_fit();
        dirty = false;
        bool ok = true;
        if (fs != nullptr) {
            if (fs->exists(KARR_HISTORY_TMP)) ok = fs->remove(KARR_HISTORY_TMP) && ok;
            if (fs->exists(KARR_HISTORY_FILE)) ok = fs->remove(KARR_HISTORY_FILE) && ok;
        }
        if (ok) displaySuccess("History cleared");
        else displayError("Could not delete file");
        vTaskDelay(pdMS_TO_TICKS(800));
    }

    //-------------------------------------------------------------------------
    // Device table
    //-------------------------------------------------------------------------

    int findDevice(const uint8_t mac[6]) const {
        for (size_t i = 0; i < devices.size(); i++) {
            if (memcmp(devices[i].mac, mac, 6) == 0) return static_cast<int>(i);
        }
        return -1;
    }

    KarrOrder buildOrder(bool liveOnly) const {
        KarrOrder order;
        order.reserve(devices.size());
        for (size_t i = 0; i < devices.size(); i++) {
            if (!liveOnly || devices[i].live) order.push_back(static_cast<uint16_t>(i));
        }
        std::sort(order.begin(), order.end(), [this](uint16_t a, uint16_t b) {
            const KarrDevice &da = devices[a];
            const KarrDevice &db = devices[b];
            if (da.lastSeen != db.lastSeen) return da.lastSeen > db.lastSeen;
            return da.seq > db.seq;
        });
        return order;
    }

    int allocateDevice(const uint8_t mac[6]) {
        if (devices.size() >= KARR_MAX_DEVICES) {
            int victim = -1;
            for (size_t i = 0; i < devices.size(); i++) {
                if (devices[i].live) continue;
                if (victim < 0 || devices[i].lastSeen < devices[victim].lastSeen ||
                    (devices[i].lastSeen == devices[victim].lastSeen && devices[i].seq < devices[victim].seq)) {
                    victim = static_cast<int>(i);
                }
            }
            if (victim < 0) return -1;
            devices.erase(devices.begin() + victim);
        }
        KarrDevice d;
        memset(&d, 0, sizeof(d));
        memcpy(d.mac, mac, 6);
        d.modeIndex = -1;
        d.firstSeen = nowEpoch();
        devices.push_back(d);
        return static_cast<int>(devices.size() - 1);
    }

    void ingest(const KarrRawAdvert &rec, KarrGps *gps) {
        uint8_t mac[6];
        if (!parseMac(rec.address, mac)) return;

        for (uint8_t i = 0; i < rec.mfgCount && i < KARR_MAX_MFG_RECORDS; i++) {
            KarrTelemetry t;
            if (!karrParsePayload(rec.mfg[i], rec.mfgLen[i], t)) continue;

            int idx = findDevice(mac);
            const bool isNew = idx < 0;
            if (isNew) idx = allocateDevice(mac);
            if (idx < 0) return;

            KarrDevice &d = devices[idx];
            sanitizeName(t.name[0] != '\0' ? t.name : rec.name, d.name, sizeof(d.name));
            memcpy(d.vin, t.vin, sizeof(d.vin));
            d.rssi = rec.rssi;
            d.unitTypeIndex = t.unitTypeIndex;
            d.modeIndex = t.modeIndex;
            d.armed = t.armed;
            d.snowMode = t.snowMode;
            d.eliteMode = t.eliteMode;
            d.debugMode = t.debugMode;
            d.encrypted = t.encrypted;
            d.hasBattery = t.hasBattery;
            d.batteryRaw = t.batteryRaw;

            if (t.hasLocation) {
                d.hasLocation = true;
                d.locationFromGps = false;
                d.latitudeE6 = t.latitudeE6;
                d.longitudeE6 = t.longitudeE6;
            } else if (gps != nullptr && gps->hasFix()) {
                d.hasLocation = true;
                d.locationFromGps = true;
                d.latitudeE6 = gps->latitudeE6();
                d.longitudeE6 = gps->longitudeE6();
            }

            d.lastSeen = nowEpoch();
            if (d.firstSeen == 0) d.firstSeen = d.lastSeen;
            d.seq = ++seqCounter;
            const bool wasLive = d.live;
            d.live = true;
            dirty = true;

            if (isNew || !wasLive) {
                char macStr[KARR_ADDR_LEN];
                formatMac(d.mac, macStr, sizeof(macStr));
                Serial.printf(
                    "[KARR] %s %s VIN:%s %s %s RSSI:%d\n",
                    macStr,
                    d.name,
                    d.vin,
                    karrModeName(d.modeIndex),
                    d.armed ? "ARMED" : "DISARMED",
                    d.rssi
                );
            }
        }
    }

    //-------------------------------------------------------------------------
    // Drawing
    //-------------------------------------------------------------------------

    void drawDeviceRow(const KarrLayout &l, int row, const KarrDevice &d, bool selected) {
        RowWriter w(l, row, selected);
        char rssi[8];
        snprintf(rssi, sizeof(rssi), "%d", d.rssi);
        const int rssiW = 5;
        const int nameW = std::max(1, std::min(14, l.cols - rssiW));
        w.put(d.name[0] != '\0' ? d.name : "?", nameW, bruceConfig.priColor);

        const int stateFull = 9, stateShort = 4, battW = 7;
        int left = w.remaining() - rssiW;
        if (left >= stateFull + battW) {
            w.put(d.armed ? "ARMED" : "DISARMED", stateFull, d.armed ? bruceConfig.priColor : bruceConfig.secColor);
            left -= stateFull;
        } else if (left >= stateShort) {
            w.put(d.armed ? "ARM" : "DIS", stateShort, d.armed ? bruceConfig.priColor : bruceConfig.secColor);
            left -= stateShort;
        }
        if (left >= battW) {
            char batt[12];
            formatBattery(d, batt, sizeof(batt));
            w.put(batt, battW, batteryLow(d) ? TFT_RED : (d.hasBattery ? bruceConfig.priColor : bruceConfig.secColor));
            left -= battW;
        }
        if (left > 0) w.put("", left, bruceConfig.priColor);
        w.put(rssi, rssiW, bruceConfig.secColor, true);
        w.finish();
    }

    void drawList(
        const KarrLayout &l, const KarrOrder &order, int selected, int &top, const char *header,
        const char *headerRight, const char *emptyText
    ) {
        {
            RowWriter w(l, 0, false);
            const int rightW = static_cast<int>(strlen(headerRight));
            const int leftW = std::max(0, l.cols - rightW);
            w.put(header, leftW, bruceConfig.priColor);
            w.put(headerRight, rightW, bruceConfig.secColor, true);
            w.finish();
        }

        const int listRows = std::max(1, l.rows - 1);
        const int count = static_cast<int>(order.size());
        if (selected < top) top = selected;
        if (selected >= top + listRows) top = selected - listRows + 1;
        if (top > std::max(0, count - listRows)) top = std::max(0, count - listRows);
        if (top < 0) top = 0;

        for (int r = 0; r < listRows; r++) {
            const int i = top + r;
            if (count == 0 && r == 0) {
                drawTextRow(l, 1, emptyText, bruceConfig.secColor);
            } else if (i < count) {
                drawDeviceRow(l, r + 1, devices[order[i]], i == selected);
            } else {
                drawTextRow(l, r + 1, "", bruceConfig.priColor);
            }
        }
    }

    void addLine(std::vector<String> &lines, std::vector<uint16_t> &colors, const String &s, uint16_t color) {
        lines.push_back(s);
        colors.push_back(color);
    }

    void addPair(
        std::vector<String> &lines, std::vector<uint16_t> &colors, int cols, const String &a, const String &b,
        uint16_t color
    ) {
        if (static_cast<int>(a.length() + 2 + b.length()) <= cols) {
            addLine(lines, colors, a + "  " + b, color);
        } else {
            addLine(lines, colors, a, color);
            addLine(lines, colors, b, color);
        }
    }

    void drawDetail(const KarrLayout &l, const KarrDevice &d, int &scroll) {
        std::vector<String> lines;
        std::vector<uint16_t> colors;
        lines.reserve(14);
        colors.reserve(14);
        char buf[48], buf2[48];

        addPair(
            lines,
            colors,
            l.cols,
            String(d.name[0] != '\0' ? d.name : "?"),
            d.armed ? "[ARMED]" : "[DISARMED]",
            bruceConfig.priColor
        );
        formatMac(d.mac, buf, sizeof(buf));
        addLine(lines, colors, String("MAC ") + buf, bruceConfig.priColor);
        addPair(
            lines,
            colors,
            l.cols,
            String("VIN ") + d.vin,
            String("UNIT ") + String(static_cast<int>(d.unitTypeIndex)),
            bruceConfig.priColor
        );
        addLine(lines, colors, String("MODE ") + karrModeName(d.modeIndex), bruceConfig.priColor);
        formatBattery(d, buf, sizeof(buf));
        addPair(
            lines,
            colors,
            l.cols,
            String("BATT ") + buf,
            String("RSSI ") + String(static_cast<int>(d.rssi)) + " dBm",
            batteryLow(d) ? TFT_RED : bruceConfig.priColor
        );
        addPair(
            lines,
            colors,
            l.cols,
            String("SNOW ") + (d.snowMode ? "ON" : "OFF"),
            String("ELITE ") + (d.eliteMode ? "ON" : "OFF"),
            bruceConfig.priColor
        );
        addPair(
            lines,
            colors,
            l.cols,
            String("ENCRYPTED ") + (d.encrypted ? "YES" : "NO"),
            String("DEBUG ") + (d.debugMode ? "YES" : "NO"),
            bruceConfig.priColor
        );
        if (d.hasLocation) {
            formatCoordE6(d.latitudeE6, 4, buf, sizeof(buf));
            formatCoordE6(d.longitudeE6, 4, buf2, sizeof(buf2));
            addPair(
                lines,
                colors,
                l.cols,
                String("LOC ") + buf + "," + buf2,
                d.locationFromGps ? "(GPS)" : "(UNIT)",
                bruceConfig.priColor
            );
        } else {
            addLine(lines, colors, "LOC unknown", bruceConfig.secColor);
        }
        formatTime(d.firstSeen, buf, sizeof(buf));
        addLine(lines, colors, String("FIRST ") + buf, bruceConfig.secColor);
        formatTime(d.lastSeen, buf, sizeof(buf));
        addLine(lines, colors, String("LAST  ") + buf, bruceConfig.secColor);

        const int count = static_cast<int>(lines.size());
        const int maxScroll = std::max(0, count - l.rows);
        if (scroll > maxScroll) scroll = maxScroll;
        if (scroll < 0) scroll = 0;

        for (int r = 0; r < l.rows; r++) {
            const int i = scroll + r;
            RowWriter w(l, r, false);
            const bool showUp = (r == 0 && scroll > 0);
            const bool showDown = (r == l.rows - 1 && scroll < maxScroll);
            const int textW = (showUp || showDown) ? l.cols - 1 : l.cols;
            if (i < count) w.put(lines[i].c_str(), textW, colors[i]);
            else w.put("", textW, bruceConfig.priColor);
            if (showUp) w.put("^", 1, bruceConfig.secColor);
            else if (showDown) w.put("v", 1, bruceConfig.secColor);
            w.finish();
        }
    }

    //-------------------------------------------------------------------------
    // Screens
    //-------------------------------------------------------------------------

    struct ListState {
        KarrView view = KarrView::List;
        uint8_t selectedMac[6] = {0};
        bool hasSelection = false;
        int top = 0;
        int detailScroll = 0;
        bool fullRedraw = true;
    };

    int resolveSelection(ListState &st, const KarrOrder &order) {
        if (order.empty()) {
            st.hasSelection = false;
            return 0;
        }
        if (st.hasSelection) {
            for (size_t i = 0; i < order.size(); i++) {
                if (memcmp(devices[order[i]].mac, st.selectedMac, 6) == 0) return static_cast<int>(i);
            }
        }
        memcpy(st.selectedMac, devices[order[0]].mac, 6);
        st.hasSelection = true;
        return 0;
    }

    // Applies input to the list/detail state. Returns false when the screen should close.
    bool handleInput(ListState &st, const KarrOrder &order) {
        const KarrInput in = readInput();
        if (in.needsRedraw) st.fullRedraw = true;

        if (st.view == KarrView::Detail) {
            if (in.back || in.select) {
                st.view = KarrView::List;
                st.fullRedraw = true;
            } else if (in.move != 0) {
                st.detailScroll += in.move;
                st.fullRedraw = true;
            }
            return true;
        }

        if (in.back) return false;
        if (order.empty()) return true;

        int sel = resolveSelection(st, order);
        if (in.move != 0) {
            const int n = static_cast<int>(order.size());
            sel = ((sel + in.move) % n + n) % n;
            memcpy(st.selectedMac, devices[order[sel]].mac, 6);
            st.fullRedraw = true;
        }
        if (in.select) {
            st.view = KarrView::Detail;
            st.detailScroll = 0;
            st.fullRedraw = true;
        }
        return true;
    }

    void render(
        ListState &st, const KarrOrder &order, const char *header, const char *headerRight,
        const char *emptyText, bool clearScreen
    ) {
        const KarrLayout l = computeLayout();
        if (clearScreen) drawMainBorderWithTitle(KARR_TITLE);

        if (st.view == KarrView::Detail) {
            const int sel = resolveSelection(st, order);
            if (order.empty()) {
                st.view = KarrView::List;
            } else {
                drawDetail(l, devices[order[sel]], st.detailScroll);
                return;
            }
        }
        const int sel = resolveSelection(st, order);
        drawList(l, order, sel, st.top, header, headerRight, emptyText);
    }

    // Bluetooth is started once and then kept running (idle between scans) for as
    // long as the KARR menu is open; it is shut down only when the menu closes.
    // Restarting the stack needs one large contiguous block of internal RAM, and
    // after a shutdown the ESP-IDF controller does not always hand its memory back
    // in one piece, so stop/start of a scan must not cycle the stack.
    bool bleOwned = false; // we brought the stack up and must shut it down

    // Shuts the stack down through Bruce's normal path, then verifies that the
    // NimBLE host and the radio controller really are off. If either is still
    // running it is shut down here, otherwise its memory would stay allocated and
    // every later Bluetooth start would fail until a reboot.
    static void releaseBleStack() {
        stopBLEStack();
        if (NimBLEDevice::isInitialized()) {
            Serial.println("[KARR] NimBLE still running after stop, retrying deinit");
            NimBLEDevice::deinit(false);
        }
        if (NimBLEDevice::isInitialized()) {
            Serial.println("[KARR] NimBLE deinit failed");
            return;
        }
        NimBLEDevice::deinit(true);
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
            Serial.println("[KARR] Radio controller still enabled, disabling");
            esp_bt_controller_disable();
        }
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
            Serial.println("[KARR] Radio controller still initialized, deinitializing");
            esp_bt_controller_deinit();
        }
        // Give the idle task time to free the stacks of the deleted Bluetooth tasks.
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Frees the RAM copy of the history while the controller allocates its
    // buffers. Only done when everything is safely on storage.
    bool parkHistory() {
        if (fs == nullptr) return false;
        if (dirty && !saveHistory()) return false;
        KarrDeviceList().swap(devices);
        return true;
    }

    bool ensureBle() {
        if (NimBLEDevice::isInitialized()) {
            pBLEScan = NimBLEDevice::getScan();
            return pBLEScan != nullptr;
        }

        drawMainBorderWithTitle(KARR_TITLE);
        displayTextLine("Starting BLE...");

        const bool parked = parkHistory();
        logDmaBlock("before BLE start");
        bool ok = ble_scan_setup() && pBLEScan != nullptr;
        if (ok) {
            bleOwned = true;
            logDmaBlock("BLE started");
        } else {
            logDmaBlock("BLE start failed");
            releaseBleStack();
            showBleMemoryReport("Bluetooth could not start");
        }
        if (parked) loadHistory();
        return ok;
    }

    void stopScan() {
        destroyAdvertQueue();
        if (pBLEScan != nullptr && NimBLEDevice::isInitialized()) {
            pBLEScan->stop();
            pBLEScan->setScanCallbacks(nullptr, false);
            pBLEScan->setMaxResults(0xFF);
            pBLEScan->clearResults();
        }
    }

    bool startScan() {
        if (!ensureBle()) return false;
        if (!createAdvertQueue()) {
            displayError("Out of memory", true);
            return false;
        }
        pBLEScan->stop();
        pBLEScan->clearResults();
        pBLEScan->setScanCallbacks(&g_scanCallbacks, true);
        pBLEScan->setMaxResults(0);
        pBLEScan->setActiveScan(true);
        pBLEScan->setInterval(SCAN_INT);
        pBLEScan->setWindow(SCAN_WINDOW);
        if (!pBLEScan->start(0, false, true)) {
            stopScan();
            displayError("BLE scan failed to start", true);
            return false;
        }
        return true;
    }

    // Returns true when this call shut the Bluetooth stack down.
    bool releaseBle() {
        stopScan();
        if (!bleOwned) return false;
        releaseBleStack();
        bleOwned = false;
        logDmaBlock("after BLE stop");
        return true;
    }

    void runScanner(bool useGps) {
        returnToMenu = false;

        std::unique_ptr<KarrGps> gps;
        if (useGps) {
            drawMainBorderWithTitle(KARR_TITLE);
            gps.reset(new (std::nothrow) KarrGps());
            if (!gps || !gps->begin()) gps.reset();
        }

        if (!startScan()) return;

        for (auto &d : devices) d.live = false;

        ListState st;
        KarrOrder order;
        bool orderDirty = true;
        uint32_t lastDraw = 0;
        uint32_t lastSave = millis();
        uint8_t spin = 0;
        static const char spinner[] = {'|', '/', '-', '\\'};

        while (!returnToMenu) {
            if (gps) gps->poll();

            KarrRawAdvert rec;
            for (size_t i = 0; i < KARR_MAX_DRAIN_PER_LOOP && g_advQueue != nullptr &&
                               xQueueReceive(g_advQueue, &rec, 0) == pdTRUE;
                 i++) {
                ingest(rec, gps.get());
                orderDirty = true;
            }

            if (dirty && millis() - lastSave >= KARR_SAVE_INTERVAL_MS) {
                if (!saveHistory()) st.fullRedraw = true;
                lastSave = millis();
            }

            if (orderDirty) {
                order = buildOrder(true);
                orderDirty = false;
            }
            if (!handleInput(st, order)) break;

            const uint32_t now = millis();
            if (st.fullRedraw || now - lastDraw >= KARR_REDRAW_INTERVAL_MS) {
                const bool clear = st.fullRedraw;
                st.fullRedraw = false;
                lastDraw = now;
                spin = static_cast<uint8_t>((spin + 1) & 3);

                char header[48];
                const unsigned n = static_cast<unsigned>(order.size());
                snprintf(header, sizeof(header), "%c %u UNIT%s", spinner[spin], n, n == 1 ? "" : "S");
                char right[24];
                const char *gpsTag = gps ? (gps->hasFix() ? "GPS " : "GPS? ") : "";
                if (order.empty()) snprintf(right, sizeof(right), "%s-- dBm", gpsTag);
                else snprintf(right, sizeof(right), "%s%d dBm", gpsTag, devices[order[0]].rssi);

                render(st, order, header, right, "Listening for KARR units...", clear);
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        KarrOrder().swap(order);
        stopScan();
        gps.reset();
        for (auto &d : devices) d.live = false;
        if (dirty) saveHistory();
        returnToMenu = false;
    }

    void runHistory() {
        returnToMenu = false;
        ListState st;
        const KarrOrder order = buildOrder(false);
        char header[48];
        snprintf(header, sizeof(header), "%u SAVED", static_cast<unsigned>(order.size()));
        String right = "[" + storageLabel + "]";

        while (!returnToMenu) {
            if (!handleInput(st, order)) break;
            if (st.fullRedraw) {
                st.fullRedraw = false;
                render(st, order, header, right.c_str(), "No units saved yet", true);
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        returnToMenu = false;
    }
};

} // namespace

void karrScanMenu() {
    KarrScanApp app;
    app.menu();
}

#endif
