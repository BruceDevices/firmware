/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bruce DJI OcuSync / DroneID 2.4 GHz Passive Scanner (receive-only).
 * Zero static .bss buffers; allocates workspace, IQ buffer, and hit list in PSRAM
 * after sdr_hal_begin() so internal DRAM stays clean for Wi-Fi PHY bring-up. */
#include <Arduino.h>
#include "core/iq_record_gate.h"
#include "sdr_droneid_app.h"

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)

#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <string.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/settings.h"
#include "core/utils.h"
#include "sdr_droneid/droneid_phy.h"
#include "sdr_droneid/droneid_tables.h"
#include "sdr_hal.h"

#define DID_MAX_HITS     16
#define DID_BURST_N      16380u
#define DID_DWELL_BURSTS 12
#define DID_SWEEP_COUNT  8

static const int32_t DID_CENTER_KHZ[DID_SWEEP_COUNT] = {
    2406500, 2416500, 2426500, 2436500,
    2446500, 2456500, 2466500, 2476500,
};

static inline int16_t unpack_i(uint32_t w) {
    return (int16_t)((int32_t)(w << 12) >> 22);
}

static inline int16_t unpack_q(uint32_t w) {
    return (int16_t)((int32_t)(w << 22) >> 22);
}

struct DroneIdHit {
    int32_t freq_khz;
    float   snr_db;
    float   ffo_hz;
    uint8_t fec_mode;
    uint8_t turbo_iters;
    droneid_frame_t frame;
};

static void draw_progress(int32_t khz, int caps, int hits) {
    tft.fillRect(6, 36, tft.width() - 12, tft.height() - 56, bruceConfig.bgColor);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);
    tft.drawString("DJI DroneID (RX)", 10, 42, 1);
    tft.drawString("Freq: " + String(khz / 1000) + "." + String((khz % 1000) / 100) + " MHz", 10, 56, 1);
    tft.drawString("Caps:" + String(caps) + " Hits:" + String(hits), 10, 70, 1);
    tft.drawString("LTE Turbo BCJR", 10, 88, 1);
    tft.drawCentreString("ESC: stop", tft.width() / 2, tft.height() - 18, 1);
}

static void print_hit_serial(const DroneIdHit &h) {
    const droneid_frame_t &f = h.frame;
    const char *fec = (h.fec_mode == DRONEID_FEC_TURBO_BCJR) ? "turbo" : "chase";
    Serial.printf(
        "[DRONEID] f=%.1fMHz snr=%.1fdB ffo=%.0fHz fec=%s it=%u seq=%u model=\"%s\" "
        "serial=\"%.16s\" lat=%.6f lon=%.6f alt=%.1fm h=%.1fm\n",
        (double)h.freq_khz * 0.001, (double)h.snr_db, (double)h.ffo_hz, fec,
        (unsigned)h.turbo_iters, (unsigned)f.seq, droneid_device_name(f.device_type),
        f.serial, f.lat_deg, f.lon_deg, (double)f.alt_m, (double)f.height_m
    );
}

static void show_results_ui(const DroneIdHit *hits, int n_hits) {
    if (n_hits <= 0) {
        displayInfo("No DroneID hits", true);
        return;
    }
    int idx = 0;
    for (;;) {
        const DroneIdHit &h = hits[idx];
        drawMainBorderWithTitle("DRONEID " + String(idx + 1) + "/" + String(n_hits));
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.drawString(String(droneid_device_name(h.frame.device_type)), 10, 32, 1);
        tft.drawString("SN: " + String(h.frame.serial).substring(0, 14), 10, 44, 1);
        tft.drawString(String(h.frame.lat_deg, 5) + "," + String(h.frame.lon_deg, 5), 10, 56, 1);
        tft.drawString(
            "Alt " + String((int)h.frame.alt_m) + "m SNR " + String(h.snr_db, 1),
            10, 68, 1
        );
        tft.drawCentreString("Prev/Next  ESC:back", tft.width() / 2, tft.height() - 18, 1);
        for (;;) {
            if (check(EscPress) || check(SelPress)) return;
            if (check(NextPress)) {
                idx = (idx + 1) % n_hits;
                break;
            }
            if (check(PrevPress)) {
                idx = (idx + n_hits - 1) % n_hits;
                break;
            }
            delay(20);
        }
    }
}

void sdr_droneid_scan_run(int32_t target_khz, bool interactive_ui) {
    Serial.printf("[DRONEID] Starting receive-only DJI DroneID scan (target_khz=%ld)\n", (long)target_khz);
    if (interactive_ui) drawMainBorderWithTitle("DJI DroneID");
    if (!sdr_hal_begin()) {
        Serial.println("[DRONEID] sdr_hal_begin failed");
        if (interactive_ui) displayError("SDR init failed", true);
        return;
    }

    droneid_compact_ws_t *ws = (droneid_compact_ws_t *)heap_caps_malloc(
        sizeof(*ws), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    int16_t *iq = (int16_t *)heap_caps_malloc(
        (size_t)DID_BURST_N * 2U * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    DroneIdHit *hits = (DroneIdHit *)heap_caps_malloc(
        (size_t)DID_MAX_HITS * sizeof(DroneIdHit), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (!ws || !iq || !hits) {
        Serial.println("[DRONEID] PSRAM alloc failed");
        if (ws) heap_caps_free(ws);
        if (iq) heap_caps_free(iq);
        if (hits) heap_caps_free(hits);
        sdr_hal_end();
        if (interactive_ui) displayError("PSRAM alloc failed", true);
        return;
    }

    const int32_t xtal_ppb = sdr_hal_get_xtal_ppb();
    const int64_t t_start = esp_timer_get_time();
    const bool dwell = (target_khz > 0);
    const int n_steps = dwell ? DID_DWELL_BURSTS : DID_SWEEP_COUNT;
    int caps = 0, n_hits = 0;
    bool aborted = false;

    for (int i = 0; i < n_steps; i++) {
        if (interactive_ui && check(EscPress)) {
            aborted = true;
            break;
        }
        const int32_t lo_khz = dwell ? target_khz : DID_CENTER_KHZ[i];
        if (interactive_ui) draw_progress(lo_khz, caps, n_hits);
        if (sdr_hal_tune_khz(lo_khz, xtal_ppb)) {
            sdr_hal_set_lpf(-1);
            const uint32_t *words = nullptr;
            uint64_t t0 = 0;
            if (sdr_hal_capture_at(16000000u, DID_BURST_N, 0, 0, &words, &t0) && words) {
                caps++;
                for (uint32_t k = 0; k < DID_BURST_N; k++) {
                    iq[2U * k]      = unpack_i(words[k]);
                    iq[2U * k + 1U] = unpack_q(words[k]);
                }
                droneid_rx_result_t res;
                if (droneid_rx_scan_16m(iq, DID_BURST_N, 6U, ws, &res)) {
                    DroneIdHit h = {};
                    h.freq_khz = lo_khz + (int32_t)lroundf(res.coarse_if_hz * 0.001f);
                    h.snr_db = res.snr_db;
                    h.ffo_hz = res.ffo_hz;
                    h.fec_mode = (uint8_t)res.fec_mode;
                    h.turbo_iters = res.turbo_iters;
                    h.frame = res.frame;
                    print_hit_serial(h);
                    if (n_hits < DID_MAX_HITS) hits[n_hits++] = h;
                }
            }
        }
        vTaskDelay(1);
    }

    sdr_hal_end();
    Serial.printf(
        "[DRONEID] Done: %d capture(s), %d hit(s), %.1f s%s\n",
        caps, n_hits, (double)(esp_timer_get_time() - t_start) / 1e6,
        aborted ? " (aborted)" : ""
    );
    if (interactive_ui) show_results_ui(hits, n_hits);
    heap_caps_free(hits);
    heap_caps_free(iq);
    heap_caps_free(ws);
}

void sdr_droneid_scan_menu(void) {
    returnToMenu = false;
    std::vector<Option> opts;
    for (;;) {
        opts.clear();
        opts.push_back({"Sweep 2.4G OcuSync", []() { sdr_droneid_scan_run(0, true); }});
        opts.push_back({"Dwell 2436.5 MHz", []() { sdr_droneid_scan_run(2436500, true); }});
        opts.push_back({"Back", []() { returnToMenu = true; }});
        loopOptions(opts, MENU_TYPE_SUBMENU, "DJI DroneID (RX)");
        if (returnToMenu) break;
    }
}

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */
