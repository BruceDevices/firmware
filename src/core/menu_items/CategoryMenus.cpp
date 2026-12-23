#include "CategoryMenus.h"

#include "core/display.h"
#include "core/main_menu.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "modules/bjs_interpreter/interpreter.h"
#include "modules/ir/TV-B-Gone.h"
#include "modules/ir/custom_ir.h"
#include "modules/others/audio_player.h"
#include "modules/others/ibutton.h"
#include "modules/others/mic.h"
#include "modules/others/qrcode_menu.h"
#include "modules/others/smart_home.h"
#include "modules/others/ble_chat.h"
#include "modules/others/clicker.h"
#include "modules/others/tururururu.h"
#include "modules/rf/rf_library.h"
#include "modules/rf/rf_peerchat.h"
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

static bool parseRemoteFavorite(const String &rawLine, RemoteFavorite &out) {
    String line = rawLine;
    line.trim();
    if (line.isEmpty() || line.startsWith("#")) return false;
    int p1 = line.indexOf('|');
    int p2 = p1 >= 0 ? line.indexOf('|', p1 + 1) : -1;
    if (p1 < 0 || p2 < 0) return false;
    out.label = line.substring(0, p1);
    out.type = line.substring(p1 + 1, p2);
    out.value = line.substring(p2 + 1);
    out.label.trim();
    out.type.trim();
    out.type.toLowerCase();
    out.value.trim();
    return !out.label.isEmpty() && !out.value.isEmpty();
}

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
    if (f.size() > 16384) {
        f.close();
        return favs;
    }
    while (f.available() && favs.size() < 32) {
        RemoteFavorite fav;
        if (parseRemoteFavorite(f.readStringUntil('\n'), fav)) favs.push_back(fav);
    }
    f.close();
    return favs;
}

// Removes the first favorites-file line matching `target`, preserving all
// other lines (including comments).
static void deleteRemoteFavorite(const RemoteFavorite &target) {
    File in = LittleFS.open(REMOTES_FAV_FILE, "r");
    if (!in) return;
    std::vector<String> lines;
    while (in.available()) lines.push_back(in.readStringUntil('\n'));
    in.close();

    bool removed = false;
    const char *tmpPath = REMOTES_FAV_FILE ".tmp";
    File out = LittleFS.open(tmpPath, "w");
    if (!out) return;
    for (auto &line : lines) {
        RemoteFavorite fav;
        if (!removed && parseRemoteFavorite(line, fav) && fav.label == target.label &&
            fav.type == target.type && fav.value == target.value) {
            removed = true;
            continue;
        }
        out.println(line);
    }
    out.close();
    if (removed) {
        LittleFS.remove(REMOTES_FAV_FILE);
        LittleFS.rename(tmpPath, REMOTES_FAV_FILE);
    } else {
        LittleFS.remove(tmpPath);
    }
}

static void addFavoriteMenu() {
    struct FavType {
        const char *label;
        const char *type;
        const char *ext;
    };
    const FavType types[] = {
        {"SubGhz signal (.sub)", "sub", "SUB"},
        {"IR file (.ir)", "ir", "IR"},
        {"JS script (.js)", "js", "JS|BJS"},
    };
    int chosen = -1;
    options = {
        {types[0].label, [&]() { chosen = 0; }},
        {types[1].label, [&]() { chosen = 1; }},
        {types[2].label, [&]() { chosen = 2; }},
        {"Back", [&]() { chosen = -2; }},
    };
    if (loopOptions(options, MENU_TYPE_SUBMENU, "Favorite type") < 0 || chosen < 0) return;

    FS *fs = nullptr;
    if (setupSdCard())
        fs = &SD;
    else if (setupLittleFS())
        fs = &LittleFS;
    else {
        displayError("No storage", true);
        return;
    }

    String fp = loopSD(*fs, true, types[chosen].ext, "/");
    if (fp.isEmpty()) return;

    String label = keyboard("Favorite name:", 24);
    if (label == "\x1B") return;
    label.replace("|", " ");
    label.trim();
    if (label.isEmpty()) label = fp.substring(fp.lastIndexOf('/') + 1);

    for (auto &fav : loadRemotesFavorites()) {
        if (fav.type == types[chosen].type && fav.value == fp) {
            displayInfo("Already a favorite", true);
            return;
        }
    }
    seedRemotesFavorites();
    File f = LittleFS.open(REMOTES_FAV_FILE, "a");
    if (!f) {
        displayError("Cannot write favorites", true);
        return;
    }
    f.println(label + "|" + types[chosen].type + "|" + fp);
    f.close();
    displaySuccess("Favorite added", true);
}

static void manageFavoritesMenu() {
    returnToMenu = false;
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        auto favs = loadRemotesFavorites();
        if (favs.empty()) {
            displayInfo("No favorites yet", true);
            return;
        }
        options = {};
        for (auto &fav : favs) {
            options.push_back({fav.label + " (" + fav.type + ")",
                               [=]() {
                                   if (displayMessage("Delete this favorite?", "NO", nullptr, "YES", bruceConfig.secColor) == 1) {
                                       deleteRemoteFavorite(fav);
                                       displaySuccess("Deleted", true);
                                   }
                               }});
        }
        options.push_back({"Back", [&]() { leave = true; }});
        if (loopOptions(options, MENU_TYPE_SUBMENU, "Delete Favorite") < 0) break; // Esc: back
    }
}

static void runScriptForeground(FS &fs, const String &path);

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
        runScriptForeground(*fs, path);
    } else {
        displayError("Unknown type: " + fav.type, true);
    }
}

// Runs a script in the foreground: grants interpreter_state=2 and waits for
// it to finish/background before returning, so the menu does not redraw
// over the running script (TFT contention). Mirrors loop()'s handshake.
static void runScriptForeground(FS &fs, const String &path) {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
    run_bjs_script_headless(fs, path);
    interpreter_state = 2;
    while (interpreter_state > 0) vTaskDelay(pdMS_TO_TICKS(50));
#endif
}

// Runs a firmware-bundled JS app from /scripts/bruise/ (SD preferred, matching the installer).
static void runBundledApp(const char *filename) {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
    String path = String("/scripts/bruise/") + filename;
    if (setupSdCard() && SD.exists(path))
        runScriptForeground(SD, path);
    else if (LittleFS.exists(path))
        runScriptForeground(LittleFS, path);
    else
        displayError("App not installed: " + String(filename), true);
#endif
}

void RemotesMenu::optionsMenu() {
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {};
        for (auto &fav : loadRemotesFavorites()) {
            options.push_back({fav.label, [=]() { runRemoteFavorite(fav); }});
        }
        options.push_back({"IR Remotes", [&]() { mainMenu.irMenu.optionsMenu(); }});
        options.push_back({"TV-B-Gone", StartTvBGone});
        options.push_back({"Signal Library", rf_signal_library});
        options.push_back({"Custom SubGhz", sendCustomRF});
        options.push_back({"Add Favorite...", addFavoriteMenu});
        options.push_back({"Manage Favorites", manageFavoritesMenu});
        options.push_back({"Smart Home", smart_home_panel});
        options.push_back({"BadUSB & HID", [&]() { mainMenu.othersMenu.badUsbHidMenu(); }});
#if defined(USB_as_HID)
        options.push_back({"BLE Clicker", bleClickerSetup});
#endif
        options.push_back({"BLE Tools", [&]() { mainMenu.bleMenu.optionsMenu(); }});
        options.push_back({"Back", [&]() { leave = true; }});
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
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"Decoder Studio", []() { runBundledApp("decoder_studio.js"); }},
            {"BLE Chat",       ble_chat_app},
            {"Peer Chat",      rf_peer_chat},
#endif
            {"RF (Sub-GHz)", [&]() { mainMenu.rfMenu.optionsMenu(); }},
            {"NRF24",        [&]() { mainMenu.nrf24Menu.optionsMenu(); }},
            {"WiFi",         [&]() { mainMenu.wifiMenu.optionsMenu(); }},
            {"BLE",          [&]() { mainMenu.bleMenu.optionsMenu(); }},
            {"Back",         [&]() { leave = true; }},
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

// Voice memo manager: browse /BruceMIC recordings, play or delete them.
static void voiceMemoManager() {
    FS *fs = nullptr;
    if (setupSdCard() && SD.exists("/BruceMIC"))
        fs = &SD;
    else if (LittleFS.exists("/BruceMIC"))
        fs = &LittleFS;
    else {
        displayError("No recordings folder (/BruceMIC)", true);
        return;
    }

    while (true) {
        String fp = loopSD(*fs, true, "WAV", "/BruceMIC");
        if (fp.isEmpty()) break;

        int action = -1;
        options = {
            {"Play", [&]() { action = 0; }},
            {"Delete", [&]() { action = 1; }},
            {"Back", [&]() { action = -2; }},
        };
        if (loopOptions(options, MENU_TYPE_SUBMENU, "Voice Memo") < 0 || action < 0) break;

        if (action == 0) {
#if defined(HAS_SPEAKER)
            musicPlayerUI(fs, fp);
#else
            displayError("No speaker on this board", true);
#endif
        } else if (action == 1) {
            if (displayMessage("Delete this memo?", "NO", nullptr, "YES", bruceConfig.secColor) == 1) {
                if (deleteFromSd(*fs, fp))
                    displaySuccess("Deleted", true);
                else
                    displayError("Delete failed", true);
            }
        }
    }
}

void MediaMenu::optionsMenu() {
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
#if defined(HAS_MICROPHONE)
            {"Mic Spectrum",   mic_test},
            {"Voice Recorder", mic_record_app},
            {"Voice Memos",    voiceMemoManager},
#endif
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"Tone Generator", []() { runBundledApp("tone_generator.js"); }},
#endif
#if defined(HAS_SPEAKER)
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
#endif
            {"Back",                [&]() { leave = true; }},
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
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"Snake",     []() { runBundledApp("snake.js"); }},
            {"Breakout",  []() { runBundledApp("breakout.js"); }},
            {"Tetris",    []() { runBundledApp("tetris.js"); }},
            {"GIF Viewer", []() { runBundledApp("gif_viewer.js"); }},
#endif
            {"Megalodon", shark_setup},
#if !defined(LITE_VERSION)
            {"Brucegotchi", brucegotchi_start},
#endif
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"JS Games / Apps", [&]() { mainMenu.scriptsMenu.optionsMenu(); }},
#endif
            {"Back", [&]() { leave = true; }},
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
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
#if !defined(LITE_VERSION)
            {"Wire Tools", [&]() { mainMenu.wireToolsMenu.optionsMenu(); }},
            {"iButton",    setup_ibutton},
#endif
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"I2C Probe",  []() { runBundledApp("i2c_probe.js"); }},
            {"SPI Probe",  []() { runBundledApp("spi_probe.js"); }},
#endif
            {"Back", [&]() { leave = true; }},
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
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"JS Interpreter", [&]() { mainMenu.scriptsMenu.optionsMenu(); }},
#endif
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
            {"Pomodoro Timer", []() { runBundledApp("pomodoro.js"); }},
            {"E-Reader",       []() { runBundledApp("ereader.js"); }},
#endif
            {"Files",    [&]() { mainMenu.fileMenu.optionsMenu(); }},
            {"QRCodes",  qrcode_menu},
            {"Back",     [&]() { leave = true; }},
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
    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume flag set by sub-screens
        options = {
            {"Clock",  [&]() { mainMenu.clockMenu.optionsMenu(); }},
            {"Config", [&]() { mainMenu.configMenu.optionsMenu(); }},
            {"Back",   [&]() { leave = true; }},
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
