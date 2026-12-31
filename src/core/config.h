#ifndef __BRUCE_CONFIG_H__
#define __BRUCE_CONFIG_H__

#include "theme.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <map>
#include <precompiler_flags.h>
#include <set>
#include <vector>

// Most panels want the framebuffer inverted; boards whose panel does not
// (e.g. the LilyGO T4 ILI9341) can override this default from their build flags.
#ifndef DEFAULT_COLOR_INVERTED
#define DEFAULT_COLOR_INVERTED 1
#endif

// Seconds of inactivity before the screen dims; 0 disables it. E-paper boards set 0:
// the glass stays readable with no power, and a dimmed screen swallows the next press.
#ifndef DEFAULT_DIMMER_SET
#define DEFAULT_DIMMER_SET 60
#endif

enum EvilPortalPasswordMode { FULL_PASSWORD = 0, FIRST_LAST_CHAR = 1, HIDE_PASSWORD = 2, SAVE_LENGTH = 3 };

// SubGHz wardriver capture modes. Hop walks 433/315/868/915 at the slow dwell,
// Fast hop shortens the dwell, Wideband uses a wider filter and a squelch.
enum WardriverMode : uint8_t { WR_MODE_HOP = 0, WR_MODE_FAST_HOP = 1, WR_MODE_WIDEBAND = 2 };

// How the main menu presents the modules:
// CAROUSEL shows one big icon at a time, GRID exposes every module as a selectable cell
enum MainMenuStyle { MAIN_MENU_CAROUSEL = 0, MAIN_MENU_GRID = 1 };

class BruceConfig : public BruceTheme {
public:
    struct WiFiCredential {
        String ssid;
        String pwd;
    };
    struct Credential {
        String user;
        String pwd;
    };
    struct QrCodeEntry {
        String menuName;
        String content;
    };
    struct EvilPortalEndpoints {
        String getCredsEndpoint;
        String setSsidEndpoint;
        bool showEndpoints;
        bool allowSetSsid;
        bool allowGetCreds;
    };

    const char *filepath = "/bruce.conf";

    //  Settings
    int dimmerSet = DEFAULT_DIMMER_SET;
    int bright = 100;
    bool automaticTimeUpdateViaNTP = true;
    float tmz = 0;
    bool dst = false;
    bool clock24hr = true;
    int soundEnabled = 1;
    int soundVolume = 100;
    int wifiAtStartup = 0;
    int instantBoot = 0;
    String keyboardLang = "QWERTY"; // "QWERTY" | "AZERTY" | "QWERTZ"

#ifdef HAS_RGB_LED
    // Led
    int ledBright = 50;
    uint32_t ledColor = 0x960064;
    int ledEnabled = 1;
    int backLedEnabled = 1; // REAPER: rear red LED rail (AW9523 IO_EXP_LOGO pin)
    int ledBlinkEnabled = 1;
    int ledEffect = 0;
    int ledEffectSpeed = 5;
    int ledEffectDirection = 1;
#endif

    // RF wardriver. These four used to be constants in the wardriver page.
    // They are read on every hop, so they live here as plain settings; they are
    // not persisted to bruce.conf yet.
    float rfWardriverFreq = 433.92f;      // frequency to listen on
    uint32_t rfWardriverDedupeMs = 30000; // ignore an identical signal this long (0 = off)
    uint8_t rfWardriverMinPulses = 16;    // shorter bursts are noise, not a remote
    WardriverMode rfWardriverMode = WR_MODE_HOP;

    void setWardriverFreq(float mhz) { rfWardriverFreq = mhz; }
    void setWardriverDedupeMs(uint32_t ms) { rfWardriverDedupeMs = ms; }
    void setWardriverMinPulses(uint8_t n) { rfWardriverMinPulses = n; }
    void setWardriverMode(uint8_t m) { rfWardriverMode = (WardriverMode)(m % 3); }

    // Wifi
    Credential webUI = {"admin", "bruce"};
    std::vector<String> webUISessions = {}; // FIFO queue of session tokens
    WiFiCredential wifiAp = {"BruceNet", "brucenet"};
    std::map<String, String> wifi = {};
    std::set<String> evilWifiNames = {};
    String wifiMAC = ""; //@IncursioHack
    bool TerminalLog = true;

    // EvilPortal
    EvilPortalEndpoints evilPortalEndpoints = {"/creds", "/ssid", true, true, true};
    EvilPortalPasswordMode evilPortalPasswordMode = FULL_PASSWORD;
    String evilPortalGatewayIp = "172.0.0.1";

    void setWifiMAC(const String &mac) {
        wifiMAC = mac;
        saveFile(); // opcional, para salvar imediatamente
    }

    // RFID
    std::set<String> mifareKeys = {};

    // Misc
    String startupApp = "";
    String startupAppJSInterpreterFile = "";
    String wigleBasicToken = "";
    String wdgwarsApiKey = "your 64-char hex key from wdgwars.pl/profile";
    int devMode = 0;

    int colorInverted = DEFAULT_COLOR_INVERTED;
    int mainMenuStyle = MAIN_MENU_CAROUSEL;
    int badUSBBLEKeyboardLayout = 0;
    uint16_t badUSBBLEKeyDelay = 10;
    bool badUSBBLEShowOutput = true;

    std::vector<String> disabledMenus = {};

    std::vector<QrCodeEntry> qrCodes = {
        {"Bruce AP",   "WIFI:T:WPA;S:BruceNet;P:brucenet;;"},
        {"Bruce Wiki", "https://github.com/pr3y/Bruce/wiki"},
        {"Bruce Site", "https://bruce.computer"            },
        {"Rickroll",   "https://youtu.be/dQw4w9WgXcQ"      }
    };

    /////////////////////////////////////////////////////////////////////////////////////
    // Constructor
    /////////////////////////////////////////////////////////////////////////////////////
    BruceConfig() {};
    // ~BruceConfig();

private:
    bool _mifareKeysLoaded = false;

public:

    /////////////////////////////////////////////////////////////////////////////////////
    // Operations
    /////////////////////////////////////////////////////////////////////////////////////
    void saveFile();
    void fromFile(bool checkFS = true);
    void factoryReset();
    void validateConfig();
    JsonDocument toJson() const;

    // UI Color
    void setUiColor(uint16_t primary, uint16_t *secondary = nullptr, uint16_t *background = nullptr);

    // Settings
    void setDimmer(int value);
    void validateDimmerValue();
    void setBright(uint8_t value);
    void validateBrightValue();
    void setAutomaticTimeUpdateViaNTP(bool value);
    void setTmz(float value);
    void validateTmzValue();
    void setDST(bool value);
    void setClock24Hr(bool value);
    void setSoundEnabled(int value);
    void setSoundVolume(int value);
    void validateSoundEnabledValue();
    void validateSoundVolumeValue();
    void setWifiAtStartup(int value);
    void validateWifiAtStartupValue();

#ifdef HAS_RGB_LED
    // Led
    void setLedBright(int value);
    void validateLedBrightValue();
    void setLedColor(uint32_t value);
    void validateLedColorValue();
    void setLedEnabled(int value);
    void validateLedEnabledValue();
    void setLedBlinkEnabled(int value);
    void validateLedBlinkEnabledValue();
    void setLedEffect(int value);
    void validateLedEffectValue();
    void setLedEffectSpeed(int value);
    void validateLedEffectSpeedValue();
    void setLedEffectDirection(int value);
    void validateLedEffectDirectionValue();
#endif

    // Wifi
    void setWebUICreds(const String &usr, const String &pwd);
    void setWifiApCreds(const String &ssid, const String &pwd);
    void setTerminalLog(bool value);
    void addWifiCredential(const String &ssid, const String &pwd);
    void addQrCodeEntry(const String &menuName, const String &content);
    void removeQrCodeEntry(const String &menuName);
    String getWifiPassword(const String &ssid) const;
    bool hasWifiCredential(const String &ssid) const;
    void addEvilWifiName(String value);
    void removeEvilWifiName(String value);
    void setEvilEndpointCreds(String value);
    void setEvilEndpointSsid(String value);
    void setEvilAllowEndpointDisplay(bool value);
    void setEvilAllowGetCreds(bool value);
    void setEvilAllowSetSsid(bool value);
    void setEvilPasswordMode(EvilPortalPasswordMode value);
    void setEvilGatewayIp(String value);
    void validateEvilEndpointCreds();
    void validateEvilEndpointSsid();
    void validateEvilPasswordMode();
    void validateEvilGatewayIp();

    // RFID
    void ensureMifareKeysLoaded();
    void addMifareKey(String value);
    void validateMifareKeysItems();

    // Misc
    void setStartupApp(String value);
    void setStartupAppJSInterpreterFile(String value);
    void setWigleBasicToken(String value);
    void setWdgwarsApiKey(String value);
    void setDevMode(int value);
    void validateDevModeValue();
    void setColorInverted(int value);
    void validateColorInverted();
    void setMainMenuStyle(int value);
    void validateMainMenuStyle();
    void setBadUSBBLEKeyboardLayout(int value);
    void validateBadUSBBLEKeyboardLayout();
    void setBadUSBBLEKeyDelay(uint16_t value);
    void validateBadUSBBLEKeyDelay();
    void setBadUSBBLEShowOutput(bool value);
    void addDisabledMenu(String value);
    void removeDisabledMenu(String value);

    void addWebUISession(const String &token);
    void removeWebUISession(const String &token);
    bool isValidWebUISession(const String &token);
};

#endif
