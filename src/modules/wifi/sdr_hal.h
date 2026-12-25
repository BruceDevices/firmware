/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reusable ESP32-S3 raw I/Q SDR HAL exposed by modules/wifi/sdr.cpp for Bruce SDR apps
 * (5G NR Scan, future LoRa 2.4 GHz, GNSS/Starlink Ku-LNB, ISS HamTV, etc.). */
#ifndef BRUCE_SDR_HAL_H
#define BRUCE_SDR_HAL_H

#include <stdbool.h>
#include <stdint.h>

#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)

/* Bring up Wi-Fi PHY and take over the radio into Bank 1 (0x3FCC0000, 16380 words). */
bool sdr_hal_begin(void);

/* Release radio, restore AGC/LPF/Wi-Fi state. */
void sdr_hal_end(void);

/* Tune LO to exact kHz with crystal correction in ppb (positive when LO runs high).
 * Uses the 6/5 LO divider below 2210 MHz. Returns false if VCO is out of window. */
bool sdr_hal_tune_khz(int32_t khz, int32_t ppb);

/* Set ESP32-S3 analog baseband LPF capacitor code (0=widest..63, -1=restore PHY auto). */
void sdr_hal_set_lpf(int code);

/* Monotonic 64-bit 240 MHz CPU cycle counter. */
uint64_t sdr_hal_cycles64(void);

/* Cycle-accurate burst capture at rate_hz (16000000 or 40000000 or 80000000) into Bank 1.
 * If at_cyc != 0, waits with interrupts masked up to max_wait_us for cycle counter >= at_cyc.
 * On success sets *words_out to Bank 1 (valid until next capture) and *t0_out to trigger cycle. */
bool sdr_hal_capture_at(uint32_t rate_hz, uint32_t count, uint64_t at_cyc, uint32_t max_wait_us,
                        const uint32_t **words_out, uint64_t *t0_out);

/* Convenience: copy current Bank 1 burst into caller buffer safely while CPU owns Bank 1. */
bool sdr_hal_capture_copy_at(uint32_t rate_hz, uint32_t count, uint64_t at_cyc, uint32_t max_wait_us,
                             uint32_t *dst, uint64_t *t0_out);

/* Read/write crystal correction (ppb) persisted in NVS ("nr_xtal"). */
int32_t sdr_hal_get_xtal_ppb(void);
void sdr_hal_set_xtal_ppb(int32_t ppb);

#endif /* !BRUCE_IQ_RECORD_UNAVAILABLE */

#endif /* BRUCE_SDR_HAL_H */
