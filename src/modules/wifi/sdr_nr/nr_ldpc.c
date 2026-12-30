/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR LDPC Base Graph 2 codec (TS 38.212 5.2.2, 5.3.2, 5.4.2, 7.2). */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "nr_ldpc.h"
#include "nr_tables.h"

#include <stdlib.h>
#include <string.h>

static uint32_t crc_bits_u32(const uint8_t *bits, int len, uint32_t poly, int width)
{
	uint32_t crc = 0u;
	const uint32_t mask = (1u << width) - 1u;
	const uint32_t msb_shift = (uint32_t)(width - 1);
	/* Direct-LFSR form (msb ^ bit) already accounts for the x^width factor. */
	for (int i = 0; i < len; i++) {
		const uint32_t msb = (crc >> msb_shift) & 1u;
		crc = (crc << 1) & mask;
		if (msb ^ (uint32_t)(bits[i] & 1u)) crc ^= (poly & mask);
	}
	return crc & mask;
}

int nr_ldpc_work_init(nr_ldpc_work_t *w, void *buf, size_t buf_bytes)
{
	if (!w || !buf) return -1;
	const size_t per_zc = 52u * sizeof(int16_t) + 197u * sizeof(int8_t);
	int max_zc = (int)(buf_bytes / per_zc);
	if (max_zc > NR_LDPC_MAX_ZC) max_zc = NR_LDPC_MAX_ZC;
	if (max_zc < 2) return -1;
	w->v_llr = (int16_t *)buf;
	w->edge_msg = (int8_t *)(w->v_llr + 52 * max_zc);
	w->max_zc = max_zc;
	return max_zc;
}

uint32_t nr_crc24a(const uint8_t *bits, int len)
{
	return crc_bits_u32(bits, len, 0x1864CFBu, 24);
}

uint32_t nr_crc24b(const uint8_t *bits, int len)
{
	return crc_bits_u32(bits, len, 0x1800063u, 24);
}

uint16_t nr_crc16(const uint8_t *bits, int len)
{
	return (uint16_t)crc_bits_u32(bits, len, 0x11021u, 16);
}

int nr_ldpc_bg2_params(int tbs_bits, nr_ldpc_cfg_t *cfg)
{
	if (!cfg || tbs_bits <= 0) return -1;
	memset(cfg, 0, sizeof(*cfg));
	cfg->tbs_bits = tbs_bits;
	cfg->tb_crc_bits = (tbs_bits > 3824) ? 24 : 16;
	const int b = tbs_bits + cfg->tb_crc_bits;

	if (b <= 3840) {
		cfg->c_cbs = 1;
		cfg->cb_crc_bits = 0;
		cfg->k_prime = b;
	} else {
		cfg->cb_crc_bits = 24;
		cfg->c_cbs = (b + 3815) / 3816;
		cfg->k_prime = (b + cfg->c_cbs * 24 + cfg->c_cbs - 1) / cfg->c_cbs;
	}

	if (b > 640) cfg->k_b = 10;
	else if (b > 560) cfg->k_b = 9;
	else if (b > 192) cfg->k_b = 8;
	else cfg->k_b = 6;

	int found = -1;
	for (int i = 0; i < NR_LDPC_NOF_LS; i++) {
		if (cfg->k_b * (int)nr_ldpc_ls_vals[i] >= cfg->k_prime) {
			found = i;
			break;
		}
	}
	if (found < 0) return -1;
	cfg->z_c = (int)nr_ldpc_ls_vals[found];
	cfg->i_ls = (int)nr_ldpc_ls_ils[found];
	cfg->k_full = NR_LDPC_BG2_K * cfg->z_c;
	cfg->filler_bits = cfg->k_full - cfg->k_prime;
	cfg->n_cb = NR_LDPC_BG2_N_SHORT * cfg->z_c;
	return 0;
}

static void xor_shifted_block(uint8_t *dst, const uint8_t *src, int z_c, int shift)
{
	const int s = shift % z_c;
	for (int z = 0; z < z_c; z++) {
		int idx = z + s;
		if (idx >= z_c) idx -= z_c;
		dst[z] ^= src[idx];
	}
}

int nr_ldpc_bg2_encode(const uint8_t *in_u, const nr_ldpc_cfg_t *cfg, uint8_t *out_cb)
{
	uint8_t cw[NR_LDPC_BG2_N * NR_LDPC_MAX_ZC];
	uint8_t lam[4][NR_LDPC_MAX_ZC];
	if (!in_u || !cfg || !out_cb) return -1;
	const int z_c = cfg->z_c;
	const int ils = cfg->i_ls;
	if (z_c <= 0 || z_c > NR_LDPC_MAX_ZC || ils < 0 || ils >= NR_LDPC_NOF_ILS) return -1;

	memset(cw, 0, (size_t)(NR_LDPC_BG2_N * z_c));
	memcpy(cw, in_u, (size_t)(NR_LDPC_BG2_K * z_c));
	memset(lam, 0, sizeof(lam));

	/* Accumulate systematic contribution to core rows 0..3. */
	for (int r = 0; r < 4; r++) {
		for (int e = nr_ldpc_bg2_row_start[r]; e < nr_ldpc_bg2_row_start[r + 1]; e++) {
			const int col = nr_ldpc_bg2_edge_col[e];
			if (col >= 10) continue;
			xor_shifted_block(lam[r], cw + col * z_c, z_c, nr_ldpc_bg2_shift[ils][e]);
		}
	}

	/* Solve p0 (col 10) from sum of core rows 0..3 (double-diagonal cancels p1, p2, p3). */
	uint8_t sum_lam[NR_LDPC_MAX_ZC];
	for (int z = 0; z < z_c; z++) {
		sum_lam[z] = (uint8_t)(lam[0][z] ^ lam[1][z] ^ lam[2][z] ^ lam[3][z]);
	}
	uint8_t *p0 = cw + 10 * z_c;
	uint8_t *p1 = cw + 11 * z_c;
	uint8_t *p2 = cw + 12 * z_c;
	uint8_t *p3 = cw + 13 * z_c;
	if (ils == 3 || ils == 7) {
		memcpy(p0, sum_lam, (size_t)z_c);
		for (int z = 0; z < z_c; z++) {
			const int s1 = (z + 1) % z_c;
			p1[z] = (uint8_t)(lam[0][z] ^ p0[s1]);
			p2[z] = (uint8_t)(lam[1][z] ^ p1[z]);
			p3[z] = (uint8_t)(lam[3][z] ^ p0[s1]);
		}
	} else {
		for (int z = 0; z < z_c; z++) p0[(z + 1) % z_c] = sum_lam[z];
		for (int z = 0; z < z_c; z++) {
			p1[z] = (uint8_t)(lam[0][z] ^ p0[z]);
			p2[z] = (uint8_t)(lam[1][z] ^ p1[z]);
			p3[z] = (uint8_t)(lam[3][z] ^ p0[z]);
		}
	}

	/* Compute extension parity rows 4..41 (identity diagonal at col 10 + r, shift 0). */
	for (int r = 4; r < NR_LDPC_BG2_M; r++) {
		uint8_t *pr = cw + (10 + r) * z_c;
		for (int e = nr_ldpc_bg2_row_start[r]; e < nr_ldpc_bg2_row_start[r + 1]; e++) {
			const int col = nr_ldpc_bg2_edge_col[e];
			if (col == 10 + r) continue;
			xor_shifted_block(pr, cw + col * z_c, z_c, nr_ldpc_bg2_shift[ils][e]);
		}
	}

	/* Circular buffer omits first 2*Z_c punctured systematic bits. */
	memcpy(out_cb, cw + 2 * z_c, (size_t)(NR_LDPC_BG2_N_SHORT * z_c));
	return 0;
}

static int ldpc_bg2_k0(const nr_ldpc_cfg_t *cfg, int rv)
{
	static const int shift_bg2[4] = {0, 13, 25, 43};
	if (rv < 0 || rv > 3) return 0;
	/* N_cb == 50 * Z_c == block_length (no LBRM), so floor(shift * N_cb / (50*Z_c)) == shift. */
	return shift_bg2[rv] * cfg->z_c;
}

int nr_ldpc_rate_match(const uint8_t *cb, const nr_ldpc_cfg_t *cfg, int rv, int qm,
		       int e_len, uint8_t *out_e)
{
	if (!cb || !cfg || !out_e || e_len <= 0 || qm <= 0 || (e_len % qm) != 0) return -1;
	const int n_cb = cfg->n_cb;
	const int sys_len = 8 * cfg->z_c;
	const int f_start = sys_len - cfg->filler_bits;
	const int f_end = sys_len;
	const int k0 = ldpc_bg2_k0(cfg, rv);
	const int rows = e_len / qm;

	int src = k0;
	for (int i = 0; i < e_len; i++) {
		while (src >= f_start && src < f_end) {
			src = f_end;
			if (src >= n_cb) src = 0;
		}
		/* Bit interleaver: write row-wise (i = j*rows + r) -> output at r*qm + j. */
		const int j = i / rows;
		const int r = i % rows;
		out_e[r * qm + j] = cb[src];
		src++;
		if (src >= n_cb) src = 0;
	}
	return 0;
}

static inline int16_t clamp_i16(int32_t v, int32_t lim)
{
	if (v > lim) return (int16_t)lim;
	if (v < -lim) return (int16_t)-lim;
	return (int16_t)v;
}

static inline int8_t clamp_i8(int32_t v)
{
	if (v > 127) return 127;
	if (v < -127) return -127;
	return (int8_t)v;
}

int nr_ldpc_rate_recover(const int8_t *e_llr, int e_len, const nr_ldpc_cfg_t *cfg, int rv,
			 int qm, nr_ldpc_work_t *work)
{
	if (!e_llr || !cfg || !work || !work->v_llr || e_len <= 0 || qm <= 0 ||
	    (e_len % qm) != 0 || cfg->z_c > work->max_zc) return -1;
	const int z_c = cfg->z_c;
	const int n_cb = cfg->n_cb;
	const int sys_len = 8 * z_c;
	const int f_start = sys_len - cfg->filler_bits;
	const int f_end = sys_len;
	const int k0 = ldpc_bg2_k0(cfg, rv);
	const int rows = e_len / qm;

	memset(work->v_llr, 0, (size_t)(NR_LDPC_BG2_N * z_c) * sizeof(int16_t));
	int dst = k0;
	for (int i = 0; i < e_len; i++) {
		while (dst >= f_start && dst < f_end) {
			dst = f_end;
			if (dst >= n_cb) dst = 0;
		}
		const int j = i / rows;
		const int r = i % rows;
		const int pos = 2 * z_c + dst;
		work->v_llr[pos] = clamp_i16((int32_t)work->v_llr[pos] + (int32_t)e_llr[r * qm + j], 1024);
		dst++;
		if (dst >= n_cb) dst = 0;
	}
	/* Filler bits are known 0 (+1024). Punctured cols [0..2*Z_c-1] stay 0. */
	for (int i = cfg->k_prime; i < cfg->k_full; i++) {
		work->v_llr[i] = 1024;
	}
	return 0;
}

static bool bg2_check_parity(const nr_ldpc_cfg_t *cfg, const int16_t *v_llr)
{
	const int z_c = cfg->z_c;
	const int ils = cfg->i_ls;
	for (int r = 0; r < NR_LDPC_BG2_M; r++) {
		const int e0 = nr_ldpc_bg2_row_start[r];
		const int e1 = nr_ldpc_bg2_row_start[r + 1];
		for (int z = 0; z < z_c; z++) {
			uint8_t syn = 0;
			for (int e = e0; e < e1; e++) {
				const int col = nr_ldpc_bg2_edge_col[e];
				int idx = z + ((int)nr_ldpc_bg2_shift[ils][e] % z_c);
				if (idx >= z_c) idx -= z_c;
				if (v_llr[col * z_c + idx] < 0) syn ^= 1;
			}
			if (syn) return false;
		}
	}
	return true;
}

static void bg2_process_row(int r, const nr_ldpc_cfg_t *cfg, int16_t *v_llr, int8_t *edge_msg)
{
	const int z_c = cfg->z_c;
	const int ils = cfg->i_ls;
	const int e0 = nr_ldpc_bg2_row_start[r];
	const int e1 = nr_ldpc_bg2_row_start[r + 1];
	const int deg = e1 - e0;
	int16_t ext[12];
	int s_arr[12];

	for (int k = 0; k < deg; k++) {
		s_arr[k] = (int)nr_ldpc_bg2_shift[ils][e0 + k] % z_c;
	}
	for (int z = 0; z < z_c; z++) {
		int32_t min1 = 0x7FFF;
		int32_t min2 = 0x7FFF;
		int min_k = 0;
		uint8_t sign_all = 0;
		for (int k = 0; k < deg; k++) {
			const int col = nr_ldpc_bg2_edge_col[e0 + k];
			int idx = z + s_arr[k];
			if (idx >= z_c) idx -= z_c;
			const int16_t v = v_llr[col * z_c + idx];
			const int8_t old_m = edge_msg[(e0 + k) * z_c + z];
			const int16_t ex = (int16_t)(v - (int16_t)old_m);
			ext[k] = ex;
			const int32_t a = ex < 0 ? -ex : ex;
			if (ex < 0) sign_all ^= 1;
			if (a < min1) {
				min2 = min1;
				min1 = a;
				min_k = k;
			} else if (a < min2) {
				min2 = a;
			}
		}
		/* Normalized min-sum scale alpha = 0.75 (3/4). */
		const int32_t n1 = (min1 * 3) >> 2;
		const int32_t n2 = (min2 * 3) >> 2;
		for (int k = 0; k < deg; k++) {
			const int col = nr_ldpc_bg2_edge_col[e0 + k];
			int idx = z + s_arr[k];
			if (idx >= z_c) idx -= z_c;
			const uint8_t s = (uint8_t)(sign_all ^ (ext[k] < 0 ? 1 : 0));
			const int32_t mag = (k == min_k) ? n2 : n1;
			const int8_t new_m = clamp_i8(s ? -mag : mag);
			edge_msg[(e0 + k) * z_c + z] = new_m;
			v_llr[col * z_c + idx] = clamp_i16((int32_t)ext[k] + (int32_t)new_m, 1024);
		}
	}
}

int nr_ldpc_bg2_decode(const nr_ldpc_cfg_t *cfg, int max_iters, nr_ldpc_work_t *work,
		       uint8_t *out_bits)
{
	if (!cfg || !work || !work->v_llr || !work->edge_msg || !out_bits || max_iters <= 0) {
		return -1;
	}
	const int z_c = cfg->z_c;
	if (z_c <= 0 || z_c > work->max_zc) return -1;

	memset(work->edge_msg, 0, (size_t)(NR_LDPC_BG2_EDGES * z_c));
	for (int iter = 1; iter <= max_iters; iter++) {
		for (int r = 0; r < NR_LDPC_BG2_M; r++) {
			bg2_process_row(r, cfg, work->v_llr, work->edge_msg);
		}
		if (bg2_check_parity(cfg, work->v_llr)) {
			for (int i = 0; i < cfg->k_prime; i++) {
				out_bits[i] = (uint8_t)(work->v_llr[i] < 0 ? 1 : 0);
			}
			return iter;
		}
	}
	return -1;
}

int nr_pdsch_tb_encode(const uint8_t *tb_bits, int tbs_bits, int rv, int qm, int g_len,
		       uint8_t *out_bits)
{
	nr_ldpc_cfg_t cfg;
	uint8_t u[NR_LDPC_BG2_K * NR_LDPC_MAX_ZC];
	uint8_t cb[NR_LDPC_BG2_N_SHORT * NR_LDPC_MAX_ZC];
	if (!tb_bits || !out_bits || nr_ldpc_bg2_params(tbs_bits, &cfg) != 0) return -1;
	if (cfg.c_cbs != 1) return -1; /* SIB1 fits in 1 CB (TBS <= 3824). */

	memset(u, 0, (size_t)cfg.k_full);
	memcpy(u, tb_bits, (size_t)tbs_bits);
	if (cfg.tb_crc_bits == 16) {
		const uint16_t crc = nr_crc16(tb_bits, tbs_bits);
		for (int i = 0; i < 16; i++) u[tbs_bits + i] = (uint8_t)((crc >> (15 - i)) & 1u);
	} else {
		const uint32_t crc = nr_crc24a(tb_bits, tbs_bits);
		for (int i = 0; i < 24; i++) u[tbs_bits + i] = (uint8_t)((crc >> (23 - i)) & 1u);
	}
	if (nr_ldpc_bg2_encode(u, &cfg, cb) != 0) return -1;
	return nr_ldpc_rate_match(cb, &cfg, rv, qm, g_len, out_bits);
}

int nr_pdsch_tb_decode(const int8_t *g_llr, int g_len, int tbs_bits, int rv, int qm,
		       int max_iters, nr_ldpc_work_t *work, uint8_t *out_bytes)
{
	nr_ldpc_cfg_t cfg;
	/* Reuse edge_msg as output bit buffer: nr_ldpc_bg2_decode only writes out_bits after parity passes. */
	if (!g_llr || !work || !work->edge_msg || !out_bytes || nr_ldpc_bg2_params(tbs_bits, &cfg) != 0) return -1;
	uint8_t *bits = (uint8_t *)work->edge_msg;
	if (cfg.c_cbs != 1 || cfg.z_c > work->max_zc) return -1;

	if (nr_ldpc_rate_recover(g_llr, g_len, &cfg, rv, qm, work) != 0) return -1;
	const int iters = nr_ldpc_bg2_decode(&cfg, max_iters, work, bits);
	if (iters < 0) return -1;

	if (cfg.tb_crc_bits == 16) {
		uint16_t rx_crc = 0;
		for (int i = 0; i < 16; i++) rx_crc = (uint16_t)((rx_crc << 1) | bits[tbs_bits + i]);
		if (rx_crc != nr_crc16(bits, tbs_bits)) return -1;
	} else {
		uint32_t rx_crc = 0;
		for (int i = 0; i < 24; i++) rx_crc = (rx_crc << 1) | bits[tbs_bits + i];
		if (rx_crc != nr_crc24a(bits, tbs_bits)) return -1;
	}

	const int n_bytes = (tbs_bits + 7) / 8;
	memset(out_bytes, 0, (size_t)n_bytes);
	for (int i = 0; i < tbs_bits; i++) {
		if (bits[i]) out_bytes[i >> 3] |= (uint8_t)(1u << (7 - (i & 7)));
	}
	return iters;
}

#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
