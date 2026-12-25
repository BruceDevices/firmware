#ifndef DRONEID_PHY_H
#define DRONEID_PHY_H

#include "droneid_tables.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DRONEID_FEC_NONE = 0,
    DRONEID_FEC_SYS_CHASE = 1,
    DRONEID_FEC_TURBO_BCJR = 2
} droneid_fec_mode_t;

typedef struct {
    droneid_frame_t frame;
    bool            ok;
    bool            zc_ok;
    uint8_t         phase_rot;
    uint8_t         turbo_iters;
    droneid_fec_mode_t fec_mode;
    uint16_t        sym0_gold_errs;
    int32_t         burst_start_16m;
    float           coarse_if_hz;
    float           ffo_hz;
    float           zc3_corr;
    float           zc5_corr;
    float           snr_db;
} droneid_rx_result_t;

/*
 * Zero-heap, caller-provided workspace for NoDroneID RX pipeline.
 * Union overlaps OFDM-domain scratch with Turbo FEC scratch (~30 KB total).
 */
typedef struct {
    int8_t llr_tx[DRONEID_CODED_BITS];         /*  7,200 B: descrambled QPSK soft LLRs */
    uint8_t gold_buf[DRONEID_CODED_BITS];      /*  7,200 B: Gold seq / temp bit buffer */
    union {
        struct {
            float fft_re[DRONEID_NFFT];        /*  4,096 B */
            float fft_im[DRONEID_NFFT];        /*  4,096 B */
            float h_re[DRONEID_NCARRIERS];     /*  2,404 B */
            float h_im[DRONEID_NCARRIERS];     /*  2,404 B */
            float zc3_re[DRONEID_NCARRIERS];   /*  2,404 B */
            float zc3_im[DRONEID_NCARRIERS];   /*  2,404 B */
            float zc5_re[DRONEID_NCARRIERS];   /*  2,404 B */
            float zc5_im[DRONEID_NCARRIERS];   /*  2,404 B */
            float sym_re[DRONEID_DATA_SYMS + 1U][DRONEID_DATA_CARRIERS]; /* 16,800 B? */
        } ofdm;
        struct {
            int16_t llr_cb[DRONEID_TURBO_NCB]; /*  8,472 B */
            int16_t sys_llr[DRONEID_TURBO_D];  /*  2,824 B */
            int16_t par1_llr[DRONEID_TURBO_D]; /*  2,824 B */
            int16_t par2_llr[DRONEID_TURBO_D]; /*  2,824 B */
            int16_t apr_llr[DRONEID_TURBO_K];  /*  2,816 B */
            int16_t ext_llr[DRONEID_TURBO_K];  /*  2,816 B */
            int16_t int_buf[DRONEID_TURBO_K];  /*  2,816 B */
            int16_t alpha_win[65][8];          /*  1,040 B */
            uint8_t dec_bytes[176];            /*    176 B */
        } fec;
    } u;
} droneid_ws_t;

/*
 * Wait: keep workspace compact by storing equalized data symbols directly as
 * int8_t in llr_tx? No, we need 4 phase rotations. Instead we store equalized
 * symbols only in sym_i8_re/im (7 * 600 * 2 = 8,400 B) right inside u.ofdm!
 */
typedef struct {
    int8_t  eq_re[DRONEID_DATA_SYMS + 1U][DRONEID_DATA_CARRIERS]; /* 4,200 B */
    int8_t  eq_im[DRONEID_DATA_SYMS + 1U][DRONEID_DATA_CARRIERS]; /* 4,200 B */
    uint8_t gold_buf[DRONEID_CODED_BITS];                         /* 7,200 B */
    union {
        struct {
            float fft_re[DRONEID_NFFT];        /* 4,096 B */
            float fft_im[DRONEID_NFFT];        /* 4,096 B */
            float h_re[DRONEID_NCARRIERS];     /* 2,404 B */
            float h_im[DRONEID_NCARRIERS];     /* 2,404 B */
            float zc_re[DRONEID_NCARRIERS];    /* 2,404 B */
            float zc_im[DRONEID_NCARRIERS];    /* 2,404 B */
            float sr_re[DRONEID_NCARRIERS];    /* 2,404 B */
            float sr_im[DRONEID_NCARRIERS];    /* 2,404 B */
        } ofdm;
        struct {
            int16_t llr_cb[DRONEID_TURBO_NCB]; /* 8,472 B */
            int16_t sys_llr[DRONEID_TURBO_D];  /* 2,824 B */
            int16_t par1_llr[DRONEID_TURBO_D]; /* 2,824 B */
            int16_t par2_llr[DRONEID_TURBO_D]; /* 2,824 B */
            int16_t apr_llr[DRONEID_TURBO_K];  /* 2,816 B */
            int16_t ext_llr[DRONEID_TURBO_K];  /* 2,816 B */
            int16_t int_buf[DRONEID_TURBO_K];  /* 2,816 B */
            int16_t alpha_win[65][8];          /* 1,040 B */
            uint8_t dec_bytes[176];            /*   176 B */
        } fec;
    } u;
} droneid_compact_ws_t;

/*
 * Iterative Max-Log-MAP BCJR Turbo decoder (exposed for direct unit testing).
 * sys_llr/par1_llr/par2_llr have length DRONEID_TURBO_D (1412); bit 0 -> +L, bit 1 -> -L.
 * Returns true if DJI CRC-16 passes on decoded 91-byte DUML payload.
 */
bool droneid_turbo_decode(droneid_compact_ws_t *ws, uint8_t max_iters,
                          uint8_t *out_bytes91, uint8_t *out_iters);

/*
 * Full RX entry point for interleaved signed int16 IQ at 16.0 MS/s
 * (exact ESP32-S3 Wi-Fi ADC capture format: iq[2*k]=I, iq[2*k+1]=Q).
 * coarse_if_hz: expected center offset of 10 MHz DroneID burst (0 if centered).
 * max_turbo_iters: 0 disables Turbo FEC (Chase-only), 1..8 enables BCJR Turbo.
 */
bool droneid_rx_decode_16m(const int16_t *iq, size_t n_samps, float coarse_if_hz,
                           uint8_t max_turbo_iters, droneid_compact_ws_t *ws,
                           droneid_rx_result_t *out);

/*
 * Auto-IF scanner: probes a small grid of coarse IF offsets across ±3.5 MHz
 * inside a 16 MS/s capture when the DJI burst center is not aligned to DC.
 */
bool droneid_rx_scan_16m(const int16_t *iq, size_t n_samps,
                         uint8_t max_turbo_iters, droneid_compact_ws_t *ws,
                         droneid_rx_result_t *out);

/*
 * In-place iterative radix-2 FFT (zero heap, zero recursion).
 * dir = +1 forward, -1 inverse (scaled by 1/N).
 */
void droneid_fft_1024(float *re, float *im, int dir);

#ifndef DRONEID_RX_ONLY
/* Host-only LTE Turbo encoder + circular buffer rate-matcher (for test synth). */
void droneid_turbo_encode_7200(const uint8_t u176[176], uint8_t out_7200[DRONEID_CODED_BITS]);

/* Host-only full DJI DroneID RF burst synthesizer at 16.0 MS/s int16 IQ. */
size_t droneid_synth_16m(const uint8_t raw91[DRONEID_DUML_BYTES],
                         const uint8_t tail85[85],
                         size_t lead_pad, float if_hz, float cfo_hz,
                         float phase_rad, float amp, float noise_sigma,
                         uint32_t rng_seed, int16_t *out_iq, size_t max_samps);
#endif /* DRONEID_RX_ONLY */

#ifdef __cplusplus
}
#endif

#endif /* DRONEID_PHY_H */
