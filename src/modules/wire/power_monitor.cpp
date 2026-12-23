#include "power_monitor.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "hal/power/gauge.h"
#include "hal/power/pmic.h"

void power_monitor_setup() {
    tft.fillScreen(bruceConfig.bgColor);
    unsigned long lastDraw = 0;

    for (;;) {
        if (millis() - lastDraw >= 1000) {
            lastDraw = millis();
            drawMainBorderWithTitle("Power Monitor");
            DeviceGaugeInfo info;
            bool hasInfo = hal_gauge_get_info(info);
            int percent = hal_gauge_get_percent();
            bool charging = hal_gauge_is_charging();
            bool chargeDone = hal_pmic_is_charge_done();

            int y = BORDER_PAD_Y + FM * LH + 8;
            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            tft.setTextSize(FM);

            char line[48];
            snprintf(line, sizeof(line), "Charge: %d%% %s", percent < 0 ? 0 : percent,
                     chargeDone ? "(full)" : (charging ? "(charging)" : ""));
            tft.setCursor(12, y);
            tft.print(line);
            y += LH * FM + 4;

            // Percent bar
            int barW = tftWidth - 24;
            tft.drawRect(12, y, barW, 10, bruceConfig.priColor);
            int fillW = barW * min(max(percent, 0), 100) / 100 - 4;
            if (fillW > 0) tft.fillRect(14, y + 2, fillW, 6, bruceConfig.priColor);
            y += 16;

            tft.setTextSize(FP);
            auto row = [&](const String &text) {
                tft.setCursor(12, y);
                tft.print(text);
                y += LH * FP + 3;
            };

            if (hasInfo) {
                snprintf(line, sizeof(line), "Voltage: %.2f V", info.volt_mv / 1000.0f);
                row(line);
                snprintf(line, sizeof(line), "Current: %d mA (avg)", (int)info.curr_average_ma);
                row(line);
                if (charging) {
                    snprintf(line, sizeof(line), "Charging at: %d mA", (int)info.charging_ma);
                    row(line);
                }
                snprintf(line, sizeof(line), "Capacity: %u / %u mAh", (unsigned)info.remain_cap_mah,
                         (unsigned)info.design_cap_mah);
                row(line);
                if (!charging && info.time_to_empty_min > 0) {
                    snprintf(line, sizeof(line), "Time to empty: %u:%02u", (unsigned)(info.time_to_empty_min / 60),
                             (unsigned)(info.time_to_empty_min % 60));
                    row(line);
                }
                snprintf(line, sizeof(line), "Avg power: %u mW", (unsigned)info.avg_power_mw);
                row(line);
            } else {
                row("No fuel-gauge IC readings");
            }

            // PMIC side (charger settings/status)
            int pmicMv = hal_pmic_get_batt_voltage_mv();
            if (pmicMv > 0) {
                snprintf(line, sizeof(line), "PMIC batt: %.2f V", pmicMv / 1000.0f);
                row(line);
            }
            int sysMv = hal_pmic_get_system_voltage_mv();
            if (sysMv > 0) {
                snprintf(line, sizeof(line), "PMIC sys: %.2f V", sysMv / 1000.0f);
                row(line);
            }
            int inMa = hal_pmic_get_input_current_limit_ma();
            int chgMa = hal_pmic_get_charger_constant_curr_ma();
            if (inMa > 0 || chgMa > 0) {
                snprintf(line, sizeof(line), "Input limit: %d mA  Charge: %d mA", inMa, chgMa);
                row(line);
            }
            int ntc = hal_pmic_get_ntc_percent();
            if (ntc >= 0) {
                snprintf(line, sizeof(line), "NTC sensor: %d%%", ntc);
                row(line);
            }

            tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
            tft.setCursor(12, tftHeight - BORDER_PAD_Y - LH * FP - 2);
            tft.print("[ESC] Back");
        }

        if (check(EscPress) || check(SelPress)) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    tft.fillScreen(bruceConfig.bgColor);
}
