// ESP32-S3-WROOM-1-N16R8 with a CYD-8048S043C-class 800x480 RGB panel.
//
// The panel is driven by Arduino_GFX through Arduino_ESP32RGBPanel; all RGB
// data/control pins and timings come from lib/DisplayDrivers' device profile.
// No touch controller is assumed: GPIO2 is the panel backlight, not TP_CS.

#include <Arduino.h>

#include "globals.h"
#include "hal/bright/bright.h"
#include "hal/device.h"
#include <interface.h>

static constexpr int FV_RGB_BACKLIGHT_PIN = 2;

void _setup_gpio() {
    bruceConfigPins.irTx = -1;
    bruceConfigPins.irRx = -1;
    bruceConfigPins.rotation = 0;

    // The RGB bus consumes most GPIOs. Do not advertise unused peripherals.
    bruceConfigPins.badusb_bus = {(gpio_num_t)-1, (gpio_num_t)-1};
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1
    };
    bruceConfigPins.outer_bus = {
        (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1
    };
    bruceConfigPins.PN532_bus = {
        (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1, (gpio_num_t)-1
    };
}

void _post_setup_gpio() {
    hal_bright_attach(FV_RGB_BACKLIGHT_PIN);
    hal_bright_set(FV_RGB_BACKLIGHT_PIN, 100);
}

void _setBrightness(uint8_t brightval) {
    hal_bright_set(FV_RGB_BACKLIGHT_PIN, brightval);
}

// No buttons or touch controller are wired on this panel carrier. Navigation
// is available over the serial console / web UI until an input device is added.
void InputHandler(void) {}

void powerOff() {}

void checkReboot() {}
