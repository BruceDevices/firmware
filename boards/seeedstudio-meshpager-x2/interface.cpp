// SenseCAP MeshPager X2
// https://wiki.seeedstudio.com/meshpager_x2_intro/
// Wiring cross-checked against Meshtastic's seeed_mesh_pager_x2 variant.
//
// Two I2C buses:
//   GPIO17 SDA / GPIO18 SCL (Wire):  TCA6424A IO expander @0x22, YSN8900E RTC
//   GPIO47 SDA / GPIO48 SCL (Wire1): ES8311 codec @0x18, ES7243E ADC, LSM6DSO, BMM350,
//                                    SPA06 barometer -- this one is Bruce's sys_i2c
//
// The expander owns the main power latch (PWR_HOLD): it is driven high first thing,
// otherwise a battery-powered board switches off as soon as the power key is released.
//
// Buttons: D-pad + Confirm on expander P00..P04, Return on GPIO0, power key on GPIO9
// (active HIGH, hold 3 s to power off).

#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/bright/bright.h"
#include <Arduino.h>
#include <ESP_I2S.h>
#include <Wire.h>
#include <globals.h>
#include <interface.h>

#define EXP_SDA 17
#define EXP_SCL 18
#define SEN_SDA 47
#define SEN_SCL 48

#define RETURN_BTN 0
#define PWR_BTN 9  // active HIGH
#define EXP_INT 2  // TCA6424A INT, low while an input changed and wasn't read yet
#define LORA_CS 6  // LR2021, not driven by Bruce: parked HIGH

#define EXP_ADDR 0x22
#define ES8311_ADDR 0x18

// TCA6424A pins (P00..P07 = 0..7, P10..P17 = 8..15, P20..P27 = 16..23)
#define EXP_BTN_UP 0
#define EXP_BTN_DOWN 1
#define EXP_BTN_LEFT 2
#define EXP_BTN_RIGHT 3
#define EXP_BTN_OK 4
#define EXP_TP47 5          // unconnected test point: driven LOW
#define EXP_CHG_STAT 6      // charger status, HIGH = charge complete
#define EXP_SD_DET 7
#define EXP_GNSS_RTC_INT 8
#define EXP_GNSS_SLEEP_INT 9
#define EXP_IMU_INT 10
#define EXP_SEN_EN 12       // sensor + audio supply
#define EXP_SD_PWR 13
#define EXP_LCD_PWR 14      // TFT + backlight supply
#define EXP_GNSS_VRTC 15
#define EXP_GNSS_PWR 16
#define EXP_BAT_ADC_EN 17
#define EXP_PA_EN 18
#define EXP_PWR_HOLD 20
#define EXP_LCD_RST 21
#define EXP_LORA_RST 22
#define EXP_GNSS_RST 23     // active HIGH

// SDIO, mounted 1-bit
#define SD_CLK 15
#define SD_CMD 14
#define SD_D0 16

// I2S to the ES8311 (MCLK on GPIO38 is left alone: the codec clocks off SCLK)
#define I2S_BCLK 39
#define I2S_WS 40
#define I2S_DOUT 41

// AG3335 GNSS on UART: ESP RX <- module TX on GPIO44, ESP TX -> module RX on GPIO43
#define GNSS_RX 44
#define GNSS_TX 43

// =============================================
// TCA6424A
// =============================================
#define TCA_INPUT0 0x00
#define TCA_OUTPUT0 0x04
#define TCA_CONFIG0 0x0C
#define TCA_AUTO_INC 0x80

static uint8_t expOut[3] = {0x00, 0x00, 0x00};
static uint8_t expCfg[3] = {0xFF, 0xFF, 0xFF}; // 1 = input
static uint8_t expIn[3] = {0xFF, 0xFF, 0xFF};
static bool expReady = false;

static bool expWriteReg(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(EXP_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool expReadRegs(uint8_t reg, uint8_t *buf, uint8_t len) {
    Wire.beginTransmission(EXP_ADDR);
    Wire.write(reg | (len > 1 ? TCA_AUTO_INC : 0));
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)EXP_ADDR, (int)len) != len) return false;
    for (uint8_t i = 0; i < len; i++) buf[i] = Wire.read();
    return true;
}

static bool expWrite(uint8_t pin, bool level) {
    const uint8_t port = pin / 8, bit = pin % 8;
    if (level) expOut[port] |= (1U << bit);
    else expOut[port] &= ~(1U << bit);
    return expWriteReg(TCA_OUTPUT0 + port, expOut[port]);
}

// Level first, then direction, so the pin never glitches to the old output value
static bool expOutput(uint8_t pin, bool level) {
    const uint8_t port = pin / 8, bit = pin % 8;
    bool ok = expWrite(pin, level);
    expCfg[port] &= ~(1U << bit);
    return ok && expWriteReg(TCA_CONFIG0 + port, expCfg[port]);
}

static bool expInput(uint8_t pin) {
    const uint8_t port = pin / 8, bit = pin % 8;
    expCfg[port] |= (1U << bit);
    return expWriteReg(TCA_CONFIG0 + port, expCfg[port]);
}

// Reading all three input ports also clears a latched INT
static bool expReadInputs() { return expReadRegs(TCA_INPUT0, expIn, 3); }

static bool expanderBegin() {
    // Adopt the live state: the expander survives a CPU reset and is still driving the
    // power latch and the rails.
    if (!expReadRegs(TCA_OUTPUT0, expOut, 3) || !expReadRegs(TCA_CONFIG0, expCfg, 3)) return false;

    bool ok = expOutput(EXP_PWR_HOLD, HIGH);

    for (uint8_t pin : {EXP_BTN_UP, EXP_BTN_DOWN, EXP_BTN_LEFT, EXP_BTN_RIGHT, EXP_BTN_OK})
        ok &= expInput(pin);
    ok &= expOutput(EXP_TP47, LOW);
    ok &= expInput(EXP_CHG_STAT);
    ok &= expInput(EXP_SD_DET);
    ok &= expInput(EXP_IMU_INT);

    // Staggered like the Seeed BSP to limit inrush current
    ok &= expOutput(EXP_BAT_ADC_EN, HIGH);
    delay(10);
    ok &= expOutput(EXP_SEN_EN, HIGH);
    delay(10);
    ok &= expOutput(EXP_SD_PWR, HIGH);
    delay(100);
    ok &= expOutput(EXP_PA_EN, LOW); // amp only on once sound is played, see _setup_codec_speaker()
    delay(10);

    // ST7789P3 power-on and reset
    ok &= expOutput(EXP_LCD_PWR, HIGH);
    delay(20);
    ok &= expOutput(EXP_LCD_RST, LOW);
    delay(20);
    ok &= expWrite(EXP_LCD_RST, HIGH);
    delay(120);

    // LR2021 out of reset (unused by Bruce, kept idle)
    ok &= expOutput(EXP_LORA_RST, LOW);
    delay(10);
    ok &= expWrite(EXP_LORA_RST, HIGH);

    // GNSS power and reset
    ok &= expOutput(EXP_GNSS_PWR, HIGH);
    delay(10);
    ok &= expOutput(EXP_GNSS_VRTC, HIGH);
    delay(10);
    ok &= expOutput(EXP_GNSS_RST, HIGH);
    delay(10);
    ok &= expWrite(EXP_GNSS_RST, LOW);
    delay(10);
    ok &= expOutput(EXP_GNSS_SLEEP_INT, HIGH);
    delay(10);
    ok &= expOutput(EXP_GNSS_RTC_INT, LOW);

    ok &= expReadInputs();
    return ok;
}

// Data lines low before their rails go, so nothing back-powers an unpowered chip
static void parkPeripherals() {
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, LOW);
    if (!expReady) return;
    for (uint8_t pin : {EXP_LCD_RST, EXP_GNSS_SLEEP_INT, EXP_LCD_PWR, EXP_GNSS_PWR, EXP_SD_PWR, EXP_PA_EN,
                        EXP_SEN_EN, EXP_BAT_ADC_EN})
        expWrite(pin, LOW);
}

/***************************************************************************************
** Function name: _setup_gpio()
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    // Power latch first: on battery the board is only alive while the power key is held
    Wire.begin(EXP_SDA, EXP_SCL, 400000);
    expReady = expanderBegin();
    Serial.printf("[X2] TCA6424A %s\n", expReady ? "ready" : "NOT FOUND");

    gpio_hold_dis((gpio_num_t)TFT_BL); // held LOW through deep sleep by powerOff()
    pinMode(RETURN_BTN, INPUT); // external pull-up
    pinMode(PWR_BTN, INPUT);    // external pull-down
    pinMode(EXP_INT, INPUT_PULLUP);
    pinMode(LORA_CS, OUTPUT);
    digitalWrite(LORA_CS, HIGH);

    bruceConfigPins.sys_i2c = {(gpio_num_t)SEN_SDA, (gpio_num_t)SEN_SCL};
    bruceConfigPins.i2c_bus = {(gpio_num_t)SEN_SDA, (gpio_num_t)SEN_SCL}; // no external I2C port
    bruceConfigPins.gps_bus = {(gpio_num_t)GNSS_RX, (gpio_num_t)GNSS_TX}; // rx, tx
    bruceConfigPins.gpsBaudrate = 115200;                                    // AG3335 default
    // bclk, ws, dout, mclk (codec clocks off BCLK)
    bruceConfigPins.speaker_bus = {
        (gpio_num_t)I2S_BCLK, (gpio_num_t)I2S_WS, (gpio_num_t)I2S_DOUT, GPIO_NUM_NC
    };

    SD.setPins(SD_CLK, SD_CMD, SD_D0);
    Wire1.begin(SEN_SDA, SEN_SCL); // sys_i2c (Bruce's default sys bus is Wire1)
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Description:   backlight PWM once the display is up
***************************************************************************************/
void _post_setup_gpio() {
    hal_bright_attach(TFT_BL);
    hal_bright_set(TFT_BL, 100);
}

/*********************************************************************
** Function: _setBrightness
** Backlight PWM on GPIO46 (brightval 0-100)
**********************************************************************/
void _setBrightness(uint8_t brightval) { hal_bright_set(TFT_BL, brightval); }

/*********************************************************************
** Function: InputHandler
** D-pad + Confirm on the expander, Return on GPIO0
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = 0;

    // Only touch the expander when it flags an input change
    if (expReady && digitalRead(EXP_INT) == LOW) expReadInputs();

    if (millis() - tm < 200 && !LongPress) return;

    const uint8_t keys = expReady ? (uint8_t)~expIn[0] : 0; // active LOW
    bool up = keys & (1U << EXP_BTN_UP);
    bool down = keys & (1U << EXP_BTN_DOWN);
    bool prev = keys & (1U << EXP_BTN_LEFT);
    bool next = keys & (1U << EXP_BTN_RIGHT);
    bool sel = keys & (1U << EXP_BTN_OK);
    bool esc = digitalRead(RETURN_BTN) == LOW;

    if (!(prev || next || up || down || sel || esc)) return;
    tm = millis();
    if (wakeUpScreen()) return;
    AnyKeyPress = true;

    if (esc) {
        EscPress = true;
        return;
    }
    if (prev) PrevPress = true;
    if (next) NextPress = true;
    if (up) {
        UpPress = true;
        PrevPagePress = true;
    }
    if (down) {
        DownPress = true;
        NextPagePress = true;
    }
    if (sel) SelPress = true;
}

/***************************************************************************************
** Function name: isCharging()
** Description:   charger STAT on expander P06: LOW while charging, HIGH when full or idle
***************************************************************************************/
bool isCharging() {
    if (!expReady) return false;
    return !(expIn[0] & (1U << EXP_CHG_STAT));
}

/*********************************************************************
** Function: powerOff
** Releases the power latch; with USB holding the rails up, deep sleep until the
** power key is pressed again.
**********************************************************************/
void powerOff() {
    inputLock();
    parkPeripherals();
    if (expReady) expWrite(EXP_PWR_HOLD, LOW);
    inputUnlock();
    delay(100); // on battery the board dies here

    gpio_hold_en((gpio_num_t)TFT_BL);
    gpio_deep_sleep_hold_en();
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PWR_BTN, HIGH);
    esp_deep_sleep_start();
}

/*********************************************************************
** Function: checkReboot
** Hold the power key for 3 s to power off
**********************************************************************/
void checkReboot() {
    // Ignore the press that switched the board on until the key has been released once
    static bool armed = false;
    if (digitalRead(PWR_BTN) == LOW) {
        armed = true;
        return;
    }
    if (!armed) return;

    uint32_t start = millis();
    while (digitalRead(PWR_BTN) == HIGH) {
        if (millis() - start > 500) {
            int countDown = (millis() - start) / 1000 + 1;
            tft.setTextSize(1);
            tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
            if (countDown <= 3) {
                tft.drawCentreString("PWR OFF IN " + String(countDown) + "/3", tftWidth / 2, 12, 1);
            } else {
                tft.fillScreen(bruceConfig.bgColor);
                while (digitalRead(PWR_BTN) == HIGH) delay(10); // a held key would wake it at once
                delay(200);
                powerOff();
            }
        }
        delay(10);
    }
    if (millis() - start > 500) tft.fillRect(0, 12, tftWidth, tft.fontHeight(1), bruceConfig.bgColor);
}

// =============================================
// ES8311 codec (I2C register writes on Wire1)
// =============================================
static bool ampOn = false;

static bool es8311Write(uint8_t reg, uint8_t val) {
    Wire1.beginTransmission(ES8311_ADDR);
    Wire1.write(reg);
    Wire1.write(val);
    return Wire1.endTransmission() == 0;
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
    bool ok = es8311InitDac();
    i2s.end();
    if (!clocks) Serial.println("[X2] ES8311: no I2S clock during init");
    return ok;
}

/*********************************************************************
** Function: _setup_codec_speaker
** location: modules/others/audio.cpp
** ES8311 up / muted. The NS4150B takes ~600 ms to start from cold, so it is switched
** on with the first sound and then stays on; between sounds only the DAC is muted.
**********************************************************************/
void _setup_codec_speaker(bool enable) {
    if (enable) {
        if (!es8311InitClocked()) Serial.println("[X2] ES8311 not found");
        if (!ampOn && expReady) {
            inputLock();
            ampOn = expWrite(EXP_PA_EN, HIGH);
            inputUnlock();
            delay(600);
        }
        return;
    }
    es8311Write(0x32, 0x00); // mute the DAC between sounds
}
