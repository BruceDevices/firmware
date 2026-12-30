/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* SX1280 2.4 GHz LoRa & ExpressLRS tables, FEC, whitening, and CRCs (pure C11). */
#ifndef LORA24_TABLES_H_
#define LORA24_TABLES_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#define LORA24_MAX_PAYLOAD 255
#define LORA24_ISM_CH_COUNT 80
#define LORA24_ELRS_CRC14_POLY 0x2E57u
#define LORA24_ELRS_CRC16_POLY 0x3D65u
#define LORA24_CCITT_POLY 0x1021u

/* SX1280 2.4 GHz LoRa bandwidths (Hz). */
typedef enum {
	LORA24_BW_203 = 203125,
	LORA24_BW_406 = 406250,
	LORA24_BW_812 = 812500,
	LORA24_BW_1625 = 1625000,
} lora24_bw_t;

/* Coding rate index matching SX1280/gr-lora_sdr header encoding (1=4/5 .. 4=4/8). */
enum {
	LORA24_CR_4_5 = 1,
	LORA24_CR_4_6 = 2,
	LORA24_CR_4_7 = 3,
	LORA24_CR_4_8 = 4,
};

/* ExpressLRS ISM 2.4 GHz channel index (0..79) -> carrier frequency in kHz. */
int32_t lora24_ism_ch_khz(int ch);

/* SX1280/LoRa whitening byte for payload byte offset (0..254). */
uint8_t lora24_whiten_byte(int offset);

/* LoRa Gray demap (gr-lora_sdr) and inverse Gray map (for host test synth). */
uint32_t lora24_gray_demap(uint32_t sym, int sf);
uint32_t lora24_gray_map(uint32_t val, int sf);

/* LoRa Hamming(4/5..4/8) encode/decode.
 * Nibbles are LSB-first bit order matching gr-lora_sdr header/payload nibbles. */
uint8_t lora24_hamming_encode(uint8_t nibble, int cr);
uint8_t lora24_hamming_decode(uint8_t cw, int cr, bool *err_out);

/* Explicit header checksum (5-bit parity over first 3 nibbles, per gr-lora_sdr). */
uint8_t lora24_header_checksum(uint8_t n0, uint8_t n1, uint8_t n2);

/* LoRa payload CRC-16 CCITT (poly 0x1021, init 0x0000, gr-lora_sdr convention). */
uint16_t lora24_crc16_ccitt(const uint8_t *data, int len);
uint16_t lora24_payload_crc16(const uint8_t *payload, int len);

/* ExpressLRS 14-bit CRC (poly 0x2E57) for 8-byte OTA4 frames. */
uint16_t lora24_elrs_crc14(const uint8_t *data, int len, uint16_t init);
bool lora24_elrs_ota4_check_crc(const uint8_t pkt[8], uint16_t crc_init);

/* Diagonal interleaver & deinterleaver (MSB-first symbols of width sf_app, codewords width cr+4).
 * cw must hold sf_app entries; syms must hold (cr+4) entries. */
void lora24_interleave(const uint8_t *cw, int sf_app, int cw_len, uint16_t *syms);
void lora24_deinterleave(const uint16_t *syms, int sf_app, int cw_len, uint8_t *cw);

#ifdef __cplusplus
}
#endif

#endif /* LORA24_TABLES_H_ */
