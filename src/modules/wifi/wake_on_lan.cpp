/**
 * @file wake_on_lan.cpp
 * @brief Send a Wake-on-LAN magic packet to a MAC address on the local network.
 */
#include "wake_on_lan.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include <WiFi.h>
#include <WiFiUdp.h>

static bool parseMac(const String &text, uint8_t mac[6]) {
    String clean = text;
    clean.replace(":", "");
    clean.replace("-", "");
    clean.replace(" ", "");
    if (clean.length() != 12) return false;
    for (int i = 0; i < 6; i++) {
        char *end = nullptr;
        long v = strtol(clean.substring(i * 2, i * 2 + 2).c_str(), &end, 16);
        if (end == nullptr || *end != '\0') return false;
        mac[i] = (uint8_t)v;
    }
    return true;
}

void wake_on_lan_setup() {
    if (!WiFi.isConnected()) {
        if (!wifiConnectMenu()) return;
    }

    String input = keyboard("MAC AA:BB:CC:DD:EE:FF", 17, "");
    if (input.length() == 0) return;

    uint8_t mac[6];
    if (!parseMac(input, mac)) {
        displayError("Invalid MAC address");
        return;
    }

    // Magic packet: 6x 0xFF followed by the MAC repeated 16 times.
    uint8_t packet[102];
    memset(packet, 0xFF, 6);
    for (int i = 0; i < 16; i++) memcpy(packet + 6 + i * 6, mac, 6);

    IPAddress broadcast = WiFi.localIP();
    broadcast[3] = 255;

    WiFiUDP udp;
    udp.begin(9);
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        udp.beginPacket(broadcast, 9);
        udp.write(packet, sizeof(packet));
        if (!udp.endPacket()) ok = false;
        delay(100);
    }
    udp.stop();

    displayInfo(ok ? "Magic packet sent to\n" + input : "Failed to send packet", true);
}
