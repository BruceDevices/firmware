// Seeed Studio Wio Tracker L2 / L2 Pro
// https://wiki.seeedstudio.com/meshtastic_wio_tracker_l2_intro/
// Wiring cross-checked against Meshtastic's seeed_wio_tracker_L2 variant.
//
// System I2C (GPIO47 SDA / GPIO48 SCL, Wire) carries:
//   PCA9535 IO expander @0x21  every rail and reset line, plus the WAKE button
//   GT911 touch         @0x5D
//   LP5814 LED driver   @0x2C  display backlight
//   ES8311 codec        @0x18
//   ADS1115 ADC         @0x48  battery voltage on AIN0 through a 1:2 divider
//
// Buttons: BOOT (GPIO0) = Esc, WAKE (expander P00, change IRQ on GPIO45) = Sel.

#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/device.h"
#include "hal/inputs/touch.h"
#include <Arduino.h>
#include <ESP_I2S.h>
#include <io_expander/PCA9555.h> // ./lib/HAL
#include <Wire.h>
#include <globals.h>
#include <interface.h>

#define SYS_SDA 47
#define SYS_SCL 48
#define SYS_I2C_FREQ 100000U // Meshtastic pins this bus to 100 kHz for the expander/ADC/codec

#define BOOT_BTN 0
#define EXP_INT 45 // PCA9535 INT, low while an input changed and the port wasn't read yet

#define TOUCH_ADDR 0x5D
#define LP5814_ADDR 0x2C
#define ES8311_ADDR 0x18
#define ADS1115_ADDR 0x48
#define EXP_ADDR 0x21

// PCA9535 pins (P00..P07 = 0..7, P10..P17 = 8..15)
#define EXP_WAKE_BTN 0  // input, LOW = pressed
#define EXP_I2C_INT 1   // input
#define EXP_SD_DET 2    // input
#define EXP_TP_INT 3    // held LOW: selects GT911 address 0x5D at reset
#define EXP_LCD_CS 4
#define EXP_LCD_PWR 5
#define EXP_LCD_RST 6
#define EXP_GROVE_PWR 7
#define EXP_TP_RST 8
#define EXP_GNSS_RST 9  // active HIGH
#define EXP_USER_LED 10
#define EXP_OTG_EN 11
#define EXP_PA_EN 12
#define EXP_GNSS_PWR 13
#define EXP_SD_PWR 14
#define EXP_BAT_ADC_EN 15

// SDIO, mounted 1-bit
#define SD_CLK 2
#define SD_CMD 3
#define SD_D0 1

// I2S to the ES8311 (MCLK on GPIO10 is left alone: the codec clocks off SCLK)
#define I2S_BCLK 11
#define I2S_WS 12
#define I2S_DOUT 16

// GNSS L76K on UART: ESP RX <- module TX on GPIO18, ESP TX -> module RX on GPIO17
#define GNSS_RX 18
#define GNSS_TX 17

// Grove port
#define GROVE_D1 14
#define GROVE_D2 13

// LoRa SX1262
#define LORA_SCK 4
#define LORA_MISO 5
#define LORA_MOSI 6
#define LORA_CS 21
#define LORA_RST 7
#define LORA_DIO1 9

static PCA9555 expander;
static bool expReady = false;
static bool wakeBtnDown = false;

// =============================================
// PCA9535 power / reset sequencing (same order as the Meshtastic variant)
// =============================================
static void expOutput(uint8_t pin, bool level) {
    expander.pinMode(pin, OUTPUT);
    expander.digitalWrite(pin, level);
}

static bool expanderBegin() {
    if (!expander.begin(EXP_ADDR, &Wire)) return false;

    expander.pinMode(EXP_WAKE_BTN, INPUT);
    expander.pinMode(EXP_I2C_INT, INPUT);
    expander.pinMode(EXP_SD_DET, INPUT);

    expOutput(EXP_OTG_EN, LOW);
    expOutput(EXP_PA_EN, LOW); // amp only on while sound plays, see _setup_codec_speaker()
    expOutput(EXP_GNSS_PWR, HIGH);
    expOutput(EXP_SD_PWR, HIGH);
    expOutput(EXP_BAT_ADC_EN, HIGH);
    // GNSS reset is active HIGH and the expander powers up with its outputs HIGH, so the
    // module is held in reset here; release it so it starts running.
    expOutput(EXP_GNSS_RST, HIGH);
    delay(10);
    expander.digitalWrite(EXP_GNSS_RST, LOW);
    expOutput(EXP_USER_LED, LOW);
    expOutput(EXP_GROVE_PWR, HIGH);

    expOutput(EXP_LCD_PWR, HIGH);
    delay(50);
    expOutput(EXP_LCD_RST, HIGH);
    delay(5);
    expander.digitalWrite(EXP_LCD_RST, LOW);
    delay(10);
    expander.digitalWrite(EXP_LCD_RST, HIGH);
    delay(120);
    expOutput(EXP_LCD_CS, HIGH);

    // GT911 reset with INT held LOW -> I2C address 0x5D
    expOutput(EXP_TP_RST, LOW);
    expOutput(EXP_TP_INT, LOW);
    delay(10);
    expander.digitalWrite(EXP_TP_RST, HIGH);
    delay(60);

    // Reading the input port clears a latched INT
    wakeBtnDown = !expander.digitalRead(EXP_WAKE_BTN);
    return true;
}

// =============================================
// LP5814 backlight
// =============================================
static bool lp5814Ready = false;

static bool lp5814Write(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(LP5814_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static void lp5814SetPwm(uint8_t pwm) {
    for (uint8_t i = 0; i < 4; i++) lp5814Write(0x18 + i, pwm); // LED0..3 PWM
}

static bool lp5814Begin() {
    bool ok = lp5814Write(0x00, 0x01);              // chip enable
    ok = ok && lp5814Write(0x01, 0x01);             // 51 mA max current
    ok = ok && lp5814Write(0x02, 0x00);             // outputs off while configuring
    ok = ok && lp5814Write(0x04, 0x4E);             // dim mode
    ok = ok && lp5814Write(0x05, 0xF0);             // engine mode
    for (uint8_t i = 0; i < 4; i++) ok = ok && lp5814Write(0x14 + i, 200); // LED0..3 DC current
    ok = ok && lp5814Write(0x02, 0x0F);             // enable all 4 channels
    ok = ok && lp5814Write(0x0F, 0x55);             // latch (LP5814 requires 0x55)
    delay(5);
    // Stay dark until the core sets the brightness after the first frame is drawn
    lp5814SetPwm(0);
    return ok;
}

// =============================================
// Touch (GT911, reset already done by expanderBegin())
// =============================================
static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.i2c_bus = &Wire;
    // Raw points are in the 240x320 portrait frame, turned 180 degrees from the panel's
    // rotation 0 (LovyanGFX config of the Meshtastic port: touch offset_rotation 2).
    // rotation:              0      1      2      3
    const bool swapXY[4] = {false, true, false, true};
    const bool mirrorX[4] = {true, true, false, false};
    const bool mirrorY[4] = {true, false, false, true};
    for (int i = 0; i < 4; i++) {
        cfg.SwapXY[i] = swapXY[i];
        cfg.MirrorX[i] = mirrorX[i];
        cfg.MirrorY[i] = mirrorY[i];
    }
    return cfg;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    bruceConfigPins.sys_i2c = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL};
    bruceConfigPins.i2c_bus = {(gpio_num_t)GROVE_D2, (gpio_num_t)GROVE_D1}; // sda, scl
    bruceConfigPins.uart_bus = {(gpio_num_t)GROVE_D2, (gpio_num_t)GROVE_D1}; // rx, tx
    bruceConfigPins.gps_bus = {(gpio_num_t)GNSS_RX, (gpio_num_t)GNSS_TX};    // rx, tx
    bruceConfigPins.gpsBaudrate = 9600;                                         // L76K default
    bruceConfigPins.irTx = GROVE_D1;
    bruceConfigPins.irRx = GROVE_D2;
    bruceConfigPins.rfTx = GROVE_D1;
    bruceConfigPins.rfRx = GROVE_D2;
#if !defined(LITE_VERSION)
    bruceConfigPins.LoRa_bus = {
        (gpio_num_t)LORA_SCK,
        (gpio_num_t)LORA_MISO,
        (gpio_num_t)LORA_MOSI,
        (gpio_num_t)LORA_CS,
        (gpio_num_t)LORA_RST,
        (gpio_num_t)LORA_DIO1
    }; // sck, miso, mosi, cs, rst, dio1
#endif
    // bclk, ws, dout, mclk (codec clocks off BCLK)
    bruceConfigPins.speaker_bus = {
        (gpio_num_t)I2S_BCLK, (gpio_num_t)I2S_WS, (gpio_num_t)I2S_DOUT, GPIO_NUM_NC
    };

    pinMode(LORA_CS, OUTPUT);
    digitalWrite(LORA_CS, HIGH);
    pinMode(BOOT_BTN, INPUT_PULLUP);
    pinMode(EXP_INT, INPUT_PULLUP);

    SD.setPins(SD_CLK, SD_CMD, SD_D0);

    // Panel power and reset live on the expander, so this must run before tft.begin()
    Wire.begin(SYS_SDA, SYS_SCL, SYS_I2C_FREQ);
    setSysI2CBus(&Wire);
    expReady = expanderBegin();
    Serial.printf("[L2] PCA9535 %s\n", expReady ? "ready" : "NOT FOUND");
    lp5814Ready = lp5814Begin();
    Serial.printf("[L2] LP5814 %s\n", lp5814Ready ? "ready" : "NOT FOUND");

    if (!hal_touch_init(touchCfg(), TOUCH_ADDR)) Serial.println("[L2] GT911 not started");
}

/*********************************************************************
** Function: _setBrightness
** Backlight through the LP5814 PWM registers (brightval 0-100)
**********************************************************************/
void _setBrightness(uint8_t brightval) {
    if (!lp5814Ready) return;
    uint8_t pwm = brightval == 0 ? 0 : 1 + round((254 * brightval) / 100.0);
    inputLock(); // the input task polls touch and the expander on the same bus
    lp5814SetPwm(pwm);
    inputUnlock();
}

/*********************************************************************
** Function: InputHandler
** Touch + BOOT (Esc) + WAKE (Sel)
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = 0;
    static bool bootWasDown = false;
    static bool wakeWasDown = false;

    // Only touch the expander when it flags an input change
    if (expReady && digitalRead(EXP_INT) == LOW) wakeBtnDown = !expander.digitalRead(EXP_WAKE_BTN);

    if (millis() - tm < 200 && !LongPress) return;

    bool bootDown = digitalRead(BOOT_BTN) == LOW;
    if (bootDown && !bootWasDown) {
        bootWasDown = true;
        tm = millis();
        if (!wakeUpScreen()) {
            AnyKeyPress = true;
            EscPress = true;
        }
        return;
    }
    bootWasDown = bootDown;

    if (wakeBtnDown && !wakeWasDown) {
        wakeWasDown = true;
        tm = millis();
        if (!wakeUpScreen()) {
            AnyKeyPress = true;
            SelPress = true;
        }
        return;
    }
    wakeWasDown = wakeBtnDown;

    BruceTouchPoint t;
    if (hal_touch_read(touchCfg(), t)) {
        tm = millis();
        hal_touch_apply(t);
    }
}

// =============================================
// Battery: ADS1115 AIN0, 1:2 divider
// =============================================
static int adsReadBatteryMv() {
    // Single-shot, AIN0 vs GND, +-4.096 V, 860 SPS, comparator off
    Wire.beginTransmission(ADS1115_ADDR);
    Wire.write(0x01);
    Wire.write(0xC3);
    Wire.write(0xE3);
    if (Wire.endTransmission() != 0) return -1;
    delay(2);
    Wire.beginTransmission(ADS1115_ADDR);
    Wire.write(0x00);
    if (Wire.endTransmission(false) != 0) return -1;
    if (Wire.requestFrom((int)ADS1115_ADDR, 2) != 2) return -1;
    int16_t raw = (int16_t)((Wire.read() << 8) | Wire.read());
    if (raw < 0) raw = 0;
    return (int)(raw * 0.125f * 2.0f); // 125 uV/LSB, times the divider
}

/***************************************************************************************
** Function name: getBattery()
** Description:   Delivers the battery value from 0-100
***************************************************************************************/
int getBattery() {
    // Open-circuit voltage curve of the 3000 mAh cell, 100% .. 0% in 10% steps (Meshtastic)
    static const int ocv[11] = {4180, 4040, 3864, 3800, 3745, 3710, 3687, 3663, 3623, 3482, 3300};
    static int cached = 0;
    static unsigned long last = 0;
    if (last != 0 && millis() - last < 5000) return cached;
    last = millis();

    inputLock();
    int mv = adsReadBatteryMv();
    inputUnlock();
    if (mv < 0) return cached;

    int percent = 0;
    if (mv >= ocv[0]) percent = 100;
    else if (mv > ocv[10]) {
        for (int i = 1; i <= 10; i++) {
            if (mv >= ocv[i]) {
                percent = (10 - i) * 10 + (mv - ocv[i]) * 10 / (ocv[i - 1] - ocv[i]);
                break;
            }
        }
    }
    cached = percent;
    return cached;
}

/*********************************************************************
** Function: powerOff
** Rails off, deep sleep, BOOT (GPIO0) wakes the board
**********************************************************************/
void powerOff() {
    inputLock();
    if (lp5814Ready) {
        lp5814SetPwm(0);
        lp5814Write(0x02, 0x00); // all channels off
        lp5814Write(0x0F, 0x55); // latch
        lp5814Write(0x00, 0x00); // standby
    }
    if (expReady) {
        // Port 1 (GNSS, SD, PA) first, port 0 (LCD/touch) last: once the LCD rail drops,
        // the unpowered touch controller clamps SDA/SCL. Register 0x03 then wraps to 0x02.
        Wire.beginTransmission(EXP_ADDR);
        Wire.write(0x03);
        Wire.write(0x00);
        Wire.write(0x00);
        Wire.endTransmission();
    }
    inputUnlock();
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BOOT_BTN, LOW);
    esp_deep_sleep_start();
}

// =============================================
// ES8311 codec (I2C register writes)
// =============================================
static bool es8311Write(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(ES8311_ADDR);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

// Slave on the bus, 16-bit I2S, clocked from SCLK: Bruce sends 16-bit stereo, so BCLK is
// 32 x fs and the 8x pre-multiplier gives the internal 256 x fs at every sample rate.
static bool es8311InitDac() {
    if (!es8311Write(0x00, 0x1F)) return false; // reset everything
    delay(20);
    es8311Write(0x00, 0x00);
    es8311Write(0x00, 0x80);        // power on, serial port slave
    es8311Write(0x01, 0x3F | 0x80); // clock from SCLK, every clock on
    es8311Write(0x02, 3 << 3);      // pre-divider 1, multiplier 8x
    es8311Write(0x03, 0x10);        // single speed, ADC OSR
    es8311Write(0x04, 0x10);        // DAC OSR
    es8311Write(0x05, 0x00);        // ADC and DAC dividers 1
    es8311Write(0x06, 0x03);        // BCLK not inverted
    es8311Write(0x07, 0x00);        // LRCK divider high
    es8311Write(0x08, 0xFF);        // LRCK divider low
    es8311Write(0x09, 0x0C);        // SDP in: 16-bit I2S
    es8311Write(0x0A, 0x0C);        // SDP out: 16-bit I2S
    es8311Write(0x0D, 0x01);        // analog circuitry up
    es8311Write(0x0E, 0x02);        // PGA and ADC modulator
    es8311Write(0x12, 0x00);        // DAC up
    es8311Write(0x13, 0x10);        // output to the HP drive (the amp's input)
    es8311Write(0x1C, 0x6A);        // ADC equalizer bypass, DC offset cancel
    es8311Write(0x37, 0x08);        // DAC equalizer bypass
    return es8311Write(0x32, 0xBF); // DAC volume 0 dB, Bruce scales the samples on top
}

// The codec derives its clock from SCLK, so BCLK must run while it powers up. Bruce calls
// this hook before its own I2S channel exists, so run a short-lived master and release it.
static bool es8311InitClocked() {
    I2SClass i2s;
    i2s.setPins(I2S_BCLK, I2S_WS, I2S_DOUT, -1);
    bool clocks = i2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    delay(5);
    inputLock();
    bool ok = es8311InitDac();
    inputUnlock();
    i2s.end();
    if (!clocks) Serial.println("[L2] ES8311: no I2S clock during init");
    return ok;
}

/*********************************************************************
** Function: _setup_codec_speaker
** location: modules/others/audio.cpp
** ES8311 up/down plus the speaker amp enable on the expander
**********************************************************************/
void _setup_codec_speaker(bool enable) {
    if (enable) {
        if (!es8311InitClocked()) Serial.println("[L2] ES8311 not found");
        if (expReady) {
            inputLock();
            expander.digitalWrite(EXP_PA_EN, HIGH);
            inputUnlock();
            delay(250); // amp settle time used by the Meshtastic port
        }
        return;
    }
    inputLock();
    if (expReady) expander.digitalWrite(EXP_PA_EN, LOW);
    es8311Write(0x32, 0x00); // mute the DAC between sounds
    inputUnlock();
}
