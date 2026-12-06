#include "rssi_tracker.h"
#include "rssi_filter.h"

#include "core/display.h"
#include "core/led_control.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include "modules/ble/ble_common.h"
#include "modules/others/audio.h"
#include <globals.h>

#if !defined(LITE_VERSION)
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_wifi.h"
#include "lwip/etharp.h"
#include "lwip/ip_addr.h"
#include "lwip/tcpip.h"
#include "ping/ping_sock.h"
#endif

namespace {

constexpr uint32_t UI_PERIOD_MS = 100;
constexpr uint32_t NO_SIGNAL_HINT_MS = 8000;
constexpr uint32_t ARP_PROBE_PERIOD_MS = 120;

portMUX_TYPE g_accMux = portMUX_INITIALIZER_UNLOCKED;
int32_t g_accSum = 0;
int32_t g_accMax = -127;
uint16_t g_accCount = 0;

void accReset() {
    portENTER_CRITICAL(&g_accMux);
    g_accSum = 0;
    g_accMax = -127;
    g_accCount = 0;
    portEXIT_CRITICAL(&g_accMux);
}

void accPush(int rssi) {
    portENTER_CRITICAL(&g_accMux);
    g_accSum += rssi;
    if (rssi > g_accMax) g_accMax = rssi;
    if (g_accCount < 65535) g_accCount++;
    portEXIT_CRITICAL(&g_accMux);
}

bool accDrain(int &avg, int &mx) {
    bool got = false;
    portENTER_CRITICAL(&g_accMux);
    if (g_accCount > 0) {
        avg = g_accSum / (int32_t)g_accCount;
        mx = g_accMax;
        got = true;
    }
    g_accSum = 0;
    g_accMax = -127;
    g_accCount = 0;
    portEXIT_CRITICAL(&g_accMux);
    return got;
}

String lowerCopy(const String &s) {
    String r = s;
    r.toLowerCase();
    return r;
}

String shorten(const String &s, size_t maxLen) {
    if (s.length() <= maxLen) return s;
    return s.substring(0, maxLen - 1) + "~";
}

uint16_t gradeColor(int proximity) {
    if (proximity >= 66) return TFT_GREEN;
    if (proximity >= 33) return TFT_YELLOW;
    return TFT_RED;
}

struct Layout {
    int padX;
    int top;
    int width;
    int numberY;
    int barY;
    int barH;
    int graphY;
    int graphH;
    int footerY;
};

Layout makeLayout() {
    Layout l;
    l.padX = BORDER_PAD_X + 2;
    l.top = BORDER_PAD_Y + 4;
    l.width = tftWidth - 2 * l.padX;
    l.numberY = l.top + 14;
    l.barY = l.numberY + 34;
    l.barH = 14;
    l.footerY = tftHeight - BORDER_PAD_X - 12;
    l.graphY = l.barY + l.barH + 8;
    l.graphH = l.footerY - l.graphY - 4;
    if (l.graphH < 12) l.graphH = 12;
    return l;
}

void drawStatic(const Layout &l, const String &title, const String &addr, const char *sourceTag) {
    drawMainBorder();
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawString(shorten(title, 18) + " [" + sourceTag + "]", l.padX, l.top);
    tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
    tft.drawString(addr, l.padX, l.top + 10);
    tft.drawRect(l.padX - 1, l.barY - 1, l.width + 2, l.barH + 2, bruceConfig.priColor);
    tft.drawRect(l.padX - 1, l.graphY - 1, l.width + 2, l.graphH + 2, TFT_DARKGREY);
}

void drawDynamic(
    const Layout &l, const RssiFilter &f, bool lost, bool soundOn, bool noSignalHint, uint32_t nowMs
) {
    tft.fillRect(l.padX, l.numberY, l.width, 30, bruceConfig.bgColor);
    tft.setTextSize(FG);
    if (!f.hasSignal()) {
        tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
        tft.drawString("-- dBm", l.padX, l.numberY);
    } else if (lost) {
        tft.setTextColor(TFT_RED, bruceConfig.bgColor);
        tft.drawString("LOST", l.padX, l.numberY);
    } else {
        tft.setTextColor(gradeColor(f.proximity()), bruceConfig.bgColor);
        tft.drawString(String(f.smoothedDbm()) + " dBm", l.padX, l.numberY);
    }

    tft.setTextSize(FP);
    tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
    String right = "pk " + String(f.hasSignal() ? f.peakDbm() : 0);
    tft.drawRightString(right, l.padX + l.width, l.numberY + 2, 1);
    tft.drawRightString(String(f.totalSamples()) + " pkts", l.padX + l.width, l.numberY + 14, 1);

    int fill = (l.width * f.proximity()) / 100;
    if (lost) fill = 0;
    tft.fillRect(l.padX, l.barY, fill, l.barH, gradeColor(f.proximity()));
    tft.fillRect(l.padX + fill, l.barY, l.width - fill, l.barH, bruceConfig.bgColor);

    tft.fillRect(l.padX, l.graphY, l.width, l.graphH, bruceConfig.bgColor);
    int n = f.historyCount();
    if (n >= 2) {
        int span = RssiFilter::RSSI_CEIL - RssiFilter::RSSI_FLOOR;
        int prevX = -1;
        int prevY = -1;
        for (int i = 0; i < n; i++) {
            int v = f.historyAt(i);
            if (v < RssiFilter::RSSI_FLOOR) v = RssiFilter::RSSI_FLOOR;
            if (v > RssiFilter::RSSI_CEIL) v = RssiFilter::RSSI_CEIL;
            int x = l.padX + (i * (l.width - 1)) / (RssiFilter::HISTORY_LEN - 1);
            int y = l.graphY + l.graphH - 1 - ((v - RssiFilter::RSSI_FLOOR) * (l.graphH - 1)) / span;
            if (prevX >= 0) tft.drawLine(prevX, prevY, x, y, bruceConfig.priColor);
            prevX = x;
            prevY = y;
        }
    }

    tft.fillRect(l.padX, l.footerY, l.width, 10, bruceConfig.bgColor);
    tft.setTextSize(FP);
    if (noSignalHint) {
        tft.setTextColor(TFT_ORANGE, bruceConfig.bgColor);
        tft.drawString("No frames: 5GHz / asleep / isolated?", l.padX, l.footerY);
    } else {
        tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
        tft.drawString(soundOn ? "SEL snd:on  ESC exit" : "SEL snd:off ESC exit", l.padX, l.footerY);
    }
    (void)nowMs;
}

void updateLed(bool enabled, bool lost, int proximity) {
#ifdef HAS_RGB_LED
    if (!enabled || bruceConfig.ledEffect != LED_EFFECT_SOLID) return;
    if (lost) {
        setLedColor(CRGB(40, 0, 0));
        return;
    }
    uint8_t g = (uint8_t)(proximity * 255 / 100);
    uint8_t r = (uint8_t)((100 - proximity) * 255 / 100);
    setLedColor(CRGB(r, g, 0));
#else
    (void)enabled;
    (void)lost;
    (void)proximity;
#endif
}

void restoreLed() {
#ifdef HAS_RGB_LED
    ledSetup();
#endif
}

using PollFn = bool (*)(void *ctx, uint32_t nowMs);

void runTrackerLoop(
    const String &title, const String &addr, const char *sourceTag, PollFn poll, void *ctx
) {
    Layout l = makeLayout();
    tft.fillScreen(bruceConfig.bgColor);
    drawStatic(l, title, addr, sourceTag);

    RssiFilter filter;
    accReset();
    bool soundOn = true;
    uint32_t startMs = millis();
    uint32_t lastUi = 0;
    uint32_t nextClick = 0;

    while (true) {
        uint32_t now = millis();

        if (check(EscPress)) break;
        if (check(SelPress)) soundOn = !soundOn;

        if (poll && !poll(ctx, now)) break;

        if (now - lastUi >= UI_PERIOD_MS) {
            lastUi = now;
            int avg = 0;
            int mx = 0;
            if (accDrain(avg, mx)) filter.feed(avg, mx, now);
            filter.tick();
            bool lost = filter.isLost(now);
            bool hint = !filter.hasSignal() && (now - startMs) > NO_SIGNAL_HINT_MS;
            drawDynamic(l, filter, lost, soundOn, hint, now);
            updateLed(true, lost, filter.proximity());
        }

        if (soundOn && filter.hasSignal() && !filter.isLost(now) && now >= nextClick) {
            _tone(filter.clickFreqHz(), 12);
            nextClick = millis() + filter.clickIntervalMs();
        }

        vTaskDelay(10 / portTICK_PERIOD_MS);
    }

    restoreLed();
}

class TrackCallbacks : public NimBLEScanCallbacks {
public:
    String target;

    void onResult(const NimBLEAdvertisedDevice *dev) override {
        if (!dev) return;
        String a = lowerCopy(String(dev->getAddress().toString().c_str()));
        if (a == target) accPush(dev->getRSSI());
    }
};

TrackCallbacks g_trackCallbacks;

bool bleWasUp() {
    return BLEConnected || (NimBLEDevice::getServer() != nullptr);
}

}

void rssiTrackBle(const String &name, const String &address) {
    bool reuse = pBLEScan != nullptr;
    bool wasUp = bleWasUp();

    if (!reuse && (!ble_scan_setup() || pBLEScan == nullptr)) {
        displayError("Failed to init BLE scan", true);
        return;
    }

    g_trackCallbacks.target = lowerCopy(address);
    pBLEScan->setScanCallbacks(&g_trackCallbacks, true);
    pBLEScan->setActiveScan(false);
    pBLEScan->setInterval(45);
    pBLEScan->setWindow(45);
    pBLEScan->clearResults();

    if (!pBLEScan->start(0, false, true)) {
        displayError("BLE scan start failed", true);
        if (!reuse && !wasUp) stopBLEStack();
        return;
    }

    String title = name.isEmpty() || name == "<no name>" ? String("BLE device") : name;
    runTrackerLoop(title, address, "BLE", nullptr, nullptr);

    if (pBLEScan) {
        pBLEScan->stop();
        pBLEScan->clearResults();
    }
    if (!reuse && !wasUp) stopBLEStack();
}

#if !defined(LITE_VERSION)

namespace {

uint8_t g_wifiTargetMac[6] = {0};

struct WifiCtx {
    struct netif *iface;
    ip4_addr_t targetIp;
    uint32_t lastProbe;
};

bool parseMac(const String &s, uint8_t out[6]) {
    unsigned int b[6];
    if (sscanf(s.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

void wifiRxCb(void *buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_DATA && type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    if (!pkt || pkt->rx_ctrl.sig_len < 16) return;
    if (memcmp(pkt->payload + 10, g_wifiTargetMac, 6) != 0) return;
    accPush(pkt->rx_ctrl.rssi);
}

bool wifiPoll(void *ctx, uint32_t nowMs) {
    WifiCtx *c = (WifiCtx *)ctx;
    if (!WiFi.isConnected()) {
        displayError("WiFi disconnected", true);
        return false;
    }
    if (nowMs - c->lastProbe >= ARP_PROBE_PERIOD_MS) {
        c->lastProbe = nowMs;
        LOCK_TCPIP_CORE();
        etharp_request(c->iface, &c->targetIp);
        UNLOCK_TCPIP_CORE();
    }
    return true;
}

}

void rssiTrackWifi(const String &name, const String &mac, const IPAddress &ip) {
    if (!WiFi.isConnected()) {
        displayError("Connect to WiFi first", true);
        return;
    }
    if (!parseMac(mac, g_wifiTargetMac)) {
        displayError("Bad MAC address", true);
        return;
    }

    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == nullptr) {
        displayError("No WiFi netif", true);
        return;
    }
    struct netif *iface = (struct netif *)esp_netif_get_netif_impl(netif);
    if (iface == nullptr) {
        displayError("No lwIP netif", true);
        return;
    }

    WifiCtx ctx;
    ctx.iface = iface;
    ctx.targetIp.addr = (uint32_t)ip;
    ctx.lastProbe = 0;

    esp_ping_handle_t ping = nullptr;
    esp_ping_config_t pingCfg = ESP_PING_DEFAULT_CONFIG();
    pingCfg.target_addr.type = IPADDR_TYPE_V4;
    pingCfg.target_addr.u_addr.ip4.addr = ctx.targetIp.addr;
    pingCfg.count = ESP_PING_COUNT_INFINITE;
    pingCfg.interval_ms = 250;
    pingCfg.timeout_ms = 200;
    pingCfg.task_stack_size = 3072;
    if (esp_ping_new_session(&pingCfg, nullptr, &ping) == ESP_OK) esp_ping_start(ping);
    else ping = nullptr;

    wifi_promiscuous_filter_t filt = {};
    filt.filter_mask = WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_MGMT;
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(wifiRxCb);
    esp_wifi_set_promiscuous(true);

    String title = name.isEmpty() ? ip.toString() : name;
    runTrackerLoop(title, mac + "  " + ip.toString(), "WiFi", wifiPoll, &ctx);

    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    if (ping) {
        esp_ping_stop(ping);
        esp_ping_delete_session(ping);
    }
}

#endif
