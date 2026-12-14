#include "rf_rangetest.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "rf_utils.h"
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <globals.h>

#define RANGE_TEST_INTERVAL_MS 200
#define MAX_RSSI_HISTORY 50

void rf_range_test() {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) {
        displayError("Range test needs CC1101!", true);
        return;
    }

    if (!initRfModule("rx", bruceConfigPins.rfFreq)) {
        displayError("CC1101 init failed", true);
        return;
    }

    ELECHOUSE_cc1101.setRxBW(256);

    int peakRssi = -140; // RSSI can legitimately go below -100 dBm
    int minRssi = 0;
    int avgRssi = 0;
    int rssiHistory[MAX_RSSI_HISTORY] = {0};
    int historyIdx = 0;
    int historyCount = 0;
    unsigned long startTime = millis();
    unsigned long lastDisplay = 0;
    bool running = true;

    while (running) {
        if (check(EscPress)) {
            running = false;
            break;
        }

        int rssi = ELECHOUSE_cc1101.getRssi();

        rssiHistory[historyIdx] = rssi;
        historyIdx = (historyIdx + 1) % MAX_RSSI_HISTORY;
        if (historyCount < MAX_RSSI_HISTORY) historyCount++;

        if (rssi > peakRssi) peakRssi = rssi;
        if (rssi < minRssi) minRssi = rssi;

        long sum = 0;
        for (int i = 0; i < historyCount; i++) sum += rssiHistory[i];
        avgRssi = sum / historyCount;

        unsigned long elapsed = millis() - startTime;

        if (millis() - lastDisplay > RANGE_TEST_INTERVAL_MS) {
            lastDisplay = millis();

            drawMainBorderWithTitle("RF Range Test");
            tft.setTextSize(FP);

            int y = BORDER_PAD_Y + FM * LH + 4;
            int lineH = tft.fontHeight(1) + 2;
            uint16_t accent = getComplementaryColor2(bruceConfig.priColor);

            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Freq: %.2f MHz", bruceConfigPins.rfFreq);
            y += lineH;

            tft.setTextColor(accent, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Current RSSI: %d dBm", rssi);
            y += lineH;

            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Peak: %d dBm", peakRssi);
            y += lineH;

            tft.setCursor(10, y);
            tft.printf("Min: %d dBm", minRssi);
            y += lineH;

            tft.setCursor(10, y);
            tft.printf("Avg: %d dBm", avgRssi);
            y += lineH;

            int barWidth = tftWidth - 40;
            int barY = y + 10;
            int barH = 20;
            int rssiBar = constrain(map(rssi, -100, -20, 0, barWidth), 0, barWidth);
            tft.drawRect(20, barY, barWidth, barH, bruceConfig.priColor);
            uint16_t barColor = (rssi > -50) ? TFT_GREEN : (rssi > -70) ? TFT_YELLOW : TFT_RED;
            tft.fillRect(21, barY + 1, rssiBar, barH - 2, barColor);

            y = barY + barH + 15;
            tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            unsigned long secs = elapsed / 1000;
            tft.printf("Time: %02lu:%02lu", secs / 60, secs % 60);

            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setCursor(10, tftHeight - BORDER_PAD_X - FP * LH - 2);
            tft.print("[ESC] Stop");

            if (peakRssi > -50) {
                tft.setTextColor(TFT_GREEN, bruceConfig.bgColor);
                tft.setCursor(barWidth + 10, barY - 2);
                tft.print("STRONG");
            } else if (peakRssi > -70) {
                tft.setTextColor(TFT_YELLOW, bruceConfig.bgColor);
                tft.setCursor(barWidth + 10, barY - 2);
                tft.print("MODERATE");
            } else {
                tft.setTextColor(TFT_RED, bruceConfig.bgColor);
                tft.setCursor(barWidth + 10, barY - 2);
                tft.print("WEAK");
            }
        }

        delay(20);
    }

    deinitRfModule();
    returnToMenu = true;
}
