/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR PDCCH Polar codec: iterative SCL-8 min-sum decoder + encoder (TS 38.212). */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "nr_polar.h"
#include "nr_tables.h"

#include <math.h>
#include <string.h>

static const uint32_t crc24c_poly = 0x1B2B117u;

static void crc24c_step(uint32_t *crc, uint8_t bit)
{
	const uint32_t msb = (*crc >> 23) & 1u;
	*crc = (*crc << 1) & 0xFFFFFFu;
	if (msb ^ (bit & 1u)) *crc ^= (crc24c_poly & 0xFFFFFFu);
}

uint32_t nr_polar_crc24c_pdcch(const uint8_t *bits, int a_len)
{
	uint32_t crc = 0u;
	if (!bits || a_len <= 0) return 0u;
	/* TS 38.212 7.3.2: prepend 24 ones before DCI payload.
	 * Direct-LFSR form (msb ^ bit) already accounts for the x^24 factor. */
	for (int i = 0; i < 24; i++) crc24c_step(&crc, 1u);
	for (int i = 0; i < a_len; i++) crc24c_step(&crc, bits[i]);
	return crc & 0xFFFFFFu;
}

static int polar_calc_n(int k_len, int e_len)
{
	if (k_len < 36 || k_len > NR_POLAR_K_MAX || e_len <= k_len) return -1;
	const int e = nr_log2_ceil(e_len);
	int n1 = e;
	if (e > 0 && 8 * e_len <= 9 * (1 << (e - 1)) && 16 * k_len < 9 * e_len) {
		n1 = e - 1;
	}
	const int n2 = nr_log2_ceil(k_len) + 3;
	int n = n1 < n2 ? n1 : n2;
	if (n > 9) n = 9;
	if (n < 5) n = 5;
	if (k_len >= (1 << n)) return -1;
	return n;
}

static void build_j_map(int n_len, uint16_t *j_map)
{
	const int blk = n_len / 32;
	for (int i = 0; i < n_len; i++) {
		const int b = (32 * i) / n_len;
		j_map[i] = (uint16_t)(nr_polar_j32[b] * blk + (i % blk));
	}
}

static const uint16_t *select_q_seq(int n_len, uint16_t *tmp_len)
{
	if (n_len == 512) {
		*tmp_len = 512;
		return nr_polar_q9;
	}
	if (n_len == 256) {
		*tmp_len = 256;
		return nr_polar_q8;
	}
	*tmp_len = 128;
	return nr_polar_q7;
}

static void build_frozen_mask(int n_len, int k_len, int e_len, const uint16_t *j_map,
			      uint8_t *frozen)
{
	uint8_t rm_frozen[NR_POLAR_N_MAX];
	uint16_t q_len = 0;
	const uint16_t *q_seq = select_q_seq(n_len, &q_len);
	int t_thresh = -1;

	memset(frozen, 1, (size_t)n_len);
	memset(rm_frozen, 0, (size_t)n_len);

	if (e_len < n_len) {
		const int n_rm = n_len - e_len;
		if (16 * k_len <= 7 * e_len) {
			/* Puncturing */
			const int n_th = (3 * n_len) / 4;
			t_thresh = (e_len >= n_th) ? (n_th - (e_len >> 1) - 1)
						   : ((9 * n_len) / 16 - (e_len >> 2));
			for (int i = 0; i < n_rm; i++) rm_frozen[j_map[i]] = 1;
		} else {
			/* Shortening */
			t_thresh = 0;
			for (int i = e_len; i < n_len; i++) rm_frozen[j_map[i]] = 1;
		}
	}

	int kept = 0;
	for (int i = (int)q_len - 1; i >= 0 && kept < k_len; i--) {
		const uint16_t idx = q_seq[i];
		if (idx >= (uint16_t)n_len) continue;
		if (t_thresh >= 0 && (int)idx <= t_thresh) continue;
		if (rm_frozen[idx]) continue;
		frozen[idx] = 0;
		kept++;
	}
}

static void input_interleave(const uint8_t *in, uint8_t *out, int k_len, bool inverse)
{
	const int offset = NR_POLAR_IL_MAX - k_len;
	int k = 0;
	for (int m = 0; m < NR_POLAR_IL_MAX; m++) {
		if ((int)nr_polar_il_max[m] >= offset) {
			const int pi_k = (int)nr_polar_il_max[m] - offset;
			if (inverse) out[pi_k] = in[k];
			else out[k] = in[pi_k];
			k++;
		}
	}
}

static void polar_transform_tx(uint8_t *d, int n_log)
{
	const int n_len = 1 << n_log;
	for (int s = 0; s < n_log; s++) {
		const int half = 1 << s;
		const int step = half << 1;
		for (int b = 0; b < n_len; b += step) {
			for (int i = 0; i < half; i++) {
				d[b + i] ^= d[b + i + half];
			}
		}
	}
}

int nr_polar_pdcch_encode(const uint8_t *dci_bits, int a_len, int e_len, uint16_t rnti,
			  uint8_t *out_bits)
{
	uint8_t c[NR_POLAR_K_MAX];
	uint8_t c_il[NR_POLAR_K_MAX];
	uint8_t frozen[NR_POLAR_N_MAX];
	uint16_t j_map[NR_POLAR_N_MAX];
	uint8_t u[NR_POLAR_N_MAX];
	uint8_t y[NR_POLAR_N_MAX];

	if (!dci_bits || !out_bits || a_len < NR_POLAR_A_MIN || a_len > NR_POLAR_A_MAX) return -1;
	const int k_len = a_len + 24;
	const int n_log = polar_calc_n(k_len, e_len);
	if (n_log < 0) return -1;
	const int n_len = 1 << n_log;

	memcpy(c, dci_bits, (size_t)a_len);
	const uint32_t crc = nr_polar_crc24c_pdcch(dci_bits, a_len);
	for (int i = 0; i < 24; i++) {
		uint8_t bit = (uint8_t)((crc >> (23 - i)) & 1u);
		if (i >= 8) bit ^= (uint8_t)((rnti >> (23 - i)) & 1u);
		c[a_len + i] = bit;
	}
	input_interleave(c, c_il, k_len, false);
	build_j_map(n_len, j_map);
	build_frozen_mask(n_len, k_len, e_len, j_map, frozen);

	memset(u, 0, (size_t)n_len);
	for (int i = 0, k = 0; i < n_len; i++) {
		if (!frozen[i]) u[i] = c_il[k++];
	}
	polar_transform_tx(u, n_log);
	for (int i = 0; i < n_len; i++) y[i] = u[j_map[i]];

	if (e_len >= n_len) {
		for (int i = 0; i < e_len; i++) out_bits[i] = y[i % n_len];
	} else if (16 * k_len <= 7 * e_len) {
		memcpy(out_bits, y + (n_len - e_len), (size_t)e_len);
	} else {
		memcpy(out_bits, y, (size_t)e_len);
	}
	return 0;
}

/* Compute LLR array offset for tree depth d (d = n_log is root, d = 0 is leaf).
 * Level d has 2^d entries stored at base = 2^d (root at [N..2N-1], leaf at [1]). */
static inline int lvl_base(int d)
{
	return 1 << d;
}

/* Propagate LLRs down from root/common ancestor to leaf bit idx (iterative, zero recursion). */
static void calc_leaf_llr(float *llr_buf, const uint8_t *psum_buf, int n_log, int idx)
{
	int first_d = n_log;
	if (idx > 0) {
		/* First stage where bit idx starts a right subtree (trailing zeros of idx). */
		first_d = 0;
		while (((idx >> first_d) & 1) == 0) first_d++;
		first_d++;
	}
	for (int d = first_d; d >= 1; d--) {
		const int len = 1 << (d - 1);
		const float *in = llr_buf + lvl_base(d);
		float *out = llr_buf + lvl_base(d - 1);
		const int is_right = (idx >> (d - 1)) & 1;
		if (!is_right) {
			for (int i = 0; i < len; i++) {
				const float a = in[i];
				const float b = in[i + len];
				const float m = fabsf(a) < fabsf(b) ? fabsf(a) : fabsf(b);
				out[i] = ((a < 0.0f) != (b < 0.0f)) ? -m : m;
			}
		} else {
			/* Right branch reads the stashed left-child partial sum stored at parent[0..len-1]. */
			const uint8_t *ps = psum_buf + lvl_base(d);
			for (int i = 0; i < len; i++) {
				out[i] = ps[i] ? (in[i + len] - in[i]) : (in[i + len] + in[i]);
			}
		}
	}
}

/* Propagate partial sum up from leaf idx, then stash the completed left child into parent[0..len-1]. */
static void update_psum(uint8_t *psum_buf, int n_log, int idx, uint8_t bit)
{
	psum_buf[lvl_base(0)] = bit;
	int d = 1;
	for (; d <= n_log; d++) {
		if (((idx >> (d - 1)) & 1) == 0) break;
		const int len = 1 << (d - 1);
		uint8_t *parent = psum_buf + lvl_base(d);
		const uint8_t *left = psum_buf + lvl_base(d - 1);
		for (int i = 0; i < len; i++) {
			const uint8_t r = left[i];
			const uint8_t l = parent[i];
			parent[i] = (uint8_t)(l ^ r);
			parent[i + len] = r;
		}
	}
	if (d <= n_log) {
		const int len = 1 << (d - 1);
		memcpy(psum_buf + lvl_base(d), psum_buf + lvl_base(d - 1), (size_t)len);
	}
}

static void scl_step_frozen(nr_polar_work_t *w, int n_log, int idx)
{
	for (int p = 0; p < NR_POLAR_L; p++) {
		if (w->pm[p] >= 1e29f) continue;
		calc_leaf_llr(w->llr[p], w->psum[p], n_log, idx);
		const float l = w->llr[p][lvl_base(0)];
		if (l < 0.0f) w->pm[p] += -l;
		w->u[p][idx] = 0;
		update_psum(w->psum[p], n_log, idx, 0);
	}
}

typedef struct {
	float pm;
	uint8_t parent;
	uint8_t bit;
} scl_cand_t;

static void copy_path_state(nr_polar_work_t *w, int dst, int src, int n_len, int idx)
{
	memcpy(w->llr[dst], w->llr[src], (size_t)(2 * n_len) * sizeof(float));
	memcpy(w->psum[dst], w->psum[src], (size_t)(2 * n_len));
	memcpy(w->u[dst], w->u[src], (size_t)(idx));
}

static void scl_step_info(nr_polar_work_t *w, int n_log, int idx)
{
	scl_cand_t cands[2 * NR_POLAR_L];
	const int n_len = 1 << n_log;
	int n_cands = 0;

	for (int p = 0; p < NR_POLAR_L; p++) {
		if (w->pm[p] >= 1e29f) continue;
		calc_leaf_llr(w->llr[p], w->psum[p], n_log, idx);
		const float l = w->llr[p][lvl_base(0)];
		const float pen0 = (l < 0.0f) ? -l : 0.0f;
		const float pen1 = (l > 0.0f) ? l : 0.0f;
		cands[n_cands++] = (scl_cand_t){w->pm[p] + pen0, (uint8_t)p, 0};
		cands[n_cands++] = (scl_cand_t){w->pm[p] + pen1, (uint8_t)p, 1};
	}

	/* Selection sort top NR_POLAR_L candidates by path metric. */
	const int next_l = n_cands < NR_POLAR_L ? n_cands : NR_POLAR_L;
	for (int i = 0; i < next_l; i++) {
		int best = i;
		for (int j = i + 1; j < n_cands; j++) {
			if (cands[j].pm < cands[best].pm) best = j;
		}
		const scl_cand_t tmp = cands[i];
		cands[i] = cands[best];
		cands[best] = tmp;
	}

	/* Track which source slots are still needed and clone into free slots. */
	uint8_t used[NR_POLAR_L] = {0};
	uint8_t src_slot[NR_POLAR_L];
	for (int i = 0; i < next_l; i++) {
		src_slot[i] = cands[i].parent;
		used[cands[i].parent]++;
	}
	/* First pass: assign one survivor per distinct parent in-place. */
	int assigned[NR_POLAR_L] = {0};
	uint8_t slot_map[NR_POLAR_L];
	uint8_t slot_busy[NR_POLAR_L] = {0};
	for (int i = 0; i < next_l; i++) {
		const uint8_t par = src_slot[i];
		if (!assigned[par]) {
			assigned[par] = 1;
			slot_map[i] = par;
			slot_busy[par] = 1;
		} else {
			slot_map[i] = 255;
		}
	}
	/* Second pass: copy duplicated parents into unoccupied slots. */
	for (int i = 0; i < next_l; i++) {
		if (slot_map[i] != 255) continue;
		for (int s = 0; s < NR_POLAR_L; s++) {
			if (!slot_busy[s]) {
				copy_path_state(w, s, src_slot[i], n_len, idx);
				slot_map[i] = (uint8_t)s;
				slot_busy[s] = 1;
				break;
			}
		}
	}
	/* Apply chosen bits and metrics. */
	float new_pm[NR_POLAR_L];
	for (int i = 0; i < next_l; i++) {
		const int s = slot_map[i];
		new_pm[s] = cands[i].pm;
		w->u[s][idx] = cands[i].bit;
		update_psum(w->psum[s], n_log, idx, cands[i].bit);
	}
	for (int s = 0; s < NR_POLAR_L; s++) {
		w->pm[s] = slot_busy[s] ? new_pm[s] : 1e30f;
	}
	(void)used;
}

static bool check_path_crc(const nr_polar_work_t *w, int path, int n_len, int a_len,
			   uint16_t rnti, uint8_t *dci_out)
{
	uint8_t c_il[NR_POLAR_K_MAX];
	uint8_t c[NR_POLAR_K_MAX];
	const int k_len = a_len + 24;
	int k = 0;

	for (int i = 0; i < n_len; i++) {
		if (!w->frozen[i]) c_il[k++] = w->u[path][i];
	}
	input_interleave(c_il, c, k_len, true);

	uint32_t rx_crc = 0u;
	for (int i = 0; i < 24; i++) {
		rx_crc = (rx_crc << 1) | (uint32_t)(c[a_len + i] & 1u);
	}
	const uint32_t exp_crc = nr_polar_crc24c_pdcch(c, a_len) ^ (uint32_t)rnti;
	if (rx_crc != exp_crc) return false;
	memcpy(dci_out, c, (size_t)a_len);
	return true;
}

static void rate_recover(const float *e_llr, int e_len, int k_len, int n_len,
			 const uint16_t *j_map, float *d_llr, float *y_llr)
{
	memset(y_llr, 0, (size_t)n_len * sizeof(float));
	if (e_len >= n_len) {
		for (int i = 0; i < e_len; i++) y_llr[i % n_len] += e_llr[i];
	} else if (16 * k_len <= 7 * e_len) {
		/* Puncturing: first N-E erased (0) */
		memcpy(y_llr + (n_len - e_len), e_llr, (size_t)e_len * sizeof(float));
	} else {
		/* Shortening: last N-E known 0 (+1e4) */
		memcpy(y_llr, e_llr, (size_t)e_len * sizeof(float));
		for (int i = e_len; i < n_len; i++) y_llr[i] = 1e4f;
	}
	/* TX mapped y[i] = u[j_map[i]], so RX inverse maps d_llr[j_map[i]] = y_llr[i]. */
	for (int i = 0; i < n_len; i++) d_llr[j_map[i]] = y_llr[i];
}

int nr_polar_pdcch_decode(const float *e_llr, int e_len, int a_len, uint16_t rnti,
			  nr_polar_work_t *work, uint8_t *dci_out)
{
	if (!e_llr || !work || !dci_out || a_len < NR_POLAR_A_MIN || a_len > NR_POLAR_A_MAX) {
		return -1;
	}
	const int k_len = a_len + 24;
	const int n_log = polar_calc_n(k_len, e_len);
	if (n_log < 0) return -1;
	const int n_len = 1 << n_log;

	build_j_map(n_len, work->j_map);
	build_frozen_mask(n_len, k_len, e_len, work->j_map, work->frozen);
	memset(work->psum[0], 0, (size_t)(2 * n_len));
	memset(work->u[0], 0, (size_t)n_len);
	rate_recover(e_llr, e_len, k_len, n_len, work->j_map, work->llr[0] + lvl_base(n_log),
		     work->y_llr);
	work->pm[0] = 0.0f;
	for (int p = 1; p < NR_POLAR_L; p++) work->pm[p] = 1e30f;

	for (int idx = 0; idx < n_len; idx++) {
		if (work->frozen[idx]) {
			scl_step_frozen(work, n_log, idx);
		} else {
			scl_step_info(work, n_log, idx);
		}
	}

	/* Sort surviving slots by ascending path metric and return first CRC match. */
	int order[NR_POLAR_L];
	for (int i = 0; i < NR_POLAR_L; i++) order[i] = i;
	for (int i = 0; i < NR_POLAR_L - 1; i++) {
		for (int j = i + 1; j < NR_POLAR_L; j++) {
			if (work->pm[order[j]] < work->pm[order[i]]) {
				const int t = order[i];
				order[i] = order[j];
				order[j] = t;
			}
		}
	}
	for (int i = 0; i < NR_POLAR_L; i++) {
		if (work->pm[order[i]] >= 1e29f) break;
		if (check_path_crc(work, order[i], n_len, a_len, rnti, dci_out)) return 0;
	}
	return -1;
}

#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
