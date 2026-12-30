/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR slot OFDM demodulator, Type0-PDCCH blind search, and SIB1 PDSCH receiver. */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "nr_pdcch_pdsch.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const float nr_two_pi = 6.28318530717958647692f;
static const float nr_inv_sqrt2 = 0.70710678118654752440f;

static uint32_t gold_step_x1(uint32_t *x1)
{
	const uint32_t b = (*x1 ^ (*x1 >> 3)) & 1u;
	*x1 = (*x1 >> 1) | (b << 30);
	return b;
}

static uint32_t gold_step_x2(uint32_t *x2)
{
	const uint32_t b = (*x2 ^ (*x2 >> 1) ^ (*x2 >> 2) ^ (*x2 >> 3)) & 1u;
	*x2 = (*x2 >> 1) | (b << 30);
	return b;
}

void nr_gold_init(nr_gold_t *g, uint32_t c_init)
{
	g->x1 = 1u;
	g->x2 = c_init & 0x7FFFFFFFu;
	nr_gold_advance(g, 1600);
}

void nr_gold_advance(nr_gold_t *g, int n)
{
	for (int i = 0; i < n; i++) {
		(void)gold_step_x1(&g->x1);
		(void)gold_step_x2(&g->x2);
	}
}

uint8_t nr_gold_bit(nr_gold_t *g)
{
	const uint32_t b1 = g->x1 & 1u;
	const uint32_t b2 = g->x2 & 1u;
	(void)gold_step_x1(&g->x1);
	(void)gold_step_x2(&g->x2);
	return (uint8_t)((b1 ^ b2) & 1u);
}

void nr_fft_radix2(float *buf, int n, int dir)
{
	/* Bit-reversal permutation */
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
		const float ang = (float)dir * nr_two_pi / (float)len;
		const float wlr = cosf(ang), wli = sinf(ang);
		const int half = len >> 1;
		for (int i = 0; i < n; i += len) {
			float wr = 1.0f, wi = 0.0f;
			for (int j = 0; j < half; j++) {
				const int a = 2 * (i + j);
				const int b = 2 * (i + j + half);
				const float vr = buf[b] * wr - buf[b + 1] * wi;
				const float vi = buf[b] * wi + buf[b + 1] * wr;
				buf[b] = buf[a] - vr;
				buf[b + 1] = buf[a + 1] - vi;
				buf[a] += vr;
				buf[a + 1] += vi;
				const float nwr = wr * wlr - wi * wli;
				wi = wr * wli + wi * wlr;
				wr = nwr;
			}
		}
	}
	if (dir < 0) {
		const float s = 1.0f / sqrtf((float)n);
		for (int i = 0; i < 2 * n; i++) buf[i] *= s;
	}
}

static uint32_t iq_word_at(const nr_iq_view_t *iq, uint32_t idx)
{
	uint32_t off = idx;
	for (unsigned s = 0; s < iq->n_segs; s++) {
		if (off < iq->counts[s]) return iq->words[s][off];
		off -= iq->counts[s];
	}
	return 0u;
}

static void iq_mean(const nr_iq_view_t *iq, float *mi, float *mq)
{
	int64_t si = 0, sq = 0;
	uint32_t step = iq->total > 16384u ? 4u : 1u;
	uint32_t cnt = 0;
	for (uint32_t i = 0; i < iq->total; i += step) {
		const uint32_t w = iq_word_at(iq, i);
		si += (int32_t)(w << 12) >> 22;
		sq += (int32_t)(w << 22) >> 22;
		cnt++;
	}
	*mi = cnt ? (float)si / (float)cnt : 0.0f;
	*mq = cnt ? (float)sq / (float)cnt : 0.0f;
}

static void iq_read_sample_lin(const nr_iq_view_t *iq, float pos, float mi, float mq,
			       float *re, float *im)
{
	if (pos < 0.0f || pos >= (float)(iq->total - 1u)) {
		*re = 0.0f;
		*im = 0.0f;
		return;
	}
	const uint32_t i0 = (uint32_t)pos;
	const float f = pos - (float)i0;
	const uint32_t w0 = iq_word_at(iq, i0);
	const uint32_t w1 = iq_word_at(iq, i0 + 1u);
	const float r0 = (float)((int32_t)(w0 << 12) >> 22) - mi;
	const float q0 = (float)((int32_t)(w0 << 22) >> 22) - mq;
	const float r1 = (float)((int32_t)(w1 << 12) >> 22) - mi;
	const float q1 = (float)((int32_t)(w1 << 22) >> 22) - mq;
	*re = r0 + (r1 - r0) * f;
	*im = q0 + (q1 - q0) * f;
}

static int ofdm_n_fft(float fs_hz, int scs_common)
{
	if (scs_common == 15) return (fs_hz > 25e6f) ? 2048 : 1024;
	return (fs_hz > 25e6f) ? 1024 : 512;
}

static int ofdm_cp_len(int n_fft, int mu, int slot_idx, int sym)
{
	const int abs_sym = slot_idx * 14 + sym;
	const int cp_norm = (144 * n_fft) / 2048;
	const int cp_ext = (160 * n_fft) / 2048;
	return ((abs_sym % (7 << mu)) == 0) ? cp_ext : cp_norm;
}

static int ofdm_sym_start_samples(int n_fft, int mu, int slot_idx, int sym)
{
	int pos = 0;
	for (int s = 0; s < sym; s++) {
		pos += ofdm_cp_len(n_fft, mu, slot_idx, s) + n_fft;
	}
	return pos;
}

/* Demodulate one OFDM symbol into out_sc[n_sc * 2] (centered at CORESET#0 center). */
static void demod_symbol(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			 int sym, float raw_adj, float mi, float mq,
			 float *fft_buf, float *out_sc)
{
	const int mu = (p->scs_common == 30) ? 1 : 0;
	const int n_fft = ofdm_n_fft(iq->fs_hz, p->scs_common);
	const float fs_ofdm = (float)(n_fft * p->scs_common) * 1000.0f;
	const float step_raw = iq->fs_hz / fs_ofdm;
	const int sym_off = ofdm_sym_start_samples(n_fft, mu, p->slot_idx, sym) +
			    ofdm_cp_len(n_fft, mu, p->slot_idx, sym);
	const float start_raw = p->slot_start_raw + raw_adj + (float)sym_off * step_raw;
	const float w_step = -nr_two_pi * p->freq_off_hz / fs_ofdm;
	const float cr = cosf(w_step), ci = sinf(w_step);
	const float a0 = -nr_two_pi * p->freq_off_hz * (start_raw / iq->fs_hz);
	float pr = cosf(a0), pi = sinf(a0);

	for (int k = 0; k < n_fft; k++) {
		float re = 0.0f, im = 0.0f;
		iq_read_sample_lin(iq, start_raw + (float)k * step_raw, mi, mq, &re, &im);
		fft_buf[2 * k] = re * pr - im * pi;
		fft_buf[2 * k + 1] = re * pi + im * pr;
		const float npr = pr * cr - pi * ci;
		pi = pr * ci + pi * cr;
		pr = npr;
	}
	nr_fft_radix2(fft_buf, n_fft, -1);

	const int n_sc = (int)p->c0.n_rb * 12;
	const int half = n_sc / 2;
	for (int k = 0; k < n_sc; k++) {
		const int rel = k - half;
		const int bin = (rel >= 0) ? rel : (n_fft + rel);
		out_sc[2 * k] = fft_buf[2 * bin];
		out_sc[2 * k + 1] = fft_buf[2 * bin + 1];
	}
}

static uint32_t dmrs_c_init(int slot_idx, int sym, int pci)
{
	const uint64_t t = (uint64_t)(14 * slot_idx + sym + 1) * (uint64_t)(2 * pci + 1);
	return (uint32_t)(((t << 17) + (uint64_t)(2 * pci)) & 0x7FFFFFFFu);
}

/* Interleaved CCE-to-REG mapping for CORESET#0 (TS 38.211 7.3.2.2: L=6, R=2, n_shift=pci). */
int nr_pdcch_cce_regs(int n_rb_c0, int n_sym_c0, int pci, int al, int cce_idx,
		      uint16_t *regs_out)
{
	const int n_reg = n_rb_c0 * n_sym_c0;
	const int n_bundles = n_reg / 6;
	const int c_cols = n_reg / 12;
	if (!regs_out || n_reg <= 0 || (n_reg % 12) != 0 || al <= 0) return -1;
	if (cce_idx < 0 || cce_idx + al > n_reg / 6) return -1;

	int count = 0;
	for (int x = cce_idx; x < cce_idx + al; x++) {
		const int r = x % 2;
		const int c = x / 2;
		const int dst = (r * c_cols + c + pci) % n_bundles;
		for (int j = 0; j < 6; j++) {
			regs_out[count++] = (uint16_t)(dst * 6 + j);
		}
	}
	/* Insertion sort ascending (count <= 96). */
	for (int i = 1; i < count; i++) {
		const uint16_t v = regs_out[i];
		int j = i - 1;
		while (j >= 0 && regs_out[j] > v) {
			regs_out[j + 1] = regs_out[j];
			j--;
		}
		regs_out[j + 1] = v;
	}
	return count;
}

int nr_vrb_to_prb(int vrb, int n_rb_c0, int interleaved)
{
	if (!interleaved) return vrb;
	const int n_b = n_rb_c0 / 2;
	const int c_cols = n_b / 2;
	if (n_b <= 0 || c_cols <= 0 || (n_b % 2) != 0) return vrb;
	const int b = vrb >> 1;
	const int r = b & 1;
	const int c = b >> 1;
	return ((r * c_cols + c) << 1) | (vrb & 1);
}

static uint32_t read_u32_bits(const uint8_t *bits, int pos, int count)
{
	uint32_t v = 0u;
	for (int i = 0; i < count; i++) v = (v << 1) | (uint32_t)(bits[pos + i] & 1u);
	return v;
}

static void write_u32_bits(uint8_t *bits, int pos, int count, uint32_t v)
{
	for (int i = 0; i < count; i++) {
		bits[pos + i] = (uint8_t)((v >> (count - 1 - i)) & 1u);
	}
}

int nr_dci_1_0_si_parse(const uint8_t *bits, int n_rb_c0, nr_dci_1_0_si_t *out)
{
	if (!bits || !out || n_rb_c0 <= 0) return -1;
	const int n_fdra = nr_log2_ceil((n_rb_c0 * (n_rb_c0 + 1)) / 2);
	int p = 0;
	const uint32_t riv = read_u32_bits(bits, p, n_fdra);
	p += n_fdra;
	const uint8_t tdra = (uint8_t)read_u32_bits(bits, p, 4);
	p += 4;
	const uint8_t vrb_il = (uint8_t)read_u32_bits(bits, p, 1);
	p += 1;
	const uint8_t mcs = (uint8_t)read_u32_bits(bits, p, 5);
	p += 5;
	const uint8_t rv = (uint8_t)read_u32_bits(bits, p, 2);
	p += 2;
	const uint8_t si_ind = (uint8_t)read_u32_bits(bits, p, 1);
	p += 1;
	const uint16_t resv = (uint16_t)read_u32_bits(bits, p, 15);

	int l_rbs = (int)(riv / (uint32_t)n_rb_c0) + 1;
	int rb_start = (int)(riv % (uint32_t)n_rb_c0);
	if (l_rbs + rb_start > n_rb_c0) {
		l_rbs = n_rb_c0 + 2 - l_rbs;
		rb_start = n_rb_c0 - 1 - rb_start;
	}
	if (rb_start < 0 || l_rbs < 1 || rb_start + l_rbs > n_rb_c0) return -1;
	if (mcs > 9 || si_ind != 0) return -1;

	memset(out, 0, sizeof(*out));
	out->rb_start = (uint8_t)rb_start;
	out->l_rbs = (uint8_t)l_rbs;
	out->tdra = tdra;
	out->vrb_interleaved = vrb_il;
	out->mcs = mcs;
	out->rv = rv;
	out->si_ind = si_ind;
	out->reserved = resv;
	return 0;
}

int nr_dci_1_0_si_pack(const nr_dci_1_0_si_t *dci, int n_rb_c0, uint8_t *bits_out)
{
	if (!dci || !bits_out || dci->l_rbs < 1 || dci->rb_start + dci->l_rbs > n_rb_c0) {
		return -1;
	}
	const int n_fdra = nr_log2_ceil((n_rb_c0 * (n_rb_c0 + 1)) / 2);
	uint32_t riv;
	if ((int)dci->l_rbs - 1 <= n_rb_c0 / 2) {
		riv = (uint32_t)n_rb_c0 * (uint32_t)(dci->l_rbs - 1) + dci->rb_start;
	} else {
		riv = (uint32_t)n_rb_c0 * (uint32_t)(n_rb_c0 - dci->l_rbs + 1) +
		      (uint32_t)(n_rb_c0 - 1 - dci->rb_start);
	}
	int p = 0;
	write_u32_bits(bits_out, p, n_fdra, riv);
	p += n_fdra;
	write_u32_bits(bits_out, p, 4, dci->tdra);
	p += 4;
	write_u32_bits(bits_out, p, 1, dci->vrb_interleaved);
	p += 1;
	write_u32_bits(bits_out, p, 5, dci->mcs);
	p += 5;
	write_u32_bits(bits_out, p, 2, dci->rv);
	p += 2;
	write_u32_bits(bits_out, p, 1, dci->si_ind);
	p += 1;
	write_u32_bits(bits_out, p, 15, dci->reserved);
	return p + 15;
}

static float pdcch_dmrs_power(const nr_slot_params_t *p, const float *c0_grid)
{
	const int n_rb = (int)p->c0.n_rb;
	const int n_sym = (int)p->c0.n_sym;
	const int n_sc = n_rb * 12;
	float total = 0.0f;
	for (int s = 0; s < n_sym; s++) {
		nr_gold_t g;
		nr_gold_init(&g, dmrs_c_init(p->slot_idx, p->first_sym_c0 + s, p->pci));
		const float *row = c0_grid + (size_t)s * (size_t)n_sc * 2u;
		float re = 0.0f, im = 0.0f;
		for (int rb = 0; rb < n_rb; rb++) {
			for (int m = 0; m < 3; m++) {
				const int sc = rb * 12 + 1 + 4 * m;
				const float pr = (1.0f - 2.0f * (float)nr_gold_bit(&g)) * nr_inv_sqrt2;
				const float pi = (1.0f - 2.0f * (float)nr_gold_bit(&g)) * nr_inv_sqrt2;
				re += row[2 * sc] * pr + row[2 * sc + 1] * pi;
				im += row[2 * sc + 1] * pr - row[2 * sc] * pi;
			}
		}
		total += re * re + im * im;
	}
	return total;
}

static int pdcch_extract_llrs(const nr_slot_params_t *p, const float *c0_grid,
			      int al, int cce_idx, float *e_llr)
{
	uint16_t regs[96];
	const int n_rb = (int)p->c0.n_rb;
	const int n_sym = (int)p->c0.n_sym;
	const int n_sc = n_rb * 12;
	const int n_regs = nr_pdcch_cce_regs(n_rb, n_sym, p->pci, al, cce_idx, regs);
	if (n_regs < 0) return -1;

	nr_gold_t scr;
	nr_gold_init(&scr, (uint32_t)p->pci);
	int bit_idx = 0;
	for (int r = 0; r < n_regs; r++) {
		const uint16_t reg = regs[r];
		const int prb = (int)reg / n_sym;
		const int sym = (int)reg % n_sym;
		const float *row = c0_grid + (size_t)sym * (size_t)n_sc * 2u;

		/* Channel estimate from the 3 DMRS REs in this REG (tones 1, 5, 9). */
		nr_gold_t dg;
		nr_gold_init(&dg, dmrs_c_init(p->slot_idx, p->first_sym_c0 + sym, p->pci));
		nr_gold_advance(&dg, prb * 6);
		float hr = 0.0f, hi = 0.0f;
		for (int m = 0; m < 3; m++) {
			const int sc = prb * 12 + 1 + 4 * m;
			const float dpr = (1.0f - 2.0f * (float)nr_gold_bit(&dg)) * nr_inv_sqrt2;
			const float dpi = (1.0f - 2.0f * (float)nr_gold_bit(&dg)) * nr_inv_sqrt2;
			hr += row[2 * sc] * dpr + row[2 * sc + 1] * dpi;
			hi += row[2 * sc + 1] * dpr - row[2 * sc] * dpi;
		}
		hr *= (1.0f / 3.0f);
		hi *= (1.0f / 3.0f);

		for (int k = 0; k < 12; k++) {
			if (k == 1 || k == 5 || k == 9) continue;
			const int sc = prb * 12 + k;
			const float zr = row[2 * sc] * hr + row[2 * sc + 1] * hi;
			const float zi = row[2 * sc + 1] * hr - row[2 * sc] * hi;
			const float s0 = nr_gold_bit(&scr) ? -1.0f : 1.0f;
			const float s1 = nr_gold_bit(&scr) ? -1.0f : 1.0f;
			e_llr[bit_idx++] = zr * s0;
			e_llr[bit_idx++] = zi * s1;
		}
	}
	return bit_idx;
}

static int try_pdcch_candidates(const nr_slot_params_t *p, const float *c0_grid,
				nr_polar_work_t *polar_work, float *e_llr,
				nr_dci_1_0_si_t *dci_out)
{
	static const uint8_t als[3] = {4, 8, 16};
	static const uint8_t cands[3] = {4, 2, 1};
	const int n_rb = (int)p->c0.n_rb;
	const int n_cce = (n_rb * (int)p->c0.n_sym) / 6;
	const int a_len = nr_log2_ceil((n_rb * (n_rb + 1)) / 2) + 28;
	uint8_t dci_bits[NR_POLAR_A_MAX];

	for (int ai = 0; ai < 3; ai++) {
		const int al = (int)als[ai];
		if (al > n_cce) continue;
		const int n_c = (int)cands[ai];
		for (int ci = 0; ci < n_c; ci++) {
			const int cce = al * ((ci * n_cce) / (al * n_c) % (n_cce / al));
			const int e_len = pdcch_extract_llrs(p, c0_grid, al, cce, e_llr);
			if (e_len <= 0) continue;
			if (nr_polar_pdcch_decode(e_llr, e_len, a_len, NR_SI_RNTI,
						  polar_work, dci_bits) != 0) {
				continue;
			}
			if (nr_dci_1_0_si_parse(dci_bits, n_rb, dci_out) == 0) {
				dci_out->al = (uint8_t)al;
				dci_out->cce_idx = (uint8_t)cce;
				return 0;
			}
		}
	}
	return -1;
}

int nr_pdcch_decode_sib1_dci(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			     nr_polar_work_t *polar_work, float *fft_buf,
			     float *c0_grid, float *e_llr,
			     nr_dci_1_0_si_t *dci_out, int *timing_adj_out)
{
	if (!iq || !p || !polar_work || !fft_buf || !c0_grid || !e_llr || !dci_out) return -1;
	if (p->c0.n_rb > 48 || p->c0.n_sym < 1 || p->c0.n_sym > 3) return -1;

	const int n_sc = (int)p->c0.n_rb * 12;
	const int n_sym = (int)p->c0.n_sym;
	float mi = 0.0f, mq = 0.0f;
	iq_mean(iq, &mi, &mq);

	/* Fine timing search +-2 samples maximizing PDCCH DMRS correlation power. */
	int best_adj = 0;
	float best_pwr = -1.0f;
	for (int adj = -2; adj <= 2; adj++) {
		for (int s = 0; s < n_sym; s++) {
			demod_symbol(iq, p, p->first_sym_c0 + s, (float)adj, mi, mq,
				     fft_buf, c0_grid + (size_t)s * (size_t)n_sc * 2u);
		}
		const float pwr = pdcch_dmrs_power(p, c0_grid);
		if (pwr > best_pwr) {
			best_pwr = pwr;
			best_adj = adj;
		}
	}
	for (int s = 0; s < n_sym; s++) {
		demod_symbol(iq, p, p->first_sym_c0 + s, (float)best_adj, mi, mq,
			     fft_buf, c0_grid + (size_t)s * (size_t)n_sc * 2u);
	}
	if (timing_adj_out) *timing_adj_out = best_adj;
	return try_pdcch_candidates(p, c0_grid, polar_work, e_llr, dci_out);
}

static bool is_dmrs_sym(int sym, const uint8_t dsyms[4], int n_dmrs)
{
	for (int i = 0; i < n_dmrs; i++) {
		if ((int)dsyms[i] == sym) return true;
	}
	return false;
}

static void est_pdsch_dmrs_sym(const nr_slot_params_t *p, const nr_dci_1_0_si_t *dci,
			       int sym, const float *row, float *h_prb_sc)
{
	const int l_rbs = (int)dci->l_rbs;
	const int n_rb_c0 = (int)p->c0.n_rb;
	nr_gold_t dg;
	nr_gold_init(&dg, dmrs_c_init(p->slot_idx, sym, p->pci));
	float raw_hr[48 * 6];
	float raw_hi[48 * 6];

	for (int v = 0; v < l_rbs; v++) {
		const int prb = nr_vrb_to_prb((int)dci->rb_start + v, n_rb_c0,
					      dci->vrb_interleaved);
		nr_gold_t lg = dg;
		nr_gold_advance(&lg, prb * 12);
		for (int m = 0; m < 6; m++) {
			const int sc = prb * 12 + 2 * m;
			const float dpr = (1.0f - 2.0f * (float)nr_gold_bit(&lg)) * nr_inv_sqrt2;
			const float dpi = (1.0f - 2.0f * (float)nr_gold_bit(&lg)) * nr_inv_sqrt2;
			raw_hr[v * 6 + m] = row[2 * sc] * dpr + row[2 * sc + 1] * dpi;
			raw_hi[v * 6 + m] = row[2 * sc + 1] * dpr - row[2 * sc] * dpi;
		}
	}
	/* 3-tap smoothing across adjacent pilots within each PRB. */
	const int n_pil = l_rbs * 6;
	for (int i = 0; i < n_pil; i++) {
		const int im = (i > 0) ? (i - 1) : 0;
		const int ip = (i + 1 < n_pil) ? (i + 1) : (n_pil - 1);
		h_prb_sc[2 * i] = 0.25f * raw_hr[im] + 0.5f * raw_hr[i] + 0.25f * raw_hr[ip];
		h_prb_sc[2 * i + 1] = 0.25f * raw_hi[im] + 0.5f * raw_hi[i] + 0.25f * raw_hi[ip];
	}
}

static void interp_h_time(int sym, const uint8_t dsyms[4], int n_dmrs,
			  const float *h_dmrs_base, int n_pil, float *h_out)
{
	const int stride = 48 * 6 * 2;
	if (n_dmrs == 1 || sym <= (int)dsyms[0]) {
		memcpy(h_out, h_dmrs_base, (size_t)n_pil * 2u * sizeof(float));
		return;
	}
	if (sym >= (int)dsyms[n_dmrs - 1]) {
		memcpy(h_out, h_dmrs_base + (n_dmrs - 1) * stride,
		       (size_t)n_pil * 2u * sizeof(float));
		return;
	}
	for (int d = 0; d < n_dmrs - 1; d++) {
		if (sym >= (int)dsyms[d] && sym <= (int)dsyms[d + 1]) {
			const float alpha = (float)(sym - (int)dsyms[d]) /
					    (float)((int)dsyms[d + 1] - (int)dsyms[d]);
			const float b = 1.0f - alpha;
			const float *h0 = h_dmrs_base + d * stride;
			const float *h1 = h_dmrs_base + (d + 1) * stride;
			for (int i = 0; i < 2 * n_pil; i++) {
				h_out[i] = b * h0[i] + alpha * h1[i];
			}
			return;
		}
	}
}

/* Scratch float layout: row(48*12*2) + h_dmrs(4*48*6*2) + h_sym(48*6*2) = 4032 floats (~16 KB). */
#define NR_PDSCH_ROW_FLOATS (48 * 12 * 2)
#define NR_PDSCH_HDMRS_FLOATS (4 * 48 * 6 * 2)
#define NR_PDSCH_HSYM_FLOATS (48 * 6 * 2)
#define NR_PDSCH_SCRATCH_FLOATS (NR_PDSCH_ROW_FLOATS + NR_PDSCH_HDMRS_FLOATS + NR_PDSCH_HSYM_FLOATS)
#define NR_PDSCH_MAX_G_LLR (48 * 12 * 14 * 2)

int nr_pdsch_decode_sib1(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			 const nr_dci_1_0_si_t *dci, int timing_adj,
			 nr_ldpc_work_t *ldpc_work, float *fft_buf,
			 float *scratch, int8_t *g_llr,
			 nr_sib1_result_t *res)
{
	nr_tdra_t tdra;
	uint8_t dsyms[4];
	int n_dmrs = 0, qm = 0, r1024 = 0;
	if (!iq || !p || !dci || !ldpc_work || !fft_buf || !scratch || !g_llr || !res) return -1;
	memset(res, 0, sizeof(*res));
	res->dci = *dci;
	res->timing_adj = timing_adj;

	if (nr_tdra_lookup(dci->tdra, p->dmrs_pos, &tdra) != 0) return -1;
	if (nr_mcs_qpsk_lookup(dci->mcs, &qm, &r1024) != 0) return -1;
	if (nr_pdsch_dmrs_syms(tdra.start_sym, tdra.len_sym, p->dmrs_pos, dsyms, &n_dmrs) != 0) {
		return -1;
	}
	const int cdm_groups = (tdra.len_sym > 2) ? 2 : 1;
	const int tbs = nr_calc_tbs(dci->l_rbs, tdra.len_sym, n_dmrs * cdm_groups * 6, qm, r1024);
	if (tbs <= 0 || tbs > 3824) return -1;
	res->tbs_bits = tbs;

	const int n_rb_c0 = (int)p->c0.n_rb;
	const int l_rbs = (int)dci->l_rbs;
	const int n_pil = l_rbs * 6;
	float mi = 0.0f, mq = 0.0f;
	iq_mean(iq, &mi, &mq);

	float *row = scratch;
	float *h_dmrs = scratch + NR_PDSCH_ROW_FLOATS;
	float *h_sym = h_dmrs + NR_PDSCH_HDMRS_FLOATS;
	double sum_h2 = 0.0;
	for (int d = 0; d < n_dmrs; d++) {
		float *hd = h_dmrs + d * (48 * 6 * 2);
		demod_symbol(iq, p, (int)dsyms[d], (float)timing_adj, mi, mq, fft_buf, row);
		est_pdsch_dmrs_sym(p, dci, (int)dsyms[d], row, hd);
		for (int i = 0; i < n_pil; i++) {
			sum_h2 += (double)hd[2 * i] * hd[2 * i] +
				  (double)hd[2 * i + 1] * hd[2 * i + 1];
		}
	}
	const float mean_h2 = (float)(sum_h2 / (double)(n_dmrs * n_pil));
	if (mean_h2 <= 1e-6f) return -1;
	/* Scale QPSK matched-filter output (~mean_h2 / sqrt(2)) to ~20.0 in int8_t. */
	const float scale = 28.28427125f / mean_h2;

	nr_gold_t scr;
	nr_gold_init(&scr, (NR_SI_RNTI << 15) + (uint32_t)p->pci);
	int g_len = 0;
	for (int s = tdra.start_sym; s < tdra.start_sym + tdra.len_sym; s++) {
		const bool dmrs_here = is_dmrs_sym(s, dsyms, n_dmrs);
		if (dmrs_here && cdm_groups == 2) continue;
		demod_symbol(iq, p, s, (float)timing_adj, mi, mq, fft_buf, row);
		interp_h_time(s, dsyms, n_dmrs, h_dmrs, n_pil, h_sym);
		for (int v = 0; v < l_rbs; v++) {
			const int prb = nr_vrb_to_prb((int)dci->rb_start + v, n_rb_c0,
						      dci->vrb_interleaved);
			for (int k = 0; k < 12; k++) {
				if (dmrs_here && (k % 2) == 0) continue;
				if (g_len + 2 > NR_PDSCH_MAX_G_LLR) return -1;
				const int sc = prb * 12 + k;
				const int pi = v * 6 + (k / 2);
				const float hr = h_sym[2 * pi];
				const float hi = h_sym[2 * pi + 1];
				const float zr = row[2 * sc] * hr + row[2 * sc + 1] * hi;
				const float zi = row[2 * sc + 1] * hr - row[2 * sc] * hi;
				const float l0 = zr * (nr_gold_bit(&scr) ? -1.0f : 1.0f);
				const float l1 = zi * (nr_gold_bit(&scr) ? -1.0f : 1.0f);
				int32_t q0 = (int32_t)lroundf(l0 * scale);
				int32_t q1 = (int32_t)lroundf(l1 * scale);
				if (q0 > 127) q0 = 127; else if (q0 < -127) q0 = -127;
				if (q1 > 127) q1 = 127; else if (q1 < -127) q1 = -127;
				g_llr[g_len++] = (int8_t)q0;
				g_llr[g_len++] = (int8_t)q1;
			}
		}
	}
	if (g_len <= 0) return -1;

	uint8_t tb_bytes[480];
	const int iters = nr_pdsch_tb_decode(g_llr, g_len, tbs, dci->rv, qm,
					     NR_LDPC_MAX_ITERS, ldpc_work, tb_bytes);
	if (iters < 0) return -1;
	res->ldpc_iters = iters;
	res->tb_bytes_len = (tbs + 7) / 8;
	if (nr_sib1_parse(tb_bytes, res->tb_bytes_len, &res->sib1) != 0) return -1;
	res->ok = true;
	return 0;
}

int nr_decode_sib1_slot(const nr_iq_view_t *iq, const nr_slot_params_t *p,
			void *arena, size_t arena_bytes, nr_sib1_result_t *res)
{
	/* Arena layout (zero large stack usage, 4-byte aligned):
	 *   PDCCH phase: [fft: 16 KB] | [c0_grid: 13.8 KB] | [e_llr: 6.9 KB] | [polar_work]
	 *   PDSCH phase: [fft: 16 KB] | [scratch: 16.1 KB] | [g_llr: 16.1 KB] | [ldpc_work] */
	const size_t fft_bytes = 2048u * 2u * sizeof(float);
	const size_t c0_bytes = 3u * 48u * 12u * 2u * sizeof(float);
	const size_t ellr_bytes = 16u * 108u * sizeof(float);
	const size_t pdcch_need = fft_bytes + c0_bytes + ellr_bytes + sizeof(nr_polar_work_t);
	const size_t pdsch_pre = fft_bytes + (size_t)NR_PDSCH_SCRATCH_FLOATS * sizeof(float) +
				 (size_t)NR_PDSCH_MAX_G_LLR;
	if (!iq || !p || !arena || !res || arena_bytes < pdcch_need || arena_bytes <= pdsch_pre) {
		return -1;
	}

	uint8_t *base = (uint8_t *)arena;
	float *fft_buf = (float *)base;
	float *c0_grid = (float *)(base + fft_bytes);
	float *e_llr = (float *)(base + fft_bytes + c0_bytes);
	nr_polar_work_t *pw = (nr_polar_work_t *)(base + fft_bytes + c0_bytes + ellr_bytes);

	nr_dci_1_0_si_t dci;
	int timing_adj = 0;
	if (nr_pdcch_decode_sib1_dci(iq, p, pw, fft_buf, c0_grid, e_llr,
				     &dci, &timing_adj) != 0) {
		return -1;
	}

	float *scratch = (float *)(base + fft_bytes);
	int8_t *g_llr = (int8_t *)(base + fft_bytes +
				   (size_t)NR_PDSCH_SCRATCH_FLOATS * sizeof(float));
	size_t ldpc_off = pdsch_pre;
	if (ldpc_off & 1u) ldpc_off++;
	if (ldpc_off >= arena_bytes) return -1;
	nr_ldpc_work_t lw;
	if (nr_ldpc_work_init(&lw, base + ldpc_off, arena_bytes - ldpc_off) < 0) return -1;
	return nr_pdsch_decode_sib1(iq, p, &dci, timing_adj, &lw, fft_buf,
				    scratch, g_llr, res);
}

#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
