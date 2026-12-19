#include "core/bus_HAL.h"
#include "core/i2c_finder.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/bright/bright.h"
#include <Wire.h>
#include <globals.h>
#include <interface.h>

#define EXPANDER_INT_PIN 28

// Interrupt flag from expander
volatile bool expanderInterrupt = false;

void IRAM_ATTR expanderISR() { expanderInterrupt = true; }

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfigPins.i2c_bus = {(gpio_num_t)4, (gpio_num_t)5}; // sda, scl (Grove)
    // The IO expander (buttons, NRF/UART/NFC power) sits on these same Grove pins: declaring them
    // as sys_i2c makes the I2C tools/modules share this Wire (the C5's only controller) instead of
    // re-pinning it and ending it on release, which took the expander down until reboot.
    bruceConfigPins.sys_i2c = {(gpio_num_t)4, (gpio_num_t)5}; // sda, scl
    bruceConfigPins.rfTx = -1;
    bruceConfigPins.rfRx = -1;
    bruceConfigPins.irTx = 26;
    bruceConfigPins.irRx = 25;
    bruceConfigPins.rotation = 2;
    bruceConfigPins.uart_bus = {(gpio_num_t)12, (gpio_num_t)11};   // rx, tx
    bruceConfigPins.gps_bus = {(gpio_num_t)11, (gpio_num_t)12};    // rx, tx
    bruceConfigPins.badusb_bus = {(gpio_num_t)12, (gpio_num_t)11}; // rx, tx (CH9329)
    // Board's default/generic SPI bus (used by drivers without their own bus, e.g. RC522-SPI)
    bruceConfigPins.outer_bus = {(gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)8};
    bruceConfigPins.PN532_bus = {(gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)8};
    bruceConfigPins.CC1101_bus = {
        (gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)8, (gpio_num_t)9, GPIO_NUM_NC
    }; // sck,miso,mosi,cs,gdo0,gdo2
    bruceConfigPins.NRF24_bus = {
        (gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)1, (gpio_num_t)0
    }; // sck,miso,mosi,cs(ss),ce
    bruceConfigPins.SDCARD_bus = {
        (gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)10
    }; // sck,miso,mosi,cs
    bruceConfigPins.ST25R_bus = {
        (gpio_num_t)6, (gpio_num_t)2, (gpio_num_t)7, (gpio_num_t)8, (gpio_num_t)9, GPIO_NUM_NC
    }; // sck,miso,mosi,cs,irq,-

    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);
    pinMode(TFT_MOSI, OUTPUT);
    digitalWrite(TFT_MOSI, HIGH);
    pinMode(TFT_SCLK, OUTPUT);
    // if (TFT_RST >= 0) pinMode(TFT_RST, OUTPUT);
    pinMode(TFT_DC, OUTPUT);
    digitalWrite(TFT_DC, HIGH);

    setSysI2CBus(&Wire); // IO expander lives on the default Wire object (GROVE == sys_i2c)
    Wire.begin(bruceConfigPins.sys_i2c.sda, bruceConfigPins.sys_i2c.scl);

    // Configure buttons on expander as inputs
    ioExpander.button(IO_EXP_UP);
    ioExpander.button(IO_EXP_DOWN);
    ioExpander.button(IO_EXP_SEL);
    ioExpander.button(IO_EXP_ESC);
    ioExpander.button(IO_EXP_LEFT);
    ioExpander.button(IO_EXP_RIGHT);

    // Enable interrupts on the button pins only
    ioExpander.enableGPIOInterrupts();

    // Setup interrupt pin from AW9523 INT (active LOW)
    pinMode(EXPANDER_INT_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(EXPANDER_INT_PIN), expanderISR, FALLING);

    // === PMU (BQ25896) Setup ===
    DevicePmic pmicCfg; // no pins: the driver's default I2C init
    pmicCfg.charge_current_ma = 320;
    hal_pmic_init(pmicCfg);

    pinMode(bruceConfigPins.NRF24_bus.cs, OUTPUT);
    pinMode(bruceConfigPins.CC1101_bus.cs, OUTPUT);
    pinMode(bruceConfigPins.SDCARD_bus.cs, OUTPUT);
    pinMode(TFT_CS, OUTPUT);

    digitalWrite(bruceConfigPins.NRF24_bus.cs, HIGH);
    digitalWrite(bruceConfigPins.CC1101_bus.cs, HIGH);
    digitalWrite(bruceConfigPins.SDCARD_bus.cs, HIGH);
    digitalWrite(TFT_CS, HIGH);
}

void _pre_storage_gpio() {
    if (ioExpander.readPin(IO_EXP_SEL) != LOW || ioExpander.readPin(IO_EXP_ESC) != LOW) return;

    constexpr uint32_t recoveryHoldMs = 2000;
    uint32_t pressedAt = millis();
    Serial.println("[Recovery] Hold SEL + ESC for 2 seconds to reset Bruce config");

    while (millis() - pressedAt < recoveryHoldMs) {
        if (ioExpander.readPin(IO_EXP_SEL) != LOW || ioExpander.readPin(IO_EXP_ESC) != LOW) return;
        delay(10);
    }

    Serial.println("[Recovery] Triggered; release SEL + ESC");
    while (ioExpander.readPin(IO_EXP_SEL) == LOW || ioExpander.readPin(IO_EXP_ESC) == LOW) { delay(10); }

    if (!setupSdCard()) {
        Serial.println("[Recovery] Failed to mount SD card");
        return;
    }

    bool pinsRemoved = !SD.exists("/brucePins.conf") || SD.remove("/brucePins.conf");
    bool configRemoved = !SD.exists("/bruce.conf") || SD.remove("/bruce.conf");
    if (!pinsRemoved || !configRemoved) {
        Serial.println("[Recovery] Failed to remove one or more config files");
    } else {
        Serial.println("[Recovery] Removed /brucePins.conf and /bruce.conf; other SD files were preserved");
    }
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Description:   second stage gpio setup after TFT is initialized
***************************************************************************************/
void _post_setup_gpio() {
    // Backlight control via PWM (must be after TFT init)
    hal_bright_attach(TFT_BL);
    hal_bright_set(TFT_BL, 100); // Full brightness initially

    // pinMode(bruceConfigPins.NRF24_bus.io0, OUTPUT);
    // digitalWrite(bruceConfigPins.NRF24_bus.io0, LOW);
    // ioExpander.turnPinOnOff(IO_EXP_NRF, LOW);
    // delay(100);
    // ioExpander.turnPinOnOff(IO_EXP_NRF, HIGH);
    // delay(5);
    // digitalWrite(bruceConfigPins.NRF24_bus.cs, HIGH);
    // digitalWrite(bruceConfigPins.NRF24_bus.io0, LOW);
    // ioExpander.turnPinOnOff(IO_EXP_NRF, LOW);
}

/***************************************************************************************
** Function name: getBattery()
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
int getBattery() {
    uint16_t voltage = hal_pmic_get_batt_voltage_mv();

    if (voltage < 3300) return 0;
    if (voltage >= 4200) return 100;

    if (voltage >= 3900) return 80 + (voltage - 3900) * 20 / 300;
    else if (voltage >= 3700) return 40 + (voltage - 3700) * 40 / 200;
    else if (voltage >= 3500) return 10 + (voltage - 3500) * 30 / 200;
    else return (voltage - 3300) * 10 / 200;
}

/***************************************************************************************
** Function name: isCharging()
***************************************************************************************/
bool isCharging() { return hal_pmic_is_charging() && !hal_pmic_is_charge_done(); }

static void checkPmicBattery() {
    static uint32_t lastCheck = 0;
    static uint32_t lowBatterySince = 0;
    static bool chargingEnabled = true;
    static bool shutdownRequested = false;

    uint32_t now = millis();
    if (shutdownRequested || now - lastCheck < 1000) return;
    lastCheck = now;

    bool vbusIn = hal_pmic_is_vbus_in();
    if (vbusIn != chargingEnabled) {
        if (vbusIn) hal_pmic_enable_charge();
        else hal_pmic_disable_charge();
        chargingEnabled = vbusIn;
    }

    if (vbusIn) {
        lowBatterySince = 0;
        return;
    }

    int voltage = hal_pmic_get_batt_voltage_mv();
    if (voltage < 0) {
        lowBatterySince = 0;
        return;
    }
    if (voltage >= 3300) {
        lowBatterySince = 0;
        return;
    }

    if (lowBatterySince == 0) lowBatterySince = now;
    else if (now - lowBatterySince >= 2000) {
        Serial.printf("[PMIC] Battery critically low (%d mV); shutting down\n", voltage);
        shutdownRequested = true;
        powerOff();
    }
}

/*********************************************************************
** Function: setBrightness
**********************************************************************/
void _setBrightness(uint8_t brightval) { hal_bright_set(TFT_BL, brightval); }

/*********************************************************************
** Function: InputHandler
** Handles PrevPress, NextPress, SelPress, AnyKeyPress, EscPress
** using IO Expander
**********************************************************************/
void InputHandler() {
    checkPmicBattery();

    static unsigned long tm = 0;

    struct RepeatState {
        bool wasPressed = false;
        unsigned long pressedAt = 0;
        unsigned long lastSentAt = 0;
    };
    static RepeatState upRepeat;
    static RepeatState downRepeat;
    static RepeatState leftRepeat;
    static RepeatState rightRepeat;
    static bool lastSel = false;
    static bool lastEsc = false;
    constexpr unsigned long kRepeatDelayMs = 500;
    constexpr unsigned long kRepeatIntervalMs = 250;

    delay(2);
    uint16_t pins = ioExpander.inputGPIO();

    bool up = !(pins & (1 << IO_EXP_UP));
    bool down = !(pins & (1 << IO_EXP_DOWN));
    bool left = !(pins & (1 << IO_EXP_LEFT));
    bool right = !(pins & (1 << IO_EXP_RIGHT));
    bool sel = !(pins & (1 << IO_EXP_SEL));
    bool esc = !(pins & (1 << IO_EXP_ESC));
    bool anyPressed = up || down || left || right || sel || esc;

    if (!up) upRepeat.wasPressed = false;
    if (!down) downRepeat.wasPressed = false;
    if (!left) leftRepeat.wasPressed = false;
    if (!right) rightRepeat.wasPressed = false;

    if (!expanderInterrupt && !LongPress && (millis() - tm < 250)) { return; }

    if (anyPressed) {
        tm = millis();

        if (!wakeUpScreen()) {
            AnyKeyPress = true;
        } else {
            return;
        }
    }

    const unsigned long now = millis();
    auto repeatPressed = [now](bool pressed, RepeatState &state) {
        if (!pressed) {
            state.wasPressed = false;
            return false;
        }

        if (!state.wasPressed) {
            state.wasPressed = true;
            state.pressedAt = now;
            state.lastSentAt = now;
            return true;
        }

        if (now - state.pressedAt >= kRepeatDelayMs && now - state.lastSentAt >= kRepeatIntervalMs) {
            state.lastSentAt = now;
            return true;
        }
        return false;
    };

    UpPress = repeatPressed(up, upRepeat);
    DownPress = repeatPressed(down, downRepeat);
    PrevPress = repeatPressed(left, leftRepeat);
    NextPress = repeatPressed(right, rightRepeat);
    SelPress = sel && !lastSel;
    EscPress = esc && !lastEsc;

    PrevPagePress = UpPress;
    NextPagePress = DownPress;

    lastSel = sel;
    lastEsc = esc;

    expanderInterrupt = false;
}
/******************************************`**************************
** Function: powerOff
**********************************************************************/
void powerOff() { hal_pmic_shutdown(); }

/*********************************************************************
** Function: checkReboot
**********************************************************************/
void checkReboot() {
    int countDown;
    /* Long press power off */
    if (ioExpander.readPin(IO_EXP_ESC) == LOW) {
        uint32_t time_count = millis();
        while (ioExpander.readPin(IO_EXP_ESC) == LOW) {
            // Display poweroff bar only if holding button
            if (millis() - time_count > 500) {
                tft.setTextSize(1);
                tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
                countDown = (millis() - time_count) / 1000 + 1;
                if (countDown < 3)
                    tft.drawCentreString("PWR OFF IN " + String(countDown) + "/2", tftWidth / 2, 12, 1);
                else {
                    tft.fillScreen(bruceConfig.bgColor);
                    while (ioExpander.readPin(IO_EXP_ESC) == LOW);
                    delay(200);
                    powerOff();
                }
                delay(10);
            }
        }

        // Clear text after releasing the button
        delay(30);
        tft.fillRect(60, 12, tftWidth - 60, tft.fontHeight(1), bruceConfig.bgColor);
    }
}
