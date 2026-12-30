/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Self-contained pure-C11 5G NR SS/PBCH block detector & MIB decoder (TS 38.211 / 38.212 / 38.331).
 * Zero external dependencies (reuses nr_tables.h and nr_pdcch_pdsch.h Gold PRNG & FFT). */
#ifndef NR_SSB_H_
#define NR_SSB_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#define NR_SSB_RAW_HZ 16000000.0f
#define NR_SSB_DEC 6
#define NR_SSB_PSS_TONES 127
#define NR_SSB_TONES 240
#define NR_SSB_POLAR_N 512
#define NR_SSB_PBCH_K 56
#define NR_SSB_PBCH_E 864
#define NR_SSB_PSS_REF_FLOATS (3 * 2048)
#define NR_SSB_PSS_WORK_FLOATS (5 * 1024)
#define NR_SSB_DEC_WORK_FLOATS (9 * 1024)

typedef struct {
	int nid2;          /* 0, 1, or 2 */
	int pos_raw;       /* useful-part PSS start in raw 16 MS/s words */
	float metric;      /* normalized |corr|^2 in [0..1] */
	float cfo_hz;      /* estimated CFO relative to lo_off_hz */
} nr_pss_cand_t;

typedef struct {
	nr_pss_cand_t best[3];
} nr_pss_hit_t;

typedef struct {
	int pci;           /* 0..1007 */
	int ssb_idx;       /* beam index 0..7 */
	int sfn;           /* 0..1023 */
	int kssb;          /* 0..31 (FR1: 15 kHz units; >=24 means no SIB1) */
	int scs;           /* common SCS for SIB1: 15 or 30 kHz */
	int coreset0;      /* 0..15 */
	int ss0;           /* 0..15 */
	int dmrs_pos;      /* 2 or 3 */
	int half;          /* 0 or 1 */
	int pss_raw_pos;   /* refined PSS useful-part start in raw words */
	bool barred;
	bool mib;          /* true iff PBCH CRC24C passed */
	float sss_metric;
	float cfo_hz;      /* total CFO relative to nominal SSB center */
	float signal_db;
	float snr_db;
} nr_ssb_cell_t;

/* NR PSS & SSS m-sequence generators (TS 38.211 7.4.2.2, 7.4.2.3). */
void nr_ssb_mseq(int8_t x[127], int tap, unsigned init);
int nr_ssb_pss_val(int nid2, int k);

/* Precompute the 3 unit-energy 1024-pt forward FFT PSS reference spectra (invariant to u_ssb).
 * ref_fft must hold NR_SSB_PSS_REF_FLOATS floats (24 KB). */
void nr_ssb_pss_precompute(float *ref_fft);

/* Search for NR PSS across a 16 MS/s burst using 1024-pt FFT overlap-save correlation.
 * work_buf must hold at least NR_SSB_PSS_WORK_FLOATS floats (20 KB). */
int nr_ssb_pss_search(const uint32_t *words, int n, float at_off_hz, int u_ssb,
		      int shifts, const float *ref_fft, float *work_buf, nr_pss_hit_t *out);

/* Refine PSS timing/CFO, identify PCI via SSS, and decode PBCH/MIB (8 DMRS hypotheses).
 * work_buf must hold at least NR_SSB_DEC_WORK_FLOATS floats (36 KB).
 * Returns 0: no SSS, 1: SSS only, 2: MIB decoded. */
int nr_ssb_decode(const uint32_t *words, int n, int at_raw, int nid2, float hz,
		  int u_ssb, float *work_buf, nr_ssb_cell_t *out);

/* Reference SSB payload/PBCH/IQ synthesizer for host verification. */
void nr_ssb_synth_16m(uint32_t *words, int n, int pss_raw_pos, int u_ssb,
		      const nr_ssb_cell_t *cfg, float cfo_hz, float snr_db,
		      uint32_t *seed);

#ifdef __cplusplus
}
#endif

#endif /* NR_SSB_H_ */
