#include "wifi_commands.h"
#include "core/wifi/webInterface.h"
#include "core/wifi/wifi_common.h" //to return MAC addr
#include <globals.h>
#include "core/iq_record_gate.h"
#include "esp_wifi.h"
#if !defined(LITE_VERSION)
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "modules/wifi/sniffer.h"
#include "modules/wifi/tcp_utils.h"
#include <modules/ethernet/ARPScanner.h>
#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
#include "modules/wifi/sdr_hal.h"
#include "modules/wifi/sdr_droneid_app.h"
#include "modules/wifi/sdr_lora24_app.h"
#include "modules/wifi/sdr_nr_app.h"
#include "modules/wifi/sdr_otdoa_app.h"
#include <math.h>
#include <stdlib.h>
#endif
// #include "modules/wifi/responder.h"
#endif
uint32_t wifiCallback(cmd *c) {
    Command cmd(c);
    Argument statusArg = cmd.getArgument("status");
    String status = statusArg.getValue();
    status.trim();

    Argument ssidArg = cmd.getArgument("ssid");
    String ssid = ssidArg.getValue();
    ssid.trim();

    Argument pwdArg = cmd.getArgument("pwd");
    String pwd = pwdArg.getValue();
    pwd.trim();

    if (status == "off") {
        wifiDisconnect();
        return true;
    } else if (status == "on") {
        if (ssid.length() > 0) {
            if (!WiFi.mode(WIFI_STA) || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) {
                serialDevice->println("Could not start Wi-Fi station");
                return false;
            }
            WiFi.begin(ssid.c_str(), pwd.length() > 0 ? pwd.c_str() : nullptr);
            for (unsigned trial = 0; trial < 240 && !WiFi.isConnected(); trial++) delay(50);
            wifiConnected = WiFi.isConnected();
            if (wifiConnected) wifiIP = WiFi.localIP().toString();
            serialDevice->println(wifiConnected ? "Wi-Fi station connected" : "Wi-Fi station timed out");
            return wifiConnected;
        }
        if (wifiConnected) {
            serialDevice->println("Wifi already connected");
            return true;
        }
        if (wifiConnecttoKnownNet()) return true;
        wifiDisconnect();
        return _setupAP();

    } else if (status == "add" && ssid != "" && pwd != "") {
        bruceConfig.addWifiCredential(ssid, pwd);
        return true;
    } else {
        serialDevice->println(
            "Invalid status: " + status +
            "\n"
            "Possible commands: \n"
            "-> wifi off (Disconnects Wifi)\n"
            "-> wifi on  (Connects to a known Wifi network. if there's no known network, starts in AP Mode)\n"
            "-> wifi on SSID Password (Joins a network for this session)\n"
            "-> wifi add SSID Password (adds a network to the list)"
        );
        return false;
    }
}

uint32_t webuiCallback(cmd *c) {
    Command cmd(c);

    Argument arg = cmd.getArgument("noAp");
    bool noAp = arg.isSet();

    serialDevice->println(String("Starting Web UI ") + !noAp ? "AP" : "STA");
    serialDevice->println("Press ESC to quit");
    startWebUi(!noAp); // MEMO: will quit when check(EscPress)

    return true;
}
#if !defined(LITE_VERSION)
uint32_t scanHostsCallback(cmd *c) {
    esp_netif_t *esp_netinterface = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (esp_netinterface == nullptr) {
        Serial.println("Failed to get netif handle\nTry connecting to a network first");
        return false;
    }

    ARPScanner{esp_netinterface};

    return true;
}

uint32_t snifferCallback(cmd *c) {
    sniffer_setup();

    return true;
}

uint32_t listenTCPCallback(cmd *c) {
    if (!wifiConnected) {
        Serial.println("Connect to a WiFi first.");
        return false;
    }

    listenTcpPort();

    return true;
}
#endif
/*
uint32_t responderCallback(cmd *c) {
    if (!wifiConnected) {
        Serial.println("Connect to a WiFi first.");
        return false;
    }

    responder();

    return true;
}
*/

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
uint32_t otdoaScanCallback(cmd *c) {
    Command cmd(c);
    String input = cmd.getArgument("target").getValue();
    input.trim();
    if (!input.length() || input.equalsIgnoreCase("all")) return sdr_otdoa_scan_run(0, 0, false);
    if (input.equalsIgnoreCase("b2")) return sdr_otdoa_scan_run(2, 0, false);
    if (input.equalsIgnoreCase("b41")) return sdr_otdoa_scan_run(41, 0, false);
    if (input.equalsIgnoreCase("b66")) return sdr_otdoa_scan_run(66, 0, false);
    char *end = nullptr;
    const float mhz = strtof(input.c_str(), &end);
    if (*end == '\0' && isfinite(mhz) && mhz >= 1842.0f && mhz <= 2690.0f) {
        return sdr_otdoa_scan_run(0, (int32_t)lroundf(1000.0f * mhz), false);
    }
    serialDevice->println("Usage: otdoa [all|b2|b41|b66|MHz]");
    return false;
}

uint32_t nrScanCallback(cmd *c) {
    Command cmd(c);
    Argument arg = cmd.getArgument("target");
    String s = arg.getValue();
    s.trim();
    int band = 0;
    int32_t target_khz = 0;
    if (s.length() > 0) {
        if (s.startsWith("n") || s.startsWith("N")) {
            band = s.substring(1).toInt();
        } else if (s.indexOf('.') >= 0 || s.toFloat() >= 1800.0f) {
            target_khz = (int32_t)lroundf(s.toFloat() * 1000.0f);
        } else {
            band = s.toInt();
        }
    }
    sdr_nr_scan_run(band, target_khz, false);
    return true;
}

uint32_t nrXtalCallback(cmd *c) {
    Command cmd(c);
    Argument arg = cmd.getArgument("ppb");
    String s = arg.getValue();
    s.trim();
    if (s.length() > 0) {
        sdr_hal_set_xtal_ppb((int32_t)s.toInt());
    }
    serialDevice->println("[NR] xtal_ppb=" + String(sdr_hal_get_xtal_ppb()));
    return true;
}

uint32_t lora24ScanCallback(cmd *c) {
    Command cmd(c);
    Argument arg = cmd.getArgument("target");
    String s = arg.getValue();
    s.trim();
    int mode = 2;
    int32_t target_khz = 0;
    if (s.length() > 0) {
        if (s.equalsIgnoreCase("elrs")) {
            mode = 0;
        } else if (s.equalsIgnoreCase("lora")) {
            mode = 1;
        } else if (s.equalsIgnoreCase("all")) {
            mode = 2;
        } else if (s.toFloat() >= 2350.0f) {
            target_khz = (int32_t)lroundf(s.toFloat() * 1000.0f);
        }
    }
    sdr_lora24_scan_run(mode, target_khz, false);
    return true;
}

uint32_t droneidScanCallback(cmd *c) {
    Command cmd(c);
    Argument arg = cmd.getArgument("target");
    String s = arg.getValue();
    s.trim();
    int32_t target_khz = 0;
    if (s.length() > 0 && s.toFloat() >= 2350.0f) {
        target_khz = (int32_t)lroundf(s.toFloat() * 1000.0f);
    }
    sdr_droneid_scan_run(target_khz, false);
    return true;
}
#endif

void createWifiCommands(SimpleCLI *cli) {
    Command webuiCmd = cli->addCommand("webui", webuiCallback);
    webuiCmd.addFlagArg("noAp");

    Command wifiCmd = cli->addCommand("wifi", wifiCallback);
    wifiCmd.addPosArg("status");
    wifiCmd.addPosArg("ssid", "");
    wifiCmd.addPosArg("pwd", "");

#if !defined(LITE_VERSION)

    Command ScanHostsCmd = cli->addCommand("arp", scanHostsCallback);

    Command listenTCPCmd =
        cli->addCommand("listen", listenTCPCallback); // TODO: make possible to select port to open via Serial

    Command snifferCmd =
        cli->addCommand("sniffer", snifferCallback); // TODO: be able to exit from it from Serial

#if !defined(BRUCE_IQ_RECORD_UNAVAILABLE)
    Command nrScanCmd = cli->addCommand("nr_scan", nrScanCallback);
    nrScanCmd.addPosArg("target", "");

    Command otdoaCmd = cli->addCommand("otdoa", otdoaScanCallback);
    otdoaCmd.addPosArg("target", "");

    Command nrXtalCmd = cli->addCommand("nr_xtal", nrXtalCallback);
    nrXtalCmd.addPosArg("ppb", "");

    Command lora24ScanCmd = cli->addCommand("lora24_scan", lora24ScanCallback);
    lora24ScanCmd.addPosArg("target", "");

    Command droneidScanCmd = cli->addCommand("droneid_scan", droneidScanCallback);
    droneidScanCmd.addPosArg("target", "");
#endif

#endif
    // Command responderCmd = cli->addCommand("responder", responderCallback); TODO
}
