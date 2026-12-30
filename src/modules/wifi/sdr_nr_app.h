/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bruce 5G NR + SIB1 Passive Scanner (receive-only). */
#ifndef BRUCE_SDR_NR_APP_H
#define BRUCE_SDR_NR_APP_H

#include <stdbool.h>
#include <stdint.h>

#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)

/* Interactive Bruce menu under WiFi -> SDR / 5G NR Scan. */
void sdr_nr_scan_menu(void);

/* Programmatic scan (used by both menu and serial CLI `nr_scan [band|MHz]`).
 * band == 0 && target_khz == 0 scans North American bands (n2, n7, n41, n66).
 * band > 0 scans that single NR band (e.g. 7, 41, 66, 2, 1, 3, 38, 40).
 * target_khz > 0 scans near that single SSB frequency. */
void sdr_nr_scan_run(int band, int32_t target_khz, bool interactive_ui);

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */

#endif /* BRUCE_SDR_NR_APP_H */
