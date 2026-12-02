/*
 * Aether-Board
 * ESP32-S3 N16R8 + ST7796 3.5" (320x480) + FT6336U capacitive touch.
 *   - TFT, SD card, CC1101, NRF24L01 and W5500 share one SPI bus
 *   - PN532 on its own I2C bus (separate from the touch bus)
 *   - INA219 (GPIO21/GPIO2) is wired on the PCB but intentionally unused:
 *     there is no battery indicator on this board
 *
 * The full pin map is documented at the top of Aether-Board.ini
 */

#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"
#include <Arduino.h>
#include <Wire.h>
#include <globals.h>
#include <interface.h>

// ---------------- Shared SPI bus ----------------
#define PIN_SPI_SCK 12
#define PIN_SPI_MOSI 11
#define PIN_SPI_MISO 13

// ---------------- Chip selects (all share the SPI bus above) ----------------
#define PIN_SD_CS 14
#define PIN_CC1101_CS 15
#define PIN_NRF24_CS 18
#define PIN_W5500_CS 39

// ---------------- Touch FT6336U (I2C) ----------------
#define PIN_CTP_SDA 8
#define PIN_CTP_SCL 9
#define PIN_CTP_RST 5
#define PIN_CTP_INT 6
#define FT6336U_ADDR 0x38

// ---------------- External modules ----------------
#define PIN_CC1101_GDO0 16
#define PIN_CC1101_GDO2 17
#define PIN_NRF24_CE 38
#define PIN_W5500_INT 40
#define PIN_W5500_RST 41
#define PIN_PN532_SDA 47
#define PIN_PN532_SCL 48
#define PIN_IR_TX 1
#define PIN_IR_RX 42
#define PIN_RF_TX 45
#define PIN_RF_RX 46
#define PIN_UART_RX 44
#define PIN_UART_TX 43

// GPIO21 (INA219 SDA) and GPIO2 (INA219 SCL) are reserved for the INA219 and not used here.

// ---------------- BOOT button ----------------
#define BTN_PIN 0
#define BTN_ACT LOW

// FT6336U reports in the panel's native portrait frame (320x480), same table as the other
// FT6336 boards. If touch is mirrored/rotated on your unit, only change these tables.
static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.pin_sda = PIN_CTP_SDA;
    cfg.pin_scl = PIN_CTP_SCL;
    cfg.pin_rst = PIN_CTP_RST;
    cfg.pin_irq = PIN_CTP_INT;
    // rotation:        0      1      2      3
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

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfigPins.rotation = 1;

    // Keep every chip select on the shared SPI bus HIGH so no device listens by accident
    const uint8_t csPins[] = {TFT_CS, PIN_SD_CS, PIN_CC1101_CS, PIN_NRF24_CS, PIN_W5500_CS};
    for (uint8_t cs : csPins) {
        pinMode(cs, OUTPUT);
        digitalWrite(cs, HIGH);
    }
    pinMode(BTN_PIN, INPUT_PULLUP);

    // ---- Shared SPI bus devices ----
    // Board's default/generic SPI bus (used by drivers without their own bus, e.g. RC522-SPI)
    bruceConfigPins.outer_bus = {
        (gpio_num_t)PIN_SPI_SCK, (gpio_num_t)PIN_SPI_MISO, (gpio_num_t)PIN_SPI_MOSI, GPIO_NUM_NC
    };
    // PN532 is used over I2C; the SPI preset is kept on the shared bus without a chip select
    bruceConfigPins.PN532_bus = {
        (gpio_num_t)PIN_SPI_SCK, (gpio_num_t)PIN_SPI_MISO, (gpio_num_t)PIN_SPI_MOSI, GPIO_NUM_NC
    };
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)PIN_SPI_SCK, (gpio_num_t)PIN_SPI_MISO, (gpio_num_t)PIN_SPI_MOSI, (gpio_num_t)PIN_SD_CS
    }; // sck,miso,mosi,cs (shares the bus with the TFT)
    bruceConfigPins.CC1101_bus = {
        (gpio_num_t)PIN_SPI_SCK,
        (gpio_num_t)PIN_SPI_MISO,
        (gpio_num_t)PIN_SPI_MOSI,
        (gpio_num_t)PIN_CC1101_CS,
        (gpio_num_t)PIN_CC1101_GDO0,
        (gpio_num_t)PIN_CC1101_GDO2
    }; // sck,miso,mosi,cs,gdo0,gdo2
    bruceConfigPins.NRF24_bus = {
        (gpio_num_t)PIN_SPI_SCK,
        (gpio_num_t)PIN_SPI_MISO,
        (gpio_num_t)PIN_SPI_MOSI,
        (gpio_num_t)PIN_NRF24_CS,
        (gpio_num_t)PIN_NRF24_CE
    }; // sck,miso,mosi,cs(ss),ce
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        (gpio_num_t)PIN_SPI_SCK,
        (gpio_num_t)PIN_SPI_MISO,
        (gpio_num_t)PIN_SPI_MOSI,
        (gpio_num_t)PIN_W5500_CS,
        (gpio_num_t)PIN_W5500_INT,
        (gpio_num_t)PIN_W5500_RST
    }; // sck,miso,mosi,cs,int,rst
#endif

    // ---- I2C ----
    // System bus (touch) on Wire; the external bus (PN532) then lands on Wire1 automatically
    bruceConfigPins.sys_i2c = {(gpio_num_t)PIN_CTP_SDA, (gpio_num_t)PIN_CTP_SCL}; // sda, scl
    bruceConfigPins.i2c_bus = {(gpio_num_t)PIN_PN532_SDA, (gpio_num_t)PIN_PN532_SCL};
    setSysI2CBus(&Wire);

    // ---- IR / one-pin RF ----
    bruceConfigPins.irTx = PIN_IR_TX;
    bruceConfigPins.irRx = PIN_IR_RX;
    bruceConfigPins.rfTx = PIN_RF_TX;
    bruceConfigPins.rfRx = PIN_RF_RX;

    // ---- UART / GPS / BadUSB ----
    bruceConfigPins.uart_bus = {(gpio_num_t)PIN_UART_RX, (gpio_num_t)PIN_UART_TX};   // rx, tx
    bruceConfigPins.gps_bus = {(gpio_num_t)PIN_UART_RX, (gpio_num_t)PIN_UART_TX};    // rx, tx
    bruceConfigPins.badusb_bus = {(gpio_num_t)PIN_UART_RX, (gpio_num_t)PIN_UART_TX}; // rx, tx (CH9329)

    // ---- Default modules ----
    bruceConfigPins.rfModule = CC1101_SPI_MODULE;
    bruceConfigPins.rfidModule = PN532_I2C_MODULE;

    bruceConfig.colorInverted = 0;

    // ---- Touch FT6336U ----
    if (!hal_touch_init(touchCfg(), FT6336U_ADDR)) { Serial.println("Touch IC not Started"); }
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup after the TFT is initialized
***************************************************************************************/
void _post_setup_gpio() {
    // Brightness control must be initialized after the tft
    hal_bright_attach(TFT_BL);
    hal_bright_set(TFT_BL, 100);

    // TFT_INVERSION_ON sends INVON during init: keep bruceConfig in sync so a saved
    // bruceConf.json can't flip the colors.
#ifdef TFT_INVERSION_ON
    bruceConfig.colorInverted = 0;
    tft.invertDisplay(0);
#else
    bruceConfig.colorInverted = 1;
    tft.invertDisplay(1);
#endif

    bruceConfigPins.gpsBaudrate = 9600;
}

/*********************************************************************
** Function: setBrightness
** location: settings.cpp
** set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval) { hal_bright_set(TFT_BL, brightval); }

/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**********************************************************************/
void InputHandler(void) {
    static long tm = 0;

    if (millis() - tm > 200 || LongPress) {
        // ---- Touch Screen Input ----
        BruceTouchPoint t;
        if (hal_touch_read(touchCfg(), t)) {
            tm = millis();
            if (!hal_touch_apply(t)) return;
        }

        // ---- BOOT Button Input ----
        if (digitalRead(BTN_PIN) == BTN_ACT) {
            tm = millis();
            if (!wakeUpScreen()) AnyKeyPress = true;
            SelPress = true;
            while (digitalRead(BTN_PIN) == BTN_ACT) delay(10); // debounce
        }
    }
}

/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (deep sleep, wakes up with the BOOT button)
**********************************************************************/
void powerOff() {
    hal_bright_set(TFT_BL, 0);
    tft.writecommand(0x10); // SLPIN
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BTN_PIN, BTN_ACT);
    esp_deep_sleep_start();
}

/*********************************************************************
** Function: checkReboot
** location: mykeyboard.cpp
** Long press (2s) on BOOT powers the device off
**********************************************************************/
void checkReboot() {
    int c = 0;
    while (digitalRead(BTN_PIN) == BTN_ACT) {
        delay(100);
        if (++c > 20) powerOff();
    }
}

// No getBattery()/isCharging() override on purpose: without ANALOG_BAT_PIN / GAUGE_* the core
// returns 0 and drawStatusBar() hides the battery indicator.
