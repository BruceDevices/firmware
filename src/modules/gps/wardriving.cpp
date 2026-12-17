/**
 * @file wardriving.cpp
 * @author IncursioHack - https://github.com/IncursioHack
 * @brief WiFi Wardriving
 * @version 0.2
 * @note Updated: 2024-08-28 by Rennan Cockles (https://github.com/rennancockles)
 */

#include "wardriving.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/wifi/wifi_common.h"
#include "current_year.h"
#include "modules/ble/ble_common.h"
#include "modules/wifi/c5_companion_parser.h"
#include <cctype>

#define MAX_WAIT 5000

static bool parseMacToU64(const String &mac, uint64_t &out) {
    uint64_t value = 0;
    int nibbles = 0;
    for (size_t i = 0; i < mac.length(); i++) {
        char c = mac[i];
        if (c == ':' || c == '-') continue;
        if (!isxdigit(static_cast<unsigned char>(c))) return false;
        value <<= 4;
        if (c >= '0' && c <= '9') value |= static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') value |= static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') value |= static_cast<uint64_t>(c - 'A' + 10);
        else return false;
        nibbles++;
        if (nibbles > 12) return false;
    }
    if (nibbles != 12) return false;
    out = value;
    return true;
}
Wardriving::Wardriving(bool scanWiFi, bool scanBLE, bool scanC5) {
    this->scanWiFi = scanWiFi;
    this->scanBLE = scanBLE;
#if BRUCE_HAS_C5_WARDRIVING
    this->scanC5 = scanC5;
#else
    (void)scanC5;
#endif
    setup();
}

Wardriving::~Wardriving() {
    if (gpsConnected) end();
#if BRUCE_HAS_C5_WARDRIVING
    end_c5();
#endif
    ioExpander.turnPinOnOff(IO_EXP_GPS, LOW);
#ifdef USE_BOOST /// ENABLE 5V OUTPUT
    hal_pmic_disable_otg();
#endif
}

void Wardriving::setup() {
    wifiNetworkCount = 0;
    bluetoothDeviceCount = 0;
#if BRUCE_HAS_C5_WARDRIVING
    c5NetworkCount = 0;
    c5ConsecutiveErrors = 0;
    c5InBackoff = false;
    c5BackoffUntilMs = 0;
#endif
    ioExpander.turnPinOnOff(IO_EXP_GPS, HIGH);
#ifdef USE_BOOST /// ENABLE 5V OUTPUT
    hal_pmic_enable_otg();
#endif
    display_banner();
    padprintln("Initializing...");

#if BRUCE_HAS_C5_WARDRIVING
    if (scanC5 && !begin_c5()) {
        returnToMenu = true;
        return;
    }
#endif

    loadAlertMACs();
    begin_wifi();
    if (!begin_gps()) return;

    sessionStartMs = millis();
    vTaskDelay(500 / portTICK_PERIOD_MS);
    return loop();
}

void Wardriving::begin_wifi() {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
}

bool Wardriving::begin_gps() {
    releasePins();
    pinMode(bruceConfigPins.gps_bus.rx, INPUT);
    GPSserial.begin(
        bruceConfigPins.gpsBaudrate, SERIAL_8N1, bruceConfigPins.gps_bus.rx, bruceConfigPins.gps_bus.tx
    );

    int count = 0;
    padprintln("Waiting for GPS data");
    while (GPSserial.available() <= 0) {
        if (check(EscPress)) {
            end();
            return false;
        }
        displayTextLine("Waiting GPS: " + String(count) + "s");
        count++;
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }

    gpsConnected = true;
    return true;
}

#if BRUCE_HAS_C5_WARDRIVING
bool Wardriving::begin_c5() {
    padprintln("Probing C5+ companion...");
    UartLeaseErr leaseErr = UartLeaseErr::Ok;
    if (!c5Session.open(true, &leaseErr)) {
        displayError(uartLeaseErrToStr(leaseErr), true);
        return false;
    }

    C5CompanionInfo info;
    auto cancelCb = [](void *ctx) -> bool {
        (void)ctx;
        return check(EscPress) || returnToMenu;
    };
    C5ScanStatus st = c5Session.probe(info, C5P_PROBE_TIMEOUT_MS, cancelCb, nullptr);
    if (st != C5ScanStatus::Ok || !info.valid) {
        c5Session.close();
        if (st != C5ScanStatus::Aborted) {
            char err[64];
            snprintf(
                err,
                sizeof(err),
                "C5+ not found (RX:%d TX:%d)",
                (int)bruceConfigPins.uart_bus.rx,
                (int)bruceConfigPins.uart_bus.tx
            );
            displayError(err, true);
        }
        return false;
    }
    if (!info.supports5g) {
        c5Session.close();
        displayError("C5+ lacks 5 GHz", true);
        return false;
    }

    c5Connected = true;
    padprintf("C5+ Ready (%s)\n", info.chip);
    return true;
}

void Wardriving::end_c5() {
    c5Session.close();
    c5Connected = false;
}

bool Wardriving::writeC5ApRecord(File &file, const C5ApInfo &ap) {
    if (ap.freqMhz <= 0) return false;

    enforceRegisteredMACLimit();
    if (registeredMACs.find(ap.bssidKey) != registeredMACs.end()) return false;

    registeredMACs.insert(ap.bssidKey);
    char cleanSsid[C5P_CSV_SSID_BUF_LEN];
    sanitizeWigleCsvSsid(ap.ssid, cleanSsid, sizeof(cleanSsid));

    char buffer[512];
    snprintf(
        buffer,
        sizeof(buffer),
        "%s,\"%s\",[%s],%04d-%02d-%02d %02d:%02d:%02d,%ld,%ld,%ld,%f,%f,%f,%f,,,WIFI\n",
        ap.bssid,
        cleanSsid,
        c5EncToWigleAuth(ap.enc),
        gps.date.year(),
        gps.date.month(),
        gps.date.day(),
        gps.time.hour(),
        gps.time.minute(),
        gps.time.second(),
        (long)ap.channel,
        (long)ap.freqMhz,
        (long)ap.rssi,
        gps.location.lat(),
        gps.location.lng(),
        gps.altitude.meters(),
        gps.hdop.hdop() * 1.0
    );
    file.print(buffer);

    if (!alertMACs.empty()) { checkForAlert(String(ap.bssid), "WiFi", String(ap.ssid)); }

    c5NetworkCount++;
    if ((c5NetworkCount & 0x1F) == 0) vTaskDelay(1);
    return true;
}
#endif

void Wardriving::end() {
    if (scanWiFi) wifiDisconnect();
    if (scanBLE) {
        BLEDevice::deinit(true);
        pBLEScan = nullptr;
        bleInitialized = false;
    }

#if BRUCE_HAS_C5_WARDRIVING
    end_c5();
#endif

    GPSserial.end();
    restorePins();
    returnToMenu = true;
    gpsConnected = false;
}

void Wardriving::loop() {
    int count = 0;
    returnToMenu = false;
    while (1) {
        display_banner();

        if (GPSserial.available() > 0 || gps.location.isUpdated()) {
            count = 0;
            while (GPSserial.available() > 0) gps.encode(GPSserial.read());
            String txt = "GPS Read: ";
            // Debuging GPS messages
            // while (GPSserial.available() > 0) {
            //     char read = GPSserial.read();
            //     txt += read;
            //     gps.encode(read);
            // }
            // Serial.println(txt);
            if (gps.location.isUpdated()) {
                padprintln("GPS location updated");
                set_position();
                scanWiFiBLE();
                if (returnToMenu) return end();
            } else {
                padprintln("GPS location not updated");
                dump_gps_data();

                if (filename == "" && gps.date.year() >= CURRENT_YEAR && gps.date.year() < CURRENT_YEAR + 5)
                    create_filename();
            }
        } else {
            if (count > 5) {
                displayError("GPS not Found!");
                return end();
            }
            padprintln("No GPS data available");
            count++;
        }

        unsigned long tmp = millis();
        while (millis() - tmp < MAX_WAIT && !gps.location.isUpdated()) {
            if (check(EscPress) || returnToMenu) return end();
            vTaskDelay(50 / portTICK_PERIOD_MS);
        }
    }
}

void Wardriving::set_position() {
    double lat = gps.location.lat();
    double lng = gps.location.lng();

    if (initial_position_set) distance += gps.distanceBetween(cur_lat, cur_lng, lat, lng);
    else initial_position_set = true;

    cur_lat = lat;
    cur_lng = lng;
}

void Wardriving::display_banner() {
    drawMainBorderWithTitle("Wardriving");

    padprintln("");
    if (filename != "") padprintln("File: " + filename.substring(0, filename.length() - 4));
    String txt = "Found";
    if (scanWiFi) txt += " WiFi: " + String(wifiNetworkCount);
#if BRUCE_HAS_C5_WARDRIVING
    if (scanC5) txt += " 5G: " + String(c5NetworkCount);
#endif
    if (scanBLE) txt += " BLE: " + String(bluetoothDeviceCount);
    padprint(txt);
    if (foundMACAddressCount) padprint(" Alert: " + String(foundMACAddressCount));

    padprintln("");
    uint32_t elapsedMs = millis() - sessionStartMs;
    uint32_t elapsedSeconds = elapsedMs / 1000;
    uint32_t hours = elapsedSeconds / 3600;
    uint32_t minutes = (elapsedSeconds / 60) % 60;
    uint32_t seconds = elapsedSeconds % 60;
    padprintf("Distance: %.2fkm  ET: %02lu:%02lu:%02lu\n", distance / 1000, hours, minutes, seconds);
    // Serial.printf("Wardrive Elapsed Time: %02lu:%02lu:%02lu\n", hours, minutes, seconds);
}

void Wardriving::dump_gps_data() {
    if (!date_time_updated && (!gps.date.isUpdated() || !gps.time.isUpdated())) {
        padprintln("Waiting for valid GPS data");
        return;
    }
    date_time_updated = true;
    padprintf(2, "Date: %02d-%02d-%02d\n", gps.date.year(), gps.date.month(), gps.date.day());
    padprintf(2, "Time: %02d:%02d:%02d\n", gps.time.hour(), gps.time.minute(), gps.time.second());
    padprintf(2, "Sat:  %d\n", gps.satellites.value());
    padprintf(2, "HDOP: %.2f\n", gps.hdop.hdop());
}

String Wardriving::auth_mode_to_string(wifi_auth_mode_t authMode) {
    switch (authMode) {
        case WIFI_AUTH_OPEN: return "OPEN";
        case WIFI_AUTH_WEP: return "WEP";
        case WIFI_AUTH_WPA_PSK: return "WPA_PSK";
        case WIFI_AUTH_WPA2_PSK: return "WPA2_PSK";
        case WIFI_AUTH_WPA_WPA2_PSK: return "WPA_WPA2_PSK";
        case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2_ENTERPRISE";
        case WIFI_AUTH_WPA3_PSK: return "WPA3_PSK";
        case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2_WPA3_PSK";
        case WIFI_AUTH_WAPI_PSK: return "WAPI_PSK";
        default: return "UNKNOWN";
    }
}

void Wardriving::scanWiFiBLE() {
    FS *fs;
    if (!getFsStorage(fs)) {
        padprintln("Storage setup error");
        displayError("Storage setup error", true);
        returnToMenu = true;
        return;
    }

    if (filename == "") create_filename();

    if (!(*fs).exists("/BruceWardriving")) (*fs).mkdir("/BruceWardriving");

    bool is_new_file = false;
    if (!(*fs).exists("/BruceWardriving/" + filename)) is_new_file = true;
    File file = (*fs).open("/BruceWardriving/" + filename, is_new_file ? FILE_WRITE : FILE_APPEND);

    if (!file) {
        padprintln("Failed to open file for writing");
        displayError("Failed to open file for writing", true);
        returnToMenu = true;
        return;
    }

    if (is_new_file) {
        file.println(
            "WigleWifi-1.6,appRelease=v" + String(BRUCE_VERSION) + ",model=M5Stack GPS Unit,release=v" +
            String(BRUCE_VERSION) +
            ",device=ESP32 M5Stack,display=SPI TFT,board=ESP32 M5Stack,brand=Bruce,star=Sol,body=4,subBody=1"
        );
        file.println(
            "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,"
            "AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type"
        );
    }

    padprintf("Coord: %.6f, %.6f\n", gps.location.lat(), gps.location.lng());
    padprintln("Start Scanning...");

    if (scanBLE && pBLEScan != nullptr && pBLEScan->isScanning()) {
        pBLEScan->stop();
        vTaskDelay(50 / portTICK_PERIOD_MS);
    }

#if BRUCE_HAS_C5_WARDRIVING
    static constexpr uint32_t C5_REPROBE_BACKOFF_MS = 30000;
    bool c5ScanStarted = false;
    uint32_t c5Found = 0;
    auto c5CancelCb = [](void *ctx) -> bool {
        auto *self = static_cast<Wardriving *>(ctx);
        while (self->GPSserial.available() > 0) { self->gps.encode(self->GPSserial.read()); }
        if (check(EscPress) || returnToMenu) {
            returnToMenu = true;
            return true;
        }
        return false;
    };
    if (scanC5 && c5Connected) {
        bool c5ReadyForScan = true;
        if (c5InBackoff) {
            if ((int32_t)(millis() - c5BackoffUntilMs) < 0) {
                c5ReadyForScan = false;
            } else {
                C5CompanionInfo reprobeInfo;
                C5ScanStatus reprobeSt =
                    c5Session.probe(reprobeInfo, C5P_PROBE_TIMEOUT_MS, c5CancelCb, this);
                if (reprobeSt == C5ScanStatus::Aborted) {
                    file.close();
                    return;
                }
                if (reprobeSt == C5ScanStatus::Ok && reprobeInfo.valid && reprobeInfo.supports5g) {
                    c5ConsecutiveErrors = 0;
                    c5InBackoff = false;
                } else {
                    c5BackoffUntilMs = millis() + C5_REPROBE_BACKOFF_MS;
                    c5ReadyForScan = false;
                }
            }
        }
        if (c5ReadyForScan) { c5ScanStarted = c5Session.startScanAsync(C5ScanBand::Band5G); }
    }
#endif

    int networksFound = scanWiFi ? scanWiFiNetworks() : 0;
    int bleFound = 0;
    if (networksFound > 0) {
        for (int i = 0; i < networksFound; i++) {
            String macAddress = WiFi.BSSIDstr(i);
            uint64_t macKey = 0;
            bool macKeyOk = parseMacToU64(macAddress, macKey);

            // Check if MAC was already found in this session
            enforceRegisteredMACLimit();
            if (!macKeyOk || registeredMACs.find(macKey) == registeredMACs.end()) {

                if (macKeyOk) registeredMACs.insert(macKey); // Adds MAC to cache
                int32_t channel = WiFi.channel(i);
                String rawSsid = WiFi.SSID(i);
                char cleanSsid[C5P_CSV_SSID_BUF_LEN];
                sanitizeWigleCsvSsid(rawSsid.c_str(), cleanSsid, sizeof(cleanSsid));

                char buffer[512];
                snprintf(
                    buffer,
                    sizeof(buffer),
                    "%s,\"%s\",[%s],%04d-%02d-%02d %02d:%02d:%02d,%ld,%ld,%ld,%f,%f,%f,%f,,,WIFI\n",
                    macAddress.c_str(),
                    cleanSsid,
                    auth_mode_to_string(WiFi.encryptionType(i)).c_str(),
                    gps.date.year(),
                    gps.date.month(),
                    gps.date.day(),
                    gps.time.hour(),
                    gps.time.minute(),
                    gps.time.second(),
                    (long)channel,
                    (long)wifiChannelToFrequencyMhz(channel),
                    (long)WiFi.RSSI(i),
                    gps.location.lat(),
                    gps.location.lng(),
                    gps.altitude.meters(),
                    gps.hdop.hdop() * 1.0
                );
                file.print(buffer);

                // Check for alert
                checkForAlert(macAddress, "WiFi", rawSsid);

                wifiNetworkCount++;
            }

            if ((i & 0x1F) == 0) vTaskDelay(1);
        }
    }
    // Free scan results from heap as soon as we finish consuming them
    if (scanWiFi) {
        WiFi.scanDelete();
#if BRUCE_HAS_C5_WARDRIVING
        if (!c5ScanStarted) vTaskDelay(120 / portTICK_PERIOD_MS);
#else
        vTaskDelay(120 / portTICK_PERIOD_MS);
#endif
    }

#if BRUCE_HAS_C5_WARDRIVING
    if (scanC5 && c5Connected && c5ScanStarted) {
        struct C5WardriveCtx {
            Wardriving *self;
            File *file;
            uint32_t uniqueAdded;
        } wdCtx = {this, &file, 0};

        auto apCb = [](const C5ApInfo &ap, void *ctx) {
            auto *w = static_cast<C5WardriveCtx *>(ctx);
            if (w->self->writeC5ApRecord(*w->file, ap)) { w->uniqueAdded++; }
        };

        uint32_t c5Received = 0;
        C5ScanStatus c5St = c5Session.collectScanResults(
            apCb,
            &wdCtx,
            &c5Received,
            nullptr,
            nullptr,
            0,
            C5P_SCAN_TIMEOUT_MS,
            c5CancelCb,
            this
        );
        c5Found = c5Received;
        if (c5St == C5ScanStatus::Ok) {
            c5ConsecutiveErrors = 0;
            c5InBackoff = false;
        } else if (c5St == C5ScanStatus::Aborted) {
            file.close();
            return;
        } else {
            if (c5ConsecutiveErrors < 255) c5ConsecutiveErrors++;
            padprintf("C5+ warn: %s\n", c5ScanStatusToStr(c5St));
            if (c5ConsecutiveErrors >= 3) {
                C5CompanionInfo reprobeInfo;
                C5ScanStatus reprobeSt =
                    c5Session.probe(reprobeInfo, C5P_PROBE_TIMEOUT_MS, c5CancelCb, this);
                if (reprobeSt == C5ScanStatus::Ok && reprobeInfo.valid && reprobeInfo.supports5g) {
                    c5ConsecutiveErrors = 0;
                    c5InBackoff = false;
                } else if (reprobeSt == C5ScanStatus::Aborted) {
                    file.close();
                    return;
                } else {
                    c5InBackoff = true;
                    c5BackoffUntilMs = millis() + C5_REPROBE_BACKOFF_MS;
                    padprintln("C5+ paused 30s");
                }
            }
        }
        if (scanWiFi) vTaskDelay(120 / portTICK_PERIOD_MS);
    }
#endif

    if (scanBLE) {
        if (!bleInitialized || pBLEScan == nullptr) {
            if (!BLEDevice::init("")) {
                Serial.println(" Failed to init BLE");
                file.close();
                vTaskDelay(500 / portTICK_PERIOD_MS);
                return;
            }
            pBLEScan = BLEDevice::getScan();
            pBLEScan->setActiveScan(true);
            pBLEScan->setInterval(SCAN_INT);
            pBLEScan->setWindow(SCAN_WINDOW);
            bleInitialized = true;
        }
        if (pBLEScan->isScanning()) {
            pBLEScan->stop();
            vTaskDelay(50 / portTICK_PERIOD_MS);
        }

        BLEScanResults foundDevices;

        foundDevices = pBLEScan->getResults(scanTime * 1000, false);

        int count = foundDevices.getCount();
        bleFound = count;
        if (count == 0) {
            pBLEScan->clearResults();
            vTaskDelay(150 / portTICK_PERIOD_MS);
            goto scan_summary;
        }

        // Bluetooth Rows
        // [BD_ADDR],[Device Name],[Capabilities],[First timestamp seen],[Channel],[Frequency],
        // [RSSI],[Latitude],[Longitude],[Altitude],[Accuracy],[RCOIs],[MfgrId],[Type]
        // Example: 63:56:ac:c4:d4:30,,Misc [LE],2018-08-03 18:14:12,0,,
        // -67,37.76090571,-122.44877987,104,49.3120002746582,,72,BLE

        int deviceIndex = 0;
        for (int i = 0; i < count; i++) {
            const NimBLEAdvertisedDevice *device = foundDevices.getDevice(i);
            if (!device) continue;

            String address;
            String name;
            int rssi = 0;
            uint16_t manufacturerId = 0;

            try {
                address = device->getAddress().toString().c_str();
                name = device->getName().c_str();
                rssi = device->getRSSI();

                if (device->haveManufacturerData()) {
                    std::string mfgData = device->getManufacturerData();
                    if (!mfgData.empty() && mfgData.length() >= 2) {
                        manufacturerId = (uint16_t(mfgData[1]) << 8) | uint16_t(mfgData[0]);
                    }
                }
            } catch (...) { continue; }

            // Check if MAC was already found in this session
            enforceRegisteredMACLimit();
            uint64_t macKey = 0;
            bool macKeyOk = parseMacToU64(address, macKey);
            if (!macKeyOk || registeredMACs.find(macKey) == registeredMACs.end()) {
                if (macKeyOk) registeredMACs.insert(macKey); // Adds MAC to cache

                char buffer[512];
                char manufacturerIdStr[8] = "";
                if (manufacturerId != 0) {
                    snprintf(manufacturerIdStr, sizeof(manufacturerIdStr), "%04X", manufacturerId);
                }
                snprintf(
                    buffer,
                    sizeof(buffer),
                    "%s,\"%s\",Misc [BLE],%04d-%02d-%02d %02d:%02d:%02d,0,,%d,%f,%f,%f,%f,,%s,BLE\n",
                    address.c_str(),
                    name.c_str(),
                    gps.date.year(),
                    gps.date.month(),
                    gps.date.day(),
                    gps.time.hour(),
                    gps.time.minute(),
                    gps.time.second(),
                    rssi,
                    gps.location.lat(),
                    gps.location.lng(),
                    gps.altitude.meters(),
                    gps.hdop.hdop() * 1.0,
                    manufacturerIdStr
                );
                file.print(buffer);

                // Check for alert
                checkForAlert(address, "BLE", name);

                bluetoothDeviceCount++;
            }

            if ((deviceIndex++ & 0x1F) == 0) vTaskDelay(1);
        }

        pBLEScan->clearResults();
        vTaskDelay(20 / portTICK_PERIOD_MS);
    }

scan_summary:
#if BRUCE_HAS_C5_WARDRIVING
    if (scanWiFi || scanBLE || scanC5) {
        String summary = "Scan done.";
        if (scanWiFi) summary += " WiFi: " + String(networksFound);
        if (scanC5) summary += " 5G: " + String(c5Found);
        if (scanBLE) summary += " BLE: " + String(bleFound);
        padprintln(summary);
    }
#else
    if (scanWiFi || scanBLE) {
        String summary = "Scan done.";
        if (scanWiFi) summary += " WiFi: " + String(networksFound);
        if (scanBLE) summary += " BLE: " + String(bleFound);
        padprintln(summary);
    }
#endif

    file.close();
}

void Wardriving::enforceRegisteredMACLimit() {
    if (registeredMACs.size() < MAX_REGISTERED_MACS) return;

    registeredMACs.clear();
    macCacheClears++;
    padprintln("MAC cache cleared to prevent heap overflow");
}

int Wardriving::scanWiFiNetworks() {
    wifiConnected = true;
    int network_amount = WiFi.scanNetworks();
    return network_amount;
}

void Wardriving::loadAlertMACs() {
    FS *fs;
    if (!getFsStorage(fs)) return;

    if (!(*fs).exists("/BruceWardriving")) (*fs).mkdir("/BruceWardriving");

    if ((*fs).exists("/BruceWardriving/alert.txt")) {
        File alertFile = (*fs).open("/BruceWardriving/alert.txt", FILE_READ);
        if (alertFile) {
            while (alertFile.available()) {
                String line = alertFile.readStringUntil('\n');
                line.trim();
                if (line.length() > 0 && !line.startsWith("#")) {
                    // Convert to lowercase for consistent comparison
                    line.toLowerCase();
                    alertMACs.insert(line);
                }
            }
            alertFile.close();
            if (alertMACs.size() > 0) { padprintln("Loaded " + String(alertMACs.size()) + " alert MACs"); }
        }
    } else {
        // Create sample alert file
        File alertFile = (*fs).open("/BruceWardriving/alert.txt", FILE_WRITE);
        if (alertFile) {
            alertFile.println("# Alert MAC addresses - one per line");
            alertFile.println("# Lines starting with # are comments");
            alertFile.println("# Example:");
            alertFile.println("# aa:bb:cc:dd:ee:ff");
            alertFile.close();
        }
    }
}

void Wardriving::create_filename() {
    char timestamp[20];
    sprintf(
        timestamp,
        "%02d%02d%02d_%02d%02d%02d",
        gps.date.year() % 100,
        gps.date.month() % 100,
        gps.date.day() % 100,
        gps.time.hour() % 100,
        gps.time.minute() % 100,
        gps.time.second() % 100
    );
    filename = String(timestamp) + "_wardriving.csv";
}

void Wardriving::releasePins() {
    gpsPinState = uartReleaseSpiPins(bruceConfigPins.gps_bus.rx, bruceConfigPins.gps_bus.tx, true);
}

void Wardriving::checkForAlert(const String &macAddress, const String &deviceType, const String &deviceName) {
    String macLower = macAddress;
    macLower.toLowerCase();

    if (alertMACs.find(macLower) != alertMACs.end()) {
        String alertMsg = "ALERT: " + deviceType + " found!";
        if (deviceName.length() > 0) { alertMsg += " Name: " + deviceName; }
        alertMsg += " MAC: " + macAddress;

        foundMACAddressCount++;

        displayError(alertMsg.c_str());

        // Brief delay to make alert visible
        vTaskDelay(2000 / portTICK_PERIOD_MS);
    }
}

void Wardriving::restorePins() { uartRestoreSpiPins(gpsPinState); }
