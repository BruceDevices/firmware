#include "rf_library.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/type_convertion.h"
#include "rf_send.h"
#include "rf_utils.h"
#include <globals.h>

static FS *selectedFS = NULL;

static void show_signal_info(const String &filepath) {
    RfCodes data;
    if (!readSubFile(selectedFS, filepath, data)) return;

    drawMainBorderWithTitle("Signal Info");
    tft.setTextSize(FP);
    tft.setCursor(10, BORDER_PAD_Y + 4);

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.println("File: " + filepath.substring(filepath.lastIndexOf("/") + 1));
    tft.println("Freq: " + String(data.frequency) + " Hz");
    if (data.protocol != "") tft.println("Protocol: " + data.protocol);
    if (data.preset != "") tft.println("Preset: " + data.preset);
    if (data.key > 0) {
        char hex[64];
        decimalToHexString(data.key, hex);
        tft.println("Key: " + String(hex));
    }
    if (data.Bit > 0) tft.println("Bit: " + String(data.Bit));
    if (data.te > 0) tft.println("TE: " + String(data.te) + " us");
    if (data.mf_name != "Unknown" && data.mf_name != "") tft.println("MFG: " + data.mf_name);
    if (data.btn > 0) tft.println("Btn: " + String(data.btn));
    if (data.cnt > 0) tft.println("Cnt: " + String(data.cnt));

    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.println("");
    tft.println("[OK] Replay  [ESC] Back");

    while (true) {
        if (check(SelPress)) {
            displayTextLine("Sending..");
            // txSubFile() replays every code parsed by readSubFile() (the Key /
            // RAW_Data lines live in its shared lists, not in `data`).
            if (txSubFile(data)) displaySuccess("Sent!", true);
            else displayError("Send failed", true);
            return;
        }
        if (check(EscPress)) return;
        delay(50);
    }
}

void rf_signal_library() {
    if (!getFsStorage(selectedFS)) {
        displayError("No storage available", true);
        return;
    }

    String startPath = "/BruceRF";
    if (!selectedFS->exists(startPath)) {
        selectedFS->mkdir(startPath);
    }

    options = {};
    if (setupSdCard()) options.push_back({"SD Card", [&]() { selectedFS = &SD; }});
    options.push_back({"LittleFS",  [&]() { selectedFS = &LittleFS; }});
    loopOptions(options);

    if (selectedFS == NULL) return;

    while (true) {
        String filepath = loopSD(*selectedFS, true, "SUB", startPath);
        if (filepath == "" || check(EscPress)) return;

        int choice = 0;
        options = {
            {"View Info", [&]() { choice = 1; }},
            {"Replay",    [&]() { choice = 2; }},
            {"Delete",    [&]() { choice = 3; }},
            {"Back",      [&]() { choice = 4; }},
        };
        loopOptions(options);

        if (check(EscPress) || choice == 4) continue;
        if (choice == 0) continue;

        if (choice == 1) {
            show_signal_info(filepath);
        } else if (choice == 2) {
            RfCodes data;
            if (readSubFile(selectedFS, filepath, data)) {
                displayTextLine("Sending..");
                if (txSubFile(data)) displaySuccess("Sent!", true);
                else displayError("Send failed", true);
            }
        } else if (choice == 3) {
            // left "NO" -> 0, center nullptr, right "YES" -> 1
            if (displayMessage("Delete this signal?", "NO", nullptr, "YES", bruceConfig.secColor) == 1) {
                if (deleteFromSd(*selectedFS, filepath)) {
                    displaySuccess("Deleted!", true);
                } else {
                    displayError("Delete failed", true);
                }
            }
        }
    }
}
