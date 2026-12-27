/*
 * ESP-IDF 6.1 / ESP32-S31 NimBLE legacy -> extended advertising compatibility bridge.
 *
 * Prebuilt Arduino-ESP32 ESP32-S31 libbt.a is compiled with CONFIG_BT_NIMBLE_EXT_ADV=1,
 * causing legacy ble_gap_adv_* entry points to return BLE_HS_ENOTSUP (8).
 * Bruce's BLE modules use esp-nimble-cpp's legacy NimBLEAdvertising API, so we wrap
 * the five ble_gap_adv_* functions via -Wl,--wrap=... and translate them to instance 0
 * extended advertising using legacy PDUs (ADV_IND / ADV_SCAN_IND / ADV_NONCONN_IND).
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "syscfg/syscfg.h"
#undef MYNEWT_VAL_BLE_EXT_ADV
#define MYNEWT_VAL_BLE_EXT_ADV (1)

#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "os/os_mbuf.h"

static const char *TAG_ADV = "NimBLEAdvShim";

#define LEGACY_ADV_INST_ID 0
#define LEGACY_ADV_MAX_LEN 31

// Fallback to NimBLE's enhanced msys allocator (flag bit0=pkthdr, bit1=allow sysbuf pool)
extern struct os_mbuf *r_os_msys_mbuf_get_enhanced(uint16_t dsize, uint16_t leadingspace, uint8_t flag);

static uint8_t s_adv_buf[LEGACY_ADV_MAX_LEN];
static uint8_t s_adv_len = 0;
static bool s_has_adv = false;

static uint8_t s_rsp_buf[LEGACY_ADV_MAX_LEN];
static uint8_t s_rsp_len = 0;
static bool s_has_rsp = false;

static int s_last_shim_rc = 0;
static const char *s_last_shim_stage = "none";

int metalio_nimble_adv_last_rc(void) { return s_last_shim_rc; }
const char *metalio_nimble_adv_last_stage(void) { return s_last_shim_stage; }

static int push_mbuf_data(bool is_scan_rsp, const uint8_t *data, uint8_t len) {
    struct os_mbuf *om = NULL;
    if (len > 0 && data != NULL) {
        om = ble_hs_mbuf_from_flat(data, len);
    }
    if (!om) {
        om = os_msys_get_pkthdr(len, 0);
        if (!om) {
            om = r_os_msys_mbuf_get_enhanced(len, 0, 3);
        }
        if (!om) {
            s_last_shim_stage = "mbuf_alloc";
            s_last_shim_rc = BLE_HS_ENOMEM;
            ESP_LOGW(TAG_ADV, "mbuf alloc failed len=%u int_free=%u", (unsigned)len,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            return BLE_HS_ENOMEM;
        }
        if (len > 0 && data != NULL) {
            int rc = os_mbuf_append(om, data, len);
            if (rc != 0) {
                os_mbuf_free_chain(om);
                s_last_shim_stage = "mbuf_append";
                s_last_shim_rc = rc;
                ESP_LOGW(TAG_ADV, "os_mbuf_append failed rc=%d len=%u", rc, (unsigned)len);
                return rc;
            }
        }
    }
    int rc = is_scan_rsp ? ble_gap_ext_adv_rsp_set_data(LEGACY_ADV_INST_ID, om)
                         : ble_gap_ext_adv_set_data(LEGACY_ADV_INST_ID, om);
    if (rc != 0) {
        s_last_shim_stage = is_scan_rsp ? "ext_rsp_set_data" : "ext_adv_set_data";
        s_last_shim_rc = rc;
        ESP_LOGW(TAG_ADV, "%s failed rc=%d len=%u", s_last_shim_stage, rc, (unsigned)len);
    }
    return rc;
}

__attribute__((used, noinline))
int __wrap_ble_gap_adv_set_data(const uint8_t *data, int data_len) {
    if (data_len < 0 || data_len > LEGACY_ADV_MAX_LEN) {
        return BLE_HS_EMSGSIZE;
    }
    if (data_len > 0 && data == NULL) {
        return BLE_HS_EINVAL;
    }
    if (data_len > 0) {
        memcpy(s_adv_buf, data, (size_t)data_len);
    }
    s_adv_len = (uint8_t)data_len;
    s_has_adv = true;

    // Only push live updates while advertising is actively running; otherwise
    // __wrap_ble_gap_adv_start() configures instance 0 and pushes the latest buffer.
    if (ble_gap_ext_adv_active(LEGACY_ADV_INST_ID)) {
        return push_mbuf_data(false, s_adv_buf, s_adv_len);
    }
    return 0;
}

__attribute__((used, noinline))
int __wrap_ble_gap_adv_rsp_set_data(const uint8_t *data, int data_len) {
    if (data_len < 0 || data_len > LEGACY_ADV_MAX_LEN) {
        return BLE_HS_EMSGSIZE;
    }
    if (data_len > 0 && data == NULL) {
        return BLE_HS_EINVAL;
    }
    if (data_len > 0) {
        memcpy(s_rsp_buf, data, (size_t)data_len);
    }
    s_rsp_len = (uint8_t)data_len;
    s_has_rsp = true;

    if (ble_gap_ext_adv_active(LEGACY_ADV_INST_ID)) {
        return push_mbuf_data(true, s_rsp_buf, s_rsp_len);
    }
    return 0;
}

__attribute__((used, noinline))
int __wrap_ble_gap_adv_start(uint8_t own_addr_type, const ble_addr_t *direct_addr,
                             int32_t duration_ms,
                             const struct ble_gap_adv_params *adv_params,
                             ble_gap_event_fn *cb, void *cb_arg) {
    if (adv_params == NULL) {
        return BLE_HS_EINVAL;
    }
    s_last_shim_rc = 0;
    s_last_shim_stage = "ok";

    struct ble_gap_ext_adv_params ext;
    memset(&ext, 0, sizeof(ext));
    ext.legacy_pdu = 1;
    ext.own_addr_type = own_addr_type;
    ext.itvl_min = adv_params->itvl_min;
    ext.itvl_max = adv_params->itvl_max;
    ext.channel_map = adv_params->channel_map;
    ext.filter_policy = adv_params->filter_policy;
    ext.primary_phy = BLE_HCI_LE_PHY_1M;
    ext.secondary_phy = BLE_HCI_LE_PHY_1M;
    ext.tx_power = 127; // BLE_HCI_ADV_TX_PWR_NO_PREF
    ext.sid = LEGACY_ADV_INST_ID;

    switch (adv_params->conn_mode) {
        case BLE_GAP_CONN_MODE_UND:
            ext.connectable = 1;
            ext.scannable = 1;
            break;
        case BLE_GAP_CONN_MODE_DIR:
            ext.connectable = 1;
            ext.directed = 1;
            ext.high_duty_directed = adv_params->high_duty_cycle ? 1 : 0;
            if (direct_addr != NULL) {
                ext.peer = *direct_addr;
            }
            break;
        case BLE_GAP_CONN_MODE_NON:
        default:
            ext.scannable = (s_has_rsp && s_rsp_len > 0) ? 1 : 0;
            break;
    }

    int rc = ble_gap_ext_adv_configure(LEGACY_ADV_INST_ID, &ext, NULL, cb, cb_arg);
    if (rc != 0) {
        s_last_shim_stage = "ext_adv_configure";
        s_last_shim_rc = rc;
        ESP_LOGW(TAG_ADV, "ble_gap_ext_adv_configure failed rc=%d", rc);
        return rc;
    }

    if (!ext.directed && s_has_adv) {
        rc = push_mbuf_data(false, s_adv_buf, s_adv_len);
        if (rc != 0) {
            return rc;
        }
    }
    if (ext.scannable && s_has_rsp && s_rsp_len > 0) {
        rc = push_mbuf_data(true, s_rsp_buf, s_rsp_len);
        if (rc != 0) {
            return rc;
        }
    }

    int dur_10ms = 0;
    if (duration_ms > 0 && duration_ms != BLE_HS_FOREVER) {
        dur_10ms = (int)((duration_ms + 9) / 10);
        if (dur_10ms < 1) dur_10ms = 1;
    }
    rc = ble_gap_ext_adv_start(LEGACY_ADV_INST_ID, dur_10ms, 0);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        s_last_shim_stage = "ext_adv_start";
        s_last_shim_rc = rc;
        ESP_LOGW(TAG_ADV, "ble_gap_ext_adv_start failed rc=%d", rc);
    }
    return rc;
}

__attribute__((used, noinline))
int __wrap_ble_gap_adv_stop(void) {
    int rc = ble_gap_ext_adv_stop(LEGACY_ADV_INST_ID);
    if (rc == 0) {
        ble_gap_ext_adv_remove(LEGACY_ADV_INST_ID);
    } else if (rc == BLE_HS_ENOENT) {
        return BLE_HS_EALREADY;
    }
    return rc;
}

__attribute__((used, noinline))
int __wrap_ble_gap_adv_active(void) {
    return ble_gap_ext_adv_active(LEGACY_ADV_INST_ID);
}

/*
 * Mirror Metalio's CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y on prebuilt Arduino-ESP32 S31 libs:
 * keep NimBLE host allocations in 16 MB Octal PSRAM so internal DRAM stays plentiful for
 * concurrent Wi-Fi + BLE controller DMA buffers and EPDiy scanlines.
 */
__attribute__((used, noinline))
void *__wrap_nimble_mem_calloc(size_t n, size_t size) {
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        p = heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

__attribute__((used, noinline))
void *__wrap_nimble_mem_realloc(void *ptr, size_t size) {
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p && size > 0) {
        p = heap_caps_realloc(ptr, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}
