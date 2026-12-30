/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR LDPC Base Graph 2 codec (TS 38.212 5.2.2, 5.3.2, 5.4.2, 7.2):
 * layered normalized min-sum (NMS) decoder + reference encoder + TB segmentation/CRC. */
#ifndef NR_LDPC_H_
#define NR_LDPC_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NR_LDPC_MAX_ZC 384
#define NR_LDPC_MAX_ITERS 25

/* Bytes required in backing arena for a given max lifting size z_c. */
#define NR_LDPC_WORK_BYTES(zc) ((size_t)(zc) * (52u * sizeof(int16_t) + 197u * sizeof(int8_t)))

typedef struct {
	int tbs_bits;
	int tb_crc_bits;  /* 16 if TBS <= 3824 else 24 (TS 38.212 7.2.1) */
	int c_cbs;        /* number of code blocks */
	int cb_crc_bits;  /* 0 if c_cbs == 1 else 24 */
	int k_prime;      /* info + CRC bits per code block */
	int k_b;          /* 6, 8, 9, or 10 */
	int z_c;          /* lifting size (2..384) */
	int i_ls;         /* lifting set index (0..7) */
	int k_full;       /* 10 * z_c */
	int filler_bits;  /* k_full - k_prime */
	int n_cb;         /* 50 * z_c (shortened circular buffer) */
} nr_ldpc_cfg_t;

/* Pointer-backed decoder workspace sized to caller arena (up to Z_c = 384). */
typedef struct {
	int16_t *v_llr;    /* 52 * max_zc */
	int8_t *edge_msg;  /* 197 * max_zc */
	int max_zc;
} nr_ldpc_work_t;

/* Initialize work pointers from a caller-provided arena (aligned >= 2 bytes).
 * Returns max supported lifting size (>0), or -1 if buf is too small. */
int nr_ldpc_work_init(nr_ldpc_work_t *w, void *buf, size_t buf_bytes);

/* CRC24A (0x1864CFB) and CRC24B (0x1800063) and CRC16 (0x11021) */
uint32_t nr_crc24a(const uint8_t *bits, int len);
uint32_t nr_crc24b(const uint8_t *bits, int len);
uint16_t nr_crc16(const uint8_t *bits, int len);

/* Compute BG2 code block segmentation parameters for a TB of tbs_bits. */
int nr_ldpc_bg2_params(int tbs_bits, nr_ldpc_cfg_t *cfg);

/* Encode one BG2 code block: in[0..10*Z_c-1] (0/1, filler bits 0) -> out_cb[0..50*Z_c-1]
 * (with first 2*Z_c systematic bits already punctured/removed, matching circular buffer). */
int nr_ldpc_bg2_encode(const uint8_t *in_u, const nr_ldpc_cfg_t *cfg, uint8_t *out_cb);

/* Rate-match one encoded CB (50*Z_c) with QPSK interleaving (Qm=2) -> E bits. */
int nr_ldpc_rate_match(const uint8_t *cb, const nr_ldpc_cfg_t *cfg, int rv, int qm,
		       int e_len, uint8_t *out_e);

/* Rate-recover E soft LLRs (+ => bit 0, - => bit 1) into work->v_llr[0..52*Z_c-1]. */
int nr_ldpc_rate_recover(const int8_t *e_llr, int e_len, const nr_ldpc_cfg_t *cfg, int rv,
			 int qm, nr_ldpc_work_t *work);

/* Decode BG2 code block in work->v_llr using layered NMS (alpha=0.75).
 * Writes decoded systematic bits [0..k_prime-1] into out_bits.
 * Returns iteration count (1..max_iters) on parity pass, or -1 if unconverged. */
int nr_ldpc_bg2_decode(const nr_ldpc_cfg_t *cfg, int max_iters, nr_ldpc_work_t *work,
		       uint8_t *out_bits);

/* Full PDSCH transport block encode (CRC + seg + BG2 + rate-match) for host tests. */
int nr_pdsch_tb_encode(const uint8_t *tb_bits, int tbs_bits, int rv, int qm, int g_len,
		       uint8_t *out_bits);

/* Full PDSCH transport block decode (rate-recover + BG2 + deseg + CRC check).
 * out_bytes receives packed MSB-first TB bytes ((tbs_bits + 7) / 8).
 * Returns max LDPC iterations used (>=1) on success, -1 on failure. */
int nr_pdsch_tb_decode(const int8_t *g_llr, int g_len, int tbs_bits, int rv, int qm,
		       int max_iters, nr_ldpc_work_t *work, uint8_t *out_bytes);


#ifdef __cplusplus
}
#endif

#endif /* NR_LDPC_H_ */
