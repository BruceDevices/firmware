/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR slot OFDM demodulator, Type0-PDCCH blind search (DCI 1_0 SI-RNTI),
 * and SIB1 PDSCH receiver (TS 38.211 / 38.212 / 38.213 / 38.214). */
#ifndef NR_PDCCH_PDSCH_H_
#define NR_PDCCH_PDSCH_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nr_ldpc.h"
#include "nr_polar.h"
#include "nr_sib1.h"
#include "nr_tables.h"

#define NR_SI_RNTI 0xFFFFu
#define NR_MAX_SEGMENTS 5

typedef struct {
	const uint32_t *words[NR_MAX_SEGMENTS];
	uint32_t counts[NR_MAX_SEGMENTS];
	unsigned n_segs;
	uint32_t total;
	float fs_hz; /* 16e6f or 40e6f */
} nr_iq_view_t;

typedef struct {
	uint8_t rb_start;
	uint8_t l_rbs;
	uint8_t tdra;
	uint8_t vrb_interleaved;
	uint8_t mcs;
	uint8_t rv;
	uint8_t si_ind;
	uint8_t al;
	uint8_t cce_idx;
	uint16_t reserved;
} nr_dci_1_0_si_t;

typedef struct {
	int pci;
	int scs_common;       /* 15 or 30 kHz */
	int slot_idx;         /* 0..9 (15 kHz) or 0..19 (30 kHz) */
	int dmrs_pos;         /* 2 or 3 (from MIB) */
	int first_sym_c0;     /* CORESET#0 start symbol in slot */
	float freq_off_hz;    /* (f_c0 - f_lo) + cfo_hz */
	float slot_start_raw; /* raw sample index of slot symbol 0 start */
	nr_coreset0_cfg_t c0;
} nr_slot_params_t;

typedef struct {
	bool ok;
	nr_dci_1_0_si_t dci;
	int tbs_bits;
	int ldpc_iters;
	int timing_adj;
	int tb_bytes_len;
	nr_sib1_info_t sib1;
} nr_sib1_result_t;

/* Self-contained 3GPP Gold PRNG (TS 38.211 5.2.1). */
typedef struct {
	uint32_t x1;
	uint32_t x2;
} nr_gold_t;

void nr_gold_init(nr_gold_t *g, uint32_t c_init);
void nr_gold_advance(nr_gold_t *g, int n);
uint8_t nr_gold_bit(nr_gold_t *g);

/* Iterative radix-2 FFT (in-place; interleaved [re, im] pairs). dir: -1 forward, +1 inverse. */
void nr_fft_radix2(float *buf, int n, int dir);

/* Helpers exported for host RF testbench synthesis. */
int nr_pdcch_cce_regs(int n_rb_c0, int n_sym_c0, int pci, int al, int cce_idx,
		      uint16_t *regs_out);
int nr_vrb_to_prb(int vrb, int n_rb_c0, int interleaved);
int nr_dci_1_0_si_parse(const uint8_t *bits, int n_rb_c0, nr_dci_1_0_si_t *out);
int nr_dci_1_0_si_pack(const nr_dci_1_0_si_t *dci, int n_rb_c0, uint8_t *bits_out);

/* Minimum caller arena bytes for nr_decode_sib1_slot() at a given max LDPC lifting size.
 * PDCCH needs: fft(16 KB) + c0_grid(14 KB) + e_llr(7 KB) + polar_work(~48 KB) ~= 85 KB.
 * PDSCH needs: fft(16 KB) + row(4.6 KB) + h_dmrs(9.2 KB) + h_sym(2.3 KB) + g_llr(16 KB)
 *              + ldpc_work(249 * max_zc). */
#define NR_SIB1_ARENA_MIN_BYTES 136000u

/* Full Type0-PDCCH blind search over a raw IQ view using caller-supplied scratch buffers. */
int nr_pdcch_decode_sib1_dci(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			     nr_polar_work_t *polar_work, float *fft_buf,
			     float *c0_grid, float *e_llr,
			     nr_dci_1_0_si_t *dci_out, int *timing_adj_out);

/* Full SIB1 PDSCH demodulation, LDPC BG2 decode, and ASN.1 UPER parse. */
int nr_pdsch_decode_sib1(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			 const nr_dci_1_0_si_t *dci, int timing_adj,
			 nr_ldpc_work_t *ldpc_work, float *fft_buf,
			 float *scratch, int8_t *g_llr,
			 nr_sib1_result_t *res);

/* Convenience wrapper: PDCCH -> PDSCH -> SIB1 using a single shared arena buffer
 * (no large stack allocations; safe on ESP32-S3 FreeRTOS tasks). */
int nr_decode_sib1_slot(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			void *arena, size_t arena_bytes, nr_sib1_result_t *res);


#ifdef __cplusplus
}
#endif

#endif /* NR_PDCCH_PDSCH_H_ */
