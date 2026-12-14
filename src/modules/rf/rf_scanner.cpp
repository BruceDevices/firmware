#include "rf_scanner.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/settings.h"
#include "rf_utils.h"
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <globals.h>

#define SCAN_DWELL_MS 50
#define SCAN_RSSI_FLOOR -80

static File scanLogFile;

static void close_scan_log() {
    if (scanLogFile) {
        scanLogFile.println("--- Scan End ---");
        scanLogFile.close();
    }
}

void rf_freq_scanner() {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) {
        displayError("Scanner needs CC1101!", true);
        return;
    }

    FS *scanFs = NULL;
    if (!getFsStorage(scanFs)) {
        displayError("No storage for logs", true);
        return;
    }

    String logPath = "/BruceRF/scans";
    if (!scanFs->exists(logPath)) scanFs->mkdir(logPath);

    char logName[64];
    snprintf(logName, sizeof(logName), "scan_%lu.csv", millis());

    scanLogFile = scanFs->open(String(logPath) + "/" + String(logName), FILE_WRITE, true);
    if (!scanLogFile) {
        displayError("Can't create log", true);
        return;
    }
    scanLogFile.println("Freq (MHz),RSSI (dBm),Timestamp");

    if (!initRfModule("rx", subghz_frequency_list[0])) {
        close_scan_log();
        displayError("CC1101 init failed", true);
        return;
    }
    ELECHOUSE_cc1101.setRxBW(256);

    bool running = true;
    int rangeIdx = 0;
    int listIdx = range_limits[rangeIdx][0];
    bool paused = false;
    unsigned long scanCount = 0;
    unsigned long startTime = millis();

    while (running) {
        if (check(EscPress)) {
            running = false;
            break;
        }
        if (check(SelPress)) {
            paused = !paused;
            delay(200);
        }

        if (paused) {
            drawMainBorderWithTitle("Freq Scanner [PAUSED]");
            tft.setTextSize(FP);
            tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
            tft.setCursor(10, BORDER_PAD_Y + 40);
            tft.print("[OK] Resume");
            delay(100);
            continue;
        }

        float freq = subghz_frequency_list[listIdx];
        setMHZ(freq);
        tft.drawPixel(0, 0, 0);
        delayMicroseconds(100);

        int rssi = ELECHOUSE_cc1101.getRssi();

        if (rssi > SCAN_RSSI_FLOOR) {
            unsigned long now = millis() - startTime;
            scanLogFile.printf("%.3f,%d,%lu\n", freq, rssi, now);

            drawMainBorderWithTitle("Freq Scanner");
            tft.setTextSize(FP);
            int y = BORDER_PAD_Y + FM * LH + 4;
            int lineH = tft.fontHeight(1) + 2;
            uint16_t accent = getComplementaryColor2(bruceConfig.priColor);

            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Range: %s", subghz_frequency_ranges[rangeIdx]);
            y += lineH;

            tft.setTextColor(accent, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Active: %.3f MHz", freq);
            y += lineH;

            int barWidth = tftWidth - 40;
            int barH = 16;
            int rssiBar = constrain(map(rssi, SCAN_RSSI_FLOOR, -20, 0, barWidth), 0, barWidth);
            tft.drawRect(20, y, barWidth, barH, bruceConfig.priColor);
            uint16_t barC = (rssi > -50) ? TFT_GREEN : (rssi > -65) ? TFT_YELLOW : TFT_RED;
            tft.fillRect(21, y + 1, rssiBar, barH - 2, barC);
            y += barH + 4;

            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("RSSI: %d dBm", rssi);
            y += lineH;

            tft.setCursor(10, y);
            tft.printf("Signals: %lu", ++scanCount);
            y += lineH;

            tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
            tft.setCursor(10, y);
            tft.printf("Log: %s", logName);
        }

        listIdx++;
        if (listIdx > range_limits[rangeIdx][1]) {
            listIdx = range_limits[rangeIdx][0];
            rangeIdx = (rangeIdx + 1) % 4;
            scanLogFile.println("--- Range Switch ---");
        }

        delay(SCAN_DWELL_MS);
    }

    close_scan_log();
    deinitRfModule();
    displaySuccess("Log saved", true);
    returnToMenu = true;
}
