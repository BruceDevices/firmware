#include "settings_commands.h"
#include <globals.h>

uint32_t settingsCallback(cmd *c) {
    Command cmd(c);

    Argument setting_name_arg = cmd.getArgument("setting_name");
    Argument setting_value_arg = cmd.getArgument("setting_value");
    String setting_name = setting_name_arg.getValue();
    String setting_value = setting_value_arg.getValue();
    setting_name.trim();
    setting_value.trim();

    JsonDocument jsonDoc = bruceConfig.toJson();
    JsonObject setting = jsonDoc.as<JsonObject>();

    if (setting_name.length() == 0 && setting_value.length() == 0) {
        // no args, just prints current config
        serializeJsonPretty(jsonDoc, Serial);
        serialDevice->println("");
        return true;
    }

    // Pin/device settings live in bruceConfigPins, which is not part of
    // bruceConfig.toJson(); handle them before the bruceConfig whitelist check
    // below (otherwise they are wrongly rejected as "Invalid field name").
    {
        bool isPinField = true;
        if (setting_name == "bleName") bruceConfigPins.setBleName(setting_value);
        else if (setting_name == "irTx") bruceConfigPins.setIrTxPin(setting_value.toInt());
        else if (setting_name == "irTxRepeats")
            bruceConfigPins.setIrTxRepeats(static_cast<uint8_t>(setting_value.toInt()));
        else if (setting_name == "irRx") bruceConfigPins.setIrRxPin(setting_value.toInt());
        else if (setting_name == "rfTx") bruceConfigPins.setRfTxPin(setting_value.toInt());
        else if (setting_name == "rfRx") bruceConfigPins.setRfRxPin(setting_value.toInt());
        else if (setting_name == "rfModule")
            bruceConfigPins.setRfModule(static_cast<RFModules>(setting_value.toInt()));
        else if (setting_name == "rfFreq") bruceConfigPins.setRfFreq(setting_value.toFloat());
        else if (setting_name == "rfFxdFreq") bruceConfigPins.setRfFxdFreq(setting_value.toInt());
        else if (setting_name == "rfScanRange") bruceConfigPins.setRfScanRange(setting_value.toInt());
        else if (setting_name == "rfidModule")
            bruceConfigPins.setRfidModule(static_cast<RFIDModules>(setting_value.toInt()));
        else isPinField = false;
        if (isPinField) {
            serialDevice->println(setting_name + " = " + setting_value);
            return true;
        }
    }

    if (setting[setting_name].isNull()) {
        serialDevice->println("Invalid field name: " + setting_name);
        return false;
    }

    if (setting_value.length() == 0) {
        serialDevice->print(setting_name + " = ");
        serialDevice->println(setting[setting_name].as<String>());
        return true;
    }

    // TODO: improve this logic and move to BruceConfig
    if (setting_name == "priColor") bruceConfig.setUiColor(setting_value.toInt());
    if (setting_name == "rot") bruceConfigPins.setRotation(setting_value.toInt());
    if (setting_name == "dimmerSet") bruceConfig.setDimmer(setting_value.toInt());
    if (setting_name == "bright") bruceConfig.setBright(setting_value.toInt());
    if (setting_name == "tmz") bruceConfig.setTmz(setting_value.toFloat());
    if (setting_name == "soundEnabled") bruceConfig.setSoundEnabled(setting_value.toInt());
    if (setting_name == "wifiAtStartup") bruceConfig.setWifiAtStartup(setting_value.toInt());
    if (setting_name == "wifiCountryCode") {
        if (!bruceConfig.setWifiCountryCode(setting_value)) {
            serialDevice->println("Invalid or unsupported WiFi country code: " + setting_value);
            return false;
        }
        serialDevice->println(
            "wifiCountryCode = " + bruceConfig.wifiCountryCode + " (reboot required)"
        );
        return true;
    }
    if (setting_name == "wifiChannelStart" || setting_name == "wifiChannelCount") {
        int value = setting_value.toInt();
        if (value < 1 || value > 14) {
            serialDevice->println("Invalid WiFi channel value; expected 1-14");
            return false;
        }
        uint8_t start = setting_name == "wifiChannelStart"
                            ? static_cast<uint8_t>(value)
                            : bruceConfig.wifiChannelStart;
        uint8_t count = setting_name == "wifiChannelCount"
                            ? static_cast<uint8_t>(value)
                            : bruceConfig.wifiChannelCount;
        if (!bruceConfig.setWifiChannelRange(start, count)) {
            serialDevice->println("Invalid WiFi 2.4 GHz channel range: " + String(start) + "," + String(count));
            return false;
        }
        serialDevice->println(
            "wifiChannelStart/count = " + String(start) + "/" + String(count) + " (reboot required)"
        );
        return true;
    }
    if (setting_name == "wifiTxPowerDbm") {
        int powerDbm = setting_value.toInt();
        if (powerDbm < 2 || powerDbm > 20 ||
            !bruceConfig.setWifiTxPowerDbm(static_cast<uint8_t>(powerDbm))) {
            serialDevice->println("Invalid WiFi TX power; expected 2-20 dBm");
            return false;
        }
        serialDevice->println(
            "wifiTxPowerDbm = " + String(bruceConfig.wifiTxPowerDbm) + " (reboot required)"
        );
        return true;
    }
    if (setting_name == "webUI") {
        bruceConfig.setWebUICreds(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wifiAp") {
        bruceConfig.setWifiApCreds(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wifi") {
        bruceConfig.addWifiCredential(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wigleBasicToken") bruceConfig.setWigleBasicToken(setting_value);
    if (setting_name == "wdgwarsApiKey") bruceConfig.setWdgwarsApiKey(setting_value);
    if (setting_name == "devMode") bruceConfig.setDevMode(setting_value.toInt());
    if (setting_name == "disabledMenus") bruceConfig.addDisabledMenu(setting_value);

    return true;
}

uint32_t factoryResetCallback(cmd *c) {
    bruceConfig.factoryReset();
    serialDevice->println("Factory reset done");
    return true;
}

void createSettingsCommands(SimpleCLI *cli) {
    cli->addCommand("factory_reset", factoryResetCallback);

    Command cmd = cli->addCommand("set/tings", settingsCallback);
    cmd.addPosArg("setting_name", "");
    cmd.addPosArg("setting_value", "");
}
