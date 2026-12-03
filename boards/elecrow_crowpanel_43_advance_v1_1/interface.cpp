#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"

#include <Arduino.h>
#include <Wire.h>
#include <interface.h>

// CrowPanel Advance 4.3 V1.1:
//   GT911 SDA = GPIO15, SCL = GPIO16, address = 0x5D
//   GT911 INT = GPIO1
//   STC8H1K28 board controller = I2C 0x30
// The STC controller supplies the touch reset and controls LCD backlight.
static constexpr uint8_t BOARD_CTRL_ADDR = 0x30;
static constexpr uint8_t GT911_ADDR = 0x5D;
static constexpr int8_t GT911_INT_GPIO = 1;

static bool sendBoardControllerCommand(uint8_t command) {
    Wire.beginTransmission(BOARD_CTRL_ADDR);
    Wire.write(command);
    return Wire.endTransmission() == 0;
}

static bool boardControllerPresent() {
    Wire.beginTransmission(BOARD_CTRL_ADDR);
    return Wire.endTransmission() == 0;
}

static DeviceTouch touchConfig() {
    DeviceTouch cfg;
    cfg.pin_sda = 15;
    cfg.pin_scl = 16;
    cfg.pin_irq = GT911_INT_GPIO;
    cfg.pin_rst = -1;
    cfg.i2c_bus = &Wire;

    // Elecrow's GT911 example uses the native landscape coordinate orientation.
    for (int rotation = 0; rotation < 4; ++rotation) {
        cfg.SwapXY[rotation] = (rotation & 1) != 0;
        cfg.MirrorX[rotation] = false;
        cfg.MirrorY[rotation] = false;
    }
    return cfg;
}

void _setup_gpio() {
    bruceConfigPins.sys_i2c = {GPIO_NUM_15, GPIO_NUM_16};
    bruceConfigPins.uart_bus = {GPIO_NUM_44, GPIO_NUM_43}; // RX, TX
    bruceConfigPins.gps_bus = {GPIO_NUM_44, GPIO_NUM_43};  // RX, TX
    bruceConfigPins.rotation = 0;

    setSysI2CBus(&Wire);
    Wire.begin(15, 16);

    // The board controller owns the GT911 reset line. Command 250 enables/
    // releases the touch panel; GPIO1 is then held low during the reset window
    // exactly as in Elecrow's V1.1/V1.2/V1.3 reference sketch.
    bool controllerReady = false;
    for (uint8_t attempt = 0; attempt < 20; ++attempt) {
        if (boardControllerPresent()) {
            controllerReady = true;
            break;
        }
        delay(50);
    }

    if (controllerReady) {
        sendBoardControllerCommand(250);
        pinMode(GT911_INT_GPIO, OUTPUT);
        digitalWrite(GT911_INT_GPIO, LOW);
        delay(120);
        pinMode(GT911_INT_GPIO, INPUT);
        delay(100);
    } else {
        Serial.println("[CrowPanel 4.3] STC board controller not detected at 0x30");
    }

    if (!hal_touch_init(touchConfig(), GT911_ADDR)) {
        Serial.println("[CrowPanel 4.3] GT911 not detected at 0x5D");
    } else {
        Serial.println("[CrowPanel 4.3] GT911 touch initialized");
    }
}

void _post_setup_gpio() {
    // STC8H1K28 backlight command: 0 = maximum, 245 = off.
    _setBrightness(100);
}

void _setBrightness(uint8_t percent) {
    if (percent > 100) percent = 100;
    const uint8_t command = static_cast<uint8_t>(245 - ((percent * 245U + 50U) / 100U));
    sendBoardControllerCommand(command);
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

// The board's onboard charge controller is not yet integrated into Bruce's
// battery HAL. Do not expose an unverified battery percentage.
int getBattery() { return 100; }

void powerOff() {}
void checkReboot() {}
