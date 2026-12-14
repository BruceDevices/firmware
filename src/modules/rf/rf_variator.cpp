#include "rf_variator.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "rf_send.h"
#include "rf_utils.h"
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <globals.h>

static FS *variator_fs = NULL;
static float variator_freq = 433.92;
static int variator_repeats = 3;
static int variator_power = 12;
static int variator_te_mult = 100;

static const char *power_names[] = {"MIN", "LOW", "MID", "HIGH", "MAX"};
static const int power_values[] = {0, 4, 8, 11, 12};

// Label for the current PA setting.
static String power_label() {
    for (int i = 0; i < 5; i++) {
        if (power_values[i] == variator_power) return String(power_names[i]);
    }
    return String(variator_power);
}

static RfCodes variator_code;

static void pick_signal() {
    String filepath = loopSD(*variator_fs, true, "SUB", "/BruceRF");
    if (filepath != "" && !check(EscPress)) {
        if (!readSubFile(variator_fs, filepath, variator_code)) {
            displayError("Failed to read file", true);
        } else {
            displaySuccess("Loaded: " + filepath.substring(filepath.lastIndexOf("/") + 1), true);
        }
    }
}

static void set_frequency() {
    options = {};
    int ind = 0;
    int arraySize = sizeof(subghz_frequency_list) / sizeof(subghz_frequency_list[0]);
    for (int i = 0; i < arraySize; i++) {
        String tmp = String(subghz_frequency_list[i], 2) + "MHz";
        options.push_back({tmp.c_str(), [=]() { variator_freq = subghz_frequency_list[i]; }});
        if (int(variator_freq * 100) == int(subghz_frequency_list[i] * 100)) ind = i;
    }
    loopOptions(options, ind);
}

static void set_power() {
    options = {};
    for (int i = 0; i < 5; i++) {
        options.push_back({power_names[i], [=]() { variator_power = power_values[i]; }});
    }
    loopOptions(options);
}

static void set_repeats() {
    options = {};
    for (int i = 1; i <= 10; i++) {
        options.push_back({String(i), [=]() { variator_repeats = i; }});
    }
    loopOptions(options, variator_repeats - 1);
}

static void set_te_mult() {
    options = {};
    for (int i = 50; i <= 200; i += 25) {
        String label = String(i) + "%";
        options.push_back({label.c_str(), [=]() { variator_te_mult = i; }});
        if (variator_te_mult == i) break;
    }
    if (variator_te_mult != 50 && variator_te_mult != 75 && variator_te_mult != 100 &&
        variator_te_mult != 125 && variator_te_mult != 150 && variator_te_mult != 175 &&
        variator_te_mult != 200) {
        options.push_back({"100%", [=]() { variator_te_mult = 100; }});
    }
    loopOptions(options);
}

static void do_transmit() {
    if (variator_code.protocol == "" && variator_code.data == "" && variator_code.key == 0) {
        displayError("No signal loaded!", true);
        return;
    }

    displayTextLine("Sending with variator..");

    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) {
        initRfModule("tx", variator_freq);
        ELECHOUSE_cc1101.setPA(variator_power);
        deinitRfModule();
    }

    RfCodes modified = variator_code;

    if (variator_te_mult != 100 && modified.te > 0) {
        // te comes from an SD file; scale in 64-bit and clamp to a sane range.
        int64_t scaled = (int64_t)modified.te * variator_te_mult / 100;
        if (scaled < 1) scaled = 1;
        if (scaled > 65535) scaled = 65535;
        modified.te = (int)scaled;
    }

    for (int r = 0; r < variator_repeats; r++) {
        sendRfCommand(modified);
        delay(50);
    }

    displaySuccess("Sent " + String(variator_repeats) + "x", true);
}

void rf_replay_variator() {
    if (!getFsStorage(variator_fs)) {
        displayError("No storage", true);
        return;
    }

    if (setupSdCard()) {
        options = {{"SD Card",   [&]() { variator_fs = &SD; }},
                   {"LittleFS",  [&]() { variator_fs = &LittleFS; }}};
        loopOptions(options);
    } else {
        variator_fs = &LittleFS;
    }

    if (variator_fs == NULL) return;

    while (true) {
        int choice = 0;
        String codeStatus = "None";
        if (variator_code.protocol != "" || variator_code.key > 0 || variator_code.data != "") {
            codeStatus = "Loaded";
        }

        options = {
            {"Pick Signal",     [&]() { choice = 1; }},
            {"Freq: " + String(variator_freq, 2) + "MHz", [&]() { choice = 2; }},
            {"Power: " + power_label(), [&]() {
                for (int i = 0; i < 5; i++) {
                    if (power_values[i] == variator_power) {
                        choice = 3;
                        return;
                    }
                }
                choice = 3;
            }},
            {"Repeats: " + String(variator_repeats), [&]() { choice = 4; }},
            {"TE Mult: " + String(variator_te_mult) + "%", [&]() { choice = 5; }},
            {"Signal: " + codeStatus, [&]() {}},
            {"TRANSMIT",            [&]() { choice = 7; }},
            {"Main Menu",           [&]() { choice = 8; }},
        };
        loopOptions(options);

        if (check(EscPress) || choice == 8) return;

        switch (choice) {
            case 1: pick_signal(); break;
            case 2: set_frequency(); break;
            case 3: set_power(); break;
            case 4: set_repeats(); break;
            case 5: set_te_mult(); break;
            case 7: do_transmit(); break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
