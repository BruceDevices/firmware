#include "CYD28_TouchscreenR.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"
#include <interface.h>

#ifdef HAS_3_BUTTONS
#define UP_BTN 0
#define SEL_BTN 28
#define DW_BTN 1
#endif

#ifdef HAS_3_BUTTONS
static DeviceButtons buttonsCfg() { return DeviceButtons{UP_BTN, DW_BTN, SEL_BTN}; }
#endif

CYD28_TouchR touch; // Keeps linker happy without freezing screen

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfigPins.i2c_bus = {(gpio_num_t)4, (gpio_num_t)5}; // sda, scl (Grove)
    bruceConfigPins.rfTx = 4;
    bruceConfigPins.rfRx = 5;
    bruceConfigPins.irTx = 3;
    bruceConfigPins.irRx = 26;
    bruceConfigPins.rotation = 3;
    bruceConfigPins.uart_bus = {(gpio_num_t)12, (gpio_num_t)11}; // rx, tx
    bruceConfigPins.gps_bus = {(gpio_num_t)4, (gpio_num_t)5};    // rx, tx
    bruceConfigPins.badusb_bus = {(gpio_num_t)4, (gpio_num_t)5}; // rx, tx (CH9329)

    bruceConfigPins.outer_bus = {(gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)9};
    bruceConfigPins.PN532_bus = {(gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)9};
    bruceConfigPins.CC1101_bus = {
        (gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)9, (gpio_num_t)8, GPIO_NUM_NC
    };
    bruceConfigPins.NRF24_bus = {
        (gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)9, (gpio_num_t)8
    };
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, GPIO_NUM_NC
    };
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        (gpio_num_t)10, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)9, (gpio_num_t)8, GPIO_NUM_NC
    };
#endif

    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);
    pinMode(TFT_MOSI, OUTPUT);
    digitalWrite(TFT_MOSI, HIGH);
    pinMode(TFT_SCLK, OUTPUT);

    pinMode(TFT_DC, OUTPUT);
    digitalWrite(TFT_DC, HIGH);

#ifdef HAS_3_BUTTONS
    hal_buttons_init(buttonsCfg(), 3);
#endif

#ifdef ILI9341_DRIVER
    bruceConfig.colorInverted = 0;
#endif
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio() {
    hal_bright_attach(TFT_BL);
    hal_bright_set(TFT_BL, 100);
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
    static unsigned long tm = 0;
    if (millis() - tm < 200 && !LongPress) return;
#ifdef HAS_3_BUTTONS
    hal_buttons_poll_3(buttonsCfg());
#endif
}

/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (or try to)
**********************************************************************/
void powerOff() {}

/*********************************************************************
** Function: checkReboot
** location: mykeyboard.cpp
** Btn logic to turnoff the device (name is odd btw)
**********************************************************************/
void checkReboot() {}
