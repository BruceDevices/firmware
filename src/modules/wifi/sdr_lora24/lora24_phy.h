/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Zero-dependency pure-C11 SX1280 2.4 GHz LoRa / ExpressLRS CSS receiver.
 * Operates directly on packed 10-bit esp-sdr IQ words (I in 19:10, Q in 9:0). */
#ifndef LORA24_PHY_H_
#define LORA24_PHY_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lora24_tables.h"

#define LORA24_RAW_HZ 16000000.0
#define LORA24_MAX_SEGS 6
#define LORA24_MAX_SF 8
#define LORA24_MAX_N (1 << LORA24_MAX_SF)
#define LORA24_ARENA_FLOATS (16 * 1024) /* 64 KB caller arena for up to SF8 */

/* Disjoint raw 10-bit packed capture segments (matches esp-sdr span views). */
typedef struct {
	const uint32_t *words[LORA24_MAX_SEGS];
	uint32_t counts[LORA24_MAX_SEGS];
	unsigned n_segs;
	uint32_t total;
	float fs_hz;
} lora24_iq_view_t;

typedef struct {
	lora24_bw_t bw;
	int sf;               /* 5..8 */
	int cr;               /* 1..4 (used when implicit_header is true) */
	bool implicit_header; /* true for ExpressLRS OTA4/OTA8 */
	int impl_len;         /* payload bytes when implicit_header is true */
	bool impl_has_crc;    /* LoRa CRC-16 present when implicit_header is true */
	bool ldro;            /* low data rate optimization */
	uint8_t sync_word;    /* expected sync word (0x12 private, 0x34 public, 0x00=any) */
	bool check_elrs_crc;  /* if true and impl_len==8, verify ELRS 14-bit CRC */
	uint16_t elrs_crc_init;
	float if_hz;          /* digital IF offset in Hz mixed out before decimation */
	float min_snr_db;     /* preamble detection SNR threshold (default 0 => -9.0 dB) */
} lora24_cfg_t;

typedef struct {
	bool ok;
	bool sync_locked;
	bool crc_valid;
	bool has_crc;
	int sf;
	int cr;
	uint8_t sync_word;
	int payload_len;
	int preamble_syms;
	float cfo_hz;
	float sto_bins;
	float snr_db;
	uint8_t payload[LORA24_MAX_PAYLOAD];
} lora24_rx_pkt_t;

/* Compute total complex baseband samples (at Fs = BW) needed for a packet frame. */
int lora24_packet_syms(int sf, int cr, int payload_len, bool has_crc, bool implicit_hdr, bool ldro);

/* Demodulate a single SX1280/ELRS LoRa frame from packed 10-bit esp-sdr IQ words.
 * arena must hold at least LORA24_ARENA_FLOATS floats (64 KB).
 * Returns 0 if a valid frame decoded (see out->crc_valid), -1 if no valid frame. */
int lora24_rx_decode(const lora24_iq_view_t *iq, const lora24_cfg_t *cfg,
		     float *arena, size_t arena_floats, lora24_rx_pkt_t *out);

#ifndef LORA24_RX_ONLY
/* Reference SX1280 LoRa 16 MS/s IQ synthesizer for host round-trip verification.
 * Strictly compiled out when LORA24_RX_ONLY is defined (ESP32-S3 firmware). */
int lora24_synth_16m(uint32_t *words, int max_words, const lora24_cfg_t *cfg,
		     int preamble_len, const uint8_t *payload, int payload_len,
		     int lead_samples, float cfo_hz, float snr_db, uint32_t *seed);
#endif

#ifdef __cplusplus
}
#endif

#endif /* LORA24_PHY_H_ */
