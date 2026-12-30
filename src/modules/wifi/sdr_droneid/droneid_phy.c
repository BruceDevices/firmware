#include "droneid_phy.h"
#if defined(ESP_PLATFORM) && !defined(DRONEID_RX_ONLY)
#define DRONEID_RX_ONLY 1
#endif
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BCJR_NEG_INF  (-16000)
#define BCJR_WIN      64U
#define BCJR_WARMUP   32U
#define BCJR_CLIP     2048

static int16_t clamp_i16(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) {
        return (int16_t)lo;
    }
    if (v > hi) {
        return (int16_t)hi;
    }
    return (int16_t)v;
}

static int8_t clamp_i8(int32_t v) {
    if (v < -127) {
        return -127;
    }
    if (v > 127) {
        return 127;
    }
    return (int8_t)v;
}

static int16_t max2(int16_t a, int16_t b) {
    return (a >= b) ? a : b;
}

static int16_t max8(const int16_t s[8]) {
    int16_t m = s[0];
    for (uint8_t i = 1U; i < 8U; i++) {
        if (s[i] > m) {
            m = s[i];
        }
    }
    return m;
}

void droneid_fft_1024(float *re, float *im, int dir) {
    const uint32_t n = DRONEID_NFFT;
    uint32_t j = 0U;
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float tr = re[i];
            float ti = im[i];
            re[i] = re[j];
            im[i] = im[j];
            re[j] = tr;
            im[j] = ti;
        }
    }
    const float sign = (dir >= 0) ? -1.0f : 1.0f;
    for (uint32_t len = 2U; len <= n; len <<= 1) {
        float ang = sign * (float)(2.0 * M_PI) / (float)len;
        float wr_step = cosf(ang);
        float wi_step = sinf(ang);
        uint32_t half = len >> 1;
        for (uint32_t i = 0U; i < n; i += len) {
            float wr = 1.0f;
            float wi = 0.0f;
            for (uint32_t k = 0U; k < half; k++) {
                uint32_t u = i + k;
                uint32_t v = u + half;
                float tr = re[v] * wr - im[v] * wi;
                float ti = re[v] * wi + im[v] * wr;
                re[v] = re[u] - tr;
                im[v] = im[u] - ti;
                re[u] += tr;
                im[u] += ti;
                float nwr = wr * wr_step - wi * wi_step;
                wi = wr * wi_step + wi * wr_step;
                wr = nwr;
            }
        }
    }
    if (dir < 0) {
        const float inv = 1.0f / (float)n;
        for (uint32_t i = 0U; i < n; i++) {
            re[i] *= inv;
            im[i] *= inv;
        }
    }
}

/* ---------------- 3GPP TS 36.212 8-state RSC Max-Log-MAP BCJR ---------------- */

static uint8_t rsc_next(uint8_t s, uint8_t u, uint8_t *par_out) {
    uint8_t fb = (uint8_t)(((s >> 1) ^ (s >> 2)) & 1U);
    uint8_t x = (uint8_t)(u ^ fb);
    uint8_t s0 = (uint8_t)(s & 1U);
    uint8_t s2 = (uint8_t)((s >> 2) & 1U);
    *par_out = (uint8_t)(x ^ s0 ^ s2);
    return (uint8_t)(((s << 1) | x) & 7U);
}

static int16_t branch_gamma(int16_t sys_a, int16_t par, uint8_t u, uint8_t pbit) {
    int32_t su = (u == 0U) ? (int32_t)sys_a : -(int32_t)sys_a;
    int32_t sp = (pbit == 0U) ? (int32_t)par : -(int32_t)par;
    return (int16_t)((su + sp) / 2);
}

static void bcjr_step_fwd(const int16_t prev[8], int16_t sys_a, int16_t par, int16_t next[8]) {
    for (uint8_t ns = 0U; ns < 8U; ns++) {
        next[ns] = BCJR_NEG_INF;
    }
    for (uint8_t s = 0U; s < 8U; s++) {
        for (uint8_t u = 0U; u < 2U; u++) {
            uint8_t p = 0U;
            uint8_t ns = rsc_next(s, u, &p);
            int32_t cand = (int32_t)prev[s] + (int32_t)branch_gamma(sys_a, par, u, p);
            if (cand > (int32_t)next[ns]) {
                next[ns] = (int16_t)cand;
            }
        }
    }
    int16_t m = max8(next);
    for (uint8_t s = 0U; s < 8U; s++) {
        next[s] = clamp_i16((int32_t)next[s] - (int32_t)m, BCJR_NEG_INF, BCJR_CLIP);
    }
}

static void bcjr_step_bwd(const int16_t next[8], int16_t sys_a, int16_t par, int16_t prev[8]) {
    for (uint8_t s = 0U; s < 8U; s++) {
        uint8_t p0 = 0U;
        uint8_t p1 = 0U;
        uint8_t ns0 = rsc_next(s, 0U, &p0);
        uint8_t ns1 = rsc_next(s, 1U, &p1);
        int32_t c0 = (int32_t)next[ns0] + (int32_t)branch_gamma(sys_a, par, 0U, p0);
        int32_t c1 = (int32_t)next[ns1] + (int32_t)branch_gamma(sys_a, par, 1U, p1);
        prev[s] = clamp_i16((c0 >= c1) ? c0 : c1, BCJR_NEG_INF, BCJR_CLIP);
    }
    int16_t m = max8(prev);
    for (uint8_t s = 0U; s < 8U; s++) {
        prev[s] = clamp_i16((int32_t)prev[s] - (int32_t)m, BCJR_NEG_INF, BCJR_CLIP);
    }
}

static void bcjr_emit_ext(const int16_t alpha_k[8], const int16_t beta_k1[8],
                          int16_t sys, int16_t apr, int16_t par, int16_t *ext_out) {
    int16_t m0 = BCJR_NEG_INF;
    int16_t m1 = BCJR_NEG_INF;
    int16_t sys_a = clamp_i16((int32_t)sys + (int32_t)apr, -BCJR_CLIP, BCJR_CLIP);

    for (uint8_t s = 0U; s < 8U; s++) {
        uint8_t p0 = 0U;
        uint8_t p1 = 0U;
        uint8_t ns0 = rsc_next(s, 0U, &p0);
        uint8_t ns1 = rsc_next(s, 1U, &p1);
        int16_t c0 = clamp_i16((int32_t)alpha_k[s] + (int32_t)branch_gamma(sys_a, par, 0U, p0) + (int32_t)beta_k1[ns0],
                               BCJR_NEG_INF, 16000);
        int16_t c1 = clamp_i16((int32_t)alpha_k[s] + (int32_t)branch_gamma(sys_a, par, 1U, p1) + (int32_t)beta_k1[ns1],
                               BCJR_NEG_INF, 16000);
        m0 = max2(m0, c0);
        m1 = max2(m1, c1);
    }
    int32_t post = (int32_t)m0 - (int32_t)m1;
    int32_t ext = post - (int32_t)sys - (int32_t)apr;
    /* Max-Log-MAP extrinsic scaling (0.75) */
    *ext_out = clamp_i16((ext * 3) / 4, -BCJR_CLIP / 2, BCJR_CLIP / 2);
}

static void bcjr_siso_sliding(const int16_t *sys, const int16_t *par,
                              const int16_t *apr, int16_t *ext,
                              const int16_t tail_u[3], const int16_t tail_p[3],
                              int16_t alpha_win[65][8]) {
    int16_t alpha_cur[8] = {0, BCJR_NEG_INF, BCJR_NEG_INF, BCJR_NEG_INF,
                            BCJR_NEG_INF, BCJR_NEG_INF, BCJR_NEG_INF, BCJR_NEG_INF};
    int16_t alpha_tmp[8];

    /* Process K=1408 in 22 windows of W=64 (1408 = 22 * 64 exact!) */
    for (uint16_t w0 = 0U; w0 < DRONEID_TURBO_K; w0 = (uint16_t)(w0 + BCJR_WIN)) {
        memcpy(alpha_win[0], alpha_cur, sizeof(alpha_cur));
        for (uint16_t j = 0U; j < BCJR_WIN; j++) {
            uint16_t k = (uint16_t)(w0 + j);
            int16_t sa = clamp_i16((int32_t)sys[k] + (int32_t)apr[k], -BCJR_CLIP, BCJR_CLIP);
            bcjr_step_fwd(alpha_win[j], sa, par[k], alpha_tmp);
            memcpy(alpha_win[j + 1U], alpha_tmp, sizeof(alpha_tmp));
        }
        memcpy(alpha_cur, alpha_win[BCJR_WIN], sizeof(alpha_cur));

        int16_t beta[8];
        int16_t beta_prev[8];
        uint16_t w_end = (uint16_t)(w0 + BCJR_WIN);
        if (w_end == DRONEID_TURBO_K) {
            /* Exact trellis termination from state 0 through 3 tail bits */
            for (uint8_t s = 0U; s < 8U; s++) {
                beta[s] = (s == 0U) ? 0 : BCJR_NEG_INF;
            }
            for (int t = 2; t >= 0; t--) {
                bcjr_step_bwd(beta, tail_u[t], tail_p[t], beta_prev);
                memcpy(beta, beta_prev, sizeof(beta));
            }
        } else {
            for (uint8_t s = 0U; s < 8U; s++) {
                beta[s] = 0;
            }
            uint16_t warm_end = (uint16_t)(w_end + BCJR_WARMUP);
            if (warm_end > DRONEID_TURBO_K) {
                warm_end = DRONEID_TURBO_K;
            }
            for (int32_t k = (int32_t)warm_end - 1; k >= (int32_t)w_end; k--) {
                int16_t sa = clamp_i16((int32_t)sys[k] + (int32_t)apr[k], -BCJR_CLIP, BCJR_CLIP);
                bcjr_step_bwd(beta, sa, par[k], beta_prev);
                memcpy(beta, beta_prev, sizeof(beta));
            }
        }

        for (int32_t j = (int32_t)BCJR_WIN - 1; j >= 0; j--) {
            uint16_t k = (uint16_t)(w0 + (uint16_t)j);
            bcjr_emit_ext(alpha_win[j], beta, sys[k], apr[k], par[k], &ext[k]);
            int16_t sa = clamp_i16((int32_t)sys[k] + (int32_t)apr[k], -BCJR_CLIP, BCJR_CLIP);
            bcjr_step_bwd(beta, sa, par[k], beta_prev);
            memcpy(beta, beta_prev, sizeof(beta));
        }
    }
}

bool droneid_turbo_decode(droneid_compact_ws_t *ws, uint8_t max_iters,
                          uint8_t *out_bytes91, uint8_t *out_iters) {
    if (ws == NULL || out_bytes91 == NULL) {
        return false;
    }
    if (max_iters > 10U) {
        max_iters = 10U;
    }
    int16_t *sys  = ws->u.fec.sys_llr;
    int16_t *par1 = ws->u.fec.par1_llr;
    int16_t *par2 = ws->u.fec.par2_llr;
    int16_t *apr  = ws->u.fec.apr_llr;
    int16_t *ext  = ws->u.fec.ext_llr;
    int16_t *ibuf = ws->u.fec.int_buf;

    /* 3GPP TS 36.212 tail bit mapping:
     * d0[K..K+3] = [x0, z1, x'0, z'1]
     * d1[K..K+3] = [z0, x2, z'0, x'2]
     * d2[K..K+3] = [x1, z2, x'1, z'2]
     */
    const int16_t t1u[3] = { sys[DRONEID_TURBO_K + 0U], par2[DRONEID_TURBO_K + 0U], par1[DRONEID_TURBO_K + 1U] };
    const int16_t t1p[3] = { par1[DRONEID_TURBO_K + 0U], sys[DRONEID_TURBO_K + 1U], par2[DRONEID_TURBO_K + 1U] };
    const int16_t t2u[3] = { sys[DRONEID_TURBO_K + 2U], par2[DRONEID_TURBO_K + 2U], par1[DRONEID_TURBO_K + 3U] };
    const int16_t t2p[3] = { par1[DRONEID_TURBO_K + 2U], sys[DRONEID_TURBO_K + 3U], par2[DRONEID_TURBO_K + 3U] };

    memset(apr, 0, sizeof(ws->u.fec.apr_llr));
    memset(ext, 0, sizeof(ws->u.fec.ext_llr));

    for (uint8_t it = 1U; it <= max_iters; it++) {
        /* Component 1 */
        bcjr_siso_sliding(sys, par1, apr, ext, t1u, t1p, ws->u.fec.alpha_win);

        /* Interleave sys + ext into Component 2 domain */
        for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
            uint16_t pi = droneid_qpp_idx(i);
            ibuf[i] = sys[pi];
            apr[i]  = ext[pi];
        }

        /* Component 2 */
        bcjr_siso_sliding(ibuf, par2, apr, ext, t2u, t2p, ws->u.fec.alpha_win);

        /* Full posterior check (sys + ext1 + ext2) directly into out_bytes91 */
        memset(out_bytes91, 0, DRONEID_DUML_BYTES);
        for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
            uint16_t pi = droneid_qpp_idx(i);
            if (pi < (DRONEID_DUML_BYTES * 8U)) {
                int32_t post = (int32_t)ibuf[i] + (int32_t)apr[i] + (int32_t)ext[i];
                if (post < 0) {
                    out_bytes91[pi >> 3] |= (uint8_t)(1U << (7U - (pi & 7U)));
                }
            }
        }
        uint16_t got = (uint16_t)((uint16_t)out_bytes91[89] | ((uint16_t)out_bytes91[90] << 8));
        uint16_t calc = droneid_crc16(out_bytes91, 89U);
        if (got == calc && out_bytes91[0] >= 70U && out_bytes91[0] <= 96U) {
            if (out_iters != NULL) {
                *out_iters = it;
            }
            return true;
        }

        /* Deinterleave extrinsic back to Component 1 domain for next iteration */
        for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
            uint16_t pi = droneid_qpp_idx(i);
            apr[pi] = ext[i];
        }
    }
    if (out_iters != NULL) {
        *out_iters = max_iters;
    }
    return false;
}

/* ---------------- On-the-fly 16 -> 15.36 MS/s + IF Mixer ---------------- */

static void sample_15m(const int16_t *iq, size_t n_samps, float pos_15m,
                       float lo_step_re, float lo_step_im,
                       float pos_ref_re, float pos_ref_im,
                       float *out_re, float *out_im) {
    (void)lo_step_re;
    (void)lo_step_im;
    (void)pos_ref_re;
    (void)pos_ref_im;
    const float ratio = (float)DRONEID_FS_IN_HZ / (float)DRONEID_FS_HZ; /* 25/24 */
    float p = pos_15m * ratio;
    if (p < 0.0f) {
        *out_re = 0.0f;
        *out_im = 0.0f;
        return;
    }
    size_t idx = (size_t)p;
    if (idx + 1U >= n_samps) {
        *out_re = 0.0f;
        *out_im = 0.0f;
        return;
    }
    float f = p - (float)idx;
    float i0 = (float)iq[2U * idx];
    float q0 = (float)iq[2U * idx + 1U];
    float i1 = (float)iq[2U * idx + 2U];
    float q1 = (float)iq[2U * idx + 3U];
    *out_re = i0 + f * (i1 - i0);
    *out_im = q0 + f * (q1 - q0);
}

static void extract_sym_fft(const int16_t *iq, size_t n_samps, float start_15m,
                            float total_freq_hz, droneid_compact_ws_t *ws,
                            float sub_re[DRONEID_NCARRIERS],
                            float sub_im[DRONEID_NCARRIERS]) {
    const float ratio = (float)DRONEID_FS_IN_HZ / (float)DRONEID_FS_HZ;
    const float dphi = (float)(-2.0 * M_PI * (double)total_freq_hz / (double)DRONEID_FS_HZ);
    const float wr_s = cosf(dphi);
    const float wi_s = sinf(dphi);
    float p0_phi = dphi * start_15m;
    float wr = cosf(p0_phi);
    float wi = sinf(p0_phi);

    for (uint32_t k = 0U; k < DRONEID_NFFT; k++) {
        float p = (start_15m + (float)k) * ratio;
        float sr = 0.0f;
        float si = 0.0f;
        if (p >= 0.0f) {
            size_t idx = (size_t)p;
            if (idx + 1U < n_samps) {
                float f = p - (float)idx;
                float i0 = (float)iq[2U * idx];
                float q0 = (float)iq[2U * idx + 1U];
                float i1 = (float)iq[2U * idx + 2U];
                float q1 = (float)iq[2U * idx + 3U];
                sr = i0 + f * (i1 - i0);
                si = q0 + f * (q1 - q0);
            }
        }
        ws->u.ofdm.fft_re[k] = sr * wr - si * wi;
        ws->u.ofdm.fft_im[k] = sr * wi + si * wr;
        float nwr = wr * wr_s - wi * wi_s;
        wi = wr * wi_s + wi * wr_s;
        wr = nwr;
    }
    droneid_fft_1024(ws->u.ofdm.fft_re, ws->u.ofdm.fft_im, 1);

    /* tfft ordering: [-300..-1, 0, +1..+300] */
    for (uint32_t c = 0U; c < DRONEID_HALF_CARRIERS; c++) {
        uint32_t src = DRONEID_NFFT - DRONEID_HALF_CARRIERS + c;
        sub_re[c] = ws->u.ofdm.fft_re[src];
        sub_im[c] = ws->u.ofdm.fft_im[src];
    }
    for (uint32_t c = 0U; c <= DRONEID_HALF_CARRIERS; c++) {
        sub_re[DRONEID_HALF_CARRIERS + c] = ws->u.ofdm.fft_re[c];
        sub_im[DRONEID_HALF_CARRIERS + c] = ws->u.ofdm.fft_im[c];
    }
}

static uint32_t sym_sample_offset(uint8_t sym_idx) {
    uint32_t off = 0U;
    for (uint8_t s = 0U; s < sym_idx; s++) {
        off += (uint32_t)DRONEID_CP_LEN[s] + DRONEID_NFFT;
    }
    return off;
}

/*
 * Fast CP autocorrelation burst finder directly at 16 MS/s (scaled lag = 1067).
 * Uses coarse stride=8 scan to locate peak energy+CP plateau, then stride=1 refine.
 */
static bool find_cp_start_15m(const int16_t *iq, size_t n_samps, float coarse_if_hz,
                              float *out_start_15m, float *out_ffo_hz) {
    const float ratio = (float)DRONEID_FS_IN_HZ / (float)DRONEID_FS_HZ;
    const size_t n_15m = (size_t)((float)n_samps / ratio);
    if (n_15m < DRONEID_TOTAL_SAMPS_15M) {
        return false;
    }
    const size_t max_k = n_15m - DRONEID_TOTAL_SAMPS_15M;
    if (max_k == 0U) {
        return false;
    }

    const float dphi_if = (float)(-2.0 * M_PI * (double)coarse_if_hz / (double)DRONEID_FS_HZ);
    const float lag_phi = dphi_if * (float)DRONEID_NFFT;
    const float c_lag = cosf(lag_phi);
    const float s_lag = sinf(lag_phi);

    /* Multi-symbol CP autocorrelation across symbols 0, 2, 4, 6 (exact 1096-sample grid):
     * gives +6 dB sync SNR and eliminates the 80-sample single-symbol CP plateau. */
    float best_score = 0.0f;
    float best_ar = 0.0f;
    float best_ai = 0.0f;
    size_t best_k = 0U;

    const uint32_t sym_offs[4] = { 0U, 2200U, 4392U, 6584U };
    for (size_t k = 0U; k <= max_k; k += 8U) {
        float ar = 0.0f;
        float ai = 0.0f;
        float en = 1e-3f;
        for (uint8_t s = 0U; s < 4U; s++) {
            size_t base = k + sym_offs[s];
            for (uint32_t j = 0U; j < 72U; j += 4U) {
                float r0, i0, r1, i1;
                sample_15m(iq, n_samps, (float)(base + j), 0, 0, 0, 0, &r0, &i0);
                sample_15m(iq, n_samps, (float)(base + j + DRONEID_NFFT), 0, 0, 0, 0, &r1, &i1);
                ar += r0 * r1 + i0 * i1;
                ai += i0 * r1 - r0 * i1;
                en += r0 * r0 + i0 * i0 + r1 * r1 + i1 * i1;
            }
        }
        float score = (ar * ar + ai * ai) / (en * en + 1.0f);
        if (score > best_score) {
            best_score = score;
            best_ar = ar;
            best_ai = ai;
            best_k = k;
        }
    }

    if (best_score < 0.002f) {
        return false;
    }

    /* Fine stride-1 search in [best_k - 24, best_k + 24] across all 9 symbols */
    size_t lo = (best_k > 24U) ? (best_k - 24U) : 0U;
    size_t hi = ((best_k + 24U) <= max_k) ? (best_k + 24U) : max_k;
    best_score = 0.0f;
    for (size_t k = lo; k <= hi; k++) {
        float ar = 0.0f;
        float ai = 0.0f;
        for (uint8_t s = 0U; s < DRONEID_NUM_SYMS; s++) {
            size_t base = k + sym_sample_offset(s);
            uint8_t cp = DRONEID_CP_LEN[s];
            for (uint32_t j = 0U; j < cp; j += 2U) {
                float r0, i0, r1, i1;
                sample_15m(iq, n_samps, (float)(base + j), 0, 0, 0, 0, &r0, &i0);
                sample_15m(iq, n_samps, (float)(base + j + DRONEID_NFFT), 0, 0, 0, 0, &r1, &i1);
                ar += r0 * r1 + i0 * i1;
                ai += i0 * r1 - r0 * i1;
            }
        }
        float mag2 = ar * ar + ai * ai;
        if (mag2 > best_score) {
            best_score = mag2;
            best_ar = ar;
            best_ai = ai;
            best_k = k;
        }
    }

    /* Remove known coarse_if_hz lag phase before atan2 so ±7.5 kHz FFO doesn't alias */
    float rot_r = best_ar * c_lag + best_ai * s_lag;
    float rot_i = best_ai * c_lag - best_ar * s_lag;
    float ang = atan2f(rot_i, rot_r);
    *out_ffo_hz = (float)(-(double)DRONEID_FS_HZ / (2.0 * M_PI * (double)DRONEID_NFFT)) * ang;
    *out_start_15m = (float)best_k;
    return true;
}

static float zc_corr_norm(const float *sr, const float *si, const float *zr, const float *zi) {
    float ar = 0.0f;
    float ai = 0.0f;
    float es = 1e-6f;
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        if (c == DRONEID_HALF_CARRIERS) {
            continue;
        }
        ar += sr[c] * zr[c] + si[c] * zi[c];
        ai += si[c] * zr[c] - sr[c] * zi[c];
        es += sr[c] * sr[c] + si[c] * si[c];
    }
    return sqrtf(ar * ar + ai * ai) / sqrtf(es * (float)DRONEID_DATA_CARRIERS);
}

static float zc_ifft_timing(const float *sr, const float *si,
                            const float *zr, const float *zi,
                            droneid_compact_ws_t *ws,
                            float *out_peak_ratio) {
    /*
     * 1024-pt IFFT matched filter on H[k] = sr[k] * conj(zc[k]).
     * Full 600x coherent processing gain (+27.8 dB) over ±512 samples!
     */
    memset(ws->u.ofdm.fft_re, 0, sizeof(ws->u.ofdm.fft_re));
    memset(ws->u.ofdm.fft_im, 0, sizeof(ws->u.ofdm.fft_im));
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        if (c == DRONEID_HALF_CARRIERS) {
            continue;
        }
        uint32_t bin = (c < DRONEID_HALF_CARRIERS)
            ? (DRONEID_NFFT - DRONEID_HALF_CARRIERS + c)
            : (c - DRONEID_HALF_CARRIERS);
        ws->u.ofdm.fft_re[bin] = sr[c] * zr[c] + si[c] * zi[c];
        ws->u.ofdm.fft_im[bin] = si[c] * zr[c] - sr[c] * zi[c];
    }
    droneid_fft_1024(ws->u.ofdm.fft_re, ws->u.ofdm.fft_im, -1);

    uint32_t best_m = 0U;
    float best_mag = 0.0f;
    float sum_mag = 1e-9f;
    for (uint32_t m = 0U; m < DRONEID_NFFT; m++) {
        float mr = ws->u.ofdm.fft_re[m];
        float mi = ws->u.ofdm.fft_im[m];
        float mag = sqrtf(mr * mr + mi * mi);
        sum_mag += mag;
        if (mag > best_mag) {
            best_mag = mag;
            best_m = m;
        }
    }
    float mean_mag = sum_mag / (float)DRONEID_NFFT;
    if (out_peak_ratio != NULL) {
        *out_peak_ratio = best_mag / mean_mag;
    }

    uint32_t mL = (best_m + DRONEID_NFFT - 1U) & (DRONEID_NFFT - 1U);
    uint32_t mR = (best_m + 1U) & (DRONEID_NFFT - 1U);
    float yL = hypotf(ws->u.ofdm.fft_re[mL], ws->u.ofdm.fft_im[mL]);
    float yC = best_mag;
    float yR = hypotf(ws->u.ofdm.fft_re[mR], ws->u.ofdm.fft_im[mR]);
    float denom = yL - 2.0f * yC + yR;
    float frac = 0.0f;
    if (fabsf(denom) > 1e-6f) {
        frac = 0.5f * (yL - yR) / denom;
        if (frac < -0.5f) {
            frac = -0.5f;
        }
        if (frac > 0.5f) {
            frac = 0.5f;
        }
    }
    /* IFFT(exp(+j*2*pi*k*Delta/N)) peaks at m = (-Delta) mod N -> add m_signed */
    int32_t m_signed = (best_m > (DRONEID_NFFT / 2U))
        ? ((int32_t)best_m - (int32_t)DRONEID_NFFT)
        : (int32_t)best_m;
    return (float)m_signed + frac;
}

static void qpsk_llr_rot(int8_t re, int8_t im, uint8_t rot, int8_t *l0, int8_t *l1) {
    /* Exact match to rub_qpsk.py qpsk_to_bits[0..3] (bit 0 -> +L, bit 1 -> -L) */
    switch (rot & 3U) {
        case 0U: *l0 = im;          *l1 = (int8_t)(-re); break;
        case 1U: *l0 = re;          *l1 = im;            break;
        case 2U: *l0 = (int8_t)(-im); *l1 = re;          break;
        default: *l0 = (int8_t)(-re); *l1 = (int8_t)(-im); break;
    }
}

static bool try_decode_rotation(droneid_compact_ws_t *ws, uint8_t rot,
                                uint8_t max_turbo_iters, droneid_rx_result_t *out) {
    /* Unpack soft LLRs into circular buffer llr_cb (Chase-combining 1.70x copies!) */
    int16_t *cb = ws->u.fec.llr_cb;
    memset(cb, 0, sizeof(ws->u.fec.llr_cb));

    /* Generate Gold sequence 7200 bits directly into ws->gold_buf */
    droneid_gold_bits(ws->gold_buf, DRONEID_CODED_BITS, DRONEID_GOLD_NC, DRONEID_GOLD_SEED);

    for (uint8_t s = 0U; s < DRONEID_DATA_SYMS; s++) {
        for (uint16_t c = 0U; c < DRONEID_DATA_CARRIERS; c++) {
            int8_t l0 = 0;
            int8_t l1 = 0;
            qpsk_llr_rot(ws->eq_re[s + 1U][c], ws->eq_im[s + 1U][c], rot, &l0, &l1);
            uint32_t bi = (uint32_t)s * DRONEID_BITS_PER_SYM + 2U * (uint32_t)c;
            if (ws->gold_buf[bi]) {
                l0 = (int8_t)(-l0);
            }
            if (ws->gold_buf[bi + 1U]) {
                l1 = (int8_t)(-l1);
            }
            uint32_t cb0 = (DRONEID_TURBO_K0 + bi) % DRONEID_TURBO_NCB;
            uint32_t cb1 = (DRONEID_TURBO_K0 + bi + 1U) % DRONEID_TURBO_NCB;
            cb[cb0] = clamp_i16((int32_t)cb[cb0] + (int32_t)l0, -512, 512);
            cb[cb1] = clamp_i16((int32_t)cb[cb1] + (int32_t)l1, -512, 512);
        }
    }

    /* Fast path: Chase-combined systematic v0 deinterleave + CRC-16 check */
    droneid_rm_v0_deinterleave_i16(cb, ws->u.fec.sys_llr);
    memset(ws->u.fec.dec_bytes, 0, DRONEID_DUML_BYTES);
    for (uint16_t i = 0U; i < (DRONEID_DUML_BYTES * 8U); i++) {
        if (ws->u.fec.sys_llr[i] < 0) {
            ws->u.fec.dec_bytes[i >> 3] |= (uint8_t)(1U << (7U - (i & 7U)));
        }
    }
    if (droneid_parse_duml(ws->u.fec.dec_bytes, &out->frame) &&
        ws->u.fec.dec_bytes[0] >= 70U && ws->u.fec.dec_bytes[0] <= 96U) {
        out->ok = true;
        out->phase_rot = rot;
        out->fec_mode = DRONEID_FEC_SYS_CHASE;
        out->turbo_iters = 0U;
        return true;
    }

    if (max_turbo_iters == 0U) {
        return false;
    }

    /* Weak-signal path: dematch full circular buffer -> sys/par1/par2 -> Max-Log-MAP BCJR */
    memset(ws->u.fec.par1_llr, 0, sizeof(ws->u.fec.par1_llr));
    memset(ws->u.fec.par2_llr, 0, sizeof(ws->u.fec.par2_llr));
    uint16_t wpos = DRONEID_TURBO_D;
    for (uint16_t k = 0U; k < DRONEID_TURBO_KPI; k++) {
        uint16_t col_i = (uint16_t)(k / DRONEID_TURBO_ROWS);
        uint16_t row_i = (uint16_t)(k % DRONEID_TURBO_ROWS);
        uint16_t src1 = (uint16_t)(row_i * DRONEID_TURBO_COLS + DRONEID_RM_PERM[col_i]);
        if (src1 >= DRONEID_TURBO_NDUMMY) {
            ws->u.fec.par1_llr[src1 - DRONEID_TURBO_NDUMMY] = cb[wpos++];
        }
        uint16_t src2 = (uint16_t)((DRONEID_RM_PERM[col_i] + DRONEID_TURBO_COLS * row_i + 1U) % DRONEID_TURBO_KPI);
        if (src2 >= DRONEID_TURBO_NDUMMY) {
            ws->u.fec.par2_llr[src2 - DRONEID_TURBO_NDUMMY] = cb[wpos++];
        }
    }

    /* Normalize LLR scale to keep BCJR metrics in sweet spot (~±16..±64) */
    int32_t abs_sum = 0;
    for (uint16_t i = 0U; i < DRONEID_TURBO_D; i++) {
        int32_t v = ws->u.fec.sys_llr[i];
        abs_sum += (v >= 0) ? v : -v;
    }
    int32_t avg = abs_sum / (int32_t)DRONEID_TURBO_D;
    if (avg > 48) {
        int32_t div = (avg + 15) / 32;
        for (uint16_t i = 0U; i < DRONEID_TURBO_D; i++) {
            ws->u.fec.sys_llr[i]  = (int16_t)(ws->u.fec.sys_llr[i] / div);
            ws->u.fec.par1_llr[i] = (int16_t)(ws->u.fec.par1_llr[i] / div);
            ws->u.fec.par2_llr[i] = (int16_t)(ws->u.fec.par2_llr[i] / div);
        }
    }

    uint8_t iters = 0U;
    if (droneid_turbo_decode(ws, max_turbo_iters, ws->u.fec.dec_bytes, &iters)) {
        if (droneid_parse_duml(ws->u.fec.dec_bytes, &out->frame)) {
            out->ok = true;
            out->phase_rot = rot;
            out->fec_mode = DRONEID_FEC_TURBO_BCJR;
            out->turbo_iters = iters;
            return true;
        }
    }
    return false;
}

bool droneid_rx_decode_16m(const int16_t *iq, size_t n_samps, float coarse_if_hz,
                           uint8_t max_turbo_iters, droneid_compact_ws_t *ws,
                           droneid_rx_result_t *out) {
    if (iq == NULL || ws == NULL || out == NULL || n_samps < 10200U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->coarse_if_hz = coarse_if_hz;

    float start_15m = 0.0f;
    float ffo_hz = 0.0f;
    if (!find_cp_start_15m(iq, n_samps, coarse_if_hz, &start_15m, &ffo_hz)) {
        return false;
    }
    float total_f = coarse_if_hz + ffo_hz;
    out->ffo_hz = ffo_hz;

    /* 1024-pt IFFT ZC 600 matched-filter acquisition (+27.8 dB gain, <0.05 samp precision) */
    droneid_zc_seq(DRONEID_ZC_ROOT_COARSE, ws->u.ofdm.zc_re, ws->u.ofdm.zc_im);
    float best_start = start_15m;
    float peak_ratio = 0.0f;
    float off3 = best_start + (float)(sym_sample_offset(3U) + DRONEID_CP_LEN[3U]);
    extract_sym_fft(iq, n_samps, off3, total_f, ws, ws->u.ofdm.h_re, ws->u.ofdm.h_im);
    float dt = zc_ifft_timing(ws->u.ofdm.h_re, ws->u.ofdm.h_im,
                              ws->u.ofdm.zc_re, ws->u.ofdm.zc_im, ws, &peak_ratio);
    if (peak_ratio < 3.5f) {
        return false;
    }
    if (dt > -120.0f && dt < 120.0f) {
        best_start += dt;
    }
    if (best_start < 0.0f) {
        best_start = 0.0f;
    }

    out->burst_start_16m = (int32_t)(best_start * (float)DRONEID_FS_IN_HZ / (float)DRONEID_FS_HZ);

    /* Extract ZC symbol 3 (u=600) and compute H3 */
    off3 = best_start + (float)(sym_sample_offset(3U) + DRONEID_CP_LEN[3U]);
    float *sr3 = ws->u.ofdm.sr_re;
    float *si3 = ws->u.ofdm.sr_im;
    extract_sym_fft(iq, n_samps, off3, total_f, ws, sr3, si3);
    out->zc3_corr = zc_corr_norm(sr3, si3, ws->u.ofdm.zc_re, ws->u.ofdm.zc_im);
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        ws->u.ofdm.h_re[c] = sr3[c] * ws->u.ofdm.zc_re[c] + si3[c] * ws->u.ofdm.zc_im[c];
        ws->u.ofdm.h_im[c] = si3[c] * ws->u.ofdm.zc_re[c] - sr3[c] * ws->u.ofdm.zc_im[c];
    }

    /* Extract ZC symbol 5 (u=147) and average H = 0.5*(H3 + H5) + refine residual FFO */
    droneid_zc_seq(DRONEID_ZC_ROOT_FINE, ws->u.ofdm.zc_re, ws->u.ofdm.zc_im);
    float off5 = best_start + (float)(sym_sample_offset(5U) + DRONEID_CP_LEN[5U]);
    extract_sym_fft(iq, n_samps, off5, total_f, ws, sr3, si3);
    out->zc5_corr = zc_corr_norm(sr3, si3, ws->u.ofdm.zc_re, ws->u.ofdm.zc_im);
    if (out->zc3_corr < 0.25f || out->zc5_corr < 0.25f) {
        return false;
    }
    out->zc_ok = true;

    /* Residual FFO from phase difference between H5 and H3 (2 symbols = 2192 samples) */
    float dr = 0.0f;
    float di = 0.0f;
    float sig_pow = 0.0f;
    float err_pow = 1e-6f;
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        if (c == DRONEID_HALF_CARRIERS) {
            continue;
        }
        float h5r = sr3[c] * ws->u.ofdm.zc_re[c] + si3[c] * ws->u.ofdm.zc_im[c];
        float h5i = si3[c] * ws->u.ofdm.zc_re[c] - sr3[c] * ws->u.ofdm.zc_im[c];
        float h3r = ws->u.ofdm.h_re[c];
        float h3i = ws->u.ofdm.h_im[c];
        dr += h5r * h3r + h5i * h3i;
        di += h5i * h3r - h5r * h3i;
        ws->u.ofdm.h_re[c] = 0.5f * (h3r + h5r);
        ws->u.ofdm.h_im[c] = 0.5f * (h3i + h5i);
        sig_pow += ws->u.ofdm.h_re[c] * ws->u.ofdm.h_re[c] + ws->u.ofdm.h_im[c] * ws->u.ofdm.h_im[c];
        float er = h5r - h3r;
        float ei = h5i - h3i;
        err_pow += er * er + ei * ei;
    }
    out->snr_db = 10.0f * log10f((2.0f * sig_pow) / err_pow);
    float dphi_sym = atan2f(di, dr) * 0.5f;
    float res_ffo = (float)((double)dphi_sym * (double)DRONEID_FS_HZ / (2.0 * M_PI * 1096.0));
    out->ffo_hz += res_ffo;

    /* 9-tap frequency-domain smoothing of H[c] (+9.5 dB channel-estimate SNR gain,
     * preserves multipath variations > ~200 kHz and handles residual timing cleanly). */
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        if (c == DRONEID_HALF_CARRIERS) {
            sr3[c] = 0.0f;
            si3[c] = 0.0f;
            continue;
        }
        float sum_r = 0.0f;
        float sum_i = 0.0f;
        float cnt = 0.0f;
        int32_t lo = (int32_t)c - 4;
        int32_t hi = (int32_t)c + 4;
        if (c < DRONEID_HALF_CARRIERS && hi >= (int32_t)DRONEID_HALF_CARRIERS) {
            hi = (int32_t)DRONEID_HALF_CARRIERS - 1;
        }
        if (c > DRONEID_HALF_CARRIERS && lo <= (int32_t)DRONEID_HALF_CARRIERS) {
            lo = (int32_t)DRONEID_HALF_CARRIERS + 1;
        }
        if (lo < 0) {
            lo = 0;
        }
        if (hi >= (int32_t)DRONEID_NCARRIERS) {
            hi = (int32_t)DRONEID_NCARRIERS - 1;
        }
        for (int32_t j = lo; j <= hi; j++) {
            sum_r += ws->u.ofdm.h_re[j];
            sum_i += ws->u.ofdm.h_im[j];
            cnt += 1.0f;
        }
        sr3[c] = sum_r / cnt;
        si3[c] = sum_i / cnt;
    }
    memcpy(ws->u.ofdm.h_re, sr3, sizeof(ws->u.ofdm.h_re));
    memcpy(ws->u.ofdm.h_im, si3, sizeof(ws->u.ofdm.h_im));

    /* Apply residual FFO correction relative to midpoint between sym 3 & sym 5
     * so updating res_ffo NEVER adds a phase jump from the lead_pad offset! */
    const float ref_pos_15m = best_start + (float)sym_sample_offset(4U);
    float dphi_res = (float)(-2.0 * M_PI * (double)res_ffo / (double)DRONEID_FS_HZ);

    /* MRC-equalize symbol 0 and 6 data symbols into compact int8 buffers */
    const uint8_t syms_to_eq[7] = { 0U, 1U, 2U, 4U, 6U, 7U, 8U };
    float max_mrc = 1e-6f;
    for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
        float m = ws->u.ofdm.h_re[c] * ws->u.ofdm.h_re[c] + ws->u.ofdm.h_im[c] * ws->u.ofdm.h_im[c];
        if (m > max_mrc) {
            max_mrc = m;
        }
    }
    const float scale = 64.0f / max_mrc;

    for (uint8_t si = 0U; si < 7U; si++) {
        uint8_t sidx = syms_to_eq[si];
        float off_s = best_start + (float)(sym_sample_offset(sidx) + DRONEID_CP_LEN[sidx]);
        extract_sym_fft(iq, n_samps, off_s, total_f, ws, sr3, si3);
        /* Derotate residual FFO cleanly around sym 4 (midpoint of H3 & H5) */
        float c_res = cosf(dphi_res * (off_s - ref_pos_15m));
        float s_res = sinf(dphi_res * (off_s - ref_pos_15m));
        uint16_t di_idx = 0U;
        for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
            if (c == DRONEID_HALF_CARRIERS) {
                continue;
            }
            float rr = sr3[c] * c_res - si3[c] * s_res;
            float ri = sr3[c] * s_res + si3[c] * c_res;
            /* MRC: z = rx * conj(H), proportional to optimal soft LLR */
            float zr = rr * ws->u.ofdm.h_re[c] + ri * ws->u.ofdm.h_im[c];
            float zi = ri * ws->u.ofdm.h_re[c] - rr * ws->u.ofdm.h_im[c];
            ws->eq_re[si][di_idx] = clamp_i8((int32_t)lrintf(zr * scale));
            ws->eq_im[si][di_idx] = clamp_i8((int32_t)lrintf(zi * scale));
            di_idx++;
        }
    }

    /* Rank the 4 QPSK phase rotations using Symbol 0 known Gold sequence */
    droneid_gold_bits(ws->gold_buf, DRONEID_BITS_PER_SYM, DRONEID_GOLD_NC, DRONEID_GOLD_SEED);
    uint16_t errs[4] = {0, 0, 0, 0};
    for (uint8_t rot = 0U; rot < 4U; rot++) {
        for (uint16_t c = 0U; c < DRONEID_DATA_CARRIERS; c++) {
            int8_t l0 = 0;
            int8_t l1 = 0;
            qpsk_llr_rot(ws->eq_re[0][c], ws->eq_im[0][c], rot, &l0, &l1);
            uint8_t b0 = (l0 < 0) ? 1U : 0U;
            uint8_t b1 = (l1 < 0) ? 1U : 0U;
            if (b0 != ws->gold_buf[2U * c]) {
                errs[rot]++;
            }
            if (b1 != ws->gold_buf[2U * c + 1U]) {
                errs[rot]++;
            }
        }
    }
    uint8_t best_rot = 0U;
    for (uint8_t rot = 1U; rot < 4U; rot++) {
        if (errs[rot] < errs[best_rot]) {
            best_rot = rot;
        }
    }
    out->sym0_gold_errs = errs[best_rot];

    /* Try best rotation first, then remaining 3 if Symbol 0 was noisy */
    if (try_decode_rotation(ws, best_rot, max_turbo_iters, out)) {
        return true;
    }
    for (uint8_t rot = 0U; rot < 4U; rot++) {
        if (rot == best_rot) {
            continue;
        }
        if (errs[rot] < 450U && try_decode_rotation(ws, rot, max_turbo_iters, out)) {
            return true;
        }
    }
    return false;
}

bool droneid_rx_scan_16m(const int16_t *iq, size_t n_samps,
                         uint8_t max_turbo_iters, droneid_compact_ws_t *ws,
                         droneid_rx_result_t *out) {
    /* DJI 10 MHz DroneID bursts can sit off-DC within a 16 MHz capture window */
    const float if_grid[] = { 0.0f, -2.5e6f, 2.5e6f, -1.25e6f, 1.25e6f, -3.5e6f, 3.5e6f };
    for (size_t i = 0U; i < (sizeof(if_grid) / sizeof(if_grid[0])); i++) {
        if (droneid_rx_decode_16m(iq, n_samps, if_grid[i], max_turbo_iters, ws, out)) {
            return true;
        }
    }
    return false;
}

#ifndef DRONEID_RX_ONLY
/* ---------------- Host-only LTE Turbo Encoder + RF Synthesizer ---------------- */

static uint32_t xorshift32(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static float rand_normal(uint32_t *st) {
    float u1 = ((float)(xorshift32(st) & 0xFFFFFFU) + 1.0f) / 16777217.0f;
    float u2 = ((float)(xorshift32(st) & 0xFFFFFFU) + 1.0f) / 16777217.0f;
    return sqrtf(-2.0f * logf(u1)) * cosf((float)(2.0 * M_PI) * u2);
}

static void rsc_enc_1408(const uint8_t *u, uint8_t *par, uint8_t tu[3], uint8_t tp[3]) {
    uint8_t s = 0U;
    for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
        s = rsc_next(s, u[i], &par[i]);
    }
    for (uint8_t t = 0U; t < 3U; t++) {
        uint8_t fb = (uint8_t)(((s >> 1) ^ (s >> 2)) & 1U);
        tu[t] = fb;
        s = rsc_next(s, fb, &tp[t]);
    }
}

void droneid_turbo_encode_7200(const uint8_t u176[176], uint8_t out_7200[DRONEID_CODED_BITS]) {
    static uint8_t u[DRONEID_TURBO_K];
    static uint8_t u_int[DRONEID_TURBO_K];
    static uint8_t d0[DRONEID_TURBO_D];
    static uint8_t d1[DRONEID_TURBO_D];
    static uint8_t d2[DRONEID_TURBO_D];
    static uint8_t cb[DRONEID_TURBO_NCB];
    uint8_t t1u[3], t1p[3], t2u[3], t2p[3];

    for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
        u[i] = (uint8_t)((u176[i >> 3] >> (7U - (i & 7U))) & 1U);
    }
    for (uint16_t i = 0U; i < DRONEID_TURBO_K; i++) {
        u_int[i] = u[droneid_qpp_idx(i)];
    }
    rsc_enc_1408(u, d1, t1u, t1p);
    rsc_enc_1408(u_int, d2, t2u, t2p);
    memcpy(d0, u, DRONEID_TURBO_K);

    d0[DRONEID_TURBO_K + 0U] = t1u[0]; d0[DRONEID_TURBO_K + 1U] = t1p[1];
    d0[DRONEID_TURBO_K + 2U] = t2u[0]; d0[DRONEID_TURBO_K + 3U] = t2p[1];
    d1[DRONEID_TURBO_K + 0U] = t1p[0]; d1[DRONEID_TURBO_K + 1U] = t1u[2];
    d1[DRONEID_TURBO_K + 2U] = t2p[0]; d1[DRONEID_TURBO_K + 3U] = t2u[2];
    d2[DRONEID_TURBO_K + 0U] = t1u[1]; d2[DRONEID_TURBO_K + 1U] = t1p[2];
    d2[DRONEID_TURBO_K + 2U] = t2u[1]; d2[DRONEID_TURBO_K + 3U] = t2p[2];

    droneid_rm_v0_interleave_u8(d0, cb);
    uint16_t wpos = DRONEID_TURBO_D;
    for (uint16_t k = 0U; k < DRONEID_TURBO_KPI; k++) {
        uint16_t col_i = (uint16_t)(k / DRONEID_TURBO_ROWS);
        uint16_t row_i = (uint16_t)(k % DRONEID_TURBO_ROWS);
        uint16_t src1 = (uint16_t)(row_i * DRONEID_TURBO_COLS + DRONEID_RM_PERM[col_i]);
        if (src1 >= DRONEID_TURBO_NDUMMY) {
            cb[wpos++] = d1[src1 - DRONEID_TURBO_NDUMMY];
        }
        uint16_t src2 = (uint16_t)((DRONEID_RM_PERM[col_i] + DRONEID_TURBO_COLS * row_i + 1U) % DRONEID_TURBO_KPI);
        if (src2 >= DRONEID_TURBO_NDUMMY) {
            cb[wpos++] = d2[src2 - DRONEID_TURBO_NDUMMY];
        }
    }
    for (uint16_t i = 0U; i < DRONEID_CODED_BITS; i++) {
        out_7200[i] = cb[(DRONEID_TURBO_K0 + i) % DRONEID_TURBO_NCB];
    }
}

static void bits_to_qpsk_rot0(uint8_t b0, uint8_t b1, float *re, float *im) {
    /* Inverse of qpsk_to_bits[0]: ++:(0,1), +-:(1,1), --:(1,0), -+:(0,0) */
    const float a = 0.70710678f;
    *re = (b1 != 0U) ? a : -a;
    *im = (b0 != 0U) ? -a : a;
}

size_t droneid_synth_16m(const uint8_t raw91[DRONEID_DUML_BYTES],
                         const uint8_t tail85[85],
                         size_t lead_pad, float if_hz, float cfo_hz,
                         float phase_rad, float amp, float noise_sigma,
                         uint32_t rng_seed, int16_t *out_iq, size_t max_samps) {
    static float burst_re[DRONEID_TOTAL_SAMPS_15M];
    static float burst_im[DRONEID_TOTAL_SAMPS_15M];
    static float fft_re[DRONEID_NFFT];
    static float fft_im[DRONEID_NFFT];
    static float zc_re[DRONEID_NCARRIERS];
    static float zc_im[DRONEID_NCARRIERS];
    static uint8_t u176[176];
    static uint8_t coded[DRONEID_CODED_BITS];
    static uint8_t gold[DRONEID_CODED_BITS];

    memcpy(u176, raw91, DRONEID_DUML_BYTES);
    if (tail85 != NULL) {
        memcpy(u176 + DRONEID_DUML_BYTES, tail85, 85U);
    } else {
        memset(u176 + DRONEID_DUML_BYTES, 0, 85U);
    }
    droneid_turbo_encode_7200(u176, coded);
    droneid_gold_bits(gold, DRONEID_CODED_BITS, DRONEID_GOLD_NC, DRONEID_GOLD_SEED);

    uint32_t wpos = 0U;
    uint32_t data_s = 0U;
    for (uint8_t s = 0U; s < DRONEID_NUM_SYMS; s++) {
        memset(fft_re, 0, sizeof(fft_re));
        memset(fft_im, 0, sizeof(fft_im));
        if (s == 3U || s == 5U) {
            uint16_t root = (s == 3U) ? DRONEID_ZC_ROOT_COARSE : DRONEID_ZC_ROOT_FINE;
            droneid_zc_seq(root, zc_re, zc_im);
            for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
                if (c == DRONEID_HALF_CARRIERS) {
                    continue;
                }
                uint32_t bin = (c < DRONEID_HALF_CARRIERS)
                    ? (DRONEID_NFFT - DRONEID_HALF_CARRIERS + c)
                    : (c - DRONEID_HALF_CARRIERS);
                fft_re[bin] = zc_re[c];
                fft_im[bin] = zc_im[c];
            }
        } else {
            uint32_t dpos = 0U;
            for (uint32_t c = 0U; c < DRONEID_NCARRIERS; c++) {
                if (c == DRONEID_HALF_CARRIERS) {
                    continue;
                }
                uint8_t b0, b1;
                if (s == 0U) {
                    b0 = gold[2U * dpos];
                    b1 = gold[2U * dpos + 1U];
                } else {
                    uint32_t bi = (uint32_t)data_s * DRONEID_BITS_PER_SYM + 2U * dpos;
                    b0 = (uint8_t)(coded[bi] ^ gold[bi]);
                    b1 = (uint8_t)(coded[bi + 1U] ^ gold[bi + 1U]);
                }
                uint32_t bin = (c < DRONEID_HALF_CARRIERS)
                    ? (DRONEID_NFFT - DRONEID_HALF_CARRIERS + c)
                    : (c - DRONEID_HALF_CARRIERS);
                bits_to_qpsk_rot0(b0, b1, &fft_re[bin], &fft_im[bin]);
                dpos++;
            }
            if (s != 0U) {
                data_s++;
            }
        }
        droneid_fft_1024(fft_re, fft_im, -1);
        uint8_t cp = DRONEID_CP_LEN[s];
        /* Scale by sqrt(1024*1024/600) so RMS is ~1.0 */
        const float norm = 41.8f;
        for (uint8_t k = 0U; k < cp; k++) {
            uint32_t src = DRONEID_NFFT - cp + k;
            burst_re[wpos] = fft_re[src] * norm;
            burst_im[wpos] = fft_im[src] * norm;
            wpos++;
        }
        for (uint32_t k = 0U; k < DRONEID_NFFT; k++) {
            burst_re[wpos] = fft_re[k] * norm;
            burst_im[wpos] = fft_im[k] * norm;
            wpos++;
        }
    }

    const float ratio = (float)DRONEID_FS_HZ / (float)DRONEID_FS_IN_HZ; /* 24/25 */
    const double dphi = 2.0 * M_PI * (double)(if_hz + cfo_hz) / (double)DRONEID_FS_IN_HZ;
    size_t burst_16m = (size_t)((double)DRONEID_TOTAL_SAMPS_15M / (double)ratio);
    size_t total = lead_pad + burst_16m + 400U;
    if (total > max_samps) {
        total = max_samps;
    }

    uint32_t rng = (rng_seed == 0U) ? 0x12345678U : rng_seed;
    for (size_t n = 0U; n < total; n++) {
        float sr = 0.0f;
        float si = 0.0f;
        if (n >= lead_pad) {
            float p = (float)(n - lead_pad) * ratio;
            size_t idx = (size_t)p;
            if (idx + 1U < DRONEID_TOTAL_SAMPS_15M) {
                float f = p - (float)idx;
                sr = burst_re[idx] + f * (burst_re[idx + 1U] - burst_re[idx]);
                si = burst_im[idx] + f * (burst_im[idx + 1U] - burst_im[idx]);
                double phi = dphi * (double)(n - lead_pad) + (double)phase_rad;
                float cr = (float)cos(phi);
                float ci = (float)sin(phi);
                float rr = sr * cr - si * ci;
                float ri = sr * ci + si * cr;
                sr = rr * amp;
                si = ri * amp;
            }
        }
        if (noise_sigma > 0.0f) {
            sr += noise_sigma * rand_normal(&rng);
            si += noise_sigma * rand_normal(&rng);
        }
        out_iq[2U * n]      = clamp_i16((int32_t)lrintf(sr), -1023, 1023);
        out_iq[2U * n + 1U] = clamp_i16((int32_t)lrintf(si), -1023, 1023);
    }
    return total;
}
#endif /* DRONEID_RX_ONLY */
