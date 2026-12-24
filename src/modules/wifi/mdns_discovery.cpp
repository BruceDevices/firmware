/**
 * @file mdns_discovery.cpp
 * @brief List mDNS/Bonjour services announced on the local network.
 */
#include "mdns_discovery.h"
#include "core/display.h"
#include "core/scrollableTextArea.h"
#include "core/wifi/wifi_common.h"
#include <ESPmDNS.h>
#include <WiFi.h>

void mdns_discovery_setup() {
    if (!WiFi.isConnected()) {
        if (!wifiConnectMenu()) return;
    }

    drawMainBorder();
    tft.setTextSize(FP);
    ScrollableTextArea area = ScrollableTextArea("MDNS SERVICES");
    area.addLine("Searching... Wait");
    area.draw();

    if (!MDNS.begin("bruce")) {
        area.addLine("mDNS init failed");
        area.show();
        return;
    }

    // Common service types worth listing on a home/lab network.
    const char *services[][2] = {
        {"http", "tcp"}, {"https", "tcp"}, {"ssh", "tcp"}, {"smb", "tcp"},
        {"ipp", "tcp"},  {"airplay", "tcp"}, {"googlecast", "tcp"},
        {"homekit", "tcp"}, {"mqtt", "tcp"}, {"ftp", "tcp"},
    };

    int found = 0;
    for (auto &svc : services) {
        if (check(EscPress)) {
            returnToMenu = true;
            break;
        }
        int n = MDNS.queryService(svc[0], svc[1]);
        for (int i = 0; i < n; i++) {
            String line = String(svc[0]) + " " + MDNS.hostname(i) + " " +
                          MDNS.address(i).toString() + ":" + String(MDNS.port(i));
            area.addLine(line);
            Serial.println(line);
            found++;
        }
        area.draw();
    }

    if (found == 0) area.addLine("No services found");
    area.addLine("Done: " + String(found) + " service(s)");
    MDNS.end();
    area.show();
}
