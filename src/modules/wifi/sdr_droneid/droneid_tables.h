#ifndef DRONEID_TABLES_H
#define DRONEID_TABLES_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRONEID_FS_HZ            15360000U
#define DRONEID_FS_IN_HZ         16000000U
#define DRONEID_NFFT             1024U
#define DRONEID_NCARRIERS        601U
#define DRONEID_HALF_CARRIERS    300U
#define DRONEID_DATA_CARRIERS    600U
#define DRONEID_BITS_PER_SYM     1200U
#define DRONEID_NUM_SYMS         9U
#define DRONEID_NUM_SYMS_LEGACY  8U
#define DRONEID_DATA_SYMS        6U
#define DRONEID_CODED_BITS       7200U
#define DRONEID_GOLD_NC          1600U
#define DRONEID_GOLD_SEED        0x12345678U
#define DRONEID_ZC_ROOT_COARSE   600U
#define DRONEID_ZC_ROOT_FINE     147U

/* Verified 3GPP TS 36.212 Rate-1/3 LTE Turbo parameters for DJI OcuSync DroneID */
#define DRONEID_TURBO_K          1408U
#define DRONEID_TURBO_D          1412U
#define DRONEID_TURBO_KPI        1440U
#define DRONEID_TURBO_ROWS       45U
#define DRONEID_TURBO_COLS       32U
#define DRONEID_TURBO_NDUMMY     28U
#define DRONEID_TURBO_F1         43U
#define DRONEID_TURBO_F2         88U
#define DRONEID_TURBO_NCB        4236U
#define DRONEID_TURBO_K0         88U
#define DRONEID_DUML_BYTES       91U
#define DRONEID_CRC_INIT         0x3692U
#define DRONEID_CRC_POLY_REF     0x8408U

#define DRONEID_TOTAL_SAMPS_15M  9880U
#define DRONEID_MAX_SYM_LEGACY   8784U

extern const uint8_t DRONEID_CP_LEN[DRONEID_NUM_SYMS];
extern const uint8_t DRONEID_CP_LEN_LEGACY[DRONEID_NUM_SYMS_LEGACY];
extern const uint8_t DRONEID_DATA_SYM_IDX[DRONEID_DATA_SYMS];
extern const uint8_t DRONEID_RM_PERM[DRONEID_TURBO_COLS];

typedef struct {
    uint8_t  pkt_len;
    uint8_t  unk;
    uint8_t  version;
    uint16_t seq;
    uint16_t state_info;
    char     serial[17];
    double   lon_deg;
    double   lat_deg;
    float    alt_m;
    float    height_m;
    int16_t  v_north;
    int16_t  v_east;
    int16_t  v_up;
    int16_t  yaw_cdeg;
    uint64_t gps_time;
    double   app_lat_deg;
    double   app_lon_deg;
    double   home_lon_deg;
    double   home_lat_deg;
    uint8_t  device_type;
    uint8_t  uuid_len;
    char     uuid[21];
    uint16_t crc_pkt;
    uint16_t crc_calc;
    bool     crc_ok;
} droneid_frame_t;

uint16_t droneid_crc16(const uint8_t *data, size_t len);
void droneid_gold_bits(uint8_t *out, uint32_t len, uint32_t nc, uint32_t seed);
void droneid_zc_seq(uint16_t root, float *re, float *im);
uint16_t droneid_qpp_idx(uint16_t i);

/* Sub-block permutation mapping: maps position k in [0..D-1] to output pos in [0..D-1] */
void droneid_rm_v0_deinterleave_i16(const int16_t *in_d, int16_t *out_d);
void droneid_rm_v0_interleave_u8(const uint8_t *in_d, uint8_t *out_d);
void droneid_rm_build_cb_map(uint16_t *map_stream, uint16_t *map_idx);

/* Parse 91-byte DUML payload into structured telemetry + CRC-16 check */
bool droneid_parse_duml(const uint8_t *raw91, droneid_frame_t *out);
const char *droneid_device_name(uint8_t device_type);

#ifdef __cplusplus
}
#endif

#endif /* DRONEID_TABLES_H */
