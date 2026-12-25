#ifndef __THEME_H
#define __THEME_H
#include "sd_functions.h"
#include <ArduinoJson.h>

// Factory UI colours. A board may override them with -D (e.g. black on white for
// e-paper); a theme file or the user's own config still wins once loaded.
#ifndef DEFAULT_PRICOLOR
#define DEFAULT_PRICOLOR 0xA80F
#endif
#ifndef DEFAULT_SECCOLOR
#define DEFAULT_SECCOLOR 0xCB76
#endif
// Secondary colour used before any config is read (historically primary - 0x2000).
#ifndef DEFAULT_BOOT_SECCOLOR
#define DEFAULT_BOOT_SECCOLOR (DEFAULT_PRICOLOR - 0x2000)
#endif
#ifndef DEFAULT_BGCOLOR
#define DEFAULT_BGCOLOR 0x0000
#endif
#ifndef DEFAULT_UI_THEME
#define DEFAULT_UI_THEME "Dark Standard - Default"
#endif

struct themeFiles {
    String wifi = "";
    String ble = "";
    String ethernet = "";
    String rf = "";
    String rfid = "";
    String fm = "";
    String ir = "";
    String files = "";
    String gps = "";
    String nrf = "";
    String interpreter = "";
    String others = "";
    String clock = "";
    String connect = "";
    String config = "";
    String boot_img = "";
    String boot_sound = "";
    String lora = "";
    String wire = "";
};

struct themeInfo {
    // Default storage (speed up loading)
    uint8_t fs = 0;
    // control booleans to not try to read unnecessary files, defined on validateTheme
    bool border = true;
    bool label = true;
    bool wifi = false;
    bool ble = false;
    bool ethernet = false;
    bool rf = false;
    bool rfid = false;
    bool fm = false;
    bool ir = false;
    bool files = false;
    bool gps = false;
    bool nrf = false;
    bool interpreter = false;
    bool others = false;
    bool clock = false;
    bool connect = false;
    bool config = false;
    bool boot_img = false;
    bool boot_sound = false;
    bool lora = false;
    bool wire = false;
    int gifDuration = 0;

    // Theme file paths, colors and border
    themeFiles paths;
};

class BruceTheme {
public:
    themeInfo theme;
    String themePath = "";

    // Theme colors in RGB565 format
    uint16_t priColor = DEFAULT_PRICOLOR;
    uint16_t secColor = DEFAULT_BOOT_SECCOLOR;
    uint16_t bgColor = DEFAULT_BGCOLOR;
    String uiThemeName = DEFAULT_UI_THEME;
    uint8_t uiStrokeWidth = 3;

    // UI Color
    void _setUiColor(uint16_t primary, uint16_t *secondary = nullptr, uint16_t *background = nullptr);

    bool openThemeFile(FS *fs, String filepath, bool overwriteConfigSettings);
    bool validateImgFile(FS *fs, String filepath);
    const String& getThemeItemImg(const String& item) const {
        return item;
    };
    void removeTheme(void);
    FS *themeFS(void);
};

#endif
