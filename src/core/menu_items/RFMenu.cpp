#include "RFMenu.h"
#include "core/display.h"
#include "core/settings.h"
#include "core/utils.h"
#include "modules/rf/record.h"
#include "modules/rf/rf_bruteforce.h"
#include "modules/rf/rf_jammer.h"
#include "modules/rf/rf_library.h"
#include "modules/rf/rf_listen.h"
#include "modules/rf/rf_rangetest.h"
#include "modules/rf/rf_rolljam.h"
#include "modules/rf/rf_scan.h"
#include "modules/rf/rf_scanner.h"
#include "modules/rf/rf_send.h"
#include "modules/rf/rf_spectrum.h"
#include "modules/rf/rf_utils.h"
#include "modules/rf/rf_variator.h"
#include "modules/rf/rf_waterfall.h"
#include "modules/rf/rf_protopirate.h"

void RFMenu::optionsMenu() {
    options = {
        {"Scan/copy",       [=]() { RFScan(); }       },
#if !defined(LITE_VERSION)
        {"ProtoPirate",     rf_protopirate            },
        {"Record RAW",      rf_raw_record             }, // Pablo-Ortiz-Lopez
        {"Custom SubGhz",   sendCustomRF              },
#endif
        {"Spectrum",        rf_spectrum               },
#if !defined(LITE_VERSION)
        {"RSSI Spectrum",   rf_CC1101_rssi            }, // @Pirata
        {"SquareWave Spec", rf_SquareWave             }, // @Pirata
        {"Spectogram",      rf_waterfall              }, // dev_eclipse
#if defined(RF_LISTEN_H)
        {"Listen",          rf_listen                 }, // dev_eclipse
#endif
        {"Bruteforce",      rf_bruteforce             }, // dev_eclipse
        {"Jammer",          [=]() { RFJammer(true); } },
        {"RollJam",         rf_rolljam            },
#endif
        {"Signal Library",  rf_signal_library     },
        {"Range Test",      rf_range_test         },
        {"Replay Variator", rf_replay_variator    },
        {"Freq Scanner",    rf_freq_scanner       },
        {"Config",          [this]() { configMenu(); }},
    };
    addOptionToMainMenu();

    delay(200);
    String txt = "Radio Frequency";
    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) txt += " (CC1101)"; // Indicates if CC1101 is connected
    else txt += " Tx: " + String(bruceConfigPins.rfTx) + " Rx: " + String(bruceConfigPins.rfRx);

    loopOptions(options, MENU_TYPE_SUBMENU, txt.c_str());
}

void showAntennaInfo();

void RFMenu::configMenu() {
    options = {
        {"RF TX Pin", lambdaHelper(gsetRfTxPin, true)},
        {"RF RX Pin", lambdaHelper(gsetRfRxPin, true)},
        {"RF Module", setRFModuleMenu},
        {"RF Frequency", setRFFreqMenu},
        {"Antenna Info", showAntennaInfo},
        {"Back", [this]() { optionsMenu(); }},
    };

    loopOptions(options, MENU_TYPE_SUBMENU, "RF Config");
}

void showAntennaInfo() {
    drawMainBorderWithTitle("Antenna Status");
    tft.setTextSize(FP);
    int y = BORDER_PAD_Y + FM * LH + 4;
    int lineH = tft.fontHeight(1) + 2;

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setCursor(10, y);
    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) tft.printf("Module: CC1101 (SPI)");
    else tft.printf("Module: GPIO Tx:%d Rx:%d", bruceConfigPins.rfTx, bruceConfigPins.rfRx);
    y += lineH;

    tft.setCursor(10, y);
    tft.printf("RF Freq: %.2f MHz", bruceConfigPins.rfFreq);
    y += lineH;

#if defined(T_EMBED) || defined(T_EMBED_1101)
    // setMHZ() drives the antenna switch from the configured frequency:
    // SW1:1 SW0:0 -> 315 MHz, SW1:1 SW0:1 -> 434 MHz, SW1:0 SW0:1 -> 868/915 MHz.
    // The pins are outputs, so report the selected band/path instead of reading them.
    float freq = bruceConfigPins.rfFreq;
    const char *band = "Out of band";
    const char *path = "-";
    if (freq <= 350) {
        band = "315 MHz";
        path = "SW1:1 SW0:0";
    } else if (freq > 350 && freq < 468) {
        band = "434 MHz";
        path = "SW1:1 SW0:1";
    } else if (freq > 778) {
        band = "868/915 MHz";
        path = "SW1:0 SW0:1";
    }
    tft.setCursor(10, y);
    tft.printf("Active Band: %s", band);
    y += lineH;
    tft.setCursor(10, y);
    tft.printf("Path: %s", path);
    y += lineH;
#else
    tft.setCursor(10, y);
    tft.printf("Antenna switching not available");
#endif

    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.setCursor(10, y + 10);
    tft.print("[ESC] Back");
    while (!check(EscPress)) delay(50);
}

void RFMenu::drawIcon(float scale) {
    clearIconArea();
    int radius = scale * 7;
    int deltaRadius = scale * 10;
    int triangleSize = scale * 30;

    if (triangleSize % 2 != 0) triangleSize++;

    // Body
    tft.fillCircle(iconCenterX, iconCenterY - radius, radius, bruceConfig.priColor);
    tft.fillTriangle(
        iconCenterX,
        iconCenterY,
        iconCenterX - triangleSize / 2,
        iconCenterY + triangleSize,
        iconCenterX + triangleSize / 2,
        iconCenterY + triangleSize,
        bruceConfig.priColor
    );

    // Left Arcs
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius,
        2 * radius,
        40,
        140,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius + deltaRadius,
        2 * radius + deltaRadius,
        40,
        140,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius + 2 * deltaRadius,
        2 * radius + 2 * deltaRadius,
        40,
        140,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );

    // Right Arcs
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius,
        2 * radius,
        220,
        320,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius + deltaRadius,
        2 * radius + deltaRadius,
        220,
        320,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
    tft.drawArc(
        iconCenterX,
        iconCenterY - radius,
        2.5 * radius + 2 * deltaRadius,
        2 * radius + 2 * deltaRadius,
        220,
        320,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
}
