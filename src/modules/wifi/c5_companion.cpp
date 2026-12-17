#include "c5_companion.h"

#if BRUCE_HAS_C5_COMPANION

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/scrollableTextArea.h"
#include "core/settings.h"
#include "core/utils.h"
#include <HardwareSerial.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <globals.h>
#include <vector>

namespace {

static constexpr uint32_t C5P_QUIET_IDLE_WAIT_MS = 60;
static constexpr uint32_t C5P_QUIET_ACTIVE_IDLE_MS = 120;
static constexpr uint32_t C5P_QUIET_ACTIVE_MAX_WAIT_MS = 2500;
static constexpr uint32_t C5P_QUIET_HIZ_SETTLE_MS = 20;
static constexpr uint32_t C5P_POLL_SLICE_MS = 10;

// Invoked automatically by Serial1Lease::release() right before Serial1.end() and SPI CS restore.
// Guarantees the companion aborts any in-flight scan and releases its UART TX line back to Hi-Z
// before the host reclaims shared SPI chip-select pins (never touching NRF24_bus.io0 / GPIO4).
static void c5CompanionPreEndHook(HardwareSerial &serial) {
    serial.print("C5+STOP\nC5+QUIET\n");
    serial.flush();

    C5LineAccumulator acc;
    C5ParsedLine parsed;
    bool quietAcked = false;
    bool sawAnyByte = false;
    bool resentQuietAfterDone = false;
    const uint32_t startMs = millis();
    uint32_t lastByteMs = startMs;

    while (true) {
        while (serial.available() > 0) {
            const int b = serial.read();
            if (b < 0) break;
            sawAnyByte = true;
            lastByteMs = millis();
            if (acc.feedByte(static_cast<char>(b), parsed)) {
                if (parsed.type == C5LineType::AckOk && std::strcmp(parsed.ackCmd, "QUIET") == 0) {
                    quietAcked = true;
                    break;
                }
                if (parsed.type == C5LineType::ScanDone && !resentQuietAfterDone) {
                    // Companion finished synchronous @AP/@DONE burst; re-issue C5+QUIET in case
                    // earlier command was dropped while its UART RX ring was busy.
                    serial.print("C5+QUIET\n");
                    serial.flush();
                    resentQuietAfterDone = true;
                    lastByteMs = millis();
                }
            }
        }
        if (quietAcked) break;
        const uint32_t now = millis();
        const uint32_t elapsed = (uint32_t)(now - startMs);
        if (!sawAnyByte) {
            if (elapsed >= C5P_QUIET_IDLE_WAIT_MS) break;
        } else {
            if (elapsed >= C5P_QUIET_ACTIVE_MAX_WAIT_MS) break;
            if ((uint32_t)(now - lastByteMs) >= C5P_QUIET_ACTIVE_IDLE_MS) break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    // Give the companion UART TX shift register time to flush and switch to INPUT (QUIET_HIZ).
    if (quietAcked || sawAnyByte) {
        vTaskDelay(pdMS_TO_TICKS(C5P_QUIET_HIZ_SETTLE_MS));
        while (serial.available() > 0) { (void)serial.read(); }
    }
}

static const char *bandCommand(C5ScanBand band) {
    switch (band) {
        case C5ScanBand::Band5G: return "C5+SCAN 5G\n";
        case C5ScanBand::Band2G: return "C5+SCAN 2G\n";
        case C5ScanBand::DualBand:
        default: return "C5+SCAN ALL\n";
    }
}

static const char *bandTitle(C5ScanBand band) {
    switch (band) {
        case C5ScanBand::Band5G: return "C5+ 5 GHz";
        case C5ScanBand::Band2G: return "C5+ 2.4 GHz";
        case C5ScanBand::DualBand:
        default: return "C5+ Dual-Band";
    }
}

static void copyBounded(char *dst, size_t dstCap, const char *src) {
    if (!dst || dstCap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::strncpy(dst, src, dstCap - 1);
    dst[dstCap - 1] = '\0';
}

static bool uiCancelCheck(void *ctx) {
    (void)ctx;
    return check(EscPress) || returnToMenu;
}

struct ScanUiCollector {
    std::vector<C5ApInfo> aps;
    uint32_t totalSeen = 0;
    uint32_t lastDrawMs = 0;
};

static void onUiApFound(const C5ApInfo &ap, void *ctx) {
    auto *collector = static_cast<ScanUiCollector *>(ctx);
    if (!collector) return;
    collector->totalSeen++;

    // Deduplicate by 48-bit BSSID key, keeping the strongest RSSI reading.
    for (C5ApInfo &existing : collector->aps) {
        if (existing.bssidKey == ap.bssidKey) {
            if (ap.rssi > existing.rssi) existing = ap;
            return;
        }
    }

    if (collector->aps.size() < C5P_MAX_SCAN_APS) {
        collector->aps.push_back(ap);
    } else {
        auto weakest = std::min_element(
            collector->aps.begin(),
            collector->aps.end(),
            [](const C5ApInfo &a, const C5ApInfo &b) { return a.rssi < b.rssi; }
        );
        if (weakest != collector->aps.end() && ap.rssi > weakest->rssi) { *weakest = ap; }
    }

    const uint32_t now = millis();
    if ((uint32_t)(now - collector->lastDrawMs) >= 200) {
        collector->lastDrawMs = now;
        char msg[40];
        std::snprintf(msg, sizeof(msg), "Found %u APs (ESC=stop)", (unsigned)collector->aps.size());
        displayTextLine(msg);
    }
}

static void showApDetail(const C5ApInfo &ap) {
    ScrollableTextArea area("C5+ AP Detail");
    char line[96];

    std::snprintf(line, sizeof(line), "SSID: %s", ap.ssid[0] ? ap.ssid : "<hidden>");
    area.addLine(line);
    std::snprintf(line, sizeof(line), "BSSID: %s", ap.bssid);
    area.addLine(line);
    std::snprintf(
        line,
        sizeof(line),
        "Band: %s",
        (ap.channel >= 32) ? "5 GHz" : "2.4 GHz"
    );
    area.addLine(line);
    std::snprintf(line, sizeof(line), "Channel: %ld (%ld MHz)", (long)ap.channel, (long)ap.freqMhz);
    area.addLine(line);
    std::snprintf(line, sizeof(line), "RSSI: %ld dBm", (long)ap.rssi);
    area.addLine(line);
    std::snprintf(line, sizeof(line), "Auth: %s (%s)", ap.enc, c5EncToWigleAuth(ap.enc));
    area.addLine(line);
    area.addLine("Press SEL/ESC to return");
    area.draw(true);

    while (check(SelPress) || check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(10)); }
    while (!returnToMenu) {
        if (check(UpPress) || check(PrevPress)) {
            area.scrollUp();
            area.draw();
        }
        if (check(DownPress) || check(NextPress)) {
            area.scrollDown();
            area.draw();
        }
        if (check(SelPress) || check(EscPress)) break;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

static void runC5ProbeUi() {
    drawMainBorderWithTitle("C5+ Probe");
    BruceConfigPins::UARTPins pins = bruceConfigPins.uart_bus;
    char status[48];
    std::snprintf(status, sizeof(status), "Probing RX:%d TX:%d...", (int)pins.rx, (int)pins.tx);
    displayTextLine(status);

    C5CompanionInfo info;
    UartLeaseErr leaseErr = UartLeaseErr::Ok;
    C5ScanStatus st = C5ScanStatus::NotOpen;
    {
        C5CompanionSession session;
        if (!session.open(false, &leaseErr)) {
            displayError(uartLeaseErrToStr(leaseErr), true);
            return;
        }
        st = session.probe(info, C5P_PROBE_TIMEOUT_MS, uiCancelCheck, nullptr);
        // RAII destructor sends C5+STOP/C5+QUIET and restores SPI pins before showing results.
    }

    if (st == C5ScanStatus::Aborted) return;
    if (st != C5ScanStatus::Ok || !info.valid) {
        char err[64];
        std::snprintf(
            err,
            sizeof(err),
            "No C5+ reply (RX:%d TX:%d)",
            (int)pins.rx,
            (int)pins.tx
        );
        displayError(err, true);
        return;
    }

    ScrollableTextArea area("C5+ Companion");
    char line[64];
    std::snprintf(line, sizeof(line), "Status: Ready");
    area.addLine(line);
    std::snprintf(line, sizeof(line), "Protocol: C5+ v%s", info.protoVer);
    area.addLine(line);
    std::snprintf(line, sizeof(line), "Chip: %s", info.chip);
    area.addLine(line);
    std::snprintf(line, sizeof(line), "Bands: %s", info.bands);
    area.addLine(line);
    std::snprintf(
        line,
        sizeof(line),
        "UART: %lu RX:%d TX:%d",
        (unsigned long)C5P_UART_BAUD,
        (int)pins.rx,
        (int)pins.tx
    );
    area.addLine(line);
    area.addLine("Press SEL/ESC to return");
    area.draw(true);

    while (check(SelPress) || check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(10)); }
    while (!returnToMenu) {
        if (check(UpPress) || check(PrevPress)) {
            area.scrollUp();
            area.draw();
        }
        if (check(DownPress) || check(NextPress)) {
            area.scrollDown();
            area.draw();
        }
        if (check(SelPress) || check(EscPress)) break;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

static void runC5ScanUi(C5ScanBand band) {
    bool rescan = true;
    while (rescan && !returnToMenu) {
        rescan = false;
        drawMainBorderWithTitle(bandTitle(band));
        BruceConfigPins::UARTPins pins = bruceConfigPins.uart_bus;
        char status[56];
        std::snprintf(status, sizeof(status), "Scanning %s (ESC=stop)...", bandTitle(band));
        displayTextLine(status);

        ScanUiCollector collector;
        collector.aps.reserve(32);
        C5CompanionInfo info;
        UartLeaseErr leaseErr = UartLeaseErr::Ok;
        C5ScanStatus probeSt = C5ScanStatus::NotOpen;
        C5ScanStatus scanSt = C5ScanStatus::NotOpen;
        char errDetail[64] = {0};

        {
            C5CompanionSession session;
            if (!session.open(false, &leaseErr)) {
                displayError(uartLeaseErrToStr(leaseErr), true);
                return;
            }

            probeSt = session.probe(info, C5P_PROBE_TIMEOUT_MS, uiCancelCheck, nullptr);
            if (probeSt == C5ScanStatus::Ok) {
                if (band == C5ScanBand::Band5G && !info.supports5g) {
                    copyBounded(errDetail, sizeof(errDetail), "5 GHz unsupported");
                    scanSt = C5ScanStatus::ProtocolError;
                } else {
                    scanSt = session.scan(
                        band,
                        onUiApFound,
                        &collector,
                        nullptr,
                        nullptr,
                        errDetail,
                        sizeof(errDetail),
                        C5P_SCAN_TIMEOUT_MS,
                        uiCancelCheck,
                        nullptr
                    );
                }
            }
            // Close session (QUIET_HIZ + SPI CS restore) immediately once scan finishes.
        }

        if (probeSt == C5ScanStatus::Aborted || scanSt == C5ScanStatus::Aborted) return;
        if (probeSt != C5ScanStatus::Ok) {
            char err[64];
            std::snprintf(
                err,
                sizeof(err),
                "No C5+ reply (RX:%d TX:%d)",
                (int)pins.rx,
                (int)pins.tx
            );
            displayError(err, true);
            return;
        }
        if (scanSt != C5ScanStatus::Ok) {
            char err[80];
            if (errDetail[0] != '\0') {
                std::snprintf(err, sizeof(err), "C5+ error: %s", errDetail);
            } else {
                std::snprintf(err, sizeof(err), "C5+ scan: %s", c5ScanStatusToStr(scanSt));
            }
            displayError(err, true);
            return;
        }

        std::sort(
            collector.aps.begin(),
            collector.aps.end(),
            [](const C5ApInfo &a, const C5ApInfo &b) { return a.rssi > b.rssi; }
        );

        char title[40];
        std::snprintf(title, sizeof(title), "%s (%u)", bandTitle(band), (unsigned)collector.aps.size());

        bool stayInList = true;
        int lastIdx = 0;
        while (stayInList && !returnToMenu) {
            std::vector<Option> apOpts;
            apOpts.reserve(collector.aps.size() + 2);

            for (size_t i = 0; i < collector.aps.size(); i++) {
                const C5ApInfo &ap = collector.aps[i];
                char label[64];
                const char *bandTag = (ap.channel >= 32) ? "5G" : "2G";
                const char *ssidText = ap.ssid[0] ? ap.ssid : "<hidden>";
                if (band == C5ScanBand::DualBand) {
                    std::snprintf(
                        label,
                        sizeof(label),
                        "[%s] %ld CH%ld %s",
                        bandTag,
                        (long)ap.rssi,
                        (long)ap.channel,
                        ssidText
                    );
                } else {
                    std::snprintf(
                        label,
                        sizeof(label),
                        "CH%ld %ld %s",
                        (long)ap.channel,
                        (long)ap.rssi,
                        ssidText
                    );
                }
                apOpts.push_back({label, [&collector, i]() { showApDetail(collector.aps[i]); }});
            }

            if (collector.aps.empty()) {
                apOpts.push_back({"No networks found", []() {}});
            }
            apOpts.push_back({"Rescan", [&]() {
                                  rescan = true;
                                  stayInList = false;
                              }});
            apOpts.push_back({"Back", [&]() { stayInList = false; }});

            int chosen = loopOptions(apOpts, MENU_TYPE_SUBMENU, title, lastIdx);
            if (chosen < 0 || returnToMenu) break;
            lastIdx = chosen;
        }
    }
}

} // namespace

const char *c5ScanStatusToStr(C5ScanStatus status) {
    switch (status) {
        case C5ScanStatus::Ok: return "OK";
        case C5ScanStatus::NotOpen: return "UART not open";
        case C5ScanStatus::Aborted: return "Aborted";
        case C5ScanStatus::Timeout: return "Timeout";
        case C5ScanStatus::Busy: return "Companion busy";
        case C5ScanStatus::ProtocolError: return "Protocol error";
        default: return "Unknown error";
    }
}

bool C5CompanionSession::open(bool forbidGpsOverlap, UartLeaseErr *outErr) {
    close();
    BruceConfigPins::UARTPins pins = bruceConfigPins.uart_bus;
    _lease = acquireSerial1Lease(
        C5P_UART_BAUD, pins.rx, pins.tx, C5P_UART_RX_BUF, forbidGpsOverlap, outErr
    );
    if (!_lease) return false;

    _lease.setPreEndHook(c5CompanionPreEndHook);
    _acc.reset();
    _scanActive = false;
    _scanStartMs = 0;
    drainRx();
    return true;
}

void C5CompanionSession::close() {
    _scanActive = false;
    _scanStartMs = 0;
    _acc.reset();
    _lease.release();
}

void C5CompanionSession::drainRx() {
    HardwareSerial *ser = _lease.serial();
    if (!ser) return;
    while (ser->available() > 0) { (void)ser->read(); }
}

void C5CompanionSession::sendStop() {
    HardwareSerial *ser = _lease.serial();
    if (!ser) return;
    ser->print("C5+STOP\n");
    ser->flush();
    _scanActive = false;
}

C5ScanStatus C5CompanionSession::probe(
    C5CompanionInfo &info, uint32_t timeoutMs, C5CancelCheck cancelCb, void *cancelCtx
) {
    info = C5CompanionInfo{};
    HardwareSerial *ser = _lease.serial();
    if (!ser) return C5ScanStatus::NotOpen;

    drainRx();
    _acc.reset();
    // Ensure TSV output mode first in case a previous host switched the companion to JSON mode.
    ser->print("C5+JSON 0\nC5+HELLO\n");
    ser->flush();

    C5ParsedLine parsed;
    const uint32_t startMs = millis();
    const uint32_t retryAtMs = (timeoutMs >= 400) ? (timeoutMs / 2) : timeoutMs;
    bool retried = false;

    while ((uint32_t)(millis() - startMs) < timeoutMs) {
        if (cancelCb && cancelCb(cancelCtx)) {
            sendStop();
            return C5ScanStatus::Aborted;
        }

        while (ser->available() > 0) {
            const int b = ser->read();
            if (b < 0) break;
            if (_acc.feedByte(static_cast<char>(b), parsed)) {
                if (parsed.type == C5LineType::HelloOk) {
                    info.valid = true;
                    copyBounded(info.protoVer, sizeof(info.protoVer), parsed.protoVer);
                    copyBounded(info.chip, sizeof(info.chip), parsed.chip);
                    copyBounded(info.bands, sizeof(info.bands), parsed.bands);
                    info.supports2g = parsed.supports2g;
                    info.supports5g = parsed.supports5g;
                    return C5ScanStatus::Ok;
                }
            }
        }

        if (!retried && (uint32_t)(millis() - startMs) >= retryAtMs) {
            retried = true;
            ser->print("C5+JSON 0\nC5+HELLO\n");
            ser->flush();
        }
        vTaskDelay(pdMS_TO_TICKS(C5P_POLL_SLICE_MS));
    }

    return C5ScanStatus::Timeout;
}

bool C5CompanionSession::startScanAsync(C5ScanBand band) {
    HardwareSerial *ser = _lease.serial();
    if (!ser) return false;

    drainRx();
    _acc.reset();
    ser->print(bandCommand(band));
    ser->flush();
    _scanActive = true;
    _scanStartMs = millis();
    return true;
}

C5ScanStatus C5CompanionSession::collectScanResults(
    C5ApCallback apCb, void *apCtx, uint32_t *outReceived, uint32_t *outReported, char *errBuf,
    size_t errCap, uint32_t timeoutMs, C5CancelCheck cancelCb, void *cancelCtx
) {
    if (outReceived) *outReceived = 0;
    if (outReported) *outReported = 0;
    if (errBuf && errCap > 0) errBuf[0] = '\0';

    HardwareSerial *ser = _lease.serial();
    if (!ser || !_scanActive) return C5ScanStatus::NotOpen;

    C5ParsedLine parsed;
    uint32_t received = 0;

    while (true) {
        if (cancelCb && cancelCb(cancelCtx)) {
            sendStop();
            if (outReceived) *outReceived = received;
            return C5ScanStatus::Aborted;
        }

        while (ser->available() > 0) {
            const int b = ser->read();
            if (b < 0) break;
            if (!_acc.feedByte(static_cast<char>(b), parsed)) continue;

            if (parsed.type == C5LineType::ApRecord) {
                received++;
                if (apCb) apCb(parsed.ap, apCtx);
            } else if (parsed.type == C5LineType::ScanDone) {
                _scanActive = false;
                if (outReceived) *outReceived = received;
                if (outReported) *outReported = parsed.doneCount;
                return C5ScanStatus::Ok;
            } else if (parsed.type == C5LineType::Error) {
                _scanActive = false;
                if (outReceived) *outReceived = received;
                if (errBuf && errCap > 0) {
                    if (parsed.errDetail[0] != '\0') {
                        std::snprintf(errBuf, errCap, "%s %s", parsed.errCode, parsed.errDetail);
                    } else {
                        copyBounded(errBuf, errCap, parsed.errCode);
                    }
                }
                if (std::strcmp(parsed.errCode, "BUSY") == 0) return C5ScanStatus::Busy;
                return C5ScanStatus::ProtocolError;
            }
        }

        if ((uint32_t)(millis() - _scanStartMs) >= timeoutMs) {
            sendStop();
            if (outReceived) *outReceived = received;
            return C5ScanStatus::Timeout;
        }

        vTaskDelay(pdMS_TO_TICKS(C5P_POLL_SLICE_MS));
    }
}

C5ScanStatus C5CompanionSession::scan(
    C5ScanBand band, C5ApCallback apCb, void *apCtx, uint32_t *outReceived, uint32_t *outReported,
    char *errBuf, size_t errCap, uint32_t timeoutMs, C5CancelCheck cancelCb, void *cancelCtx
) {
    if (!startScanAsync(band)) return C5ScanStatus::NotOpen;
    return collectScanResults(
        apCb, apCtx, outReceived, outReported, errBuf, errCap, timeoutMs, cancelCb, cancelCtx
    );
}

void c5_companion_menu() {
    bool stay = true;
    int lastIdx = 0;
    while (stay && !returnToMenu) {
        BruceConfigPins::UARTPins pins = bruceConfigPins.uart_bus;
        char pinLabel[32];
        std::snprintf(pinLabel, sizeof(pinLabel), "UART Pins (%d/%d)", (int)pins.rx, (int)pins.tx);

        std::vector<Option> menuOpts = {
            {"Scan 5 GHz",      []() { runC5ScanUi(C5ScanBand::Band5G); }           },
            {"Scan Dual-Band",  []() { runC5ScanUi(C5ScanBand::DualBand); }         },
            {"Probe Companion", []() { runC5ProbeUi(); }                            },
            {pinLabel,          []() { setUARTPinsMenu(bruceConfigPins.uart_bus); } },
            {"Back",            [&]() { stay = false; }                             },
        };

        int chosen = loopOptions(menuOpts, MENU_TYPE_SUBMENU, "C5+ Companion", lastIdx);
        if (chosen < 0 || returnToMenu) break;
        lastIdx = chosen;
    }
}

#endif // BRUCE_HAS_C5_COMPANION
