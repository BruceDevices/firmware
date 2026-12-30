/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Bounds-checked 3GPP TS 38.331 UPER parser for NR BCCH-DL-SCH-Message -> SIB1. */
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#include "core/iq_record_gate.h"
#endif
#if !defined(ESP_PLATFORM) || !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "nr_sib1.h"

#include <string.h>

typedef struct {
	const uint8_t *buf;
	int nbits;
	int pos;
	bool bad;
} uper_r_t;

static uint32_t uper_bits(uper_r_t *r, int count)
{
	uint32_t v = 0u;
	if (count < 0 || count > 32 || r->pos + count > r->nbits) {
		r->bad = true;
		return 0u;
	}
	for (int i = 0; i < count; i++) {
		const int p = r->pos++;
		v = (v << 1) | (uint32_t)((r->buf[p >> 3] >> (7 - (p & 7))) & 1u);
	}
	return v;
}

static uint64_t uper_bits64(uper_r_t *r, int count)
{
	uint64_t v = 0u;
	if (count < 0 || count > 64 || r->pos + count > r->nbits) {
		r->bad = true;
		return 0u;
	}
	for (int i = 0; i < count; i++) {
		const int p = r->pos++;
		v = (v << 1) | (uint64_t)((r->buf[p >> 3] >> (7 - (p & 7))) & 1u);
	}
	return v;
}

/* Skip UPER extension additions bitmap + open-type octet strings (X.691 11.9 & 19.8). */
static void uper_skip_ext_additions(uper_r_t *r)
{
	int n_ext = 0;
	if (uper_bits(r, 1) == 0u) {
		n_ext = (int)uper_bits(r, 6) + 1;
	} else {
		r->bad = true;
		return;
	}
	uint8_t present[64];
	if (n_ext > 64) {
		r->bad = true;
		return;
	}
	for (int i = 0; i < n_ext; i++) present[i] = (uint8_t)uper_bits(r, 1);
	for (int i = 0; i < n_ext; i++) {
		if (!present[i]) continue;
		const uint32_t b0 = uper_bits(r, 1);
		uint32_t octets = 0u;
		if (b0 == 0u) {
			octets = uper_bits(r, 7);
		} else if (uper_bits(r, 1) == 0u) {
			octets = uper_bits(r, 14);
		} else {
			r->bad = true;
			return;
		}
		if (r->pos + (int)(octets * 8u) > r->nbits) {
			r->bad = true;
			return;
		}
		r->pos += (int)(octets * 8u);
	}
}

static int parse_cell_sel_info(uper_r_t *r, nr_sib1_info_t *out)
{
	const uint32_t has_rx_off = uper_bits(r, 1);
	const uint32_t has_sul = uper_bits(r, 1);
	const uint32_t has_qual = uper_bits(r, 1);
	const uint32_t has_qual_off = uper_bits(r, 1);
	const int q_rx = -70 + (int)uper_bits(r, 6); /* -70..-22 */
	if (q_rx > -22) return -1;
	out->has_qrxlevmin = true;
	out->q_rx_lev_min = (int8_t)q_rx;
	if (has_rx_off) (void)uper_bits(r, 3);       /* 1..8 */
	if (has_sul) (void)uper_bits(r, 6);          /* -70..-22 */
	if (has_qual) (void)uper_bits(r, 5);         /* -43..-12 */
	if (has_qual_off) (void)uper_bits(r, 3);     /* 1..8 */
	return r->bad ? -1 : 0;
}

static int parse_digits_bcd(uper_r_t *r, int n)
{
	int val = 0;
	for (int i = 0; i < n; i++) {
		const uint32_t d = uper_bits(r, 4);
		if (d > 9u) {
			r->bad = true;
			return -1;
		}
		val = val * 10 + (int)d;
	}
	return val;
}

static int parse_plmn_id_info(uper_r_t *r, int entry_idx, nr_sib1_info_t *out)
{
	const uint32_t ext = uper_bits(r, 1);
	const uint32_t has_tac = uper_bits(r, 1);
	const uint32_t has_ranac = uper_bits(r, 1);
	const int n_id = (int)uper_bits(r, 4) + 1; /* SIZE(1..12) */
	if (n_id < 1 || n_id > 12) return -1;

	for (int j = 0; j < n_id; j++) {
		const uint32_t has_mcc = uper_bits(r, 1);
		const int mcc = has_mcc ? parse_digits_bcd(r, 3) : -1;
		const int mnc_len = (int)uper_bits(r, 1) + 2; /* SIZE(2..3) */
		const int mnc = parse_digits_bcd(r, mnc_len);
		if (r->bad) return -1;
		if (out->nplmn < NR_SIB1_MAX_PLMN) {
			out->plmn[out->nplmn].mcc = (int16_t)mcc;
			out->plmn[out->nplmn].mnc = (int16_t)mnc;
			out->plmn[out->nplmn].mnc_digits = (uint8_t)mnc_len;
			out->nplmn++;
		}
	}

	uint32_t tac = 0u;
	if (has_tac) tac = uper_bits(r, 24);
	if (has_ranac) (void)uper_bits(r, 8);
	const uint64_t cid = uper_bits64(r, 36);
	const uint32_t reserved = uper_bits(r, 1); /* 0=reserved, 1=notReserved */
	if (entry_idx == 0) {
		out->has_tac = (has_tac != 0u);
		out->tac = tac;
		out->cell_id = cid;
		out->reserved = (reserved == 0u);
	}
	if (ext) uper_skip_ext_additions(r);
	return r->bad ? -1 : 0;
}

int nr_sib1_parse(const uint8_t *buf, int size_bytes, nr_sib1_info_t *out)
{
	if (!buf || !out || size_bytes < 8) return -1;
	memset(out, 0, sizeof(*out));
	uper_r_t r = {buf, size_bytes * 8, 0, false};

	/* BCCH-DL-SCH-MessageType: c1 (0) -> systemInformationBlockType1 (1) */
	if (uper_bits(&r, 1) != 0u) return -1;
	if (uper_bits(&r, 1) != 1u) return -1;

	/* SIB1 root optional bitmap (11 bits per TS 38.331 Rel-15/16) */
	const uint32_t has_cell_sel = uper_bits(&r, 1);
	(void)uper_bits(&r, 10); /* connEst..nonCriticalExtension */
	if (r.bad) return -1;

	if (has_cell_sel && parse_cell_sel_info(&r, out) != 0) return -1;

	/* cellAccessRelatedInfo: ext(1), cellReservedForOtherUse(1), plmn-IdentityInfoList(1..12) */
	(void)uper_bits(&r, 1); /* ext */
	(void)uper_bits(&r, 1); /* cellReservedForOtherUse present */
	const int n_info = (int)uper_bits(&r, 4) + 1;
	if (r.bad || n_info < 1 || n_info > 12) return -1;

	for (int i = 0; i < n_info; i++) {
		if (parse_plmn_id_info(&r, i, out) != 0) {
			/* Keep valid first entry if an optional trailing extension confused subsequent entries. */
			return (i > 0 && out->nplmn > 0) ? 0 : -1;
		}
	}
	return (out->nplmn > 0 && !r.bad) ? 0 : -1;
}

#endif /* !ESP_PLATFORM || !BRUCE_IQ_RECORD_UNAVAILABLE */
