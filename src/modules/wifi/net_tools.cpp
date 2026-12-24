/**
 * @file net_tools.cpp
 * @brief Lightweight network diagnostics: ping, DNS, whois, HTTP headers,
 *        common-path check. For networks/servers you are allowed to test.
 */
#include "net_tools.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/scrollableTextArea.h"
#include "core/utils.h"
#include "core/wifi/wifi_common.h"
#include <WiFi.h>

extern "C" {
#include "esp_ping.h"
#include "ping/ping_sock.h"
#include "lwip/sockets.h"
}

static bool ensureWifi() {
    if (WiFi.isConnected()) return true;
    return wifiConnectMenu();
}

static ScrollableTextArea makeArea(const char *title) {
    drawMainBorder();
    tft.setTextSize(FP);
    return ScrollableTextArea(title);
}

// ---- Ping (ICMP echo, 4 packets) ----
static volatile int pingReplies = 0;
static volatile uint32_t pingTotalMs = 0;
static void pingSuccess(esp_ping_handle_t hdl, void *args) {
    uint32_t ms = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms));
    pingReplies++;
    pingTotalMs += ms;
}
static void pingTimeout(esp_ping_handle_t hdl, void *args) {}
static void pingEnd(esp_ping_handle_t hdl, void *args) {}

static void toolPing() {
    if (!ensureWifi()) return;
    String host = keyboard("", 40, "Host or IP to ping");
    if (host.length() == 0) return;
    IPAddress ip;
    if (!WiFi.hostByName(host.c_str(), ip)) {
        displayError("Could not resolve host");
        return;
    }
    auto area = makeArea("PING");
    area.addLine(host + " (" + ip.toString() + ")");
    area.draw();

    pingReplies = 0;
    pingTotalMs = 0;
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr.u_addr.ip4.addr = ip;
    cfg.target_addr.type = ESP_IPADDR_TYPE_V4;
    cfg.count = 4;
    cfg.timeout_ms = 1000;
    esp_ping_callbacks_t cbs = {};
    cbs.on_ping_success = pingSuccess;
    cbs.on_ping_timeout = pingTimeout;
    cbs.on_ping_end = pingEnd;
    esp_ping_handle_t hdl = nullptr;
    if (esp_ping_new_session(&cfg, &cbs, &hdl) != ESP_OK) {
        area.addLine("Ping init failed");
        area.show();
        return;
    }
    esp_ping_start(hdl);
    delay(5000);
    esp_ping_stop(hdl);
    esp_ping_delete_session(hdl);

    area.addLine("Replies: " + String(pingReplies) + "/4");
    if (pingReplies > 0)
        area.addLine("Avg: " + String(pingTotalMs / pingReplies) + " ms");
    area.show();
}

// ---- DNS lookup ----
static void toolDns() {
    if (!ensureWifi()) return;
    String host = keyboard("", 40, "Hostname to resolve");
    if (host.length() == 0) return;
    auto area = makeArea("DNS LOOKUP");
    IPAddress ip;
    unsigned long start = millis();
    if (WiFi.hostByName(host.c_str(), ip)) {
        area.addLine(host);
        area.addLine("-> " + ip.toString());
        area.addLine("in " + String(millis() - start) + " ms");
    } else {
        area.addLine("Resolution failed");
    }
    area.show();
}

// ---- Whois (port 43) ----
static void toolWhois() {
    if (!ensureWifi()) return;
    String domain = keyboard("", 40, "Domain for whois");
    if (domain.length() == 0) return;
    auto area = makeArea("WHOIS");
    area.addLine("Querying " + domain + "...");
    area.draw();
    WiFiClient client;
    if (!client.connect("whois.verisign-grs.com", 43, 3000)) {
        area.addLine("Connect failed");
        area.show();
        return;
    }
    client.print(domain + "\r\n");
    unsigned long start = millis();
    String line = "";
    int lines = 0;
    while (millis() - start < 6000 && lines < 40) {
        while (client.available()) {
            char ch = client.read();
            if (ch == '\n') {
                line.trim();
                if (line.length() > 0 && !line.startsWith("%") && !line.startsWith(">>>")) {
                    area.addLine(line.substring(0, 48));
                    lines++;
                }
                line = "";
            } else if (ch != '\r') {
                line += ch;
            }
        }
        if (!client.connected() && !client.available()) break;
        delay(5);
    }
    client.stop();
    if (lines == 0) area.addLine("No data (try a .com/.net)");
    area.show();
}

// ---- HTTP helper: one request, collect status + headers ----
static bool httpHead(const String &host, const String &path, String &status, String &headers) {
    IPAddress ip;
    if (!WiFi.hostByName(host.c_str(), ip)) return false;
    WiFiClient client;
    if (!client.connect(ip, 80, 3000)) return false;
    client.print("HEAD " + path + " HTTP/1.0\r\nHost: " + host + "\r\n\r\n");
    unsigned long start = millis();
    String all = "";
    while (millis() - start < 4000 && all.length() < 1500) {
        while (client.available()) all += (char)client.read();
        if (all.indexOf("\r\n\r\n") >= 0) break;
        if (!client.connected() && !client.available()) break;
        delay(5);
    }
    client.stop();
    int nl = all.indexOf('\n');
    if (nl < 0) return false;
    status = all.substring(0, nl);
    status.trim();
    headers = all;
    return true;
}

// ---- HTTP security headers ----
static void toolHeaders() {
    if (!ensureWifi()) return;
    String host = keyboard("", 40, "Host (no http://)");
    if (host.length() == 0) return;
    auto area = makeArea("HTTP HEADERS");
    area.addLine("Checking " + host + "...");
    area.draw();
    String status, headers;
    if (!httpHead(host, "/", status, headers)) {
        area.addLine("No HTTP answer on :80");
        area.show();
        return;
    }
    area.addLine(status);
    const char *checks[] = {"Server:", "X-Frame-Options:", "X-Content-Type-Options:",
                            "Strict-Transport-Security:", "Content-Security-Policy:",
                            "Referrer-Policy:"};
    String lower = headers;
    lower.toLowerCase();
    for (auto *h : checks) {
        String key = String(h);
        key.toLowerCase();
        int idx = lower.indexOf(key);
        if (idx >= 0) {
            int end = headers.indexOf('\n', idx);
            area.addLine("[+] " + headers.substring(idx, end).substring(0, 44));
        } else {
            area.addLine("[-] " + String(h) + " missing");
        }
    }
    area.show();
}

// ---- Common paths check (own server) ----
static void toolPaths() {
    if (!ensureWifi()) return;
    String host = keyboard("", 40, "Host (no http://)");
    if (host.length() == 0) return;
    auto area = makeArea("PATH CHECK");
    area.addLine("Checking " + host + "...");
    area.draw();
    const char *paths[] = {"/admin", "/login", "/wp-login.php", "/.git/HEAD",
                           "/robots.txt", "/.env", "/backup.zip", "/phpinfo.php",
                           "/server-status", "/api", "/.well-known/security.txt"};
    for (auto *p : paths) {
        if (check(EscPress)) {
            returnToMenu = true;
            break;
        }
        String status, headers;
        if (httpHead(host, p, status, headers)) {
            int code = status.substring(9, 12).toInt();
            if (code != 404) area.addLine(String(code) + " " + p);
        }
        area.draw();
    }
    area.addLine("Done (404s hidden)");
    area.show();
}

void net_tools_menu() {
    options = {
        {"Ping", toolPing},
        {"DNS Lookup", toolDns},
        {"Whois", toolWhois},
        {"HTTP Headers", toolHeaders},
        {"Path Check", toolPaths},
        {"Back", []() { returnToMenu = true; }},
    };
    addOptionToMainMenu();
    loopOptions(options, MENU_TYPE_SUBMENU, "Net Tools");
    options.clear();
}
