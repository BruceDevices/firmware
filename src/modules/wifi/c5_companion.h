#pragma once

#include <soc/soc_caps.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(LITE_VERSION) && !defined(CONFIG_IDF_TARGET_ESP32C5)
#define BRUCE_HAS_C5_COMPANION 1
#else
#define BRUCE_HAS_C5_COMPANION 0
#endif

#if BRUCE_HAS_C5_COMPANION && defined(SOC_UART_HP_NUM) && (SOC_UART_HP_NUM >= 3)
#define BRUCE_HAS_C5_WARDRIVING 1
#else
#define BRUCE_HAS_C5_WARDRIVING 0
#endif

#if BRUCE_HAS_C5_COMPANION

#include "core/bus_HAL.h"
#include "modules/wifi/c5_companion_parser.h"

// Neutral C5+ UART companion protocol (CC0 1.0) host driver and menu UI.
// Shares bruceConfigPins.uart_bus via Serial1Lease and always tears down through
// C5+STOP -> C5+QUIET -> flush -> QUIET_HIZ wait -> Serial1.end() -> SPI CS restore.

static constexpr uint32_t C5P_UART_BAUD = 115200;
static constexpr size_t C5P_UART_RX_BUF = 16384;
static constexpr uint32_t C5P_PROBE_TIMEOUT_MS = 1200;
static constexpr uint32_t C5P_SCAN_TIMEOUT_MS = 10000;
static constexpr size_t C5P_MAX_SCAN_APS = 128;

enum class C5ScanBand : uint8_t {
    Band5G = 0,
    Band2G = 1,
    DualBand = 2,
};

enum class C5ScanStatus : uint8_t {
    Ok = 0,
    NotOpen,
    Aborted,
    Timeout,
    Busy,
    ProtocolError,
};

struct C5CompanionInfo {
    bool valid = false;
    char protoVer[12] = {0};
    char chip[24] = {0};
    char bands[16] = {0};
    bool supports2g = false;
    bool supports5g = false;
};

using C5ApCallback = void (*)(const C5ApInfo &ap, void *ctx);
using C5CancelCheck = bool (*)(void *ctx);

class C5CompanionSession {
public:
    C5CompanionSession() = default;
    ~C5CompanionSession() { close(); }

    C5CompanionSession(const C5CompanionSession &) = delete;
    C5CompanionSession &operator=(const C5CompanionSession &) = delete;

    // Acquires Serial1 on bruceConfigPins.uart_bus and installs the RAII QUIET_HIZ teardown hook.
    bool open(bool forbidGpsOverlap = false, UartLeaseErr *outErr = nullptr);
    void close();

    bool isOpen() const { return static_cast<bool>(_lease); }
    int8_t rxPin() const { return _lease.rx(); }
    int8_t txPin() const { return _lease.tx(); }
    bool isScanActive() const { return _scanActive; }

    // Handshakes with the companion via C5+HELLO (forcing TSV mode first via C5+JSON 0).
    C5ScanStatus probe(
        C5CompanionInfo &info, uint32_t timeoutMs = C5P_PROBE_TIMEOUT_MS,
        C5CancelCheck cancelCb = nullptr, void *cancelCtx = nullptr
    );

    // Issues C5+SCAN <band> asynchronously so the host can scan 2.4 GHz concurrently.
    bool startScanAsync(C5ScanBand band);

    // Drains and parses @AP / @DONE / @ERR frames for an active scan until completion, timeout,
    // or cancellation (sending C5+STOP on abort).
    C5ScanStatus collectScanResults(
        C5ApCallback apCb, void *apCtx, uint32_t *outReceived = nullptr, uint32_t *outReported = nullptr,
        char *errBuf = nullptr, size_t errCap = 0, uint32_t timeoutMs = C5P_SCAN_TIMEOUT_MS,
        C5CancelCheck cancelCb = nullptr, void *cancelCtx = nullptr
    );

    // Convenience synchronous wrapper around startScanAsync() + collectScanResults().
    C5ScanStatus scan(
        C5ScanBand band, C5ApCallback apCb, void *apCtx, uint32_t *outReceived = nullptr,
        uint32_t *outReported = nullptr, char *errBuf = nullptr, size_t errCap = 0,
        uint32_t timeoutMs = C5P_SCAN_TIMEOUT_MS, C5CancelCheck cancelCb = nullptr,
        void *cancelCtx = nullptr
    );

    void sendStop();

private:
    void drainRx();

    Serial1Lease _lease;
    C5LineAccumulator _acc;
    bool _scanActive = false;
    uint32_t _scanStartMs = 0;
};

const char *c5ScanStatusToStr(C5ScanStatus status);
void c5_companion_menu();

#endif // BRUCE_HAS_C5_COMPANION
