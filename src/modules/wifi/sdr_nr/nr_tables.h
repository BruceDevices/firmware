/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR physical-layer tables & timing helpers (TS 38.211 / 38.212 / 38.213 / 38.214).
 * Generated from srsRAN_Project reference files by gen_nr_tables.py. */
#ifndef NR_TABLES_H_
#define NR_TABLES_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#define NR_LDPC_BG2_M 42
#define NR_LDPC_BG2_N 52
#define NR_LDPC_BG2_N_SHORT 50
#define NR_LDPC_BG2_K 10
#define NR_LDPC_BG2_EDGES 197
#define NR_LDPC_NOF_LS 51
#define NR_LDPC_NOF_ILS 8

#define NR_POLAR_IL_MAX 164

typedef struct {
	uint8_t mux_pattern;
	uint8_t n_rb;
	uint8_t n_sym;
	int8_t offset_rb;
} nr_coreset0_cfg_t;

typedef struct {
	uint8_t sfn_mod2;   /* 0: even SFN, 1: odd SFN */
	uint8_t slot_n0;    /* first PDCCH slot in frame (0..10*2^u - 1) */
	uint8_t first_sym;  /* start symbol in slot */
	uint8_t is_half;    /* 1 if M == 0.5 (two occasions per slot) */
} nr_ss0_occasion_t;

typedef struct {
	uint8_t k0;
	uint8_t mapping_type; /* 0: Type A, 1: Type B */
	uint8_t start_sym;
	uint8_t len_sym;
} nr_tdra_t;

/* Polar tables (TS 38.212 5.3.1.1-1, 5.3.1.2-1, 5.4.1.1-1) */
extern const uint16_t nr_polar_q7[128];
extern const uint16_t nr_polar_q8[256];
extern const uint16_t nr_polar_q9[512];
extern const uint8_t nr_polar_il_max[NR_POLAR_IL_MAX];
extern const uint8_t nr_polar_j32[32];

/* LDPC BG2 tables (TS 38.212 5.3.2-1, 5.3.2-3) */
extern const uint16_t nr_ldpc_ls_vals[NR_LDPC_NOF_LS];
extern const uint8_t nr_ldpc_ls_ils[NR_LDPC_NOF_LS];
extern const uint8_t nr_ldpc_bg2_row_start[NR_LDPC_BG2_M + 1];
extern const uint8_t nr_ldpc_bg2_edge_col[NR_LDPC_BG2_EDGES];
extern const uint16_t nr_ldpc_bg2_shift[NR_LDPC_NOF_ILS][NR_LDPC_BG2_EDGES];

/* Lookups & timing calculations */
int nr_coreset0_lookup(int scs_ssb, int scs_common, int idx, nr_coreset0_cfg_t *out);
int nr_ss0_occasion(int ss0, int ssb_idx, int scs_common, int n_sym_c0, nr_ss0_occasion_t *out);
int32_t nr_coreset0_center_khz(int32_t ssb_khz, int scs_ssb, int scs_common, int kssb,
			       const nr_coreset0_cfg_t *c0);
int nr_ssb_start_sym(int band, int u_ssb, int ssb_idx);
double nr_slot_delta_us(int half_ssb, int l_ssb, int u_ssb, int target_sfn_delta,
			int target_slot, int scs_common);
void nr_align_slot_cycles(uint64_t t_pss, double dt_us, double lead_us,
			  int32_t ppb, uint64_t now_cyc,
			  uint64_t *target_cyc_out, double *slot_start_cyc_out);
int nr_tdra_lookup(int tdra_idx, int dmrs_pos, nr_tdra_t *out);
int nr_mcs_qpsk_lookup(int mcs, int *qm_out, int *rate_x1024_out);
int nr_calc_tbs(int n_prb, int n_sym_data, int n_dmrs_re_per_prb, int qm, int rate_x1024);
int nr_pdsch_dmrs_syms(int start_sym, int l_d, int dmrs_pos, uint8_t syms_out[4], int *count_out);
int nr_log2_ceil(int x);


#ifdef __cplusplus
}
#endif

#endif /* NR_TABLES_H_ */
