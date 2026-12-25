/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Zero-dependency pure-C11 5G NR SS/PBCH block detector & MIB decoder (TS 38.211 / 38.212 / 38.331). */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "nr_ssb.h"
#include "nr_pdcch_pdsch.h"
#include "nr_tables.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const float ssb_two_pi = 6.28318530717958647692f;
static const float ssb_inv_sqrt2 = 0.70710678118654752440f;

/* TS 38.212 7.1.1 interleaver table G(j) for 32-bit PBCH payload. */
static const uint8_t pbch_g[32] = {
	16, 23, 18, 17, 8, 30, 10, 6, 24, 7, 0, 5, 3, 2, 1, 4,
	9, 11, 12, 13, 14, 15, 19, 20, 21, 22, 25, 26, 27, 28, 29, 31
};

/* TS 38.212 Table 5.4.1.1-1 sub-block interleaver (32 entries). */
static const uint8_t pbch_sub[32] = {
	0, 1, 2, 4, 3, 5, 6, 7, 8, 16, 9, 17, 10, 18, 11, 19,
	12, 20, 13, 21, 14, 22, 15, 23, 24, 25, 26, 28, 27, 29, 30, 31
};

/* 56 most reliable positions of N=512 (Q9) in ascending order (matches NoModem nr.c). */
static const uint16_t pbch_info_pos[NR_SSB_PBCH_K] = {
	247, 447, 253, 254, 463, 255, 469, 367, 470, 479, 375, 379, 381, 471, 382, 383,
	473, 483, 415, 431, 474, 439, 475, 485, 441, 476, 443, 477, 486, 489, 444, 445,
	446, 478, 487, 490, 491, 492, 493, 494, 495, 497, 498, 499, 500, 501, 502, 503,
	504, 505, 506, 507, 508, 509, 510, 511
};

void nr_ssb_mseq(int8_t x[127], int tap, unsigned init)
{
	uint8_t s[127];
	for (int i = 0; i < 7; i++) s[i] = (uint8_t)((init >> i) & 1u);
	for (int i = 0; i < 120; i++) s[i + 7] = (uint8_t)(s[i + tap] ^ s[i]);
	for (int i = 0; i < 127; i++) x[i] = (int8_t)(1 - 2 * s[i]);
}

int nr_ssb_pss_val(int nid2, int k)
{
	static int8_t x0[127];
	static int ready = 0;
	if (!ready) {
		/* TS 38.211 7.4.2.2: x(0..6) = {0,1,1,0,1,1,1} => 0x76. */
		nr_ssb_mseq(x0, 4, 0x76u);
		ready = 1;
	}
	return (int)x0[(k + 43 * nid2) % 127];
}

/* Direct-LFSR CRC24C (poly 0x1B2B117, NO 24-ones prepend for PBCH per TS 38.212 7.1.2). */
static uint32_t pbch_crc24c(const uint8_t *bits, int len)
{
	uint32_t crc = 0u;
	for (int i = 0; i < len; i++) {
		const uint32_t msb = (crc >> 23) & 1u;
		crc = (crc << 1) & 0xFFFFFFu;
		if (msb ^ (uint32_t)(bits[i] & 1u)) crc ^= 0x1B2B117u;
	}
	return crc & 0xFFFFFFu;
}

static unsigned bits_u32(const uint8_t *a, int n)
{
	unsigned v = 0u;
	for (int i = 0; i < n; i++) v = (v << 1) | (unsigned)(a[i] & 1u);
	return v;
}

/* Remove DC, mix by -hz, triangular FIR decimate by d (matching NoModem nr_mix). */
static int ssb_mix_decim(const uint32_t *words, int n, int from, int d, float hz,
			 float *out, int max_out)
{
	const int taps = 2 * d - 1;
	float cr[2 * NR_SSB_DEC], ci[2 * NR_SSB_DEC];
	if (from < 0 || from >= n || d < 1 || d > NR_SSB_DEC) return 0;

	int32_t si = 0, sq = 0;
	for (int k = from; k < n; k++) {
		si += (int32_t)(words[k] << 12) >> 22;
		sq += (int32_t)(words[k] << 22) >> 22;
	}
	const float mi = (float)si / (float)(n - from);
	const float mq = (float)sq / (float)(n - from);
	const float w = -ssb_two_pi * hz / NR_SSB_RAW_HZ;
	for (int t = 0; t < taps; t++) {
		const float g = (float)(t < d ? t + 1 : taps - t) / (float)(d * d);
		cr[t] = g * cosf(w * (float)(t - d + 1));
		ci[t] = g * sinf(w * (float)(t - d + 1));
	}
	const float sr = cosf(w * (float)d), sn = sinf(w * (float)d);
	float pr = 1.0f, pi = 0.0f;
	int cnt = 0;
	for (int b = from; cnt < max_out && b + taps <= n; b += d, cnt++) {
		float re = 0.0f, im = 0.0f;
		for (int t = 0; t < taps; t++) {
			const float ii = (float)((int32_t)(words[b + t] << 12) >> 22) - mi;
			const float qq = (float)((int32_t)(words[b + t] << 22) >> 22) - mq;
			re += ii * cr[t] - qq * ci[t];
			im += ii * ci[t] + qq * cr[t];
		}
		out[2 * cnt] = re * pr - im * pi;
		out[2 * cnt + 1] = re * pi + im * pr;
		const float tmp = pr * sr - pi * sn;
		pi = pr * sn + pi * sr;
		pr = tmp;
	}
	return cnt;
}

static void ssb_dft(const float *x, float t0, int first_tone, int count, float *y)
{
	const float sym_len = 1600.0f / 3.0f;
	const int dft_n = 533;
	const int s = (int)floorf(t0);
	for (int k = 0; k < count; k++) {
		const float w = -ssb_two_pi * (float)(first_tone + k) / sym_len;
		const float a = w * ((float)s - t0);
		const float c = cosf(w), sn = sinf(w);
		float pr = cosf(a), pi = sinf(a), re = 0.0f, im = 0.0f;
		for (int j = 0; j < dft_n; j++) {
			const float xr = x[2 * (s + j)];
			const float xi = x[2 * (s + j) + 1];
			re += xr * pr - xi * pi;
			im += xr * pi + xi * pr;
			const float t = pr * c - pi * sn;
			pi = pr * sn + pi * c;
			pr = t;
		}
		y[2 * k] = re;
		y[2 * k + 1] = im;
	}
}

/* Precompute 3 unit-energy 1024-pt forward FFT PSS reference spectra (invariant to u_ssb). */
void nr_ssb_pss_precompute(float *ref_fft)
{
	if (!ref_fft) return;
	const int nfft = 1024;
	const int pss_len = 177;
	const float ratio = 9.0f / 1600.0f; /* 15 kHz / (16 MS/s / 6) == 30 kHz / (16 MS/s / 3) */

	for (int r = 0; r < 3; r++) {
		float *p = ref_fft + r * (2 * nfft);
		memset(p, 0, (size_t)(2 * nfft) * sizeof(float));
		for (int k = 0; k < NR_SSB_PSS_TONES; k++) {
			const float s = (float)nr_ssb_pss_val(r, k);
			const int m = k - 64;
			const float x = 0.5f * ssb_two_pi * (float)m * 15000.0f / NR_SSB_RAW_HZ;
			float h = 1.0f;
			if (fabsf(x) >= 1e-6f) {
				const float sinc = sinf(x * (float)NR_SSB_DEC) / ((float)NR_SSB_DEC * sinf(x));
				h = sinc * sinc;
			}
			const float amp = s * h;
			const float w = ssb_two_pi * (float)m * ratio;
			const float cw = cosf(w), sw = sinf(w);
			float pr = 1.0f, pi = 0.0f;
			for (int t = 0; t < pss_len; t++) {
				p[2 * t] += amp * pr;
				p[2 * t + 1] += amp * pi;
				const float tmp = pr * cw - pi * sw;
				pi = pr * sw + pi * cw;
				pr = tmp;
			}
		}
		float energy = 0.0f;
		for (int t = 0; t < pss_len; t++) {
			energy += p[2 * t] * p[2 * t] + p[2 * t + 1] * p[2 * t + 1];
		}
		const float inv_norm = (energy > 0.0f) ? (1.0f / sqrtf(energy)) : 1.0f;
		for (int t = 0; t < pss_len; t++) {
			p[2 * t] *= inv_norm;
			p[2 * t + 1] *= inv_norm;
		}
		nr_fft_radix2(p, nfft, -1);
	}
}

int nr_ssb_pss_search(const uint32_t *words, int n, float at_off_hz, int u_ssb,
		      int shifts, const float *ref_fft, float *work_buf, nr_pss_hit_t *out)
{
	if (!words || !ref_fft || !work_buf || !out || (u_ssb != 1 && u_ssb != 2) || n < 2000) return -1;
	memset(out, 0, sizeof(*out));
	const int nfft = 1024;
	const int pss_len = 177;
	const int step_lags = nfft - pss_len;
	const int d = NR_SSB_DEC / u_ssb;
	const float fs = NR_SSB_RAW_HZ / (float)d;
	const float hz_bin = fs / (float)nfft;
	const int step_bins = (u_ssb == 1) ? 3 : 2;
	if (shifts < 0) shifts = 0;
	if (shifts > 6) shifts = 6;
	const int eff_shifts = (u_ssb == 1) ? (shifts > 4 ? 4 : shifts) : (shifts > 3 ? 3 : shifts);

	float *xc = work_buf;
	float *prod = work_buf + 2 * nfft;
	float *inv_e = work_buf + 4 * nfft;

	for (int from = 0; from + 200 * d < n; from += step_lags * d) {
		const int m = ssb_mix_decim(words, n, from, d, at_off_hz, prod, nfft);
		if (m < pss_len) break;
		if (m < nfft) {
			memset(prod + 2 * m, 0, (size_t)(2 * (nfft - m)) * sizeof(float));
		}

		const int lags = m - pss_len + 1;
		float total_e = 0.0f;
		for (int i = 0; i < m; i++) {
			total_e += prod[2 * i] * prod[2 * i] + prod[2 * i + 1] * prod[2 * i + 1];
		}
		const float quiet = 1e-5f * total_e + 1e-6f;
		float win_e = 0.0f;
		for (int i = 0; i < pss_len - 1; i++) {
			win_e += prod[2 * i] * prod[2 * i] + prod[2 * i + 1] * prod[2 * i + 1];
		}
		for (int l = 0; l < lags; l++) {
			const int add_i = l + pss_len - 1;
			win_e += prod[2 * add_i] * prod[2 * add_i] + prod[2 * add_i + 1] * prod[2 * add_i + 1];
			inv_e[l] = (win_e > quiet) ? (1.0f / win_e) : 0.0f;
			win_e -= prod[2 * l] * prod[2 * l] + prod[2 * l + 1] * prod[2 * l + 1];
		}
		memcpy(xc, prod, (size_t)(2 * nfft) * sizeof(float));
		nr_fft_radix2(xc, nfft, -1);

		for (int r = 0; r < 3; r++) {
			const float *p = ref_fft + r * (2 * nfft);
			for (int s = -eff_shifts; s <= eff_shifts; s++) {
				const int shift = s * step_bins;
				for (int k = 0; k < nfft; k++) {
					const float *q = p + 2 * ((k - shift) & (nfft - 1));
					const float xr = xc[2 * k];
					const float xi = xc[2 * k + 1];
					prod[2 * k] = xr * q[0] + xi * q[1];
					prod[2 * k + 1] = xi * q[0] - xr * q[1];
				}
				nr_fft_radix2(prod, nfft, 1);
				float bm = 0.0f;
				int bp = 0;
				for (int l = 0; l < lags; l++) {
					const float pr = prod[2 * l];
					const float pi = prod[2 * l + 1];
					const float v = (pr * pr + pi * pi) * inv_e[l];
					if (v > bm) {
						bm = v;
						bp = l;
					}
				}
				if (bm > out->best[r].metric) {
					out->best[r].nid2 = r;
					out->best[r].metric = bm;
					out->best[r].cfo_hz = (float)shift * hz_bin;
					out->best[r].pos_raw = from + bp * d;
				}
			}
		}
	}
	return 0;
}

/* Iterative SC polar decoder for PBCH (N=512, K=56, zero recursion, caller scratch). */
static void pbch_polar_sc_decode(float *llr_root, uint8_t *u_out,
				 float *llr, uint8_t *psum, uint8_t *is_info)
{
	memset(is_info, 0, NR_SSB_POLAR_N);
	for (int k = 0; k < NR_SSB_PBCH_K; k++) is_info[pbch_info_pos[k]] = 1;
	memset(psum, 0, 2 * NR_SSB_POLAR_N);
	memcpy(llr + NR_SSB_POLAR_N, llr_root, NR_SSB_POLAR_N * sizeof(float));

	int k_idx = 0;
	for (int idx = 0; idx < NR_SSB_POLAR_N; idx++) {
		int first_d = 9;
		if (idx > 0) {
			first_d = 0;
			while (((idx >> first_d) & 1) == 0) first_d++;
			first_d++;
		}
		for (int d = first_d; d >= 1; d--) {
			const int len = 1 << (d - 1);
			const float *in = llr + (1 << d);
			float *o = llr + (1 << (d - 1));
			if (((idx >> (d - 1)) & 1) == 0) {
				for (int i = 0; i < len; i++) {
					const float a = in[i], b = in[i + len];
					const float m = fabsf(a) < fabsf(b) ? fabsf(a) : fabsf(b);
					o[i] = ((a < 0.0f) != (b < 0.0f)) ? -m : m;
				}
			} else {
				const uint8_t *ps = psum + (1 << d);
				for (int i = 0; i < len; i++) {
					o[i] = ps[i] ? (in[i + len] - in[i]) : (in[i + len] + in[i]);
				}
			}
		}
		uint8_t bit = (is_info[idx] && llr[1] < 0.0f) ? 1u : 0u;
		if (is_info[idx]) {
			/* Map sorted idx back to pbch_info_pos index k. */
			for (int k = 0; k < NR_SSB_PBCH_K; k++) {
				if (pbch_info_pos[k] == (uint16_t)idx) {
					u_out[k] = bit;
					break;
				}
			}
			k_idx++;
		}
		psum[1] = bit;
		int d = 1;
		for (; d <= 9; d++) {
			if (((idx >> (d - 1)) & 1) == 0) break;
			const int len = 1 << (d - 1);
			uint8_t *par = psum + (1 << d);
			const uint8_t *lft = psum + (1 << (d - 1));
			for (int i = 0; i < len; i++) {
				const uint8_t rr = lft[i];
				const uint8_t ll = par[i];
				par[i] = (uint8_t)(ll ^ rr);
				par[i + len] = rr;
			}
		}
		if (d <= 9) {
			memcpy(psum + (1 << d), psum + (1 << (d - 1)), (size_t)(1 << (d - 1)));
		}
	}
	(void)k_idx;
}

static bool pbch_unpack_mib(uint8_t c[NR_SSB_PBCH_K], int half_exp, nr_ssb_cell_t *out)
{
	if (pbch_crc24c(c, 32) != bits_u32(c + 32, 24)) return false;

	nr_gold_t scr;
	nr_gold_init(&scr, (uint32_t)out->pci);
	const unsigned sfn_23 = ((unsigned)c[pbch_g[7]] << 1) | (unsigned)c[pbch_g[8]];
	nr_gold_advance(&scr, (int)(29u * sfn_23));
	for (int i = 0; i < 32; i++) {
		if (i != pbch_g[7] && i != pbch_g[8] && i != pbch_g[10]) {
			c[i] ^= nr_gold_bit(&scr);
		}
	}
	uint8_t a[32];
	for (int i = 0, sfn = 0, other = 14; i < 32; i++) {
		const int gi = ((i >= 1 && i <= 6) || (i >= 24 && i <= 27))
				       ? sfn++
				       : (i == 28 ? 10 : (i > 28 ? i - 18 : other++));
		a[i] = c[pbch_g[gi]];
	}
	if (a[0] != 0 || (half_exp >= 0 && (int)a[28] != half_exp)) return false;

	out->sfn = (int)((bits_u32(a + 1, 6) << 4) | bits_u32(a + 24, 4));
	out->scs = a[7] ? 30 : 15;
	out->kssb = (int)(((unsigned)a[29] << 4) | bits_u32(a + 8, 4));
	out->dmrs_pos = a[12] ? 3 : 2;
	out->coreset0 = (int)bits_u32(a + 13, 4);
	out->ss0 = (int)bits_u32(a + 17, 4);
	out->barred = (a[21] == 0);
	out->half = (int)a[28];
	return true;
}

static bool try_pbch_hyp(const float *y, int i, int lmax, float *scratch, nr_ssb_cell_t *out)
{
	enum { reach = 16 };
	const int id = out->pci, v = id % 4;
	/* scratch starts at work_buf + 6752 (needs 2040 floats -> ends at 8792 < 9216). */
	float *llr = scratch;
	float *sc_llr = scratch + NR_SSB_POLAR_N;
	uint8_t *psum = (uint8_t *)(scratch + 3 * NR_SSB_POLAR_N);
	uint8_t *is_info = psum + 2 * NR_SSB_POLAR_N;
	float *h = scratch + 3 * NR_SSB_POLAR_N + 384;
	uint8_t c[NR_SSB_PBCH_K];
	memset(llr, 0, NR_SSB_POLAR_N * sizeof(float));

	nr_gold_t dg, scr;
	const uint32_t c_dmrs = (uint32_t)((((i + 1) * (id / 4 + 1)) << 11) + ((i + 1) << 6) + v);
	nr_gold_init(&dg, c_dmrs);
	nr_gold_init(&scr, (uint32_t)id);
	nr_gold_advance(&scr, (i & (lmax - 1)) * NR_SSB_PBCH_E);

	int e = 0;
	for (int sym = 0; sym < 3; sym++) {
		const float *row = y + sym * 2 * NR_SSB_TONES;
		for (int k = v; k < NR_SSB_TONES; k += 4) {
			float *hp = &h[2 * (k / 4)];
			hp[0] = hp[1] = 0.0f;
			if (sym == 1 && k >= 48 && k < 192) continue;
			const float pr = (1.0f - 2.0f * nr_gold_bit(&dg)) * ssb_inv_sqrt2;
			const float pi = (1.0f - 2.0f * nr_gold_bit(&dg)) * ssb_inv_sqrt2;
			hp[0] = row[2 * k] * pr + row[2 * k + 1] * pi;
			hp[1] = row[2 * k + 1] * pr - row[2 * k] * pi;
		}
		for (int k = 0; k < NR_SSB_TONES; k++) {
			if ((k % 4) == v || (sym == 1 && k >= 48 && k < 192)) continue;
			float re = 0.0f, im = 0.0f;
			for (int p = 0; p < 60; p++) {
				const int far = abs(4 * p + v - k);
				if (far > reach) continue;
				const float w = (float)(reach + 4 - far);
				re += w * h[2 * p];
				im += w * h[2 * p + 1];
			}
			const float zr = row[2 * k] * re + row[2 * k + 1] * im;
			const float zi = row[2 * k + 1] * re - row[2 * k] * im;
			const float s0 = nr_gold_bit(&scr) ? -1.0f : 1.0f;
			const float s1 = nr_gold_bit(&scr) ? -1.0f : 1.0f;
			const int n0 = e % NR_SSB_POLAR_N;
			llr[pbch_sub[n0 / 16] * 16 + (n0 % 16)] += zr * s0;
			e++;
			const int n1 = e % NR_SSB_POLAR_N;
			llr[pbch_sub[n1 / 16] * 16 + (n1 % 16)] += zi * s1;
			e++;
		}
	}
	pbch_polar_sc_decode(llr, c, sc_llr, psum, is_info);
	return pbch_unpack_mib(c, lmax == 4 ? (i >> 2) : -1, out);
}

/* Time-domain NR PSS correlation for fine CFO/timing refinement inside nr_ssb_decode. */
static void pss_corr_single(const float *x, int m, int nid2, float cfo_hz, int u_ssb,
			    float *ref_r, float *ref_i, float *best_metric, int *best_pos)
{
	const float fs = NR_SSB_RAW_HZ / (float)(NR_SSB_DEC / u_ssb);
	const float df = 15000.0f * (float)u_ssb;
	const int pss_len = 177;
	memset(ref_r, 0, (size_t)pss_len * sizeof(float));
	memset(ref_i, 0, (size_t)pss_len * sizeof(float));
	for (int k = 0; k < 127; k++) {
		const float s = (float)nr_ssb_pss_val(nid2, k);
		const float f = (float)(k - 64) * df + cfo_hz;
		const float w = ssb_two_pi * f / fs;
		const float cw = cosf(w), sw = sinf(w);
		float pr = 1.0f, pi = 0.0f;
		for (int t = 0; t < pss_len; t++) {
			ref_r[t] += s * pr;
			ref_i[t] += s * pi;
			const float tmp = pr * cw - pi * sw;
			pi = pr * sw + pi * cw;
			pr = tmp;
		}
	}
	float ref_e = 0.0f;
	for (int t = 0; t < pss_len; t++) ref_e += ref_r[t] * ref_r[t] + ref_i[t] * ref_i[t];
	float bm = 0.0f;
	int bp = 0;
	for (int pos = 0; pos + pss_len <= m; pos++) {
		float cr = 0.0f, ci = 0.0f, xe = 0.0f;
		for (int t = 0; t < pss_len; t++) {
			const float xr = x[2 * (pos + t)];
			const float xi = x[2 * (pos + t) + 1];
			cr += xr * ref_r[t] + xi * ref_i[t];
			ci += xi * ref_r[t] - xr * ref_i[t];
			xe += xr * xr + xi * xi;
		}
		const float met = (cr * cr + ci * ci) / (ref_e * xe + 1e-6f);
		if (met > bm) {
			bm = met;
			bp = pos;
		}
	}
	*best_metric = bm;
	*best_pos = bp;
}

int nr_ssb_decode(const uint32_t *words, int n, int at_raw, int nid2, float hz,
		  int u_ssb, float *work_buf, nr_ssb_cell_t *out)
{
	if (!words || !work_buf || !out || (u_ssb != 1 && u_ssb != 2)) return 0;
	memset(out, 0, sizeof(*out));
	const int lmax = 4 * u_ssb;
	const int d = NR_SSB_DEC / u_ssb;
	const int from = at_raw - 120 * d;

	float *x_dec = work_buf;
	const int m = ssb_mix_decim(words, n, from < 0 ? 0 : from, d, hz, x_dec, 420);
	if (m < 180) return 0;

	/* Fine CFO & timing search around initial FFT estimate (covers +-1 step bin). */
	float best_met = 0.0f, best_cfo = 0.0f;
	int best_pos = 0;
	const float fine_step = 500.0f * (float)u_ssb;
	float *ref_r = work_buf + 6240;
	float *ref_i = ref_r + 177;
	for (int s = -8; s <= 8; s++) {
		float met = 0.0f;
		int pos = 0;
		pss_corr_single(x_dec, m, nid2, (float)s * fine_step, u_ssb, ref_r, ref_i, &met, &pos);
		if (met > best_met) {
			best_met = met;
			best_pos = pos;
			best_cfo = (float)s * fine_step;
		}
	}
	if (best_met <= 0.05f) return 0;
	out->cfo_hz = hz + best_cfo;
	out->snr_db = 10.0f * log10f(best_met / (1.001f - best_met));
	out->pss_raw_pos = (from < 0 ? 0 : from) + best_pos * d;

	const int d2 = 2 / u_ssb;
	const int start = out->pss_raw_pos - 24 * d2;
	float *x = work_buf;
	float *y = work_buf + 4800;
	if (ssb_mix_decim(words, n, start, d2, out->cfo_hz, x, 2340) < 2325) return 0;

	const float sym_step = (1600.0f / 3.0f) * (1.0f + 144.0f / 2048.0f);
	const float t0 = 24.0f;
	float *h = work_buf + 6240;
	float *z = h + 2 * 127;
	ssb_dft(x, t0, -64, 127, h);
	ssb_dft(x, t0 + 2.0f * sym_step, -64, 127, y);

	float e = 0.0f, sr = 0.0f, si = 0.0f;
	for (int k = 0; k < 127; k++) {
		float re = 0.0f, im = 0.0f;
		for (int j = (k < 8 ? 0 : k - 8); j <= k + 8 && j < 127; j++) {
			const float pv = (float)nr_ssb_pss_val(nid2, j);
			re += pv * h[2 * j];
			im += pv * h[2 * j + 1];
		}
		sr += (float)nr_ssb_pss_val(nid2, k) * h[2 * k];
		si += (float)nr_ssb_pss_val(nid2, k) * h[2 * k + 1];
		z[2 * k] = y[2 * k] * re + y[2 * k + 1] * im;
		z[2 * k + 1] = y[2 * k + 1] * re - y[2 * k] * im;
		e += z[2 * k] * z[2 * k] + z[2 * k + 1] * z[2 * k + 1];
	}
	out->signal_db = 10.0f * log10f((sr * sr + si * si) / (127.0f * 533.0f * 533.0f * 262144.0f) + 1e-12f);

	int8_t x0[127], x1[127];
	nr_ssb_mseq(x0, 4, 1u);
	nr_ssb_mseq(x1, 1, 1u);
	float second = 0.0f;
	for (int id = nid2; id < 1008; id += 3) {
		const int m0 = 15 * (id / 336) + 5 * nid2;
		const int m1 = (id / 3) % 112;
		float re = 0.0f, im = 0.0f;
		for (int k = 0; k < 127; k++) {
			const float sv = (float)(x0[(k + m0) % 127] * x1[(k + m1) % 127]);
			re += sv * z[2 * k];
			im += sv * z[2 * k + 1];
		}
		const float v = (re * re + im * im) / (127.0f * e + 1e-9f);
		if (v > out->sss_metric) {
			second = out->sss_metric;
			out->sss_metric = v;
			out->pci = id;
		} else if (v > second) {
			second = v;
		}
	}
	if (out->sss_metric < 0.08f || out->sss_metric < 1.3f * second) return 0;

	for (int s = 0; s < 3; s++) {
		ssb_dft(x, t0 + (float)(s + 1) * sym_step, -120, NR_SSB_TONES, y + 2 * NR_SSB_TONES * s);
	}
	float *pbch_scratch = work_buf + 6752;
	for (int i = 0; i < 8 && !out->mib; i++) {
		out->ssb_idx = i & (lmax - 1);
		out->mib = try_pbch_hyp(y, i, lmax, pbch_scratch, out);
	}
	return 1 + (out->mib ? 1 : 0);
}

static float ssb_gauss(uint32_t *seed)
{
	*seed ^= *seed << 13;
	*seed ^= *seed >> 17;
	*seed ^= *seed << 5;
	float u1 = (float)(*seed >> 8) / (float)(1u << 24);
	*seed ^= *seed << 13;
	*seed ^= *seed >> 17;
	*seed ^= *seed << 5;
	float u2 = (float)(*seed >> 8) / (float)(1u << 24);
	if (u1 < 1e-7f) u1 = 1e-7f;
	return sqrtf(-2.0f * logf(u1)) * cosf(ssb_two_pi * u2);
}

/* Pack MIB, scramble, CRC24C, polar-encode, rate-match, and map into 4x240 SSB grid @ 16 MS/s. */
void nr_ssb_synth_16m(uint32_t *words, int n, int pss_raw_pos, int u_ssb,
		      const nr_ssb_cell_t *cfg, float cfo_hz, float snr_db, uint32_t *seed)
{
	const int lmax = 4 * u_ssb;
	const int id = cfg->pci, nid2 = id % 3, v = id % 4;
	const int i_hyp = cfg->ssb_idx | (lmax == 4 ? (cfg->half << 2) : 0);
	uint8_t a[32] = {0};
	for (int b = 0; b < 6; b++) a[1 + b] = (uint8_t)((cfg->sfn >> (9 - b)) & 1);
	a[7] = (uint8_t)(cfg->scs == 30 ? 1 : 0);
	for (int b = 0; b < 4; b++) a[8 + b] = (uint8_t)((cfg->kssb >> (3 - b)) & 1);
	a[12] = (uint8_t)(cfg->dmrs_pos == 3 ? 1 : 0);
	for (int b = 0; b < 4; b++) a[13 + b] = (uint8_t)((cfg->coreset0 >> (3 - b)) & 1);
	for (int b = 0; b < 4; b++) a[17 + b] = (uint8_t)((cfg->ss0 >> (3 - b)) & 1);
	a[21] = (uint8_t)(cfg->barred ? 0 : 1);
	for (int b = 0; b < 4; b++) a[24 + b] = (uint8_t)((cfg->sfn >> (3 - b)) & 1);
	a[28] = (uint8_t)(cfg->half & 1);
	a[29] = (uint8_t)((cfg->kssb >> 4) & 1);

	uint8_t c[NR_SSB_PBCH_K] = {0};
	for (int i = 0, sfn = 0, other = 14; i < 32; i++) {
		const int gi = ((i >= 1 && i <= 6) || (i >= 24 && i <= 27))
				       ? sfn++
				       : (i == 28 ? 10 : (i > 28 ? i - 18 : other++));
		c[pbch_g[gi]] = a[i];
	}
	nr_gold_t scr;
	nr_gold_init(&scr, (uint32_t)id);
	const unsigned sfn_23 = ((unsigned)c[pbch_g[7]] << 1) | (unsigned)c[pbch_g[8]];
	nr_gold_advance(&scr, (int)(29u * sfn_23));
	for (int i = 0; i < 32; i++) {
		if (i != pbch_g[7] && i != pbch_g[8] && i != pbch_g[10]) c[i] ^= nr_gold_bit(&scr);
	}
	const uint32_t crc = pbch_crc24c(c, 32);
	for (int i = 0; i < 24; i++) c[32 + i] = (uint8_t)((crc >> (23 - i)) & 1u);

	uint8_t u[NR_SSB_POLAR_N] = {0}, y[NR_SSB_POLAR_N] = {0};
	for (int k = 0; k < NR_SSB_PBCH_K; k++) u[pbch_info_pos[k]] = c[k];
	for (int s = 0; s < 9; s++) {
		const int half = 1 << s;
		for (int b = 0; b < NR_SSB_POLAR_N; b += half << 1) {
			for (int j = 0; j < half; j++) u[b + j] ^= u[b + j + half];
		}
	}
	for (int i = 0; i < NR_SSB_POLAR_N; i++) y[i] = u[pbch_sub[i / 16] * 16 + (i % 16)];

	float grid_r[4][NR_SSB_TONES], grid_i[4][NR_SSB_TONES];
	memset(grid_r, 0, sizeof(grid_r));
	memset(grid_i, 0, sizeof(grid_i));
	for (int k = 0; k < 127; k++) grid_r[0][56 + k] = (float)nr_ssb_pss_val(nid2, k);
	int8_t x0[127], x1[127];
	nr_ssb_mseq(x0, 4, 1u);
	nr_ssb_mseq(x1, 1, 1u);
	const int m0 = 15 * (id / 336) + 5 * nid2, m1 = (id / 3) % 112;
	for (int k = 0; k < 127; k++) grid_r[2][56 + k] = (float)(x0[(k + m0) % 127] * x1[(k + m1) % 127]);

	nr_gold_t dg, pscr;
	nr_gold_init(&dg, (uint32_t)((((i_hyp + 1) * (id / 4 + 1)) << 11) + ((i_hyp + 1) << 6) + v));
	nr_gold_init(&pscr, (uint32_t)id);
	nr_gold_advance(&pscr, (i_hyp & (lmax - 1)) * NR_SSB_PBCH_E);
	int e = 0;
	for (int sym = 0; sym < 3; sym++) {
		for (int k = 0; k < NR_SSB_TONES; k++) {
			if (sym == 1 && k >= 48 && k < 192) continue;
			if ((k % 4) == v) {
				grid_r[sym + 1][k] = (1.0f - 2.0f * nr_gold_bit(&dg)) * ssb_inv_sqrt2;
				grid_i[sym + 1][k] = (1.0f - 2.0f * nr_gold_bit(&dg)) * ssb_inv_sqrt2;
			} else {
				const uint8_t b0 = (uint8_t)(y[e++ % NR_SSB_POLAR_N] ^ nr_gold_bit(&pscr));
				const uint8_t b1 = (uint8_t)(y[e++ % NR_SSB_POLAR_N] ^ nr_gold_bit(&pscr));
				grid_r[sym + 1][k] = (1.0f - 2.0f * b0) * ssb_inv_sqrt2;
				grid_i[sym + 1][k] = (1.0f - 2.0f * b1) * ssb_inv_sqrt2;
			}
		}
	}

	const float tu = (1600.0f / 1.5f) / (float)u_ssb;
	const float cp = tu * (144.0f / 2048.0f);
	const float df = 15000.0f * (float)u_ssb;
	const float amp = 22.0f;
	const float noise = 22.0f * sqrtf(127.0f) * powf(10.0f, -snr_db / 20.0f) * ssb_inv_sqrt2;
	const float ch_r = cosf(0.42f), ch_i = sinf(0.42f);
	for (int t = 0; t < n; t++) {
		float re = 0.0f, im = 0.0f;
		const float rel = (float)(t - pss_raw_pos);
		const int sym = (int)floorf((rel + cp) / (tu + cp));
		if (sym >= 0 && sym < 4 && rel >= (float)sym * (tu + cp) - cp &&
		    rel < (float)sym * (tu + cp) + tu) {
			const float ts = rel - (float)sym * (tu + cp);
			for (int k = 0; k < NR_SSB_TONES; k++) {
				if (grid_r[sym][k] == 0.0f && grid_i[sym][k] == 0.0f) continue;
				const float ph = ssb_two_pi * ((float)(k - 120) * df * ts / NR_SSB_RAW_HZ);
				const float cr = cosf(ph), ci = sinf(ph);
				re += grid_r[sym][k] * cr - grid_i[sym][k] * ci;
				im += grid_r[sym][k] * ci + grid_i[sym][k] * cr;
			}
			const float cph = ssb_two_pi * cfo_hz * ((float)t / NR_SSB_RAW_HZ);
			const float cr = cosf(cph), ci = sinf(cph);
			const float xr = re * cr - im * ci;
			const float xi = re * ci + im * cr;
			re = (xr * ch_r - xi * ch_i) * amp;
			im = (xr * ch_i + xi * ch_r) * amp;
		}
		int qi = (int)lroundf(re + noise * ssb_gauss(seed));
		int qq = (int)lroundf(im + noise * ssb_gauss(seed));
		if (qi > 511) qi = 511; else if (qi < -512) qi = -512;
		if (qq > 511) qq = 511; else if (qq < -512) qq = -512;
		words[t] = (((uint32_t)qi & 0x3FFu) << 10) | ((uint32_t)qq & 0x3FFu);
	}
}

#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
