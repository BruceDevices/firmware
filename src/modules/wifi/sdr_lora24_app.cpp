/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bruce 2.4 GHz SX1280 LoRa / ExpressLRS Passive Scanner (receive-only).
 * Zero static .bss buffers; allocates 64 KB DSP arena and hit table in PSRAM
 * after sdr_hal_begin() so internal DRAM stays clean for Wi-Fi PHY bring-up. */
#include <Arduino.h>
#include "core/iq_record_gate.h"
#include "sdr_lora24_app.h"

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)

#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/settings.h"
#include "core/utils.h"
#include "sdr_hal.h"
#include "sdr_lora24/lora24_phy.h"
#include "sdr_lora24/lora24_tables.h"

#define L24_MAX_HITS 32
#define L24_BURST_N 16380u
#define L24_DWELL_BURSTS 16
#define L24_SWEEP_COUNT 10
#define L24_IF_COUNT 8

static const int32_t L24_CENTER_KHZ[L24_SWEEP_COUNT] = {
    2404000, 2412000, 2420000, 2428000, 2436000,
    2444000, 2452000, 2460000, 2468000, 2476000,
};

static const int32_t L24_IF_KHZ[L24_IF_COUNT] = {
    -3600, -2600, -1600, -600, 400, 1400, 2400, 3400,
};

struct Lora24Hit {
    int32_t freq_khz;
    int32_t bw_hz;
    bool full_pkt;
    bool crc_valid;
    int sf;
    int cr;
    uint8_t sync_word;
    int payload_len;
    float cfo_hz;
    float snr_db;
    uint8_t payload[16];
};

static const char *mode_name(int mode) {
    if (mode == 0) return "elrs";
    if (mode == 1) return "lora";
    return "all";
}

static void draw_progress(int32_t khz, int mode, int caps, int pkts, int chirps) {
    tft.fillRect(6, 36, tft.width() - 12, tft.height() - 56, bruceConfig.bgColor);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);
    tft.drawString("Mode: " + String(mode_name(mode)), 10, 42, 1);
    tft.drawString("Freq: " + String(khz / 1000) + "." + String((khz % 1000) / 100) + " MHz", 10, 56, 1);
    tft.drawString("Caps:" + String(caps) + " P:" + String(pkts) + " C:" + String(chirps), 10, 70, 1);
    tft.drawString("RX-only (no TX)", 10, 88, 1);
    tft.drawCentreString("ESC: stop", tft.width() / 2, tft.height() - 18, 1);
}

static void print_hit_serial(const Lora24Hit &h) {
    const int mhz = (int)(h.freq_khz / 1000);
    const int dec = (int)((h.freq_khz % 1000) / 100);
    if (h.full_pkt) {
        Serial.printf(
            "[LORA24] PKT f=%d.%d MHz bw=%ld sf=%d cr=4/%d sw=0x%02x cfo=%+.0f snr=%.1f crc=%s len=%d hex=",
            mhz, dec, (long)h.bw_hz, h.sf, h.cr + 4, h.sync_word,
            h.cfo_hz, h.snr_db, h.crc_valid ? "OK" : "BAD", h.payload_len
        );
        const int show = (h.payload_len < 16) ? h.payload_len : 16;
        for (int i = 0; i < show; i++) Serial.printf("%02x", h.payload[i]);
        Serial.println();
    } else {
        Serial.printf(
            "[LORA24] CHIRP f=%d.%d MHz bw=%ld sf=%d sw=0x%02x cfo=%+.0f snr=%.1f\n",
            mhz, dec, (long)h.bw_hz, h.sf, h.sync_word, h.cfo_hz, h.snr_db
        );
    }
}

static void record_hit(const lora24_rx_pkt_t &rx, int32_t lo_khz, int32_t if_khz, int32_t bw_hz,
                       Lora24Hit *hits, int *n_hits, int *n_pkts, int *n_chirps) {
    if (rx.ok) (*n_pkts)++;
    else (*n_chirps)++;

    Lora24Hit h;
    memset(&h, 0, sizeof(h));
    h.freq_khz = lo_khz + if_khz;
    h.bw_hz = bw_hz;
    h.full_pkt = rx.ok;
    h.crc_valid = rx.crc_valid;
    h.sf = rx.sf;
    h.cr = rx.cr;
    h.sync_word = rx.sync_word;
    h.payload_len = rx.payload_len;
    h.cfo_hz = rx.cfo_hz;
    h.snr_db = rx.snr_db;
    if (rx.ok && rx.payload_len > 0) {
        const int copy_n = (rx.payload_len < 16) ? rx.payload_len : 16;
        memcpy(h.payload, rx.payload, (size_t)copy_n);
    }
    print_hit_serial(h);
    if (*n_hits < L24_MAX_HITS) {
        hits[(*n_hits)++] = h;
    }
}

static void probe_one_cfg(const lora24_iq_view_t &view, const lora24_cfg_t &cfg, float *arena,
                          int32_t lo_khz, int32_t if_khz, Lora24Hit *hits, int *n_hits,
                          int *n_pkts, int *n_chirps) {
    lora24_rx_pkt_t rx;
    const int rc = lora24_rx_decode(&view, &cfg, arena, LORA24_ARENA_FLOATS, &rx);
    if ((rc == 0 && rx.ok) || rx.sync_locked) {
        record_hit(rx, lo_khz, if_khz, (int32_t)cfg.bw, hits, n_hits, n_pkts, n_chirps);
    }
}

static void probe_channel(const lora24_iq_view_t &view, int mode, int32_t lo_khz, int32_t if_khz,
                          float *arena, Lora24Hit *hits, int *n_hits, int *n_pkts, int *n_chirps) {
    const float if_hz = (float)if_khz * 1000.0f;
    if (mode == 1 || mode == 2) {
        lora24_cfg_t l1625 = {};
        l1625.bw = LORA24_BW_1625;
        l1625.sf = 5;
        l1625.cr = LORA24_CR_4_5;
        l1625.sync_word = 0x00;
        l1625.if_hz = if_hz;
        probe_one_cfg(view, l1625, arena, lo_khz, if_khz, hits, n_hits, n_pkts, n_chirps);
        l1625.sf = 6;
        probe_one_cfg(view, l1625, arena, lo_khz, if_khz, hits, n_hits, n_pkts, n_chirps);
    }
    if (mode == 0 || mode == 2) {
        lora24_cfg_t elrs = {};
        elrs.bw = LORA24_BW_812;
        elrs.sf = 5;
        elrs.cr = LORA24_CR_4_5;
        elrs.implicit_header = true;
        elrs.impl_len = 8;
        elrs.impl_has_crc = false;
        elrs.sync_word = 0x12;
        elrs.if_hz = if_hz;
        probe_one_cfg(view, elrs, arena, lo_khz, if_khz, hits, n_hits, n_pkts, n_chirps);
        elrs.sf = 6;
        probe_one_cfg(view, elrs, arena, lo_khz, if_khz, hits, n_hits, n_pkts, n_chirps);
    }
}

static void show_results_ui(const Lora24Hit *hits, int n_hits) {
    if (n_hits <= 0) {
        displayInfo("No 2.4G LoRa hits", true);
        return;
    }
    int idx = 0;
    for (;;) {
        const Lora24Hit &h = hits[idx];
        drawMainBorderWithTitle("LORA24 " + String(idx + 1) + "/" + String(n_hits));
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.drawString(
            String(h.freq_khz / 1000) + "." + String((h.freq_khz % 1000) / 100) + "M SF" + String(h.sf),
            10, 32, 1
        );
        tft.drawString(
            String(h.full_pkt ? (h.crc_valid ? "PKT OK" : "PKT BAD") : "CHIRP") + " sw=0x" +
                String(h.sync_word, HEX),
            10, 44, 1
        );
        tft.drawString("SNR " + String(h.snr_db, 1) + " CFO " + String((int)h.cfo_hz), 10, 56, 1);
        tft.drawString("bw " + String((long)h.bw_hz) + " Hz", 10, 68, 1);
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

static bool capture_and_probe(int32_t lo_khz, int32_t xtal_ppb, int mode, bool dwell,
                              float *arena, Lora24Hit *hits, int *n_hits, int *n_pkts, int *n_chirps) {
    if (!sdr_hal_tune_khz(lo_khz, xtal_ppb)) return false;
    sdr_hal_set_lpf(-1);
    const uint32_t *words = nullptr;
    uint64_t t0 = 0;
    if (!sdr_hal_capture_at(16000000u, L24_BURST_N, 0, 0, &words, &t0)) return false;

    lora24_iq_view_t view = {};
    view.words[0] = words;
    view.counts[0] = L24_BURST_N;
    view.n_segs = 1;
    view.total = L24_BURST_N;
    view.fs_hz = (float)LORA24_RAW_HZ;

    if (dwell) {
        probe_channel(view, mode, lo_khz, 0, arena, hits, n_hits, n_pkts, n_chirps);
    } else {
        for (int k = 0; k < L24_IF_COUNT; k++) {
            probe_channel(view, mode, lo_khz, L24_IF_KHZ[k], arena, hits, n_hits, n_pkts, n_chirps);
            yield();
        }
    }
    return true;
}

void sdr_lora24_scan_run(int mode, int32_t target_khz, bool interactive_ui) {
    if (mode < 0 || mode > 2) mode = 2;
    Serial.printf(
        "[LORA24] Starting receive-only 2.4G LoRa/ELRS scan (mode=%s, target_khz=%ld)\n",
        mode_name(mode), (long)target_khz
    );
    if (interactive_ui) drawMainBorderWithTitle("2.4G LoRa Scan");
    if (!sdr_hal_begin()) {
        Serial.println("[LORA24] sdr_hal_begin failed");
        if (interactive_ui) displayError("SDR init failed", true);
        return;
    }

    const size_t arena_bytes = (size_t)LORA24_ARENA_FLOATS * sizeof(float);
    const size_t hits_bytes = (size_t)L24_MAX_HITS * sizeof(Lora24Hit);
    float *arena = (float *)heap_caps_malloc(arena_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    Lora24Hit *hits = (Lora24Hit *)heap_caps_malloc(hits_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arena || !hits) {
        Serial.println("[LORA24] PSRAM alloc failed");
        if (arena) heap_caps_free(arena);
        if (hits) heap_caps_free(hits);
        sdr_hal_end();
        if (interactive_ui) displayError("PSRAM alloc failed", true);
        return;
    }

    const int32_t xtal_ppb = sdr_hal_get_xtal_ppb();
    const int64_t t_start = esp_timer_get_time();
    const bool dwell = (target_khz > 0);
    const int n_steps = dwell ? L24_DWELL_BURSTS : L24_SWEEP_COUNT;
    int caps = 0, n_hits = 0, n_pkts = 0, n_chirps = 0;
    bool aborted = false;

    for (int i = 0; i < n_steps; i++) {
        if (interactive_ui && check(EscPress)) {
            aborted = true;
            break;
        }
        const int32_t lo_khz = dwell ? target_khz : L24_CENTER_KHZ[i];
        if (interactive_ui) draw_progress(lo_khz, mode, caps, n_pkts, n_chirps);
        if (capture_and_probe(lo_khz, xtal_ppb, mode, dwell, arena, hits, &n_hits, &n_pkts, &n_chirps)) {
            caps++;
        }
        vTaskDelay(1);
    }

    sdr_hal_end();
    Serial.printf(
        "[LORA24] Done: %d capture(s), %d pkt(s), %d chirp(s), %.1f s%s\n",
        caps, n_pkts, n_chirps,
        (double)(esp_timer_get_time() - t_start) / 1e6,
        aborted ? " (aborted)" : ""
    );
    if (interactive_ui) show_results_ui(hits, n_hits);
    heap_caps_free(hits);
    heap_caps_free(arena);
}

void sdr_lora24_scan_menu(void) {
    returnToMenu = false;
    std::vector<Option> opts;
    for (;;) {
        opts.clear();
        opts.push_back({"Scan All 2.4G", []() { sdr_lora24_scan_run(2, 0, true); }});
        opts.push_back({"Scan ELRS 500/250", []() { sdr_lora24_scan_run(0, 0, true); }});
        opts.push_back({"Scan SX1280 1625k", []() { sdr_lora24_scan_run(1, 0, true); }});
        opts.push_back({"Dwell 2400.4 MHz", []() { sdr_lora24_scan_run(2, 2400400, true); }});
        opts.push_back({"Back", []() { returnToMenu = true; }});
        loopOptions(opts, MENU_TYPE_SUBMENU, "2.4G LoRa (RX)");
        if (returnToMenu) break;
    }
}

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */
