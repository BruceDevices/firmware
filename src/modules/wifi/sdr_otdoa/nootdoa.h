/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* NoOTDOA v1.0.0: Receive-only 3GPP TS 36.211 §6.10.4 / TS 36.214 cellular
 * OTDOA/RSTD positioning & 4-pass co-channel SIC engine for bare ESP32-S3
 * (16 MS/s raw 10-bit IQ, zero external SDR).
 * Public PHY timing/RSTD/SIC/PRS only: zero MCC/MNC/TAC/CellID/IMSI/TMSI/RNTI.
 * Zero malloc, 0 B .bss, NASA Power-of-Ten compliant (<= 60 lines/fn). */
#ifndef NOOTDOA_H_
#define NOOTDOA_H_

#include <stdbool.h>
#include <stdint.h>

#ifndef NOOTDOA_RX_ONLY
#define NOOTDOA_RX_ONLY 1
#endif

#define NOOTDOA_FS_16M       16000000.0f
#define NOOTDOA_FS_15M       15360000.0f
#define NOOTDOA_FS_1M92       1920000.0f
#define NOOTDOA_NFFT_15M         1024U
#define NOOTDOA_NFFT_1M92         128U
#define NOOTDOA_MAX_15M         44240U
#define NOOTDOA_MAX_1M92         5536U
#define NOOTDOA_N_RB_SCAN          25U
#define NOOTDOA_N_CRS_PILOTS       50U
#define NOOTDOA_MAX_COCH            4U
#define NOOTDOA_MAX_PSS_CAND        6U
#define NOOTDOA_PDP_TAPS           16U
#define NOOTDOA_BIN_NS         10.8506944f
#define NOOTDOA_C_M_PER_NS      0.299792458f

typedef struct {
	uint32_t rf_khz;
	uint32_t earfcn;
	uint16_t pci;
	uint8_t nid2;
	uint8_t nid1;
	uint8_t is_tdd;
	uint8_t subframe;
	uint8_t pass_idx;
	uint8_t prs_detected;
	float toa_ns;
	float rstd_ns;
	float range_diff_m;
	float pss_rho;
	float sss_ratio;
	float crs_snr_db;
	float crs_rsrp_rel_db;
	float sic_cancel_db;
	float cfo_hz;
	float cfo_ppb;
	float tau_rms_ns;
	float prs_snr_db;
	float pdp_db[NOOTDOA_PDP_TAPS];
} nootdoa_cell_t;

typedef struct {
	uint32_t rf_khz;
	float ch_dbfs;
	uint8_t n_cells;
	nootdoa_cell_t cells[NOOTDOA_MAX_COCH];
} nootdoa_scan_out_t;

typedef struct {
	float xband_rstd_ns;
	float range_diff_m;
	float closure_err_ns;
	float bracket_ms;
	uint8_t valid;
} nootdoa_xband_res_t;

typedef struct {
	float iq15[NOOTDOA_MAX_15M][2];
	float iq192[NOOTDOA_MAX_1M92][2];
	float pss_td[3][NOOTDOA_NFFT_1M92][2];
	float pss_fd[3][62][2];
	int8_t sss_s[31];
	int8_t sss_c[31];
	int8_t sss_z[31];
	float fft1024[2048];
	float pss_blk_fd[2048];
	float tpl_fd[3][2048];
	float cir_acc[2048];
	float cir_pwr[NOOTDOA_NFFT_15M];
	float pss_lag_buf[NOOTDOA_MAX_1M92];
	float win_e[NOOTDOA_MAX_1M92];
	float hann50[NOOTDOA_N_CRS_PILOTS];
	float h_crs_62[62][2];
	float h_pss[62][2];
	float h_sss[62][2];
	float sss_z_tmp[62][2];
} nootdoa_ws_t;

void nootdoa_init(nootdoa_ws_t *ws);
/* In-place FFT of n interleaved complex samples. Unsupported sizes leave buf unchanged. */
void nootdoa_fft_radix2(float *buf, int n, int dir);
void nootdoa_gold_init(uint32_t c_init, uint32_t *x1_out, uint32_t *x2_out);
uint8_t nootdoa_gold_bit(uint32_t *x1, uint32_t *x2);
int nootdoa_resample_16m_to_15m(nootdoa_ws_t *ws, const uint32_t *words,
				int n_words, float f_off_hz, float *dbfs_out);
/* Scans return the cell count or -1 for invalid input. The 15M scan modifies ws->iq15. */
int nootdoa_scan_15m(nootdoa_ws_t *ws, int n_15m, uint32_t rf_khz,
		     uint32_t earfcn, float cfo_hint_hz,
		     nootdoa_scan_out_t *out);
int nootdoa_scan_16m(nootdoa_ws_t *ws, const uint32_t *words, int n_words,
		     uint32_t rf_khz, uint32_t earfcn, float f_off_hz,
		     float cfo_hint_hz, nootdoa_scan_out_t *out);
/* Uses 5 ms PSS half-frame phase. range_diff_m is a propagation-equivalent scale. */
nootdoa_xband_res_t nootdoa_xband_rstd(uint64_t t0_a1, float toa_a1_ns,
				       uint64_t t0_b, float toa_b_ns,
				       uint64_t t0_a2, float toa_a2_ns,
				       double cpu_mhz, float xtal_ppb);
/* Scan-plan bands 2, 3, 41, 66. Returns zero outside their 100 kHz raster. */
uint32_t nootdoa_freq_to_earfcn(uint32_t rf_khz);

static inline float nootdoa_sf_toa_ns(const nootdoa_cell_t *c)
{
	if (!c) return 0.0f;
	/* Normalize PSS arrival to 3GPP TS 36.211 SF0/SF5 start (FDD: 6656, TDD: 15360+2272 @ 15.36 MS/s). */
	return c->toa_ns - (c->is_tdd ? 1147916.6667f : 433333.3333f);
}

#endif /* NOOTDOA_H_ */
