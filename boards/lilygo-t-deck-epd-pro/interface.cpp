// LilyGo T-Deck Pro (v1.0 / v1.1) and T-Deck MAX -- e-paper keyboard handhelds.
// Ported from the Launcher board "lilygo-t-deck-pro".
// Pinout: https://github.com/Xinyuan-LilyGO/T-Deck-Pro (readme pin block, per branch)
//         https://github.com/Xinyuan-LilyGO/T-Deck-MAX (lib/TDeckMaxBoard/src/TDeckMaxBoard.h)
//
// Everything I2C is on SDA 13 / SCL 14 (Wire): touch 0x1A, TCA8418 keyboard 0x34,
// BQ27220 0x55, BQ25896 0x6B (some MAX boards: SY6970 0x6A), DRV2605 0x5A (v1.1, MAX),
// XL9555 0x20 (MAX only). The revision is told apart by those last two, as the Launcher does:
//
//                    v1.0          v1.1          MAX
//   e-paper RST      --            GPIO16        GPIO9
//   frontlight       --            GPIO45        GPIO41
//   touch RST        GPIO45        GPIO38        XL9555 IO07
//   LoRa power       GPIO46        GPIO46        XL9555 IO01 (+ IO04 antenna: internal)
//   GPS power        GPIO39        GPIO39        XL9555 IO02
//   GPS RX / TX      44 / 43       44 / 43       2 / 16
//   PDM mic CLK/DATA 18 / 17       18 / 17       -- (ES8311 codec, not supported here)
//
// The e-paper, SD card and LoRa radio share one SPI bus (SCK 36, MISO 47, MOSI 33).

#include "core/bus_HAL.h"
#include "core/epaper.h"
#include "core/powerSave.h"
#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"
#include "hal/power/gauge.h"
#include "hal/power/pmic.h"
#include <Adafruit_TCA8418.h>
#include <DisplayConfig.h>
#include <SPI.h>
#include <Wire.h>
#include <interface.h>

#define BOARD_SDA 13
#define BOARD_SCL 14

#define TOUCH_ADDR 0x1A
#define TOUCH_INT 12
#define TOUCH_RST_V10 45
#define TOUCH_RST_V11 38
// The per-read hardware reset (~200 ms) leaves gaps between points while a finger
// is held; a release is only taken once the reads have been empty longer than that.
#define TOUCH_RELEASE_MS 350

#define KB_ADDR 0x34
#define KB_ROWS 4
#define KB_COLS 10
#define KB_LED 42
#define KB_REPEAT_START_MS 350
#define KB_REPEAT_MS 150

#define BQ25896_ADDR 0x6B
#define SY6970_ADDR 0x6A
#define DRV2605_ADDR 0x5A
#define XL9555_ADDR 0x20

#define EPD_CS 34
#define SD_CS 48
#define LORA_CS 3
#define LORA_RST 4

// v1.x direct GPIOs
#define V1_LORA_EN 46
#define V1_GPS_EN 39
#define V1_MODEM_EN 41 // A7682E 4G power: left off, Bruce has no use for it
#define V1_MODEM_PWRKEY 40
#define V10_MOTOR 2

// XL9555 pins on the MAX (0-7 = port 0, 8-15 = port 1)
#define XL_MODEM_EN 0
#define XL_LORA_EN 1
#define XL_GPS_EN 2
#define XL_ANT_SEL 4 // HIGH = internal antenna
#define XL_TOUCH_RST 7
#define XL_KB_RST 9

enum Variant : uint8_t { TDECK_PRO_V10, TDECK_PRO_V11, TDECK_MAX };
static Variant variant = TDECK_PRO_V10;
static bool touchReady = false;
static bool kbReady = false;
static int8_t frontlightPin = -1;
static Adafruit_TCA8418 keyboard;

/*********************************************************************
** I2C helpers
**********************************************************************/
static bool i2cPresent(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

static bool i2cRead8(uint8_t addr, uint8_t reg, uint8_t &val) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)addr, 1) != 1) return false;
    val = Wire.read();
    return true;
}

static bool i2cWrite8(uint8_t addr, uint8_t reg, uint8_t val) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

static int pmicReadReg(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len) {
    Wire.beginTransmission(devAddr);
    Wire.write(regAddr);
    if (Wire.endTransmission(false) != 0) return -1;
    if (Wire.requestFrom((int)devAddr, (int)len) != len) return -1;
    for (uint8_t i = 0; i < len; ++i) data[i] = Wire.read();
    return 0;
}

static int pmicWriteReg(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len) {
    Wire.beginTransmission(devAddr);
    Wire.write(regAddr);
    Wire.write(data, len);
    return Wire.endTransmission() == 0 ? 0 : -1;
}

// XL9555: output registers 0x02/0x03, configuration (1 = input) 0x06/0x07.
static bool xlWrite(uint8_t pin, bool level) {
    const uint8_t port = pin / 8, bit = 1 << (pin % 8);
    uint8_t out = 0, cfg = 0xFF;
    if (!i2cRead8(XL9555_ADDR, 0x02 + port, out) || !i2cRead8(XL9555_ADDR, 0x06 + port, cfg)) return false;
    out = level ? (out | bit) : (out & ~bit);
    if (!i2cWrite8(XL9555_ADDR, 0x02 + port, out)) return false;
    return i2cWrite8(XL9555_ADDR, 0x06 + port, cfg & ~bit);
}

/*********************************************************************
** Touch (CST328, driven by SensorLib's CST226 driver, or CST3530)
** hal_touch_read() resets the controller after every point it reads. The
** CST328 needs that to be the hardware pulse: without a raw pin_rst the
** driver falls back to a soft reset (0xD1 0x0E) after which the chip stops
** reporting new touches. v1.x get their real GPIO in pin_rst (as the
** Launcher and boards/lilygo-t-display-s3-pro do); the MAX's RST sits on the
** XL9555, so it goes through reset_cb.
**********************************************************************/
static void touchResetLine(bool level) { xlWrite(XL_TOUCH_RST, level); }

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    if (variant == TDECK_MAX) cfg.reset_cb = touchResetLine;
    else cfg.pin_rst = variant == TDECK_PRO_V11 ? TOUCH_RST_V11 : TOUCH_RST_V10;
    cfg.pin_irq = TOUCH_INT;
    cfg.i2c_bus = &Wire;
    return cfg;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfig.bright = 5;
    // e-paper, SD and LoRa share the SPI bus: every CS idles high before anything talks on it.
    for (int cs : {EPD_CS, SD_CS, LORA_CS}) {
        pinMode(cs, OUTPUT);
        digitalWrite(cs, HIGH);
    }
    pinMode(TOUCH_INT, INPUT); // wakes the touch controller if it was left asleep
    pinMode(0, INPUT_PULLUP);  // BOOT
    pinMode(KB_LED, OUTPUT);
    digitalWrite(KB_LED, LOW);

    Wire.begin(BOARD_SDA, BOARD_SCL);
    setSysI2CBus(&Wire);
    delay(100);

    if (i2cPresent(XL9555_ADDR)) variant = TDECK_MAX;
    else if (i2cPresent(DRV2605_ADDR)) variant = TDECK_PRO_V11;
    else variant = TDECK_PRO_V10;
    Serial.printf(
        "T-Deck %s detected\n",
        variant == TDECK_MAX ? "MAX" : (variant == TDECK_PRO_V11 ? "Pro v1.1" : "Pro v1.0")
    );

    // GxEPD2 pulses RST itself on init(); only the wiring differs per revision.
    displayConfig.rst = variant == TDECK_MAX ? 9 : (variant == TDECK_PRO_V11 ? 16 : -1);

    if (variant == TDECK_MAX) {
        // Keyboard out of reset, radio/GPS powered, internal LoRa antenna.
        xlWrite(XL_KB_RST, HIGH);
        xlWrite(XL_TOUCH_RST, HIGH);
        xlWrite(XL_LORA_EN, HIGH);
        xlWrite(XL_GPS_EN, HIGH);
        xlWrite(XL_ANT_SEL, HIGH);
        xlWrite(XL_MODEM_EN, LOW);
        frontlightPin = 41;
    } else {
        pinMode(V1_LORA_EN, OUTPUT);
        digitalWrite(V1_LORA_EN, HIGH);
        pinMode(V1_GPS_EN, OUTPUT);
        digitalWrite(V1_GPS_EN, HIGH);
        pinMode(V1_MODEM_EN, OUTPUT);
        digitalWrite(V1_MODEM_EN, LOW);
        pinMode(V1_MODEM_PWRKEY, OUTPUT);
        digitalWrite(V1_MODEM_PWRKEY, LOW);
        const int touchRst = variant == TDECK_PRO_V11 ? TOUCH_RST_V11 : TOUCH_RST_V10;
        pinMode(touchRst, OUTPUT);
        digitalWrite(touchRst, HIGH);
        if (variant == TDECK_PRO_V10) {
            pinMode(V10_MOTOR, OUTPUT);
            digitalWrite(V10_MOTOR, LOW);
        } else {
            frontlightPin = 45;
        }
    }

    // Same bus the e-paper hangs off; SD and LoRa reuse it through acquireSPIBus().
    SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);

    // -- bruceConfigPins defaults --
    bruceConfigPins.sys_i2c = {(gpio_num_t)BOARD_SDA, (gpio_num_t)BOARD_SCL};
    bruceConfigPins.outer_bus = {
        (gpio_num_t)TFT_SCLK, (gpio_num_t)TFT_MISO, (gpio_num_t)TFT_MOSI, GPIO_NUM_NC
    };
#if !defined(LITE_VERSION)
    bruceConfigPins.LoRa_bus = {
        (gpio_num_t)TFT_SCLK,
        (gpio_num_t)TFT_MISO,
        (gpio_num_t)TFT_MOSI,
        (gpio_num_t)LORA_CS,
        (gpio_num_t)LORA_RST,
        (gpio_num_t)LORA_IRQ
    }; // sck, miso, mosi, cs, rst, irq
#endif
    if (variant == TDECK_MAX) bruceConfigPins.gps_bus = {(gpio_num_t)2, (gpio_num_t)16}; // rx, tx
    else bruceConfigPins.gps_bus = {(gpio_num_t)44, (gpio_num_t)43};                     // rx, tx
    bruceConfigPins.gpsBaudrate = 9600; // MIA-M10Q, as LilyGo's GPS example
    if (variant != TDECK_MAX) {
        bruceConfigPins.mic_bus = {(gpio_num_t)18, (gpio_num_t)17, GPIO_NUM_NC, MIC_TYPE_PDM}; // clk, data
    }

    // Menus for hardware this board doesn't have; /bruce.conf can re-enable them.
    bruceConfig.disabledMenus.push_back("RF");
    bruceConfig.disabledMenus.push_back("NRF24");
    bruceConfig.disabledMenus.push_back("FM");
    bruceConfig.disabledMenus.push_back("IR");
    bruceConfig.disabledMenus.push_back("Ethernet");
    bruceConfig.disabledMenus.push_back("RFID");
    bruceConfig.disabledMenus.push_back("Wire Tools");
    // Grid main menu by default: tap-friendly and suits the slow e-paper refresh.
    bruceConfig.mainMenuStyle = MAIN_MENU_GRID;

    // Charger: BQ25896, or the register-compatible SY6970 on later MAX boards.
    const uint8_t pmicAddr =
        i2cPresent(BQ25896_ADDR) ? BQ25896_ADDR : (i2cPresent(SY6970_ADDR) ? SY6970_ADDR : 0);
    if (pmicAddr) {
        // Through callbacks on Wire, so XPowers does not begin() the bus again.
        if (!hal_pmic_init_via_callbacks(pmicAddr, pmicReadReg, pmicWriteReg))
            Serial.println("PMIC init failed");
        hal_gauge_init(DeviceGauge{});
    }
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio() {
    kbReady = keyboard.begin(KB_ADDR, &Wire);
    if (kbReady) {
        keyboard.matrix(KB_ROWS, KB_COLS);
        keyboard.flush();
    } else {
        Serial.println("TCA8418 keyboard not found");
    }

    touchReady = hal_touch_init(touchCfg(), TOUCH_ADDR);
    if (!touchReady) Serial.println("Touch controller not found");

    // Frontlight (v1.1/MAX); main.cpp re-applies the stored brightness right after this.
    if (frontlightPin >= 0) hal_bright_attach(frontlightPin);
}

void _setBrightness(uint8_t brightval) {
    if (frontlightPin >= 0) hal_bright_set(frontlightPin, brightval);
}

int getBattery() { return hal_gauge_get_percent(); }

bool isCharging() { return hal_gauge_is_charging(); }

/*********************************************************************
** Keyboard map (TCA8418, 4x10). Columns come out of the chip right to
** left, hence the (KB_COLS - 1 - col) lookups below.
**********************************************************************/
#define KB_SHIFT 0x1c
#define KB_ALT 0x1d
#define KB_OPT 0x1e

struct KeyValue_t {
    const char value_first;
    const char value_second;
    const char value_third;
};

static bool fn_key_pressed = false;
static bool shift_key_pressed = false;
static bool caps_lock = false;

static const KeyValue_t _key_value_map[KB_ROWS][KB_COLS] = {
    {{'q', 'Q', '#'},
     {'w', 'W', '1'},
     {'e', 'E', '2'},
     {'r', 'R', '3'},
     {'t', 'T', '('},
     {'y', 'Y', ')'},
     {'u', 'U', '_'},
     {'i', 'I', '-'},
     {'o', 'O', '+'},
     {'p', 'P', '@'}                              },

    {{'a', 'A', '*'},
     {'s', 'S', '4'},
     {'d', 'D', '5'},
     {'f', 'F', '6'},
     {'g', 'G', '/'},
     {'h', 'H', ':'},
     {'j', 'J', ';'},
     {'k', 'K', '\''},
     {'l', 'L', '"'},
     {KEY_BACKSPACE, KEY_BACKSPACE, KEY_BACKSPACE}},

    {{KB_ALT, KB_ALT, KB_ALT},
     {'z', 'Z', '7'},
     {'x', 'X', '8'},
     {'c', 'C', '9'},
     {'v', 'V', '?'},
     {'b', 'B', '!'},
     {'n', 'N', ','},
     {'m', 'M', '.'},
     {'$', '0', '0'},
     {KEY_ENTER, KEY_ENTER, KEY_ENTER}            },

    {{' ', ' ', ' '},
     {' ', ' ', ' '},
     {' ', ' ', ' '},
     {' ', ' ', ' '},
     {' ', ' ', ' '},
     {KB_SHIFT, KB_SHIFT, KB_SHIFT},
     {KB_OPT, KB_OPT, '0'},
     {' ', ' ', ' '},
     {KEY_FN, KEY_FN, KEY_FN},
     {KB_SHIFT, KB_SHIFT, KB_SHIFT}               }
};

static const KeyValue_t &keyAt(uint8_t k) { return _key_value_map[k / 10][(KB_COLS - 1) - k % 10]; }

static char getKeyChar(uint8_t k) {
    if (fn_key_pressed) return keyAt(k).value_third;
    if (shift_key_pressed ^ caps_lock) return keyAt(k).value_second;
    return keyAt(k).value_first;
}

static bool handleSpecialKeys(uint8_t k, bool pressed) {
    switch (keyAt(k).value_first) {
        case KEY_FN:
            if (pressed) fn_key_pressed = !fn_key_pressed;
            return true;
        case KB_SHIFT:
            shift_key_pressed = pressed;
            if (fn_key_pressed && shift_key_pressed) caps_lock = !caps_lock;
            return true;
        case KB_ALT:
        case KB_OPT: return true;
        default: return false;
    }
}

/*********************************************************************
** Function: InputHandler
** Touchscreen (press edge), BOOT = Next, and the keyboard: w/a/s/d move
** Up/Prev/Down/Next (with auto-repeat), Enter = Sel, Backspace = Esc;
** every typed key also goes out in KeyStroke.
**********************************************************************/
void InputHandler(void) {
    static bool fingerDown = false;
    static unsigned long lastSeen = 0, touchTm = 0, bootTm = 0;
    static bool upHeld = false, downHeld = false, prevHeld = false, nextHeld = false;
    static unsigned long upRep = 0, downRep = 0, prevRep = 0, nextRep = 0;

    if (touchReady) {
        BruceTouchPoint t;
        if (hal_touch_read(touchCfg(), t)) {
            lastSeen = millis();
            if (!fingerDown || (LongPress && millis() - touchTm >= 200)) {
                fingerDown = true;
                touchTm = millis();
            }
            hal_touch_update(true, t);
        } else if (fingerDown && millis() - lastSeen > TOUCH_RELEASE_MS) {
            fingerDown = false;
            hal_touch_update(false, t);
        }
    }

    if (digitalRead(0) == LOW && millis() - bootTm > 250) {
        bootTm = millis();
        if (!wakeUpScreen()) {
            AnyKeyPress = true;
            NextPress = true;
        }
    }

    if (!kbReady) return;

    bool upPulse = false, downPulse = false, prevPulse = false, nextPulse = false;
    bool selPulse = false, escPulse = false, keyPulse = false;
    keyStroke pendingKey;

    while (keyboard.available() > 0) {
        int ev = keyboard.getEvent();
        const bool pressed = ev & 0x80;
        ev = (ev & 0x7F) - 1;
        if (ev < 0 || ev / 10 >= KB_ROWS) continue;
        if (handleSpecialKeys(ev, pressed)) continue;

        const char keyVal = getKeyChar(ev);
        if (keyVal == '\0') continue;

        // Navigation letters track press and release for auto-repeat.
        const unsigned long now = millis();
        if (!fn_key_pressed) {
            const char base = keyAt(ev).value_first;
            if (base == 'w') upHeld = pressed, upRep = now + KB_REPEAT_START_MS, upPulse |= pressed;
            if (base == 's') downHeld = pressed, downRep = now + KB_REPEAT_START_MS, downPulse |= pressed;
            if (base == 'a') prevHeld = pressed, prevRep = now + KB_REPEAT_START_MS, prevPulse |= pressed;
            if (base == 'd') nextHeld = pressed, nextRep = now + KB_REPEAT_START_MS, nextPulse |= pressed;
        }
        if (!pressed) continue;
        if (wakeUpScreen()) continue;

        pendingKey.hid_keys.push_back(keyVal);
        if (keyVal == KEY_BACKSPACE) {
            pendingKey.del = true;
            escPulse = true;
        } else if (keyVal == KEY_ENTER) {
            pendingKey.enter = true;
            selPulse = true;
        } else {
            pendingKey.word.push_back(keyVal);
        }
        keyPulse = true;
    }

    const unsigned long now = millis();
    if (upHeld && now >= upRep) upPulse = true, upRep = now + KB_REPEAT_MS;
    if (downHeld && now >= downRep) downPulse = true, downRep = now + KB_REPEAT_MS;
    if (prevHeld && now >= prevRep) prevPulse = true, prevRep = now + KB_REPEAT_MS;
    if (nextHeld && now >= nextRep) nextPulse = true, nextRep = now + KB_REPEAT_MS;

    if (keyPulse) {
        pendingKey.pressed = true;
        KeyStroke = pendingKey;
    } else if (!upPulse && !downPulse && !prevPulse && !nextPulse) {
        KeyStroke.Clear();
    }

    if (upPulse || downPulse || prevPulse || nextPulse || selPulse || escPulse || keyPulse) {
        AnyKeyPress = true;
        if (upPulse) UpPress = true;
        if (downPulse) DownPress = true;
        if (prevPulse) PrevPress = true;
        if (nextPulse) NextPress = true;
        if (selPulse) SelPress = true;
        if (escPulse) EscPress = true;
    }
}

/*********************************************************************
** Function: powerOff
** Leaves a message on the glass (it stays with no power), then has the
** charger cut the battery (ship mode).
**********************************************************************/
void powerOff() {
    tft.fillScreen(bruceConfig.bgColor);
    tft.setTextSize(FM);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawCentreString("Powered OFF", tftWidth / 2, tftHeight / 2, 1);
    epaperFlushNow(true);
    _setBrightness(0);
    hal_pmic_shutdown();
    while (1) delay(100);
}
