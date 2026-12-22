#include <esp_sleep.h>
#include "core/powerSave.h"
#include "core/display.h"
#include <interface.h>
#include <Wire.h>

#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"

static bool touchReady = false;

// AXS15231B capacitive touchscreen.
static DeviceTouch touchCfg() {
    DeviceTouch cfg;

    cfg.pin_sda = 4;
    cfg.pin_scl = 8;
    cfg.pin_rst = -1;
    cfg.pin_irq = 3;
    cfg.i2c_bus = &Wire1;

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

void _setup_gpio() {
    // Onboard microSD: SCK, MISO, MOSI, CS.
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)12,
        (gpio_num_t)13,
        (gpio_num_t)11,
        (gpio_num_t)10
    };

    pinMode(bruceConfigPins.SDCARD_bus.cs, OUTPUT);
    digitalWrite(bruceConfigPins.SDCARD_bus.cs, HIGH);
}

void _pre_storage_gpio() {
    // begin_tft() sets the saved brightness before _post_setup_gpio() runs.
    hal_bright_attach(TFT_BL);
}

void _post_setup_gpio() {
    touchReady = hal_touch_init(touchCfg(), 0x3B, false);

    if (!touchReady) {
        Serial.println("[TOUCH] AXS15231B initialization failed");
    }
}

void _late_setup_gpio() {
    // Local Guition preference, applied after loading the stored settings.
    bruceConfig.bgColor = TFT_BLACK;
    tft.fillScreen(TFT_BLACK);
    tft.display(true);
}

void _setBrightness(uint8_t brightval) {
    hal_bright_set(TFT_BL, brightval);
}

void InputHandler(void) {
    if (!touchReady) return;

    static unsigned long lastPoll = 0;
    static unsigned long lastPress = 0;

    unsigned long now = millis();

    // Limit I2C polling while keeping long presses responsive.
    if (now - lastPoll >= 30) {
        lastPoll = now;

        BruceTouchPoint t{};

        static bool waitRelease = false;

        if (!hal_touch_read(touchCfg(), t)) {
            waitRelease = false;
            return;
        }

        if (waitRelease) return;

        if (now - lastPress >= 200 || LongPress) {
            lastPress = now;

            const bool escFooterTap =
                guitionFourKeyFooter &&
                t.y >= tftHeight - 1 &&
                t.x >= 3 * (tftWidth / 4);

            if (hal_touch_apply(t) && escFooterTap) {
                waitRelease = true;
            }
        }
    }
}

void powerOff() {
    // Disable backlight and clear the display before deep sleep.
    hal_bright_set(TFT_BL, 0);
    tft.fillScreen(TFT_BLACK);
    tft.display(true);

    // Enter deep sleep; restart using the hardware reset button.
    esp_deep_sleep_start();
}

void checkReboot() {}
