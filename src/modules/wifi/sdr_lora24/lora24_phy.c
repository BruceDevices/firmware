/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Pure-C11 SX1280 2.4 GHz LoRa / ExpressLRS CSS receiver.
 * Zero static .bss, zero heap allocations, < 1 KB stack per function. */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#define LORA24_RX_ONLY 1
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "lora24_phy.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define LORA24_PI 3.14159265358979323846f
#define LORA24_TWO_PI 6.28318530717958647692f
#define LORA24_MAX_BB 5120
#define LORA24_MAX_SYMS 256
#define LORA24_MAX_NIBS 520

/* Scratch slices inside caller arena (total <= LORA24_ARENA_FLOATS = 16384). */
typedef struct {
	float *up_ref;    /* [2 * 256] = 512 */
	float *dn_ref;    /* [2 * 256] = 512 */
	float *fft_buf;   /* [2 * 1024] = 2048 (4x zero-padded FFT up to SF8) */
	float *pwr_acc;   /* [1024] = 1024 (reused as soft LLR scratch) */
	float *bb;        /* [2 * 5120] = 10240 (full 3-bank span at 1625 kHz) */
	uint8_t *nibs;    /* [520] */
	uint8_t *bytes;   /* [260] */
} l24_arena_t;

static void arena_bind(float *arena, l24_arena_t *a)
{
	a->up_ref = arena;
	a->dn_ref = arena + 512;
	a->fft_buf = arena + 1024;
	a->pwr_acc = arena + 3072;
	a->bb = arena + 4096;
	uint8_t *tail = (uint8_t *)(arena + 14336);
	a->nibs = tail;
	a->bytes = tail + LORA24_MAX_NIBS;
}

static void fft_radix2(float *buf, int n, int dir)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) {
			const float tr = buf[2 * i], ti = buf[2 * i + 1];
			buf[2 * i] = buf[2 * j];
			buf[2 * i + 1] = buf[2 * j + 1];
			buf[2 * j] = tr;
			buf[2 * j + 1] = ti;
		}
	}
	for (int len = 2; len <= n; len <<= 1) {
		const float ang = (float)dir * LORA24_TWO_PI / (float)len;
		const float wlr = cosf(ang), wli = sinf(ang);
		const int half = len >> 1;
		for (int i = 0; i < n; i += len) {
			float wr = 1.0f, wi = 0.0f;
			for (int j = 0; j < half; j++) {
				const int pa = 2 * (i + j);
				const int pb = 2 * (i + j + half);
				const float vr = buf[pb] * wr - buf[pb + 1] * wi;
				const float vi = buf[pb] * wi + buf[pb + 1] * wr;
				buf[pb] = buf[pa] - vr;
				buf[pb + 1] = buf[pa + 1] - vi;
				buf[pa] += vr;
				buf[pa + 1] += vi;
				const float nwr = wr * wlr - wi * wli;
				wi = wr * wli + wi * wlr;
				wr = nwr;
			}
		}
	}
}

static void build_chirps(float *up, float *dn, int n)
{
	const float fn = (float)n;
	for (int i = 0; i < n; i++) {
		const float fi = (float)i;
		const float ang = LORA24_TWO_PI * (fi * fi / (2.0f * fn) - 0.5f * fi);
		const float c = cosf(ang), s = sinf(ang);
		up[2 * i] = c;
		up[2 * i + 1] = s;
		dn[2 * i] = c;
		dn[2 * i + 1] = -s;
	}
}

static uint32_t iq_word_at(const lora24_iq_view_t *iq, uint32_t idx)
{
	uint32_t off = idx;
	for (unsigned s = 0; s < iq->n_segs; s++) {
		if (off < iq->counts[s]) return iq->words[s][off];
		off -= iq->counts[s];
	}
	return 0u;
}

static void iq_mean(const lora24_iq_view_t *iq, float *mi, float *mq)
{
	int64_t si = 0, sq = 0;
	uint32_t cnt = 0;
	const uint32_t step = (iq->total > 4096u) ? (iq->total / 4096u) : 1u;
	for (unsigned s = 0; s < iq->n_segs; s++) {
		const uint32_t *w = iq->words[s];
		for (uint32_t k = 0; k < iq->counts[s]; k += step) {
			si += (int32_t)(w[k] << 12) >> 22;
			sq += (int32_t)(w[k] << 22) >> 22;
			cnt++;
		}
	}
	if (cnt == 0u) {
		*mi = *mq = 0.0f;
		return;
	}
	*mi = (float)si / (float)cnt;
	*mq = (float)sq / (float)cnt;
}

static float sinc_hann_tap(float d, float ratio, float half_w)
{
	const float u = d / ratio;
	const float pu = LORA24_PI * u;
	const float s = (fabsf(u) < 1e-5f) ? 1.0f : (sinf(pu) / pu);
	const float win = 0.5f * (1.0f + cosf(LORA24_PI * d / half_w));
	return s * win;
}

static void decim_one_sample(const lora24_iq_view_t *iq, float c, float ratio, int half_w,
			     float if_hz, float step_r, float step_i, float mi, float mq,
			     float *re_out, float *im_out)
{
	int t0 = (int)ceilf(c - (float)half_w);
	int t1 = (int)floorf(c + (float)half_w);
	if (t0 < 0) t0 = 0;
	if (t1 >= (int)iq->total) t1 = (int)iq->total - 1;
	if (t0 > t1) {
		*re_out = 0.0f;
		*im_out = 0.0f;
		return;
	}

	float pr = 1.0f, pi = 0.0f;
	if (if_hz != 0.0f) {
		const double turns = fmod((double)t0 * (double)if_hz / (double)iq->fs_hz, 1.0);
		const float ang = (float)(-LORA24_TWO_PI * turns);
		pr = cosf(ang);
		pi = sinf(ang);
	}

	float re = 0.0f, im = 0.0f, wsum = 0.0f;
	const float fhw = (float)half_w;
	for (int t = t0; t <= t1; t++) {
		const uint32_t w = iq_word_at(iq, (uint32_t)t);
		float si = (float)((int32_t)(w << 12) >> 22) - mi;
		float sq = (float)((int32_t)(w << 22) >> 22) - mq;
		if (if_hz != 0.0f) {
			const float mr = si * pr - sq * pi;
			const float mq2 = si * pi + sq * pr;
			si = mr;
			sq = mq2;
			const float npr = pr * step_r - pi * step_i;
			pi = pr * step_i + pi * step_r;
			pr = npr;
		}
		const float tap = sinc_hann_tap((float)t - c, ratio, fhw);
		re += si * tap;
		im += sq * tap;
		wsum += tap;
	}
	if (wsum > 1e-6f) {
		const float inv = 1.0f / wsum;
		*re_out = re * inv;
		*im_out = im * inv;
	} else {
		*re_out = 0.0f;
		*im_out = 0.0f;
	}
}

/* Hann-windowed sinc LPF rational downconverter with optional digital IF mixer. */
static int decim_to_bw_at(const lora24_iq_view_t *iq, float raw_start, float bw_hz,
			  float if_hz, float mi, float mq, float *bb, int max_bb)
{
	const float ratio = iq->fs_hz / bw_hz;
	int half_w = (int)ceilf(2.0f * ratio);
	if (half_w < 2) half_w = 2;
	if (half_w > 160) half_w = 160;
	const int out_n = (int)floorf(((float)iq->total - 1.0f - raw_start) / ratio) + 1;
	const int count = (out_n < max_bb) ? out_n : max_bb;
	if (count <= 0) return 0;

	const float step_ang = (if_hz != 0.0f) ? (-LORA24_TWO_PI * if_hz / iq->fs_hz) : 0.0f;
	const float step_r = (if_hz != 0.0f) ? cosf(step_ang) : 1.0f;
	const float step_i = (if_hz != 0.0f) ? sinf(step_ang) : 0.0f;

	for (int m = 0; m < count; m++) {
		const float c = raw_start + (float)m * ratio;
		decim_one_sample(iq, c, ratio, half_w, if_hz, step_r, step_i, mi, mq,
				 &bb[2 * m], &bb[2 * m + 1]);
	}
	return count;
}

static void dechirp_load(const float *bb, int bb_len, int off, const float *ref,
			 int n, float cfo_bins, float *fft_buf)
{
	const float w = -LORA24_TWO_PI * cfo_bins / (float)n;
	const float cw = cosf(w), sw = sinf(w);
	float pr = 1.0f, pi = 0.0f;
	for (int i = 0; i < n; i++) {
		float xr = 0.0f, xi = 0.0f;
		const int idx = off + i;
		if (idx >= 0 && idx < bb_len) {
			const float sr = bb[2 * idx], si = bb[2 * idx + 1];
			xr = sr * pr - si * pi;
			xi = sr * pi + si * pr;
		}
		const float rr = ref[2 * i], ri = ref[2 * i + 1];
		fft_buf[2 * i] = xr * rr - xi * ri;
		fft_buf[2 * i + 1] = xr * ri + xi * rr;
		const float tmp = pr * cw - pi * sw;
		pi = pr * sw + pi * cw;
		pr = tmp;
	}
}

static float interp_log_parab(float em, float e0, float ep)
{
	const float lm = logf(em + 1e-12f);
	const float l0 = logf(e0 + 1e-12f);
	const float lp = logf(ep + 1e-12f);
	const float d = lm - 2.0f * l0 + lp;
	float delta = (fabsf(d) > 1e-6f) ? (0.5f * (lm - lp) / d) : 0.0f;
	if (delta > 0.5f) delta = 0.5f;
	if (delta < -0.5f) delta = -0.5f;
	return delta;
}

static float signed_bin(float bin, int n)
{
	while (bin >= 0.5f * (float)n) bin -= (float)n;
	while (bin < -0.5f * (float)n) bin += (float)n;
	return bin;
}

static int bin_dist(int a, int b, int n)
{
	int d = abs(a - b);
	if (d > n / 2) d = n - d;
	return d;
}

/* Dechirp N samples at bb[off..] against ref[], FFT, return peak bin, magnitude^2, noise floor. */
static int dechirp_peak(const float *bb, int bb_len, int off, const float *ref,
			int n, float cfo_bins, float *fft_buf,
			float *peak_e_out, float *avg_e_out, float *sub_bin_out)
{
	dechirp_load(bb, bb_len, off, ref, n, cfo_bins, fft_buf);
	fft_radix2(fft_buf, n, -1);

	float best = -1.0f, sum = 0.0f;
	int bp = 0;
	for (int k = 0; k < n; k++) {
		const float e = fft_buf[2 * k] * fft_buf[2 * k] + fft_buf[2 * k + 1] * fft_buf[2 * k + 1];
		sum += e;
		if (e > best) {
			best = e;
			bp = k;
		}
	}
	if (peak_e_out) *peak_e_out = best;
	if (avg_e_out) {
		const float denom = (float)(n > 1 ? n - 1 : 1);
		*avg_e_out = (sum - best) / denom;
	}
	if (sub_bin_out) {
		const int km = (bp - 1) & (n - 1);
		const int kp = (bp + 1) & (n - 1);
		const float em = fft_buf[2 * km] * fft_buf[2 * km] + fft_buf[2 * km + 1] * fft_buf[2 * km + 1];
		const float ep = fft_buf[2 * kp] * fft_buf[2 * kp] + fft_buf[2 * kp + 1] * fft_buf[2 * kp + 1];
		*sub_bin_out = (float)bp + interp_log_parab(em, best, ep);
	}
	return bp;
}

/* 4x zero-padded non-coherent power accumulation across n_syms symbols. */
static float dechirp_zp_acc(const float *bb, int bb_len, int off0, int n_syms,
			    const float *ref, int n, float cfo_bins,
			    float *fft_buf, float *pwr_acc,
			    float *pk_out, float *avg_out)
{
	const int n_fft = 4 * n;
	memset(pwr_acc, 0, (size_t)n_fft * sizeof(float));
	for (int s = 0; s < n_syms; s++) {
		dechirp_load(bb, bb_len, off0 + s * n, ref, n, cfo_bins, fft_buf);
		memset(fft_buf + 2 * n, 0, (size_t)(2 * (n_fft - n)) * sizeof(float));
		fft_radix2(fft_buf, n_fft, -1);
		for (int k = 0; k < n_fft; k++) {
			const float re = fft_buf[2 * k];
			const float im = fft_buf[2 * k + 1];
			pwr_acc[k] += re * re + im * im;
		}
	}

	float best = -1.0f;
	int bp = 0;
	for (int k = 0; k < n_fft; k++) {
		if (pwr_acc[k] > best) {
			best = pwr_acc[k];
			bp = k;
		}
	}
	if (pk_out) *pk_out = best;
	if (avg_out) {
		float sum = 0.0f;
		int cnt = 0;
		for (int k = 0; k < n_fft; k++) {
			if (bin_dist(k, bp, n_fft) > 4) {
				sum += pwr_acc[k];
				cnt++;
			}
		}
		*avg_out = (cnt > 0) ? (sum / (float)cnt) : 1e-6f;
	}
	const int km = (bp - 1) & (n_fft - 1);
	const int kp = (bp + 1) & (n_fft - 1);
	const float delta = interp_log_parab(pwr_acc[km], best, pwr_acc[kp]);
	return signed_bin(((float)bp + delta) * 0.25f, n);
}

/* Locate preamble upchirp run (2-phase half-symbol search for full detection sensitivity). */
static bool find_preamble_run(const l24_arena_t *a, int bb_len, int n, float papr_min,
			      int *best_run_out, int *best_end_out,
			      float *best_pk_out, float *best_noise_out)
{
	const int half = n / 2;
	int best_run = 0, best_end_off = -1;
	float best_score = 0.0f, best_pk = 0.0f, best_noise = 1.0f;
	for (int phase = 0; phase < 2; phase++) {
		const int base = phase * half;
		const int n_win = (bb_len - base) / n;
		int run = 0, run_bin = 0;
		float run_peak = 0.0f, run_noise = 0.0f;
		for (int w = 0; w < n_win; w++) {
			const int off = base + w * n;
			float pk = 0.0f, avg = 0.0f;
			const int b = dechirp_peak(a->bb, bb_len, off, a->dn_ref, n, 0.0f, a->fft_buf, &pk, &avg, NULL);
			const float papr = (avg > 1e-6f) ? (pk / avg) : 0.0f;
			if (papr >= papr_min) {
				if (run > 0 && bin_dist(b, run_bin, n) <= 1) {
					run++;
					run_peak += pk;
					run_noise += avg;
				} else {
					run = 1;
					run_bin = b;
					run_peak = pk;
					run_noise = avg;
				}
				const float score = (float)run * (run_peak / (run_noise > 1e-6f ? run_noise : 1e-6f));
				if (run >= 4 && score > best_score) {
					best_score = score;
					best_run = run;
					best_end_off = off;
					best_pk = run_peak;
					best_noise = run_noise;
				}
			} else {
				run = 0;
			}
		}
	}
	if (best_run < 4 || best_end_off + 4 * n >= bb_len) return false;
	*best_run_out = best_run;
	*best_end_out = best_end_off;
	*best_pk_out = best_pk;
	*best_noise_out = best_noise;
	return true;
}

static bool find_frame_sync(const l24_arena_t *a, int bb_len, int n, float papr_min,
			    float *sfd_chip_out, float *cfo_bins_out, float *sto_out,
			    int *pre_syms_out, float *snr_db_out)
{
	if (bb_len < 6 * n) return false;
	int best_run = 0, best_end_off = -1;
	float best_pk = 0.0f, best_noise = 1.0f;
	if (!find_preamble_run(a, bb_len, n, papr_min, &best_run, &best_end_off, &best_pk, &best_noise)) {
		return false;
	}

	float up_sum = 0.0f;
	int up_cnt = 0;
	const int u_start = best_end_off - (best_run - 1) * n;
	const int u0 = (best_run >= 4) ? (u_start + n) : u_start;
	const int u1 = (best_run >= 3) ? (best_end_off - n) : best_end_off;
	for (int off = u0; off <= u1; off += n) {
		float pk = 0.0f, avg = 0.0f, sub = 0.0f;
		dechirp_peak(a->bb, bb_len, off, a->dn_ref, n, 0.0f, a->fft_buf, &pk, &avg, &sub);
		up_sum += signed_bin(sub, n);
		up_cnt++;
	}
	const float b_up = (up_cnt > 0) ? (up_sum / (float)up_cnt) : 0.0f;

	/* Align window modulo N onto preamble symbol boundary so b_up_al stays within [-0.5, +0.5]. */
	const int shift = -(int)lroundf(b_up);
	int aligned_end = best_end_off + shift;
	if (aligned_end < 0) aligned_end += n;
	const float b_up_al = b_up + (float)shift;

	int sfd_off = -1;
	float best_dn_score = 0.0f, b_dn = 0.0f;
	for (int off = aligned_end + n; off <= aligned_end + 7 * n && off + 2 * n <= bb_len; off += n) {
		float pk0 = 0.0f, avg0 = 0.0f, sub0 = 0.0f;
		float pk1 = 0.0f, avg1 = 0.0f, sub1 = 0.0f;
		dechirp_peak(a->bb, bb_len, off, a->up_ref, n, 0.0f, a->fft_buf, &pk0, &avg0, &sub0);
		dechirp_peak(a->bb, bb_len, off + n, a->up_ref, n, 0.0f, a->fft_buf, &pk1, &avg1, &sub1);
		const float p0 = (avg0 > 1e-6f) ? (pk0 / avg0) : 0.0f;
		const float p1 = (avg1 > 1e-6f) ? (pk1 / avg1) : 0.0f;
		const float pair = p0 + p1;
		if (pair > best_dn_score && p0 >= papr_min * 0.45f && p1 >= papr_min * 0.45f) {
			best_dn_score = pair;
			sfd_off = off;
			const float d0 = signed_bin(sub0, n);
			const float d1 = signed_bin(sub1, n);
			b_dn = (fabsf(d0 - d1) <= 1.5f) ? (0.5f * (d0 + d1)) : ((p0 >= p1) ? d0 : d1);
		}
	}
	if (sfd_off < 0) return false;

	const float cfo_bins = 0.5f * (b_up_al + b_dn);
	const float sto = 0.5f * (b_dn - b_up_al);
	const float sfd_chip = (float)sfd_off + sto;
	if (sfd_chip < 2.0f * (float)n || sfd_chip + 2.25f * (float)n >= (float)bb_len) return false;

	const float lin_snr = (best_pk / (best_noise > 1e-6f ? best_noise : 1e-6f)) / (float)n;
	*sfd_chip_out = sfd_chip;
	*cfo_bins_out = cfo_bins;
	*sto_out = sto;
	*pre_syms_out = best_run;
	*snr_db_out = 10.0f * log10f(lin_snr > 1e-6f ? lin_snr : 1e-6f);
	return true;
}

int lora24_packet_syms(int sf, int cr, int payload_len, bool has_crc, bool implicit_hdr, bool ldro)
{
	if (sf < 5 || sf > 8 || cr < 1 || cr > 4 || payload_len < 0) return -1;
	const int hdr_sf = (sf >= 7) ? (sf - 2) : sf;
	const int pay_sf = ldro ? (sf - 2) : sf;
	const int total_nibs = payload_len * 2 + (has_crc ? 4 : 0);
	if (implicit_hdr) {
		const int blocks = (total_nibs + pay_sf - 1) / pay_sf;
		return blocks * (cr + 4);
	}
	const int rem = (total_nibs > (hdr_sf - 5)) ? (total_nibs - (hdr_sf - 5)) : 0;
	const int blocks = (rem + pay_sf - 1) / pay_sf;
	return 8 + blocks * (cr + 4);
}

static void symbol_bit_llrs(const l24_arena_t *a, int bb_len, int off, int sf, int sf_app,
			    float cfo_bins, float *llr_out)
{
	const int n = 1 << sf;
	const int shift = sf - sf_app;
	const uint32_t mask = (1u << sf_app) - 1u;
	dechirp_load(a->bb, bb_len, off, a->dn_ref, n, cfo_bins, a->fft_buf);
	fft_radix2(a->fft_buf, n, -1);

	float max0[8] = {0}, max1[8] = {0};
	for (int k = 0; k < n; k++) {
		const float re = a->fft_buf[2 * k];
		const float im = a->fft_buf[2 * k + 1];
		const float mag = sqrtf(re * re + im * im);
		const uint32_t g = (lora24_gray_demap((uint32_t)k, sf) >> shift) & mask;
		for (int j = 0; j < sf_app; j++) {
			if ((g >> (sf_app - 1 - j)) & 1u) {
				if (mag > max1[j]) max1[j] = mag;
			} else {
				if (mag > max0[j]) max0[j] = mag;
			}
		}
	}
	for (int j = 0; j < sf_app; j++) {
		llr_out[j] = max1[j] - max0[j];
	}
}

static uint8_t ml_hamming_decode(const float *llr, int cr)
{
	const int cw_len = cr + 4;
	uint8_t best_nib = 0u;
	float best_score = -1e30f;
	for (int nib = 0; nib < 16; nib++) {
		const uint8_t cw = lora24_hamming_encode((uint8_t)nib, cr);
		float score = 0.0f;
		for (int b = 0; b < cw_len; b++) {
			score += ((cw >> b) & 1u) ? llr[b] : -llr[b];
		}
		if (score > best_score) {
			best_score = score;
			best_nib = (uint8_t)nib;
		}
	}
	return best_nib;
}

/* Max-log-MAP soft-decision Gray demap, diagonal deinterleave, and ML Hamming decode. */
static int decode_block_soft(const l24_arena_t *a, int bb_len, int sym_bb_off,
			     int sf, int sf_app, int cr, float cfo_bins,
			     uint8_t *out_nibs, int max_nibs)
{
	const int n = 1 << sf;
	const int cw_len = cr + 4;
	float *sym_llr = a->pwr_acc;
	float *cw_llr = a->pwr_acc + 64;
	memset(cw_llr, 0, 64u * sizeof(float));

	for (int i = 0; i < cw_len; i++) {
		symbol_bit_llrs(a, bb_len, sym_bb_off + i * n, sf, sf_app, cfo_bins, sym_llr + i * 8);
	}
	for (int i = 0; i < cw_len; i++) {
		for (int j = 0; j < sf_app; j++) {
			int row = (i - j - 1) % sf_app;
			if (row < 0) row += sf_app;
			cw_llr[row * 8 + (cw_len - 1 - i)] = sym_llr[i * 8 + j];
		}
	}
	int produced = 0;
	for (int r = 0; r < sf_app && produced < max_nibs; r++) {
		out_nibs[produced++] = ml_hamming_decode(cw_llr + r * 8, cr);
	}
	return produced;
}

static bool verify_payload(const lora24_cfg_t *cfg, const l24_arena_t *a,
			   int pay_len, bool has_crc, int n_nibs, lora24_rx_pkt_t *out)
{
	const int need_nibs = pay_len * 2 + (has_crc ? 4 : 0);
	if (n_nibs < need_nibs || pay_len <= 0 || pay_len > LORA24_MAX_PAYLOAD) return false;
	const int total_bytes = pay_len + (has_crc ? 2 : 0);
	for (int i = 0; i < total_bytes; i++) {
		uint8_t lo = a->nibs[2 * i];
		uint8_t hi = a->nibs[2 * i + 1];
		if (i < pay_len) {
			const uint8_t w = lora24_whiten_byte(i);
			lo ^= (uint8_t)(w & 0x0Fu);
			hi ^= (uint8_t)((w >> 4) & 0x0Fu);
		}
		a->bytes[i] = (uint8_t)((hi << 4) | lo);
	}
	memcpy(out->payload, a->bytes, (size_t)pay_len);
	out->payload_len = pay_len;
	out->has_crc = has_crc;

	if (cfg->check_elrs_crc && cfg->implicit_header && pay_len == 8) {
		out->crc_valid = lora24_elrs_ota4_check_crc(a->bytes, cfg->elrs_crc_init);
	} else if (has_crc) {
		const uint16_t calc = lora24_payload_crc16(a->bytes, pay_len);
		const uint16_t rx = (uint16_t)((uint16_t)a->bytes[pay_len] |
					       ((uint16_t)a->bytes[pay_len + 1] << 8));
		out->crc_valid = (calc == rx);
	} else {
		out->crc_valid = true;
	}
	return true;
}

static bool refine_sync_stage2(const lora24_iq_view_t *iq, const lora24_cfg_t *cfg,
			       const l24_arena_t *a, int n, float ratio, float mi, float mq,
			       float *sfd_chip, float *cfo_bins, float *sto, float *snr_db,
			       int *aligned_len_out, int *sw_off_out, int *pay_off_out)
{
	const int pre_keep = (*sfd_chip >= 6.0f * (float)n) ? 6 : ((*sfd_chip >= 4.0f * (float)n) ? 4 : 2);
	const int n_pre = pre_keep - 2;
	const float base_raw = 0.5f * ratio + (*sfd_chip - (float)pre_keep * (float)n) * ratio;
	int aligned_len = decim_to_bw_at(iq, base_raw, (float)cfg->bw, cfg->if_hz, mi, mq, a->bb, LORA24_MAX_BB);
	if (aligned_len < (pre_keep + 7) * n) return false;

	float dsto = 0.0f, spk = 0.0f, savg = 0.0f;
	if (n_pre > 0) {
		const float b_up = dechirp_zp_acc(a->bb, aligned_len, 0, n_pre, a->dn_ref, n,
						  *cfo_bins, a->fft_buf, a->pwr_acc, NULL, NULL);
		const float b_dn = dechirp_zp_acc(a->bb, aligned_len, pre_keep * n, 2, a->up_ref, n,
						  *cfo_bins, a->fft_buf, a->pwr_acc, &spk, &savg);
		const float dcfo = 0.5f * (b_up + b_dn);
		dsto = 0.5f * (b_dn - b_up);
		*cfo_bins += dcfo;
		*sfd_chip += dsto;
		*sto += dsto;
	} else {
		dechirp_zp_acc(a->bb, aligned_len, 2 * n, 2, a->up_ref, n,
			       *cfo_bins, a->fft_buf, a->pwr_acc, &spk, &savg);
	}
	if (savg > 1e-6f) {
		const float lin_snr = (spk / savg) / (2.0f * (float)n);
		*snr_db = 10.0f * log10f(lin_snr > 1e-6f ? lin_snr : 1e-6f);
	}
	if (fabsf(dsto) > 0.06f) {
		const float sw_raw = 0.5f * ratio + (*sfd_chip - 2.0f * (float)n) * ratio;
		aligned_len = decim_to_bw_at(iq, sw_raw, (float)cfg->bw, cfg->if_hz, mi, mq, a->bb, LORA24_MAX_BB);
		if (aligned_len < 9 * n) return false;
		*sw_off_out = 0;
		*pay_off_out = 4 * n + n / 4;
	} else {
		*sw_off_out = n_pre * n;
		*pay_off_out = (pre_keep + 2) * n + n / 4;
	}
	*aligned_len_out = aligned_len;
	return true;
}

int lora24_rx_decode(const lora24_iq_view_t *iq, const lora24_cfg_t *cfg,
		     float *arena, size_t arena_floats, lora24_rx_pkt_t *out)
{
	if (!iq || !cfg || !arena || !out || arena_floats < LORA24_ARENA_FLOATS) return -1;
	if (cfg->sf < 5 || cfg->sf > 8 || iq->total < 256u) return -1;
	memset(out, 0, sizeof(*out));

	l24_arena_t a;
	arena_bind(arena, &a);
	const int n = 1 << cfg->sf;
	build_chirps(a.up_ref, a.dn_ref, n);

	float mi = 0.0f, mq = 0.0f;
	iq_mean(iq, &mi, &mq);
	const float ratio = iq->fs_hz / (float)cfg->bw;
	const int bb_len = decim_to_bw_at(iq, 0.5f * ratio, (float)cfg->bw, cfg->if_hz, mi, mq, a.bb, LORA24_MAX_BB);
	if (bb_len < 6 * n) return -1;

	const float min_snr = (cfg->min_snr_db != 0.0f) ? cfg->min_snr_db : -10.0f;
	float papr_min = (float)n * powf(10.0f, min_snr / 10.0f) * 0.65f + 2.0f;
	if (papr_min < 4.5f) papr_min = 4.5f;

	float sfd_chip = 0.0f, cfo_bins = 0.0f, sto = 0.0f, snr_db = 0.0f;
	int pre_syms = 0;
	if (!find_frame_sync(&a, bb_len, n, papr_min, &sfd_chip, &cfo_bins, &sto, &pre_syms, &snr_db)) {
		return -1;
	}

	int aligned_len = 0, sw_off = 0, pay_off = 0;
	if (!refine_sync_stage2(iq, cfg, &a, n, ratio, mi, mq, &sfd_chip, &cfo_bins, &sto, &snr_db,
				&aligned_len, &sw_off, &pay_off)) {
		return -1;
	}

	const int sw_hi = dechirp_peak(a.bb, aligned_len, sw_off, a.dn_ref, n, cfo_bins, a.fft_buf, NULL, NULL, NULL);
	const int sw_lo = dechirp_peak(a.bb, aligned_len, sw_off + n, a.dn_ref, n, cfo_bins, a.fft_buf, NULL, NULL, NULL);
	const uint8_t sw = (uint8_t)(((((sw_hi + 4) >> 3) & 0x0F) << 4) | (((sw_lo + 4) >> 3) & 0x0F));
	if (cfg->sync_word != 0u && sw != cfg->sync_word) return -1;

	out->sync_locked = true;
	out->sf = cfg->sf;
	out->sync_word = sw;
	out->preamble_syms = pre_syms;
	out->cfo_hz = cfo_bins * (float)cfg->bw / (float)n;
	out->sto_bins = sto;
	out->snr_db = snr_db;

	const int max_syms = (aligned_len - pay_off) / n;
	if (max_syms < 5) return -1;

	int pay_len = cfg->impl_len;
	int cr = cfg->cr;
	bool has_crc = cfg->impl_has_crc;
	int sym_idx = 0, nib_cnt = 0;

	if (!cfg->implicit_header) {
		if (max_syms < 8) return -1;
		const int hdr_sf = (cfg->sf >= 7) ? (cfg->sf - 2) : cfg->sf;
		uint8_t hn[8] = {0};
		const int got = decode_block_soft(&a, aligned_len, pay_off, cfg->sf, hdr_sf,
						  LORA24_CR_4_8, cfo_bins, hn, 8);
		if (got < 5) return -1;
		pay_len = ((int)hn[0] << 4) | (int)hn[1];
		has_crc = (hn[2] & 1u) != 0u;
		cr = (int)(hn[2] >> 1);
		const uint8_t rx_chk = (uint8_t)(((hn[3] & 1u) << 4) | hn[4]);
		const uint8_t exp_chk = lora24_header_checksum(hn[0], hn[1], hn[2]);
		if (rx_chk != exp_chk || pay_len <= 0 || cr < 1 || cr > 4) return -1;
		for (int k = 5; k < got && nib_cnt < LORA24_MAX_NIBS; k++) a.nibs[nib_cnt++] = hn[k];
		sym_idx = 8;
	}

	const int pay_sf = cfg->ldro ? (cfg->sf - 2) : cfg->sf;
	const int cw_len = cr + 4;
	const int need_nibs = pay_len * 2 + (has_crc ? 4 : 0);
	while (nib_cnt < need_nibs && sym_idx + cw_len <= max_syms) {
		nib_cnt += decode_block_soft(&a, aligned_len, pay_off + sym_idx * n, cfg->sf, pay_sf,
					     cr, cfo_bins, a.nibs + nib_cnt, LORA24_MAX_NIBS - nib_cnt);
		sym_idx += cw_len;
	}

	if (!verify_payload(cfg, &a, pay_len, has_crc, nib_cnt, out)) return -1;
	out->ok = true;
	out->sf = cfg->sf;
	out->cr = cr;
	out->sync_word = sw;
	out->preamble_syms = pre_syms;
	out->cfo_hz = cfo_bins * (float)cfg->bw / (float)n;
	out->sto_bins = sto;
	out->snr_db = snr_db;
	return 0;
}

#ifndef LORA24_RX_ONLY
static float synth_gauss(uint32_t *seed)
{
	float sum = 0.0f;
	for (int i = 0; i < 6; i++) {
		*seed = (*seed) * 1664525u + 1013904223u;
		sum += (float)((*seed) >> 8) / 16777216.0f;
	}
	return (sum - 3.0f) * 1.41421356f;
}

static int encode_frame_syms(const lora24_cfg_t *cfg, const uint8_t *payload, int pay_len,
			     uint16_t *syms_out, int max_syms)
{
	uint8_t nibs[LORA24_MAX_NIBS];
	int nn = 0;
	const bool has_crc = cfg->implicit_header ? cfg->impl_has_crc : true;
	const int total_bytes = pay_len + (has_crc ? 2 : 0);
	uint16_t crc16 = (has_crc && !cfg->check_elrs_crc) ? lora24_payload_crc16(payload, pay_len) : 0u;

	for (int i = 0; i < total_bytes; i++) {
		uint8_t b = 0u;
		if (i < pay_len) {
			b = (uint8_t)(payload[i] ^ lora24_whiten_byte(i));
		} else {
			b = (i == pay_len) ? (uint8_t)(crc16 & 0xFFu) : (uint8_t)(crc16 >> 8);
		}
		nibs[nn++] = (uint8_t)(b & 0x0Fu);
		nibs[nn++] = (uint8_t)(b >> 4);
	}

	int ns = 0, np = 0;
	if (!cfg->implicit_header) {
		const int hdr_sf = (cfg->sf >= 7) ? (cfg->sf - 2) : cfg->sf;
		const uint8_t h0 = (uint8_t)((pay_len >> 4) & 0x0Fu);
		const uint8_t h1 = (uint8_t)(pay_len & 0x0Fu);
		const uint8_t h2 = (uint8_t)((cfg->cr << 1) | (has_crc ? 1 : 0));
		const uint8_t chk = lora24_header_checksum(h0, h1, h2);
		uint8_t hn[8] = {h0, h1, h2, (uint8_t)((chk >> 4) & 1u), (uint8_t)(chk & 0x0Fu), 0, 0, 0};
		for (int r = 5; r < hdr_sf && np < nn; r++) hn[r] = nibs[np++];
		uint8_t cw[8] = {0};
		uint16_t isym[8] = {0};
		for (int r = 0; r < hdr_sf; r++) cw[r] = lora24_hamming_encode(hn[r], LORA24_CR_4_8);
		lora24_interleave(cw, hdr_sf, 8, isym);
		for (int i = 0; i < 8 && ns < max_syms; i++) {
			const uint32_t shifted = (uint32_t)isym[i] << (cfg->sf - hdr_sf);
			syms_out[ns++] = (uint16_t)lora24_gray_map(shifted, cfg->sf);
		}
	}

	const int pay_sf = cfg->ldro ? (cfg->sf - 2) : cfg->sf;
	const int cw_len = cfg->cr + 4;
	while (np < nn && ns + cw_len <= max_syms) {
		uint8_t cw[8] = {0};
		uint16_t isym[8] = {0};
		for (int r = 0; r < pay_sf; r++) {
			const uint8_t nib = (np < nn) ? nibs[np++] : 0u;
			cw[r] = lora24_hamming_encode(nib, cfg->cr);
		}
		lora24_interleave(cw, pay_sf, cw_len, isym);
		for (int i = 0; i < cw_len; i++) {
			const uint32_t shifted = (uint32_t)isym[i] << (cfg->sf - pay_sf);
			syms_out[ns++] = (uint16_t)lora24_gray_map(shifted, cfg->sf);
		}
	}
	return ns;
}

int lora24_synth_16m(uint32_t *words, int max_words, const lora24_cfg_t *cfg,
		     int preamble_len, const uint8_t *payload, int payload_len,
		     int lead_samples, float cfo_hz, float snr_db, uint32_t *seed)
{
	if (!words || !cfg || !payload || !seed || max_words <= 0) return -1;
	uint16_t pay_syms[LORA24_MAX_SYMS];
	const int n_pay = encode_frame_syms(cfg, payload, payload_len, pay_syms, LORA24_MAX_SYMS);
	const int n = 1 << cfg->sf;
	const float bw = (float)cfg->bw;
	const float fs = (float)LORA24_RAW_HZ;
	const float sig_amp = 18.0f;
	/* Total noise variance scaled to match in-band SNR at Fs = BW. */
	const float noise_std = sig_amp * sqrtf((fs / bw) * powf(10.0f, -snr_db / 10.0f)) * 0.70710678f;

	const int sw_hi = ((int)(cfg->sync_word >> 4) << 3) & (n - 1);
	const int sw_lo = ((int)(cfg->sync_word & 0x0Fu) << 3) & (n - 1);
	const float total_syms = (float)(preamble_len + 2) + 2.25f + (float)n_pay;
	const float sym_raw = (float)n * (fs / bw);
	const int end_raw = lead_samples + (int)ceilf(total_syms * sym_raw);

	for (int t = 0; t < max_words; t++) {
		float sr = 0.0f, si = 0.0f;
		if (t >= lead_samples && t < end_raw) {
			const float u = (float)(t - lead_samples) / (fs / bw);
			const float f_sym = u / (float)n;
			float phase = 0.0f;
			if (f_sym < (float)preamble_len) {
				const float x = u - floorf(f_sym) * (float)n;
				phase = LORA24_TWO_PI * (x * x / (2.0f * (float)n) - 0.5f * x);
			} else if (f_sym < (float)(preamble_len + 2)) {
				const int si_idx = (int)floorf(f_sym) - preamble_len;
				const float id = (float)(si_idx == 0 ? sw_hi : sw_lo);
				const float x = fmodf(u - floorf(f_sym) * (float)n + id, (float)n);
				phase = LORA24_TWO_PI * (x * x / (2.0f * (float)n) - 0.5f * x);
			} else if (f_sym < (float)(preamble_len + 2) + 2.25f) {
				const float u_sfd = u - (float)(preamble_len + 2) * (float)n;
				const float x = fmodf(u_sfd, (float)n);
				phase = -LORA24_TWO_PI * (x * x / (2.0f * (float)n) - 0.5f * x);
			} else {
				const float u_pay = u - ((float)(preamble_len + 2) + 2.25f) * (float)n;
				const int m = (int)floorf(u_pay / (float)n);
				if (m >= 0 && m < n_pay) {
					const float id = (float)pay_syms[m];
					const float x = fmodf(u_pay - (float)m * (float)n + id, (float)n);
					phase = LORA24_TWO_PI * (x * x / (2.0f * (float)n) - 0.5f * x);
				}
			}
			phase += LORA24_TWO_PI * (cfg->if_hz + cfo_hz) * (float)t / fs;
			sr = sig_amp * cosf(phase);
			si = sig_amp * sinf(phase);
		}
		int32_t qi = (int32_t)lroundf(sr + noise_std * synth_gauss(seed));
		int32_t qq = (int32_t)lroundf(si + noise_std * synth_gauss(seed));
		if (qi > 511) qi = 511; else if (qi < -512) qi = -512;
		if (qq > 511) qq = 511; else if (qq < -512) qq = -512;
		words[t] = (((uint32_t)qi & 0x3FFu) << 10) | ((uint32_t)qq & 0x3FFu);
	}
	return 0;
}
#endif /* !LORA24_RX_ONLY */
#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
