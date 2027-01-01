// M5Stack Paper Mono -- ported from the Launcher board of the same name.
// Pinout: https://docs.m5stack.com/en/core/PaperMono
//
// Almost every power/reset line sits behind one of two chips on the system I2C
// bus (G47 SDA / G48 SCL, Wire1):
//   M5PM1  (0x6E) power manager: power hold/shutdown, battery voltage, frontlight
//                 PWM (its GPIO3), LoRa power enable (its GPIO2)
//   M5IOE1 (0x4F) IO expander: e-paper power/reset, touch power/reset, microSD
//                 power, microphone power, LoRa reset and antenna switch
// The same bus also carries the FT6336G touch (0x38), the ST25R3916 NFC (0x50),
// a BMI270 IMU and an RX8130CE RTC (neither used by Bruce yet).
//
// The e-paper needs nothing here beyond its rails: src/core/epaper.cpp pushes the
// GxEPD2 framebuffer to the glass whenever the UI has drawn something new.

#include "core/bus_HAL.h"
#include "core/epaper.h"
#include "core/powerSave.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"
#include <M5IOE1.h>
#include <M5PM1.h>
#include <Wire.h>
#include <interface.h>

#define UP_BTN 2 // KEY1
#define DW_BTN 3 // KEY2

#define SYS_SDA 47
#define SYS_SCL 48
#define IOE1_ADDR 0x4F

// M5IOE1 pins (PYGn in the docs)
#define IOE_LORA_ANT_SW M5IOE1_PIN_2 // SX_ANT_SW
#define IOE_EPD_ENABLE M5IOE1_PIN_3  // EPD_3V3_EN
#define IOE_EPD_RESET M5IOE1_PIN_5   // e-paper RST
#define IOE_TOUCH_RESET M5IOE1_PIN_6 // TP_RST
#define IOE_LORA_RESET M5IOE1_PIN_10 // SX_NRST
#define IOE_MIC_POWER M5IOE1_PIN_12  // PDM_VDD_EN
#define IOE_TOUCH_POWER M5IOE1_PIN_13 // TP_VDD_EN
#define IOE_SD_POWER M5IOE1_PIN_14   // TF_EN

// M5PM1 pins
#define PM1_LORA_ENABLE M5PM1_GPIO_NUM_2 // LoRa_EN
#define PM1_FRONTLIGHT M5PM1_GPIO_NUM_3  // frontlight PWM, channel 0

#define TOUCH_ADDR 0x38
#define TOUCH_IRQ 4

// SDIO. Bruce mounts SD_MMC in 1-bit mode, so only CLK/CMD/D0 are used; D3 must
// still be held high or the card may fall into SPI mode.
#define PIN_SD_CLK 13
#define PIN_SD_CMD 12
#define PIN_SD_D0 11
#define PIN_SD_D3 8

static M5PM1 pm1;
static M5IOE1 ioe1;
static bool pm1Ready = false;
static bool ioe1Ready = false;

static void touchResetCb(bool level) {
    if (ioe1Ready) ioe1.digitalWrite(IOE_TOUCH_RESET, level ? HIGH : LOW);
}

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.pin_sda = -1; // Wire1 already begun in _setup_gpio()
    cfg.pin_scl = -1;
    cfg.pin_rst = -1; // reset goes through reset_cb instead
    cfg.pin_irq = TOUCH_IRQ;
    cfg.i2c_bus = &Wire1;
    cfg.reset_cb = touchResetCb;

    //               rotation:  0      1      2      3
    const bool swapXY[4] = {true, false, true, false};
    const bool mirrorX[4] = {false, true, true, false};
    const bool mirrorY[4] = {true, true, false, false};
    for (int i = 0; i < 4; i++) {
        cfg.SwapXY[i] = swapXY[i];
        cfg.MirrorX[i] = mirrorX[i];
        cfg.MirrorY[i] = mirrorY[i];
    }
    return cfg;
}

static void ioe1SetupOutput(uint8_t pin, uint8_t level) {
    ioe1.pinMode(pin, OUTPUT);
    ioe1.setDriveMode(pin, M5IOE1_DRIVE_PUSHPULL);
    ioe1.digitalWrite(pin, level);
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    // Release holds a deep sleep (this firmware's or another one's) may have left.
    gpio_hold_dis((gpio_num_t)SYS_SDA);
    gpio_hold_dis((gpio_num_t)SYS_SCL);
    gpio_hold_dis((gpio_num_t)TOUCH_IRQ);
    gpio_hold_dis((gpio_num_t)TFT_SCLK);
    gpio_hold_dis((gpio_num_t)TFT_MOSI);
    gpio_hold_dis((gpio_num_t)TFT_CS);
    gpio_hold_dis((gpio_num_t)TFT_DC);
    gpio_hold_dis((gpio_num_t)TFT_BUSY);
    gpio_hold_dis((gpio_num_t)UP_BTN);
    gpio_hold_dis((gpio_num_t)DW_BTN);
    gpio_deep_sleep_hold_dis();

    // -- bruceConfigPins defaults --
    bruceConfigPins.sys_i2c = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL};
    // ST25R3916 on I2C: SDA in the sck slot, SCL in the miso slot, no CS.
    bruceConfigPins.ST25R_bus = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL, GPIO_NUM_NC, GPIO_NUM_NC};
    bruceConfigPins.rfidModule = ST25R3916_I2C_MODULE;
#if !defined(LITE_VERSION)
    // Stamp LoRa-1262 on SPI1. RST is on the M5IOE1 (prepareBoardLoRaRadio() below);
    // BUSY and IRQ come from LORA_BUSY/LORA_IRQ in the .ini.
    bruceConfigPins.LoRa_bus = {
        (gpio_num_t)39, (gpio_num_t)40, (gpio_num_t)38, (gpio_num_t)41, GPIO_NUM_NC, (gpio_num_t)5
    }; // sck, miso, mosi, cs, rst, dio
#endif
    bruceConfigPins.buzzer = 42;
    bruceConfigPins.mic_bus = {(gpio_num_t)45, (gpio_num_t)46, GPIO_NUM_NC, MIC_TYPE_PDM}; // clk, data

    pinMode(PIN_SD_D3, OUTPUT);
    digitalWrite(PIN_SD_D3, HIGH);
    SD.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);

    Wire1.begin(SYS_SDA, SYS_SCL);
    setSysI2CBus(&Wire1);

    // Menus for hardware this board doesn't have (LoRa and RFID are onboard); /bruce.conf can re-enable them.
    bruceConfig.disabledMenus.push_back("RF");
    bruceConfig.disabledMenus.push_back("NRF24");
    bruceConfig.disabledMenus.push_back("FM");
    bruceConfig.disabledMenus.push_back("IR");
    bruceConfig.disabledMenus.push_back("Ethernet");
    bruceConfig.disabledMenus.push_back("GPS");
    bruceConfig.disabledMenus.push_back("Wire Tools");
    // Grid main menu by default: tap-friendly and shows every module at once, which suits a
    // slow e-paper refresh better than paging through the carousel. Saved config still wins.
    bruceConfig.mainMenuStyle = MAIN_MENU_GRID;
    // Frontlight default: e-paper is readable without it, 15% just lifts it in dim light.
    // main.cpp sets bright = 100 before this hook; a saved config still overrides it.
    bruceConfig.bright = 15;

    pm1Ready = pm1.begin(&Wire1, M5PM1_DEFAULT_ADDR, SYS_SDA, SYS_SCL) == M5PM1_OK;
    if (!pm1Ready) Serial.println("M5PM1 init failed");
    pm1.setI2cSleepTime(0); // the PM1 naps on an idle bus and drops the next transaction
    pm1.wdtSet(0);
    pm1.setChargeEnable(true);
    pm1.setDcdcEnable(true);
    pm1.setLdoEnable(true);
    pm1.setLedEnLevel(false); // red status LED off
    pm1.ldoSetPowerHold(true);

    ioe1Ready = ioe1.begin(&Wire1, IOE1_ADDR, SYS_SDA, SYS_SCL) == M5IOE1_OK;
    if (!ioe1Ready) Serial.println("M5IOE1 init failed");
    ioe1.setI2cSleepTime(0);

    ioe1SetupOutput(IOE_EPD_ENABLE, HIGH);
    ioe1SetupOutput(IOE_TOUCH_POWER, HIGH);
    ioe1SetupOutput(IOE_SD_POWER, HIGH);
    ioe1SetupOutput(IOE_MIC_POWER, HIGH);
    ioe1SetupOutput(IOE_LORA_RESET, LOW); // radio held in reset until LoRa is used

    // GxEPD2 has no reset pin on this board (TFT_RST is not set), so pulse it here.
    ioe1SetupOutput(IOE_EPD_RESET, LOW);
    delay(8);
    ioe1.digitalWrite(IOE_EPD_RESET, HIGH);
    delay(2);

    ioe1SetupOutput(IOE_TOUCH_RESET, HIGH);

    // Frontlight: PM1 GPIO3 as PWM channel 0, as M5GFX's Light_M5PaperMono::init().
    pm1.gpioSetDrive(PM1_FRONTLIGHT, M5PM1_GPIO_DRIVE_PUSHPULL);
    pm1.gpioSetFunc(PM1_FRONTLIGHT, M5PM1_GPIO_FUNC_OTHER);
    pm1.setPwmFrequency(5000);

    if (!hal_touch_init(touchCfg(), TOUCH_ADDR)) Serial.println("Touch init failed");

    // DW_BTN -> Next (click) / Sel (hold); UP_BTN -> Prev (click) / Esc (hold)
    hal_buttons_init_2(DeviceButtons{DW_BTN, UP_BTN}, 500);
}

/*********************************************************************
** Function: prepareBoardLoRaRadio
** location: modules/lora/LoRaRF.cpp (weak)
** Powers the Stamp LoRa-1262 (PM1 GPIO2), selects the antenna and
** releases its reset (both on the M5IOE1) before RadioLib talks to it.
**********************************************************************/
bool prepareBoardLoRaRadio() {
    if (!pm1Ready || !ioe1Ready) return false;
    pm1.gpioSetFunc(PM1_LORA_ENABLE, M5PM1_GPIO_FUNC_GPIO);
    pm1.gpioSetDrive(PM1_LORA_ENABLE, M5PM1_GPIO_DRIVE_PUSHPULL);
    pm1.gpioSetMode(PM1_LORA_ENABLE, M5PM1_GPIO_MODE_OUTPUT);
    pm1.gpioSetOutput(PM1_LORA_ENABLE, 1);
    delay(10);

    ioe1SetupOutput(IOE_LORA_ANT_SW, HIGH);
    ioe1.digitalWrite(IOE_LORA_RESET, LOW);
    delay(10);
    ioe1.digitalWrite(IOE_LORA_RESET, HIGH);
    delay(10);
    return true;
}

/*********************************************************************
** Function: _setBrightness
** Frontlight, same PWM0/GPIO3 recipe as M5GFX's Light_M5PaperMono:
** duty = brightness^2 as a 12-bit value; 0 disables the PWM output.
**********************************************************************/
void _setBrightness(uint8_t brightval) {
    if (!pm1Ready) return;
    if (brightval == 0) {
        pm1.setPwmDuty12bit(M5PM1_PWM_CH_0, 0, false, false);
        return;
    }
    if (brightval > 100) brightval = 100;
    const uint32_t br = (uint32_t)brightval * 255 / 100;
    pm1.setPwmDuty12bit(M5PM1_PWM_CH_0, (uint16_t)((br * br) >> 4), false, true);
}

/*********************************************************************
** Function: getBattery
** No fuel gauge: battery voltage from the PM1, 3.3V..4.2V mapped to 0..100.
**********************************************************************/
int getBattery() {
    uint16_t mv = 0;
    if (!pm1Ready || pm1.readVbat(&mv) != M5PM1_OK) return 0;
    int level = (int)(((float)mv - 3300.0f) * 100.0f / (4200.0f - 3300.0f));
    return (level < 1) ? 1 : (level > 100) ? 100 : level;
}

/*********************************************************************
** Function: isCharging
** The PM1 has no charge-state flag; running from USB (5VIN) with charging
** enabled is the closest it gets.
**********************************************************************/
bool isCharging() {
    m5pm1_pwr_src_t src;
    return pm1Ready && pm1.getPowerSource(&src) == M5PM1_OK && src == M5PM1_PWR_SRC_5VIN;
}

/*********************************************************************
** Function: InputHandler
** 2 buttons (ESP-IDF button component) plus the FT6336G touchscreen.
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = 0;
    hal_buttons_poll_2();

    if (millis() - tm > 200 || LongPress) {
        BruceTouchPoint t;
        if (hal_touch_read(touchCfg(), t)) {
            tm = millis();
            hal_touch_apply(t);
        }
    }
}

/*********************************************************************
** Function: powerOff
** Leaves a message on the glass (it stays with no power), then has the
** PM1 cut the rails. The power button turns the device back on.
**********************************************************************/
void powerOff() {
    tft.fillScreen(bruceConfig.bgColor);
    tft.setTextSize(FG);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawCentreString("Powered OFF", tftWidth / 2, tftHeight / 2, 1);
    epaperFlushNow(true);
    tft.sleep(true);

    _setBrightness(0);
    pm1.ldoSetPowerHold(false);
    pm1.shutdown();
    while (1) delay(100);
}
