#ifndef COLOR_STORAGE_H
#define COLOR_STORAGE_H

#include "theme.h"
#include <Arduino.h>
#include <ctype.h>

#define UI_COLOR_DEFAULT_PRI DEFAULT_PRICOLOR
#define UI_COLOR_DEFAULT_SEC DEFAULT_SECCOLOR
#define UI_COLOR_DEFAULT_BG DEFAULT_BGCOLOR
#define UI_COLOR_WHITE_PRI 0xFFFF
#define UI_COLOR_WHITE_SEC 0xCE79
#define UI_COLOR_WHITE_BG 0x0
#define UI_COLOR_DARK_GRAY_PRI 0x8430
#define UI_COLOR_DARK_GRAY_SEC 0x4228
#define UI_COLOR_DARK_GRAY_BG 0x18A3
#define UI_COLOR_RED_PRI 0xF800
#define UI_COLOR_RED_SEC 0xC8E4
#define UI_COLOR_RED_BG 0x0
#define UI_COLOR_ORANGE_PRI 0xFC40
#define UI_COLOR_ORANGE_SEC 0xFE30
#define UI_COLOR_ORANGE_BG 0x0
#define UI_COLOR_YELLOW_PRI 0xFFE0
#define UI_COLOR_YELLOW_SEC 0xCE6A
#define UI_COLOR_YELLOW_BG 0x0
#define UI_COLOR_LIME_GREEN_PRI 0xBFE0
#define UI_COLOR_LIME_GREEN_SEC 0xF7F0
#define UI_COLOR_LIME_GREEN_BG 0x0
#define UI_COLOR_GREEN_PRI 0x07E0
#define UI_COLOR_GREEN_SEC 0x75E4
#define UI_COLOR_GREEN_BG 0x0
#define UI_COLOR_DARK_GREEN_PRI 0x0620
#define UI_COLOR_DARK_GREEN_SEC 0x2524
#define UI_COLOR_DARK_GREEN_BG 0x00E0
#define UI_COLOR_LIGHT_BLUE_PRI 0x96FE
#define UI_COLOR_LIGHT_BLUE_SEC 0xD79F
#define UI_COLOR_LIGHT_BLUE_BG 0x0
#define UI_COLOR_BLUE_PRI 0x001F
#define UI_COLOR_BLUE_SEC 0x0019
#define UI_COLOR_BLUE_BG 0x0
#define UI_COLOR_MIDNIGHT_BLUE_PRI 0x1917
#define UI_COLOR_MIDNIGHT_BLUE_SEC 0x52B4
#define UI_COLOR_MIDNIGHT_BLUE_BG 0x0007
#define UI_COLOR_PURPLE_PRI 0x7819
#define UI_COLOR_PURPLE_SEC 0x93B9
#define UI_COLOR_PURPLE_BG 0x0
#define UI_COLOR_MAGENTA_PRI 0xF81F
#define UI_COLOR_MAGENTA_SEC 0xE5FC
#define UI_COLOR_MAGENTA_BG 0x0
#define UI_COLOR_SHOCKING_PINK_PRI 0xEF7C
#define UI_COLOR_SHOCKING_PINK_SEC 0xFE39
#define UI_COLOR_SHOCKING_PINK_BG 0xE015

#define UI_THEME_DARK_STROKE 3
#define UI_THEME_LIGHT_STROKE 3

struct ColorEntry {
    const char *name;
    uint16_t priColor;
    uint16_t secColor;
    uint16_t bgColor;
};

static constexpr ColorEntry UI_COLORS[] = {
    {"Default",       UI_COLOR_DEFAULT_PRI,       UI_COLOR_DEFAULT_SEC,       UI_COLOR_DEFAULT_BG      },
    {"White",         UI_COLOR_WHITE_PRI,         UI_COLOR_WHITE_SEC,         UI_COLOR_WHITE_BG        },
    {"Dark Gray",     UI_COLOR_DARK_GRAY_PRI,     UI_COLOR_DARK_GRAY_SEC,     UI_COLOR_DARK_GRAY_BG    },
    {"Red",           UI_COLOR_RED_PRI,           UI_COLOR_RED_SEC,           UI_COLOR_RED_BG          },
    {"Orange",        UI_COLOR_ORANGE_PRI,        UI_COLOR_ORANGE_SEC,        UI_COLOR_ORANGE_BG       },
    {"Yellow",        UI_COLOR_YELLOW_PRI,        UI_COLOR_YELLOW_SEC,        UI_COLOR_YELLOW_BG       },
    {"Lime Green",    UI_COLOR_LIME_GREEN_PRI,    UI_COLOR_LIME_GREEN_SEC,    UI_COLOR_LIME_GREEN_BG   },
    {"Green",         UI_COLOR_GREEN_PRI,         UI_COLOR_GREEN_SEC,         UI_COLOR_GREEN_BG   },
    {"Dark Green",    UI_COLOR_DARK_GREEN_PRI,    UI_COLOR_DARK_GREEN_SEC,    UI_COLOR_DARK_GREEN_BG   },
    {"Light Blue",    UI_COLOR_LIGHT_BLUE_PRI,    UI_COLOR_LIGHT_BLUE_SEC,    UI_COLOR_LIGHT_BLUE_BG   },
    {"Blue",          UI_COLOR_BLUE_PRI,          UI_COLOR_BLUE_SEC,          UI_COLOR_BLUE_BG         },
    {"Midnight Blue", UI_COLOR_MIDNIGHT_BLUE_PRI, UI_COLOR_MIDNIGHT_BLUE_SEC, UI_COLOR_MIDNIGHT_BLUE_BG},
    {"Purple",        UI_COLOR_PURPLE_PRI,        UI_COLOR_PURPLE_SEC,        UI_COLOR_PURPLE_BG       },
    {"Magenta",       UI_COLOR_MAGENTA_PRI,       UI_COLOR_MAGENTA_SEC,       UI_COLOR_MAGENTA_BG      },
    {"Shocking Pink", UI_COLOR_SHOCKING_PINK_PRI, UI_COLOR_SHOCKING_PINK_SEC, UI_COLOR_SHOCKING_PINK_BG},
};

struct UiAccentEntry {
    const char *name;
    uint16_t darkPrimary;
    uint16_t darkSecondary;
    uint16_t lightPrimary;
    uint16_t lightSecondary;
};

static constexpr UiAccentEntry UI_ACCENTS[] = {
    {"Default",       0xD9BF, 0xA294, 0x6009, 0x8430},
    {"White",         0xFFFF, 0xC618, 0x0000, 0x4208},
    {"Dark Gray",     0xCE79, 0xA514, 0x4208, 0x632C},
    {"Red",           0xFA66, 0xC986, 0xA000, 0xC020},
    {"Orange",        0xFD40, 0xD300, 0xA220, 0xC410},
    {"Yellow",        0xFFE0, 0xCE60, 0x6300, 0x8420},
    {"Lime Green",    0xBFE0, 0x8E40, 0x4A00, 0x6300},
    {"Green",         0x67E0, 0x4500, 0x0340, 0x2520},
    {"Dark Green",    0x65A8, 0x3C66, 0x0220, 0x32A4},
    {"Light Blue",    0x96FE, 0x5C9D, 0x0255, 0x22D6},
    {"Blue",          0x5DFF, 0x2C9D, 0x0015, 0x0210},
    {"Midnight Blue", 0x6B5D, 0x5A7A, 0x0011, 0x294A},
    {"Purple",        0xF05F, 0xA254, 0x5010, 0x7190},
    {"Magenta",       0xFC1F, 0xB816, 0x8010, 0xA128},
    {"Shocking Pink", 0xFD5F, 0xD38F, 0x8014, 0xB02B},
};

enum UiThemeMode { UI_THEME_DARK = 0, UI_THEME_LIGHT = 1 };
enum UiThemeContrast { UI_THEME_STANDARD = 0, UI_THEME_HIGH_CONTRAST = 1 };

struct UiThemeColors {
    uint16_t primary;
    uint16_t secondary;
    uint16_t background;
    uint8_t strokeWidth;
    bool composedTheme;
};

static constexpr int UI_COLOR_COUNT = sizeof(UI_COLORS) / sizeof(UI_COLORS[0]);
static constexpr int UI_ACCENT_COUNT = sizeof(UI_ACCENTS) / sizeof(UI_ACCENTS[0]);
static constexpr int UI_COMPOSED_THEME_COUNT = 4 * UI_ACCENT_COUNT;
static constexpr int UI_THEME_COUNT = UI_COMPOSED_THEME_COUNT + UI_COLOR_COUNT;

inline String makeUiThemeName(UiThemeMode mode, UiThemeContrast contrast, int accent) {
    if (accent < 0 || accent >= UI_ACCENT_COUNT) accent = 0;
    return String(mode == UI_THEME_DARK ? "Dark " : "Light ") +
           (contrast == UI_THEME_HIGH_CONTRAST ? "High Contrast - " : "Standard - ") +
           UI_ACCENTS[accent].name;
}

inline String makeCustomUiThemeName(uint16_t primary, uint16_t secondary, uint16_t background) {
    char encoded[32];
    snprintf(encoded, sizeof(encoded), "Custom/%04X/%04X/%04X", primary, secondary, background);
    return encoded;
}

inline bool parseCustomUiThemeName(const String &name, UiThemeColors &colors) {
    if (!name.startsWith("Custom/") || name.length() != 21) return false;
    if (name.charAt(11) != '/' || name.charAt(16) != '/') return false;
    for (int index = 7; index < 21; ++index) {
        if (index == 11 || index == 16) continue;
        if (!isxdigit(static_cast<unsigned char>(name.charAt(index)))) return false;
    }

    auto parseHex = [](const String &value) -> uint16_t { return strtoul(value.c_str(), nullptr, 16); };
    colors.primary = parseHex(name.substring(7, 11));
    colors.secondary = parseHex(name.substring(12, 16));
    colors.background = parseHex(name.substring(17, 21));
    colors.strokeWidth = UI_THEME_DARK_STROKE;
    colors.composedTheme = false;
    return true;
}

inline bool resolveUiThemeName(const String &name, bool inverted, UiThemeColors &colors) {
    (void)inverted;
    for (int mode = UI_THEME_DARK; mode <= UI_THEME_LIGHT; ++mode) {
        for (int contrast = UI_THEME_STANDARD; contrast <= UI_THEME_HIGH_CONTRAST; ++contrast) {
            for (int accent = 0; accent < UI_ACCENT_COUNT; ++accent) {
                if (name != makeUiThemeName(
                               static_cast<UiThemeMode>(mode),
                               static_cast<UiThemeContrast>(contrast),
                               accent
                           )) {
                    continue;
                }

                const UiAccentEntry &entry = UI_ACCENTS[accent];
                const bool dark = mode == UI_THEME_DARK;
                const bool high = contrast == UI_THEME_HIGH_CONTRAST;
                const uint16_t physicalPrimary =
                    high ? (dark ? 0xFFFF : 0x0000) : (dark ? entry.darkPrimary : entry.lightPrimary);
                const uint16_t physicalSecondary =
                    dark ? (high ? entry.darkPrimary : entry.darkSecondary)
                         : (high ? entry.lightPrimary : entry.lightSecondary);
                const uint16_t physicalBackground = dark ? 0x0000 : 0xFFFF;
                colors.primary = physicalPrimary;
                colors.secondary = physicalSecondary;
                colors.background = physicalBackground;
                colors.strokeWidth = dark ? UI_THEME_DARK_STROKE : UI_THEME_LIGHT_STROKE;
                colors.composedTheme = true;
                return true;
            }
        }
    }

    for (const auto &entry : UI_COLORS) {
        if (name == entry.name) {
            colors = {entry.priColor, entry.secColor, entry.bgColor, UI_THEME_DARK_STROKE, false};
            return true;
        }
    }
    return parseCustomUiThemeName(name, colors);
}

inline String uiThemeNameForColors(uint16_t primary, uint16_t secondary, uint16_t background) {
    for (const auto &entry : UI_COLORS) {
        if (primary == entry.priColor && secondary == entry.secColor && background == entry.bgColor) {
            return entry.name;
        }
    }
    return makeCustomUiThemeName(primary, secondary, background);
}

inline bool parseComposedUiThemeName(
    const String &name, UiThemeMode &mode, UiThemeContrast &contrast, int &accent
) {
    for (int themeMode = UI_THEME_DARK; themeMode <= UI_THEME_LIGHT; ++themeMode) {
        for (int themeContrast = UI_THEME_STANDARD; themeContrast <= UI_THEME_HIGH_CONTRAST; ++themeContrast) {
            for (int candidateAccent = 0; candidateAccent < UI_ACCENT_COUNT; ++candidateAccent) {
                if (name == makeUiThemeName(
                               static_cast<UiThemeMode>(themeMode),
                               static_cast<UiThemeContrast>(themeContrast),
                               candidateAccent
                           )) {
                    mode = static_cast<UiThemeMode>(themeMode);
                    contrast = static_cast<UiThemeContrast>(themeContrast);
                    accent = candidateAccent;
                    return true;
                }
            }
        }
    }
    return false;
}

#endif // COLOR_STORAGE_H
