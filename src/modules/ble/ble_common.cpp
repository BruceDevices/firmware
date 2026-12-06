#include "ble_common.h"
#include <algorithm>
#include "core/mykeyboard.h"
#include "core/radio_mem.h"
#include "core/ram_profile.h"
#include "core/utils.h"
#include "core/wifi/wifi_common.h"
#include "esp_mac.h"
#include "modules/rssi/rssi_tracker.h"
#include "modules/badusb_ble/ducky_typer.h"
#if !defined(LITE_VERSION)
#include "BLE_Suite.h"
#endif

#define SERVICE_UUID "1bc68b2a-f3e3-11e9-81b4-2a2ae2dbcce4"
#define CHARACTERISTIC_RX_UUID "1bc68da0-f3e3-11e9-81b4-2a2ae2dbcce4"
#define CHARACTERISTIC_TX_UUID "1bc68efe-f3e3-11e9-81b4-2a2ae2dbcce4"

BLEScan *pBLEScan = nullptr;
int scanTime = SCANTIME;

bool bleNotifyRetry(NimBLECharacteristic *chr, const uint8_t *value, size_t length, uint8_t retries) {
    if (chr == nullptr) return false;
    if (chr->notify(value, length)) return true;
    for (uint8_t i = 0; i < retries; i++) {
        vTaskDelay(1);
        if (chr->notify(value, length)) return true;
    }
    return false;
}

bool bleNotifyRetry(NimBLECharacteristic *chr, uint8_t retries) {
    if (chr == nullptr) return false;
    if (chr->notify()) return true;
    for (uint8_t i = 0; i < retries; i++) {
        vTaskDelay(1);
        if (chr->notify()) return true;
    }
    return false;
}

#define ENDIAN_CHANGE_U16(x) ((((x) & 0xFF00) >> 8) + (((x) & 0xFF) << 8))

BLEServer *pServer = NULL;
BLEService *pService = NULL;
BLECharacteristic *pTxCharacteristic;
BLECharacteristic *pRxCharacteristic;
bool bleDataTransferEnabled = false;

bool deviceConnected = false;
bool oldDeviceConnected = false;

class MyServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer *pServer) { deviceConnected = true; };

    void onDisconnect(BLEServer *pServer) { deviceConnected = false; }
};

class MyCallbacks : public BLECharacteristicCallbacks {
    NimBLEAttValue data;
    void onWrite(NimBLECharacteristic *pCharacteristic) { data = pCharacteristic->getValue(); }
};

uint8_t sta_mac[6];
char strID[18];
char strAddl[200];

void ble_info(const String &name, const String &address, const String &signal) {
    drawMainBorder();
    tft.setTextColor(bruceConfig.priColor);
    int rowStep = LH * FP + 10;
    int row1Y = BORDER_PAD_Y + FM * LH + 4;
    tft.drawCentreString("-=Information=-", tftWidth / 2, BORDER_PAD_Y, SMOOTH_FONT);
    tft.drawString("Name: " + name, BORDER_PAD_X, row1Y);
    tft.drawString("Adresse: " + address, BORDER_PAD_X, row1Y + rowStep);
    tft.drawString("Signal: " + String(signal) + " dBm", BORDER_PAD_X, row1Y + 2 * rowStep);
    tft.drawCentreString(
        "   Press " + String(BTN_ALIAS) + " to go back", tftWidth / 2, tftHeight - BORDER_PAD_X - LH * FP, 1
    );

    delay(300);
    // Wait for SEL/ESC to go back
    while (!check(SelPress) && !check(EscPress)) { yield(); }
}

// Short human label for a device that doesn't advertise a name, derived from the manufacturer data.
// out is "" when there is no manufacturer data at all.
static void bleHintLabel(const std::string &md, char *out, size_t outLen) {
    out[0] = '\0';
    if (md.size() < 2) return;
    uint16_t id = (uint8_t)md[0] | ((uint16_t)(uint8_t)md[1] << 8);

    const char *label = nullptr;
    switch (id) {
        case 0x004C: { // Apple: first payload byte is the Continuity message type
            label = "Apple";
            if (md.size() >= 3) {
                switch ((uint8_t)md[2]) {
                    case 0x02: label = "iBeacon"; break;
                    case 0x07: label = "Apple AirPods"; break;
                    case 0x0C: label = "Apple Handoff"; break;
                    case 0x0F: label = "Apple Action"; break;
                    case 0x10: label = "Apple Nearby"; break;
                    case 0x12: label = "Apple FindMy"; break;
                    default: break;
                }
            }
            break;
        }
        case 0x0006: label = "Microsoft"; break;
        case 0x0075: label = "Samsung"; break;
        case 0x00E0: label = "Google"; break;
        case 0x0087: label = "Garmin"; break;
        case 0x012D: label = "Sony"; break;
        case 0x009E: label = "Bose"; break;
        case 0x0171: label = "Amazon"; break;
        case 0x027D: label = "Huawei"; break;
        case 0x0059: label = "Nordic"; break;
        case 0x038F: label = "Xiaomi"; break;
        case 0x0157: label = "Huami"; break;
        case 0x02E5: label = "Espressif"; break;
        case 0x0499: label = "Ruuvi"; break;
        case 0x01DA: label = "Logitech"; break;
        case 0x01AB: label = "Meta"; break;
        case 0x00C4: label = "LG"; break;
        case 0x006B: label = "Polar"; break;
        case 0x0067: label = "GN Jabra"; break;
        default: break;
    }
    if (label) strlcpy(out, label, outLen);
    else snprintf(out, outLen, "Mfr %04X", id);
}

// One device seen during a scan. Fixed-size and allocation-free, so the scan callback never has to
// touch the heap and the whole list is one small block that is released as soon as the scan UI closes.
struct BleSeen {
    NimBLEAddress addr;
    char name[24];
    char hint[20];
    int8_t rssi;

    explicit BleSeen(const NimBLEAddress &a) : addr(a), rssi(-127) {
        name[0] = '\0';
        hint[0] = '\0';
    }
};

// Collects every advertisement (and scan response) into a BleSeen list, merging by address so a
// name that only arrives in the scan response still ends up on the device it belongs to.
class ScanCollector : public NimBLEScanCallbacks {
public:
    std::vector<BleSeen> *list = nullptr;
    size_t maxItems = 0;
    volatile uint16_t count = 0;
    volatile bool active = false;

    void begin(std::vector<BleSeen> *l, size_t maxN) {
        list = l;
        maxItems = maxN;
        count = 0;
        active = true;
    }
    void end() { active = false; }

    void onResult(const NimBLEAdvertisedDevice *dev) override {
        if (!active || !list || !dev) return;

        const NimBLEAddress a = dev->getAddress();
        BleSeen *e = nullptr;
        for (auto &s : *list) {
            if (s.addr == a) {
                e = &s;
                break;
            }
        }
        if (!e) {
            if (list->size() >= maxItems) return; // capacity is reserved up front
            list->emplace_back(a);
            e = &list->back();
            count = (uint16_t)list->size();
        }

        int rssi = dev->getRSSI();
        if (rssi > 0) rssi = 0;
        if (rssi < -127) rssi = -127;
        e->rssi = (int8_t)rssi;

        std::string n = dev->getName();
        if (!n.empty()) strlcpy(e->name, n.c_str(), sizeof(e->name));

        if (e->hint[0] == '\0') bleHintLabel(dev->getManufacturerData(), e->hint, sizeof(e->hint));
    }
};

static ScanCollector g_collector;

// Row text in the device list: real name, else "<vendor/type> <last bytes of MAC>", else the MAC.
static String bleSeenTitle(const BleSeen &d) {
    if (d.name[0]) return String(d.name);
    String addr = d.addr.toString().c_str();
    if (d.hint[0]) return String(d.hint) + " " + addr.substring(addr.length() - 5);
    return addr;
}

class AdvertisedDeviceCallbacks : public NimBLEScanCallbacks {};

static AdvertisedDeviceCallbacks g_scanCallbacks;

static bool is_ble_inited = false;
// True while the BLE scan left the stack up on purpose so the next scan can reuse it
// instead of allocating the controller again (which needs a big contiguous DMA block).
static bool g_scanHoldsStack = false;

void stopBLEStack(bool clearAll) {
    if (pBLEScan) {
        pBLEScan->stop();
        pBLEScan->clearResults();
        pBLEScan = nullptr;
    }

    if (is_ble_inited) {
#if !defined(LITE_VERSION)
        if (BLEStateManager::isBLEActive() || BLEStateManager::getActiveClientCount() > 0) {
            BLEStateManager::deinitBLE(true);
        } else
#endif
            if (BLEDevice::getScan() != nullptr || BLEDevice::getAdvertising() != nullptr ||
                BLEDevice::getServer() != nullptr || BLEConnected) {
            BLEDevice::deinit(clearAll);
        }
    }

    pServer = nullptr;
    pService = nullptr;
    pTxCharacteristic = nullptr;
    pRxCharacteristic = nullptr;
    deviceConnected = false;
    oldDeviceConnected = false;
    bleDataTransferEnabled = false;
    is_ble_inited = false;
    g_scanHoldsStack = false;
    BLEConnected = false;
#if !defined(LITE_VERSION)
    if (hid_ble) {
        delete hid_ble;
        hid_ble = nullptr;
    }
#endif
}

// Frees the stack kept alive by a finished BLE scan. Other radio users call this (via radio_mem.h)
// when they need the memory back. Returns true if something was released.
bool bleReleaseIdleScanStack() {
    if (!g_scanHoldsStack) return false;
    stopBLEStack(true);
    return true;
}

bool ble_scan_setup() {
    if (FORCE_RADIO_TEARDOWN_ON_SWITCH) {
        if (WiFi.getMode() != WIFI_MODE_NULL || wifiConnected) {
            wifiDisconnect();
            delay(200);
        }

        stopBLEStack();
        delay(100);
    }

    RAM_LOG("ble-scan pre-init");

    // Skip the DMA check when the stack is already up (kept from the previous scan)
    if (!is_ble_inited && !radioHasMemForBle()) {
        displayError("Low RAM: free WiFi/SD first", true);
        returnToMenu = true;
        return false;
    }

    BLEDevice::init("");
    is_ble_inited = true;

    RAM_LOG("ble-scan post-init");
    pBLEScan = BLEDevice::getScan();
    if (!pBLEScan) {
        displayError("Failed to get scan object", true);
        return false;
    }

    pBLEScan->setScanCallbacks(&g_scanCallbacks);
    pBLEScan->setActiveScan(true);
    pBLEScan->setInterval(SCAN_INT);
    pBLEScan->setWindow(SCAN_WINDOW);
    pBLEScan->setDuplicateFilter(false);

    esp_read_mac(sta_mac, ESP_MAC_BT);

    sprintf(
        strID,
        "%02X:%02X:%02X:%02X:%02X:%02X",
        sta_mac[0],
        sta_mac[1],
        sta_mac[2],
        sta_mac[3],
        sta_mac[4],
        sta_mac[5]
    );
    vTaskDelay(100 / portTICK_PERIOD_MS);
    return true;
}

// Action menu for a scanned device (regular list, so both actions are visible)
static void bleDeviceMenu(const BleSeen &d) {
    String title = bleSeenTitle(d);
    String addr = d.addr.toString().c_str();
    String name = d.name[0] ? String(d.name) : (d.hint[0] ? String(d.hint) : String("<no name>"));
    String rssi = String((int)d.rssi);

    std::vector<Option> deviceOptions;
    deviceOptions.reserve(3);
    // Greyed-out header row with device name and signal
    deviceOptions.emplace_back(title + "  " + rssi + "dBm", []() {}, false, nullptr, nullptr, false, false);
    deviceOptions.emplace_back("Track signal", [name, addr]() { rssiTrackBle(name, addr); });
    deviceOptions.emplace_back("Info", [name, addr, rssi]() { ble_info(name, addr, rssi); });

    loopOptions(deviceOptions, MENU_TYPE_REGULAR, title.c_str(), 1);
}

void ble_scan() {
    displayTextLine("Scanning..");

    bool bleWasActiveBefore = BLEConnected || (BLEDevice::getServer() != nullptr);
#if !defined(LITE_VERSION)
    bleWasActiveBefore =
        bleWasActiveBefore || BLEStateManager::isBLEActive() || BLEStateManager::getActiveClientCount() > 0;
#endif

    // Stop the stack on failure; on a normal exit it stays up for the next scan
    auto releaseStack = [&]() {
        if (bleWasActiveBefore) return;
#if !defined(LITE_VERSION)
        if (!BLEStateManager::isBLEActive()) stopBLEStack(true);
#else
        stopBLEStack(true);
#endif
    };
    // Keep the stack up after a normal exit; bleReleaseIdleScanStack() frees it when RAM is needed
    auto keepStack = [&]() {
        if (bleWasActiveBefore) return;
        g_scanHoldsStack = is_ble_inited;
    };

    // the error is already shown by ble_scan_setup()
    if (!ble_scan_setup() || pBLEScan == nullptr) {
        releaseStack();
        return;
    }

    // Allocate the list after the controller is up
    std::vector<BleSeen> seen;
    seen.reserve(MAX_DISPLAY_DEVICES);
    g_collector.begin(&seen, MAX_DISPLAY_DEVICES);

    pBLEScan->setScanCallbacks(&g_collector, true); // true: also get scan responses (device names)
    pBLEScan->setActiveScan(true);
    pBLEScan->setInterval(SCAN_INT);
    pBLEScan->setWindow(SCAN_WINDOW);
    pBLEScan->setDuplicateFilter(false);
    pBLEScan->clearResults();

    if (!pBLEScan->start(scanTime * 1000, false, true)) {
        g_collector.end();
        displayError("BLE scan start failed", true);
        releaseStack();
        return;
    }

    uint32_t startMs = millis();
    uint32_t lastShown = 0;
    uint16_t shownCount = 0xFFFF;
    while (pBLEScan->isScanning() && millis() - startMs < (uint32_t)scanTime * 1000 + 1500) {
        if (check(EscPress)) break; // keep what was found
        if (millis() - lastShown > 250 && g_collector.count != shownCount) {
            shownCount = g_collector.count;
            lastShown = millis();
            displayTextLine("Scanning.. " + String(shownCount) + " found");
        }
        delay(30);
    }
    pBLEScan->stop();
    // Let pending scan responses and in-flight callbacks finish
    delay(150);
    g_collector.end();
    delay(30);
    pBLEScan->clearResults();

    if (seen.empty()) {
        displayError("No devices found");
        delay(1000);
        keepStack();
        return;
    }

    // Strongest signal first
    std::sort(seen.begin(), seen.end(), [](const BleSeen &a, const BleSeen &b) { return a.rssi > b.rssi; });

    std::vector<Option> list;
    list.reserve(seen.size() + 2);
    for (size_t i = 0; i < seen.size(); i++) {
        list.emplace_back(bleSeenTitle(seen[i]), [&seen, i]() { bleDeviceMenu(seen[i]); });
    }
    if (seen.size() >= MAX_DISPLAY_DEVICES) list.emplace_back("... list is full", []() {});
    list.emplace_back("Main Menu", backToMenu);

    // Stay in the list after Track / Info
    returnToMenu = false;
    int selected = 0;
    while (true) {
        int r = loopOptions(list, MENU_TYPE_REGULAR, "", selected);
        if (r < 0 || returnToMenu) break; // ESC or "Main Menu"
        selected = r;
    }

    // Free the lists before stopping the stack
    std::vector<Option>().swap(list);
    std::vector<BleSeen>().swap(seen);
    keepStack();
}

bool initBLEServer() {
    uint64_t chipid = ESP.getEfuseMac();
    String blename = "Bruce-" + String((uint8_t)(chipid >> 32), HEX);

    if (!is_ble_inited) {
        BLEDevice::init(blename.c_str());
        is_ble_inited = true;
    }

    pServer = BLEDevice::createServer();
    if (!pServer) {
        displayError("Failed to create BLE server");
        return false;
    }

    pServer->setCallbacks(new MyServerCallbacks());
    pService = pServer->createService(SERVICE_UUID);
    if (!pService) {
        displayError("Failed to create BLE service");
        return false;
    }

    pTxCharacteristic = pService->createCharacteristic(CHARACTERISTIC_RX_UUID, NIMBLE_PROPERTY::NOTIFY);
    if (!pTxCharacteristic) {
        displayError("Failed to create TX characteristic");
        return false;
    }

    pTxCharacteristic->addDescriptor(new NimBLE2904());
    pRxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_TX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
    );
    if (!pRxCharacteristic) {
        displayError("Failed to create RX characteristic");
        return false;
    }
    pRxCharacteristic->setCallbacks(new MyCallbacks());

    return true;
}

void disPlayBLESend() {
    uint8_t senddata[2] = {0};
    tft.fillScreen(bruceConfig.bgColor);
    drawMainBorder();
    tft.setTextSize(FP);
    int contentY = STATUS_BAR_HEIGHT - 4;
    int contentH = tftHeight - contentY - 10;
    int textX = BORDER_PAD_X + 2;
    int rowStep = FM * LH + 9;
    int row1Y = contentY + FM * LH + 8;

    if (!pServer) {
        if (!initBLEServer()) {
            displayError("Failed to init BLE server");
            return;
        }
    }

    pServer->getAdvertising()->start();

    uint64_t chipid = ESP.getEfuseMac();
    String blename = "Bruce-" + String((uint8_t)(chipid >> 32), HEX);

    BLEConnected = true;

    bool wasConnected = false;
    bool first_run = true;
    while (!check(EscPress)) {
        if (deviceConnected) {
            if (!wasConnected) {
                tft.fillRect(BORDER_PAD_X, contentY, tftWidth - 2 * BORDER_PAD_X, contentH, TFT_BLACK);
                drawBLE_beacon(180, contentY + 2, TFT_BLUE);
                tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
                tft.setTextSize(FM);
                tft.setCursor(textX, row1Y);
                tft.printf("BLE Send\n");
                tft.setTextSize(FM);
            }
            tft.fillRect(BORDER_PAD_X, row1Y + 2 * rowStep, tftWidth - 2 * BORDER_PAD_X, LH * FM + 12, TFT_BLACK);
            tft.setCursor(textX, row1Y + 2 * rowStep);
            if (senddata[0] % 4 == 0) {
                tft.printf("0x%02X>    ", senddata[0]);
            } else if (senddata[0] % 4 == 1) {
                tft.printf("0x%02X>>   ", senddata[0]);
            } else if (senddata[0] % 4 == 2) {
                tft.printf("0x%02X >>  ", senddata[0]);
            } else if (senddata[0] % 4 == 3) {
                tft.printf("0x%02X  >  ", senddata[0]);
            }

            senddata[1]++;
            if (senddata[1] > 3) {
                senddata[1] = 0;
                senddata[0]++;
                pTxCharacteristic->setValue(senddata, 1);
                pTxCharacteristic->notify();
            }
            wasConnected = true;
        } else {
            if (wasConnected or first_run) {
                first_run = false;
                tft.fillRect(BORDER_PAD_X, contentY, tftWidth - 2 * BORDER_PAD_X, contentH, TFT_BLACK);
                tft.setTextSize(FM);
                tft.setCursor(textX, row1Y);
                tft.setTextColor(TFT_RED);
                tft.printf("BLE disconnect\n");
                tft.setCursor(textX, row1Y + rowStep);
                tft.setTextColor(tft.color565(18, 150, 219));

                tft.printf(String("Name:" + blename + "\n").c_str());
                tft.setCursor(textX, row1Y + 2 * rowStep);
                tft.printf("UUID:1bc68b2a\n");
                drawBLE_beacon(180, 40, TFT_DARKGREY);
            }
            wasConnected = false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    tft.setTextColor(TFT_WHITE);
    pServer->getAdvertising()->stop();
    BLEConnected = false;
}

void ble_test() {
    printf("ble test\n");

    if (!is_ble_inited) {
        printf("Init ble server\n");
        if (!initBLEServer()) {
            displayError("Failed to init BLE server");
            return;
        }
        delay(100);
    }

    disPlayBLESend();

    if (pServer) { pServer->getAdvertising()->stop(); }
    stopBLEStack();

    printf("Quit ble test\n");
}
