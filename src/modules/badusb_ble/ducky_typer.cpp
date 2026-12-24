#if !defined(LITE_VERSION)
#include "ducky_typer.h"
#include "core/display.h"
#include "ducky_expr.h"
#if defined(HAS_RGB_LED)
#include "core/led_control.h"
#endif
#include "core/mykeyboard.h"
#include "core/radio_mem.h"
#include "core/sd_functions.h"
#include "core/utils.h"
#include "esp_mac.h"
#include "modules/ble/ble_common.h"
#include <NimBLEDevice.h>
#include <algorithm>
#include <map>
#include <vector>
#if defined(USB_as_HID)
#include "tusb.h"
#endif

#define DEF_DELAY 100
#define MIN_DELAY 20 // DuckyScript: "The minimum delay value is 20"

int currentOutputY = 0;

#if !defined(USB_as_HID)
HardwareSerial mySerial(1);
#endif

HIDInterface *hid_usb = nullptr;
HIDInterface *hid_ble = nullptr;

#if defined(USB_as_HID)
// USBHID registers only the first USBHIDKeyboard ever created and keeps a pointer to it, so a keyboard
// that is deleted leaves TinyUSB calling into freed memory. One instance is created and reused forever.
static USBHIDKeyboard *duckyUsbKeyboard = nullptr;
#endif

// Releases a wired (USB / CH9329) keyboard. The USB one is persistent and must not be deleted.
static void duckyReleaseWiredHid(HIDInterface *&h) {
#if !defined(USB_as_HID)
    delete h;
#endif
    h = nullptr;
}

// Track active BLE instances to know when to deinit
int activeBLEInstances = 0;

// ============================================================================
// PER-FUNCTION MAC ADDRESSES - Logitech OUIs (look like real keyboards!)
// ============================================================================

// All using Logitech OUI 88:3B:5F
// The suffixes are fixed but look random
static const uint8_t FUNC_MACS[4][6] = {
    {0x88, 0x3B, 0x5F, 0x7A, 0x3F, 0x1E}, // Keyboard - Logitech
    {0x88, 0x3B, 0x5F, 0x4B, 0x8C, 0x2A}, // Media - Logitech
    {0x88, 0x3B, 0x5F, 0x9E, 0x5F, 0x37}, // BadUSB - Logitech
    {0x88, 0x3B, 0x5F, 0x6C, 0x92, 0x4D}  // Presenter - Logitech
};

// ============================================================================
// MAC ADDRESS SETTING - Works across ESP32 variants
// ============================================================================

void setBleMac(const uint8_t *mac) {
    // ESP_MAC_BT is an enum member, not a preprocessor macro, so testing it
    // with #ifdef always fell through to esp_base_mac_addr_set() -- which
    // overwrites the base MAC that the per-device settings file is keyed on.
    esp_iface_mac_addr_set(mac, ESP_MAC_BT);
    Serial.println("[setBleMac] Set MAC using esp_iface_mac_addr_set");
}

// ============================================================================
// CLEANUP - Cleans a specific HID instance
// ============================================================================

void cleanupDuckyBLE(HIDInterface *&hid) {
    if (hid) {
        BleKeyboard *bleKb = static_cast<BleKeyboard *>(hid);

        // Release all keys first (clean state)
        bleKb->releaseAll();
        delay(20);

        // Stop advertising
        if (NimBLEDevice::getAdvertising()) {
            NimBLEDevice::getAdvertising()->stop();
            Serial.println("[cleanupDuckyBLE] Advertising stopped");
        }
        delay(50);

        // If this was the active instance, clear the pointer
        if (hid_ble == hid) {
            hid_ble = nullptr;
            Serial.println("[cleanupDuckyBLE] Cleared hid_ble pointer");
        }

        // Decrement active instance count
        if (activeBLEInstances > 0) {
            activeBLEInstances--;
            Serial.printf("[cleanupDuckyBLE] Active BLE instances: %d\n", activeBLEInstances);
        }

        // CRITICAL: Only call end() if this is the LAST instance
        // end() deinits the BLE stack, so we only want to do it once
        if (activeBLEInstances == 0) {
            // Last instance - call end() to fully clean up
            bleKb->end();
            Serial.println("[cleanupDuckyBLE] Last instance: BleKeyboard::end() called (deinits BLE)");
        } else {
            // Not the last instance - just delete the object without calling end()
            Serial.println("[cleanupDuckyBLE] Not last instance: deleting HID without end()");
        }

        // Delete the wrapper object
        delete hid;
        hid = nullptr;
        Serial.println("[cleanupDuckyBLE] hid deleted");
    }

    // Only deinit BLE when NO instances are left (safety)
    if (activeBLEInstances == 0 && NimBLEDevice::isInitialized()) {
        Serial.println("[cleanupDuckyBLE] Last instance, ensuring BLE deinit...");
        NimBLEDevice::deinit();
        delay(50);
        Serial.println("[cleanupDuckyBLE] BLE stack deinitialized");
    }

    BLEConnected = false;
}

// ============================================================================
// SAFE CLEANUP - Double cleanup with cooling delay
// ============================================================================

void safeCleanupDuckyBLE(HIDInterface *&hid) {
    Serial.println("[safeCleanupDuckyBLE] First cleanup pass...");
    cleanupDuckyBLE(hid);
    delay(200);

    // Second pass to catch anything lingering
    if (hid != nullptr) {
        Serial.println("[safeCleanupDuckyBLE] Second cleanup pass...");
        cleanupDuckyBLE(hid);
        delay(200);
    }

    // Extra safety: if BLE is still initialized, force deinit
    if (NimBLEDevice::isInitialized()) {
        Serial.println("[safeCleanupDuckyBLE] Force deinitializing BLE...");
        NimBLEDevice::deinit();
        delay(200);
    }

    Serial.println("[safeCleanupDuckyBLE] Cleanup complete");
}

// ============================================================================
// DUCKY COMMAND STRUCTURES - Stored in PROGMEM
// ============================================================================

enum DuckyCommandType {
    DuckyCommandType_Cmd,
    DuckyCommandType_Print,
    DuckyCommandType_Delay,
    DuckyCommandType_DefaultDelay,
    DuckyCommandType_Comment,
    DuckyCommandType_Repeat,
    DuckyCommandType_Combination,
    DuckyCommandType_WaitForButtonPress,
    DuckyCommandType_AltChar,
    DuckyCommandType_AltString,
    DuckyCommandType_StringDelay,
    DuckyCommandType_DefaultStringDelay,
    DuckyCommandType_Hold,
    DuckyCommandType_Release,
    DuckyCommandType_InjectMod,
    DuckyCommandType_Reset,
    DuckyCommandType_Random,      // key = class: 0 lower, 1 upper, 2 letter, 3 number, 4 special, 5 any
    DuckyCommandType_Led,         // key = 0 red, 1 green, 2 off, 3 custom RGB (HAS_RGB_LED only)
    DuckyCommandType_WaitForLock, // key = lock * 4 + mode: lock 0 num, 1 caps, 2 scroll; mode 0 on, 1 off, 2
                                  // change
    DuckyCommandType_LockState    // key = 0 save, 1 restore the host Num / Caps / Scroll Lock state
};

struct DuckyCommandLookup {
    const char *command;
    char key;
    DuckyCommandType type;
};

struct DuckyCombination {
    const char *command;
    char key1;
    char key2;
    char key3;
};

const DuckyCombination duckyComb[] PROGMEM = {
    {"CTRL-ALT",       KEY_LEFT_CTRL, KEY_LEFT_ALT,     0             },
    {"CTRL-SHIFT",     KEY_LEFT_CTRL, KEY_LEFT_SHIFT,   0             },
    {"CTRL-GUI",       KEY_LEFT_CTRL, KEY_LEFT_GUI,     0             },
    {"CTRL-ESCAPE",    KEY_LEFT_CTRL, KEY_ESC,          0             },
    {"ALT-SHIFT",      KEY_LEFT_ALT,  KEY_LEFT_SHIFT,   0             },
    {"ALT-GUI",        KEY_LEFT_ALT,  KEY_LEFT_GUI,     0             },
    {"GUI-SHIFT",      KEY_LEFT_GUI,  KEY_LEFT_SHIFT,   0             },
    {"GUI-SPACE",      KEY_LEFT_GUI,  KEY_SPACE,        0             },
    {"CTRL-ALT-SHIFT", KEY_LEFT_CTRL, KEY_LEFT_ALT,     KEY_LEFT_SHIFT},
    {"CTRL-ALT-GUI",   KEY_LEFT_CTRL, KEY_LEFT_ALT,     KEY_LEFT_GUI  },
    {"ALT-SHIFT-GUI",  KEY_LEFT_ALT,  KEY_LEFT_SHIFT,   KEY_LEFT_GUI  },
    {"CTRL-SHIFT-GUI", KEY_LEFT_CTRL, KEY_LEFT_SHIFT,   KEY_LEFT_GUI  },
    {"SYSREQ",         KEY_LEFT_ALT,  KEY_PRINT_SCREEN, 0             }
};

const DuckyCommandLookup duckyCmds[] PROGMEM = {
    {"REM",                              0,                DuckyCommandType_Comment           },
    {"//",                               0,                DuckyCommandType_Comment           },
    {"STRING",                           0,                DuckyCommandType_Print             },
    {"STRINGLN",                         0,                DuckyCommandType_Print             },
    {"DELAY",                            0,                DuckyCommandType_Delay             },
    {"DEFAULTDELAY",                     0,                DuckyCommandType_DefaultDelay      },
    {"DEFAULT_DELAY",                    0,                DuckyCommandType_DefaultDelay      },
    {"STRING_DELAY",                     0,                DuckyCommandType_StringDelay       },
    {"STRINGDELAY",                      0,                DuckyCommandType_StringDelay       },
    {"DEFAULT_STRING_DELAY",             0,                DuckyCommandType_DefaultStringDelay},
    {"DEFAULTSTRINGDELAY",               0,                DuckyCommandType_DefaultStringDelay},
    {"HOLD",                             0,                DuckyCommandType_Hold              },
    {"RELEASE",                          0,                DuckyCommandType_Release           },
    {"INJECT_MOD",                       0,                DuckyCommandType_InjectMod         },
    {"RESET",                            0,                DuckyCommandType_Reset             },
    {"RANDOM_LOWERCASE_LETTER",          0,                DuckyCommandType_Random            },
    {"RANDOM_UPPERCASE_LETTER",          1,                DuckyCommandType_Random            },
    {"RANDOM_LETTER",                    2,                DuckyCommandType_Random            },
    {"RANDOM_NUMBER",                    3,                DuckyCommandType_Random            },
    {"RANDOM_SPECIAL",                   4,                DuckyCommandType_Random            },
    {"RANDOM_CHAR",                      5,                DuckyCommandType_Random            },
    {"WAIT_FOR_CAPS_ON",                 1 * 4 + 0,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_CAPS_OFF",                1 * 4 + 1,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_CAPS_CHANGE",             1 * 4 + 2,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_NUM_ON",                  0 * 4 + 0,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_NUM_OFF",                 0 * 4 + 1,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_NUM_CHANGE",              0 * 4 + 2,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_SCROLL_ON",               2 * 4 + 0,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_SCROLL_OFF",              2 * 4 + 1,        DuckyCommandType_WaitForLock       },
    {"WAIT_FOR_SCROLL_CHANGE",           2 * 4 + 2,        DuckyCommandType_WaitForLock       },
    {"SAVE_HOST_KEYBOARD_LOCK_STATE",    0,                DuckyCommandType_LockState         },
    {"RESTORE_HOST_KEYBOARD_LOCK_STATE", 1,                DuckyCommandType_LockState         },
#if defined(HAS_RGB_LED)
    {"LED_R",                            0,                DuckyCommandType_Led               },
    {"LED_G",                            1,                DuckyCommandType_Led               },
    {"LED_OFF",                          2,                DuckyCommandType_Led               },
    {"LED_RGB",                          3,                DuckyCommandType_Led               },
#endif
    {"REPEAT",                           0,                DuckyCommandType_Repeat            },
    {"WAIT_FOR_BUTTON_PRESS",            0,                DuckyCommandType_WaitForButtonPress},
    {"ALTCHAR",                          0,                DuckyCommandType_AltChar           },
    {"ALTSTRING",                        0,                DuckyCommandType_AltString         },
    {"ALTCODE",                          0,                DuckyCommandType_AltString         },
    {"CTRL-ALT",                         0,                DuckyCommandType_Combination       },
    {"CTRL-SHIFT",                       0,                DuckyCommandType_Combination       },
    {"CTRL-GUI",                         0,                DuckyCommandType_Combination       },
    {"CTRL-ESCAPE",                      0,                DuckyCommandType_Combination       },
    {"ALT-SHIFT",                        0,                DuckyCommandType_Combination       },
    {"ALT-GUI",                          0,                DuckyCommandType_Combination       },
    {"GUI-SHIFT",                        0,                DuckyCommandType_Combination       },
    {"GUI-SPACE",                        0,                DuckyCommandType_Combination       },
    {"CTRL-ALT-SHIFT",                   0,                DuckyCommandType_Combination       },
    {"CTRL-ALT-GUI",                     0,                DuckyCommandType_Combination       },
    {"ALT-SHIFT-GUI",                    0,                DuckyCommandType_Combination       },
    {"CTRL-SHIFT-GUI",                   0,                DuckyCommandType_Combination       },
    {"SYSREQ",                           0,                DuckyCommandType_Combination       },
    {"BACKSPACE",                        KEYBACKSPACE,     DuckyCommandType_Cmd               },
    {"DELETE",                           KEY_DELETE,       DuckyCommandType_Cmd               },
    {"DEL",                              KEY_DELETE,       DuckyCommandType_Cmd               },
    {"ALT",                              KEY_LEFT_ALT,     DuckyCommandType_Cmd               },
    {"OPTION",                           KEY_LEFT_ALT,     DuckyCommandType_Cmd               },
    {"CTRL",                             KEY_LEFT_CTRL,    DuckyCommandType_Cmd               },
    {"CONTROL",                          KEY_LEFT_CTRL,    DuckyCommandType_Cmd               },
    {"GUI",                              KEY_LEFT_GUI,     DuckyCommandType_Cmd               },
    {"WINDOWS",                          KEY_LEFT_GUI,     DuckyCommandType_Cmd               },
    {"COMMAND",                          KEY_LEFT_GUI,     DuckyCommandType_Cmd               },
    {"SHIFT",                            KEY_LEFT_SHIFT,   DuckyCommandType_Cmd               },
    {"ESCAPE",                           KEY_ESC,          DuckyCommandType_Cmd               },
    {"ESC",                              KEY_ESC,          DuckyCommandType_Cmd               },
    {"TAB",                              KEYTAB,           DuckyCommandType_Cmd               },
    {"ENTER",                            KEY_RETURN,       DuckyCommandType_Cmd               },
    {"DOWNARROW",                        KEY_DOWN_ARROW,   DuckyCommandType_Cmd               },
    {"DOWN",                             KEY_DOWN_ARROW,   DuckyCommandType_Cmd               },
    {"LEFTARROW",                        KEY_LEFT_ARROW,   DuckyCommandType_Cmd               },
    {"LEFT",                             KEY_LEFT_ARROW,   DuckyCommandType_Cmd               },
    {"RIGHTARROW",                       KEY_RIGHT_ARROW,  DuckyCommandType_Cmd               },
    {"RIGHT",                            KEY_RIGHT_ARROW,  DuckyCommandType_Cmd               },
    {"UPARROW",                          KEY_UP_ARROW,     DuckyCommandType_Cmd               },
    {"UP",                               KEY_UP_ARROW,     DuckyCommandType_Cmd               },
    {"BREAK",                            KEY_PAUSE,        DuckyCommandType_Cmd               },
    {"PAUSE",                            KEY_PAUSE,        DuckyCommandType_Cmd               },
    {"CAPSLOCK",                         KEY_CAPS_LOCK,    DuckyCommandType_Cmd               },
    {"END",                              KEY_END,          DuckyCommandType_Cmd               },
    {"HOME",                             KEY_HOME,         DuckyCommandType_Cmd               },
    {"INSERT",                           KEY_INSERT,       DuckyCommandType_Cmd               },
    {"NUMLOCK",                          KEY_NUM_LOCK,     DuckyCommandType_Cmd               },
    {"PAGEUP",                           KEY_PAGE_UP,      DuckyCommandType_Cmd               },
    {"PAGEDOWN",                         KEY_PAGE_DOWN,    DuckyCommandType_Cmd               },
    {"PRINTSCREEN",                      KEY_PRINT_SCREEN, DuckyCommandType_Cmd               },
    {"SCROLLOCK",                        KEY_SCROLL_LOCK,  DuckyCommandType_Cmd               },
    {"SCROLLLOCK",                       KEY_SCROLL_LOCK,  DuckyCommandType_Cmd               },
    {"MENU",                             KEY_MENU,         DuckyCommandType_Cmd               },
    {"APP",                              KEY_MENU,         DuckyCommandType_Cmd               },
    {"F1",                               KEY_F1,           DuckyCommandType_Cmd               },
    {"F2",                               KEY_F2,           DuckyCommandType_Cmd               },
    {"F3",                               KEY_F3,           DuckyCommandType_Cmd               },
    {"F4",                               KEY_F4,           DuckyCommandType_Cmd               },
    {"F5",                               KEY_F5,           DuckyCommandType_Cmd               },
    {"F6",                               KEY_F6,           DuckyCommandType_Cmd               },
    {"F7",                               KEY_F7,           DuckyCommandType_Cmd               },
    {"F8",                               KEY_F8,           DuckyCommandType_Cmd               },
    {"F9",                               KEY_F9,           DuckyCommandType_Cmd               },
    {"F10",                              KEY_F10,          DuckyCommandType_Cmd               },
    {"F11",                              KEY_F11,          DuckyCommandType_Cmd               },
    {"F12",                              KEY_F12,          DuckyCommandType_Cmd               },
    {"F13",                              KEY_F13,          DuckyCommandType_Cmd               },
    {"F14",                              KEY_F14,          DuckyCommandType_Cmd               },
    {"F15",                              KEY_F15,          DuckyCommandType_Cmd               },
    {"F16",                              KEY_F16,          DuckyCommandType_Cmd               },
    {"F17",                              KEY_F17,          DuckyCommandType_Cmd               },
    {"F18",                              KEY_F18,          DuckyCommandType_Cmd               },
    {"F19",                              KEY_F19,          DuckyCommandType_Cmd               },
    {"F20",                              KEY_F20,          DuckyCommandType_Cmd               },
    {"F21",                              KEY_F21,          DuckyCommandType_Cmd               },
    {"F22",                              KEY_F22,          DuckyCommandType_Cmd               },
    {"F23",                              KEY_F23,          DuckyCommandType_Cmd               },
    {"F24",                              KEY_F24,          DuckyCommandType_Cmd               },
    {"SPACE",                            KEY_SPACE,        DuckyCommandType_Cmd               },
    {"FN",                               KEYFN,            DuckyCommandType_Cmd               },
    {"GLOBE",                            KEYFN,            DuckyCommandType_Cmd               },
};

const uint8_t *keyboardLayouts[] PROGMEM = {
    KeyboardLayout_en_US, // 0
    KeyboardLayout_da_DK, // 1
    KeyboardLayout_en_UK, // 2
    KeyboardLayout_fr_FR, // 3
    KeyboardLayout_de_DE, // 4
    KeyboardLayout_hu_HU, // 5
    KeyboardLayout_it_IT, // 6
    KeyboardLayout_en_US, // 7
    KeyboardLayout_pt_BR, // 8
    KeyboardLayout_pt_PT, // 9
    KeyboardLayout_si_SI, // 10
    KeyboardLayout_es_ES, // 11
    KeyboardLayout_sv_SE, // 12
    KeyboardLayout_tr_TR  // 13
};

// ============================================================================
// MENU KEY STRUCTURES - Stored in PROGMEM
// ============================================================================

struct KeyboardMenuKey {
    const char *label;
    uint8_t key;
};

struct QueuedHIDKey {
    uint8_t key;
    String label;
};

static const KeyboardMenuKey modifierMenuKeys[] PROGMEM = {
    {"Ctrl",        KEY_LEFT_CTRL  },
    {"Shift",       KEY_LEFT_SHIFT },
    {"Alt",         KEY_LEFT_ALT   },
    {"GUI",         KEY_LEFT_GUI   },
    {"Right Ctrl",  KEY_RIGHT_CTRL },
    {"Right Shift", KEY_RIGHT_SHIFT},
    {"Right Alt",   KEY_RIGHT_ALT  },
    {"Right GUI",   KEY_RIGHT_GUI  },
    {"Fn",          KEYFN          },
};

static const KeyboardMenuKey navigationMenuKeys[] PROGMEM = {
    {"Up Arrow",    KEY_UP_ARROW   },
    {"Down Arrow",  KEY_DOWN_ARROW },
    {"Left Arrow",  KEY_LEFT_ARROW },
    {"Right Arrow", KEY_RIGHT_ARROW},
    {"Home",        KEY_HOME       },
    {"End",         KEY_END        },
    {"Page Up",     KEY_PAGE_UP    },
    {"Page Down",   KEY_PAGE_DOWN  },
    {"Insert",      KEY_INSERT     },
    {"Delete",      KEY_DELETE     },
};

static const KeyboardMenuKey specialMenuKeys[] PROGMEM = {
    {"Enter",        KEY_RETURN      },
    {"Tab",          KEYTAB          },
    {"Escape",       KEY_ESC         },
    {"Backspace",    KEYBACKSPACE    },
    {"Space",        KEY_SPACE       },
    {"Caps Lock",    KEY_CAPS_LOCK   },
    {"Num Lock",     KEY_NUM_LOCK    },
    {"Scroll Lock",  KEY_SCROLL_LOCK },
    {"Print Screen", KEY_PRINT_SCREEN},
    {"Pause",        KEY_PAUSE       },
    {"Menu",         KEY_MENU        },
};

static const KeyboardMenuKey functionMenuKeys[] PROGMEM = {
    {"F1",  KEY_F1 },
    {"F2",  KEY_F2 },
    {"F3",  KEY_F3 },
    {"F4",  KEY_F4 },
    {"F5",  KEY_F5 },
    {"F6",  KEY_F6 },
    {"F7",  KEY_F7 },
    {"F8",  KEY_F8 },
    {"F9",  KEY_F9 },
    {"F10", KEY_F10},
    {"F11", KEY_F11},
    {"F12", KEY_F12},
    {"F13", KEY_F13},
    {"F14", KEY_F14},
    {"F15", KEY_F15},
    {"F16", KEY_F16},
    {"F17", KEY_F17},
    {"F18", KEY_F18},
    {"F19", KEY_F19},
    {"F20", KEY_F20},
    {"F21", KEY_F21},
    {"F22", KEY_F22},
    {"F23", KEY_F23},
    {"F24", KEY_F24},
};

static const KeyboardMenuKey numpadMenuKeys[] PROGMEM = {
    {"KP /",     KEY_KP_SLASH   },
    {"KP *",     KEY_KP_ASTERISK},
    {"KP -",     KEY_KP_MINUS   },
    {"KP +",     KEY_KP_PLUS    },
    {"KP Enter", KEY_KP_ENTER   },
    {"KP 0",     KEY_KP_0       },
    {"KP 1",     KEY_KP_1       },
    {"KP 2",     KEY_KP_2       },
    {"KP 3",     KEY_KP_3       },
    {"KP 4",     KEY_KP_4       },
    {"KP 5",     KEY_KP_5       },
    {"KP 6",     KEY_KP_6       },
    {"KP 7",     KEY_KP_7       },
    {"KP 8",     KEY_KP_8       },
    {"KP 9",     KEY_KP_9       },
    {"KP .",     KEY_KP_DOT     },
};

// ============================================================================
// HELPER FUNCTIONS
// ============================================================================

static bool isModifierKeyForQueue(uint8_t key) {
    switch (key) {
        case KEY_LEFT_CTRL:
        case KEY_LEFT_SHIFT:
        case KEY_LEFT_ALT:
        case KEY_LEFT_GUI:
        case KEY_RIGHT_CTRL:
        case KEY_RIGHT_SHIFT:
        case KEY_RIGHT_ALT:
        case KEY_RIGHT_GUI: return true;
        default: return false;
    }
}

static bool isKeyboardInputCanceled(const String &value) {
    return value.length() == 1 && value.charAt(0) == '\x1B';
}

static bool queueContainsKey(const std::vector<QueuedHIDKey> &queuedKeys, uint8_t key) {
    for (const auto &queuedKey : queuedKeys) {
        if (queuedKey.key == key) return true;
    }
    return false;
}

static int queuedNonModifierCount(const std::vector<QueuedHIDKey> &queuedKeys) {
    int count = 0;
    for (const auto &queuedKey : queuedKeys) {
        if (!isModifierKeyForQueue(queuedKey.key)) count++;
    }
    return count;
}

static String queueToString(const std::vector<QueuedHIDKey> &queuedKeys) {
    String result;
    for (size_t i = 0; i < queuedKeys.size(); i++) {
        if (i > 0) result += "+";
        result += queuedKeys[i].label;
        if (result.length() > 44) {
            result = result.substring(0, 41) + "...";
            break;
        }
    }
    return result;
}

static void sendSingleKey(HIDInterface *hid, uint8_t key) {
    hid->press(key);
    delay(bruceConfig.badUSBBLEKeyDelay);
    hid->releaseAll();
}

static void queueOrSendKey(
    HIDInterface *hid, bool queueRecording, std::vector<QueuedHIDKey> &queuedKeys, const String &keyLabel,
    uint8_t key
) {
    if (!queueRecording) {
        sendSingleKey(hid, key);
        displayTextLine("Sent: " + keyLabel);
        return;
    }

    if (queueContainsKey(queuedKeys, key)) {
        displayWarning("Already queued: " + keyLabel);
        return;
    }

    if (!isModifierKeyForQueue(key) && queuedNonModifierCount(queuedKeys) >= 6) {
        displayWarning("Queue full: max 6 non-modifier keys");
        return;
    }

    queuedKeys.push_back({key, keyLabel});
    displayTextLine("Queued: " + queueToString(queuedKeys));
}

static void getMenuKey(const KeyboardMenuKey *src, KeyboardMenuKey *dst) {
    memcpy_P(dst, src, sizeof(KeyboardMenuKey));
}

static void openKeySection(
    HIDInterface *hid, const char *title, const KeyboardMenuKey *menuKeys, size_t keyCount,
    bool &queueRecording, std::vector<QueuedHIDKey> &queuedKeys
) {
    int index = 0;
    while (1) {
        std::vector<Option> sectionOptions;
        sectionOptions.reserve(keyCount + 1);

        for (size_t i = 0; i < keyCount; i++) {
            KeyboardMenuKey menuKey;
            getMenuKey(&menuKeys[i], &menuKey);
            sectionOptions.push_back(
                {menuKey.label, [&, menuKey]() {
                     queueOrSendKey(hid, queueRecording, queuedKeys, menuKey.label, menuKey.key);
                 }}
            );
        }

        sectionOptions.push_back({"Back", []() {}});

        int selected = loopOptions(sectionOptions, MENU_TYPE_REGULAR, title, index);
        if (selected < 0 || selected == static_cast<int>(keyCount)) break;
        index = selected;
    }
}

static void
keyboardSectionAction(HIDInterface *hid, bool &queueRecording, std::vector<QueuedHIDKey> &queuedKeys) {
    if (queueRecording) {
        String queuedChar = keyboard("", 1, "Queue character:");
        if (queuedChar == "\x1B" || queuedChar.length() == 0 || isKeyboardInputCanceled(queuedChar)) return;
        String label = queuedChar.substring(0, 1);
        queueOrSendKey(hid, true, queuedKeys, label, static_cast<uint8_t>(queuedChar.charAt(0)));
        return;
    }

    String typedText = keyboard("", 76, "Type your message:");
    if (typedText == "\x1B" || typedText.length() == 0 || isKeyboardInputCanceled(typedText)) return;

    hid->print(typedText.c_str());
    displayTextLine("Text sent");
}

static void
sendQueuedKeys(HIDInterface *hid, bool &queueRecording, const std::vector<QueuedHIDKey> &queuedKeys) {
    if (queuedKeys.empty()) return;

    for (const auto &queuedKey : queuedKeys) { hid->press(queuedKey.key); }
    delay(bruceConfig.badUSBBLEKeyDelay);
    hid->releaseAll();

    queueRecording = false;
    displaySuccess("Sent: " + queueToString(queuedKeys));
}

// ============================================================================
// FIND FUNCTIONS - Optimized with caching
// ============================================================================

DuckyCommandLookup *findDuckyCommand(const char *cmd) {
    static DuckyCommandLookup cached;
    static char cachedCmd[40] = "";

    if (strcmp(cmd, cachedCmd) == 0) { return &cached; }

    size_t count = sizeof(duckyCmds) / sizeof(duckyCmds[0]);
    for (size_t i = 0; i < count; i++) {
        DuckyCommandLookup entry;
        memcpy_P(&entry, &duckyCmds[i], sizeof(DuckyCommandLookup));
        if (strcmp(cmd, entry.command) == 0) {
            memcpy_P(&cached, &duckyCmds[i], sizeof(DuckyCommandLookup));
            strlcpy(cachedCmd, cmd, sizeof(cachedCmd));
            return &cached;
        }
    }
    return nullptr;
}

DuckyCombination *findDuckyCombination(const char *cmd) {
    static DuckyCombination cached;
    static char cachedCmd[25] = "";

    if (strcmp(cmd, cachedCmd) == 0) { return &cached; }

    size_t count = sizeof(duckyComb) / sizeof(duckyComb[0]);
    for (size_t i = 0; i < count; i++) {
        DuckyCombination entry;
        memcpy_P(&entry, &duckyComb[i], sizeof(DuckyCombination));
        if (strcmp(cmd, entry.command) == 0) {
            memcpy_P(&cached, &duckyComb[i], sizeof(DuckyCombination));
            strlcpy(cachedCmd, cmd, sizeof(cachedCmd));
            return &cached;
        }
    }
    return nullptr;
}

// ============================================================================
// DUCKYSCRIPT 3.0 DEFINE - Constant substitution
// ============================================================================

// '#' is a token char because DEFINE names are conventionally '#'-prefixed.
static bool isDuckyDefineTokenChar(char c) { return isAlphaNumeric(c) || c == '_' || c == '#'; }

static bool parseDuckyDefine(const String &line, std::map<String, String> &defines) {
    if (!line.startsWith("DEFINE ")) return false;

    int nameStart = 7; // strlen("DEFINE ")
    while (nameStart < (int)line.length() && line.charAt(nameStart) == ' ') nameStart++;

    int nameEnd = line.indexOf(' ', nameStart);
    String name = (nameEnd < 0) ? line.substring(nameStart) : line.substring(nameStart, nameEnd);
    if (name.length() == 0) return true;

    defines[name] = (nameEnd < 0) ? String("") : line.substring(nameEnd + 1);
    return true;
}

// Replaces whole-token matches only, so a name never matches inside a larger token.
// '#'-prefixed names are replaced anywhere (even touching other characters, e.g. "abc#NAME");
// other names only as a whole token.
static void applyDuckyDefines(String &line, const std::map<String, String> &defines) {
    // Longest names first so "#AB" is preferred over a shorter "#A".
    std::vector<const std::pair<const String, String> *> ordered;
    ordered.reserve(defines.size());
    for (const auto &entry : defines) ordered.push_back(&entry);
    std::sort(ordered.begin(), ordered.end(), [](const auto *a, const auto *b) {
        return a->first.length() > b->first.length();
    });

    for (const auto *entry : ordered) {
        const String &name = entry->first;
        const String &value = entry->second;
        const bool anywhere = name.startsWith("#");
        int from = 0;
        while (true) {
            int pos = line.indexOf(name, from);
            if (pos < 0) break;
            int after = pos + name.length();
            bool leftOk = anywhere || (pos == 0) || !isDuckyDefineTokenChar(line.charAt(pos - 1));
            bool rightOk =
                anywhere || (after >= (int)line.length()) || !isDuckyDefineTokenChar(line.charAt(after));
            if (leftOk && rightOk) {
                line = line.substring(0, pos) + value + line.substring(after);
                from = pos + value.length();
            } else {
                from = pos + 1;
            }
        }
    }
}

// ============================================================================
// START KEYBOARD - Creates fresh BLE instance with new stack
// ============================================================================

void ducky_startKb(HIDInterface *&hid, bool ble, int functionId) {
    Serial.printf("\nducky_startKb: BLE=%d, hid=%p, func=%d\n", ble, hid, functionId);

    if (hid == nullptr) {
        Serial.printf("Creating new HID instance for BLE=%d\n", ble);
        if (ble) {
            // Keep SD mounted when BadBLE is about to execute a script stored on SD.
            if (!radioHasMemForBle(false)) {
                displayError(radioLowRamError("Low RAM: free WiFi/SD"), true);
                returnToMenu = true;
                return;
            }

            // Set function-specific MAC address (Logitech OUIs)
            if (functionId >= 0 && functionId < 4) {
                Serial.printf("[ducky_startKb] Setting MAC for function %d: ", functionId);
                for (int i = 0; i < 6; i++) {
                    Serial.printf("%02X%s", FUNC_MACS[functionId][i], i < 5 ? ":" : "");
                }
                Serial.println();
                setBleMac(FUNC_MACS[functionId]);
                delay(50);
            }

            // Build device name with suffix for unique identification
            String deviceName = bruceConfigPins.bleName;
            if (deviceName.isEmpty()) { deviceName = "keyboard_99"; }

            Serial.printf("[ducky_startKb] Device name: %s\n", deviceName.c_str());

            // Check if BLE needs initialization
            if (!NimBLEDevice::isInitialized()) {
                Serial.println("[ducky_startKb] Initializing BLE stack...");
                if (!radioSafeBleInit(std::string(deviceName.c_str()), false)) {
                    displayError(radioLowRamError("Low RAM: free WiFi/SD"), true);
                    returnToMenu = true;
                    return;
                }
                Serial.println("[ducky_startKb] BLE stack initialized");
                delay(50);
            } else {
                Serial.println("[ducky_startKb] BLE stack already initialized");
                // Stop any existing advertising
                if (NimBLEDevice::getAdvertising()) {
                    NimBLEDevice::getAdvertising()->stop();
                    Serial.println("[ducky_startKb] Stopped existing advertising");
                }
            }

            // Increment active instance count
            activeBLEInstances++;
            Serial.printf("[ducky_startKb] Active BLE instances: %d\n", activeBLEInstances);

            // Create HID service
            hid = new BleKeyboard(deviceName, "BruceFW", 100);
            Serial.println("[ducky_startKb] New BleKeyboard created");

            // Set hid_ble to point to the active instance
            hid_ble = hid;
            Serial.printf("[ducky_startKb] hid_ble now points to instance %p\n", hid_ble);

            const uint8_t *layout =
                (const uint8_t *)pgm_read_ptr(&keyboardLayouts[bruceConfig.badUSBBLEKeyboardLayout]);

            // Start the HID service
            hid->begin(layout);
            hid->setDelay(bruceConfig.badUSBBLEKeyDelay);

            // CRITICAL: Wait for HID service to be fully registered
            delay(200);

            // Force a clean state
            hid->releaseAll();

            Serial.println("[ducky_startKb] HID service started, advertising");
            return;
        } else {
#if defined(USB_as_HID)
            if (duckyUsbKeyboard == nullptr) duckyUsbKeyboard = new USBHIDKeyboard();
            hid = duckyUsbKeyboard;
            USB.begin();

            while (!tud_mounted()) {
                printStatusBadUSBBLE("Waiting USB Host...");
                delay(500);
            }

            printStatusBadUSBBLE("USB Host Connected");
#else
            mySerial.begin(
                CH9329_DEFAULT_BAUDRATE,
                SERIAL_8N1,
                bruceConfigPins.badusb_bus.rx,
                bruceConfigPins.badusb_bus.tx
            );
            delay(100);
            hid = new CH9329_Keyboard_();
#endif
        }
    }

    if (ble) {
        if (hid->isConnected()) {
            Serial.println("BLE Already connected, updating settings");
            const uint8_t *layout =
                (const uint8_t *)pgm_read_ptr(&keyboardLayouts[bruceConfig.badUSBBLEKeyboardLayout]);
            hid->setLayout(layout);
            hid->setDelay(bruceConfig.badUSBBLEKeyDelay);
            return;
        }

        Serial.println("Starting/restarting BLE advertising");
        const uint8_t *layout =
            (const uint8_t *)pgm_read_ptr(&keyboardLayouts[bruceConfig.badUSBBLEKeyboardLayout]);
        hid->begin(layout);
        hid->setDelay(bruceConfig.badUSBBLEKeyDelay);
    } else {
#if defined(USB_as_HID)
        const uint8_t *layout =
            (const uint8_t *)pgm_read_ptr(&keyboardLayouts[bruceConfig.badUSBBLEKeyboardLayout]);
        hid->begin(layout);
        hid->setDelay(bruceConfig.badUSBBLEKeyDelay);
#else
        mySerial.begin(
            CH9329_DEFAULT_BAUDRATE, SERIAL_8N1, bruceConfigPins.badusb_bus.rx, bruceConfigPins.badusb_bus.tx
        );
        delay(100);
        const uint8_t *layout =
            (const uint8_t *)pgm_read_ptr(&keyboardLayouts[bruceConfig.badUSBBLEKeyboardLayout]);
        hid->begin(mySerial, layout);
        hid->setDelay(bruceConfig.badUSBBLEKeyDelay);
#endif
    }
}

// ============================================================================
// DUCKY SETUP - Main entry for BadUSB/BLE script runner
// ============================================================================

// Shown when the user backs out (Esc)
// Returns true to go back to the start prompt, false to leave BadUSB.
static bool duckyBackOutMenu(FS *fs, String &script, bool afterRun) {
    while (true) {
        int choice = 0; // 0 = exit
        options = {};
        options.push_back({afterRun ? "Run again" : "Start script", [&]() { choice = 1; }});
        options.push_back({"Load new script", [&]() { choice = 2; }});
        options.push_back({"Exit", [&]() { choice = 0; }});
        loopOptions(options);

        if (choice == 1) return true;
        if (choice == 2) {
            String newScript = loopSD(*fs, true);
            if (newScript != "") {
                script = newScript;
                return true;
            }
            continue; // file picker cancelled: back to this menu
        }
        return false; // Exit, or backing out of the menu
    }
}

void ducky_setup(HIDInterface *&hid, bool ble) {
    Serial.println("Ducky typer begin");

    if (ble && bruceConfig.badUSBBLEKeyDelay < 50) {
        displayWarning("Key delay is below 50ms. You may experience issues with missing keys.", true);
    }

    tft.fillScreen(bruceConfig.bgColor);

    FS *fs = nullptr;
    bool first_time = true;

    tft.fillScreen(bruceConfig.bgColor);
    String bad_script = "";
    options = {};

    if (setupSdCard()) {
        options.push_back({"SD Card", [&]() { fs = &SD; }});
    }
    options.push_back({"LittleFS", [&]() { fs = &LittleFS; }});
    options.push_back({"Main Menu", [&]() { fs = nullptr; }});

    loopOptions(options);

    if (fs != nullptr) {
        bad_script = loopSD(*fs, true);
        if (bad_script == "") {
            displayWarning("Canceled", true);
            returnToMenu = true;
            goto EXIT;
        }
    StartRunningScript:
        printHeaderBadUSBBLE(bad_script);
        printStatusBadUSBBLE("Preparing");

        if (first_time) {
            printStatusBadUSBBLE("Preparing USB");
            // Double cleanup before starting
            if (ble) safeCleanupDuckyBLE(hid);
            ducky_startKb(hid, ble, 2); // functionId 2 = BadUSB
            if (returnToMenu || hid == nullptr) goto EXIT;
            first_time = false;
            if (!ble) {
#if !defined(USB_as_HID)
                mySerial.write(0x00);
                while (mySerial.available() <= 0) {
                    if (mySerial.available() <= 0) {
                        displayTextLine("CH9329 -> USB");
                        delay(200);
                        mySerial.write(0x00);
                    } else break;
                    if (check(EscPress)) {
                        displayError("CH9329 not found");
                        delay(500);
                        goto EXIT;
                    }
                }
#endif
                printStatusBadUSBBLE("Preparing USB");
                delay(2000);
            } else {
                printStatusBadUSBBLE("Waiting Victim");
                while (!hid->isConnected() && !check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }
                if (hid->isConnected()) {
                    BLEConnected = true;
                    printStatusBadUSBBLE("Preparing BLE");
                    delay(1000);
                } else {
                    displayWarning("Canceled", true);
                    goto EXIT;
                }
            }
        }
        printStatusBadUSBBLE(String(BTN_ALIAS) + " to start, Esc for more");
        if (!waitForButtonPress()) {
            if (duckyBackOutMenu(fs, bad_script, false)) goto StartRunningScript;
            goto EXIT;
        }
        delay(200);
        key_input(*fs, bad_script, hid);

        printStatusBadUSBBLE("Finished - " + String(BTN_ALIAS) + " to restart, Esc for more");
        if (waitForButtonPress()) goto StartRunningScript;

        if (duckyBackOutMenu(fs, bad_script, true)) goto StartRunningScript;
    }
EXIT:
    if (!ble) {
        duckyReleaseWiredHid(hid);
#if !defined(USB_as_HID)
        mySerial.end();
        Serial.begin(115200);
#endif
    }
    if (ble) safeCleanupDuckyBLE(hid);
    returnToMenu = true;
}

static void duckyTrimTrailingSpaces(String &s) {
    while (s.length() > 0 && s[s.length() - 1] == ' ') { s.remove(s.length() - 1); }
}

// Presses the keys that follow a key/modifier command, e.g. the "ALT DELETE" in "CTRL ALT DELETE".
// If the first token is a key name, every space-separated token is pressed as a key (or typed
// character by character when it is not a key name). Otherwise the whole argument is typed ("GUI r").
static void duckyPressKeys(HIDInterface *hid, const String &arg) {
    int sp = arg.indexOf(' ');
    String first = (sp < 0) ? arg : arg.substring(0, sp);
    DuckyCommandLookup *firstCmd = findDuckyCommand(first.c_str());
    if (firstCmd == nullptr || firstCmd->type != DuckyCommandType_Cmd) {
        for (int idx = 0; idx < (int)arg.length(); idx++) hid->press(arg.charAt(idx));
        return;
    }

    int start = 0;
    while (start < (int)arg.length()) {
        int end = arg.indexOf(' ', start);
        if (end < 0) end = arg.length();
        String token = arg.substring(start, end);
        if (token.length() > 0) {
            DuckyCommandLookup *tokenCmd = findDuckyCommand(token.c_str());
            if (tokenCmd != nullptr && tokenCmd->type == DuckyCommandType_Cmd) {
                hid->press(tokenCmd->key);
            } else {
                for (int idx = 0; idx < (int)token.length(); idx++) hid->press(token.charAt(idx));
            }
        }
        start = end + 1;
    }
}

// True when a line at or after index `from` is exactly `token` (trimmed). Used for the STRING /
// STRINGLN opener rule, so a bare STRINGLN only opens a block when its END_ marker exists later.
static bool duckyLineExistsAfter(const std::vector<String> &lines, size_t from, const char *token) {
    for (size_t i = from; i < lines.size(); i++) {
        String t = lines[i];
        t.trim();
        if (t == token) return true;
    }
    return false;
}

// ============================================================================
// DUCKYSCRIPT 3.0 - Line-index interpreter
// All interpreter state lives in one DuckyRunner per run (no static state).
// ============================================================================

#define DUCKY_MAX_LINES 4000
#define DUCKY_MIN_FREE_HEAP 20000
#define DUCKY_MAX_CALL_DEPTH 8

namespace {

enum DuckyBlockKind {
    DuckyBlock_None,
    DuckyBlock_If,
    DuckyBlock_ElseIf,
    DuckyBlock_Else,
    DuckyBlock_EndIf,
    DuckyBlock_While,
    DuckyBlock_EndWhile,
    DuckyBlock_Function,
    DuckyBlock_EndFunction
};

// Jump table built once by duckyBuildProgram(). Indexed by line; -1 means "no target".
struct DuckyProgram {
    // IF / ELSE IF: next branch line (ELSE IF or ELSE) or END_IF, taken when the condition is false.
    // WHILE: END_WHILE. END_WHILE: WHILE. FUNCTION: END_FUNCTION.
    std::vector<int> jump;
    // ELSE / ELSE IF: its END_IF, taken when the line is reached by falling out of a true branch.
    std::vector<int> blockEnd;
    // Function name -> line index of its FUNCTION line.
    std::map<String, size_t> functions;
};

// "Line N: " prefix used by parse and runtime messages (N is 1-based).
String duckyLineTag(size_t lineIndex) { return "Line " + String((unsigned long)(lineIndex + 1)) + ": "; }

// True when trimmed text `t` is `word`, or starts with `word` followed by a space or '('.
bool duckyStartsWithWord(const String &t, const char *word) {
    size_t n = strlen(word);
    if (!t.startsWith(word)) return false;
    if (t.length() == n) return true;
    char c = t.charAt(n);
    return c == ' ' || c == '(';
}

// Classifies a trimmed line as a block keyword (IF, ELSE IF, WHILE, FUNCTION, ...).
DuckyBlockKind duckyBlockKind(const String &t) {
    if (t == "END_IF") return DuckyBlock_EndIf;
    if (t == "END_WHILE") return DuckyBlock_EndWhile;
    if (t == "END_FUNCTION") return DuckyBlock_EndFunction;
    if (t == "ELSE") return DuckyBlock_Else;
    if (duckyStartsWithWord(t, "ELSE IF")) return DuckyBlock_ElseIf;
    if (duckyStartsWithWord(t, "IF")) return DuckyBlock_If;
    if (duckyStartsWithWord(t, "WHILE")) return DuckyBlock_While;
    if (duckyStartsWithWord(t, "FUNCTION")) return DuckyBlock_Function;
    return DuckyBlock_None;
}

// Condition text after a keyword (keywordLen chars), with a trailing " THEN" removed.
String duckyConditionText(const String &t, size_t keywordLen) {
    String rest = t.substring(keywordLen);
    rest.trim();
    if (rest.endsWith("THEN")) {
        int p = rest.length() - 4;
        if (p == 0 || rest.charAt(p - 1) == ' ' || rest.charAt(p - 1) == ')') {
            rest = rest.substring(0, p);
            rest.trim();
        }
    }
    return rest;
}

// Function name from "FUNCTION NAME" or "FUNCTION NAME()". Empty when there is no name.
String duckyFunctionName(const String &t) {
    String name = t.substring(strlen("FUNCTION"));
    name.trim();
    if (name.endsWith("()")) name = name.substring(0, name.length() - 2);
    name.trim();
    return name;
}

bool duckyIsIdentifier(const String &s) {
    if (s.length() == 0) return false;
    char first = s.charAt(0);
    if (first >= '0' && first <= '9') return false;
    for (unsigned int i = 0; i < s.length(); i++) {
        char c = s.charAt(i);
        if (!(isAlphaNumeric(c) || c == '_')) return false;
    }
    return true;
}

// Recognises a function call statement "NAME()". On success `name` holds NAME.
bool duckyCallName(const String &t, String &name) {
    if (!t.endsWith("()")) return false;
    name = t.substring(0, t.length() - 2);
    return duckyIsIdentifier(name);
}

// Matches block keywords once, before anything is typed. Lines inside REM_BLOCK and STRING blocks are
// skipped, using the same opener rules as the runner. On error `err` gets "Line N: ..." and false is
// returned.
bool duckyBuildProgram(const std::vector<String> &lines, DuckyProgram &prog, String &err) {
    struct Open {
        DuckyBlockKind kind;
        size_t line;
        size_t lastBranch; // the IF, or the latest ELSE / ELSE IF
        bool hasElse;
        std::vector<size_t> branches; // ELSE / ELSE IF lines of this IF
    };

    prog.jump.assign(lines.size(), -1);
    prog.blockEnd.assign(lines.size(), -1);
    prog.functions.clear();
    std::vector<Open> open;
    bool inRem = false;
    int strBlock = 0; // 1 = STRING, 2 = STRINGLN

    for (size_t i = 0; i < lines.size(); i++) {
        String t = lines[i];
        t.trim();
        if (inRem) {
            if (t == "END_REM") inRem = false;
            continue;
        }
        if (strBlock != 0) {
            if (t == (strBlock == 1 ? "END_STRING" : "END_STRINGLN")) strBlock = 0;
            continue;
        }
        if (t == "REM_BLOCK") {
            inRem = true;
            continue;
        }
        if (t == "STRING" && duckyLineExistsAfter(lines, i + 1, "END_STRING")) {
            strBlock = 1;
            continue;
        }
        if (t == "STRINGLN" && duckyLineExistsAfter(lines, i + 1, "END_STRINGLN")) {
            strBlock = 2;
            continue;
        }

        DuckyBlockKind kind = duckyBlockKind(t);
        if (kind == DuckyBlock_None) continue;

        if (kind == DuckyBlock_If || kind == DuckyBlock_While) {
            Open o = {kind, i, i, false, {}};
            open.push_back(o);
        } else if (kind == DuckyBlock_Function) {
            if (!open.empty()) {
                err = duckyLineTag(i) + "FUNCTION inside block";
                return false;
            }
            String name = duckyFunctionName(t);
            if (!duckyIsIdentifier(name)) {
                err = duckyLineTag(i) + "bad FUNCTION name";
                return false;
            }
            if (prog.functions.count(name) > 0) {
                err = duckyLineTag(i) + "duplicate FUNCTION";
                return false;
            }
            prog.functions[name] = i;
            Open o = {kind, i, i, false, {}};
            open.push_back(o);
        } else if (kind == DuckyBlock_Else || kind == DuckyBlock_ElseIf) {
            if (open.empty() || open.back().kind != DuckyBlock_If) {
                err = duckyLineTag(i) + (kind == DuckyBlock_Else ? "ELSE without IF" : "ELSE IF without IF");
                return false;
            }
            Open &b = open.back();
            if (b.hasElse) {
                err = duckyLineTag(i) + "ELSE after ELSE";
                return false;
            }
            prog.jump[b.lastBranch] = (int)i; // the previous branch, when false, continues here
            b.lastBranch = i;
            b.branches.push_back(i);
            if (kind == DuckyBlock_Else) b.hasElse = true;
        } else if (kind == DuckyBlock_EndIf) {
            if (open.empty() || open.back().kind != DuckyBlock_If) {
                err = duckyLineTag(i) + "END_IF without IF";
                return false;
            }
            Open b = open.back();
            open.pop_back();
            prog.jump[b.lastBranch] = (int)i; // last branch, when false, goes to END_IF
            for (size_t br : b.branches) prog.blockEnd[br] = (int)i;
        } else if (kind == DuckyBlock_EndWhile) {
            if (open.empty() || open.back().kind != DuckyBlock_While) {
                err = duckyLineTag(i) + "END_WHILE without WHILE";
                return false;
            }
            size_t w = open.back().line;
            open.pop_back();
            prog.jump[w] = (int)i;
            prog.jump[i] = (int)w;
        } else if (kind == DuckyBlock_EndFunction) {
            if (open.empty() || open.back().kind != DuckyBlock_Function) {
                err = duckyLineTag(i) + "END_FUNCTION without FUNCTION";
                return false;
            }
            size_t f = open.back().line;
            open.pop_back();
            prog.jump[f] = (int)i;
        }
    }

    if (!open.empty()) {
        const Open &b = open.back();
        const char *endName = "END_FUNCTION";
        if (b.kind == DuckyBlock_If) endName = "END_IF";
        else if (b.kind == DuckyBlock_While) endName = "END_WHILE";
        err = duckyLineTag(b.line) + "missing " + endName;
        return false;
    }
    return true;
}

const char duckyRandomLowerPool[] = "abcdefghijklmnopqrstuvwxyz";
const char duckyRandomUpperPool[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
const char duckyRandomDigitPool[] = "0123456789";
const char duckyRandomSpecialPool[] = "!@#$%^&*()";
const char duckyRandomAnyPool[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!@#$%^&*()";

// One random character of a RANDOM_* class: 0 lowercase, 1 uppercase, 2 letter, 3 number, 4 special, 5 any.
char duckyRandomChar(uint8_t cls) {
    const char *pool = duckyRandomAnyPool;
    long count = (long)(sizeof(duckyRandomAnyPool) - 1);
    switch (cls) {
        case 0:
            pool = duckyRandomLowerPool;
            count = (long)(sizeof(duckyRandomLowerPool) - 1);
            break;
        case 1:
            pool = duckyRandomUpperPool;
            count = (long)(sizeof(duckyRandomUpperPool) - 1);
            break;
        case 2: // the first 52 entries of the any-pool are the letters
            count = 52;
            break;
        case 3:
            pool = duckyRandomDigitPool;
            count = (long)(sizeof(duckyRandomDigitPool) - 1);
            break;
        case 4:
            pool = duckyRandomSpecialPool;
            count = (long)(sizeof(duckyRandomSpecialPool) - 1);
            break;
        default: break;
    }
    return pool[random(0, count)];
}

// Interpreter state for one run of a script. Created fresh by key_input() for every script.
struct DuckyRunner {
    HIDInterface *kb;
    std::vector<String> lines;
    DuckyProgram prog;
    std::map<String, String> duckyDefines;
    std::map<String, uint16_t> vars;
    DuckyExprContext ctx;

    // Delay and block state (reset on every run)
    int nextStringDelay = -1;
    int defaultStringDelay = -1; // -1: not set by the script, use the key delay setting
    int defaultCmdDelay = 0;
    bool inRemBlock = false;
    int stringBlock = 0; // 1 = STRING ... END_STRING, 2 = STRINGLN ... END_STRINGLN

    // Host lock state saved by SAVE_HOST_KEYBOARD_LOCK_STATE (bit0 Num, bit1 Caps, bit2 Scroll).
    uint8_t savedLocks = 0;
    bool hasSavedLocks = false;

    // Keys held by HOLD. They are re-pressed after every other command's releaseAll().
    std::vector<uint8_t> held;

    // Last command. REPEAT re-runs it, so these persist across lines.
    String Command;
    String Argument;
    char cmdName[40] = "";

    // DuckyScript 3.0 built-in settings ($_JITTER_*, $_RANDOM_*)
    bool jitterEnabled = false;
    uint16_t jitterMax = 20;
    uint16_t randomMin = 0;
    uint16_t randomMax = 9;

    // Set when LED_R / LED_G / LED_OFF ran, so the configured LED state is restored when the run ends.
    bool ledTouched = false;

    // Control flow and status
    bool stopped = false; // stop executing (error, Esc, STOP_PAYLOAD)
    bool aborted = false; // stopped by an error or by the user (no "Finished" status)
    bool restartRequested = false;
    bool returning = false; // RETURN executed inside a function
    uint16_t returnValue = 0;
    int callDepth = 0;
    size_t curLine = 0; // line being executed (for error messages)
    uint32_t startMillis = 0;

    explicit DuckyRunner(HIDInterface *hid) : kb(hid) {
        ctx.vars = &vars;
        ctx.user = this;
        ctx.getBuiltin = &DuckyRunner::hookGetBuiltin;
        ctx.setBuiltin = &DuckyRunner::hookSetBuiltin;
        ctx.callFunction = &DuckyRunner::hookCallFunction;
    }

    ~DuckyRunner() {
#if defined(HAS_RGB_LED)
        if (ledTouched) ledSetup(); // back to the colour / effect from the LED settings
#endif
    }

    // Resets everything to the state of a fresh run (used for the first run and after RESTART_PAYLOAD).
    void reset() {
        vars.clear();
        duckyDefines.clear();
        nextStringDelay = -1;
        defaultStringDelay = -1;
        defaultCmdDelay = 0;
        inRemBlock = false;
        stringBlock = 0;
        held.clear();
        savedLocks = 0;
        hasSavedLocks = false;
        Command = "";
        Argument = "";
        cmdName[0] = '\0';
        jitterEnabled = false;
        jitterMax = 20;
        randomMin = 0;
        randomMax = 9;
        stopped = false;
        aborted = false;
        restartRequested = false;
        returning = false;
        returnValue = 0;
        callDepth = 0;
        curLine = 0;
        startMillis = millis();
        kb->setDelay(bruceConfig.badUSBBLEKeyDelay);
        kb->releaseAll();
    }

    // Shows a runtime error in red and stops the script. Only the first error is shown.
    void fail(size_t lineIndex, const String &msg) {
        if (stopped) return;
        stopped = true;
        aborted = true;
        printTFTBadUSBBLE(duckyLineTag(lineIndex) + msg, ALCOLOR, true);
    }

    // Extra delay in ms for jitter (0 when off). The key commands apply it.
    int jitterDelay() {
        if (!jitterEnabled) return 0;
        return (int)random(0, (long)jitterMax + 1);
    }

    // Types STRING / STRINGLN / RANDOM_* text, polling for pause between characters.
    // STRING_DELAY / DEFAULT_STRING_DELAY is the time per character. It is spent after the key is released:
    // a key held for long makes the host auto-repeat it. With jitter on, each character also gets a random delay.
    void typeText(const String &text, bool newline) {
        const unsigned int CHUNK = 12;
        const int scriptDelay = nextStringDelay >= 0 ? nextStringDelay : defaultStringDelay; // -1: not set
        // The keyboard waits `hold` twice per character: after the press and after the release
        // Split the script delay in half, but never more than the configured key delay (which is already split in half).
        int hold = bruceConfig.badUSBBLEKeyDelay;
        if (scriptDelay >= 0) hold = min(hold, scriptDelay / 2);
        const int gap = scriptDelay >= 0 ? scriptDelay - 2 * hold : 0;
        const unsigned int len = text.length();
        kb->setDelay(hold);
        for (unsigned int i = 0; i < len && !stopped; i++) {
            kb->print(String(text.charAt(i)));
            const int extra = gap + jitterDelay();
            if (extra > 0) waitMs(extra);
            else if ((i + 1) % CHUNK == 0 && !pausePoll()) break;
        }
        if (newline && !stopped) {
            kb->println();
            waitMs(gap);
        }
        nextStringDelay = -1;
        kb->setDelay(bruceConfig.badUSBBLEKeyDelay);
    }

    // Resolves a HOLD / RELEASE argument: a single character or a key name. False when unknown.
    bool resolveHoldKey(const String &arg, uint8_t &out) {
        String a = arg;
        a.trim();
        if (a.length() == 1) {
            out = (uint8_t)a.charAt(0);
            return true;
        }
        DuckyCommandLookup *cmd = findDuckyCommand(a.c_str());
        if (cmd == nullptr || cmd->type != DuckyCommandType_Cmd) return false;
        out = (uint8_t)cmd->key; // copied before any other lookup (shared cache)
        return true;
    }

    // HOLD <key> (press == true) or RELEASE <key> (press == false). `verb` is used in the error text.
    void holdOrRelease(const char *verb, const String &arg, bool press) {
        uint8_t k = 0;
        if (!resolveHoldKey(arg, k)) {
            fail(curLine, String(verb) + " needs a key");
            return;
        }
        auto it = std::find(held.begin(), held.end(), k);
        if (press) {
            kb->press(k);
            if (it == held.end()) held.push_back(k);
        } else {
            kb->release(k);
            if (it != held.end()) held.erase(it);
        }
    }

    // Waits until host LED `lock` (0 num, 1 caps, 2 scroll) matches `mode` (0 on, 1 off, 2 change).
    // False when the user cancelled with Esc (the script is stopped).
    bool waitForHostLed(int lock, int mode) {
        const char *const lockNames[] = {"NUM", "CAPS", "SCROLL"};
        const uint8_t mask = (uint8_t)(1 << lock); // bit0 NumLock, bit1 CapsLock, bit2 ScrollLock
        const bool startedOn = (hostLeds() & mask) != 0;
        printStatusBadUSBBLE(String("Waiting for ") + lockNames[lock]);
        while (true) {
            const bool on = (hostLeds() & mask) != 0;
            const bool done = mode == 0 ? on : (mode == 1 ? !on : on != startedOn);
            if (done) break;
            vTaskDelay(pdMS_TO_TICKS(10));
            if (check(EscPress)) {
                stopped = true;
                aborted = true;
                printStatusBadUSBBLE("Canceled");
                return false;
            }
        }
        printStatusBadUSBBLE("Running");
        tft.setTextSize(FP);
        return true;
    }

    // Presses the lock keys whose host state differs from `wanted` (bit0 Num, bit1 Caps, bit2 Scroll).
    // Each press is confirmed through the host LED report. False when a lock never changed.
    bool restoreHostLocks(uint8_t wanted) {
        static const uint8_t lockKeys[3] = {KEY_NUM_LOCK, KEY_CAPS_LOCK, KEY_SCROLL_LOCK};
        bool ok = true;
        for (int lock = 0; lock < 3 && !stopped; lock++) {
            const uint8_t mask = (uint8_t)(1 << lock);
            if (((hostLeds() ^ wanted) & mask) == 0) continue;
            kb->press(lockKeys[lock]);
            kb->release(lockKeys[lock]);
            // The host answers with an LED report; wait up to 1 s for it.
            for (int i = 0; i < 100 && ((hostLeds() ^ wanted) & mask) != 0; i++)
                vTaskDelay(pdMS_TO_TICKS(10));
            if (((hostLeds() ^ wanted) & mask) != 0) ok = false;
        }
        return ok;
    }

    // ---- Built-in variables -------------------------------------------------------------------

    // Host keyboard LEDs: bit0 NumLock, bit1 CapsLock, bit2 ScrollLock. 0 when the host reports nothing.
    uint8_t hostLeds() {
        if (kb == nullptr || !kb->hasLedState()) return 0;
        return kb->getLedState();
    }

    uint16_t randomInt() {
        long lo = randomMin;
        long hi = randomMax;
        if (lo > hi) {
            long tmp = lo;
            lo = hi;
            hi = tmp;
        }
        return (uint16_t)random(lo, hi + 1);
    }

    bool getBuiltin(const String &name, uint16_t &out) {
        if (name == "$_JITTER_ENABLED") out = jitterEnabled ? 1 : 0;
        else if (name == "$_JITTER_MAX") out = jitterMax;
        else if (name == "$_RANDOM_MIN") out = randomMin;
        else if (name == "$_RANDOM_MAX") out = randomMax;
        else if (name == "$_RANDOM_INT") out = randomInt();
        else if (name == "$_NUMLOCK_ON") out = static_cast<uint16_t>(hostLeds() & 1);
        else if (name == "$_CAPSLOCK_ON") out = static_cast<uint16_t>((hostLeds() >> 1) & 1);
        else if (name == "$_SCROLLLOCK_ON") out = static_cast<uint16_t>((hostLeds() >> 2) & 1);
        else return false;
        return true;
    }

    bool setBuiltin(const String &name, uint16_t value) {
        if (name == "$_JITTER_ENABLED") jitterEnabled = value != 0;
        else if (name == "$_JITTER_MAX") jitterMax = value;
        else if (name == "$_RANDOM_MIN") randomMin = value;
        else if (name == "$_RANDOM_MAX") randomMax = value;
        else return false; // read-only or unknown
        return true;
    }

    static bool hookGetBuiltin(void *user, const String &name, uint16_t &out) {
        return static_cast<DuckyRunner *>(user)->getBuiltin(name, out);
    }
    static bool hookSetBuiltin(void *user, const String &name, uint16_t value) {
        return static_cast<DuckyRunner *>(user)->setBuiltin(name, value);
    }
    static bool hookCallFunction(void *user, const String &name, uint16_t &out) {
        return static_cast<DuckyRunner *>(user)->callFunction(name, out);
    }

    // ---- Expressions ----------------------------------------------------------------------------

    // Evaluates an expression. On error the message is shown on line `lineIndex` and false is returned.
    bool eval(size_t lineIndex, const String &expr, uint16_t &out) {
        String err;
        if (duckyEvalExpr(expr, ctx, out, err)) return true;
        fail(lineIndex, err);
        return false;
    }

    bool evalCondition(size_t lineIndex, const String &expr, bool &out) {
        uint16_t v = 0;
        if (!eval(lineIndex, expr, v)) return false;
        out = v != 0;
        return true;
    }

    // Numeric argument of DELAY, DEFAULT_DELAY, STRING_DELAY, REPEAT, ... Expressions and variables are
    // evaluated; a plain number that is not an expression keeps the old Argument.toInt() meaning.
    bool numArg(size_t lineIndex, const String &arg, int &out) {
        uint16_t v = 0;
        String err;
        if (duckyEvalExpr(arg, ctx, v, err)) {
            out = v;
            return true;
        }
        if (arg.indexOf('$') < 0 && arg.indexOf('(') < 0) {
            out = arg.toInt();
            return true;
        }
        fail(lineIndex, err);
        return false;
    }

    // ---- Functions ------------------------------------------------------------------------------

    // Runs a user function. Returns false if the script stopped inside it.
    bool callFunction(const String &name, uint16_t &out) {
        const size_t callerLine = curLine;
        std::map<String, size_t>::iterator it = prog.functions.find(name);
        if (it == prog.functions.end()) {
            fail(callerLine, "unknown function " + name);
            return false;
        }
        if (callDepth >= DUCKY_MAX_CALL_DEPTH) {
            fail(callerLine, "Function depth > 8");
            return false;
        }
        const size_t funcLine = it->second;
        callDepth++;
        returnValue = 0;
        returning = false;
        runRange(funcLine + 1, (size_t)prog.jump[funcLine]); // body ends before END_FUNCTION
        out = returnValue;
        returning = false;
        callDepth--;
        curLine = callerLine;
        return !stopped;
    }

    // ---- Execution ------------------------------------------------------------------------------

    // Polls for a pause/resume request
    bool pausePoll() {
        if (!check(SelPress)) return true;
        if (handlePauseResume()) return true;
        stopped = true;
        aborted = true;
        return false;
    }

    // Delay that stays responsive
    void waitMs(int ms) {
        const uint32_t until = millis() + (uint32_t)ms;
        while (!stopped) {
            const int32_t left = (int32_t)(until - millis());
            if (left <= 0) break;
            delay(left < 20 ? left : 20);
            if (!pausePoll()) break;
        }
    }

    // Runs lines [start, end) until the range ends, or the script stops, restarts or returns.
    void runRange(size_t start, size_t end) {
        size_t pc = start;
        while (pc < end && !stopped && !restartRequested && !returning) {
            previousMillis = millis();
            if (check(SelPress)) {
                if (!handlePauseResume()) {
                    stopped = true;
                    aborted = true;
                    break;
                }
            }
            execLine(pc);
            if (!stopped) printDecimalTime(millis() - startMillis);
        }
    }

    // Executes the line at pc and sets pc to the next line to run.
    void execLine(size_t &pc) {
        const size_t here = pc;
        pc = here + 1; // default: next line. Jumps overwrite pc below.
        curLine = here;
        String line = lines[here];

        // REM_BLOCK ... END_REM: everything is ignored.
        if (inRemBlock) {
            String t = line;
            t.trim();
            if (t == "END_REM") inRemBlock = false;
            return;
        }

        // STRING ... END_STRING / STRINGLN ... END_STRINGLN: each line is typed as text.
        if (stringBlock != 0) {
            String t = line;
            t.trim();
            if (t == (stringBlock == 1 ? "END_STRING" : "END_STRINGLN")) {
                stringBlock = 0;
                if (defaultCmdDelay > 0) waitMs(defaultCmdDelay);
                return;
            }
            if (!duckyDefines.empty()) applyDuckyDefines(line, duckyDefines);
            String text = line;
            if (stringBlock == 1) text.trim();                 // STRING: whitespace stripped, lines joined
            else if (text.startsWith("\t")) text.remove(0, 1); // STRINGLN: only the first tab stripped
            if (text.length() > 0 || stringBlock == 2) {
                typeText(text, stringBlock == 2);
                printTFTBadUSBBLE(text, TFT_WHITE, true);
            }
            return;
        }

        if (line.length() == 0) return;

        // Block openers. A bare STRING/STRINGLN only opens a block when its END_ marker exists later,
        // so older scripts using a bare STRINGLN as "press ENTER" keep working.
        String bare = line;
        bare.trim();
        if (bare == "REM_BLOCK") {
            inRemBlock = true;
            return;
        }
        if (bare == "STRING" && duckyLineExistsAfter(lines, here + 1, "END_STRING")) {
            stringBlock = 1;
            return;
        }
        if (bare == "STRINGLN" && duckyLineExistsAfter(lines, here + 1, "END_STRINGLN")) {
            stringBlock = 2;
            return;
        }

        // DEFINE stores a constant; every other line has its constants expanded first.
        if (parseDuckyDefine(line, duckyDefines)) return;
        if (!duckyDefines.empty()) applyDuckyDefines(line, duckyDefines);

        String t = line; // trimmed, after DEFINE expansion
        t.trim();

        // (a) Variables: VAR $X = expr, VAR $X, $X = expr
        {
            String err;
            int assigned = duckyTryAssign(t, ctx, err);
            if (assigned == 1) return;
            if (assigned < 0) {
                fail(here, err);
                return;
            }
        }

        // (b) Flow control and script-level keywords
        DuckyBlockKind kind = duckyBlockKind(t);
        // A block keyword the pre-scan did not match (only possible when a DEFINE creates it) must not jump.
        const bool needsJump = kind == DuckyBlock_If || kind == DuckyBlock_While ||
                               kind == DuckyBlock_EndWhile || kind == DuckyBlock_Function;
        const bool needsBlockEnd = kind == DuckyBlock_Else || kind == DuckyBlock_ElseIf;
        if ((needsJump && prog.jump[here] < 0) || (needsBlockEnd && prog.blockEnd[here] < 0)) {
            fail(here, "unmatched block keyword");
            return;
        }
        if (kind == DuckyBlock_If) {
            bool cond = false;
            if (!evalCondition(here, duckyConditionText(t, 2), cond)) return;
            if (cond) return; // take this branch: the body follows

            // False: walk ELSE IF / ELSE / END_IF until a branch is taken. The chain is handled here, so an
            // ELSE IF is only ever run by its own condition, never by falling through.
            size_t next = (size_t)prog.jump[here];
            while (true) {
                String nt = lines[next];
                if (!duckyDefines.empty()) applyDuckyDefines(nt, duckyDefines);
                nt.trim();
                if (duckyBlockKind(nt) == DuckyBlock_ElseIf) {
                    if (!evalCondition(next, duckyConditionText(nt, 7), cond)) return;
                    if (cond) {
                        pc = next + 1;
                        return;
                    }
                    next = (size_t)prog.jump[next];
                    continue;
                }
                pc = next + 1; // ELSE body, or END_IF when there is no ELSE
                return;
            }
        }
        if (kind == DuckyBlock_Else || kind == DuckyBlock_ElseIf) {
            // Reached by falling out of a true branch: skip the rest of the IF.
            pc = (size_t)prog.blockEnd[here] + 1;
            return;
        }
        if (kind == DuckyBlock_EndIf) return;
        if (kind == DuckyBlock_While) {
            vTaskDelay(1);
            if (check(EscPress)) {
                printStatusBadUSBBLE("Canceled");
                stopped = true;
                aborted = true;
                return;
            }
            bool cond = false;
            if (!evalCondition(here, duckyConditionText(t, 5), cond)) return;
            if (!cond) pc = (size_t)prog.jump[here] + 1; // leave the loop
            return;
        }
        if (kind == DuckyBlock_EndWhile) {
            pc = (size_t)prog.jump[here]; // back to WHILE, which tests the condition again
            return;
        }
        if (kind == DuckyBlock_Function) {
            pc = (size_t)prog.jump[here] + 1; // definitions are skipped, not run
            return;
        }
        if (kind == DuckyBlock_EndFunction) {
            // Only reached if a body runs into END_FUNCTION (runRange normally stops before it).
            if (callDepth == 0) {
                fail(here, "END_FUNCTION outside function");
                return;
            }
            returnValue = 0;
            returning = true;
            return;
        }
        if (duckyStartsWithWord(t, "RETURN")) {
            if (callDepth == 0) {
                fail(here, "RETURN outside function");
                return;
            }
            uint16_t v = 0;
            String expr = t.substring(6);
            expr.trim();
            if (expr.length() > 0 && !eval(here, expr, v)) return;
            returnValue = v;
            returning = true;
            return;
        }
        if (t == "RESTART_PAYLOAD") {
            restartRequested = true;
            return;
        }
        if (t == "STOP_PAYLOAD") {
            stopped = true;
            return;
        }
        String callee;
        if (duckyCallName(t, callee)) {
            uint16_t ignored = 0;
            callFunction(callee, ignored);
            return;
        }

        // (c) Commands: REPEAT, then the command table. A REPEAT line only sets the count; the
        // previous command is run that many times.
        // `t` is trimmed, so scripts may indent the lines inside IF / WHILE / FUNCTION bodies.
        int spaceIndex = t.indexOf(' ');
        int repeatCount = 1;
        if (spaceIndex > 0 && t.substring(0, spaceIndex) == "REPEAT") {
            String countArg = t.substring(spaceIndex + 1);
            countArg.trim();
            if (!numArg(here, countArg, repeatCount)) return;
            if (repeatCount <= 0) {
                repeatCount = 1;
                printTFTBadUSBBLE("REPEAT argument NaN, repeating once", ALCOLOR, true);
            }
        } else if (spaceIndex == -1 && t == "REPEAT") {
            repeatCount = 1;
            printTFTBadUSBBLE("REPEAT without argument, repeating once", ALCOLOR, true);
        } else {
            if (spaceIndex > 0) {
                Command = t.substring(0, spaceIndex);
                Argument = t.substring(spaceIndex + 1);
            } else {
                Command = t;
                Argument = "";
            }
            strlcpy(cmdName, Command.c_str(), sizeof(cmdName));
        }

        for (int r = 0; r < repeatCount && !stopped; r++) execCommand();
    }

    // Runs the current command (cmdName / Command / Argument) once and prints it on the TFT.
    void execCommand() {
        // findDuckyCommand() returns a pointer to one shared cache entry, so PriCmd must be copied
        // before any second lookup (e.g. "STRING DELETE" used to become DELETE).
        DuckyCommandLookup priEntry;
        DuckyCommandLookup *PriCmd = findDuckyCommand(cmdName);
        if (PriCmd != nullptr) {
            priEntry = *PriCmd;
            PriCmd = &priEntry;
        }

        bool keepKeys = false; // HOLD / RELEASE (and INJECT_MOD HOLD/RELEASE) skip the releaseAll tail

        if (PriCmd != nullptr) {
            vTaskDelay(1);
            if (PriCmd->type == DuckyCommandType_Comment) {
            } else if (PriCmd->type == DuckyCommandType_Print) {
                String text = Argument;
                duckyTrimTrailingSpaces(text); // the DuckyScript spec states it omits trailing spaces
                typeText(text, strcmp(PriCmd->command, "STRINGLN") == 0);
            } else if (PriCmd->type == DuckyCommandType_WaitForButtonPress) {
                printStatusBadUSBBLE("Waiting for button press");
                bool waitSelect = false;
                while (!waitSelect) {
                    waitSelect = check(SelPress);
                    delay(50);
                }
                printStatusBadUSBBLE("Running");
                tft.setTextSize(FP);
            } else if (PriCmd->type == DuckyCommandType_Delay) {
                int delayTime = 0;
                if (!numArg(curLine, Argument, delayTime)) return;
                if (delayTime > 0) waitMs(delayTime < MIN_DELAY ? MIN_DELAY : delayTime);
                else waitMs(DEF_DELAY);
            } else if (PriCmd->type == DuckyCommandType_DefaultDelay) {
                int delayValue = 0;
                if (!numArg(curLine, Argument, delayValue)) return;
                if (delayValue >= 0) { defaultCmdDelay = delayValue; }
            } else if (PriCmd->type == DuckyCommandType_AltChar) {
                int charCode = Argument.toInt();
                if (charCode > 0 && charCode <= 255) { sendAltChar(kb, (uint8_t)charCode); }
            } else if (PriCmd->type == DuckyCommandType_AltString) {
                sendAltString(kb, Argument);
            } else if (PriCmd->type == DuckyCommandType_StringDelay) {
                int delayValue = 0;
                if (!numArg(curLine, Argument, delayValue)) return;
                if (delayValue >= 0) { nextStringDelay = delayValue; }
            } else if (PriCmd->type == DuckyCommandType_DefaultStringDelay) {
                int delayValue = 0;
                if (!numArg(curLine, Argument, delayValue)) return;
                if (delayValue >= 0) { defaultStringDelay = delayValue; }
            } else if (PriCmd->type == DuckyCommandType_Cmd) {
                if (jitterEnabled) delay(jitterDelay());
                kb->press(PriCmd->key);
            } else if (PriCmd->type == DuckyCommandType_Combination) {
                if (jitterEnabled) delay(jitterDelay());
                DuckyCombination *comb = findDuckyCombination(cmdName);
                if (comb != nullptr) {
                    kb->press(comb->key1);
                    kb->press(comb->key2);
                    if (comb->key3 != 0) kb->press(comb->key3);
                }
            } else if (PriCmd->type == DuckyCommandType_Hold) {
                holdOrRelease("HOLD", Argument, true);
                keepKeys = true;
            } else if (PriCmd->type == DuckyCommandType_Release) {
                holdOrRelease("RELEASE", Argument, false);
                keepKeys = true;
            } else if (PriCmd->type == DuckyCommandType_InjectMod) {
                String arg = Argument;
                arg.trim();
                if (arg == "HOLD" || arg.startsWith("HOLD ")) {
                    holdOrRelease("HOLD", arg.substring(4), true);
                    keepKeys = true;
                } else if (arg == "RELEASE" || arg.startsWith("RELEASE ")) {
                    holdOrRelease("RELEASE", arg.substring(7), false);
                    keepKeys = true;
                } else if (arg.length() > 0) {
                    duckyPressKeys(kb, arg); // the tail releases them
                }
            } else if (PriCmd->type == DuckyCommandType_Reset) {
                kb->releaseAll();
                held.clear();
            } else if (PriCmd->type == DuckyCommandType_Random) {
                typeText(String(duckyRandomChar((uint8_t)PriCmd->key)), false);
            } else if (PriCmd->type == DuckyCommandType_LockState) {
                if (!kb->hasLedState()) {
                    printTFTBadUSBBLE("Host LED state not available", ALCOLOR, true);
                    return; // not fatal: the script continues
                }
                if (PriCmd->key == 0) {
                    savedLocks = hostLeds() & 0x07;
                    hasSavedLocks = true;
                } else if (!hasSavedLocks) {
                    printTFTBadUSBBLE("RESTORE without SAVE_HOST_KEYBOARD_LOCK_STATE", ALCOLOR, true);
                } else if (!restoreHostLocks(savedLocks)) {
                    printTFTBadUSBBLE("Host lock state did not restore", ALCOLOR, true);
                }
            } else if (PriCmd->type == DuckyCommandType_WaitForLock) {
                if (!kb->hasLedState()) {
                    printTFTBadUSBBLE("Host LED state not available", ALCOLOR, true);
                    return; // not fatal: the script continues
                }
                if (!waitForHostLed(PriCmd->key / 4, PriCmd->key % 4)) return;
            }
#if defined(HAS_RGB_LED)
            if (PriCmd->type == DuckyCommandType_Led) {
                // A running LED effect task would overwrite the colour, so stop it first (no-op if none
                // runs).
                ledEffects(false);
                ledTouched = true;
                CRGB color = CRGB::Black;
                if (PriCmd->key == 0) color = CRGB::Red;
                else if (PriCmd->key == 1) color = CRGB::Green;
                else if (PriCmd->key == 3) {
                    // LED_RGB <r> <g> <b>: three values 0-255, each a number, $VAR or ( expression ).
                    // Parentheses group an expression that contains spaces. Values above 255 clamp to 255.
                    int comp[3] = {0, 0, 0};
                    int found = 0;
                    int pos = 0;
                    const int alen = (int)Argument.length();
                    while (found < 3 && pos < alen) {
                        while (pos < alen && Argument.charAt(pos) == ' ') pos++;
                        if (pos >= alen) break;
                        int depth = 0;
                        int start = pos;
                        while (pos < alen && (depth > 0 || Argument.charAt(pos) != ' ')) {
                            if (Argument.charAt(pos) == '(') depth++;
                            else if (Argument.charAt(pos) == ')') depth--;
                            pos++;
                        }
                        if (!numArg(curLine, Argument.substring(start, pos), comp[found])) return;
                        found++;
                    }
                    if (found != 3 || pos < alen) {
                        // pos < alen means a 4th value (extra text) follows
                        while (pos < alen && Argument.charAt(pos) == ' ') pos++;
                        if (found != 3 || pos < alen) {
                            fail(curLine, "LED_RGB needs 3 values: LED_RGB r g b");
                            return;
                        }
                    }
                    color = CRGB(
                        (uint8_t)min(comp[0], 255), (uint8_t)min(comp[1], 255), (uint8_t)min(comp[2], 255)
                    );
                }
                setLedColor(color);
            }
#endif

            if (PriCmd->type != DuckyCommandType_Comment) {
                if (!keepKeys) {
                    if ((PriCmd->type == DuckyCommandType_Cmd ||
                         PriCmd->type == DuckyCommandType_Combination) &&
                        Argument.length() > 0) {
                        duckyPressKeys(kb, Argument);
                    }
                    kb->releaseAll();
                    for (size_t i = 0; i < held.size(); i++)
                        kb->press(held[i]); // HOLD survives other commands
                }

                if (defaultCmdDelay > 0 && PriCmd->type != DuckyCommandType_DefaultDelay) {
                    waitMs(defaultCmdDelay);
                }
            }
        }

        if (PriCmd == nullptr) {
            // Not a command: type the whole line as plain text (no Enter) and keep going.
            String raw = Argument.length() > 0 ? Command + " " + Argument : Command;
            typeText(raw, false);
            printTFTBadUSBBLE(raw + " - unknown, typed as text", ALCOLOR, true);
        } else if (PriCmd->type != DuckyCommandType_Comment) {
            printTFTBadUSBBLE(Command, bruceConfig.priColor);
            if (Argument.length() > 0) {
                printTFTBadUSBBLE(" " + Argument, TFT_WHITE, true);
            } else printTFTBadUSBBLE("", TFT_WHITE, true);
        } else if (PriCmd->type == DuckyCommandType_Comment) {
            printTFTBadUSBBLE(Argument, TFT_DARKGREEN, true);
        }
    }
};

} // namespace

// ============================================================================
// KEY_INPUT - Main Ducky script interpreter
// ============================================================================

void key_input(FS fs, const String &bad_script, HIDInterface *_hid) {
    if (!fs.exists(bad_script) || bad_script == "") return;
    File payloadFile = fs.open(bad_script, "r");
    if (!payloadFile) return;

    DuckyRunner runner(_hid);

    // Load the whole script once. Blank lines are kept so line numbers match the file.
    while (payloadFile.available()) {
        String l = payloadFile.readStringUntil('\n');
        if (l.endsWith("\r")) l.remove(l.length() - 1);
        runner.lines.push_back(l);
        if (runner.lines.size() > DUCKY_MAX_LINES) break;
    }
    payloadFile.close();

    if (runner.lines.size() > DUCKY_MAX_LINES || ESP.getFreeHeap() < DUCKY_MIN_FREE_HEAP) {
        displayError("Script too large", true);
        tft.setTextSize(FP);
        _hid->releaseAll();
        return;
    }

    // Match blocks before anything is typed.
    String buildErr;
    if (!duckyBuildProgram(runner.lines, runner.prog, buildErr)) {
        displayError(buildErr, true);
        tft.setTextSize(FP);
        _hid->releaseAll();
        return;
    }

    _hid->setDelay(bruceConfig.badUSBBLEKeyDelay);
    currentOutputY = 0;

    _hid->releaseAll();

    printHeaderBadUSBBLE(bad_script);
    printStatusBadUSBBLE("Running");

    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor);
    tft.setCursor(BORDER_OFFSET_FROM_SCREEN_EDGE * 2, FP * 8 * 3 + 2 + STATUS_BAR_HEIGHT);
    tft.print("Run Time:");
    printDecimalTime(0);

    tft.drawLine(
        BORDER_OFFSET_FROM_SCREEN_EDGE,
        tftHeight / 2 - FP * 4 - 2,
        tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE,
        tftHeight / 2 - FP * 4 - 2,
        bruceConfig.priColor
    );
    if (!bruceConfig.badUSBBLEShowOutput) {
        tft.setTextSize(FP);
        tft.setTextColor(TFT_RED);
        tft.setCursor(BORDER_OFFSET_FROM_SCREEN_EDGE * 2, tftHeight / 2);
        tft.print("Script output disabled");
    }

    // RESTART_PAYLOAD runs the whole script again from a clean state, exactly like a fresh run.
    do {
        runner.reset();
        runner.runRange(0, runner.lines.size());
    } while (runner.restartRequested && !runner.stopped);

    if (!runner.aborted) printStatusBadUSBBLE("Finished");

    tft.setTextSize(FP);
    _hid->releaseAll();
}

// ============================================================================
// KEY_INPUT_FROM_STRING - Simple text input via USB
// ============================================================================

void key_input_from_string(const String &text) {
    ducky_startKb(hid_usb, false, 0);
    hid_usb->print(text.c_str());
    duckyReleaseWiredHid(hid_usb);
#if !defined(USB_as_HID)
    mySerial.end();
#endif
}

#ifndef KB_HID_EXIT_MSG
#define KB_HID_EXIT_MSG "Exit"
#endif

// ============================================================================
// DUCKY_KEYBOARD - Interactive keyboard mode (USB or BLE)
// ============================================================================

void ducky_keyboard(HIDInterface *&hid, bool ble) {
    String _mymsg = "";
    keyStroke key;
    long debounce = millis();

    // Double cleanup before starting
    if (ble) safeCleanupDuckyBLE(hid);
    ducky_startKb(hid, ble, 0); // functionId 0 = Keyboard
    if (returnToMenu || hid == nullptr) return;

    if (ble) {
        displayTextLine("Waiting Victim");
        while (!hid->isConnected() && !check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }
        if (hid->isConnected()) {
            BLEConnected = true;
        } else {
            displayWarning("Canceled", true);
            goto EXIT;
        }
    } else {
        hid->press(KEY_LEFT_ALT);
        hid->releaseAll();
    }

    drawMainBorder();
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor);
    tft.drawString("Keyboard Started", tftWidth / 2, tftHeight / 2);

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);
    drawMainBorder();
    tft.setCursor(BORDER_PAD_X, BORDER_PAD_Y);
    if (ble) tft.println("BLE Keyboard:");
    else tft.println("USB Keyboard:");
    tft.drawCentreString(
        "> " + String(KB_HID_EXIT_MSG) + " <", tftWidth / 2, tftHeight - BORDER_PAD_X - LH * FP, 1
    );
    tft.setTextSize(FP);

    while (1) {
#if defined(HAS_KEYBOARD)
        key = _getKeyPress();
        if (key.pressed && (millis() - debounce > 200)) {
            if (key.alt) hid->press(KEY_LEFT_ALT);
            if (key.ctrl) hid->press(KEY_LEFT_CTRL);
            if (key.gui) hid->press(KEY_LEFT_GUI);
            if (key.enter) hid->println();
            else if (key.del) hid->press(KEYBACKSPACE);
            else {
                for (char k : key.word) { hid->press(k); }
                for (auto k : key.modifier_keys) { hid->press(k); }
            }
            if (key.fn && key.exit_key) break;

            hid->releaseAll();

            String keyStr = "";
            for (auto i : key.word) {
                if (keyStr != "") {
                    keyStr = keyStr + "+" + i;
                } else {
                    keyStr += i;
                }
            }

            if (keyStr.length() > 0) {
                drawMainBorder(false);
                if (_mymsg.length() > keyStr.length())
                    tft.drawCentreString(
                        "                                  ", tftWidth / 2, tftHeight / 2, 1
                    );
                tft.drawCentreString("Pressed: " + keyStr, tftWidth / 2, tftHeight / 2, 1);
                _mymsg = keyStr;
            }
            debounce = millis();
        }
#else
        hid->releaseAll();
        static int menuIndex = 0;
        bool exitKeyboard = false;
        bool queueRecording = false;
        std::vector<QueuedHIDKey> queuedKeys;
        String menuTitle = ble ? "BLE Keyboard" : "USB Keyboard";

        while (!exitKeyboard) {
            options = {
                {"Keyboard",      [&]() { keyboardSectionAction(hid, queueRecording, queuedKeys); }},
                {"Modifiers",
                 [&]() {
                     openKeySection(
                         hid,
                         "Modifier keys",
                         modifierMenuKeys,
                         sizeof(modifierMenuKeys) / sizeof(modifierMenuKeys[0]),
                         queueRecording,
                         queuedKeys
                     );
                 }                                                                                 },
                {"Navigation",
                 [&]() {
                     openKeySection(
                         hid,
                         "Navigation keys",
                         navigationMenuKeys,
                         sizeof(navigationMenuKeys) / sizeof(navigationMenuKeys[0]),
                         queueRecording,
                         queuedKeys
                     );
                 }                                                                                 },
                {"Special keys",
                 [&]() {
                     openKeySection(
                         hid,
                         "Special keys",
                         specialMenuKeys,
                         sizeof(specialMenuKeys) / sizeof(specialMenuKeys[0]),
                         queueRecording,
                         queuedKeys
                     );
                 }                                                                                 },
                {"Function keys",
                 [&]() {
                     openKeySection(
                         hid,
                         "Function keys",
                         functionMenuKeys,
                         sizeof(functionMenuKeys) / sizeof(functionMenuKeys[0]),
                         queueRecording,
                         queuedKeys
                     );
                 }                                                                                 },
                {"Numpad keys",   [&]() {
                     openKeySection(
                         hid,
                         "Numpad keys",
                         numpadMenuKeys,
                         sizeof(numpadMenuKeys) / sizeof(numpadMenuKeys[0]),
                         queueRecording,
                         queuedKeys
                     );
                 }                                                  },
            };

            String startQueueLabel = queueRecording ? "Start Queue [ON]" : "Start Queue";
            options.push_back({startQueueLabel, [&]() {
                                   queuedKeys.clear();
                                   queueRecording = true;
                                   displayInfo("Queue capture started");
                               }});

            String sendQueueLabel = "Send Queue";
            if (!queuedKeys.empty()) sendQueueLabel += " (" + String(queuedKeys.size()) + ")";
            options.push_back({sendQueueLabel, [&]() { sendQueuedKeys(hid, queueRecording, queuedKeys); }});
            options.back().enabled = !queuedKeys.empty();

            options.push_back({"Reset Queue", [&]() {
                                   queuedKeys.clear();
                                   queueRecording = false;
                                   displayWarning("Queue cleared");
                               }});
            options.back().enabled = !queuedKeys.empty();

            options.push_back({"Exit Keyboard", [&]() { exitKeyboard = true; }});

            menuIndex = loopOptions(options, MENU_TYPE_REGULAR, menuTitle.c_str(), menuIndex);

            if (menuIndex < 0) exitKeyboard = true;
            options.clear();
        }

        break;
#endif
    }
EXIT:
    if (ble) safeCleanupDuckyBLE(hid);

    if (!ble) {
        duckyReleaseWiredHid(hid);
#if !defined(USB_as_HID)
        mySerial.end();
        Serial.begin(115200);
#endif
    }
}

// ============================================================================
// MEDIA COMMANDS - BLE Media Controller
// ============================================================================

void MediaCommands(HIDInterface *hid, bool ble) {
    // Double cleanup before starting
    safeCleanupDuckyBLE(hid);
    ducky_startKb(hid, true, 1); // functionId 1 = Media
    // ducky_startKb leaves hid null when it bails out (e.g. "Low RAM")
    if (hid == nullptr) {
        returnToMenu = true;
        return;
    }

    displayTextLine("Pairing...");

    while (!hid->isConnected() && !check(EscPress)) { delay(50); };

    if (hid->isConnected()) {
        BLEConnected = true;
        drawMainBorder();
        int index = 0;

    reMenu:
        options = {
            {"ScreenShot", [=]() { hid->press(KEY_PRINT_SCREEN); }        },
            {"Play/Pause", [=]() { hid->press(KEY_MEDIA_PLAY_PAUSE); }    },
            {"Stop",       [=]() { hid->press(KEY_MEDIA_STOP); }          },
            {"Next Track", [=]() { hid->press(KEY_MEDIA_NEXT_TRACK); }    },
            {"Prev Track", [=]() { hid->press(KEY_MEDIA_PREVIOUS_TRACK); }},
            {"Volume +",   [=]() { hid->press(KEY_MEDIA_VOLUME_UP); }     },
            {"Volume -",   [=]() { hid->press(KEY_MEDIA_VOLUME_DOWN); }   },
            {"Hold Vol +",
             [=]() {
                 hid->press(KEY_MEDIA_VOLUME_UP);
                 delay(1000);
                 hid->releaseAll();
             }                                                            },
            {"Mute",       [=]() { hid->press(KEY_MEDIA_MUTE); }          },
        };
        addOptionToMainMenu();
        index = loopOptions(options, index);
        hid->releaseAll();
        if (!returnToMenu) goto reMenu;
    }

    safeCleanupDuckyBLE(hid);
    returnToMenu = true;
}

// ============================================================================
// ALT CHARACTER FUNCTIONS
// ============================================================================

void sendAltChar(HIDInterface *hid, uint8_t charCode) {
    hid->press(KEY_LEFT_ALT);
    delay(bruceConfig.badUSBBLEKeyDelay);

    String codeStr = String(charCode);
    if (codeStr.length() < 3) {
        while (codeStr.length() < 3) { codeStr = "0" + codeStr; }
    }

    for (int i = 0; i < codeStr.length(); i++) {
        char digit = codeStr[i];
        uint8_t numpadKey = 0;

        switch (digit) {
            case '0': numpadKey = KEY_KP_0; break;
            case '1': numpadKey = KEY_KP_1; break;
            case '2': numpadKey = KEY_KP_2; break;
            case '3': numpadKey = KEY_KP_3; break;
            case '4': numpadKey = KEY_KP_4; break;
            case '5': numpadKey = KEY_KP_5; break;
            case '6': numpadKey = KEY_KP_6; break;
            case '7': numpadKey = KEY_KP_7; break;
            case '8': numpadKey = KEY_KP_8; break;
            case '9': numpadKey = KEY_KP_9; break;
            default: continue;
        }

        hid->press(numpadKey);
        delay(bruceConfig.badUSBBLEKeyDelay);
        hid->release(numpadKey);
        delay(bruceConfig.badUSBBLEKeyDelay);
    }

    hid->release(KEY_LEFT_ALT);
    delay(bruceConfig.badUSBBLEKeyDelay);
}

void sendAltString(HIDInterface *hid, const String &text) {
    for (int i = 0; i < text.length(); i++) {
        uint8_t charCode = (uint8_t)text[i];
        sendAltChar(hid, charCode);
        delay(bruceConfig.badUSBBLEKeyDelay);
    }
}

// ============================================================================
// DISPLAY FUNCTIONS
// ============================================================================

void printTextAtPosition(uint16_t xOffset, uint16_t yOffset, const String &text) {
    uint16_t currentTextCursorX = tft.getCursorX();
    uint16_t currentTextCursorY = tft.getCursorY();

    uint16_t x = FP * 6 * xOffset + 2 + BORDER_OFFSET_FROM_SCREEN_EDGE;
    uint16_t y = FP * 8 * yOffset + 2 + STATUS_BAR_HEIGHT;

    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.secColor);
    tft.setCursor(x, y);
    tft.fillRect(x, y, tftWidth - x - BORDER_OFFSET_FROM_SCREEN_EDGE * 2, FP * 8, bruceConfig.bgColor);
    tft.print(text);
    tft.setCursor(currentTextCursorX, currentTextCursorY);
}

void printStatusBadUSBBLE(const String &text) { printTextAtPosition(8, 2, text); }

void printDecimalTime(uint32_t timeElapsed) { printTextAtPosition(10, 3, formatTimeDecimal(timeElapsed)); }

void printHeaderBadUSBBLE(const String &bad_script) {
    tft.fillScreen(bruceConfig.bgColor);
    drawMainBorder();

    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor);
    tft.drawCentreString("BadUSB/BLE", tftWidth / 2, FP + STATUS_BAR_HEIGHT);

    tft.setCursor(BORDER_OFFSET_FROM_SCREEN_EDGE * 2, FP * 8 * 1 + 2 + STATUS_BAR_HEIGHT);
    tft.print("Script: ");
    tft.setTextColor(bruceConfig.secColor);
    tft.print(bad_script.substring(bad_script.lastIndexOf("/") + 1));

    tft.setCursor(BORDER_OFFSET_FROM_SCREEN_EDGE * 2, FP * 8 * 2 + 2 + STATUS_BAR_HEIGHT);
    tft.setTextColor(bruceConfig.priColor);
    tft.println("Status:");
}

void printTFTBadUSBBLE(const String &text, uint16_t color, bool newline) {
    if (!bruceConfig.badUSBBLEShowOutput) return;

    static int bottomHalfStartY = tftHeight / 2;
    const int leftX = BORDER_OFFSET_FROM_SCREEN_EDGE * 2;
    const int rightLimit = tftWidth - BORDER_OFFSET_FROM_SCREEN_EDGE * 2;
    const int lineHeight = 9;

    int cursorX = tft.getCursorX();
    if (cursorX < leftX || cursorX > rightLimit) { cursorX = leftX; }

    if (currentOutputY == 0 || currentOutputY > tftHeight - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM - lineHeight) {
        tft.fillRect(
            leftX,
            bottomHalfStartY,
            rightLimit - leftX,
            tftHeight - bottomHalfStartY - BORDER_OFFSET_FROM_SCREEN_EDGE - BORDER_OFFSET_BOTTOM,
            bruceConfig.bgColor
        );
        currentOutputY = bottomHalfStartY;
        cursorX = leftX;
    }

    tft.setCursor(cursorX, currentOutputY);
    tft.setTextColor(color);
    tft.setTextSize(FP);

    int charWidth = 6 * FP;
    int availableWidth = rightLimit - cursorX;
    int maxChars = availableWidth / charWidth;

    String textToPrint = text;
    if (text.length() > maxChars) { textToPrint = text.substring(0, maxChars); }

    if (newline) {
        tft.println(textToPrint);
        currentOutputY += lineHeight;
    } else {
        tft.print(textToPrint);
    }
}

// ============================================================================
// BUTTON HANDLING FUNCTIONS
// ============================================================================

bool waitForButtonPress() {
    bool exitPressed = false;
    bool selectPressed = false;
    while (!selectPressed && !exitPressed) {
        selectPressed = check(SelPress);
        exitPressed = check(EscPress);
        delay(50);
    }
    return selectPressed;
}

bool handlePauseResume() {
    printStatusBadUSBBLE("Paused - " + String(BTN_ALIAS) + " to resume");
    while (check(SelPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }
    delay(500);
    while (check(SelPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }
    if (!waitForButtonPress()) {
        printStatusBadUSBBLE("Canceled");
        return false;
    }
    printStatusBadUSBBLE("Running");
    return true;
}

// ============================================================================
// PRESENTER MODE - BLE Presentation Remote
// ============================================================================

void PresenterMode(HIDInterface *&hid, bool ble) {
    // Double cleanup before starting
    if (ble) safeCleanupDuckyBLE(hid);
    ducky_startKb(hid, ble, 3); // functionId 3 = Presenter
    // ducky_startKb leaves hid null when it bails out (e.g. "Low RAM")
    if (hid == nullptr) {
        returnToMenu = true;
        return;
    }

    displayTextLine("Pairing...");

    while (!hid->isConnected() && !check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(1)); }

    if (!hid->isConnected()) {
        displayWarning("Canceled", true);
        returnToMenu = true;
        return;
    }

    BLEConnected = true;

    int currentSlide = 1;
    int lastDisplayedSlide = 0;
    unsigned long startTime = 0;
    unsigned long lastDisplayedSeconds = 0;
    bool timerStarted = false;

    auto drawStaticUI = [&]() {
        tft.fillScreen(bruceConfig.bgColor);

        tft.setTextSize(FM);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.drawCentreString("PRESENTER", tftWidth / 2, 10, 1);

        tft.drawFastHLine(10, 35, tftWidth - 20, bruceConfig.priColor);

        tft.setTextSize(FM);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.drawCentreString("Time", tftWidth / 2, tftHeight / 2 + 15, 1);

        tft.setTextSize(FP);
        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
        tft.drawCentreString("<< PREV | SEL | NEXT >>", tftWidth / 2, tftHeight - 15, 1);
    };

    // Tuned for text size 4 at LW=6/LH=8 defaults; scaled proportionally for other boards.
    const int slideSize = FG + 1;
    const int slideClearH = 40 * slideSize / 4;
    const int slideClearY = tftHeight / 2 - 35 * slideSize / 4;
    const int slideDrawY = tftHeight / 2 - 30 * slideSize / 4;

    auto updateSlideDisplay = [&]() {
        tft.fillRect(0, slideClearY, tftWidth, slideClearH, bruceConfig.bgColor);

        tft.setTextSize(slideSize);
        tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
        String slideStr = "Slide " + String(currentSlide);
        tft.drawCentreString(slideStr, tftWidth / 2, slideDrawY, 1);
        lastDisplayedSlide = currentSlide;
    };

    auto updateTimerDisplay = [&]() {
        unsigned long elapsed = 0;
        if (timerStarted) { elapsed = (millis() - startTime) / 1000; }

        int hours = elapsed / 3600;
        int minutes = (elapsed % 3600) / 60;
        int seconds = elapsed % 60;

        char timeBuffer[16];
        if (hours > 0) {
            snprintf(timeBuffer, sizeof(timeBuffer), "%d:%02d:%02d", hours, minutes, seconds);
        } else {
            snprintf(timeBuffer, sizeof(timeBuffer), "%02d:%02d", minutes, seconds);
        }

        const int timerSize = FG;
        const int timerClearY = tftHeight / 2 + 30 * timerSize / 3;
        const int timerClearH = 30 * timerSize / 3;
        const int timerDrawY = tftHeight / 2 + 35 * timerSize / 3;
        tft.fillRect(0, timerClearY, tftWidth, timerClearH, bruceConfig.bgColor);
        tft.setTextSize(timerSize);
        tft.setTextColor(timerStarted ? TFT_GREEN : TFT_DARKGREY, bruceConfig.bgColor);
        tft.drawCentreString(timeBuffer, tftWidth / 2, timerDrawY, 1);

        lastDisplayedSeconds = elapsed;
    };

    drawStaticUI();
    updateSlideDisplay();
    updateTimerDisplay();

    while (1) {
        bool slideChanged = false;

        if (check(SelPress)) {
            delay(50);
            if (!timerStarted) {
                startTime = millis();
                timerStarted = true;
                updateTimerDisplay();
                hid->releaseAll();
                delay(50);
            } else {
                hid->press(KEY_RIGHT_ARROW);
                delay(80);
                hid->releaseAll();
                currentSlide++;
                slideChanged = true;
            }
            delay(150);
        } else if (check(NextPress)) {
            delay(50);
            if (!timerStarted) {
                startTime = millis();
                timerStarted = true;
                updateTimerDisplay();
                hid->releaseAll();
                delay(50);
            } else {
                hid->press(KEY_RIGHT_ARROW);
                delay(80);
                hid->releaseAll();
                currentSlide++;
                slideChanged = true;
            }
            delay(150);
        } else if (check(PrevPress)) {
            delay(50);
            if (!timerStarted) {
                startTime = millis();
                timerStarted = true;
                updateTimerDisplay();
                hid->releaseAll();
                delay(50);
            } else {
                hid->press(KEY_LEFT_ARROW);
                delay(80);
                hid->releaseAll();
                if (currentSlide > 1) currentSlide--;
                slideChanged = true;
            }
            delay(150);
        }

        if (slideChanged) {
            updateSlideDisplay();
            updateTimerDisplay();
        }

        if (timerStarted) {
            unsigned long currentSeconds = (millis() - startTime) / 1000;
            if (currentSeconds != lastDisplayedSeconds) { updateTimerDisplay(); }
        }

        if (check(EscPress)) break;

        delay(10);
    }

    hid->releaseAll();
    if (ble) safeCleanupDuckyBLE(hid);
    returnToMenu = true;
}
#endif
