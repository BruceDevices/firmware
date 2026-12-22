#include "utils.h"
#if defined(DISPLAY_DEVICE_CYD_3248W535C) && defined(TOUCH_CTRL_AXS15231B)
#include "display.h"
#endif
#include "core/wifi/wifi_common.h" //to return MAC addr
#include "scrollableTextArea.h"
#include <Preferences.h>
#include <globals.h>

/*********************************************************************
**  Function: backToMenu
**  sets the global var to be be used in the options second parameter
**  and returnToMenu will be user do handle the breaks of all loops

when using loopfunctions with an option to "Back to Menu", use:

add this option:
    options.push_back({"Main Menu", [=]() { backToMenu(); }});

while(1) {
    if(returnToMenu) break; // stop this loop and return to the previous loop

    ...
    loopOptions(options);
    ...
}
*/

void backToMenu() { returnToMenu = true; }

void addOptionToMainMenu() {
    returnToMenu = false;
    options.push_back({"Main Menu", backToMenu});
}

/***************************************************************************************
** Function name: getBattery()
** Description:   Returns the battery value from 1-100
***************************************************************************************/
int getBattery() {
    // Fuel gauge IC (GAUGE_*) or analog divider (ANALOG_BAT_PIN), see hal/power/gauge.*
    int percent = hal_gauge_get_percent();
    if (percent < 0) return 0;
    return (percent == 0) ? 1 : percent;
}

void updateClockTimezone() {
    timeClient.begin();
    timeClient.update();

    timeClient.setTimeOffset(bruceConfig.tmz * 3600);

    localTime = timeClient.getEpochTime() + (bruceConfig.dst ? 3600 : 0);

#if defined(HAS_RTC)
    struct tm *timeinfo = localtime(&localTime);
    RTC_TimeTypeDef TimeStruct;
    TimeStruct.Hours = timeinfo->tm_hour;
    TimeStruct.Minutes = timeinfo->tm_min;
    TimeStruct.Seconds = timeinfo->tm_sec;
    _rtc.SetTime(&TimeStruct);
    updateTimeStr(_rtc.getTimeStruct());
#else
    rtc.setTime(localTime);
    updateTimeStr(rtc.getTimeStruct());
    clock_set = true;
#endif
    // Update Internal clock to system time
    struct timeval tv = {.tv_sec = localTime};
    settimeofday(&tv, nullptr);
}

#if !defined(HAS_RTC)
// --- Persistent software clock (boards without an RTC chip) ---
// Boards without an RTC lose a set time on a full power-off. Periodically save
// the current epoch to NVS and restore it on boot, so the clock comes back
// close to correct (it re-syncs exactly via NTP/GPS when available). NVS (not
// the user filesystem) so it survives FS reformats and custom partition layouts.
#define CLOCK_PERSIST_NS "clock"
#define CLOCK_PERSIST_KEY "epoch"
#define CLOCK_PERSIST_INTERVAL_MS 300000 // 5 min: bounds NVS wear, <=5 min drift after power loss

static void time_persist_task(void *param) {
    Preferences prefs;
    uint32_t last_write_ms = 0;
    bool saved = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(60000)); // wake every minute
        if (!clock_set) continue;
        // Save promptly the first time the clock is set, then at most every 5 min.
        if (saved && (millis() - last_write_ms) < CLOCK_PERSIST_INTERVAL_MS) continue;
        if (prefs.begin(CLOCK_PERSIST_NS, false)) {
            prefs.putULong(CLOCK_PERSIST_KEY, (uint32_t)rtc.getEpoch());
            prefs.end();
            last_write_ms = millis();
            saved = true;
        }
    }
}

// Restore the last-saved time from NVS (if plausible) and start the periodic
// save task. Call once from init_clock() on boards without an RTC.
void restorePersistedClock() {
    Preferences prefs;
    if (prefs.begin(CLOCK_PERSIST_NS, true)) { // read-only
        uint32_t epoch = prefs.getULong(CLOCK_PERSIST_KEY, 0);
        prefs.end();
        if (epoch > 1735689600UL) { // sanity: only restore a plausible time (after 2025-01-01)
            rtc.setTime((unsigned long)epoch);
            clock_set = true;
            struct timeval tv = {.tv_sec = (time_t)epoch};
            settimeofday(&tv, nullptr);
        }
    }
    xTaskCreate(time_persist_task, "clockSave", 4096, NULL, 1, NULL);
}
#endif

void updateTimeStr(struct tm timeInfo) {
    if (bruceConfig.clock24hr) {
        // Use 24 hour format
        snprintf(
            timeStr, sizeof(timeStr), "%02d:%02d:%02d", timeInfo.tm_hour, timeInfo.tm_min, timeInfo.tm_sec
        );
    } else {
        // Use 12 hour format with AM/PM
        int hour12 = (timeInfo.tm_hour == 0)   ? 12
                     : (timeInfo.tm_hour > 12) ? timeInfo.tm_hour - 12
                                               : timeInfo.tm_hour;
        const char *ampm = (timeInfo.tm_hour < 12) ? "AM" : "PM";

        snprintf(
            timeStr, sizeof(timeStr), "%02d:%02d:%02d %s", hour12, timeInfo.tm_min, timeInfo.tm_sec, ampm
        );
    }
}

void showDeviceInfo() {
    ScrollableTextArea area = ScrollableTextArea("DEVICE INFO");

    area.addLine("Bruce Version: " + String(BRUCE_VERSION));
    area.addLine("EEPROM size: " + String(EEPROMSIZE));
    area.addLine("");
    area.addLine("[MEMORY]");
    area.addLine("Total heap: " + formatBytes(ESP.getHeapSize()));
    area.addLine("Free heap: " + formatBytes(ESP.getFreeHeap()));
    if (psramFound()) {
        area.addLine("Total PSRAM: " + formatBytes(ESP.getPsramSize()));
        area.addLine("Free PSRAM: " + formatBytes(ESP.getFreePsram()));
    }
    area.addLine("");
    area.addLine("[NETWORK]");
    area.addLine("MAC addr: " + String(WiFi.macAddress()));
    String localIP = WiFi.localIP().toString();
    String softAPIP = WiFi.softAPIP().toString();
    String ipStatus = (WiFi.isConnected()) ? (localIP != "0.0.0.0"    ? localIP
                                              : softAPIP != "0.0.0.0" ? softAPIP
                                                                      : "No valid IP")
                                           : "Not connected";
    area.addLine("IP address: " + ipStatus);
    area.addLine("");
    area.addLine("[STORAGE]");
    area.addLine("LittleFS total: " + formatBytes(LittleFS.totalBytes()));
    area.addLine("LittleFS used: " + formatBytes(LittleFS.usedBytes()));
    area.addLine("LittleFS free: " + formatBytes(LittleFS.totalBytes() - LittleFS.usedBytes()));
    area.addLine("");
    area.addLine("SD Card total: " + formatBytes(SD.totalBytes()));
    area.addLine("SD Card used: " + formatBytes(SD.usedBytes()));
    area.addLine("SD Card free: " + formatBytes(SD.totalBytes() - SD.usedBytes()));
    area.addLine("");

#ifndef USE_DUMMY_TFT
    area.addLine("[SCREEN]");
    area.addLine("Rotation: " + String(bruceConfigPins.rotation));
    area.addLine("Width: " + String(tftWidth) + "px");
    area.addLine("Height: " + String(tftHeight) + "px");
    area.addLine("Brightness: " + String(bruceConfig.bright) + "%");
    area.addLine("");
#endif

    area.addLine("[GPIO]");
    area.addLine("GROVE_SDA: " + String(bruceConfigPins.i2c_bus.sda));
    area.addLine("GROVE_SCL: " + String(bruceConfigPins.i2c_bus.scl));
    area.addLine("SYS_I2C_SDA: " + String(bruceConfigPins.sys_i2c.sda));
    area.addLine("SYS_I2C_SCL: " + String(bruceConfigPins.sys_i2c.scl));
    area.addLine("SERIAL TX: " + String(bruceConfigPins.uart_bus.tx));
    area.addLine("SERIAL RX: " + String(bruceConfigPins.uart_bus.rx));
    area.addLine("IR TX: " + String(bruceConfigPins.irTx));
    area.addLine("IR RX: " + String(bruceConfigPins.irRx));
    area.addLine("");

    auto addSpiBusLine = [&](const char *label, const BruceConfigPins::SPIPins &bus) {
        area.addLine(
            String(label) + ": " + String(bus.miso) + ", " + String(bus.mosi) + ", " + String(bus.sck) +
            ", " + String(bus.cs) + ", " + String(bus.io0) + ", " + String(bus.io2)
        );
    };
    area.addLine("SPI buses: MI, MO, SCK, CS, IO0, IO2");
    addSpiBusLine("Default", bruceConfigPins.outer_bus);
    addSpiBusLine("CC1101", bruceConfigPins.CC1101_bus);
    addSpiBusLine("nRF24", bruceConfigPins.NRF24_bus);
    addSpiBusLine("PN532", bruceConfigPins.PN532_bus);
    addSpiBusLine("SDCard", bruceConfigPins.SDCARD_bus);
#if !defined(LITE_VERSION)
    addSpiBusLine("ST25R", bruceConfigPins.ST25R_bus);
    addSpiBusLine("W5500", bruceConfigPins.W5500_bus);
    addSpiBusLine("LoRa", bruceConfigPins.LoRa_bus);
#endif
    area.addLine("");

    area.addLine("[BAT]");
    area.addLine("Charge: " + String(getBattery()) + "%");
    DeviceGaugeInfo gi;
    if (hal_gauge_get_info(gi)) {
#ifdef BQ27220_I2C_ADDRESS
        area.addLine("BQ27220 ADDR: " + String(BQ27220_I2C_ADDRESS));
#endif
        area.addLine("Curr Capacity: " + String(gi.remain_cap_mah) + "mAh");
        area.addLine("Full Capacity: " + String(gi.full_cap_mah) + "mAh");
        area.addLine("Design Capacity: " + String(gi.design_cap_mah) + "mAh");
        area.addLine("Charging: " + String(gi.charging));
        area.addLine("Charging Voltage: " + String(((double)gi.charging_mv / 1000.0)) + "V");
        area.addLine("Charging Current: " + String(gi.charging_ma) + "mA");
        area.addLine(
            "Time to Empty: " + String((gi.time_to_empty_min / 1440)) + " days " +
            String(((gi.time_to_empty_min % 1440) / 60)) + " hrs " +
            String(((gi.time_to_empty_min % 1440) % 60)) + " mins"
        );
        area.addLine("Avg Power Use: " + String(gi.avg_power_mw) + "mW");
        area.addLine("Voltage: " + String(((double)gi.volt_mv / 1000.0)) + "V");
        area.addLine("Raw Voltage: " + String(gi.volt_raw_mv) + "mV");
        area.addLine("Curr Current: " + String(gi.curr_instant_ma) + "mA");
        area.addLine("Avg Current: " + String(gi.curr_average_ma) + "mA");
        area.addLine("Raw Current: " + String(gi.curr_raw_ma) + "mA");
    }

    area.show();
}

#if defined(HAS_TOUCH)
/*********************************************************************
** Function: touchHeatMap
** Touchscreen Mapping, include this function after reading the touchPoint
**********************************************************************/
void touchHeatMap(struct BruceTouchPoint t) {
    int third_x = tftWidth / 3;
    int third_y = tftHeight / 3;

#if defined(DISPLAY_DEVICE_CYD_3248W535C) && defined(TOUCH_CTRL_AXS15231B)
    // Match TouchFooter's bounds, even when menu pages disable the body zones.
    if (guitionFourKeyFooter && t.y >= tftHeight - 1) {
        const int cell = tftWidth / 4;
        if (t.x < cell) PrevPress = true;
        else if (t.x < 2 * cell) SelPress = true;
        else if (t.x < 3 * cell) NextPress = true;
        else EscPress = true;
        return;
    }
#endif
    // The default footer band reads as PREV/SEL/NEXT.
    // Everything above it is opt-out via touchZoneOutsideFooterEnabled, so a screen that wants to
    // hit-test raw taps itself (see loopOptions()) can turn zone-reading off without losing the footer.
    if (t.y <= tftHeight && !touchZoneOutsideFooterEnabled) return;

    if (t.x > third_x * 0 && t.x < third_x * 1) PrevPress = true;
    if (t.x > third_x * 1 && t.x < third_x * 2 && ((t.y > third_y && t.y < third_y * 2) || t.y > tftHeight))
        SelPress = true;
    if (t.x > third_x * 2 && t.x < third_x * 3 && t.y > third_y) NextPress = true;
    if (t.x > third_x * 2 && t.x < third_x * 3 && t.y < third_y) EscPress = true;
    if (t.x > third_x * 1 && t.x < third_x * 2 && t.y < third_y) UpPress = true;
    if (t.x > third_x * 1 && t.x < third_x * 2 && t.y > third_y * 2 && t.y < third_y * 3) DownPress = true;
    /*
                        Touch area Map
                ________________________________ 0
                |         |   UP    |   Esc   |
                |         |_________|_________|_> third_y
                |         |   Sel   |         |
                |  Prev   |_________|  Next   |_> third_y*2
                |         |  Down   |         |
                |_________|_________|_________|_> third_y*3
                |__Prev___|___Sel___|__Next___| 20 pixel touch area where the touchFooter is drawn
                0         L third_x |         |
                                    Lthird_x*2|
                                              Lthird_x*3
    */
}

#endif

String getOptionsJSON() {
    String menutype = "regular_menu";
    if (menuOptionType == 0) menutype = "main_menu";
    else if (menuOptionType == 1) menutype = "sub_menu";

    String response = "{\"width\":" + String(tftWidth) + ", \"height\":" + String(tftHeight) +
                      ",\"menu\":\"" + menutype + "\",\"menu_title\":\"" + menuOptionLabel +
                      "\", \"options\":[";
    int i = 0;
    int sel = 0;
    for (auto opt : options) {
        response += "{\"n\":" + String(i) + ",\"label\":\"" + opt.label + "\"}";
        if (opt.hovered) sel = i;
        i++;
        if (i < options.size()) response += ",";
    }
    response += "], \"active\":" + String(sel) + "}";
    return response;
}

/*********************************************************************
** Function: i2c_bulk_write
** Sends múltiple registers via I2C using a compact table.
   bulk_data example..
   const uint8_t bulk_data[] = {
      2, 0x00, 0x00,       // <- datalen = 2, reg = 0x00, data = 0x00
      3, 0x01, 0x00, 0x02, // <- datalen = 3, reg = 0x01, data = 0x00, 0x02
      0 };                 // <- datalen 0 is end of data.
**********************************************************************/
void i2c_bulk_write(TwoWire *wire, uint8_t addr, const uint8_t *bulk_data) {
    const uint8_t *p = bulk_data;
    while (true) {
        uint8_t datalen = *p++;
        if (datalen == 0) { break; } // --- end of table ---
        uint8_t reg = *p++;
        wire->beginTransmission(addr);
        wire->write(reg);
        for (uint8_t i = 0; i < datalen - 1; i++) { wire->write(*p++); }
        uint8_t error = wire->endTransmission();
        if (error != 0) { log_e("I2C Write error %d", error); }
        delay(1);
    }
}

String formatTimeDecimal(uint32_t totalMillis) {
    uint16_t minutes = totalMillis / 60000;
    float seconds = (totalMillis % 60000) / 1000.0;

    char buffer[16];
    snprintf(buffer, sizeof(buffer), "%02d:%06.3f", minutes, seconds);
    return String(buffer);
}

void printMemoryUsage(const char *msg) {
    Serial.printf(
        "%s:\nPSRAM: [Free: %lu, max alloc: %lu],\nRAM: [Free: %lu, "
        "max alloc: %lu]\n\n",
        msg,
        ESP.getFreePsram(),
        ESP.getMaxAllocPsram(),
        ESP.getFreeHeap(),
        ESP.getMaxAllocHeap()
    );
}

String repeatString(int length, String character) {
    String result = "";
    for (int i = 0; i < length; i++) { result += character; }
    return result;
}

String formatBytes(uint64_t bytes) {
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unitIndex = 0;
    float size = bytes;

    while (size >= 1024.0 && unitIndex < 4) {
        size /= 1024.0;
        unitIndex++;
    }

    if (unitIndex == 0) {
        return String(bytes) + " " + units[unitIndex];
    } else {
        return String(size, 2) + " " + units[unitIndex];
    }
}
