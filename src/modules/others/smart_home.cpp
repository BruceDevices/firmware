#include "smart_home.h"

#include <HTTPClient.h>
#include <WiFiClient.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/wifi/wifi_common.h"

#define HA_CONFIG_FILE "/bruise/homeassistant.txt"
#define HA_ENTITIES_FILE "/bruise/home.txt"

struct HaConfig {
    String url;
    String token;
};

struct HaEntity {
    String label;
    String id;
};

static void seedHaFiles() {
    if (!LittleFS.exists("/bruise")) LittleFS.mkdir("/bruise");
    if (!LittleFS.exists(HA_CONFIG_FILE)) {
        File f = LittleFS.open(HA_CONFIG_FILE, "w");
        if (f) {
            f.println("# Home Assistant connection for the Smart Home panel");
            f.println("url=http://192.168.0.10:8123");
            f.println("token=PASTE_LONG_LIVED_ACCESS_TOKEN_HERE");
            f.close();
        }
    }
    if (!LittleFS.exists(HA_ENTITIES_FILE)) {
        File f = LittleFS.open(HA_ENTITIES_FILE, "w");
        if (f) {
            f.println("# One entity per line: Label|entity_id");
            f.println("#Kit Lamp|light.kitchen");
            f.println("#Living Room TV|media_player.living_room");
            f.println("#Hall Temperature|sensor.hall_temperature");
            f.close();
        }
    }
}

static HaConfig loadHaConfig() {
    HaConfig cfg;
    File f = LittleFS.open(HA_CONFIG_FILE, "r");
    if (!f) return cfg;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line.isEmpty() || line.startsWith("#")) continue;
        int eq = line.indexOf('=');
        if (eq < 0) continue;
        String key = line.substring(0, eq);
        String val = line.substring(eq + 1);
        key.trim();
        val.trim();
        if (key == "url") cfg.url = val;
        else if (key == "token") cfg.token = val;
    }
    f.close();
    while (cfg.url.endsWith("/")) cfg.url.remove(cfg.url.length() - 1);
    return cfg;
}

static std::vector<HaEntity> loadHaEntities() {
    std::vector<HaEntity> entities;
    File f = LittleFS.open(HA_ENTITIES_FILE, "r");
    if (!f) return entities;
    while (f.available() && entities.size() < 8) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line.isEmpty() || line.startsWith("#")) continue;
        int sep = line.indexOf('|');
        if (sep < 0) continue;
        HaEntity e;
        e.label = line.substring(0, sep);
        e.id = line.substring(sep + 1);
        e.label.trim();
        e.id.trim();
        if (!e.label.isEmpty() && !e.id.isEmpty()) entities.push_back(e);
    }
    f.close();
    return entities;
}

static String haGet(const HaConfig &cfg, const String &path) {
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(client, cfg.url + path)) return "";
    http.addHeader("Authorization", "Bearer " + cfg.token);
    http.addHeader("Accept", "application/json");
    if (http.GET() != 200) {
        http.end();
        return "";
    }
    String body = http.getString();
    http.end();
    return body;
}

static bool haToggle(const HaConfig &cfg, const String &entityId) {
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(client, cfg.url + "/api/services/homeassistant/toggle")) return false;
    http.addHeader("Authorization", "Bearer " + cfg.token);
    http.addHeader("Content-Type", "application/json");
    int code = http.POST("{\"entity_id\":\"" + entityId + "\"}");
    http.end();
    return code == 200 || code == 201;
}

static String haStateOf(const String &body) {
    int i = body.indexOf("\"state\":\"");
    if (i < 0) return "?";
    i += 9;
    int j = body.indexOf('"', i);
    return j > i ? body.substring(i, j) : "?";
}

static void showHaSetupHint() {
    drawMainBorderWithTitle("Smart Home");
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    int y = BORDER_PAD_Y + FM * LH + 6;
    tft.setCursor(10, y);
    tft.println("Not configured yet.");
    tft.setCursor(10, y += LH * FP + 6);
    tft.println("Edit these files in the");
    tft.setCursor(10, y += LH * FP + 2);
    tft.println("WebUI file manager:");
    tft.setCursor(10, y += LH * FP + 6);
    tft.println("/bruise/homeassistant.txt");
    tft.setCursor(10, y += LH * FP + 2);
    tft.println("  url=http://<ha-ip>:8123");
    tft.setCursor(10, y += LH * FP + 2);
    tft.println("  token=<long-lived token>");
    tft.setCursor(10, y += LH * FP + 2);
    tft.println("/bruise/home.txt");
    tft.setCursor(10, y += LH * FP + 2);
    tft.println("  Label|entity_id per line");
    tft.setCursor(10, y += LH * FP + 10);
    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.print("[ESC] Back");
    while (!check(EscPress)) vTaskDelay(pdMS_TO_TICKS(50));
    check(EscPress);
}

void smart_home_panel() {
    setupLittleFS();
    seedHaFiles();
    HaConfig cfg = loadHaConfig();
    auto entities = loadHaEntities();

    if (cfg.url.isEmpty() || cfg.token.isEmpty() || cfg.token.startsWith("PASTE_") || entities.empty()) {
        showHaSetupHint();
        return;
    }

    if (!WiFi.isConnected()) {
        if (!wifiConnectMenu(WIFI_STA)) {
            displayError("WiFi not connected", true);
            return;
        }
    }

    returnToMenu = false;
    while (!returnToMenu) {
        options = {};
        for (auto &e : entities) {
            String state = haStateOf(haGet(cfg, "/api/states/" + e.id));
            options.push_back({e.label + ": " + state, [=]() {
                                   if (!haToggle(cfg, e.id)) displayError("Toggle failed", true);
                               }});
        }
        options.push_back({"Refresh", []() {}});
        options.push_back({"Back", [&]() { returnToMenu = true; }});
        if (loopOptions(options, MENU_TYPE_SUBMENU, "Smart Home") < 0) break; // Esc: back
    }
}
