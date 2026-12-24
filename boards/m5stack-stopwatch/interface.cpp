// M5Stack StopWatch (SKU C152) -- https://docs.m5stack.com/en/core/StopWatch
//
// ESP32-S3R8 (16 MB flash, 8 MB OPI PSRAM), 1.75" round 466x466 CO5300 AMOLED
// over QSPI, CST820B (0x15) or CST9217 (0x5A) capacitive touch, ES8311 codec
// (0x18) + MEMS mic + AW8737A speaker amp, vibration motor, BMI270 IMU (0x68),
// RX8130CE RTC (0x32), 2 rim buttons (KEYA yellow G2, KEYB blue G1).
//
// Power rails and resets live behind two controllers on the internal I2C bus
// (G47 SDA / G48 SCL, Wire1 @ 100 kHz):
//   M5PM1  (0x6E): DCDC/LDO rails, Port A 5V boost, battery voltage, CHG_STAT
//                  (PMG2, active LOW), CHG_PROG (PMG3, LOW = 425 mA), shutdown
//   M5IOE1 (0x4F): PYG1 MUX_CTR (left untouched), PYG3 AU_EN (audio rail),
//                  PYG4 TP_RST, PYG5 OLED_RST, PYG8 L3B_EN (AMOLED rail),
//                  PYG9 MT_PWM (vibration motor), PYG10 SPK_EN (AW8737A amp)
//
// Round display handling:
//   Bruce draws into a 320x320 Arduino_Canvas centered inside the 466x466 round
//   glass (inset 74 px from the 468x468 active window; CO5300 offset 80, 74).
//   _pre_storage_gpio() wipes the full 480x480 GRAM to pure black once so the
//   outer ring stays dark (AMOLED pixels off), and a dirty-checked background
//   task pushes the canvas to the CO5300 over QSPI only when pixels change.

#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "core/utils.h"
#include "hal/device.h"
#include "hal/inputs/buttons.h"
#include "hal/inputs/touch.h"
#include <M5IOE1.h>
#include <M5PM1.h>
#include <Wire.h>
#include <globals.h>
#include <interface.h>

// Rim buttons (active LOW, external pull-ups)
#define BTN_KEYA_PIN 2 // Yellow, upper-left  -> Prev (click) / Esc (double-click or hold)
#define BTN_KEYB_PIN 1 // Blue,   upper-right -> Next (click) / Sel (double-click or hold)

// Internal I2C bus (shared by PM1, IOE1, touch, ES8311, BMI270, RX8130CE)
#define SYS_SDA 47
#define SYS_SCL 48
#define IOE1_ADDR 0x4F
#define IMU_ADDR 0x68

// Display tearing-effect line and touch interrupt
#define OLED_TE_PIN 38
#define TOUCH_IRQ_PIN 13
#define TOUCH_ADDR_CST820 0x15
#define TOUCH_ADDR_CST9217 0x5A

// Physical round display geometry (468x468 active area centered over 466 px glass)
// and centered 320x320 inscribed safe-square viewport.
static constexpr int16_t kPanelPhysSize = 468;
static constexpr int16_t kViewportInset = (kPanelPhysSize - TFT_WIDTH) / 2; // 74 px

// M5IOE1 pins (PYGn in M5Stack StopWatch docs)
#define IOE_AUDIO_EN M5IOE1_PIN_3 // PYB_AU_EN    (ES8311 + MEMS mic power)
#define IOE_TP_RST M5IOE1_PIN_4   // PYB_TP_RST   (CST820B / CST9217 reset)
#define IOE_OLED_RST M5IOE1_PIN_5 // PYB_OLED_RST (CO5300 reset)
#define IOE_OLED_PWR M5IOE1_PIN_8 // PYB_L3B_EN   (3V3_L3B AMOLED panel power)
#define IOE_MOTOR M5IOE1_PIN_9    // PYB_MT_PWM   (vibration motor)
#define IOE_SPK_EN M5IOE1_PIN_10  // PYB_SPK_EN   (AW8737A speaker amp enable)

// M5PM1 GPIO pins (PMGn in M5Stack StopWatch docs)
#define PM1_CHG_STAT M5PM1_GPIO_NUM_2 // Charging status (LOW = charging)
#define PM1_CHG_PROG M5PM1_GPIO_NUM_3 // Charge current (LOW = 425 mA, INPUT = 185 mA)

static M5PM1 pm1;
static M5IOE1 ioe1;
static bool pm1Ready = false;
static bool ioe1Ready = false;
static bool touchReady = false;
static uint8_t detectedTouchAddr = TOUCH_ADDR_CST820;
static int8_t detectedTouchModel = 1; // 1 = TouchDrv_CST8XX, 2 = TouchDrv_CST92XX

static SemaphoreHandle_t sysI2cLock = nullptr;
static SemaphoreHandle_t panelBusLock = nullptr;
static TaskHandle_t canvasRefreshTask = nullptr;
static TimerHandle_t hapticOffTimer = nullptr;
static TimerHandle_t speakerOffTimer = nullptr;

static bool lockSysI2c(TickType_t wait = portMAX_DELAY) {
    return !sysI2cLock || xSemaphoreTake(sysI2cLock, wait) == pdTRUE;
}

static void unlockSysI2c() {
    if (sysI2cLock) xSemaphoreGive(sysI2cLock);
}

static void ioe1SetupOutput(m5ioe1_pin_t pin, uint8_t level) {
    ioe1.pinMode(pin, OUTPUT);
    ioe1.setDriveMode(pin, M5IOE1_DRIVE_PUSHPULL);
    ioe1.digitalWrite(pin, level);
}

static bool probeI2cAddr(TwoWire &wire, uint8_t addr) {
    wire.beginTransmission(addr);
    return wire.endTransmission() == 0;
}

// Put the onboard BMI270 (always-on 3V3_L1 rail) back into its power-on suspended
// state if M5's factory firmware left its sensors running across a reflash.
static void suspendUnusedImu() {
    if (!probeI2cAddr(Wire1, IMU_ADDR)) return;
    Wire1.beginTransmission(IMU_ADDR);
    Wire1.write(0x00); // CHIP_ID
    if (Wire1.endTransmission(false) != 0) return;
    if (Wire1.requestFrom((int)IMU_ADDR, 1) != 1 || Wire1.read() != 0x24) return;
    Wire1.beginTransmission(IMU_ADDR);
    Wire1.write(0x7E); // CMD
    Wire1.write(0xB6); // SOFTRESET
    Wire1.endTransmission();
}

static void touchResetCb(bool level) {
    if (ioe1Ready) ioe1.digitalWrite(IOE_TP_RST, level ? HIGH : LOW);
}

static DeviceTouch touchCfg() {
    DeviceTouch cfg;
    cfg.pin_sda = -1; // Wire1 already begun in _setup_gpio()
    cfg.pin_scl = -1;
    cfg.pin_rst = -1; // Reset driven via M5IOE1 through reset_cb
    cfg.pin_irq = TOUCH_IRQ_PIN;
    cfg.i2c_bus = &Wire1;
    cfg.reset_cb = touchResetCb;
    cfg.cst8xx_model = detectedTouchModel;
    return cfg;
}

// Clear the entire 480x480 CO5300 GRAM to black once at boot before the first
// 320x320 canvas flush so the circular bezel area outside our safe square has
// no random SRAM snow (on AMOLED, black pixels are physically off).
static void clearFullPanelBlack() {
    auto *bus = tft.dataBus();
    if (!bus) return;
    if (panelBusLock) xSemaphoreTake(panelBusLock, portMAX_DELAY);
    bus->beginWrite();
    bus->writeC8D16D16(CO5300_W_CASET, 0, CO5300_TFTWIDTH - 1);
    bus->writeC8D16D16(CO5300_W_PASET, 0, CO5300_TFTHEIGHT - 1);
    bus->writeCommand(CO5300_W_RAMWR);
    bus->writeRepeat(0x0000, static_cast<uint32_t>(CO5300_TFTWIDTH) * CO5300_TFTHEIGHT);
    // Restore the CO5300 address window to match Arduino_CO5300's cached
    // _currentX/_currentY/_currentW/_currentH (set to 0,0,TFT_WIDTH,TFT_HEIGHT by begin()).
    bus->writeC8D16D16(CO5300_W_CASET, TFT_COL_OFS1, TFT_COL_OFS1 + TFT_WIDTH - 1);
    bus->writeC8D16D16(CO5300_W_PASET, TFT_ROW_OFS1, TFT_ROW_OFS1 + TFT_HEIGHT - 1);
    bus->endWrite();
    if (panelBusLock) xSemaphoreGive(panelBusLock);
}

// 64-bit FNV-1a over the 320x320 RGB565 canvas (51,200 32-bit words in OPI PSRAM,
// ~2-3 ms) so idle screens emit zero QSPI traffic while UI updates flush at ~30 FPS.
static uint64_t hashCanvasFramebuffer(const uint16_t *fb, size_t pixels) {
    const uint32_t *words = reinterpret_cast<const uint32_t *>(fb);
    const size_t count = pixels >> 1;
    uint32_t h1 = 2166136261u;
    uint32_t h2 = 0x9E3779B9u;
    for (size_t i = 0; i < count; i++) {
        uint32_t w = words[i];
        h1 = (h1 ^ w) * 16777619u;
        h2 = (h2 ^ (w + (uint32_t)i)) * 2246822519u;
    }
    return (static_cast<uint64_t>(h1) << 32) | h2;
}

static void canvasRefreshLoop(void *) {
    auto *canvas = static_cast<Arduino_Canvas *>(tft.native());
    uint64_t lastHash = 0;
    bool haveHash = false;
    bool wasDark = false;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(33));

        if (isSleeping || isScreenOff) {
            wasDark = true;
            continue;
        }
        if (!canvas) {
            canvas = static_cast<Arduino_Canvas *>(tft.native());
            if (!canvas) continue;
        }

        uint16_t *fb = canvas->getFramebuffer();
        if (!fb) continue;

        const uint64_t hash = hashCanvasFramebuffer(fb, static_cast<size_t>(TFT_WIDTH) * TFT_HEIGHT);
        if (!haveHash || wasDark || hash != lastHash) {
            if (!panelBusLock || xSemaphoreTake(panelBusLock, pdMS_TO_TICKS(100)) == pdTRUE) {
                tft.display();
                if (panelBusLock) xSemaphoreGive(panelBusLock);
                lastHash = hash;
                haveHash = true;
                wasDark = false;
            }
        }
    }
}

static void startCanvasRefreshTask() {
    if (canvasRefreshTask) return;
    xTaskCreate(canvasRefreshLoop, "CanvasFlush", 4096, nullptr, 1, &canvasRefreshTask);
}

static void hapticOffCb(TimerHandle_t timer) {
    if (!ioe1Ready) return;
    if (lockSysI2c(0)) {
        ioe1.digitalWrite(IOE_MOTOR, LOW);
        unlockSysI2c();
    } else {
        xTimerChangePeriod(timer, pdMS_TO_TICKS(10), 0);
    }
}

static void triggerHaptic(uint16_t ms = 20) {
    if (!ioe1Ready) return;
    if (!hapticOffTimer) {
        hapticOffTimer = xTimerCreate("HapticOff", pdMS_TO_TICKS(ms), pdFALSE, nullptr, hapticOffCb);
        if (!hapticOffTimer) return;
    }
    if (lockSysI2c(pdMS_TO_TICKS(15))) {
        ioe1.digitalWrite(IOE_MOTOR, HIGH);
        unlockSysI2c();
        if (xTimerChangePeriod(hapticOffTimer, pdMS_TO_TICKS(ms), 0) != pdPASS) {
            if (lockSysI2c(pdMS_TO_TICKS(50))) {
                ioe1.digitalWrite(IOE_MOTOR, LOW);
                unlockSysI2c();
            }
        }
    }
}

// Map a raw physical glass touch point (0..467, unrotated) into our centered
// 320x320 viewport at the active Bruce rotation (0..3). Touches on the outer
// circular bezel clamp cleanly onto the nearest viewport edge so bottom footer
// buttons (PREV / SEL / NEXT) and top close 'X' stay easy to hit with a thumb.
static BruceTouchPoint mapRoundTouch(const BruceTouchPoint &raw) {
    int16_t px = constrain(raw.x, 0, kPanelPhysSize - 1);
    int16_t py = constrain(raw.y, 0, kPanelPhysSize - 1);

    int16_t vx = constrain(px - kViewportInset, 0, TFT_WIDTH - 1);
    int16_t vy = constrain(py - kViewportInset, 0, TFT_HEIGHT - 1);

    BruceTouchPoint out;
    out.pressed = true;
    switch (bruceConfigPins.rotation & 0x03) {
        case 1:
            out.x = vy;
            out.y = (TFT_WIDTH - 1) - vx;
            break;
        case 2:
            out.x = (TFT_WIDTH - 1) - vx;
            out.y = (TFT_HEIGHT - 1) - vy;
            break;
        case 3:
            out.x = (TFT_HEIGHT - 1) - vy;
            out.y = vx;
            break;
        default: // 0
            out.x = vx;
            out.y = vy;
            break;
    }
    return out;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    if (!sysI2cLock) sysI2cLock = xSemaphoreCreateMutex();
    if (!panelBusLock) panelBusLock = xSemaphoreCreateMutex();

    // Release holds a previous deep sleep may have left on board pins.
    const int8_t holdPins[] = {
        SYS_SDA, SYS_SCL, TOUCH_IRQ_PIN, TFT_CS, TFT_SCLK, TFT_D0, TFT_D1, TFT_D2, TFT_D3, BTN_KEYA_PIN, BTN_KEYB_PIN
    };
    for (int8_t pin : holdPins) { gpio_hold_dis(static_cast<gpio_num_t>(pin)); }
    gpio_deep_sleep_hold_dis();

    // Park display CS HIGH and configure TE input before QSPI init.
    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);
    pinMode(OLED_TE_PIN, INPUT_PULLUP);

    // -- bruceConfigPins defaults (overridable via Config > Set Device pins) --
    bruceConfigPins.sys_i2c = {(gpio_num_t)SYS_SDA, (gpio_num_t)SYS_SCL};
    bruceConfigPins.i2c_bus = {(gpio_num_t)10, (gpio_num_t)11}; // Port A HY2.0-4P: SDA=G10 (Y), SCL=G11 (W)
    // ES8311 audio codec: BCLK=17, WS/LRCK=15, DOUT=21 (DSDIN), MCLK=18, DIN=16 (ASDOUT)
    bruceConfigPins.speaker_bus = {(gpio_num_t)17, (gpio_num_t)15, (gpio_num_t)21, (gpio_num_t)18};
    bruceConfigPins.mic_bus = {(gpio_num_t)17, (gpio_num_t)16, (gpio_num_t)15, MIC_TYPE_I2S_MSB};
    // Rear expansion bus MUX defaults to UART0 (G44 RX / G43 TX); Grove Port A for GPS/CH9329/IR/RF
    bruceConfigPins.uart_bus = {(gpio_num_t)44, (gpio_num_t)43};
    bruceConfigPins.gps_bus = {(gpio_num_t)11, (gpio_num_t)10};
    bruceConfigPins.badusb_bus = {(gpio_num_t)11, (gpio_num_t)10};
    bruceConfigPins.irTx = 10;
    bruceConfigPins.irRx = 11;
    bruceConfigPins.rfTx = 10;
    bruceConfigPins.rfRx = 11;
    // Generic external SPI on rear 2.54 mm header (G3..G6); no onboard SD/RF/NFC/LoRa/W5500
    bruceConfigPins.outer_bus = {(gpio_num_t)3, (gpio_num_t)4, (gpio_num_t)5, (gpio_num_t)6};
    bruceConfigPins.SDCARD_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    bruceConfigPins.CC1101_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.NRF24_bus = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    bruceConfigPins.PN532_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.ST25R_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
#if !defined(LITE_VERSION)
    bruceConfigPins.W5500_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
    bruceConfigPins.LoRa_bus = {
        GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC
    };
#endif

    // AMOLED default brightness (~70% is bright indoors and gentler on the 450 mAh cell;
    // any value saved in /bruce.conf still wins).
    bruceConfig.bright = 70;

    Wire1.begin(SYS_SDA, SYS_SCL, 100000);
    setSysI2CBus(&Wire1);

    // ---- M5PM1 power manager (0x6E) ----
    pm1Ready = pm1.begin(&Wire1, M5PM1_DEFAULT_ADDR, SYS_SDA, SYS_SCL) == M5PM1_OK;
    if (pm1Ready) {
        pm1.setI2cSleepTime(0); // prevent PM1 from sleeping on an idle I2C bus
        pm1.wdtSet(0);
        pm1.setChargeEnable(true);
        pm1.setDcdcEnable(true);
        pm1.setLdoEnable(true);
        pm1.setBoostEnable(true); // 5V out on Port A (HY2.0-4P Grove)
        pm1.setLedEnLevel(false); // green status LED off
        pm1.ldoSetPowerHold(true);

        // PMG2 = CHG_STAT (active LOW when charging)
        pm1.gpioSetFunc(PM1_CHG_STAT, M5PM1_GPIO_FUNC_GPIO);
        pm1.gpioSetMode(PM1_CHG_STAT, M5PM1_GPIO_MODE_INPUT);
        pm1.gpioSetPull(PM1_CHG_STAT, M5PM1_GPIO_PULL_UP);

        // PMG3 = CHG_PROG (LOW = 425 mA fast charge, matching factory firmware)
        pm1.gpioSetFunc(PM1_CHG_PROG, M5PM1_GPIO_FUNC_GPIO);
        pm1.gpioSetMode(PM1_CHG_PROG, M5PM1_GPIO_MODE_OUTPUT);
        pm1.gpioSetPull(PM1_CHG_PROG, M5PM1_GPIO_PULL_NONE);
        pm1.gpioSetDrive(PM1_CHG_PROG, M5PM1_GPIO_DRIVE_PUSHPULL);
        pm1.gpioSetOutput(PM1_CHG_PROG, 0);
    } else {
        Serial.println("M5PM1 init failed");
    }

    // ---- M5IOE1 IO expander (0x4F) ----
    // IOE1 comes up slightly after PM1 enables the 3V3 rails; retry up to 500 ms.
    const unsigned long ioeDeadline = millis() + 500;
    do {
        ioe1Ready = ioe1.begin(&Wire1, IOE1_ADDR, SYS_SDA, SYS_SCL) == M5IOE1_OK;
        if (!ioe1Ready) delay(10);
    } while (!ioe1Ready && millis() < ioeDeadline);

    if (ioe1Ready) {
        ioe1.setI2cSleepTime(0);
        // Leave M5IOE1_PIN_1 (PYB_MUX_CTR) untouched so USB-C/UART routing stays intact.
        ioe1SetupOutput(IOE_OLED_PWR, HIGH); // 3V3_L3B AMOLED rail on
        ioe1SetupOutput(IOE_AUDIO_EN, HIGH); // ES8311 + MEMS mic rail on
        ioe1SetupOutput(IOE_SPK_EN, LOW);    // AW8737A speaker amp off until playback
        ioe1SetupOutput(IOE_MOTOR, LOW);     // vibration motor off
        ioe1SetupOutput(IOE_OLED_RST, HIGH);
        ioe1SetupOutput(IOE_TP_RST, HIGH);
        delay(10);

        // Reset CO5300 display and touch controller together before tft.init().
        ioe1.digitalWrite(IOE_OLED_RST, LOW);
        ioe1.digitalWrite(IOE_TP_RST, LOW);
        delay(10);
        ioe1.digitalWrite(IOE_OLED_RST, HIGH);
        ioe1.digitalWrite(IOE_TP_RST, HIGH);
        delay(120);
    } else {
        Serial.println("M5IOE1 init failed");
    }

    suspendUnusedImu();

    // KEYB (blue, G1) -> Next (click) / Sel (double-click or hold)
    // KEYA (yellow, G2) -> Prev (click) / Esc (double-click or hold)
    hal_buttons_init_2(DeviceButtons{BTN_KEYB_PIN, BTN_KEYA_PIN}, 500);
}

/***************************************************************************************
** Function name: _pre_storage_gpio()
** Location: main.cpp
** Description:   runs right after tft.init() and initial "Booting" draw, before storage
***************************************************************************************/
void _pre_storage_gpio() {
    // Wipe the full 480x480 CO5300 GRAM while dark so the outer circular margin
    // around our 320x320 safe square never shows power-on SRAM noise.
    _setBrightness(0);
    clearFullPanelBlack();
    if (panelBusLock) xSemaphoreTake(panelBusLock, portMAX_DELAY);
    tft.display();
    if (panelBusLock) xSemaphoreGive(panelBusLock);
    _setBrightness(bruceConfig.bright);
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage setup after display + storage are ready
***************************************************************************************/
void _post_setup_gpio() {
    // Probe which touch variant this StopWatch unit carries: CST820B (0x15)
    // or CST9217 (0x5A). Both share Wire1, G13 IRQ, and M5IOE1 PYG4 reset.
    if (lockSysI2c()) {
        bool found = false;
        for (int attempt = 0; attempt < 6 && !found; attempt++) {
            if (attempt > 0) delay(10);
            if (probeI2cAddr(Wire1, TOUCH_ADDR_CST820)) {
                detectedTouchAddr = TOUCH_ADDR_CST820;
                detectedTouchModel = 1; // TouchDrv_CST8XX
                found = true;
            } else if (probeI2cAddr(Wire1, TOUCH_ADDR_CST9217)) {
                detectedTouchAddr = TOUCH_ADDR_CST9217;
                detectedTouchModel = 2; // TouchDrv_CST92XX
                found = true;
            }
        }

        touchReady = hal_touch_init(touchCfg(), detectedTouchAddr);
        if (touchReady && detectedTouchModel == 1) {
            // Keep CST820B answering I2C while idle.
            hal_touch_disable_auto_sleep();
        }
        unlockSysI2c();
    }

    if (!touchReady) Serial.println("Touch init failed");

    // Start the dirty-checked PSRAM canvas -> CO5300 QSPI flush task now that
    // begin_tft() (including invertDisplay) has finished.
    startCanvasRefreshTask();
}

/*********************************************************************
** Function: _setBrightness
** The CO5300 AMOLED has no PWM backlight pin; brightness is register 0x51.
**********************************************************************/
void _setBrightness(uint8_t brightval) {
    auto *panel = static_cast<Arduino_CO5300 *>(tft.outputDriver());
    if (!panel) return;
    if (brightval > 100) brightval = 100;
    const uint8_t regVal = static_cast<uint8_t>((static_cast<uint32_t>(brightval) * 255u) / 100u);
    if (!panelBusLock || xSemaphoreTake(panelBusLock, pdMS_TO_TICKS(100)) == pdTRUE) {
        panel->setBrightness(regVal);
        if (panelBusLock) xSemaphoreGive(panelBusLock);
    }
}

/*********************************************************************
** Function: getBattery
** Battery voltage read from M5PM1, mapped 3.3V..4.2V -> 1..100%.
**********************************************************************/
int getBattery() {
    if (!pm1Ready) return 0;
    uint16_t mv = 0;
    bool ok = false;
    if (lockSysI2c(pdMS_TO_TICKS(50))) {
        ok = (pm1.readVbat(&mv) == M5PM1_OK);
        unlockSysI2c();
    }
    if (!ok) return 0;
    int level = static_cast<int>(((float)mv - 3300.0f) * 100.0f / (4200.0f - 3300.0f));
    return (level < 1) ? 1 : (level > 100) ? 100 : level;
}

/*********************************************************************
** Function: isCharging
** PMG2 (CHG_STAT) is active LOW while the battery is charging.
**********************************************************************/
bool isCharging() {
    if (!pm1Ready) return false;
    bool charging = false;
    if (lockSysI2c(pdMS_TO_TICKS(50))) {
        uint8_t val = 1;
        if (pm1.gpioGetInput(PM1_CHG_STAT, &val) == M5PM1_OK) {
            charging = (val == 0);
        } else {
            m5pm1_pwr_src_t src;
            charging = (pm1.getPowerSource(&src) == M5PM1_OK && src == M5PM1_PWR_SRC_5VIN);
        }
        unlockSysI2c();
    }
    return charging;
}

/*********************************************************************
** Function: InputHandler
** 2 rim buttons (ESP-IDF button component) plus CST820B/CST9217 touch.
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = 0;
    hal_buttons_poll_2();

    if (touchReady && (millis() - tm > 200 || LongPress)) {
        BruceTouchPoint raw;
        bool touched = false;
        if (lockSysI2c(pdMS_TO_TICKS(20))) {
            touched = hal_touch_read_raw(raw);
            unlockSysI2c();
        }
        if (touched) {
            tm = millis();
            BruceTouchPoint mapped = mapRoundTouch(raw);
            if (!hal_touch_apply(mapped)) return;
            triggerHaptic(20);
        }
    }
}

/*********************************************************************
** Function: powerOff
** Turns off AMOLED, audio, motor, Port A 5V boost, and shuts down M5PM1.
** Single-clicking the red power button boots the device back up.
**********************************************************************/
void powerOff() {
    if (hapticOffTimer) xTimerStop(hapticOffTimer, 0);
    if (speakerOffTimer) xTimerStop(speakerOffTimer, 0);

    _setBrightness(0);
    auto *panel = static_cast<Arduino_CO5300 *>(tft.outputDriver());
    if (panel) {
        if (!panelBusLock || xSemaphoreTake(panelBusLock, pdMS_TO_TICKS(100)) == pdTRUE) {
            panel->displayOff();
            if (panelBusLock) xSemaphoreGive(panelBusLock);
        }
    }

    if (lockSysI2c(pdMS_TO_TICKS(100))) {
        if (ioe1Ready) {
            ioe1.digitalWrite(IOE_MOTOR, LOW);
            ioe1.digitalWrite(IOE_SPK_EN, LOW);
            ioe1.digitalWrite(IOE_AUDIO_EN, LOW);
            ioe1.digitalWrite(IOE_OLED_PWR, LOW);
        }
        if (pm1Ready) {
            pm1.setBoostEnable(false);
            pm1.ldoSetPowerHold(false);
            pm1.shutdown();
        }
        unlockSysI2c();
    }
    while (1) delay(100);
}

/*********************************************************************
** Function: goToDeepSleep
** Cuts peripheral rails and enters ESP32-S3 deep sleep (wake on KEYB G1).
**********************************************************************/
void goToDeepSleep() {
    if (hapticOffTimer) xTimerStop(hapticOffTimer, 0);
    if (speakerOffTimer) xTimerStop(speakerOffTimer, 0);

    _setBrightness(0);
    auto *panel = static_cast<Arduino_CO5300 *>(tft.outputDriver());
    if (panel) {
        if (!panelBusLock || xSemaphoreTake(panelBusLock, pdMS_TO_TICKS(100)) == pdTRUE) {
            panel->displayOff();
            if (panelBusLock) xSemaphoreGive(panelBusLock);
        }
    }

    if (lockSysI2c(pdMS_TO_TICKS(100))) {
        if (ioe1Ready) {
            ioe1.digitalWrite(IOE_MOTOR, LOW);
            ioe1.digitalWrite(IOE_SPK_EN, LOW);
            ioe1.digitalWrite(IOE_AUDIO_EN, LOW);
            ioe1.digitalWrite(IOE_OLED_PWR, LOW);
        }
        if (pm1Ready) pm1.setBoostEnable(false);
        unlockSysI2c();
    }

    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(DEEPSLEEP_WAKEUP_PIN), DEEPSLEEP_PIN_ACT);
    delay(100);
    esp_deep_sleep_start();
}

/*********************************************************************
** Function: _setup_codec_speaker
** location: modules/others/audio.cpp
** Configures ES8311 DAC (0x18 on Wire1) and AW8737A amp (M5IOE1 PYG10).
**********************************************************************/
static void speakerOffTimerCb(TimerHandle_t timer) {
    static constexpr const uint8_t disabled_bulk_data[] = {
        2, 0x0D, 0xFC, // 0x0D SYSTEM: power down analog circuitry
        2, 0x12, 0x02, // 0x12 SYSTEM: power down DAC
        2, 0x00, 0x00, // 0x00 RESET: CSM power down
        0
    };
    if (lockSysI2c(0)) {
        if (ioe1Ready) ioe1.digitalWrite(IOE_SPK_EN, LOW);
        i2c_bulk_write(&Wire1, ES8311_ADDR, disabled_bulk_data);
        unlockSysI2c();
    } else {
        xTimerChangePeriod(timer, pdMS_TO_TICKS(20), 0);
    }
}

void _setup_codec_speaker(bool enable) {
    static constexpr const uint8_t enabled_bulk_data[] = {
        2, 0x00, 0x80, // 0x00 RESET: CSM power on
        2, 0x01, 0xB5, // 0x01 CLOCK_MANAGER: MCLK=BCLK
        2, 0x02, 0x18, // 0x02 CLOCK_MANAGER: MULT_PRE=3
        2, 0x0D, 0x01, // 0x0D SYSTEM: power up analog circuitry
        2, 0x12, 0x00, // 0x12 SYSTEM: power up DAC
        2, 0x13, 0x10, // 0x13 SYSTEM: enable output to HP drive
        2, 0x32, 0xBF, // 0x32 DAC: volume 0 dB
        2, 0x37, 0x08, // 0x37 DAC: bypass DAC equalizer
        0
    };

    if (!speakerOffTimer) {
        speakerOffTimer = xTimerCreate("SpkOffTimer", pdMS_TO_TICKS(100), pdFALSE, nullptr, speakerOffTimerCb);
    }

    if (enable) {
        if (speakerOffTimer && xTimerIsTimerActive(speakerOffTimer)) {
            xTimerStop(speakerOffTimer, 0);
        } else if (lockSysI2c(pdMS_TO_TICKS(100))) {
            i2c_bulk_write(&Wire1, ES8311_ADDR, enabled_bulk_data);
            if (ioe1Ready) ioe1.digitalWrite(IOE_SPK_EN, HIGH);
            unlockSysI2c();
        }
    } else if (speakerOffTimer) {
        xTimerReset(speakerOffTimer, 0);
    }
}

/*********************************************************************
** Function: _setup_codec_mic
** location: modules/others/mic.cpp
** Configures ES8311 ADC (0x18 on Wire1) for the onboard MEMS microphone.
**********************************************************************/
void _setup_codec_mic(bool enable) {
    static constexpr const uint8_t enabled_bulk_data[] = {
        2, 0x00, 0x80, // 0x00 RESET: CSM power on
        2, 0x01, 0xBA, // 0x01 CLOCK_MANAGER: MCLK=BCLK (mic I2S does not drive MCLK)
        2, 0x02, 0x18, // 0x02 CLOCK_MANAGER: MULT_PRE=3
        2, 0x0D, 0x01, // 0x0D SYSTEM: power up analog circuitry
        2, 0x0E, 0x02, // 0x0E SYSTEM: enable analog PGA + ADC modulator
        2, 0x14, 0x10, // 0x14 ADC: Mic1p-Mic1n, PGA gain
        2, 0x17, 0xBF, // 0x17 ADC: volume 0 dB
        2, 0x1C, 0x6A, // 0x1C ADC: bypass EQ, digital DC offset cancel
        0
    };
    static constexpr const uint8_t disabled_bulk_data[] = {
        2, 0x0D, 0xFC, // 0x0D SYSTEM: power down analog circuitry
        2, 0x0E, 0x6A, // 0x0E SYSTEM: disable PGA + ADC
        2, 0x00, 0x00, // 0x00 RESET: CSM power down
        0
    };

    if (lockSysI2c(pdMS_TO_TICKS(100))) {
        i2c_bulk_write(&Wire1, ES8311_ADDR, enable ? enabled_bulk_data : disabled_bulk_data);
        unlockSysI2c();
    }
}
