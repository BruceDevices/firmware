#include "core/bus_HAL.h"
#include "core/display.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"
#include <Wire.h>
#include <XPowersLib.h>
#include <globals.h>
#include <interface.h>

// Serial log of PWR press/release edges (board-local; never a build flag, so
// toggling it only recompiles this file). Off by default: printing from the
// input task blocks when no host reads the USB port, which delayed and froze
// PWR handling during testing.
// #define WS206_DEBUG_INPUT 1

// Waveshare ESP32-S3-Touch-AMOLED-2.06
// Pins: https://docs.waveshare.com/ESP32-S3-Touch-AMOLED-2.06 and the official
// BSP (examples/factory/components/waveshare__esp32_s3_touch_amoled_2_06).

XPowersAXP2101 PPM;
static bool pmuOK = false;

#define BOOT_BTN 0 // active LOW, external pull-up, boot strap pin
#define PWR_BTN 10 // SYS_OUT: AXP2101 PWRON -> inverter -> GPIO10, HIGH while PWR is held
#define SYS_SDA 15
#define SYS_SCL 14
#define PIN_SD_CLK 2
#define PIN_SD_CMD 1
#define PIN_SD_D0 3
#define PIN_SD_CS 17 // card CS/D3 line; unused in SDMMC 1-bit mode, kept HIGH
#define PA_CTRL 46   // NS4150B speaker amplifier enable (audio not supported yet)

static DeviceButtons buttonsCfg() { return DeviceButtons{BOOT_BTN}; }

/***************************************************************************************
** FT3168 capacitive touch (I2C 0x38, RST GPIO9, INT GPIO38)
** Read directly with the FT5x06 register protocol (the same one Waveshare's BSP
** uses via esp_lcd_touch_ft5x06), so SensorLib's FT6X36 chip-ID whitelist,
** which does not list the FT3168, is not involved. Points go to Bruce through
** hal_touch_apply(), like every other touch board.
***************************************************************************************/
// Serial log of raw and mapped touch points (board-local; prints never block,
// see Serial.setTxTimeoutMs(0) in _setup_gpio)
// #define WS206_DEBUG_TOUCH 1

#define TP_ADDR 0x38
#define TP_RST 9
#define TP_INT 38
#define TP_RAW_W 410 // panel native portrait
#define TP_RAW_H 502

static bool touchOK = false;

static bool tpRead(uint8_t reg, uint8_t *buf, uint8_t len) {
    Wire.beginTransmission(TP_ADDR);
    Wire.write(reg);
    // STOP before the read, like SensorLib and Waveshare's Arduino_DriveBus: a
    // repeated start (endTransmission(false)) fails with ESP_ERR_INVALID_STATE
    // on the FT3168 whenever it has a touch to report.
    if (Wire.endTransmission() != 0) return false;
    if (Wire.requestFrom((uint8_t)TP_ADDR, len) != len) return false;
    for (uint8_t i = 0; i < len; i++) buf[i] = Wire.read();
    return true;
}

static void touchInit() {
    pinMode(TP_INT, INPUT_PULLUP);
    pinMode(TP_RST, OUTPUT);
    digitalWrite(TP_RST, LOW);
    delay(10);
    digitalWrite(TP_RST, HIGH);
    delay(200); // FTxxxx needs ~200 ms after reset before answering
    uint8_t id[1] = {0}, chip[1] = {0}, vend[1] = {0};
    touchOK = tpRead(0xA0, id, 1);
    tpRead(0xA3, chip, 1);
    tpRead(0xA8, vend, 1);
    Serial.printf(
        "[ws206] FT3168 %s: reg A0=0x%02X A3=0x%02X A8=0x%02X\n",
        touchOK ? "found" : "NOT found",
        id[0],
        chip[0],
        vend[0]
    );
}

// Raw point (native portrait 410x502) -> screen coordinates for the current
// rotation. The default assumes rotation 3 (portrait UI) matches the panel's
// native orientation; verified on hardware.
static void touchMap(int16_t rx, int16_t ry, uint16_t &x, uint16_t &y) {
    int16_t mx = rx, my = ry;
    switch (bruceConfigPins.rotation & 3) {
        case 3:
            mx = rx;
            my = ry;
            break; // portrait (default)
        case 1:
            mx = TP_RAW_W - 1 - rx;
            my = TP_RAW_H - 1 - ry;
            break; // portrait, flipped
        case 0:
            mx = ry;
            my = TP_RAW_W - 1 - rx;
            break; // landscape
        case 2:
            mx = TP_RAW_H - 1 - ry;
            my = rx;
            break; // landscape, flipped
    }
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    // Clamp to the full panel, not tftHeight: tftHeight excludes the TouchFooter band, and
    // touchHeatMap() only reads PREV/SEL/NEXT when y > tftHeight.
    if (mx >= tft.width()) mx = tft.width() - 1;
    if (my >= tft.height()) my = tft.height() - 1;
    x = mx;
    y = my;
}

// True with a mapped point while a finger is on the panel.
static bool touchRead(BruceTouchPoint &out) {
    if (!touchOK) return false;
    // Only talk to the controller when it flags new data (INT low), as
    // Waveshare's examples do: polled blindly it NACKs while scanning, which
    // the IDF 5.x I2C driver reports as ESP_ERR_INVALID_STATE.
    bool intLow = digitalRead(TP_INT) == LOW;
#if defined(WS206_DEBUG_TOUCH)
    static int lastInt = -1;
    if ((int)intLow != lastInt) {
        Serial.printf("[ws206] TP_INT -> %s at %lu ms\n", intLow ? "LOW" : "high", millis());
        lastInt = intLow;
    }
#endif
    if (!intLow) return false;
    uint8_t d[5];
    if (!tpRead(0x02, d, 5)) { // TD_STATUS, P1_XH, P1_XL, P1_YH, P1_YL
#if defined(WS206_DEBUG_TOUCH)
        Serial.printf("[ws206] touch read FAILED at %lu ms\n", millis());
#endif
        return false;
    }
    uint8_t points = d[0] & 0x0F;
    if (points == 0 || points > 2) return false;
    int16_t rx = ((d[1] & 0x0F) << 8) | d[2];
    int16_t ry = ((d[3] & 0x0F) << 8) | d[4];
    touchMap(rx, ry, out.x, out.y);
    out.pressed = true;
#if defined(WS206_DEBUG_TOUCH)
    Serial.printf(
        "[ws206] touch raw=(%d,%d) -> (%u,%u) rot=%d\n", rx, ry, out.x, out.y, bruceConfigPins.rotation
    );
#endif
    return true;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    // Native USB serial: drop output instead of blocking when no host is reading
    // (a watch is mostly used unplugged; blocked prints stalled the input task).
    Serial.setTxTimeoutMs(0);

    // Speaker amplifier off until audio support is added
    pinMode(PA_CTRL, OUTPUT);
    digitalWrite(PA_CTRL, LOW);

    // PWR button state through the board's inverter (external pull-up on SYS_OUT)
    pinMode(PWR_BTN, INPUT);

    bruceConfigPins.i2c_bus = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL}; // sda, scl
    bruceConfigPins.sys_i2c = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL}; // sda, scl
    // No IR LED, no one-pin RF header, no Grove/UART header on this board
    bruceConfigPins.rfTx = -1;
    bruceConfigPins.rfRx = -1;
    bruceConfigPins.irTx = -1;
    bruceConfigPins.irRx = -1;
    // UART0 pads 43/44 (debug only, not on a connector)
    bruceConfigPins.uart_bus = {(gpio_num_t)44, (gpio_num_t)43}; // rx, tx
    bruceConfigPins.gps_bus = {GPIO_NUM_NC, GPIO_NUM_NC};
    // No external SPI bus; SD runs on SDMMC (see setPins below)
    bruceConfigPins.outer_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    bruceConfigPins.SDCARD_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    // No CC1101, NRF24, PN532/RC522, ST25R, W5500 or LoRa hardware
    bruceConfigPins.CC1101_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.NRF24_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    bruceConfigPins.PN532_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.ST25R_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.LoRa_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
#endif

    // Hide menus for hardware this board does not have
    const char *absent[] = {"RF", "NRF24", "IR", "LoRa", "GPS", "RFID", "FM", "Ethernet"};
    for (auto m : absent) bruceConfig.disabledMenus.push_back(m);

    // SD card: SDMMC 1-bit; park the card's CS/D3 line HIGH
    pinMode(PIN_SD_CS, OUTPUT);
    digitalWrite(PIN_SD_CS, HIGH);
    SD.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);

    // System I2C: PMU, RTC, IMU, touch, codec and mic ADC
    setSysI2CBus(&Wire);
#if defined(HAS_RTC)
    _rtc.setWire(getSysI2CBus());
#endif
    Wire.begin(SYS_SDA, SYS_SCL);

    // Power management (AXP2101 at 0x34). The rail voltages are left exactly as the
    // board powers up (Waveshare's own examples never change them): only the
    // ADC channels Bruce reads are enabled.
    pmuOK = PPM.init(Wire, SYS_SDA, SYS_SCL, AXP2101_SLAVE_ADDRESS);
    if (pmuOK) {
        PPM.enableBattDetection();
        PPM.enableVbusVoltageMeasure();
        PPM.enableBattVoltageMeasure();
        PPM.enableSystemVoltageMeasure();
        PPM.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
        // PWR presses are read from the PMU's own IRQ status: on the tested
        // unit GPIO10 (SYS_OUT) never changed when PWR was pressed.
        // Press/release edges (not the PMU's short/long IRQs, which only fire
        // after the key is released and added a 2-3 s lag): the hold timing is
        // done here. The PMU's own ~6 s power-off hold is left untouched.
        PPM.enableIRQ(XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ | XPOWERS_AXP2101_PKEY_POSITIVE_IRQ);
        PPM.clearIrqStatus();
    } else {
        Serial.println("AXP2101 not found");
    }

    hal_buttons_init(buttonsCfg(), 1);
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Description:   second stage gpio setup
***************************************************************************************/
void _post_setup_gpio() {
    touchInit();
    Serial.printf(
        "[ws206] PSRAM %u B (free %u), flash %u B, heap free %u B\n",
        (unsigned)ESP.getPsramSize(),
        (unsigned)ESP.getFreePsram(),
        (unsigned)ESP.getFlashChipSize(),
        (unsigned)ESP.getFreeHeap()
    );
}

/***************************************************************************************
** Function name: getBattery()
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
int getBattery() {
    if (!pmuOK || !PPM.isBatteryConnect()) return 0;
    int percent = PPM.getBatteryPercent();
    return (percent < 0) ? 0 : (percent >= 100) ? 100 : percent;
}

/*********************************************************************
** Function: setBrightness
** The AMOLED has no backlight rail; brightness is a CO5300 register (0x51).
**********************************************************************/
void _setBrightness(uint8_t brightval) {
#if defined(GUITION_AUTO_CANVAS)
    // The canvas refresh task flushes over the same QSPI bus; hold the display
    // mutex so this register write never interleaves with a flush.
    GuitionCanvasGuard guard(false);
#endif
    auto *panel = static_cast<Arduino_CO5300 *>(tft.outputDriver());
    if (panel) panel->setBrightness(brightval * 254 / 100);
}

/*********************************************************************
** Function: InputHandler
** Two buttons, laid out like a vertical list:
**   BOOT (GPIO0):  click = previous, hold = back   (orange frame while held)
**   PWR  (AXP2101): click = next,    hold = select (green frame while held,
**                   red after 4 s: keep holding and the PMU powers off at ~6 s;
**                   releasing in the red zone does nothing)
** Actions fire on release, so a click is not delayed by double-click logic.
** PWR is read from the PMU's press/release edge IRQs: on the tested unit
** GPIO10 (SYS_OUT) never changes.
**********************************************************************/
static constexpr unsigned long kHoldMs = 550;        // click/hold boundary (same as Bruce's 1-button select)
static constexpr unsigned long kPwrOffWarnMs = 4000; // PMU powers off at ~6 s

enum class Frame : uint8_t { None, Orange, Green, Red };

// 3 px frame on all four edges (the panel's corners are rounded, so the
// middle of every edge stays visible).
static void drawFrame(Frame f) {
    static Frame current = Frame::None;
    if (f == current) return;
    current = f;
    uint16_t c = bruceConfig.bgColor;
    if (f == Frame::Orange) c = TFT_ORANGE;
    else if (f == Frame::Green) c = TFT_GREEN;
    else if (f == Frame::Red) c = TFT_RED;
    const int t = 3;
    tft.fillRect(0, 0, tftWidth, t, c);
    tft.fillRect(0, tftHeight - t, tftWidth, t, c);
    tft.fillRect(0, 0, t, tftHeight, c);
    tft.fillRect(tftWidth - t, 0, t, tftHeight, c);
}

struct HoldButton {
    bool down = false;
    bool swallow = false; // press woke the screen: ignore it
    unsigned long downAt = 0;
};

static void onPress(HoldButton &b) {
    b.down = true;
    b.downAt = millis();
    b.swallow = wakeUpScreen();
}

static unsigned long onRelease(HoldButton &b) {
    b.down = false;
    return b.swallow ? 0 : (millis() - b.downAt);
}

void InputHandler(void) {
    static HoldButton boot, pwr;

    // ---- Touch (same 200 ms tap pacing as the other Bruce touch watches) ----
    static unsigned long touchTm = 0;
    if (touchOK && (millis() - touchTm > 200 || LongPress)) {
        BruceTouchPoint t;
        if (touchRead(t)) {
            touchTm = millis();
            hal_touch_apply(t);
        }
    }

    // ---- PWR (AXP2101 edge IRQs, polled at ~20 Hz on the system I2C bus) ----
    static unsigned long pmuPoll = 0;
    if (pmuOK && millis() - pmuPoll > 50) {
        pmuPoll = millis();
        PPM.getIrqStatus();
        bool pressed = PPM.isPekeyNegativeIrq();  // PWRON pulled low = key down
        bool released = PPM.isPekeyPositiveIrq(); // PWRON back high = key up
        PPM.clearIrqStatus();
#if defined(WS206_DEBUG_INPUT)
        if (pressed || released)
            Serial.printf(
                "[ws206] PWR %s%s at %lu ms\n", pressed ? "down " : "", released ? "up" : "", millis()
            );
#endif
        if (pressed && !pwr.down) onPress(pwr);
        if (released && pwr.down) {
            unsigned long held = onRelease(pwr);
            if (held > 0) {
                AnyKeyPress = true;
                if (held < kHoldMs) NextPress = true;
                else if (held < kPwrOffWarnMs) SelPress = true;
                // red zone: no action
            }
        }
    }

    // ---- BOOT (GPIO0, active LOW) ----
    bool bootDown = digitalRead(BOOT_BTN) == LOW;
    if (bootDown && !boot.down) onPress(boot);
    else if (!bootDown && boot.down) {
        unsigned long held = onRelease(boot);
        if (held > 0) {
            AnyKeyPress = true;
            if (held < kHoldMs) PrevPress = true;
            else EscPress = true;
        }
    }

    // ---- hold feedback ----
    if (pwr.down || boot.down) AnyKeyPress = true; // keeps the screen awake while held
    Frame f = Frame::None;
    if (pwr.down && !pwr.swallow) {
        unsigned long held = millis() - pwr.downAt;
        if (held >= kPwrOffWarnMs) f = Frame::Red;
        else if (held >= kHoldMs) f = Frame::Green;
    } else if (boot.down && !boot.swallow && millis() - boot.downAt >= kHoldMs) {
        f = Frame::Orange;
    }
    drawFrame(f);
}

/*********************************************************************
** Function: powerOff
** Turns the device off (PMU shutdown; PWR powers it back on)
**********************************************************************/
void powerOff() {
    digitalWrite(PA_CTRL, LOW);
    if (pmuOK) PPM.shutdown();

    // Fallback if the PMU did not cut power (e.g. running from USB only)
    esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, LOW);
    delay(200);
    esp_deep_sleep_start();
}

/***************************************************************************************
** Function name: isCharging()
** Description:   Determines if the device is charging
***************************************************************************************/
bool isCharging() { return pmuOK && PPM.isCharging(); }

/*********************************************************************
** Function: _setup_codec_speaker / _setup_codec_mic
** ES8311 / ES7210 audio is not supported yet; nothing to do.
**********************************************************************/
void _setup_codec_speaker(bool enable) { (void)enable; }

void _setup_codec_mic(bool enable) { (void)enable; }
