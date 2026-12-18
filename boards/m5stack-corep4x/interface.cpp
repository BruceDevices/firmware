/*
 * M5Stack CoreP4X (SKU C157) — https://docs.m5stack.com/en/core/CoreP4X
 *
 * Stamp-P4X module: ESP32-P4NRW32X (16 MB flash, 32 MB PSRAM), 2.64" 480x480 MIPI-DSI
 * LCD (ST7102) with a CST3530 touch controller. The panel, the touch and the backlight PWM
 * (M5IOE1 PWM1) have no GPIO the application drives itself, and the power tree (M5PM1 +
 * M5IOE1), the ES8311 / ES7210 codecs, the LSM6DS3TR-C IMU and the RX8130CE RTC all sit on
 * the internal I2C bus (LPG11 SDA / LPG9 SCL) that M5Unified owns: M5.begin() detects the
 * board and brings everything up, including the M5IOE1 L3B rail that feeds the microSD
 * slot, the IR pair and the M5-Bus.
 *
 * User-reachable wiring:
 *   - microSD, SPI2: SCK LPG10 / MISO LPG8 / MOSI LPG7 / CS G50 (also on M5-Bus pins 11/9/7)
 *   - IR transmitter G49, IR receiver G13
 *   - Grove Port A (HY2.0-4P): G18 SDA (yellow) / G16 SCL (white); its 5V is switched by
 *     M5.Power.setExtOutput()
 *   - UART0 on M5-Bus pins 13/14: RXD0 G38 / TXD0 G37
 *   - M5-Bus: the lines above plus free GPIOs, see connections.md
 *
 * Not driven by this build: the speaker and the microphones (the ES8311 DAC / ES7210 ADC
 * codecs hang off the same I2S0 M5Unified configures, and Bruce's microphone HAL has no
 * MCLK pin for them), the RX8130CE RTC (Bruce's RTC classes cover BM8563 and PCF85063A
 * only), the IP101GRI Ethernet PHY (Bruce's Ethernet support is the SPI W5500 module), the
 * IMU and the two USB host ports. A stock unit has no radio: Wi-Fi / BLE only exist with
 * the optional Stamp-AddOn C6 For P4 module (pins in the .ini).
 */
#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include <M5Unified.h>
#include <interface.h>

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfigPins.i2c_bus = {(gpio_num_t)18, (gpio_num_t)16}; // sda, scl (Grove Port A)
    bruceConfigPins.sys_i2c = {(gpio_num_t)11, (gpio_num_t)9};  // sda, scl (internal bus)
    bruceConfigPins.rfTx = 18;
    bruceConfigPins.rfRx = 16;
    bruceConfigPins.irTx = 49;                                     // onboard IR transmitter
    bruceConfigPins.irRx = 13;                                     // onboard IR receiver
    bruceConfigPins.uart_bus = {(gpio_num_t)38, (gpio_num_t)37};   // rx, tx (UART0 on M5-Bus)
    bruceConfigPins.gps_bus = {(gpio_num_t)16, (gpio_num_t)18};    // rx, tx (Grove Port A)
    bruceConfigPins.badusb_bus = {(gpio_num_t)16, (gpio_num_t)18}; // rx, tx (CH9329 on Port A)
    // Board's default/generic SPI bus (used by drivers without their own bus, e.g. RC522-SPI)
    bruceConfigPins.outer_bus = {(gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)39};
    bruceConfigPins.PN532_bus = {(gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)39};
    // CC1101/NRF24/W5500 share the microSD slot's SPI bus (sck, miso, mosi); their chip
    // selects and the other module pins land on the free M5-Bus GPIOs.
    bruceConfigPins.CC1101_bus = {
        (gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)21, (gpio_num_t)22, GPIO_NUM_NC
    }; // sck,miso,mosi,cs,gdo0,gdo2
    bruceConfigPins.NRF24_bus = {
        (gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)34, (gpio_num_t)23
    }; // sck,miso,mosi,cs(ss),ce
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)50
    }; // sck,miso,mosi,cs
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        (gpio_num_t)10, (gpio_num_t)8, (gpio_num_t)7, (gpio_num_t)19, (gpio_num_t)17, (gpio_num_t)20
    }; // sck,miso,mosi,cs,int,rst
#endif

    M5.begin();
    M5.Power.setExtOutput(true); // 5V on Grove Port A
    setSysI2CBus(M5.In_I2C.getPort() == I2C_NUM_1 ? &Wire1 : &Wire);
}

/***************************************************************************************
** Function name: getBattery()
** location: display.cpp
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
int getBattery() {
    int percent;
    percent = M5.Power.getBatteryLevel();
    return (percent < 0) ? 1 : (percent >= 100) ? 100 : percent;
}

/*********************************************************************
** Function: setBrightness
** location: settings.cpp
** set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval) { M5.Display.setBrightness(brightval); }

/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**
** One physical touch is one press. M5Unified reports a finger as pressed for as long as it
** rests on the glass, and touchHeatMap() turns every reported sample into a fresh
** Prev/Next/Sel press, so re-reporting a resting finger steps the menu once per sample.
** A touch is reported when it lands; afterwards only
**   - while the UI is timing a hold (LongPress), which needs the real-time state, or
**   - when the finger drags (sliders follow it), and then without a zone press.
**********************************************************************/
// M5Unified only starts tracking a moving finger beyond this distance from where it landed.
static constexpr int16_t TOUCH_DRAG_PX = 8;

void InputHandler(void) {
    if (!trylockSysI2CBus()) return; // RFID driver mid-transaction - retry next tick
    M5.update();
    unlockSysI2CBus();

    auto t = M5.Touch.getDetail();
    const bool down = t.isPressed();
    static bool wasDown = false; // finger was down at the previous poll
    const bool landed = down && !wasDown;
    wasDown = down;
    if (!down) return;

    static int16_t lastX = 0, lastY = 0; // last touch reported
    bool drag = false;
    if (!landed && !LongPress) {
        if (abs(t.x - lastX) < TOUCH_DRAG_PX && abs(t.y - lastY) < TOUCH_DRAG_PX) return;
        drag = true;
    }
    lastX = t.x;
    lastY = t.y;

    // M5GFX reports touch coordinates in the current display rotation already.
    if (!wakeUpScreen()) AnyKeyPress = true;
    else return;

    // Touch point global variable
    touchPoint.x = t.x;
    touchPoint.y = t.y;
    touchPoint.pressed = true;
    if (!drag) touchHeatMap(touchPoint);
}

/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (or try to)
**********************************************************************/
void powerOff() { M5.Power.powerOff(); }

/***************************************************************************************
** Function name: isCharging()
** Description:   Determines if the device is charging
***************************************************************************************/
bool isCharging() { return M5.Power.isCharging(); }
