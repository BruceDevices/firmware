/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR PDCCH Polar codec (TS 38.212 5.3.1, 5.4.1, 7.3.2-7.3.4):
 * iterative SCL-8 decoder (zero recursion, zero heap after init) + reference encoder. */
#ifndef NR_POLAR_H_
#define NR_POLAR_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#define NR_POLAR_N_MAX 512
#define NR_POLAR_L 8
#define NR_POLAR_A_MIN 12
#define NR_POLAR_A_MAX 140
#define NR_POLAR_K_MAX (NR_POLAR_A_MAX + 24)

/* Caller-supplied workspace (~44 KB). May alias LDPC work arena between stages. */
typedef struct {
	float llr[NR_POLAR_L][2 * NR_POLAR_N_MAX];
	uint8_t psum[NR_POLAR_L][2 * NR_POLAR_N_MAX];
	uint8_t u[NR_POLAR_L][NR_POLAR_N_MAX];
	float pm[NR_POLAR_L];
	uint8_t frozen[NR_POLAR_N_MAX];
	uint16_t j_map[NR_POLAR_N_MAX];
	float y_llr[NR_POLAR_N_MAX];
} nr_polar_work_t;

/* Compute CRC24C (poly 0x1B2B117) over A bits preceded by 24 ones (TS 38.212 7.3.2). */
uint32_t nr_polar_crc24c_pdcch(const uint8_t *bits, int a_len);

/* Encode A-bit DCI payload -> E rate-matched bits (scrambled CRC with rnti).
 * Returns 0 on success, -1 on invalid params. */
int nr_polar_pdcch_encode(const uint8_t *dci_bits, int a_len, int e_len, uint16_t rnti,
			  uint8_t *out_bits);

/* Decode E soft LLRs (+ => bit 0, - => bit 1) -> A-bit DCI payload, checked against rnti.
 * Returns 0 on CRC-passing decode, -1 on failure/invalid params. */
int nr_polar_pdcch_decode(const float *e_llr, int e_len, int a_len, uint16_t rnti,
			  nr_polar_work_t *work, uint8_t *dci_out);


#ifdef __cplusplus
}
#endif

#endif /* NR_POLAR_H_ */
