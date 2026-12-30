/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Verified SX1280 2.4 GHz LoRa & ExpressLRS tables, FEC, whitening, and CRCs.
 * Whitening table, Gray map, Hamming LUTs, header checksum, and CRC-16 match
 * tapparelj/gr-lora_sdr; ELRS 14-bit CRC and ISM2G4 grid match ExpressLRS 3.x. */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#define LORA24_RX_ONLY 1
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "lora24_tables.h"

/* Exact 255-byte LoRa whitening sequence (gr-lora_sdr lib/tables.h). */
static const uint8_t g_whiten_seq[255] = {
	0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE1, 0xC2, 0x85, 0x0B, 0x17, 0x2F, 0x5E, 0xBC, 0x78, 0xF1, 0xE3,
	0xC6, 0x8D, 0x1A, 0x34, 0x68, 0xD0, 0xA0, 0x40, 0x80, 0x01, 0x02, 0x04, 0x08, 0x11, 0x23, 0x47,
	0x8E, 0x1C, 0x38, 0x71, 0xE2, 0xC4, 0x89, 0x12, 0x25, 0x4B, 0x97, 0x2E, 0x5C, 0xB8, 0x70, 0xE0,
	0xC0, 0x81, 0x03, 0x06, 0x0C, 0x19, 0x32, 0x64, 0xC9, 0x92, 0x24, 0x49, 0x93, 0x26, 0x4D, 0x9B,
	0x37, 0x6E, 0xDC, 0xB9, 0x72, 0xE4, 0xC8, 0x90, 0x20, 0x41, 0x82, 0x05, 0x0A, 0x15, 0x2B, 0x56,
	0xAD, 0x5B, 0xB6, 0x6D, 0xDA, 0xB5, 0x6B, 0xD6, 0xAC, 0x59, 0xB2, 0x65, 0xCB, 0x96, 0x2C, 0x58,
	0xB0, 0x61, 0xC3, 0x87, 0x0F, 0x1F, 0x3E, 0x7D, 0xFB, 0xF6, 0xED, 0xDB, 0xB7, 0x6F, 0xDE, 0xBD,
	0x7A, 0xF5, 0xEB, 0xD7, 0xAE, 0x5D, 0xBA, 0x74, 0xE8, 0xD1, 0xA2, 0x44, 0x88, 0x10, 0x21, 0x43,
	0x86, 0x0D, 0x1B, 0x36, 0x6C, 0xD8, 0xB1, 0x63, 0xC7, 0x8F, 0x1E, 0x3C, 0x79, 0xF3, 0xE7, 0xCE,
	0x9C, 0x39, 0x73, 0xE6, 0xCC, 0x98, 0x31, 0x62, 0xC5, 0x8B, 0x16, 0x2D, 0x5A, 0xB4, 0x69, 0xD2,
	0xA4, 0x48, 0x91, 0x22, 0x45, 0x8A, 0x14, 0x29, 0x52, 0xA5, 0x4A, 0x95, 0x2A, 0x54, 0xA9, 0x53,
	0xA7, 0x4E, 0x9D, 0x3B, 0x77, 0xEE, 0xDD, 0xBB, 0x76, 0xEC, 0xD9, 0xB3, 0x67, 0xCF, 0x9E, 0x3D,
	0x7B, 0xF7, 0xEF, 0xDF, 0xBF, 0x7E, 0xFD, 0xFA, 0xF4, 0xE9, 0xD3, 0xA6, 0x4C, 0x99, 0x33, 0x66,
	0xCD, 0x9A, 0x35, 0x6A, 0xD4, 0xA8, 0x51, 0xA3, 0x46, 0x8C, 0x18, 0x30, 0x60, 0xC1, 0x83, 0x07,
	0x0E, 0x1D, 0x3A, 0x75, 0xEA, 0xD5, 0xAA, 0x55, 0xAB, 0x57, 0xAF, 0x5F, 0xBE, 0x7C, 0xF9, 0xF2,
	0xE5, 0xCA, 0x94, 0x28, 0x50, 0xA1, 0x42, 0x84, 0x09, 0x13, 0x27, 0x4F, 0x9F, 0x3F, 0x7F
};

/* Hamming codewords [d0 d1 d2 d3 | p0 p1 p2 p3] (gr-lora_sdr hamming_dec_impl.cc). */
static const uint8_t g_hamming_lut8[16] = {
	0, 23, 45, 58, 78, 89, 99, 116, 139, 156, 166, 177, 197, 210, 232, 255
};

static const uint8_t g_hamming_lut5[16] = {
	0, 24, 40, 48, 72, 80, 96, 120, 136, 144, 160, 184, 192, 216, 232, 240
};

int32_t lora24_ism_ch_khz(int ch)
{
	if (ch < 0 || ch >= LORA24_ISM_CH_COUNT) return -1;
	return 2400400 + ch * 1000;
}

uint8_t lora24_whiten_byte(int offset)
{
	if (offset < 0 || offset >= 255) return 0u;
	return g_whiten_seq[offset];
}

uint32_t lora24_gray_demap(uint32_t sym, int sf)
{
	const uint32_t mask = (1u << sf) - 1u;
	uint32_t x = sym & mask;
	uint32_t out = x;
	for (int j = 1; j < sf; j++) out ^= (x >> j);
	return (out + 1u) & mask;
}

uint32_t lora24_gray_map(uint32_t val, int sf)
{
	const uint32_t mask = (1u << sf) - 1u;
	uint32_t g = (val - 1u) & mask;
	return (g ^ (g >> 1)) & mask;
}

static uint8_t rev4(uint8_t v)
{
	return (uint8_t)(((v & 1u) << 3) | ((v & 2u) << 1) | ((v & 4u) >> 1) | ((v & 8u) >> 3));
}

static int parity8(uint8_t v)
{
	v ^= (uint8_t)(v >> 4);
	v ^= (uint8_t)(v >> 2);
	v ^= (uint8_t)(v >> 1);
	return (int)(v & 1u);
}

uint8_t lora24_hamming_encode(uint8_t nibble, int cr)
{
	if (cr < 1 || cr > 4) return 0u;
	/* gr-lora_sdr orders data bits in nibble MSB-first as [d3 d2 d1 d0]. */
	const uint8_t idx = rev4((uint8_t)(nibble & 0x0Fu));
	const int cw_len = cr + 4;
	const uint8_t full = (cr == 1) ? g_hamming_lut5[idx] : g_hamming_lut8[idx];
	return (uint8_t)(full >> (8 - cw_len));
}

uint8_t lora24_hamming_decode(uint8_t cw, int cr, bool *err_out)
{
	if (err_out) *err_out = false;
	if (cr < 1 || cr > 4) {
		if (err_out) *err_out = true;
		return 0u;
	}
	const int cw_len = cr + 4;
	uint8_t b[8] = {0};
	for (int i = 0; i < cw_len; i++) {
		b[i] = (uint8_t)((cw >> (cw_len - 1 - i)) & 1u);
	}
	uint8_t nib = (uint8_t)((b[3] << 3) | (b[2] << 2) | (b[1] << 1) | b[0]);

	if (cr == 1) {
		if (err_out && (parity8((uint8_t)(cw & 0x1Fu)) != 0)) *err_out = true;
		return nib;
	}
	if (cr == 2) {
		const int s0 = b[0] ^ b[1] ^ b[2] ^ b[4];
		const int s1 = b[1] ^ b[2] ^ b[3] ^ b[5];
		if (err_out && (s0 | s1)) *err_out = true;
		return nib;
	}
	if (cr == 4 && parity8(cw) == 0) {
		/* Even parity: either 0 errors or uncorrectable 2-bit error. */
		const int s0 = b[0] ^ b[1] ^ b[2] ^ b[4];
		const int s1 = b[1] ^ b[2] ^ b[3] ^ b[5];
		const int s2 = b[0] ^ b[1] ^ b[3] ^ b[6];
		if (err_out && (s0 | s1 | s2)) *err_out = true;
		return nib;
	}
	const int s0 = b[0] ^ b[1] ^ b[2] ^ b[4];
	const int s1 = b[1] ^ b[2] ^ b[3] ^ b[5];
	const int s2 = b[0] ^ b[1] ^ b[3] ^ b[6];
	const int synd = s0 | (s1 << 1) | (s2 << 2);
	switch (synd) {
	case 5: nib ^= 0x01u; break; /* d0 -> b[0] -> LSB of nib */
	case 7: nib ^= 0x02u; break; /* d1 -> b[1] */
	case 3: nib ^= 0x04u; break; /* d2 -> b[2] */
	case 6: nib ^= 0x08u; break; /* d3 -> b[3] -> MSB of nib */
	default: break;
	}
	return nib;
}

uint8_t lora24_header_checksum(uint8_t n0, uint8_t n1, uint8_t n2)
{
	const int c4 = ((n0 >> 3) ^ (n0 >> 2) ^ (n0 >> 1) ^ n0) & 1;
	const int c3 = ((n0 >> 3) ^ (n1 >> 3) ^ (n1 >> 2) ^ (n1 >> 1) ^ n2) & 1;
	const int c2 = ((n0 >> 2) ^ (n1 >> 3) ^ n1 ^ (n2 >> 3) ^ (n2 >> 1)) & 1;
	const int c1 = ((n0 >> 1) ^ (n1 >> 2) ^ n1 ^ (n2 >> 2) ^ (n2 >> 1) ^ n2) & 1;
	const int c0 = (n0 ^ (n1 >> 1) ^ (n2 >> 3) ^ (n2 >> 2) ^ (n2 >> 1) ^ n2) & 1;
	return (uint8_t)((c4 << 4) | (c3 << 3) | (c2 << 2) | (c1 << 1) | c0);
}

uint16_t lora24_crc16_ccitt(const uint8_t *data, int len)
{
	uint16_t crc = 0x0000u;
	if (!data || len <= 0) return crc;
	for (int i = 0; i < len; i++) {
		uint8_t b = data[i];
		for (int j = 0; j < 8; j++) {
			if ((((crc & 0x8000u) >> 8) ^ (b & 0x80u)) != 0u) {
				crc = (uint16_t)((crc << 1) ^ LORA24_CCITT_POLY);
			} else {
				crc = (uint16_t)(crc << 1);
			}
			b = (uint8_t)(b << 1);
		}
	}
	return crc;
}

uint16_t lora24_payload_crc16(const uint8_t *payload, int len)
{
	if (!payload || len < 2) return 0u;
	uint16_t crc = lora24_crc16_ccitt(payload, len - 2);
	crc ^= (uint16_t)payload[len - 1];
	crc ^= (uint16_t)((uint16_t)payload[len - 2] << 8);
	return crc;
}

uint16_t lora24_elrs_crc14(const uint8_t *data, int len, uint16_t init)
{
	uint16_t crc = init & 0x3FFFu;
	if (!data || len <= 0) return crc;
	for (int i = 0; i < len; i++) {
		crc ^= (uint16_t)((uint16_t)data[i] << 6);
		for (int j = 0; j < 8; j++) {
			if (crc & 0x2000u) {
				crc = (uint16_t)(((crc << 1) ^ LORA24_ELRS_CRC14_POLY) & 0x3FFFu);
			} else {
				crc = (uint16_t)((crc << 1) & 0x3FFFu);
			}
		}
	}
	return crc & 0x3FFFu;
}

bool lora24_elrs_ota4_check_crc(const uint8_t pkt[8], uint16_t crc_init)
{
	if (!pkt) return false;
	uint8_t buf[7];
	buf[0] = (uint8_t)(pkt[0] & 0x03u);
	for (int i = 1; i < 7; i++) buf[i] = pkt[i];
	const uint16_t rx = (uint16_t)((((uint16_t)(pkt[0] >> 2)) << 8) | pkt[7]);
	return rx == lora24_elrs_crc14(buf, 7, crc_init);
}

void lora24_deinterleave(const uint16_t *syms, int sf_app, int cw_len, uint8_t *cw)
{
	for (int r = 0; r < sf_app; r++) cw[r] = 0u;
	for (int i = 0; i < cw_len; i++) {
		for (int j = 0; j < sf_app; j++) {
			const uint8_t bit = (uint8_t)((syms[i] >> (sf_app - 1 - j)) & 1u);
			int row = (i - j - 1) % sf_app;
			if (row < 0) row += sf_app;
			cw[row] |= (uint8_t)(bit << (cw_len - 1 - i));
		}
	}
}

void lora24_interleave(const uint8_t *cw, int sf_app, int cw_len, uint16_t *syms)
{
	for (int i = 0; i < cw_len; i++) syms[i] = 0u;
	for (int i = 0; i < cw_len; i++) {
		for (int j = 0; j < sf_app; j++) {
			int row = (i - j - 1) % sf_app;
			if (row < 0) row += sf_app;
			const uint16_t bit = (uint16_t)((cw[row] >> (cw_len - 1 - i)) & 1u);
			syms[i] |= (uint16_t)(bit << (sf_app - 1 - j));
		}
	}
}
#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
