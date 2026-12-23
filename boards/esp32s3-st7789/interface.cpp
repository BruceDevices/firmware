#include "core/powerSave.h"
#include <interface.h>
#include "hal/bright/bright.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"

// Tombol BOOT (GPIO 0) sebagai navigasi darurat 1 tombol:
// Tekan singkat = Next, tekan 2x = Prev, tekan lama = Sel, tekan sangat lama = Esc
static DeviceButtons buttonsCfg() {
    DeviceButtons cfg;
    cfg.btn1 = 0;
    cfg.pullup = true;
    cfg.activeHigh = false;
    return cfg;
}

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    const bool swapXY[4]  = { false, false, false, false };
    const bool mirrorX[4] = { false, false, false, false };
    const bool mirrorY[4] = { false, false, false, false };
    for (int i = 0; i < 4; i++) {
        cfg.SwapXY[i] = swapXY[i];
        cfg.MirrorX[i] = mirrorX[i];
        cfg.MirrorY[i] = mirrorY[i];
    }
    return cfg;
}

void _setup_gpio() {
    // MicroSD: SCK=12, MISO=13, MOSI=11, CS=4
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)12, (gpio_num_t)13, (gpio_num_t)11, (gpio_num_t)4
    };

    // Tombol darurat BOOT (1 tombol)
    hal_buttons_init(buttonsCfg(), 1);

    // JANGAN set startupApp ke "webUI"
    // Biarkan kosong agar langsung masuk menu utama
    bruceConfig.startupApp = "";
}

void _pre_storage_gpio() {}

void _post_setup_gpio() {
    // Inisialisasi touch setelah layar siap
    if (!hal_touch_init(touchCfg(), 0, true)) {
        Serial.println("Touch XPT2046 tidak terdeteksi");
    }
}

void _late_setup_gpio() {}

void _setBrightness(uint8_t brightval) {}

void InputHandler(void) {
    hal_buttons_poll_1(buttonsCfg());

    static unsigned long tm = 0;
    if (millis() - tm > 200 || LongPress) {
        BruceTouchPoint t;
        if (hal_touch_read(touchCfg(), t)) {
            tm = millis();
            hal_touch_apply(t);
        }
    }
}

void powerOff() {}
void checkReboot() {}
