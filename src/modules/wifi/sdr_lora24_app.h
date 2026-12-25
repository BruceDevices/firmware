/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bruce 2.4 GHz SX1280 LoRa / ExpressLRS Passive Scanner (receive-only). */
#ifndef BRUCE_SDR_LORA24_APP_H
#define BRUCE_SDR_LORA24_APP_H

#include <stdbool.h>
#include <stdint.h>

#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)

/* Interactive Bruce submenu under WiFi -> 2.4G LoRa Scan. */
void sdr_lora24_scan_menu(void);

/* Programmatic scan (used by both menu and serial CLI `lora24_scan [elrs|lora|all|MHz]`).
 * mode: 0 = ELRS 500/250 Hz (812.5 kHz SF5/SF6), 1 = SX1280 1625 kHz SF5/SF6, 2 = all.
 * target_khz == 0 sweeps 2404..2476 MHz x 8 digital IF offsets (80 ISM2G4 channels).
 * target_khz > 0 dwells directly on target_khz (16 bursts, if_hz = 0). */
void sdr_lora24_scan_run(int mode, int32_t target_khz, bool interactive_ui);

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */

#endif /* BRUCE_SDR_LORA24_APP_H */
