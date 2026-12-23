#include "smart_home.h"

#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/wifi/wifi_common.h"

#define HA_CONFIG_FILE "/bruise/homeassistant.txt"
#define HA_ENTITIES_FILE "/bruise/home.txt"
#define HA_MAX_FILE_BYTES 8192
#define HA_MAX_BODY_BYTES 8192
#define HA_TIMEOUT_MS 3000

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
    if (f.size() > HA_MAX_FILE_BYTES) {
        f.close();
        return cfg;
    }
    while (f.available()) {
        String line = f.readStringUntil('\n');
        if (line.length() > 512) break;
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
    if (f.size() > HA_MAX_FILE_BYTES) {
        f.close();
        return entities;
    }
    while (f.available() && entities.size() < 8) {
        String line = f.readStringUntil('\n');
        if (line.length() > 256) break;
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

static String urlEncode(const String &s) {
    String out;
    for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        if (isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-') {
            out += c;
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
            out += buf;
        }
    }
    return out;
}

static String jsonEscape(const String &s) {
    String out;
    for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

// One HA request with a capped body read and overall deadline. https URLs
// use TLS (chain validation skipped: home-lan HA commonly uses self-signed
// certs; the token is at least never sent in plaintext on https configs).
static int haRequest(const HaConfig &cfg, const String &path, const String &method,
                     const String &payload, String &bodyOut) {
    WiFiClientSecure secureClient;
    WiFiClient plainClient;
    NetworkClient *client = &plainClient;
    if (cfg.url.startsWith("https://")) {
        secureClient.setInsecure();
        client = &secureClient;
    }
    HTTPClient http;
    http.setTimeout(HA_TIMEOUT_MS);
    if (!http.begin(*client, cfg.url + path)) return -1;
    http.addHeader("Authorization", "Bearer " + cfg.token);
    http.addHeader("Accept", "application/json");
    if (!payload.isEmpty()) http.addHeader("Content-Type", "application/json");

    int code = method == "POST" ? http.POST(payload) : http.GET();
    bodyOut = "";
    if (code == 200 || code == 201) {
        NetworkClient &stream = http.getStream();
        unsigned long deadline = millis() + HA_TIMEOUT_MS;
        char buf[256];
        while ((int)bodyOut.length() < HA_MAX_BODY_BYTES && millis() < deadline) {
            int avail = stream.available();
            if (avail > 0) {
                int want = min(avail, (int)sizeof(buf));
                want = min(want, HA_MAX_BODY_BYTES - (int)bodyOut.length());
                int got = stream.read((uint8_t *)buf, want);
                if (got <= 0) break;
                bodyOut.concat(buf, got);
                if (!stream.connected()) break;
            } else {
                if (!stream.connected()) break;
                delay(10);
            }
        }
    }
    http.end();
    return code;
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

    std::vector<String> states(entities.size(), "?");
    auto refreshStates = [&]() -> bool {
        tft.fillScreen(bruceConfig.bgColor);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.setTextSize(FP);
        tft.setCursor(12, 20);
        tft.print("Loading states... [ESC] cancel");
        for (size_t i = 0; i < entities.size(); i++) {
            if (check(EscPress)) return false;
            String body;
            int code = haRequest(cfg, "/api/states/" + urlEncode(entities[i].id), "GET", "", body);
            states[i] = code == 200 ? haStateOf(body) : "?";
        }
        return true;
    };

    bool leave = false;
    while (!leave) {
        returnToMenu = false; // consume any flag set by sub-screens
        int actionIdx = -1;   // >=0 toggle entity, -2 refresh
        options = {};
        for (size_t i = 0; i < entities.size(); i++) {
            options.push_back({entities[i].label + ": " + states[i], [&, i]() { actionIdx = (int)i; }});
        }
        options.push_back({"Refresh", [&]() { actionIdx = -2; }});
        options.push_back({"Back", [&]() { leave = true; }});
        if (loopOptions(options, MENU_TYPE_SUBMENU, "Smart Home") < 0) break; // Esc: back

        if (actionIdx == -2) {
            if (!refreshStates()) break;
        } else if (actionIdx >= 0) {
            String body;
            int code = haRequest(
                cfg, "/api/services/homeassistant/toggle", "POST",
                "{\"entity_id\":\"" + jsonEscape(entities[actionIdx].id) + "\"}", body);
            if (code != 200 && code != 201) displayError("Toggle failed", true);
            if (!refreshStates()) break;
        }
    }
}
