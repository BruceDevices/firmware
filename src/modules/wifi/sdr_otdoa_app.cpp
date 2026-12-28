/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <Arduino.h>
#include "core/iq_record_gate.h"
#include "sdr_otdoa_app.h"

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <math.h>
#include <stdlib.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/settings.h"
#include "core/utils.h"
#include "sdr_hal.h"

extern "C" {
#include "sdr_otdoa/nootdoa.h"
}

namespace {
constexpr unsigned BURST_WORDS = 16380;
constexpr unsigned MAX_TRIES = 12;
constexpr uint64_t CYC_PER_MS = 240000;
constexpr uint64_t HALF_FRAME_CYC = 5 * CYC_PER_MS;
constexpr int64_t SCAN_BUDGET_US = 35000000;

struct Carrier {
    uint32_t khz;
    int band;
};

constexpr Carrier SCAN_PLAN[] = {
    {1937500, 2}, {2120000, 66}, {2162500, 66}, {2605000, 41},
    {2132500, 66}, {1972500, 2}, {2625000, 41},
};

struct Anchor {
    nootdoa_cell_t cell;
    uint64_t t0;
};

struct TimingResult {
    unsigned captures;
    unsigned anchors;
    unsigned pairs;
    bool cancelled;
};

bool scan_done(bool interactive, int64_t deadline, TimingResult &result) {
    if (interactive && check(EscPress)) result.cancelled = true;
    return result.cancelled || esp_timer_get_time() >= deadline;
}

void print_cell(const nootdoa_cell_t &cell) {
    Serial.printf("[LTE] f=%lu kHz pci=%u %s snr=%.1f dB toa=%.1f ns\n",
                  (unsigned long)cell.rf_khz, (unsigned)cell.pci, cell.is_tdd ? "TDD" : "FDD",
                  (double)cell.crs_snr_db, (double)cell.toa_ns);
}

bool scan_carrier(nootdoa_ws_t *ws, uint32_t khz, int32_t ppb, bool interactive,
                  int64_t deadline, TimingResult &result, Anchor &anchor) {
    if (!sdr_hal_tune_khz(khz, ppb)) return false;
    for (unsigned trial = 0; trial < MAX_TRIES && !scan_done(interactive, deadline, result); trial++) {
        const uint32_t *words = nullptr;
        uint64_t t0 = 0;
        if (sdr_hal_capture_at(16000000, BURST_WORDS, 0, 0, &words, &t0)) {
            result.captures++;
            nootdoa_scan_out_t out;
            if (nootdoa_scan_16m(ws, words, BURST_WORDS, khz, 0, 0, 0, &out) > 0) {
                anchor = {out.cells[0], t0};
                for (unsigned i = 0; i < out.n_cells; i++) {
                    print_cell(out.cells[i]);
                    if (i > 0) {
                        Serial.printf("[LTE] co-channel timing relative to PCI %u: %.1f ns\n",
                                      (unsigned)out.cells[0].pci, (double)out.cells[i].rstd_ns);
                    }
                }
                return true;
            }
        }
        delay(1);
    }
    return false;
}

uint64_t next_capture(const Anchor &anchor) {
    // Put PSS 0.40 ms inside the next 1.02 ms bank, away from both edges.
    const int64_t offset = (int64_t)llround((double)anchor.cell.toa_ns * 0.24) - 96000;
    const uint64_t phase = (uint64_t)((int64_t)anchor.t0 + offset);
    const uint64_t earliest = sdr_hal_cycles64() + CYC_PER_MS;
    if (phase >= earliest) return phase;
    return phase + ((earliest - phase + HALF_FRAME_CYC - 1) / HALF_FRAME_CYC) * HALF_FRAME_CYC;
}

bool capture_leg(const Anchor &anchor, int32_t ppb, uint32_t *words,
                 uint64_t &t0, TimingResult &result) {
    if (!sdr_hal_tune_khz(anchor.cell.rf_khz, ppb)) return false;
    if (!sdr_hal_capture_copy_at(16000000, BURST_WORDS, next_capture(anchor), 5000, words, &t0)) {
        return false;
    }
    result.captures++;
    return true;
}

bool decoded_leg(nootdoa_ws_t *ws, const Anchor &anchor, const uint32_t *words, float &toa) {
    nootdoa_scan_out_t out;
    if (nootdoa_scan_16m(ws, words, BURST_WORDS, anchor.cell.rf_khz, 0, 0, 0, &out) <= 0) return false;
    for (unsigned i = 0; i < out.n_cells; i++) {
        if (out.cells[i].pci == anchor.cell.pci && out.cells[i].is_tdd == anchor.cell.is_tdd) {
            toa = nootdoa_sf_toa_ns(&out.cells[i]);
            return true;
        }
    }
    return false;
}

void measure_pair(nootdoa_ws_t *ws, uint32_t *bracket, const Anchor &a, const Anchor &b,
                  int32_t ppb, bool interactive, int64_t deadline, TimingResult &result) {
    const Anchor *legs[] = {&a, &b, &a};
    uint64_t t0[3] = {};
    float toa[3] = {};
    for (unsigned trial = 0; trial < 3 && !scan_done(interactive, deadline, result); trial++) {
        bool valid = true;
        for (unsigned leg = 0; leg < 3 && valid; leg++) {
            valid = !scan_done(interactive, deadline, result) &&
                    capture_leg(*legs[leg], ppb, bracket + leg * BURST_WORDS, t0[leg], result);
        }
        for (unsigned leg = 0; leg < 3 && valid; leg++) {
            valid = !scan_done(interactive, deadline, result) &&
                    decoded_leg(ws, *legs[leg], bracket + leg * BURST_WORDS, toa[leg]);
        }
        if (!valid) continue;
        const auto x = nootdoa_xband_rstd(t0[0], toa[0], t0[1], toa[1], t0[2], toa[2], 240.0, (float)ppb);
        if (!x.valid) continue;
        result.pairs++;
        Serial.printf("[LTE] %lu -> %lu kHz pcis=%u,%u residual=%.1f ns closure=%.1f ns\n",
                      (unsigned long)a.cell.rf_khz, (unsigned long)b.cell.rf_khz,
                      (unsigned)a.cell.pci, (unsigned)b.cell.pci,
                      (double)x.xband_rstd_ns, (double)x.closure_err_ns);
        return;
    }
}

void run_timing(nootdoa_ws_t *ws, uint32_t *bracket, int band, int32_t target_khz,
                bool interactive, TimingResult &result) {
    constexpr unsigned MAX_ANCHORS = 4;
    Anchor anchors[MAX_ANCHORS] = {};
    const int32_t ppb = sdr_hal_get_xtal_ppb();
    const int64_t deadline = esp_timer_get_time() + SCAN_BUDGET_US;
    if (target_khz > 0) {
        if (scan_carrier(ws, (uint32_t)target_khz, ppb, interactive, deadline, result, anchors[0])) {
            result.anchors = 1;
        }
    } else {
        for (const auto &carrier : SCAN_PLAN) {
            if (result.anchors >= MAX_ANCHORS || scan_done(interactive, deadline, result)) break;
            if (band == 0 || carrier.band == band) {
                if (scan_carrier(ws, carrier.khz, ppb, interactive, deadline, result, anchors[result.anchors])) {
                    result.anchors++;
                }
            }
        }
    }
    for (unsigned i = 1; bracket && i < result.anchors && !scan_done(interactive, deadline, result); i++) {
        measure_pair(ws, bracket, anchors[0], anchors[i], ppb, interactive, deadline, result);
    }
}
} // namespace

bool sdr_otdoa_scan_run(int band, int32_t target_khz, bool interactive) {
    if (interactive) {
        drawMainBorderWithTitle("LTE Timing (RX)");
        displayTextLine("Scanning... ESC to stop");
    }
    auto *ws = (nootdoa_ws_t *)heap_caps_malloc(sizeof(nootdoa_ws_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    auto *bracket = target_khz > 0 ? nullptr : (uint32_t *)heap_caps_malloc(
        3 * BURST_WORDS * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ws || (target_khz <= 0 && !bracket)) {
        free(ws);
        free(bracket);
        Serial.println("[LTE] PSRAM allocation failed");
        if (interactive) displayError("PSRAM allocation failed", true);
        return false;
    }
    nootdoa_init(ws);
    if (!sdr_hal_begin()) {
        free(ws);
        free(bracket);
        Serial.println("[LTE] Radio initialization failed");
        if (interactive) displayError("Radio initialization failed", true);
        return false;
    }
    sdr_hal_set_lpf(-1);
    TimingResult result{};
    run_timing(ws, bracket, band, target_khz, interactive, result);
    sdr_hal_end();
    free(ws);
    free(bracket);
    Serial.printf("[LTE] Done: captures=%u carriers=%u pairs=%u%s\n",
                  result.captures, result.anchors, result.pairs, result.cancelled ? " (cancelled)" : "");
    if (interactive) {
        displayInfo(String(result.anchors) + " carriers, " + String(result.pairs) + " timing pairs", true);
    }
    return result.captures > 0 || result.cancelled;
}

void sdr_otdoa_scan_menu() {
    std::vector<Option> opts = {
        {"Survey", []() { sdr_otdoa_scan_run(0, 0, true); }},
        {"Band 2", []() { sdr_otdoa_scan_run(2, 0, true); }},
        {"Band 41", []() { sdr_otdoa_scan_run(41, 0, true); }},
        {"Band 66", []() { sdr_otdoa_scan_run(66, 0, true); }},
        {"Custom MHz", []() {
            const String value = num_keyboard("", 7, "LTE center MHz:");
            if (!value.length()) return;
            const int32_t khz = (int32_t)lroundf(value.toFloat() * 1000.0f);
            if (khz >= 1842000 && khz <= 2690000) sdr_otdoa_scan_run(0, khz, true);
            else displayError("Range 1842-2690 MHz", true);
        }},
        {"Back", []() {}},
    };
    loopOptions(opts, MENU_TYPE_SUBMENU, "LTE Timing (RX)");
}
#endif
