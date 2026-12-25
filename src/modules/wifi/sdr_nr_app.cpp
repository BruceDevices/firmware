/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bruce 5G NR + SIB1 Passive Scanner App (receive-only) for ESP32-S3 / M5StickS3.
 * Decodes live 5G NR SSB (PSS/SSS/PBCH/MIB) AND CORESET#0 -> Type0-PDCCH (Polar SCL-8)
 * -> PDSCH (5G LDPC BG2) -> TS 38.331 UPER SIB1 (PLMN, TAC, 36-bit NR Cell ID). */
#include <Arduino.h>
#include "core/iq_record_gate.h"
#include "sdr_nr_app.h"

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
#include "sdr_nr/nr_pdcch_pdsch.h"
#include "sdr_nr/nr_ssb.h"
#include "sdr_nr/nr_tables.h"

#define NR_MAX_CELLS 24
#define NR_BURST_N 16380u
#define NR_ARENA_PSRAM_BYTES 168000u
#define NR_CYC_MS 240000ULL
#define NR_CYC_PER_RAW 15ULL
#define NR_PSS_MIN_METRIC 0.12f
#define NR_SSS_MIN_ONLY 0.25f

struct NrBandDef {
    uint8_t band;
    uint8_t u;
    uint8_t step;
    uint16_t first_gscn;
    uint16_t last_gscn;
    bool na_default;
};

/* 3GPP TS 38.101-1 Table 5.4.3.3-1 bands inside ESP32-S3 1842-2690 MHz window. */
static const NrBandDef NR_BANDS[] = {
    {2,  1, 1, 4829, 4975, true},
    {7,  1, 1, 6554, 6718, true},
    {41, 2, 3, 6252, 6714, true},
    {66, 1, 1, 5279, 5494, true},
    {1,  1, 1, 5279, 5419, false},
    {3,  1, 1, 4600, 4693, false},
    {38, 2, 1, 6437, 6538, false},
    {40, 2, 1, 5762, 5989, false},
};

struct NrFoundCell {
    int32_t khz;
    int band;
    int u;
    nr_ssb_cell_t ssb;
    bool sib1;
    nr_sib1_info_t si;
    int pdcch_al;
    int sib1_tbs;
    int ldpc_iters;
};

static int32_t gscn_to_khz(int g) {
    const int n = (g + 1) / 3;
    return 1200 * n + 50 * (3 + 2 * (g - 3 * n));
}

static void draw_progress(int band, int32_t khz, int found, const char *stage) {
    tft.fillRect(6, 36, tft.width() - 12, tft.height() - 56, bruceConfig.bgColor);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);
    tft.drawString("Band: n" + String(band) + "  [" + String(stage) + "]", 10, 42, 1);
    tft.drawString("Freq: " + String(khz / 1000) + "." + String((khz % 1000) / 100) + " MHz", 10, 56, 1);
    tft.drawString("Found: " + String(found) + " cell(s)", 10, 70, 1);
    tft.drawString("RX-only (no TX)", 10, 88, 1);
    tft.drawCentreString("ESC: stop", tft.width() / 2, tft.height() - 18, 1);
}

static void print_cell_serial(const NrFoundCell &f) {
    Serial.printf(
        "%7ld.%03ld  n%-2d %4d  %2dkHz  b%d  %5.1f dB  %+7.0f Hz  ",
        (long)(f.khz / 1000),
        (long)(f.khz % 1000),
        f.band,
        f.ssb.pci,
        15 * f.u,
        f.ssb.mib ? f.ssb.ssb_idx : -1,
        f.ssb.snr_db,
        f.ssb.cfo_hz
    );
    if (f.ssb.mib) {
        Serial.printf(
            "SFN=%d scs=%d kSSB=%d C0=%d SS0=%d%s",
            f.ssb.sfn,
            f.ssb.scs,
            f.ssb.kssb,
            f.ssb.coreset0,
            f.ssb.ss0,
            f.ssb.barred ? " BARRED" : ""
        );
    } else {
        Serial.print("no MIB");
    }
    if (f.sib1 && f.si.nplmn > 0) {
        Serial.print(" | PLMN ");
        for (int k = 0; k < f.si.nplmn; k++) {
            if (k) Serial.print(",");
            Serial.printf("%03d-%0*d", f.si.plmn[k].mcc, f.si.plmn[k].mnc_digits, f.si.plmn[k].mnc);
        }
        if (f.si.has_tac) Serial.printf(" TAC=0x%06lx", (unsigned long)f.si.tac);
        Serial.printf(
            " CID=0x%09llx (AL%d TBS=%d it=%d)",
            (unsigned long long)f.si.cell_id,
            f.pdcch_al,
            f.sib1_tbs,
            f.ldpc_iters
        );
    }
    Serial.println();
}

static void show_results_ui(const NrFoundCell *cells, int n_cells) {
    if (n_cells <= 0) {
        displayInfo("No 5G NR cells found", true);
        return;
    }
    int idx = 0;
    for (;;) {
        const NrFoundCell &f = cells[idx];
        drawMainBorderWithTitle("NR " + String(idx + 1) + "/" + String(n_cells));
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.drawString(
            "n" + String(f.band) + " " + String(f.khz / 1000) + "." + String((f.khz % 1000) / 10) + "M",
            10,
            32,
            1
        );
        tft.drawString(
            "PCI " + String(f.ssb.pci) + "  " + String(15 * f.u) + "kHz  b" + String(f.ssb.ssb_idx),
            10,
            44,
            1
        );
        tft.drawString(
            "SNR " + String(f.ssb.snr_db, 1) + "dB CFO " + String((int)f.ssb.cfo_hz),
            10,
            56,
            1
        );
        if (f.ssb.mib) {
            tft.drawString(
                "MIB SFN" + String(f.ssb.sfn) + " C0:" + String(f.ssb.coreset0) + " k" + String(f.ssb.kssb),
                10,
                68,
                1
            );
        } else {
            tft.drawString("MIB: none", 10, 68, 1);
        }
        if (f.sib1 && f.si.nplmn > 0) {
            char line[48];
            snprintf(
                line,
                sizeof(line),
                "PLMN %03d-%0*d",
                f.si.plmn[0].mcc,
                f.si.plmn[0].mnc_digits,
                f.si.plmn[0].mnc
            );
            tft.drawString(line, 10, 82, 1);
            if (f.si.has_tac) {
                snprintf(line, sizeof(line), "TAC %06lX", (unsigned long)f.si.tac);
                tft.drawString(line, 10, 94, 1);
            }
            snprintf(line, sizeof(line), "CID %09llX", (unsigned long long)f.si.cell_id);
            tft.drawString(line, 10, 106, 1);
        } else {
            tft.drawString("SIB1: not decoded", 10, 84, 1);
        }
        tft.drawCentreString("< >: cell   ESC: back", tft.width() / 2, tft.height() - 18, 1);

        while (!check(EscPress)) {
            if (check(NextPress)) {
                idx = (idx + 1) % n_cells;
                break;
            }
            if (check(PrevPress)) {
                idx = (idx + n_cells - 1) % n_cells;
                break;
            }
            delay(20);
        }
        if (check(EscPress)) break;
    }
}

static bool attempt_sib1(NrFoundCell &f, uint64_t t_pss, int32_t xtal_ppb, int32_t cell_ppb,
                         uint32_t *iq_buf, void *arena, size_t arena_bytes) {
    nr_coreset0_cfg_t c0;
    nr_ss0_occasion_t occ;
    if (!f.ssb.mib || f.ssb.kssb > 23) return false;
    if (nr_coreset0_lookup(15 * f.u, f.ssb.scs, f.ssb.coreset0, &c0) != 0) return false;
    if (nr_ss0_occasion(f.ssb.ss0, f.ssb.ssb_idx, f.ssb.scs, c0.n_sym, &occ) != 0) return false;
    const int l_ssb = nr_ssb_start_sym(f.band, f.u, f.ssb.ssb_idx);
    if (l_ssb < 0 || c0.n_rb > 48) return false;

    const int32_t f_c0_khz = nr_coreset0_center_khz(f.khz, 15 * f.u, f.ssb.scs, f.ssb.kssb, &c0);
    const int32_t bw_khz = (int32_t)c0.n_rb * 12 * f.ssb.scs;
    /* Single Bank 1 capture: 16 MS/s (1.024 ms) covers 15/30 kHz slots <=11 MHz; 40 MS/s (409 us) covers 30 kHz wide C0. */
    const uint32_t rate_hz = (bw_khz <= 11000) ? 16000000U : 40000000U;
    if (rate_hz == 40000000U) sdr_hal_set_lpf(0);
    if (!sdr_hal_tune_khz(f_c0_khz, xtal_ppb)) {
        if (rate_hz == 40000000U) sdr_hal_set_lpf(-1);
        return false;
    }

    const int sfn_delta = ((int)occ.sfn_mod2 - (f.ssb.sfn & 1) + 2) & 1;
    const int slots_per_frame = (f.ssb.scs == 30) ? 20 : 10;
    const float lead_us = 25.0f;
    const double period_cyc = 20.0 * (double)NR_CYC_MS * (1.0 + (double)cell_ppb * 1e-9);

    for (int attempt = 0; attempt < 4 && !f.sib1; attempt++) {
        const int target_slot = occ.slot_n0 + (attempt & 1);
        if (target_slot >= slots_per_frame) continue;
        const int frame_step = sfn_delta + 2 * (attempt >> 1);
        const double dt_us = nr_slot_delta_us(f.ssb.half, l_ssb, f.u, frame_step, target_slot, f.ssb.scs);
        uint64_t target_cyc = 0;
        double slot_start_cyc = 0.0;
        nr_align_slot_cycles(t_pss, dt_us, (double)lead_us, cell_ppb, sdr_hal_cycles64(),
                             &target_cyc, &slot_start_cyc);
        uint64_t t0 = 0;
        if (!sdr_hal_capture_copy_at(rate_hz, NR_BURST_N, target_cyc, 3000, iq_buf, &t0)) {
            continue;
        }
        for (int w = 0; w < 16 && slot_start_cyc < (double)t0; w++) {
            slot_start_cyc += period_cyc;
        }
        nr_iq_view_t view = {};
        view.words[0] = iq_buf;
        view.counts[0] = NR_BURST_N;
        view.n_segs = 1;
        view.total = NR_BURST_N;
        view.fs_hz = (float)rate_hz;

        nr_slot_params_t sp = {};
        sp.pci = f.ssb.pci;
        sp.scs_common = f.ssb.scs;
        sp.slot_idx = target_slot;
        sp.dmrs_pos = f.ssb.dmrs_pos;
        sp.first_sym_c0 = (attempt & 1) ? 0 : occ.first_sym;
        sp.freq_off_hz = f.ssb.cfo_hz;
        sp.slot_start_raw = (float)((slot_start_cyc - (double)t0) * ((double)rate_hz / 240e6));
        sp.c0 = c0;

        nr_sib1_result_t res;
        if (nr_decode_sib1_slot(&view, &sp, arena, arena_bytes, &res) == 0 && res.ok) {
            f.sib1 = true;
            f.si = res.sib1;
            f.pdcch_al = res.dci.al;
            f.sib1_tbs = res.tbs_bits;
            f.ldpc_iters = res.ldpc_iters;
        }
    }
    if (rate_hz == 40000000U) sdr_hal_set_lpf(-1);
    return f.sib1;
}

static bool decode_hit(int32_t khz, int band, int u, int nid2, float hz, uint64_t t_hit, int32_t xtal_ppb,
                       uint32_t *iq_buf, void *arena, size_t arena_bytes, NrFoundCell &out) {
    memset(&out, 0, sizeof(out));
    out.khz = khz;
    out.band = band;
    out.u = u;
    const int32_t cell_ppb = xtal_ppb - (int32_t)lroundf(hz * 1e6f / (float)khz);
    if (!sdr_hal_tune_khz(khz, xtal_ppb)) return false;

    uint64_t t_pss = 0;
    const int64_t period = (int64_t)(20ULL * NR_CYC_MS) * (1000000000LL + cell_ppb) / 1000000000LL;
    for (int k = 0; k < 4 && !out.ssb.mib; k++) {
        int64_t at_cyc = (int64_t)t_hit - (int64_t)(5600ULL * NR_CYC_PER_RAW);
        while (at_cyc < (int64_t)(sdr_hal_cycles64() + 2ULL * NR_CYC_MS)) at_cyc += period;
        uint64_t t0 = 0;
        if (!sdr_hal_capture_copy_at(16000000U, NR_BURST_N, (uint64_t)at_cyc, 3000, iq_buf, &t0)) continue;
        nr_ssb_cell_t c;
        if (nr_ssb_decode(iq_buf, (int)NR_BURST_N, 5600, nid2, hz, u, (float *)arena, &c) <= 0) continue;
        if (c.mib || c.sss_metric > out.ssb.sss_metric) {
            out.ssb = c;
            t_pss = t0 + (uint64_t)c.pss_raw_pos * NR_CYC_PER_RAW;
        }
    }
    if (!out.ssb.mib && out.ssb.sss_metric < NR_SSS_MIN_ONLY) return false;
    if (out.ssb.mib && out.ssb.kssb <= 23 && t_pss != 0) {
        (void)attempt_sib1(out, t_pss, xtal_ppb, cell_ppb, iq_buf, arena, arena_bytes);
    }
    return true;
}

void sdr_nr_scan_run(int band, int32_t target_khz, bool interactive_ui) {
    const int64_t t_start = esp_timer_get_time();
    if (interactive_ui) {
        drawMainBorderWithTitle("5G NR + SIB1");
        draw_progress(band, target_khz, 0, "INIT");
    }
    Serial.printf("[NR] Starting receive-only 5G NR + SIB1 scan (band=%d, target_khz=%ld)\n",
                  band, (long)target_khz);

    size_t arena_bytes = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
                             ? NR_ARENA_PSRAM_BYTES
                             : NR_SIB1_ARENA_MIN_BYTES;
    void *arena = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
                      ? heap_caps_malloc(arena_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                      : malloc(arena_bytes);
    uint32_t *iq_buf = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
                           ? (uint32_t *)heap_caps_malloc(NR_BURST_N * 4u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                           : (uint32_t *)malloc(NR_BURST_N * 4u);
    float *pss_ref = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
                         ? (float *)heap_caps_malloc(NR_SSB_PSS_REF_FLOATS * sizeof(float),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                         : (float *)malloc(NR_SSB_PSS_REF_FLOATS * sizeof(float));
    NrFoundCell *found = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
                             ? (NrFoundCell *)heap_caps_calloc(NR_MAX_CELLS, sizeof(NrFoundCell),
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                             : (NrFoundCell *)calloc(NR_MAX_CELLS, sizeof(NrFoundCell));
    if (!arena || !iq_buf || !pss_ref || !found) {
        Serial.println("[NR] Out of memory for NR SIB1 arena");
        if (interactive_ui) displayError("Out of memory", true);
        free(pss_ref);
        free(arena);
        free(iq_buf);
        free(found);
        return;
    }
    nr_ssb_pss_precompute(pss_ref);

    if (!sdr_hal_begin()) {
        Serial.println("[NR] SDR init failed");
        if (interactive_ui) displayError("SDR init failed", true);
        free(pss_ref);
        free(arena);
        free(iq_buf);
        free(found);
        return;
    }

    float *pss_work = (float *)heap_caps_malloc(NR_SSB_PSS_WORK_FLOATS * sizeof(float),
                                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    bool pss_work_owned = (pss_work != nullptr);
    if (!pss_work) pss_work = (float *)arena;
    Serial.printf("[NR] pss_work=%s (%u B, int_free=%u largest=%u)\n",
                  pss_work_owned ? "DRAM" : "PSRAM",
                  (unsigned)(NR_SSB_PSS_WORK_FLOATS * sizeof(float)),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    const int32_t xtal_ppb = sdr_hal_get_xtal_ppb();
    const int shifts = (xtal_ppb != 0) ? 2 : 4;
    int n_found = 0, n_points = 0;
    bool aborted = false;

    for (size_t bi = 0; bi < sizeof(NR_BANDS) / sizeof(NR_BANDS[0]) && !aborted; bi++) {
        const NrBandDef &b = NR_BANDS[bi];
        if (band > 0) {
            if (b.band != band) continue;
        } else if (target_khz > 0) {
            const int32_t lo = gscn_to_khz(b.first_gscn);
            const int32_t hi = gscn_to_khz(b.last_gscn);
            if (target_khz < lo - 500 || target_khz > hi + 500) continue;
        } else {
            if (!b.na_default) continue;
        }

        for (int g = b.first_gscn; g <= b.last_gscn && !aborted; g += b.step) {
            const int32_t f_khz = gscn_to_khz(g);
            if (f_khz > 2655000) continue;
            if (target_khz > 0 && labs(f_khz - target_khz) > 100) continue;
            if (!sdr_hal_tune_khz(f_khz, xtal_ppb)) continue;
            n_points++;
            if (interactive_ui && ((n_points & 3) == 1 || target_khz > 0)) {
                draw_progress(b.band, f_khz, n_found, "SCAN");
            }
            if (interactive_ui && check(EscPress)) {
                aborted = true;
                break;
            }

            /* Step through 20 ms SSB period (distinct 0.98 ms phases mod 20 ms). */
            const int64_t t_pt = esp_timer_get_time();
            nr_pss_cand_t best = {};
            uint64_t t_best = 0;
            const int64_t period20 = (int64_t)(20ULL * NR_CYC_MS);
            const uint64_t t_base = sdr_hal_cycles64() + 2ULL * NR_CYC_MS;
            for (int k = 0; k < 20; k++) {
                uint64_t t0 = 0;
                const uint32_t *burst_ptr = nullptr;
                int64_t at = (int64_t)t_base + (int64_t)k * (int64_t)(NR_CYC_MS * 98ULL / 100ULL);
                while (at < (int64_t)(sdr_hal_cycles64() + 500ULL * 240ULL)) at += period20;
                if (!sdr_hal_capture_at(16000000U, NR_BURST_N, (uint64_t)at, 4000, &burst_ptr, &t0)) continue;
                nr_pss_hit_t hit;
                if (nr_ssb_pss_search(burst_ptr, (int)NR_BURST_N, 0.0f, b.u, shifts, pss_ref, pss_work, &hit) != 0) {
                    continue;
                }
                for (int r = 0; r < 3; r++) {
                    if (hit.best[r].metric > best.metric) {
                        best = hit.best[r];
                        t_best = t0 + (uint64_t)best.pos_raw * NR_CYC_PER_RAW;
                    }
                }
                yield();
                if (best.metric > 0.25f) break;
            }
            if (target_khz > 0) {
                Serial.printf(
                    "[NR] probe %ld kHz: best=%.3f (nid2=%d cfo=%+.0f Hz) in %ld ms\n",
                    (long)f_khz,
                    best.metric,
                    best.nid2,
                    best.cfo_hz,
                    (long)((esp_timer_get_time() - t_pt) / 1000)
                );
            }
            if (best.metric < NR_PSS_MIN_METRIC) continue;

            Serial.printf("[NR] cand n%d %ld kHz: nid2=%d met=%.3f cfo=%+.0f Hz\n",
                          b.band, (long)f_khz, best.nid2, best.metric, best.cfo_hz);
            if (interactive_ui) draw_progress(b.band, f_khz, n_found, "DECODE");
            NrFoundCell cell;
            if (!decode_hit(f_khz, b.band, b.u, best.nid2, best.cfo_hz, t_best, xtal_ppb,
                            iq_buf, arena, arena_bytes, cell)) {
                continue;
            }
            bool dup = false;
            for (int i = 0; i < n_found; i++) {
                if (found[i].ssb.pci == cell.ssb.pci && labs(found[i].khz - cell.khz) <= 300) {
                    if (cell.sib1 || cell.ssb.signal_db > found[i].ssb.signal_db) found[i] = cell;
                    dup = true;
                    break;
                }
            }
            if (!dup && n_found < NR_MAX_CELLS) {
                found[n_found++] = cell;
                print_cell_serial(cell);
            }
        }
    }

    sdr_hal_end();
    Serial.printf(
        "[NR] Done: %d GSCN point(s), %d cell(s), %.1f s%s\n",
        n_points,
        n_found,
        (double)(esp_timer_get_time() - t_start) / 1e6,
        aborted ? " (aborted)" : ""
    );
    if (interactive_ui) show_results_ui(found, n_found);

    if (pss_work_owned) free(pss_work);
    free(pss_ref);
    free(arena);
    free(iq_buf);
    free(found);
}

void sdr_nr_scan_menu(void) {
    returnToMenu = false;
    std::vector<Option> opts;
    for (;;) {
        opts.clear();
        opts.push_back({"NA (n2/7/41/66)", []() { sdr_nr_scan_run(0, 0, true); }});
        opts.push_back({"n7  (2620-2690)", []() { sdr_nr_scan_run(7, 0, true); }});
        opts.push_back({"n41 (2496-2690)", []() { sdr_nr_scan_run(41, 0, true); }});
        opts.push_back({"n66 (2110-2200)", []() { sdr_nr_scan_run(66, 0, true); }});
        opts.push_back({"n2  (1930-1990)", []() { sdr_nr_scan_run(2, 0, true); }});
        opts.push_back({"n1  (2110-2170)", []() { sdr_nr_scan_run(1, 0, true); }});
        opts.push_back({"n3  (1842-1880)", []() { sdr_nr_scan_run(3, 0, true); }});
        opts.push_back({"n38 (2570-2620)", []() { sdr_nr_scan_run(38, 0, true); }});
        opts.push_back({"n40 (2300-2400)", []() { sdr_nr_scan_run(40, 0, true); }});
        opts.push_back({"Custom MHz...", []() {
                            String v = num_keyboard("", 6, "SSB MHz (1842-2690):");
                            if (!v.length()) return;
                            int32_t khz = (int32_t)lroundf(v.toFloat() * 1000.0f);
                            if (khz < 1842000 || khz > 2690000) {
                                displayError("Range 1842-2690 MHz", true);
                                return;
                            }
                            sdr_nr_scan_run(0, khz, true);
                        }});
        opts.push_back({"Back", []() { returnToMenu = true; }});
        loopOptions(opts, MENU_TYPE_SUBMENU, "5G NR + SIB1 (RX)");
        if (returnToMenu) break;
    }
}

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */
