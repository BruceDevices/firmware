#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"

#include <Arduino.h>
#include <Wire.h>
#include <interface.h>

// CrowPanel Advance 4.3 V1.1:
//   GT911 SDA = GPIO15
//   GT911 SCL = GPIO16
//   GT911 address = 0x5D
// The Elecrow reference driver has no dedicated GT911 INT or RESET GPIO.
static DeviceTouch touchConfig() {
    DeviceTouch cfg;
    cfg.pin_sda = 15;
    cfg.pin_scl = 16;
    cfg.pin_irq = -1;
    cfg.pin_rst = -1;
    cfg.i2c_bus = &Wire;

    // Native panel orientation is landscape, 800x480.
    for (int rotation = 0; rotation < 4; ++rotation) {
        cfg.SwapXY[rotation] = (rotation & 1) != 0;
        cfg.MirrorX[rotation] = false;
        cfg.MirrorY[rotation] = false;
    }
    return cfg;
}

void _setup_gpio() {
    // The same I2C bus is used by the onboard GT911 and by configurable
    // system-I2C peripherals. The touch HAL starts Wire on GPIO15/16.
    bruceConfigPins.sys_i2c = {GPIO_NUM_15, GPIO_NUM_16};
    bruceConfigPins.uart_bus = {GPIO_NUM_44, GPIO_NUM_43}; // RX, TX
    bruceConfigPins.gps_bus = {GPIO_NUM_44, GPIO_NUM_43};  // RX, TX
    bruceConfigPins.rotation = 0;

    setSysI2CBus(&Wire);

    if (!hal_touch_init(touchConfig(), 0x5D)) {
        Serial.println("[CrowPanel 4.3] GT911 not detected at 0x5D");
    } else {
        Serial.println("[CrowPanel 4.3] GT911 touch initialized");
    }
}

void InputHandler() {
    static uint32_t lastPoll = 0;
    if (millis() - lastPoll < 25 && !LongPress) return;
    lastPoll = millis();

    BruceTouchPoint point;
    if (hal_touch_read(touchConfig(), point)) {
        hal_touch_apply(point);
    }
}

// This board revision's backlight circuit differs from the V1.2 STC8H1K28
// controller implementation. Do not send the V1.2 I2C 0x30 commands here.
int getBattery() { return 100; }

void powerOff() {}
void checkReboot() {}
