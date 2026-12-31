// LilyGo T5 E-Paper S3 Pro -- ported from the Launcher board of the same name.
// Pinout: https://github.com/Xinyuan-LilyGO/T5S3-4.7-e-paper-PRO (docs/pinmap.md)
//
// Two hardware revisions share this env; _setup_gpio() tells them apart by probing
// the PCA9535 (0x20) on I2C 39/40, the same probe EPD_Painter's auto-detect uses:
//
//               H752-01 (LoRa + GPS)        H752 (LoRa only)
//   I2C         SDA 39 / SCL 40             SDA 6 / SCL 5
//   SPI         SCK 14 MISO 21 MOSI 13      SCK 18 MISO 8 MOSI 17
//   SD CS       12                          16
//   LoRa        CS 46 RST 1 IRQ 10 BUSY 47  CS 46 RST 43 IRQ 3 BUSY 44
//   GPS         RX 44 / TX 43 (UART0)       --
//   Touch       INT 3 / RST 9               INT 15 / RST 41
//   Frontlight  11                          40
//
// One I2C bus carries everything: GT911 touch (0x5D), BQ25896 charger (0x6B),
// BQ27220 gauge (0x55), PCF8563 RTC (0x51) and, on the H752-01, the PCA9535
// expander (0x20) and TPS651851 EPD power (0x68). The panel driver needs that bus
// too, so it is the global Wire, handed to EPD_Painter before tft.init() instead of
// letting the library open its own TwoWire on the same port.
//
// The e-paper needs nothing else here: src/core/epaper.cpp pushes the canvas to
// the glass whenever the UI has drawn something new.

#include "core/bus_HAL.h"
#include "core/epaper.h"
#include "core/powerSave.h"
#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"
#include "hal/power/gauge.h"
#include "hal/power/pmic.h"
#include <Wire.h>
#include <globals.h>
#include <interface.h>

#define I2C_FREQ 100000
#define TOUCH_ADDR 0x5D
#define BQ25896_ADDR 0x6B
#define PCA9535_ADDR 0x20
#define PCA9535_OUT0 0x02
#define PCA9535_CFG0 0x06
#define PCA_LORA_EN 0x01 // IO0_0: 3.3V rail shared by the LoRa radio and the GPS
#define TOUCH_RELEASE_MS 120

struct T5Pins {
    int8_t sda, scl;
    int8_t sck, miso, mosi, sdCs;
    int8_t loraCs, loraRst, loraIrq, loraBusy;
    int8_t touchInt, touchRst;
    int8_t frontlight;
};

static constexpr T5Pins PINS_H752_01 = {39, 40, 14, 21, 13, 12, 46, 1, 10, 47, 3, 9, 11};
static constexpr T5Pins PINS_H752 = {6, 5, 18, 8, 17, 16, 46, 43, 3, 44, 15, 41, 40};

static bool isH752_01 = true;
static const T5Pins *pins = &PINS_H752_01;
static bool touchReady = false;

/*********************************************************************
** I2C helpers (BQ25896 callbacks and PCA9535 port 0)
**********************************************************************/
static int i2cReadReg(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len) {
    Wire.beginTransmission(devAddr);
    Wire.write(regAddr);
    if (Wire.endTransmission(false) != 0) return -1;
    if (Wire.requestFrom((int)devAddr, (int)len) != len) return -1;
    for (uint8_t i = 0; i < len; ++i) data[i] = Wire.read();
    return 0;
}

static int i2cWriteReg(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len) {
    Wire.beginTransmission(devAddr);
    Wire.write(regAddr);
    Wire.write(data, len);
    return Wire.endTransmission() == 0 ? 0 : -1;
}

// EPD_Painter's power control owns PCA9535 port 1 (EPD OE/MODE/TPS lines) and never
// writes port 0, so LORA_EN can be driven here with a read-modify-write.
static bool setLoraGpsPower(bool on) {
    if (!isH752_01) return true; // H752: the radio is always powered
    uint8_t out = 0, cfg = 0xFF;
    if (i2cReadReg(PCA9535_ADDR, PCA9535_OUT0, &out, 1) != 0) return false;
    if (i2cReadReg(PCA9535_ADDR, PCA9535_CFG0, &cfg, 1) != 0) return false;
    out = on ? (out | PCA_LORA_EN) : (out & ~PCA_LORA_EN);
    cfg &= ~PCA_LORA_EN; // output
    if (i2cWriteReg(PCA9535_ADDR, PCA9535_OUT0, &out, 1) != 0) return false;
    return i2cWriteReg(PCA9535_ADDR, PCA9535_CFG0, &cfg, 1) == 0;
}

/*********************************************************************
** Touch (GT911)
** RST goes through reset_cb instead of pin_rst: hal_touch_read() resets the
** chip after every point with a raw pin_rst, which wedges the GT911 (see
** boards/seeedstudio-reterminal-sticky).
**********************************************************************/
static void touchResetLine(bool level) { digitalWrite(pins->touchRst, level); }

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.reset_cb = touchResetLine;
    cfg.pin_irq = pins->touchInt;
    cfg.i2c_bus = &Wire;
    // ED047TC2 is 960x540 native; this is the Launcher's per-rotation table.
    //               rotation:  0      1      2      3
    const bool swapXY[4] = {false, true, false, true};
    const bool mirrorX[4] = {false, false, true, true};
    const bool mirrorY[4] = {false, true, true, false};
    for (int i = 0; i < 4; i++) {
        cfg.SwapXY[i] = swapXY[i];
        cfg.MirrorX[i] = mirrorX[i];
        cfg.MirrorY[i] = mirrorY[i];
    }
    return cfg;
}

/*********************************************************************
** Board detection: the H752-01 has a PCA9535 at 0x20 on I2C 39/40.
**********************************************************************/
static bool probeH752_01() {
    TwoWire probe(1);
    probe.begin(PINS_H752_01.sda, PINS_H752_01.scl, I2C_FREQ);
    probe.beginTransmission(PCA9535_ADDR);
    const bool found = probe.endTransmission() == 0;
    probe.end();
    return found;
}

// Give EPD_Painter the detected preset and the global Wire before tft.init():
// with data pins already set it skips its own probe (which leaves the I2C pins as
// plain outputs) and, with a wire set, it does not open a second TwoWire on port 0.
static void configurePanel() {
    EPD_Painter *drv = tft.driver();
    if (drv == nullptr) return;
    const EPD_Painter::Config &preset =
        isH752_01 ? EPD_LILYGO_T5_S3_GPS_PRESET : EPD_LILYGO_T5_S3_H752_PRESET;
    const auto rotation = drv->_config.rotation;
    drv->_config = preset;
    drv->_config.rotation = rotation;
    drv->_config.i2c.wire = &Wire;
    drv->_preset = &preset;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    isH752_01 = probeH752_01();
    pins = isH752_01 ? &PINS_H752_01 : &PINS_H752;
    Serial.printf("T5 S3 Pro: %s\n", isH752_01 ? "H752-01 (LoRa + GPS)" : "H752 (LoRa)");

    Wire.begin(pins->sda, pins->scl, I2C_FREQ);
    setSysI2CBus(&Wire);
    configurePanel();

    // -- bruceConfigPins defaults --
    bruceConfigPins.sys_i2c = {(gpio_num_t)pins->sda, (gpio_num_t)pins->scl};
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)pins->sck, (gpio_num_t)pins->miso, (gpio_num_t)pins->mosi, (gpio_num_t)pins->sdCs
    };
    bruceConfigPins.outer_bus = {
        (gpio_num_t)pins->sck, (gpio_num_t)pins->miso, (gpio_num_t)pins->mosi, GPIO_NUM_NC
    };
#if !defined(LITE_VERSION)
    bruceConfigPins.LoRa_bus = {
        (gpio_num_t)pins->sck,
        (gpio_num_t)pins->miso,
        (gpio_num_t)pins->mosi,
        (gpio_num_t)pins->loraCs,
        (gpio_num_t)pins->loraRst,
        (gpio_num_t)pins->loraIrq
    }; // sck, miso, mosi, cs, rst, irq
#endif
    if (isH752_01) {
        bruceConfigPins.gps_bus = {(gpio_num_t)44, (gpio_num_t)43}; // rx, tx
        // MIA-M10Q ships at 38400 (L76K boards use 9600: change it in Config > GPS).
        bruceConfigPins.gpsBaudrate = 38400;
    }
    bruceConfig.bright = 15;

    // Both chip selects on the shared SPI bus idle high.
    pinMode(pins->loraCs, OUTPUT);
    digitalWrite(pins->loraCs, HIGH);
    pinMode(pins->sdCs, OUTPUT);
    digitalWrite(pins->sdCs, HIGH);

    // Driven through touchResetLine() (reset_cb), so the HAL won't set its mode itself.
    pinMode(pins->touchRst, OUTPUT);
    digitalWrite(pins->touchRst, HIGH);
    pinMode(pins->touchInt, OUTPUT);
    digitalWrite(pins->touchInt, HIGH);

#if defined(HAS_RTC)
    _rtc.setWire(&Wire);
#endif

    // Menus for hardware this board doesn't have; /bruce.conf can re-enable them.
    bruceConfig.disabledMenus.push_back("RF");
    bruceConfig.disabledMenus.push_back("NRF24");
    bruceConfig.disabledMenus.push_back("FM");
    bruceConfig.disabledMenus.push_back("IR");
    bruceConfig.disabledMenus.push_back("Ethernet");
    bruceConfig.disabledMenus.push_back("RFID");
    bruceConfig.disabledMenus.push_back("Wire Tools");
    if (!isH752_01) bruceConfig.disabledMenus.push_back("GPS");
    // Grid main menu by default: tap-friendly and suits the slow e-paper refresh.
    bruceConfig.mainMenuStyle = MAIN_MENU_GRID;
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio() {
    touchReady = hal_touch_init(touchCfg(), TOUCH_ADDR);
    if (!touchReady) Serial.println("GT911 not found");

    Wire.beginTransmission(BQ25896_ADDR);
    if (Wire.endTransmission() == 0) {
        // Through callbacks on Wire, so XPowers does not begin() the bus again.
        if (!hal_pmic_init_via_callbacks(BQ25896_ADDR, i2cReadReg, i2cWriteReg))
            Serial.println("BQ25896 init failed");
        hal_gauge_init(DeviceGauge{});
    }

    // The GPS has no enable hook of its own, so the LoRa/GPS rail stays on.
    if (!setLoraGpsPower(true)) Serial.println("PCA9535: LoRa/GPS power enable failed");

    // Frontlight; main.cpp re-applies the stored brightness right after this.
    hal_bright_attach(pins->frontlight);
}

/*********************************************************************
** Function: prepareBoardLoRaRadio
** location: modules/lora/LoRaRF.cpp (weak)
**********************************************************************/
bool prepareBoardLoRaRadio() {
    if (!setLoraGpsPower(true)) return false;
    delay(10);
    return true;
}

/*********************************************************************
** Function: boardLoraBusyPin
** location: modules/lora/LoRaRF.cpp (weak) -- BUSY moves between revisions
**********************************************************************/
int boardLoraBusyPin() { return pins->loraBusy; }

void _setBrightness(uint8_t brightval) { hal_bright_set(pins->frontlight, brightval); }

int getBattery() { return hal_gauge_get_percent(); }

bool isCharging() { return hal_gauge_is_charging(); }

/*********************************************************************
** Function: InputHandler
** GT911 touchscreen only. The GT911 keeps reporting the point while the
** finger stays down, so a tap fires on the press edge; holding repeats
** every 200 ms for LongPress users.
**********************************************************************/
void InputHandler(void) {
    if (!touchReady) return;
    static bool fingerDown = false;
    static unsigned long lastSeen = 0;
    static unsigned long touchTm = 0;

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

/*********************************************************************
** Function: powerOff
** Leaves a message on the glass (it stays with no power), then has the
** BQ25896 cut the battery (ship mode). USB or the power key wakes it.
**********************************************************************/
void powerOff() {
    tft.fillScreen(bruceConfig.bgColor);
    tft.setTextSize(FG);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawCentreString("Powered OFF", tftWidth / 2, tftHeight / 2, 1);
    epaperFlushNow(true);
    delay(1000);
    _setBrightness(0);
    hal_pmic_shutdown();
    while (1) delay(100);
}
