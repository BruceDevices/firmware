/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* NoOTDOA v1.0.0: Receive-only 3GPP TS 36.211 §6.10.4 / TS 36.214 cellular
 * OTDOA/RSTD positioning & 4-pass co-channel SIC engine.
 * Zero malloc, 0 B .bss, NASA Power-of-Ten compliant (<= 60 lines/fn). */
#include "nootdoa.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NOOTDOA_TWO_PI 6.28318530717958647692f
#define NOOTDOA_SLOT_LEN 7680
#define NOOTDOA_CP0 80
#define NOOTDOA_CPN 72
#define NOOTDOA_SQRT1_2 0.70710678118654752440f

static const int k_zc_roots[3] = { 25, 29, 34 };
static const float k_tw_c[11] = {
	1.0f, -1.0f, 0.0f, 0.70710678f, 0.92387953f, 0.98078528f,
	0.99518473f, 0.99879546f, 0.99969882f, 0.99992470f, 0.99998118f
};
static const float k_tw_s[11] = {
	0.0f, 0.0f, 1.0f, 0.70710678f, 0.38268343f, 0.19509032f,
	0.09801714f, 0.04906767f, 0.02454123f, 0.01227154f, 0.00613588f
};

static inline float rx_i(uint32_t w) { return (float)((int32_t)(w << 12) >> 22); }
static inline float rx_q(uint32_t w) { return (float)((int32_t)(w << 22) >> 22); }
static inline int pss_bin(int k, int nfft)
{
	const int sc = (k < 31) ? (k - 31) : (k - 30);
	return (sc >= 0) ? sc : (sc + nfft);
}

void nootdoa_fft_radix2(float *buf, int n, int dir)
{
	if (!buf || n < 2 || n > 1024 || (n & (n - 1)) != 0) return;
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; (j & bit) != 0; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) {
			const float tr = buf[2 * i], ti = buf[2 * i + 1];
			buf[2 * i] = buf[2 * j]; buf[2 * i + 1] = buf[2 * j + 1];
			buf[2 * j] = tr; buf[2 * j + 1] = ti;
		}
	}
	for (int st = 1; (1 << st) <= n && st <= 10; st++) {
		const int len = 1 << st, half = len >> 1;
		const float wc = k_tw_c[st], ws = (dir < 0) ? -k_tw_s[st] : k_tw_s[st];
		for (int i = 0; i < n; i += len) {
			float wr = 1.0f, wi = 0.0f;
			for (int k = 0; k < half; k++) {
				const int u = 2 * (i + k), v = 2 * (i + k + half);
				const float tr = buf[v] * wr - buf[v + 1] * wi;
				const float ti = buf[v] * wi + buf[v + 1] * wr;
				buf[v] = buf[u] - tr; buf[v + 1] = buf[u + 1] - ti;
				buf[u] += tr; buf[u + 1] += ti;
				const float nwr = wr * wc - wi * ws;
				wi = wr * ws + wi * wc; wr = nwr;
			}
		}
	}
}

void nootdoa_gold_init(uint32_t c_init, uint32_t *x1_out, uint32_t *x2_out)
{
	uint32_t x1 = 1u, x2 = c_init & 0x7FFFFFFFu;
	for (int i = 0; i < 1600; i++) {
		const uint32_t b1 = (x1 ^ (x1 >> 3)) & 1u;
		const uint32_t b2 = (x2 ^ (x2 >> 1) ^ (x2 >> 2) ^ (x2 >> 3)) & 1u;
		x1 = (x1 >> 1) | (b1 << 30);
		x2 = (x2 >> 1) | (b2 << 30);
	}
	*x1_out = x1; *x2_out = x2;
}

uint8_t nootdoa_gold_bit(uint32_t *x1, uint32_t *x2)
{
	const uint8_t c = (uint8_t)((*x1 ^ *x2) & 1u);
	const uint32_t b1 = (*x1 ^ (*x1 >> 3)) & 1u;
	const uint32_t b2 = (*x2 ^ (*x2 >> 1) ^ (*x2 >> 2) ^ (*x2 >> 3)) & 1u;
	*x1 = (*x1 >> 1) | (b1 << 30);
	*x2 = (*x2 >> 1) | (b2 << 30);
	return c;
}

static void init_sss_mseq(nootdoa_ws_t *ws)
{
	uint8_t xs[31] = { 0, 0, 0, 0, 1 };
	uint8_t xc[31] = { 0, 0, 0, 0, 1 };
	uint8_t xz[31] = { 0, 0, 0, 0, 1 };
	for (int i = 0; i < 26; i++) {
		xs[i + 5] = (uint8_t)((xs[i + 2] + xs[i]) & 1u);
		xc[i + 5] = (uint8_t)((xc[i + 3] + xc[i]) & 1u);
		xz[i + 5] = (uint8_t)((xz[i + 4] + xz[i + 2] + xz[i + 1] + xz[i]) & 1u);
	}
	for (int i = 0; i < 31; i++) {
		ws->sss_s[i] = (int8_t)(1 - 2 * xs[i]);
		ws->sss_c[i] = (int8_t)(1 - 2 * xc[i]);
		ws->sss_z[i] = (int8_t)(1 - 2 * xz[i]);
	}
}

void nootdoa_init(nootdoa_ws_t *ws)
{
	if (!ws) return;
	memset(ws, 0, sizeof(*ws));
	init_sss_mseq(ws);
	for (uint32_t m = 0u; m < NOOTDOA_N_CRS_PILOTS; m++) {
		const float ang = NOOTDOA_TWO_PI * (float)m / (float)(NOOTDOA_N_CRS_PILOTS - 1u);
		ws->hann50[m] = 0.54f - 0.46f * cosf(ang); /* Hamming: sharper ToA resolution + -42 dB sidelobes */
	}
	for (int r = 0; r < 3; r++) {
		memset(ws->fft1024, 0, sizeof(ws->fft1024));
		for (int k = 0; k < 62; k++) {
			const int e = (k < 31) ? (k * (k + 1)) : ((k + 1) * (k + 2));
			const float a = -(float)M_PI * (float)((k_zc_roots[r] * e) % 126) / 63.0f;
			ws->pss_fd[r][k][0] = cosf(a);
			ws->pss_fd[r][k][1] = sinf(a);
			const int bi = pss_bin(k, 128);
			ws->fft1024[2 * bi] = ws->pss_fd[r][k][0];
			ws->fft1024[2 * bi + 1] = ws->pss_fd[r][k][1];
		}
		nootdoa_fft_radix2(ws->fft1024, 128, 1);
		float eng = 0.0f;
		for (int m = 0; m < 128; m++) {
			eng += ws->fft1024[2 * m] * ws->fft1024[2 * m] + ws->fft1024[2 * m + 1] * ws->fft1024[2 * m + 1];
		}
		const float inv = (eng > 0.0f) ? (1.0f / sqrtf(eng)) : 1.0f;
		memset(ws->tpl_fd[r], 0, sizeof(ws->tpl_fd[r]));
		for (int m = 0; m < 128; m++) {
			ws->pss_td[r][m][0] = ws->fft1024[2 * m] * inv;
			ws->pss_td[r][m][1] = ws->fft1024[2 * m + 1] * inv;
			ws->tpl_fd[r][2 * m] = ws->pss_td[r][m][0];
			ws->tpl_fd[r][2 * m + 1] = ws->pss_td[r][m][1];
		}
		nootdoa_fft_radix2(ws->tpl_fd[r], 1024, -1);
	}
}

static int decimate_15m_to_1m92(nootdoa_ws_t *ws, int n_15m)
{
	const int n_out = n_15m / 8;
	const int lim = (n_out < (int)NOOTDOA_MAX_1M92) ? n_out : (int)NOOTDOA_MAX_1M92;
	for (int i = 0; i < lim; i++) {
		float sr = 0.0f, si = 0.0f;
		const int base = 8 * i;
		for (int k = 0; k < 8; k++) { sr += ws->iq15[base + k][0]; si += ws->iq15[base + k][1]; }
		ws->iq192[i][0] = sr * 0.125f;
		ws->iq192[i][1] = si * 0.125f;
	}
	return lim;
}

int nootdoa_resample_16m_to_15m(nootdoa_ws_t *ws, const uint32_t *words,
				int n_words, float f_off_hz, float *dbfs_out)
{
	if (!ws || !words || n_words < 2048 || !isfinite(f_off_hz)) return 0;
	float mi = 0.0f, mq = 0.0f;
	for (int k = 0; k < n_words; k++) { mi += rx_i(words[k]); mq += rx_q(words[k]); }
	mi /= (float)n_words; mq /= (float)n_words;
	const int out_max = (int)(((int64_t)(n_words - 2) * 24LL) / 25LL);
	const int n_out = (out_max < (int)NOOTDOA_MAX_15M) ? out_max : (int)NOOTDOA_MAX_15M;
	const float wstep = -NOOTDOA_TWO_PI * (f_off_hz / NOOTDOA_FS_16M);
	const float dc = cosf(wstep), ds = sinf(wstep);
	float pwr = 0.0f, pr = 1.0f, pi = 0.0f;
	int cur = 0;
	for (int i = 0; i < n_out; i++) {
		const float pos = (float)i * (25.0f / 24.0f);
		const int idx = (int)pos;
		const float fr = pos - (float)idx;
		for (int st = 0; cur < idx && st < 4; st++) {
			const float tr = pr * dc - pi * ds;
			pi = pr * ds + pi * dc; pr = tr; cur++;
		}
		const float i0 = rx_i(words[idx]) - mi, q0 = rx_q(words[idx]) - mq;
		const float i1 = rx_i(words[idx + 1]) - mi, q1 = rx_q(words[idx + 1]) - mq;
		const float pr1 = pr * dc - pi * ds, pi1 = pr * ds + pi * dc;
		const float y0r = i0 * pr - q0 * pi, y0i = i0 * pi + q0 * pr;
		const float y1r = i1 * pr1 - q1 * pi1, y1i = i1 * pi1 + q1 * pr1;
		const float yr = y0r + (y1r - y0r) * fr, yi = y0i + (y1i - y0i) * fr;
		ws->iq15[i][0] = yr; ws->iq15[i][1] = yi;
		pwr += yr * yr + yi * yi;
		if ((i & 511) == 511) {
			const float inv = 1.0f / sqrtf(pr * pr + pi * pi + 1e-12f);
			pr *= inv; pi *= inv;
		}
	}
	if (dbfs_out) {
		*dbfs_out = 10.0f * log10f((pwr / (float)n_out) / (512.0f * 512.0f) + 1e-12f);
	}
	return n_out;
}

typedef struct {
	int nid2, pos_1m92;
	float cfo_hz, rho;
} pss_cand_t;

static void insert_cand(pss_cand_t cands[NOOTDOA_MAX_PSS_CAND], int nid2,
			int pos, float cfo, float rho)
{
	for (int i = 0; i < (int)NOOTDOA_MAX_PSS_CAND; i++) {
		if (cands[i].rho > 0.0f && cands[i].nid2 == nid2 && abs(cands[i].pos_1m92 - pos) < 12) {
			if (rho > cands[i].rho) {
				cands[i].pos_1m92 = pos; cands[i].cfo_hz = cfo; cands[i].rho = rho;
				for (int j = i; j > 0 && cands[j].rho > cands[j - 1].rho; j--) {
					const pss_cand_t tmp = cands[j]; cands[j] = cands[j - 1]; cands[j - 1] = tmp;
				}
			}
			return;
		}
	}
	int at = (int)NOOTDOA_MAX_PSS_CAND;
	for (int i = 0; i < (int)NOOTDOA_MAX_PSS_CAND; i++) {
		if (rho > cands[i].rho) { at = i; break; }
	}
	if (at >= (int)NOOTDOA_MAX_PSS_CAND) return;
	for (int j = (int)NOOTDOA_MAX_PSS_CAND - 1; j > at; j--) cands[j] = cands[j - 1];
	cands[at].nid2 = nid2; cands[at].pos_1m92 = pos; cands[at].cfo_hz = cfo; cands[at].rho = rho;
}

static void pss_compute_win_e(nootdoa_ws_t *ws, int n_1m92)
{
	float e = 0.0f;
	for (int i = 0; i < 128 && i < n_1m92; i++) {
		e += ws->iq192[i][0] * ws->iq192[i][0] + ws->iq192[i][1] * ws->iq192[i][1];
	}
	for (int l = 0; l + 128 <= n_1m92; l++) {
		ws->win_e[l] = (e > 1e-6f) ? (1.0f / e) : 0.0f;
		if (l + 128 < n_1m92) {
			const float ar = ws->iq192[l + 128][0], ai = ws->iq192[l + 128][1];
			const float dr = ws->iq192[l][0], di = ws->iq192[l][1];
			e += (ar * ar + ai * ai) - (dr * dr + di * di);
			if (e < 0.0f) e = 0.0f;
		}
	}
}

static int pss_search_1m92(nootdoa_ws_t *ws, int n_1m92, float cfo_hint,
			   float min_rho, pss_cand_t cands[NOOTDOA_MAX_PSS_CAND])
{
	memset(cands, 0, sizeof(pss_cand_t) * NOOTDOA_MAX_PSS_CAND);
	if (n_1m92 < 256) return 0;
	pss_compute_win_e(ws, n_1m92);
	static const float grid5[5] = { -15000.0f, -7500.0f, 0.0f, 7500.0f, 15000.0f };
	const int ci0 = (fabsf(cfo_hint) > 10.0f) ? 1 : 0;
	const int ci1 = (fabsf(cfo_hint) > 10.0f) ? 3 : 4;
	const int n_lags = n_1m92 - 128;
	for (int ci = ci0; ci <= ci1; ci++) {
		const float cf = cfo_hint + grid5[ci];
		const float wstep = -NOOTDOA_TWO_PI * cf / NOOTDOA_FS_1M92;
		const float dc = cosf(wstep), ds = sinf(wstep);
		for (int blk = 0; blk < n_lags; blk += 896) {
			const int blen = ((n_1m92 - blk) < 1024) ? (n_1m92 - blk) : 1024;
			const int valid = ((n_lags - blk) < 896) ? (n_lags - blk) : 896;
			memset(ws->pss_blk_fd, 0, sizeof(ws->pss_blk_fd));
			float pr = 1.0f, pi = 0.0f;
			for (int k = 0; k < blen; k++) {
				const float xr = ws->iq192[blk + k][0], xi = ws->iq192[blk + k][1];
				ws->pss_blk_fd[2 * k] = xr * pr - xi * pi;
				ws->pss_blk_fd[2 * k + 1] = xr * pi + xi * pr;
				const float tr = pr * dc - pi * ds; pi = pr * ds + pi * dc; pr = tr;
			}
			nootdoa_fft_radix2(ws->pss_blk_fd, 1024, -1);
			for (int r = 0; r < 3; r++) {
				for (int k = 0; k < 1024; k++) {
					const float ar = ws->pss_blk_fd[2 * k], ai = ws->pss_blk_fd[2 * k + 1];
					const float br = ws->tpl_fd[r][2 * k], bi = ws->tpl_fd[r][2 * k + 1];
					ws->fft1024[2 * k] = ar * br + ai * bi;
					ws->fft1024[2 * k + 1] = ai * br - ar * bi;
				}
				nootdoa_fft_radix2(ws->fft1024, 1024, 1);
				for (int l = 0; l <= valid; l++) {
					const float re = ws->fft1024[2 * l] / 1024.0f;
					const float im = ws->fft1024[2 * l + 1] / 1024.0f;
					const float rho = (re * re + im * im) * ws->win_e[blk + l];
					if (rho >= min_rho) insert_cand(cands, r, blk + l, cf, rho);
				}
			}
		}
	}
	int cnt = 0;
	for (int i = 0; i < (int)NOOTDOA_MAX_PSS_CAND; i++) if (cands[i].rho > 0.0f) cnt++;
	return cnt;
}

static void sym_fft_15m(nootdoa_ws_t *ws, int pos, int n_15m, float cfo_hz)
{
	memset(ws->fft1024, 0, sizeof(ws->fft1024));
	const float wstep = -NOOTDOA_TWO_PI * cfo_hz / NOOTDOA_FS_15M;
	const float dc = cosf(wstep), ds = sinf(wstep);
	float pr = 1.0f, pi = 0.0f;
	for (int m = 0; m < 1024; m++) {
		const int idx = pos + m;
		if (idx >= 0 && idx < n_15m) {
			const float xr = ws->iq15[idx][0], xi = ws->iq15[idx][1];
			ws->fft1024[2 * m] = xr * pr - xi * pi;
			ws->fft1024[2 * m + 1] = xr * pi + xi * pr;
		}
		const float tr = pr * dc - pi * ds; pi = pr * ds + pi * dc; pr = tr;
	}
	nootdoa_fft_radix2(ws->fft1024, 1024, -1);
}

static int pss_refine_15m(nootdoa_ws_t *ws, int n_15m, const pss_cand_t *c,
			  float *cfo_out)
{
	const int base = c->pos_1m92 * 8 - 64;
	sym_fft_15m(ws, base, n_15m, c->cfo_hz);
	memset(ws->pss_blk_fd, 0, sizeof(ws->pss_blk_fd));
	for (int k = 0; k < 62; k++) {
		const int bi = pss_bin(k, 1024);
		const float ar = ws->fft1024[2 * bi], ai = ws->fft1024[2 * bi + 1];
		const float br = ws->pss_fd[c->nid2][k][0], bi_t = ws->pss_fd[c->nid2][k][1];
		ws->pss_blk_fd[2 * bi] = ar * br + ai * bi_t;
		ws->pss_blk_fd[2 * bi + 1] = ai * br - ar * bi_t;
	}
	nootdoa_fft_radix2(ws->pss_blk_fd, 1024, 1);
	int best_d = 61;
	float best_p = -1.0f;
	for (int d = 24; d <= 104; d++) {
		const float re = ws->pss_blk_fd[2 * d], im = ws->pss_blk_fd[2 * d + 1];
		const float p = re * re + im * im;
		if (p > best_p) { best_p = p; best_d = d; }
	}
	const int pos = base + best_d;
	float cr = 0.0f, ci = 0.0f;
	if (pos >= NOOTDOA_CPN && pos + 1024 <= n_15m) {
		const float ang = NOOTDOA_TWO_PI * c->cfo_hz * (1024.0f / NOOTDOA_FS_15M);
		const float wcos = cosf(ang), wsin = sinf(ang);
		for (int m = 0; m < NOOTDOA_CPN; m++) {
			const float a0 = ws->iq15[pos + 1024 - NOOTDOA_CPN + m][0];
			const float b0 = ws->iq15[pos + 1024 - NOOTDOA_CPN + m][1];
			const float a1 = ws->iq15[pos - NOOTDOA_CPN + m][0];
			const float b1 = ws->iq15[pos - NOOTDOA_CPN + m][1];
			const float rr = a0 * a1 + b0 * b1, ri = b0 * a1 - a0 * b1;
			cr += rr * wcos + ri * wsin; ci += ri * wcos - rr * wsin;
		}
	}
	const float d_cfo = (cr * cr + ci * ci > 1e-6f) ? (atan2f(ci, cr) * (NOOTDOA_FS_15M / (NOOTDOA_TWO_PI * 1024.0f))) : 0.0f;
	*cfo_out = c->cfo_hz + ((fabsf(d_cfo) < 6000.0f) ? d_cfo : 0.0f);
	return pos;
}

static void build_sss_seq(const nootdoa_ws_t *ws, int nid2, int nid1, int sf, int8_t out[62])
{
	const int q1 = nid1 / 30;
	const int q = (nid1 + q1 * (q1 + 1) / 2) / 30;
	const int mv = nid1 + q * (q + 1) / 2;
	const int m0 = mv % 31;
	const int m1 = (m0 + mv / 31 + 1) % 31;
	for (int k = 0; k < 31; k++) {
		const int s0 = ws->sss_s[(k + m0) % 31], s1 = ws->sss_s[(k + m1) % 31];
		const int c0 = ws->sss_c[(k + nid2) % 31], c1 = ws->sss_c[(k + nid2 + 3) % 31];
		const int z0 = ws->sss_z[(k + (m0 & 7)) % 31], z1 = ws->sss_z[(k + (m1 & 7)) % 31];
		out[2 * k] = (int8_t)((sf ? s1 : s0) * c0);
		out[2 * k + 1] = (int8_t)(sf ? (s0 * c1 * z1) : (s1 * c1 * z0));
	}
}

static bool sss_detect_15m(nootdoa_ws_t *ws, int n_15m, int pss_pos, int nid2,
			   float cfo_hz, int *nid1_out, int *sf_out,
			   int *tdd_out, float *ratio_out)
{
	if (pss_pos < 0 || pss_pos + 1024 > n_15m) return false;
	sym_fft_15m(ws, pss_pos, n_15m, cfo_hz);
	for (int k = 0; k < 62; k++) {
		const int bi = pss_bin(k, 1024);
		const float ar = ws->fft1024[2 * bi], ai = ws->fft1024[2 * bi + 1];
		const float pr = ws->pss_fd[nid2][k][0], pi = ws->pss_fd[nid2][k][1];
		ws->h_pss[k][0] = ar * pr + ai * pi;
		ws->h_pss[k][1] = ai * pr - ar * pi;
	}
	float best_v = -1.0f, sec_v = -1.0f;
	int bn1 = 0, bsf = 0, btdd = 0;
	static const int leads[2] = { 1096, 3296 }; /* FDD, TDD */
	for (int tdd = 0; tdd < 2; tdd++) {
		const int spos = pss_pos - leads[tdd];
		if (spos < 0 || spos + 1024 > n_15m) continue;
		sym_fft_15m(ws, spos, n_15m, cfo_hz);
		float eng = 0.0f;
		for (int k = 0; k < 62; k++) {
			const int bi = pss_bin(k, 1024);
			const float yr = ws->fft1024[2 * bi], yi = ws->fft1024[2 * bi + 1];
			ws->h_sss[k][0] = yr; ws->h_sss[k][1] = yi;
			const float zr = yr * ws->h_pss[k][0] + yi * ws->h_pss[k][1];
			const float zi = yi * ws->h_pss[k][0] - yr * ws->h_pss[k][1];
			ws->sss_z_tmp[k][0] = zr; ws->sss_z_tmp[k][1] = zi;
			eng += zr * zr + zi * zi;
		}
		if (eng <= 1e-6f) continue;
		const float inv_e = 1.0f / (62.0f * eng);
		int8_t d[62];
		for (int nid1 = 0; nid1 < 168; nid1++) {
			for (int sf = 0; sf < 2; sf++) {
				build_sss_seq(ws, nid2, nid1, sf, d);
				float re = 0.0f, im = 0.0f;
				for (int k = 0; k < 62; k++) {
					const float dv = (float)d[k];
					re += dv * ws->sss_z_tmp[k][0];
					im += dv * ws->sss_z_tmp[k][1];
				}
				const float v = (re * re + im * im) * inv_e;
				if (v > best_v) { sec_v = best_v; best_v = v; bn1 = nid1; bsf = sf; btdd = tdd; }
				else if (v > sec_v) { sec_v = v; }
			}
		}
	}
	*nid1_out = bn1; *sf_out = bsf; *tdd_out = btdd;
	*ratio_out = best_v / ((sec_v > 1e-9f) ? sec_v : 1e-9f);
	return (*ratio_out >= 1.40f && best_v > 0.08f);
}

static bool is_dl_slot_tdd(int ns)
{
	const int m = ((ns % 20) + 20) % 20;
	return (m == 0 || m == 1 || m == 2 || m == 10 || m == 11 || m == 12);
}

static void crs_pilots_gen(uint32_t pci, uint32_t ns, uint32_t l,
			   float pr_out[NOOTDOA_N_CRS_PILOTS],
			   float pi_out[NOOTDOA_N_CRS_PILOTS])
{
	const uint32_t c_init = (1u << 10) * (7u * (ns + 1u) + l + 1u) * (2u * pci + 1u) + 2u * pci + 1u;
	uint32_t x1 = 0u, x2 = 0u;
	nootdoa_gold_init(c_init, &x1, &x2);
	for (uint32_t i = 0u; i < 2u * 85u; i++) (void)nootdoa_gold_bit(&x1, &x2);
	for (uint32_t m = 0u; m < NOOTDOA_N_CRS_PILOTS; m++) {
		const uint8_t b0 = nootdoa_gold_bit(&x1, &x2);
		const uint8_t b1 = nootdoa_gold_bit(&x1, &x2);
		pr_out[m] = b0 ? -NOOTDOA_SQRT1_2 : NOOTDOA_SQRT1_2;
		pi_out[m] = b1 ? -NOOTDOA_SQRT1_2 : NOOTDOA_SQRT1_2;
	}
}

static int crs_eval_cir(nootdoa_ws_t *ws, int n_15m, int pss_pos, int pci,
			int sf, int is_tdd, float *cfo_io, float *rsrp_rel_db)
{
	const int slot0 = pss_pos - (is_tdd ? 2272 : 6656);
	const int base_ns = (sf ? 10 : 0) + (is_tdd ? 2 : 0);
	const int v_shift = pci % 6;
	memset(ws->cir_pwr, 0, sizeof(ws->cir_pwr));
	float ph_re = 0.0f, ph_im = 0.0f, pilot_pwr = 0.0f;
	int n_syms = 0;
	for (int ds = -4; ds <= 4; ds++) {
		const int ns = ((base_ns + ds) % 20 + 20) % 20;
		if (is_tdd && !is_dl_slot_tdd(ns)) continue;
		const int sl_start = slot0 + ds * NOOTDOA_SLOT_LEN;
		float h0r[50], h0i[50];
		int have_l0 = 0;
		for (int li = 0; li < 2; li++) {
			const uint32_t l = (li == 0) ? 0u : 4u;
			const int sym_pos = sl_start + (li == 0 ? NOOTDOA_CP0 : 4464);
			if (sym_pos < 0 || sym_pos + 1024 > n_15m) continue;
			const int v_eff = (((li == 0) ? 0 : 3) + v_shift) % 6;
			sym_fft_15m(ws, sym_pos, n_15m, *cfo_io);
			float pr[50], pi[50];
			crs_pilots_gen((uint32_t)pci, (uint32_t)ns, l, pr, pi);
			memset(ws->cir_acc, 0, sizeof(ws->cir_acc));
			for (int m = 0; m < 50; m++) {
				const int kr = 6 * (m - 25) + v_eff;
				const int sc = (kr < 0) ? kr : (kr + 1);
				const int bi = (sc >= 0) ? sc : (sc + 1024);
				const float yr = ws->fft1024[2 * bi], yi = ws->fft1024[2 * bi + 1];
				const float hr = yr * pr[m] + yi * pi[m];
				const float hi = yi * pr[m] - yr * pi[m];
				pilot_pwr += hr * hr + hi * hi;
				ws->cir_acc[2 * m] = hr * ws->hann50[m];
				ws->cir_acc[2 * m + 1] = hi * ws->hann50[m];
				if (li == 0) { h0r[m] = hr; h0i[m] = hi; }
				else if (have_l0) { ph_re += hr * h0r[m] + hi * h0i[m]; ph_im += hi * h0r[m] - hr * h0i[m]; }
			}
			if (li == 0) have_l0 = 1;
			nootdoa_fft_radix2(ws->cir_acc, 1024, 1);
			for (int b = 0; b < 1024; b++) {
				const float ar = ws->cir_acc[2 * b], ai = ws->cir_acc[2 * b + 1];
				ws->cir_pwr[b] += ar * ar + ai * ai;
			}
			n_syms++;
		}
	}
	if (n_syms > 0 && (ph_re * ph_re + ph_im * ph_im) > 1e-6f) {
		const float df = atan2f(ph_im, ph_re) * (NOOTDOA_FS_15M / (NOOTDOA_TWO_PI * 4384.0f));
		if (fabsf(df) < 1500.0f) *cfo_io += df;
	}
	if (rsrp_rel_db) {
		const float avg_p = (n_syms > 0) ? (pilot_pwr / (float)(n_syms * 50)) : 1e-12f;
		*rsrp_rel_db = 10.0f * log10f(avg_p / (1024.0f * 1024.0f) + 1e-12f);
	}
	return n_syms;
}

static bool cir_extract_toa(const nootdoa_ws_t *ws, int pss_pos, nootdoa_cell_t *c)
{
	int pk = 0;
	float pmax = 0.0f;
	for (int b = 0; b < 1024; b++) {
		if (ws->cir_pwr[b] > pmax) { pmax = ws->cir_pwr[b]; pk = b; }
	}
	const int pk_s = (pk > 512) ? (pk - 1024) : pk;
	if (abs(pk_s) > 350 || pmax <= 1e-9f) return false;
	float nsum = 0.0f;
	int ncnt = 0;
	for (int b = 0; b < 1024; b++) {
		int d = abs(b - pk);
		if (d > 512) d = 1024 - d;
		if (d > 24 && d < 400) { nsum += ws->cir_pwr[b]; ncnt++; }
	}
	const float noise = (ncnt > 0) ? (nsum / (float)ncnt) : 1e-9f;
	c->crs_snr_db = 10.0f * log10f(pmax / (noise + 1e-12f));
	if (c->crs_snr_db < 11.5f) return false;
	int fp = pk;
	const float thr = (pmax * 0.10f > noise * 6.0f) ? (pmax * 0.10f) : (noise * 6.0f);
	for (int off = -120; off <= 0; off++) {
		const int b = (pk + off + 1024) & 1023;
		const float v = ws->cir_pwr[b];
		if (v >= thr && v >= ws->cir_pwr[(b + 1023) & 1023] && v >= ws->cir_pwr[(b + 1) & 1023]) {
			fp = b; break;
		}
	}
	const float ym = ws->cir_pwr[(fp + 1023) & 1023];
	const float y0 = ws->cir_pwr[fp];
	const float yp = ws->cir_pwr[(fp + 1) & 1023];
	const float den = ym - 2.0f * y0 + yp;
	float frac = (fabsf(den) > 1e-9f) ? (0.5f * (ym - yp) / den) : 0.0f;
	if (frac > 0.5f) frac = 0.5f;
	if (frac < -0.5f) frac = -0.5f;
	const float fp_s = (float)((fp > 512) ? (fp - 1024) : fp) + frac;
	c->toa_ns = (float)pss_pos * (1e9f / NOOTDOA_FS_15M) + fp_s * NOOTDOA_BIN_NS;
	float wsum = 0.0f, t1 = 0.0f, t2 = 0.0f;
	for (int k = 0; k < 250; k++) {
		const float rel = ws->cir_pwr[(fp + k) & 1023] / pmax;
		if (rel >= 0.05f) {
			const float ns = (float)k * NOOTDOA_BIN_NS;
			wsum += rel; t1 += rel * ns; t2 += rel * ns * ns;
		}
	}
	const float mu = (wsum > 0.0f) ? (t1 / wsum) : 0.0f;
	const float var = (wsum > 0.0f) ? (t2 / wsum - mu * mu) : 0.0f;
	c->tau_rms_ns = (var > 0.0f) ? sqrtf(var) : 0.0f;
	for (uint32_t t = 0u; t < NOOTDOA_PDP_TAPS; t++) {
		float tp = 0.0f;
		for (int j = 0; j < 3; j++) {
			const float v = ws->cir_pwr[(fp + (int)t * 3 + j) & 1023];
			if (v > tp) tp = v;
		}
		const float rel = tp / pmax;
		c->pdp_db[t] = (rel > 1e-4f) ? (10.0f * log10f(rel)) : -40.0f;
	}
	return true;
}

static int prs_sym_corr(nootdoa_ws_t *ws, int n_15m, int sym_pos, uint32_t pci,
			uint32_t ns, uint32_t l, bool avoid_sync, float cfo_hz,
			float acc[1024])
{
	if (sym_pos < 0 || sym_pos + 1024 > n_15m) return 0;
	const int v_eff = (6 - (int)l + (int)(pci % 6u)) % 6;
	const uint32_t c_init = (1u << 28) * (pci / 512u) +
		(1u << 10) * (7u * (ns + 1u) + l + 1u) * (2u * (pci % 512u) + 1u) +
		2u * (pci % 512u) + 1u;
	uint32_t x1 = 0u, x2 = 0u;
	nootdoa_gold_init(c_init, &x1, &x2);
	for (int i = 0; i < 2 * 85; i++) (void)nootdoa_gold_bit(&x1, &x2);
	sym_fft_15m(ws, sym_pos, n_15m, cfo_hz);
	memset(ws->cir_acc, 0, sizeof(ws->cir_acc));
	for (int m = 0; m < 50; m++) {
		const float pr = nootdoa_gold_bit(&x1, &x2) ? -NOOTDOA_SQRT1_2 : NOOTDOA_SQRT1_2;
		const float pi = nootdoa_gold_bit(&x1, &x2) ? -NOOTDOA_SQRT1_2 : NOOTDOA_SQRT1_2;
		const int kr = 6 * (m - 25) + v_eff;
		const int sc = (kr < 0) ? kr : (kr + 1);
		if (avoid_sync && abs(sc) <= 36) continue;
		const int bi = (sc >= 0) ? sc : (sc + 1024);
		const float yr = ws->fft1024[2 * bi], yi = ws->fft1024[2 * bi + 1];
		ws->cir_acc[2 * m] = (yr * pr + yi * pi) * ws->hann50[m];
		ws->cir_acc[2 * m + 1] = (yi * pr - yr * pi) * ws->hann50[m];
	}
	nootdoa_fft_radix2(ws->cir_acc, 1024, 1);
	for (int b = 0; b < 1024; b++) {
		acc[b] += ws->cir_acc[2 * b] * ws->cir_acc[2 * b] + ws->cir_acc[2 * b + 1] * ws->cir_acc[2 * b + 1];
	}
	return 1;
}

static void prs_detect_cell(nootdoa_ws_t *ws, int n_15m, int pss_pos, int pci,
			    int sf, int is_tdd, float cfo_hz,
			    uint8_t *det_out, float *snr_out)
{
	const int slot0 = pss_pos - (is_tdd ? 2272 : 6656);
	const int base_ns = (sf ? 10 : 0) + (is_tdd ? 2 : 0);
	static const int sym_off[7] = { 80, 1176, 2272, 3368, 4464, 5560, 6656 };
	static const uint8_t l_even[3] = { 3u, 5u, 6u };
	static const uint8_t l_odd[4] = { 2u, 3u, 5u, 6u };
	/* The cell already holds the CRS delay profile. Reuse its scratch on Bruce's 8 KiB loop stack. */
	float *acc = ws->cir_pwr;
	memset(acc, 0, sizeof(ws->cir_pwr));
	int n_syms = 0;
	for (int ds = -4; ds <= 4; ds++) {
		const int ns = ((base_ns + ds) % 20 + 20) % 20;
		if (is_tdd && !is_dl_slot_tdd(ns)) continue;
		const uint8_t *lt = (ns & 1) ? l_odd : l_even;
		const int nl = (ns & 1) ? 4 : 3;
		const int sl_start = slot0 + ds * NOOTDOA_SLOT_LEN;
		const bool avoid_sync = ((ns >> 1) == 0 || (ns >> 1) == 5);
		for (int li = 0; li < nl; li++) {
			n_syms += prs_sym_corr(ws, n_15m, sl_start + sym_off[lt[li]],
					       (uint32_t)pci, (uint32_t)ns, lt[li], avoid_sync, cfo_hz, acc);
		}
	}
	float pmax = 0.0f, nsum = 0.0f;
	int pk = 0;
	for (int b = 0; b < 1024; b++) { if (acc[b] > pmax) { pmax = acc[b]; pk = b; } }
	for (int b = 0; b < 1024; b++) {
		int d = abs(b - pk); if (d > 512) d = 1024 - d;
		if (d > 24 && d < 400) nsum += acc[b];
	}
	const float noise = nsum / 752.0f + 1e-12f;
	const float snr = (n_syms > 0) ? (10.0f * log10f(pmax / noise + 1e-6f)) : -99.0f;
	*snr_out = snr;
	*det_out = (n_syms >= 4 && snr >= 10.5f) ? 1u : 0u;
}

static void crs_build_h62(nootdoa_ws_t *ws, int n_15m, int pss_pos, int pci,
			  int sf, int is_tdd, float cfo_hz)
{
	/* Estimate H(k) at central 62 tones using ONLY this cell's orthogonal CRS
	 * (l=4 of PSS slot, v_eff = (3 + pci%6)%6), keeping co-channel neighbors untouched! */
	const int slot0 = pss_pos - (is_tdd ? 2272 : 6656);
	int ns = (sf ? 10 : 0) + (is_tdd ? 2 : 0);
	int sym_pos = slot0 + (is_tdd ? NOOTDOA_CP0 : 4464);
	uint32_t l = is_tdd ? 0u : 4u;
	if (sym_pos < 0) {
		if (is_tdd) {
			l = 4u; sym_pos = slot0 + 4464;
		} else {
			ns = (ns + 1) % 20; l = 0u;
			sym_pos = slot0 + NOOTDOA_SLOT_LEN + NOOTDOA_CP0;
		}
	}
	const int v_eff = (((int)l == 0 ? 0 : 3) + (pci % 6)) % 6;
	memset(ws->h_crs_62, 0, sizeof(ws->h_crs_62));
	if (sym_pos < 0 || sym_pos + 1024 > n_15m) return;
	sym_fft_15m(ws, sym_pos, n_15m, cfo_hz);
	float pr[50], pi[50], hr[50], hi[50];
	crs_pilots_gen((uint32_t)pci, (uint32_t)ns, l, pr, pi);
	for (int m = 0; m < 50; m++) {
		const int kr = 6 * (m - 25) + v_eff;
		const int sc = (kr < 0) ? kr : (kr + 1);
		const int bi = (sc >= 0) ? sc : (sc + 1024);
		const float yr = ws->fft1024[2 * bi], yi = ws->fft1024[2 * bi + 1];
		hr[m] = yr * pr[m] + yi * pi[m];
		hi[m] = yi * pr[m] - yr * pi[m];
	}
	/* Linearly interpolate the 14 central CRS pilots (m=18..31, sc in [-42..+41]) to 62 tones */
	for (int k = 0; k < 62; k++) {
		const float sc = (float)((k < 31) ? (k - 31) : (k - 30));
		const float kr = (sc > 0.0f) ? (sc - 1.0f) : sc;
		const float fm = (kr - (float)v_eff) / 6.0f + 25.0f;
		int m0 = (int)floorf(fm);
		if (m0 < 0) m0 = 0;
		if (m0 > 48) m0 = 48;
		const float fr = fm - (float)m0;
		ws->h_crs_62[k][0] = hr[m0] + (hr[m0 + 1] - hr[m0]) * fr;
		ws->h_crs_62[k][1] = hi[m0] + (hi[m0 + 1] - hi[m0]) * fr;
	}
}

static void subtract_sym_from_iq15(nootdoa_ws_t *ws, int n_15m, int pos, float cfo_hz)
{
	nootdoa_fft_radix2(ws->fft1024, 1024, 1);
	const float wstep = NOOTDOA_TWO_PI * cfo_hz / NOOTDOA_FS_15M;
	const float dc = cosf(wstep), ds = sinf(wstep);
	const float a0 = wstep * (float)(-NOOTDOA_CPN);
	float pr = cosf(a0), pi = sinf(a0);
	for (int m = -NOOTDOA_CPN; m < 1024; m++) {
		const int idx = pos + m;
		if (idx >= 0 && idx < n_15m) {
			const int ti = (m < 0) ? (m + 1024) : m;
			const float sr = ws->fft1024[2 * ti] / 1024.0f;
			const float si = ws->fft1024[2 * ti + 1] / 1024.0f;
			ws->iq15[idx][0] -= (sr * pr - si * pi);
			ws->iq15[idx][1] -= (sr * pi + si * pr);
		}
		const float tr = pr * dc - pi * ds; pi = pr * ds + pi * dc; pr = tr;
	}
}

static float measure_pss_pwr_1m92(const nootdoa_ws_t *ws, int n_192, int p_192,
				  int nid2, float cfo_hz)
{
	if (p_192 < 0 || p_192 + 128 > n_192) return 0.0f;
	float ar = 0.0f, ai = 0.0f;
	const float wstep = -NOOTDOA_TWO_PI * cfo_hz / NOOTDOA_FS_1M92;
	for (int m = 0; m < 128; m++) {
		const float ang = wstep * (float)m;
		const float cs = cosf(ang), sn = sinf(ang);
		const float yr = ws->iq192[p_192 + m][0] * cs - ws->iq192[p_192 + m][1] * sn;
		const float yi = ws->iq192[p_192 + m][0] * sn + ws->iq192[p_192 + m][1] * cs;
		ar += yr * ws->pss_td[nid2][m][0] + yi * ws->pss_td[nid2][m][1];
		ai += yi * ws->pss_td[nid2][m][0] - yr * ws->pss_td[nid2][m][1];
	}
	return ar * ar + ai * ai;
}

static void sub_pilot_sym_via_h(nootdoa_ws_t *ws, int n_15m, int sym_pos,
				const float h62[62][2], const float d_re[62],
				const float d_im[62], float cfo_hz)
{
	if (sym_pos < 0 || sym_pos + 1024 > n_15m) return;
	sym_fft_15m(ws, sym_pos, n_15m, cfo_hz);
	float nr = 0.0f, ni = 0.0f, den = 1e-9f;
	for (int k = 0; k < 62; k++) {
		const int bi = pss_bin(k, 1024);
		const float xr = h62[k][0] * d_re[k] - h62[k][1] * d_im[k];
		const float xi = h62[k][0] * d_im[k] + h62[k][1] * d_re[k];
		const float yr = ws->fft1024[2 * bi], yi = ws->fft1024[2 * bi + 1];
		nr += yr * xr + yi * xi; ni += yi * xr - yr * xi;
		den += xr * xr + xi * xi;
	}
	const float gr = nr / den, gi = ni / den;
	memset(ws->fft1024, 0, sizeof(ws->fft1024));
	for (int k = 0; k < 62; k++) {
		const int bi = pss_bin(k, 1024);
		const float xr = h62[k][0] * d_re[k] - h62[k][1] * d_im[k];
		const float xi = h62[k][0] * d_im[k] + h62[k][1] * d_re[k];
		ws->fft1024[2 * bi] = gr * xr - gi * xi;
		ws->fft1024[2 * bi + 1] = gr * xi + gi * xr;
	}
	subtract_sym_from_iq15(ws, n_15m, sym_pos, cfo_hz);
}

static float sic_subtract_cell(nootdoa_ws_t *ws, int n_15m, int pss_pos,
			       const nootdoa_cell_t *c)
{
	const int p_192 = pss_pos / 8;
	const float p_bef = measure_pss_pwr_1m92(ws, n_15m / 8, p_192, c->nid2, c->cfo_hz);
	/* Use orthogonal CRS-derived H(k) so co-channel neighbors survive untouched! */
	crs_build_h62(ws, n_15m, pss_pos, (int)c->pci, c->subframe ? 1 : 0, (int)c->is_tdd, c->cfo_hz);
	float p_re[62], p_im[62];
	for (int k = 0; k < 62; k++) { p_re[k] = ws->pss_fd[c->nid2][k][0]; p_im[k] = ws->pss_fd[c->nid2][k][1]; }
	sub_pilot_sym_via_h(ws, n_15m, pss_pos, ws->h_crs_62, p_re, p_im, c->cfo_hz);
	const int s_pos = pss_pos - (c->is_tdd ? 3296 : 1096);
	int8_t d[62];
	build_sss_seq(ws, c->nid2, c->nid1, c->subframe ? 1 : 0, d);
	for (int k = 0; k < 62; k++) { p_re[k] = (float)d[k]; p_im[k] = 0.0f; }
	sub_pilot_sym_via_h(ws, n_15m, s_pos, ws->h_crs_62, p_re, p_im, c->cfo_hz);
	const int n_192 = decimate_15m_to_1m92(ws, n_15m);
	const float p_aft = measure_pss_pwr_1m92(ws, n_192, p_192, c->nid2, c->cfo_hz);
	return (p_bef > 1e-6f) ? (10.0f * log10f(p_bef / (p_aft + 1e-9f))) : 0.0f;
}

static bool try_lock_candidate(nootdoa_ws_t *ws, int n_15m, uint32_t rf_khz,
			       uint32_t earfcn, uint8_t pass, const pss_cand_t *cand,
			       const uint16_t found_pci[NOOTDOA_MAX_COCH],
			       uint8_t n_found, nootdoa_cell_t *out_c, int *pos_out)
{
	float cfo = cand->cfo_hz;
	const int pss_pos = pss_refine_15m(ws, n_15m, cand, &cfo);
	int nid1 = 0, sf = 0, is_tdd = 0;
	float sss_ratio = 0.0f;
	if (!sss_detect_15m(ws, n_15m, pss_pos, cand->nid2, cfo, &nid1, &sf, &is_tdd, &sss_ratio)) {
		return false;
	}
	const uint16_t pci = (uint16_t)(3 * nid1 + cand->nid2);
	for (uint8_t i = 0u; i < n_found; i++) if (found_pci[i] == pci) return false;
	float rsrp = -96.0f;
	if (crs_eval_cir(ws, n_15m, pss_pos, (int)pci, sf, is_tdd, &cfo, &rsrp) < 2) return false;
	memset(out_c, 0, sizeof(*out_c));
	if (!cir_extract_toa(ws, pss_pos, out_c)) return false;
	out_c->rf_khz = rf_khz;
	out_c->earfcn = earfcn ? earfcn : nootdoa_freq_to_earfcn(rf_khz);
	out_c->pci = pci;
	out_c->nid2 = (uint8_t)cand->nid2;
	out_c->nid1 = (uint8_t)nid1;
	out_c->is_tdd = (uint8_t)is_tdd;
	out_c->subframe = (uint8_t)(sf ? 5u : 0u);
	out_c->pass_idx = pass;
	out_c->pss_rho = cand->rho;
	out_c->sss_ratio = sss_ratio;
	out_c->crs_rsrp_rel_db = rsrp;
	out_c->cfo_hz = cfo;
	out_c->cfo_ppb = (rf_khz > 0u) ? (cfo / ((float)rf_khz * 1e-6f)) : 0.0f;
	prs_detect_cell(ws, n_15m, pss_pos, (int)pci, sf, is_tdd, cfo,
			&out_c->prs_detected, &out_c->prs_snr_db);
	*pos_out = pss_pos;
	return true;
}

static float wrap_half_frame_ns(float dt_ns)
{
	if (!isfinite(dt_ns)) return 0.0f;
	float w = fmodf(dt_ns, 5000000.0f);
	if (w > 2500000.0f) w -= 5000000.0f;
	if (w < -2500000.0f) w += 5000000.0f;
	return w;
}

int nootdoa_scan_15m(nootdoa_ws_t *ws, int n_15m, uint32_t rf_khz,
		     uint32_t earfcn, float cfo_hint_hz,
		     nootdoa_scan_out_t *out)
{
	if (!out) return -1;
	out->rf_khz = rf_khz;
	out->n_cells = 0u;
	if (!ws || n_15m < 4096 || n_15m > (int)NOOTDOA_MAX_15M ||
	    !isfinite(cfo_hint_hz) || fabsf(cfo_hint_hz) > NOOTDOA_FS_1M92 / 2.0f) return -1;
	uint16_t found_pci[NOOTDOA_MAX_COCH] = { 0 };
	int n_192 = decimate_15m_to_1m92(ws, n_15m);
	for (uint8_t pass = 0u; pass < NOOTDOA_MAX_COCH; pass++) {
		pss_cand_t cands[NOOTDOA_MAX_PSS_CAND];
		const float min_rho = (pass == 0u) ? 0.18f : 0.13f;
		const int nc = pss_search_1m92(ws, n_192, cfo_hint_hz, min_rho, cands);
		bool locked = false;
		for (int i = 0; i < nc; i++) {
			nootdoa_cell_t cell;
			int pss_pos = 0;
			if (!try_lock_candidate(ws, n_15m, rf_khz, earfcn, pass, &cands[i],
						found_pci, out->n_cells, &cell, &pss_pos)) {
				continue;
			}
			cell.sic_cancel_db = sic_subtract_cell(ws, n_15m, pss_pos, &cell);
			n_192 = n_15m / 8;
			if (out->n_cells > 0u) {
				cell.rstd_ns = wrap_half_frame_ns(nootdoa_sf_toa_ns(&cell) - nootdoa_sf_toa_ns(&out->cells[0]));
				cell.range_diff_m = cell.rstd_ns * NOOTDOA_C_M_PER_NS;
			}
			found_pci[out->n_cells] = cell.pci;
			out->cells[out->n_cells++] = cell;
			locked = true;
			break;
		}
		if (!locked) break;
	}
	return (int)out->n_cells;
}

int nootdoa_scan_16m(nootdoa_ws_t *ws, const uint32_t *words, int n_words,
		     uint32_t rf_khz, uint32_t earfcn, float f_off_hz,
		     float cfo_hint_hz, nootdoa_scan_out_t *out)
{
	if (!out) return -1;
	memset(out, 0, sizeof(*out));
	if (!ws || !words) return -1;
	float dbfs = -96.0f;
	const int n_15m = nootdoa_resample_16m_to_15m(ws, words, n_words, f_off_hz, &dbfs);
	out->rf_khz = rf_khz;
	out->ch_dbfs = dbfs;
	if (n_15m < 4096) return -1;
	return nootdoa_scan_15m(ws, n_15m, rf_khz, earfcn, cfo_hint_hz, out);
}

nootdoa_xband_res_t nootdoa_xband_rstd(uint64_t t0_a1, float toa_a1_ns,
				       uint64_t t0_b, float toa_b_ns,
				       uint64_t t0_a2, float toa_a2_ns,
				       double cpu_mhz, float xtal_ppb)
{
	nootdoa_xband_res_t r;
	memset(&r, 0, sizeof(r));
	if (!isfinite(cpu_mhz) || cpu_mhz <= 1.0 || !isfinite(xtal_ppb) || xtal_ppb >= 1e9f ||
	    !isfinite(toa_a1_ns) || !isfinite(toa_b_ns) || !isfinite(toa_a2_ns) ||
	    t0_a2 <= t0_a1 || t0_b <= t0_a1 || t0_b >= t0_a2) return r;
	const double scale = (1000.0 / cpu_mhz) * (1.0 - (double)xtal_ppb * 1e-9);
	const double elapsed_b = (double)(t0_b - t0_a1);
	const double elapsed_a2 = (double)(t0_a2 - t0_a1);
	const double span_ns = elapsed_a2 * scale;
	if (span_ns <= 0.0 || span_ns * 1e-6 > FLT_MAX) return r;
	const double ta1 = (double)toa_a1_ns;
	const double tb = elapsed_b * scale + (double)toa_b_ns;
	const double ta2 = span_ns + (double)toa_a2_ns;
	if (ta2 <= ta1) return r;
	const double clos = (ta2 - ta1) - floor(((ta2 - ta1) / 5000000.0) + 0.5) * 5000000.0;
	/* Crystal drift scales with elapsed capture time (t0_b - t0_a1) / (t0_a2 - t0_a1). */
	const double frac = elapsed_b / elapsed_a2;
	/* Interpolate ONLY the residual clock drift `clos`, never `n_hf * 5 ms`! */
	const double ta_interp = ta1 + frac * clos;
	double dt = fmod(tb - ta_interp, 5000000.0);
	if (dt > 2500000.0) dt -= 5000000.0;
	if (dt < -2500000.0) dt += 5000000.0;
	r.xband_rstd_ns = (float)dt;
	r.range_diff_m = r.xband_rstd_ns * NOOTDOA_C_M_PER_NS;
	r.closure_err_ns = (float)clos;
	r.bracket_ms = (float)(span_ns * 1e-6);
	r.valid = 1u;
	return r;
}

uint32_t nootdoa_freq_to_earfcn(uint32_t rf_khz)
{
	if (rf_khz % 100u != 0u) return 0u;
	if (rf_khz >= 1930000u && rf_khz < 1990000u) return 600u + (rf_khz - 1930000u) / 100u;
	if (rf_khz >= 2110000u && rf_khz < 2200000u) return 66436u + (rf_khz - 2110000u) / 100u;
	if (rf_khz >= 2496000u && rf_khz < 2690000u) return 39650u + (rf_khz - 2496000u) / 100u;
	if (rf_khz >= 1805000u && rf_khz < 1880000u) return 1200u + (rf_khz - 1805000u) / 100u;
	return 0u;
}
