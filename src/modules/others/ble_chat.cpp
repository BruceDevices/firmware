#include "ble_chat.h"

#include <NimBLEAdvertisedDevice.h>
#include <NimBLEDevice.h>
#include <NimBLEServer.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/radio_mem.h"

#define BLE_CHAT_PREFIX "bruise-chat:"
#define BLE_CHAT_MAX_TEXT 14 // advertisement name budget (31-byte legacy adv)
#define BLE_CHAT_MAX_MSGS 6

void ble_chat_app() {
    if (!radioHasMemForBle()) {
        displayError("Low RAM: free WiFi/SD first", true);
        return;
    }

    if (!NimBLEDevice::isInitialized()) {
        NimBLEDevice::init("bruise");
    } else if (NimBLEDevice::getAdvertising()) {
        NimBLEDevice::getAdvertising()->stop();
    }
    NimBLEServer *server = NimBLEDevice::createServer();
    NimBLEAdvertising *adv = server->getAdvertising();
    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->setActiveScan(true);
    scan->setInterval(100);
    scan->setWindow(99);

    std::vector<String> heard; // display lines, newest last
    std::vector<String> seen;  // dedupe keys addr|text
    String status = "Listening... (OK: send, Esc: exit)";

    auto setAdvName = [&](const String &name) {
        adv->stop();
        NimBLEAdvertisementData data;
        data.setFlags(BLE_HS_ADV_F_DISC_GEN);
        data.setName(name.c_str());
        adv->setAdvertisementData(data);
        adv->enableScanResponse(false);
        adv->start();
    };

    auto drawScreen = [&]() {
        tft.fillScreen(bruceConfig.bgColor);
        drawMainBorderWithTitle("BLE Chat");
        tft.setTextSize(FP);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        int y = BORDER_PAD_Y + FM * LH + 6;
        tft.setTextSize(FM);
        for (auto &line : heard) {
            tft.setCursor(12, y);
            tft.print(line.substring(0, 30));
            y += LH * FM + 3;
            if (y > tftHeight - BORDER_PAD_Y - LH * FM - 4) break;
        }
        tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.setCursor(12, tftHeight - BORDER_PAD_Y - LH * FP - 2);
        tft.print(status.substring(0, 40));
    };
    drawScreen();

    bool leave = false;
    while (!leave) {
        // Listen window (blocking scan, then results collected).
        // Kept short (1.5 s) so Esc stays responsive: holding Esc >=3 s in
        // menus triggers the board's deep-sleep gesture, >=5 s a restart.
        BLEScanResults results = scan->getResults(1500, false);
        int count = results.getCount();
        for (int i = 0; i < count; i++) {
            const NimBLEAdvertisedDevice *dev = results.getDevice(i);
            String name = dev->getName().c_str();
            if (name.indexOf(BLE_CHAT_PREFIX) != 0) continue;
            String text = name.substring(strlen(BLE_CHAT_PREFIX));
            String key = dev->getAddress().toString().c_str() + String("|") + text;
            bool dup = false;
            for (auto &k : seen)
                if (k == key) dup = true;
            if (dup) continue;
            seen.push_back(key);
            if (seen.size() > 32) seen.erase(seen.begin());
            String line = "<" + text + "> (" + String(dev->getRSSI()) + "dBm)";
            heard.push_back(line);
            if ((int)heard.size() > BLE_CHAT_MAX_MSGS) heard.erase(heard.begin());
        }
        scan->clearResults();
        drawScreen();

        // Idle window: poll keys so Esc/Send stay responsive between scans
        unsigned long idleStart = millis();
        while (millis() - idleStart < 1500 && !leave) {
            if (check(EscPress)) {
                leave = true;
                break;
            }
            if (check(SelPress)) {
                String text = keyboard("Message:", BLE_CHAT_MAX_TEXT);
                if (text != "\x1B") {
                    text.trim();
                    if (!text.isEmpty()) {
                        text = text.substring(0, BLE_CHAT_MAX_TEXT);
                        setAdvName(BLE_CHAT_PREFIX + text);
                        status = "Sending...";
                        drawScreen();
                        unsigned long advStart = millis();
                        while (millis() - advStart < 4000) {
                            if (check(EscPress)) {
                                leave = true;
                                break;
                            }
                            delay(50);
                        }
                        adv->stop();
                        if (!leave) {
                            heard.push_back("> " + text);
                            if ((int)heard.size() > BLE_CHAT_MAX_MSGS) heard.erase(heard.begin());
                            status = "Sent. Listening...";
                            drawScreen();
                        }
                    }
                }
            }
            delay(30);
        }
    }

    // Stop advertising/scanning only. Deliberately no NimBLEDevice::deinit():
    // tearing the stack down from the menu task races the NimBLE host task
    // (InstrFetchProhibited panic on exit). Leaving it initialized lets
    // other BLE features reuse it.
    adv->stop();
    scan->stop();
    tft.fillScreen(bruceConfig.bgColor);
}
