/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* 5G NR SIB1 ASN.1 UPER parser (3GPP TS 38.331 6.2.2 BCCH-DL-SCH-Message / SIB1). */
#ifndef NR_SIB1_H_
#define NR_SIB1_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#define NR_SIB1_MAX_PLMN 6

typedef struct {
	int16_t mcc;         /* 0..999, or -1 if absent */
	int16_t mnc;         /* 0..999 */
	uint8_t mnc_digits;  /* 2 or 3 */
} nr_plmn_t;

typedef struct {
	int nplmn;
	nr_plmn_t plmn[NR_SIB1_MAX_PLMN];
	bool has_tac;
	uint32_t tac;        /* 24-bit Tracking Area Code */
	uint64_t cell_id;    /* 36-bit NR Cell Identity */
	bool reserved;       /* cellReservedForOperatorUse == reserved */
	bool has_qrxlevmin;
	int8_t q_rx_lev_min; /* -70..-22 (x2 dBm) */
} nr_sib1_info_t;

/* Parse UPER-encoded BCCH-DL-SCH-Message containing SIB1.
 * Returns 0 on success, -1 on malformed/truncated/non-SIB1 message. */
int nr_sib1_parse(const uint8_t *buf, int size_bytes, nr_sib1_info_t *out);


#ifdef __cplusplus
}
#endif

#endif /* NR_SIB1_H_ */
