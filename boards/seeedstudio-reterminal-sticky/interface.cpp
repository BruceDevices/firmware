// Seeed reTerminal Sticky -- ported from the Launcher board of the same name.
//
// Pins from the official hardware overview:
//   https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/
// Cross-checked against Lukilyy's reterminal-sticky-2048-eink-game, confirmed
// working on real hardware:
//   https://github.com/Lukilyy/reterminal-sticky-2048-eink-game
// That project's boot sequence is where POWER_HOLD/POWER_LOCK and the touch EN
// polarity/timing come from. The vendor doc never mentions the power-latch pins;
// without them the board's rails are not reliably held up.
//
// The e-paper itself needs nothing here: src/core/epaper.cpp pushes the GxEPD2
// framebuffer to the glass whenever the UI has drawn something new.

#include "core/bus_HAL.h"
#include "core/epaper.h"
#include "core/powerSave.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"
#include <SPI.h>
#include <Wire.h>
#include <esp_sleep.h>
#include <interface.h>

#define BTN_PREV 5    // vendor doc: "Up"
#define BTN_NEXT 6    // vendor doc: "Down"
#define BTN_SEL_PWR 4 // vendor doc: "AI / Power"

// --- power latch ---------------------------------------------------------
#define POWER_HOLD 45
#define POWER_LOCK 46

// --- rail enables --------------------------------------------------------
#define EPD_EN 47    // e-paper power, must be high before the panel is brought up
#define SD_PWR_EN 10 // microSD power

// --- GT911 touch (Wire, registered as sys_i2c) ---------------------------
#define TOUCH_SDA 3
#define TOUCH_SCL 2
#define TOUCH_EN 42 // active HIGH
#define TOUCH_RST 41
#define TOUCH_INT 21
#define TOUCH_RELEASE_MS 120
#define TOUCH_ADDR 0x14 // hal_touch_init() falls back to 0x5D on its own

// --- BQ27220 fuel gauge (Wire1, its own bus -- not the touch bus) --------
// Driven directly: the shared GAUGE_BQ27220 HAL only talks over Wire.
#define GAUGE_SDA 1
#define GAUGE_SCL 0
#define GAUGE_I2C_FREQ 400000
#define BQ27220_ADDR 0x55
#define BQ27220_SOC_REG 0x2C    // StateOfCharge(), percent, 16-bit little endian
#define BQ27220_STATUS_REG 0x0A // BatteryStatus(), bit 0 = DSG (discharging)

// --- BQ25616 charger enable ----------------------------------------------
// Active low ("EN_BAT_CHGn"); left undriven the charger stays disabled.
#define BAT_CHG_EN 39

static bool touchReady = false;
static uint16_t touchNativeWidth = TFT_WIDTH;
static uint16_t touchNativeHeight = TFT_HEIGHT;

static DeviceButtons buttonsCfg() { return DeviceButtons{BTN_PREV, BTN_NEXT, BTN_SEL_PWR}; }

// RST goes through reset_cb instead of pin_rst on purpose: hal_touch_read_raw()
// calls touch.reset() after every point it reads, and with a raw pin_rst SensorLib
// pulses RST with INT floating. The GT911 then comes back unsynchronised and never
// reports another touch (one tap works, then silence). With reset_cb the HAL keeps
// SensorLib's rstPin at -1, so that per-read reset is a no-op, while the address-
// select reset at init still drives RST through the callback.
static void touchResetLine(bool level) { digitalWrite(TOUCH_RST, level); }

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.reset_cb = touchResetLine;
    cfg.pin_irq = TOUCH_INT;
    cfg.gt911_int_sync = true;
    return cfg;
}

static bool bringUpTouch() {
    if (!hal_touch_init(touchCfg(), TOUCH_ADDR)) {
        Serial.println("GT911 not found on either address");
        return false;
    }
    uint16_t w = 0, h = 0;
    if (hal_touch_get_resolution(w, h) && w && h) {
        touchNativeWidth = w;
        touchNativeHeight = h;
    }
    Serial.printf("GT911 found, sensor=%ux%u\n", touchNativeWidth, touchNativeHeight);
    return true;
}

static uint16_t scaleTouchCoordinate(uint16_t value, uint16_t sourceMax, uint16_t targetMax) {
    if (sourceMax == 0 || targetMax == 0) return 0;
    if (value > sourceMax) value = sourceMax;
    return (uint16_t)(((uint32_t)value * targetMax + sourceMax / 2U) / sourceMax);
}

// Coordinates are rescaled by hand rather than through hal_touch_read()'s
// SwapXY/MirrorX/MirrorY: the panel's native touch resolution isn't guaranteed to
// match its pixel dimensions, and SensorLib's swap+target-resolution path scales
// the post-swap axis with the pre-swap axis's resolution, which is wrong on a
// non-square sensor. Scaling before mixing axes avoids that.
static bool readTouchPoint(BruceTouchPoint &out) {
    BruceTouchPoint raw;
    if (!hal_touch_read_raw(raw)) return false;

    // The sensor is mounted portrait (480x800). Map the raw point into the portrait
    // frame (rotation 3) first, then into the other three rotations with the same
    // 90-degree steps GxEPD2 uses for the framebuffer.
    const uint16_t rawX = raw.x;
    const uint16_t rawY = raw.y > touchNativeHeight ? touchNativeHeight : raw.y;
    const int16_t px = scaleTouchCoordinate(rawX, touchNativeWidth, TFT_HEIGHT - 1);
    const int16_t py = scaleTouchCoordinate(touchNativeHeight - rawY, touchNativeHeight, TFT_WIDTH - 1);

    switch (tft.getRotation() & 3) {
        case 0:
            out.x = py;
            out.y = (TFT_HEIGHT - 1) - px;
            break;
        case 1:
            out.x = (TFT_HEIGHT - 1) - px;
            out.y = (TFT_WIDTH - 1) - py;
            break;
        case 2:
            out.x = (TFT_WIDTH - 1) - py;
            out.y = px;
            break;
        default:
            out.x = px;
            out.y = py;
            break;
    }
    out.pressed = true;
    return true;
}

static void gaugeBusBegin() {
    pinMode(GAUGE_SDA, INPUT_PULLUP);
    pinMode(GAUGE_SCL, INPUT_PULLUP);
    if (!Wire1.begin(GAUGE_SDA, GAUGE_SCL, GAUGE_I2C_FREQ)) Serial.println("Fail Starting Wire1");
    Wire1.setTimeOut(4);
}

// Reads a 16-bit little-endian register; on failure restarts Wire1 once, in case
// something else on the system ended it.
static bool gaugeRead16(uint8_t reg, uint16_t &out) {
    for (int attempt = 0; attempt < 2; attempt++) {
        Wire1.beginTransmission(BQ27220_ADDR);
        Wire1.write(reg);
        if (Wire1.endTransmission(false) == 0 && Wire1.requestFrom(BQ27220_ADDR, 2) == 2) {
            const uint8_t lo = Wire1.read();
            const uint8_t hi = Wire1.read();
            out = ((uint16_t)hi << 8) | lo;
            return true;
        }
        gaugeBusBegin();
    }
    return false;
}

/***************************************************************************************
** Function name: powerOnHold() / powerLockPulse()
** Description:   latch the board's own power rails on.
***************************************************************************************/
static void powerLockPulse() {
    digitalWrite(POWER_LOCK, LOW);
    delayMicroseconds(10);
    digitalWrite(POWER_LOCK, HIGH);
    delayMicroseconds(10);
    digitalWrite(POWER_LOCK, LOW);
}

static void powerOnHold() {
    gpio_hold_dis((gpio_num_t)POWER_HOLD);
    pinMode(POWER_HOLD, OUTPUT);
    pinMode(POWER_LOCK, OUTPUT);
    digitalWrite(POWER_HOLD, HIGH);
    powerLockPulse();
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    powerOnHold();

    // Release any GPIO hold left over from a deep sleep entered by another firmware
    // (e-paper apps hold rails/reset lines through sleep). gpio_reset_pin() does not
    // clear a hold latch, and an unreleased hold silently discards every write below:
    // display never powers, GT911 never answers. The panel RESET in particular: left
    // held LOW, every GxEPD2 call ends in "Busy Timeout!".
    gpio_hold_dis((gpio_num_t)TOUCH_EN);
    gpio_hold_dis((gpio_num_t)TOUCH_RST);
    gpio_hold_dis((gpio_num_t)TOUCH_INT);
    gpio_hold_dis((gpio_num_t)SD_PWR_EN);
    gpio_hold_dis((gpio_num_t)EPD_EN);
    gpio_hold_dis((gpio_num_t)BAT_CHG_EN);
    gpio_hold_dis((gpio_num_t)TFT_RST);
    gpio_deep_sleep_hold_dis();

    // -- bruceConfigPins defaults --
    // SD card shares the e-paper's SPI bus; only CS differs.
    bruceConfigPins.SDCARD_bus = {(gpio_num_t)TFT_SCLK, (gpio_num_t)TFT_MISO, (gpio_num_t)TFT_MOSI, (gpio_num_t)8};
    // Touch is the internal bus on Wire. The fuel gauge sits alone on Wire1 and is
    // driven by this file. No external I2C port is wired by default.
    bruceConfigPins.sys_i2c = {(gpio_num_t)TOUCH_SDA, (gpio_num_t)TOUCH_SCL};
    setSysI2CBus(&Wire);

    // Menus for hardware this board doesn't have (no Grove/expansion port); /bruce.conf can re-enable them.
    bruceConfig.disabledMenus.push_back("RF");
    bruceConfig.disabledMenus.push_back("NRF24");
    bruceConfig.disabledMenus.push_back("LoRa");
    bruceConfig.disabledMenus.push_back("FM");
    bruceConfig.disabledMenus.push_back("IR");
    bruceConfig.disabledMenus.push_back("Ethernet");
    bruceConfig.disabledMenus.push_back("GPS");
    bruceConfig.disabledMenus.push_back("RFID");
    bruceConfig.disabledMenus.push_back("Wire Tools");
    // Grid main menu by default: tap-friendly and shows every module at once, which suits a
    // slow e-paper refresh better than paging through the carousel. Saved config still wins.
    bruceConfig.mainMenuStyle = MAIN_MENU_GRID;

    // Rails off, settle, then on: the card and the touch controller start from a
    // clean power-on state, and the 100ms settle is spent well ahead of the first
    // setupSdCard().
    gpio_reset_pin((gpio_num_t)TOUCH_INT);
    gpio_reset_pin((gpio_num_t)TOUCH_EN);
    gpio_reset_pin((gpio_num_t)SD_PWR_EN);
    gpio_reset_pin((gpio_num_t)EPD_EN);
    gpio_reset_pin((gpio_num_t)BAT_CHG_EN);
    pinMode(TOUCH_EN, OUTPUT);
    pinMode(SD_PWR_EN, OUTPUT);
    pinMode(EPD_EN, OUTPUT);
    pinMode(BAT_CHG_EN, OUTPUT);
    pinMode(TFT_CS, OUTPUT);
    pinMode(bruceConfigPins.SDCARD_bus.cs, OUTPUT);
    pinMode(TOUCH_INT, OUTPUT);
    digitalWrite(TOUCH_INT, LOW);
    // Driven through touchResetLine() (reset_cb), so the HAL won't set the mode itself.
    gpio_reset_pin((gpio_num_t)TOUCH_RST);
    pinMode(TOUCH_RST, OUTPUT);
    digitalWrite(TOUCH_RST, HIGH);

    digitalWrite(TOUCH_EN, LOW);
    digitalWrite(SD_PWR_EN, LOW);
    digitalWrite(EPD_EN, LOW);
    digitalWrite(BAT_CHG_EN, HIGH);
    delay(100);

    digitalWrite(TOUCH_EN, HIGH);
    digitalWrite(SD_PWR_EN, HIGH);
    digitalWrite(EPD_EN, HIGH);
    digitalWrite(BAT_CHG_EN, LOW); // active low: charger enabled
    digitalWrite(TFT_CS, HIGH);
    digitalWrite(bruceConfigPins.SDCARD_bus.cs, HIGH);

    hal_buttons_init(buttonsCfg(), 3);

    // Shared e-paper/SD bus, started here with both chip-selects already parked high.
    SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);

    Wire.end();
    pinMode(TOUCH_SDA, INPUT_PULLUP);
    pinMode(TOUCH_SCL, INPUT_PULLUP);
    if (!Wire.begin(TOUCH_SDA, TOUCH_SCL)) Serial.println("Fail Starting Wire");
    gaugeBusBegin();

    // Time for the 3.3V rails on SD card/panel/touch to come up.
    delay(250);
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio() { touchReady = bringUpTouch(); }

/*********************************************************************
** Function: _setBrightness
** No backlight and no frontlight on this panel.
**********************************************************************/
void _setBrightness(uint8_t brightval) { (void)brightval; }

/*********************************************************************
** Function: getBattery
** BQ27220 StateOfCharge(). The status bar asks on every redraw; cache it and
** keep the last good reading on an I2C error rather than blink to 0.
**********************************************************************/
int getBattery() {
    static int cached = 0;
    static unsigned long lastPoll = 0;
    const unsigned long now = millis();
    if (lastPoll != 0 && now - lastPoll < 1500) return cached;
    lastPoll = now;

    uint16_t soc = 0;
    if (!gaugeRead16(BQ27220_SOC_REG, soc)) return cached;
    cached = soc > 100 ? 100 : (soc == 0 ? 1 : (int)soc);
    return cached;
}

/*********************************************************************
** Function: isCharging
** BatteryStatus() bit 0 (DSG) is set while the gauge sees the cell discharging.
**********************************************************************/
bool isCharging() {
    static bool cached = false;
    uint16_t status = 0;
    if (gaugeRead16(BQ27220_STATUS_REG, status)) cached = !(status & 0x01);
    return cached;
}

/*********************************************************************
** Function: InputHandler
** Prev/Next/Sel buttons (Prev+Next = Esc) plus the GT911 touchscreen.
**********************************************************************/
void InputHandler(void) {
    static unsigned long touchTm = 0;
    static unsigned long retryTm = 0;
    static uint8_t retries = 0;

    hal_buttons_poll_3(buttonsCfg());

    // The GT911 can miss the first probe if its rail was slow; retry a few times
    // in the background instead of giving up on touch for the whole session.
    if (!touchReady) {
        if (retries < 5 && millis() - retryTm > 3000) {
            retryTm = millis();
            retries++;
            touchReady = bringUpTouch();
        }
        return;
    }

    // The GT911 keeps reporting the point for as long as the finger stays down, so
    // a plain time throttle turns one tap into two selections. Apply a touch on the
    // press edge only; the finger counts as lifted once no point has been seen for
    // TOUCH_RELEASE_MS (the controller reports every ~10ms while touched). Screens
    // that want auto-repeat (LongPress) still get one point every 200ms.
    static bool fingerDown = false;
    static unsigned long lastSeen = 0;
    BruceTouchPoint t;
    if (readTouchPoint(t)) {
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

/*********************************************************************
** Function: powerOff
** Leaves a message on the glass (it stays there with no power), drops the
** power latch and deep-sleeps; the AI/Power button wakes the board up.
**********************************************************************/
void powerOff() {
    while (digitalRead(BTN_SEL_PWR) == LOW) delay(50);
    delay(100);

    tft.fillScreen(bruceConfig.bgColor);
    tft.setTextSize(FG);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawCentreString("Powered OFF", tftWidth / 2, tftHeight / 2, 1);
    epaperFlushNow(true);
    tft.sleep(true);

    digitalWrite(SD_PWR_EN, LOW);
    gpio_hold_dis((gpio_num_t)POWER_HOLD);
    digitalWrite(POWER_HOLD, LOW);
    powerLockPulse();

    esp_sleep_enable_ext0_wakeup((gpio_num_t)BTN_SEL_PWR, LOW);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_deep_sleep_start();
}
