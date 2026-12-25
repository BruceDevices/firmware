#include "droneid_tables.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const uint8_t DRONEID_CP_LEN[DRONEID_NUM_SYMS] = {
    80, 72, 72, 72, 72, 72, 72, 72, 80
};

const uint8_t DRONEID_CP_LEN_LEGACY[DRONEID_NUM_SYMS_LEGACY] = {
    80, 72, 72, 72, 72, 72, 72, 80
};

const uint8_t DRONEID_DATA_SYM_IDX[DRONEID_DATA_SYMS] = {
    1, 2, 4, 6, 7, 8
};

const uint8_t DRONEID_RM_PERM[DRONEID_TURBO_COLS] = {
    0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30,
    1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31
};

uint16_t droneid_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = DRONEID_CRC_INIT;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i];
        for (uint8_t b = 0; b < 8U; b++) {
            if (crc & 1U) {
                crc = (uint16_t)((crc >> 1) ^ DRONEID_CRC_POLY_REF);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

void droneid_gold_bits(uint8_t *out, uint32_t len, uint32_t nc, uint32_t seed) {
    /* Constant-space 31-bit LFSR Gold generator (zero heap, zero large stack arrays) */
    uint32_t x1 = 1U;
    uint32_t x2 = seed & 0x7FFFFFFFU;
    uint32_t total = nc + len;

    for (uint32_t n = 0; n < total; n++) {
        uint32_t b1 = x1 & 1U;
        uint32_t b2 = x2 & 1U;
        if (n >= nc) {
            out[n - nc] = (uint8_t)(b1 ^ b2);
        }
        uint32_t nb1 = ((x1 >> 3) ^ x1) & 1U;
        uint32_t nb2 = ((x2 >> 3) ^ (x2 >> 2) ^ (x2 >> 1) ^ x2) & 1U;
        x1 = (x1 >> 1) | (nb1 << 30);
        x2 = (x2 >> 1) | (nb2 << 30);
    }
}

void droneid_zc_seq(uint16_t root, float *re, float *im) {
    const double inv_n = -M_PI * (double)root / (double)DRONEID_NCARRIERS;
    for (uint32_t n = 0; n < DRONEID_NCARRIERS; n++) {
        uint32_t prod = (uint32_t)(((uint64_t)n * (uint64_t)(n + 1U)) % (2U * DRONEID_NCARRIERS));
        double phase = inv_n * (double)prod;
        re[n] = (float)cos(phase);
        im[n] = (float)sin(phase);
    }
    re[DRONEID_HALF_CARRIERS] = 0.0f;
    im[DRONEID_HALF_CARRIERS] = 0.0f;
}

uint16_t droneid_qpp_idx(uint16_t i) {
    uint32_t t1 = (uint32_t)DRONEID_TURBO_F1 * (uint32_t)i;
    uint32_t t2 = (uint32_t)DRONEID_TURBO_F2 * (uint32_t)i * (uint32_t)i;
    return (uint16_t)((t1 + t2) % DRONEID_TURBO_K);
}

void droneid_rm_v0_deinterleave_i16(const int16_t *in_d, int16_t *out_d) {
    uint16_t p = 0U;
    for (uint16_t c = 0U; c < DRONEID_TURBO_COLS; c++) {
        uint16_t col = DRONEID_RM_PERM[c];
        uint16_t r_start = (col < DRONEID_TURBO_NDUMMY) ? 1U : 0U;
        for (uint16_t r = r_start; r < DRONEID_TURBO_ROWS; r++) {
            uint16_t flat = (uint16_t)(r * DRONEID_TURBO_COLS + col);
            out_d[flat - DRONEID_TURBO_NDUMMY] = in_d[p++];
        }
    }
}

void droneid_rm_v0_interleave_u8(const uint8_t *in_d, uint8_t *out_d) {
    uint16_t p = 0U;
    for (uint16_t c = 0U; c < DRONEID_TURBO_COLS; c++) {
        uint16_t col = DRONEID_RM_PERM[c];
        uint16_t r_start = (col < DRONEID_TURBO_NDUMMY) ? 1U : 0U;
        for (uint16_t r = r_start; r < DRONEID_TURBO_ROWS; r++) {
            uint16_t flat = (uint16_t)(r * DRONEID_TURBO_COLS + col);
            out_d[p++] = in_d[flat - DRONEID_TURBO_NDUMMY];
        }
    }
}

void droneid_rm_build_cb_map(uint16_t *map_stream, uint16_t *map_idx) {
    uint16_t wpos = 0U;

    /* Systematic v0 */
    for (uint16_t k = 0U; k < DRONEID_TURBO_KPI; k++) {
        uint16_t c = (uint16_t)(k / DRONEID_TURBO_ROWS);
        uint16_t r = (uint16_t)(k % DRONEID_TURBO_ROWS);
        uint16_t src = (uint16_t)(r * DRONEID_TURBO_COLS + DRONEID_RM_PERM[c]);
        if (src >= DRONEID_TURBO_NDUMMY) {
            map_stream[wpos] = 0U;
            map_idx[wpos] = (uint16_t)(src - DRONEID_TURBO_NDUMMY);
            wpos++;
        }
    }
    /* Interleaved parity v1 (even) and v2 (odd, +1 mod K_pi shift) with exact <NULL> drop */
    for (uint16_t k = 0U; k < DRONEID_TURBO_KPI; k++) {
        uint16_t c = (uint16_t)(k / DRONEID_TURBO_ROWS);
        uint16_t r = (uint16_t)(k % DRONEID_TURBO_ROWS);
        uint16_t src1 = (uint16_t)(r * DRONEID_TURBO_COLS + DRONEID_RM_PERM[c]);
        if (src1 >= DRONEID_TURBO_NDUMMY) {
            map_stream[wpos] = 1U;
            map_idx[wpos] = (uint16_t)(src1 - DRONEID_TURBO_NDUMMY);
            wpos++;
        }
        uint16_t src2 = (uint16_t)((DRONEID_RM_PERM[c] + DRONEID_TURBO_COLS * r + 1U) % DRONEID_TURBO_KPI);
        if (src2 >= DRONEID_TURBO_NDUMMY) {
            map_stream[wpos] = 2U;
            map_idx[wpos] = (uint16_t)(src2 - DRONEID_TURBO_NDUMMY);
            wpos++;
        }
    }
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int16_t read_le16s(const uint8_t *p) {
    return (int16_t)read_le16(p);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t read_le32s(const uint8_t *p) {
    return (int32_t)read_le32(p);
}

static uint64_t read_le64(const uint8_t *p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

bool droneid_parse_duml(const uint8_t *raw91, droneid_frame_t *out) {
    if (raw91 == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    /* <BBBHH16siihhhhhhQiiiiBB20sH = 91 bytes */
    out->pkt_len      = raw91[0];
    out->unk          = raw91[1];
    out->version      = raw91[2];
    out->seq          = read_le16(raw91 + 3);
    out->state_info   = read_le16(raw91 + 5);
    memcpy(out->serial, raw91 + 7, 16U);
    out->serial[16]   = '\0';
    out->lon_deg      = (double)read_le32s(raw91 + 23) / 174533.0;
    out->lat_deg      = (double)read_le32s(raw91 + 27) / 174533.0;
    out->alt_m        = (float)read_le16s(raw91 + 31) / 3.281f;
    out->height_m     = (float)read_le16s(raw91 + 33) / 3.281f;
    out->v_north      = read_le16s(raw91 + 35);
    out->v_east       = read_le16s(raw91 + 37);
    out->v_up         = read_le16s(raw91 + 39);
    out->yaw_cdeg     = read_le16s(raw91 + 41);
    out->gps_time     = read_le64(raw91 + 43);
    out->app_lat_deg  = (double)read_le32s(raw91 + 51) / 174533.0;
    out->app_lon_deg  = (double)read_le32s(raw91 + 55) / 174533.0;
    out->home_lon_deg = (double)read_le32s(raw91 + 59) / 174533.0;
    out->home_lat_deg = (double)read_le32s(raw91 + 63) / 174533.0;
    out->device_type  = raw91[67];
    out->uuid_len     = raw91[68];
    memcpy(out->uuid, raw91 + 69, 20U);
    out->uuid[20]     = '\0';
    out->crc_pkt      = read_le16(raw91 + 89);
    out->crc_calc     = droneid_crc16(raw91, 89U);
    out->crc_ok       = (out->crc_pkt == out->crc_calc);
    return out->crc_ok;
}

const char *droneid_device_name(uint8_t device_type) {
    switch (device_type) {
        case 1:  return "Inspire 1";
        case 11: return "Phantom 4";
        case 16: return "Mavic Pro";
        case 17: return "Inspire 2";
        case 18: return "Phantom 4 Pro";
        case 21: return "Spark";
        case 24: return "Mavic Air";
        case 36: return "Phantom 4 Pro V2.0";
        case 41: return "Mavic 2";
        case 51: return "Mavic 2 Enterprise";
        case 53: return "Mavic Mini";
        case 58: return "Mavic Air 2";
        case 60: return "M300 RTK";
        case 61: return "DJI FPV";
        case 63: return "Mini 2";
        case 66: return "Air 2S";
        case 67: return "M30";
        case 68: return "Mavic 3";
        case 69: return "Mavic 2 EA";
        case 70: return "Mini SE";
        default: return "DJI Unknown";
    }
}
