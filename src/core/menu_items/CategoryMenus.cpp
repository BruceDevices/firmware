#include "CategoryMenus.h"

#include "core/display.h"
#include "core/main_menu.h"
#include "core/sd_functions.h"
#include "modules/ir/TV-B-Gone.h"
#include "modules/others/audio_player.h"
#include "modules/others/ibutton.h"
#include "modules/others/mic.h"
#include "modules/others/qrcode_menu.h"
#include "modules/others/tururururu.h"
#include "modules/rf/rf_library.h"
#include "modules/rf/rf_send.h"
#if !defined(LITE_VERSION)
#include "modules/pwnagotchi/pwnagotchi.h"
#endif

// ---------------------------------------------------------------- Remotes

void RemotesMenu::optionsMenu() {
    while (!returnToMenu) {
        options = {
            {"IR Remotes",     [&]() { mainMenu.irMenu.optionsMenu(); }},
            {"TV-B-Gone",      StartTvBGone},
            {"Signal Library", rf_signal_library},
            {"Custom SubGhz",  sendCustomRF},
            {"BLE Tools",      [&]() { mainMenu.bleMenu.optionsMenu(); }},
            {"Back",           [this]() { returnToMenu = true; }},
        };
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
