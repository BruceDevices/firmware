#include "CategoryMenus.h"

#include "core/display.h"
#include "core/main_menu.h"
#include "core/sd_functions.h"
#include "modules/bjs_interpreter/interpreter.h"
#include "modules/ir/TV-B-Gone.h"
#include "modules/ir/custom_ir.h"
#include "modules/others/audio_player.h"
#include "modules/others/ibutton.h"
#include "modules/others/mic.h"
#include "modules/others/qrcode_menu.h"
#include "modules/others/smart_home.h"
#include "modules/others/tururururu.h"
#include "modules/rf/rf_library.h"
#include "modules/rf/rf_send.h"
#if !defined(LITE_VERSION)
#include "modules/pwnagotchi/pwnagotchi.h"
#endif

// ---------------------------------------------------------------- Remotes

// User favorites from /bruise/remotes.txt (LittleFS), one per line:
//   Label|type|path        type: sub (.sub file) | ir (.ir file) | js (script)
// Lines starting with # are comments. The file is seeded with examples on
// first open; edit it from the WebUI file manager.
#define REMOTES_FAV_FILE "/bruise/remotes.txt"

struct RemoteFavorite {
    String label;
    String type;
    String value;
};

static void seedRemotesFavorites() {
    if (LittleFS.exists(REMOTES_FAV_FILE)) return;
    if (!LittleFS.exists("/bruise")) LittleFS.mkdir("/bruise");
    File f = LittleFS.open(REMOTES_FAV_FILE, "w");
    if (!f) return;
    f.println("# bruise favorites - one per line: Label|type|path");
    f.println("# types: sub = .sub signal, ir = .ir file, js = .js script");
    f.println("# examples (uncomment and adjust paths):");
    f.println("#Garage Door|sub|/BruceRF/garage.sub");
    f.println("#Bedroom TV|ir|/BruceIR/tv_power.ir");
    f.println("#Morning Routine|js|/scripts/bruise/pomodoro.js");
    f.close();
}

static std::vector<RemoteFavorite> loadRemotesFavorites() {
    std::vector<RemoteFavorite> favs;
    seedRemotesFavorites();
    File f = LittleFS.open(REMOTES_FAV_FILE, "r");
    if (!f) return favs;
    while (f.available() && favs.size() < 10) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line.isEmpty() || line.startsWith("#")) continue;
        int p1 = line.indexOf('|');
        int p2 = p1 >= 0 ? line.indexOf('|', p1 + 1) : -1;
        if (p1 < 0 || p2 < 0) continue;
        RemoteFavorite fav;
        fav.label = line.substring(0, p1);
        fav.type = line.substring(p1 + 1, p2);
        fav.value = line.substring(p2 + 1);
        fav.label.trim();
        fav.type.trim();
        fav.type.toLowerCase();
        fav.value.trim();
        if (!fav.label.isEmpty() && !fav.value.isEmpty()) favs.push_back(fav);
    }
    f.close();
    return favs;
}

static void runRemoteFavorite(const RemoteFavorite &fav) {
    FS *fs = nullptr;
    String path = fav.value;
    if (!path.startsWith("/")) path = "/" + path;
    if (setupSdCard() && SD.exists(path))
        fs = &SD;
    else if (LittleFS.exists(path))
        fs = &LittleFS;
    else {
        displayError("Not found: " + path, true);
        return;
    }
    if (fav.type == "sub") {
        RfCodes data;
        if (readSubFile(fs, path, data)) txSubFile(data);
    } else if (fav.type == "ir") {
        txIrFile(fs, path);
    } else if (fav.type == "js") {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
        run_bjs_script_headless(*fs, path);
#endif
    } else {
        displayError("Unknown type: " + fav.type, true);
    }
}

// Runs a firmware-bundled JS app from /scripts/bruise/ (SD preferred, matching the installer).
static void runBundledApp(const char *filename) {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
    String path = String("/scripts/bruise/") + filename;
    if (setupSdCard() && SD.exists(path))
        run_bjs_script_headless(SD, path);
    else if (LittleFS.exists(path))
        run_bjs_script_headless(LittleFS, path);
    else
        displayError("App not installed: " + String(filename), true);
#endif
}

void RemotesMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {};
        for (auto &fav : loadRemotesFavorites()) {
            options.push_back({fav.label, [=]() { runRemoteFavorite(fav); }});
        }
        options.push_back({"IR Remotes", [&]() { mainMenu.irMenu.optionsMenu(); }});
        options.push_back({"TV-B-Gone", StartTvBGone});
        options.push_back({"Signal Library", rf_signal_library});
        options.push_back({"Custom SubGhz", sendCustomRF});
        options.push_back({"Smart Home", smart_home_panel});
        options.push_back({"BadUSB & HID", [&]() { mainMenu.othersMenu.badUsbHidMenu(); }});
        options.push_back({"BLE Tools", [&]() { mainMenu.bleMenu.optionsMenu(); }});
        options.push_back({"Back", [this]() { returnToMenu = true; }});
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void RemotesMenu::drawIcon(float scale) {
    clearIconArea();
    int w = (int)(64 * scale), h = (int)(38 * scale);
    int x = iconCenterX - w / 2, y = iconCenterY - h / 2;
    tft.drawRect(x, y, w, h, bruceConfig.priColor);
    int r = (int)(5 * scale);
    for (int i = 0; i < 3; i++) {
        tft.fillCircle(x + w / 4 + i * w / 4, y + h / 2, r, bruceConfig.priColor);
    }
    tft.drawLine(iconCenterX, y, iconCenterX + (int)(14 * scale), y - (int)(12 * scale), bruceConfig.priColor);
    tft.fillCircle(iconCenterX + (int)(14 * scale), y - (int)(12 * scale), (int)(3 * scale), bruceConfig.priColor);
}

// ------------------------------------------------------------- Signal Lab

void SignalLabMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
            {"Decoder Studio", []() { runBundledApp("decoder_studio.js"); }},
            {"RF (Sub-GHz)", [&]() { mainMenu.rfMenu.optionsMenu(); }},
            {"NRF24",        [&]() { mainMenu.nrf24Menu.optionsMenu(); }},
            {"WiFi",         [&]() { mainMenu.wifiMenu.optionsMenu(); }},
            {"BLE",          [&]() { mainMenu.bleMenu.optionsMenu(); }},
            {"Back",         [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void SignalLabMenu::drawIcon(float scale) {
    clearIconArea();
    int w = (int)(72 * scale);
    int x0 = iconCenterX - w / 2, x1 = iconCenterX + w / 2;
    int y = iconCenterY;
    int a = (int)(16 * scale);
    int pts[9][2] = {
        {x0, y},
        {x0 + w / 8, y - a},
        {x0 + w / 4, y + a},
        {x0 + 3 * w / 8, y - a},
        {x0 + w / 2, y + a},
        {x0 + 5 * w / 8, y - a},
        {x0 + 3 * w / 4, y + a},
        {x0 + 7 * w / 8, y - a},
        {x1, y},
    };
    for (int i = 0; i < 8; i++) {
        tft.drawLine(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], bruceConfig.priColor);
    }
}

// ------------------------------------------------------------------ Media

void MediaMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
#if defined(HAS_MICROPHONE)
            {"Mic Spectrum",   mic_test},
            {"Voice Recorder", mic_record_app},
#endif
            {"Tone Generator", []() { runBundledApp("tone_generator.js"); }},
            {"Music Player",
             []() {
                 FS *fs = nullptr;
                 if (setupSdCard()) fs = &SD;
                 else if (setupLittleFS()) fs = &LittleFS;
                 else {
                     displayError("No storage", true);
                     return;
                 }
                 String fp = loopSD(*fs, true, "MP3|WAV|FLAC|AAC|OPUS");
                 if (fp != "") musicPlayerUI(fs, fp);
             }},
            {"Back",                [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void MediaMenu::drawIcon(float scale) {
    clearIconArea();
    int r = (int)(30 * scale);
    tft.drawCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    int dx = (int)(12 * scale), dy = (int)(16 * scale);
    tft.fillTriangle(
        iconCenterX - dx / 2,
        iconCenterY - dy,
        iconCenterX - dx / 2,
        iconCenterY + dy,
        iconCenterX + dx,
        iconCenterY,
        bruceConfig.priColor
    );
}

// ------------------------------------------------------------------ Games

void GamesMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
            {"Snake",     []() { runBundledApp("snake.js"); }},
            {"Breakout",  []() { runBundledApp("breakout.js"); }},
            {"Megalodon", shark_setup},
#if !defined(LITE_VERSION)
            {"Brucegotchi", brucegotchi_start},
#endif
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"JS Games / Apps", [&]() { mainMenu.scriptsMenu.optionsMenu(); }},
#endif
            {"Back", [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void GamesMenu::drawIcon(float scale) {
    clearIconArea();
    int w = (int)(72 * scale), h = (int)(40 * scale);
    int x = iconCenterX - w / 2, y = iconCenterY - h / 2;
    tft.drawRect(x, y, w, h, bruceConfig.priColor);
    int r = (int)(5 * scale);
    // D-pad (left) and buttons (right)
    tft.drawLine(
        x + (int)(14 * scale), iconCenterY - (int)(10 * scale), x + (int)(14 * scale),
        iconCenterY + (int)(10 * scale), bruceConfig.priColor
    );
    tft.drawLine(
        x + (int)(4 * scale), iconCenterY, x + (int)(24 * scale), iconCenterY, bruceConfig.priColor
    );
    tft.fillCircle(x + w - (int)(24 * scale), iconCenterY - (int)(8 * scale), r, bruceConfig.priColor);
    tft.fillCircle(x + w - (int)(12 * scale), iconCenterY + (int)(8 * scale), r, bruceConfig.priColor);
}

// -------------------------------------------------------------- Maker Lab

void MakerMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
#if !defined(LITE_VERSION)
            {"Wire Tools", [&]() { mainMenu.wireToolsMenu.optionsMenu(); }},
            {"iButton",    setup_ibutton},
#endif
            {"I2C Probe",  []() { runBundledApp("i2c_probe.js"); }},
            {"SPI Probe",  []() { runBundledApp("spi_probe.js"); }},
            {"Back", [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void MakerMenu::drawIcon(float scale) {
    clearIconArea();
    int r = (int)(14 * scale);
    int cx = iconCenterX - (int)(10 * scale), cy = iconCenterY - (int)(14 * scale);
    tft.drawCircle(cx, cy, r, bruceConfig.priColor);
    tft.drawLine(
        cx + (int)(10 * scale), cy + (int)(10 * scale), iconCenterX + (int)(24 * scale),
        iconCenterY + (int)(22 * scale), bruceConfig.priColor
    );
    tft.drawLine(
        cx + (int)(16 * scale), cy + (int)(4 * scale), iconCenterX + (int)(24 * scale),
        iconCenterY + (int)(22 * scale), bruceConfig.priColor
    );
    tft.fillCircle(iconCenterX + (int)(24 * scale), iconCenterY + (int)(22 * scale), (int)(4 * scale), bruceConfig.priColor);
}

// ------------------------------------------------------------------- Apps

void AppsMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"JS Interpreter", [&]() { mainMenu.scriptsMenu.optionsMenu(); }},
#endif
            {"Pomodoro Timer", []() { runBundledApp("pomodoro.js"); }},
            {"Files",    [&]() { mainMenu.fileMenu.optionsMenu(); }},
            {"QRCodes",  qrcode_menu},
            {"Back",     [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void AppsMenu::drawIcon(float scale) {
    clearIconArea();
    int s = (int)(26 * scale), g = (int)(8 * scale);
    int x = iconCenterX - s - g / 2, y = iconCenterY - s - g / 2;
    tft.fillRect(x, y, s, s, bruceConfig.priColor);
    tft.fillRect(x + s + g, y, s, s, bruceConfig.priColor);
    tft.fillRect(x, y + s + g, s, s, bruceConfig.priColor);
    tft.fillRect(x + s + g, y + s + g, s, s, bruceConfig.priColor);
}

// ----------------------------------------------------------------- System

void SystemMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
            {"Clock",  [&]() { mainMenu.clockMenu.optionsMenu(); }},
            {"Config", [&]() { mainMenu.configMenu.optionsMenu(); }},
            {"Back",   [this]() { returnToMenu = true; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, getName().c_str()) < 0) break; // Esc: back to main menu
    }
}

void SystemMenu::drawIcon(float scale) {
    clearIconArea();
    int r = (int)(22 * scale);
    tft.drawCircle(iconCenterX, iconCenterY, r, bruceConfig.priColor);
    tft.fillCircle(iconCenterX, iconCenterY, (int)(6 * scale), bruceConfig.priColor);
    for (int i = 0; i < 6; i++) {
        float a = i * 3.14159f / 3.0f;
        int x1 = iconCenterX + (int)(r * 0.7f * cosf(a));
        int y1 = iconCenterY + (int)(r * 0.7f * sinf(a));
        int x2 = iconCenterX + (int)(r * 1.35f * cosf(a));
        int y2 = iconCenterY + (int)(r * 1.35f * sinf(a));
        tft.drawLine(x1, y1, x2, y2, bruceConfig.priColor);
    }
}
