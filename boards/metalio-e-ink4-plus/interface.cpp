#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_chip_info.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include "core/sd_functions.h"
#include "core/serial_commands/cli.h"
#include "core/utils.h"
#include "globals.h"
#include "hal/inputs/touch.h"
#include <interface.h>

#include "epdiy/epd_board_adapter.h"
#include "epdiy/epd_panel.h"
#include "epdiy/epdiy.h"
#include "epdiy/epdiy_glue.h"
#include "epdiy/epdiy_hw_config.h"
extern "C" {
#include "epdiy/output_lcd/lcd_driver.h"
int metalio_nimble_adv_last_rc(void);
const char *metalio_nimble_adv_last_stage(void);
}
#include "epdiy/shared_i2c_bus.h"
#include "epdiy_display.h"
#include "metalio_sys_wire.h"

static const char *TAG_BOARD = "MetalioBoard";

// Hardware safety guard: YX6016N frontlight LED driver must never exceed 10% PWM duty.
static_assert(BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT >= 0 && BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT <= 10,
              "Frontlight PWM duty must remain capped at <= 10% to protect YX6016N");

static constexpr ledc_mode_t kFlLedcMode = LEDC_LOW_SPEED_MODE;
static constexpr ledc_timer_t kFlLedcTimer = LEDC_TIMER_0;
static constexpr ledc_channel_t kFlChCool = LEDC_CHANNEL_0;
static constexpr ledc_channel_t kFlChWarm = LEDC_CHANNEL_1;
static constexpr ledc_timer_bit_t kFlLedcRes = LEDC_TIMER_10_BIT;
static constexpr uint32_t kFlDutyMax = 1023;
static constexpr uint32_t kFlFreqHz = 20000;

static constexpr uint8_t kFtRegTdStatus = 0x02;
static constexpr uint8_t kFtRegChipId2 = 0x9F;
static constexpr uint8_t kFtRegChipId = 0xA3;
static constexpr uint8_t kFtRegGMode = 0xA4;
static constexpr uint8_t kFtRegFwVer = 0xA6;

static constexpr uint8_t kBqRegVoltage = 0x08;
static constexpr uint8_t kBqRegCurrent = 0x0C;
static constexpr uint8_t kBqRegSoc = 0x2C;

static constexpr uint8_t kCxRegStatus1 = 0x1E;
static constexpr uint8_t kCxRegPartInfo = 0x38;

static constexpr uint16_t kDischargeCurveMv[11] = {
    3300, 3481, 3565, 3624, 3663, 3702, 3757, 3828, 3919, 4021, 4211
};

// Unified TwoWire adapter backed by Metalio's ESP-IDF shared_i2c_bus (I2C_NUM_1).
static MetalioSysWireAdapter s_sysWire;

static bool s_flInitialized = false;
static uint8_t s_flPercent = 0;
static uint32_t s_flLastDuty = 0;
static bool s_touchReady = false;
static uint8_t s_touchChipId = 0;
static uint8_t s_touchChipId2 = 0;
static uint8_t s_touchFwVer = 0;
static uint8_t s_touchGMode = 0xFF;
static bool s_bqReady = false;
static bool s_cxReady = false;
static uint8_t s_cxPartInfo = 0;
static volatile bool s_inputMon = false;
static volatile bool s_touchPaused = false;

// ============================================================================
// FT6336U IRQ + Periodic Fallback Feed Task & Lock-Safe Event Queue
// Mirrors Metalio's touch_input.c: G_MODE=0 (INT held LOW while pressed),
// GPIO5 NEGEDGE ISR wakes feed task immediately + 20ms idle / 10ms active poll.
// ============================================================================
enum TouchEventKind : uint8_t {
    kTouchEvtTap = 1,
    kTouchEvtBezelHome = 2,
    kTouchEvtBezelHomeLong = 3,
    kTouchEvtBezelPrev = 4,
    kTouchEvtBezelNext = 5,
};

struct TouchQueueItem {
    TouchEventKind kind;
    int16_t rawX;
    int16_t rawY;
    int16_t lx;
    int16_t ly;
};

static constexpr size_t kTouchQueueCap = 8;
static portMUX_TYPE s_touchMux = portMUX_INITIALIZER_UNLOCKED;
static TouchQueueItem s_touchQueue[kTouchQueueCap];
static size_t s_touchHead = 0;
static size_t s_touchCount = 0;

static SemaphoreHandle_t s_touchIrqSem = nullptr;
static TaskHandle_t s_touchFeedTask = nullptr;
static volatile uint32_t s_touchIrqCount = 0;
static volatile uint32_t s_touchSampleCount = 0;
static volatile uint32_t s_touchErrCount = 0;
static volatile bool s_touchDown = false;
static volatile int16_t s_touchLastRawX = 0;
static volatile int16_t s_touchLastRawY = 0;
static volatile uint16_t s_touchLastBx = 0;
static volatile uint16_t s_touchLastBy = 0;

// Cached battery telemetry (updated at most once every 2 seconds)
struct BatteryCache {
    uint32_t lastMs = 0;
    uint16_t mv = 0;
    int16_t ma = 0;
    int soc = 50;
    bool charging = false;
    uint8_t chrgStat = 0;
    uint8_t vbusStat = 0;
    bool valid = false;
};
static BatteryCache s_batCache;

// ============================================================================
// Low-level shared_i2c_bus helpers
// ============================================================================
static bool i2cReadRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, int timeoutMs = 100) {
    if (!shared_i2c_bus_lock(timeoutMs)) return false;
    esp_err_t err = shared_i2c_bus_transmit_receive_locked(I2C_NUM_1, addr, &reg, 1, buf, len, timeoutMs);
    shared_i2c_bus_unlock();
    return err == ESP_OK;
}

static bool i2cWriteReg(uint8_t addr, uint8_t reg, uint8_t val, int timeoutMs = 100) {
    if (!shared_i2c_bus_lock(timeoutMs)) return false;
    esp_err_t err = shared_i2c_bus_write_reg_locked(I2C_NUM_1, addr, reg, &val, 1, timeoutMs);
    shared_i2c_bus_unlock();
    return err == ESP_OK;
}

static bool i2cReadU16LE(uint8_t addr, uint8_t reg, uint16_t *out) {
    uint8_t buf[2] = {0, 0};
    if (!i2cReadRegs(addr, reg, buf, 2, 150)) return false;
    *out = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    return true;
}

static bool i2cProbeAddr(uint8_t addr) {
    if (!shared_i2c_bus_lock(60)) return false;
    esp_err_t err = shared_i2c_bus_probe_locked(I2C_NUM_1, addr, 50);
    shared_i2c_bus_unlock();
    return err == ESP_OK;
}

// ============================================================================
// Frontlight PWM (Cool + Warm LEDC, strictly capped at <= 10% duty)
// ============================================================================
static void initFrontlight() {
    if (s_flInitialized) return;
    gpio_hold_dis(FL_COOL_PIN);
    gpio_hold_dis(FL_WARM_PIN);

    const ledc_timer_config_t timer = {
        .speed_mode = kFlLedcMode,
        .duty_resolution = kFlLedcRes,
        .timer_num = kFlLedcTimer,
        .freq_hz = kFlFreqHz,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&timer) != ESP_OK) {
        ESP_LOGE(TAG_BOARD, "Frontlight ledc_timer_config failed");
        return;
    }

    ledc_channel_config_t ch = {
        .gpio_num = FL_COOL_PIN,
        .speed_mode = kFlLedcMode,
        .channel = kFlChCool,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = kFlLedcTimer,
        .duty = 0,
        .hpoint = 0,
        .flags = {.output_invert = 0},
    };
    if (ledc_channel_config(&ch) != ESP_OK) return;

    ch.channel = kFlChWarm;
    ch.gpio_num = FL_WARM_PIN;
    if (ledc_channel_config(&ch) != ESP_OK) return;

    s_flInitialized = true;
    s_flPercent = 0;
    s_flLastDuty = 0;
}

void _setBrightness(uint8_t brightval) {
    if (!s_flInitialized) initFrontlight();
    if (!s_flInitialized) return;
    if (brightval > 100) brightval = 100;
    s_flPercent = brightval;
    // Strict 10% ceiling: max duty = (1023 * 100 * 10) / 10000 = 102
    uint32_t duty = (kFlDutyMax * static_cast<uint32_t>(brightval) * BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT) / 10000U;
    if (duty > 102U) duty = 102U;
    s_flLastDuty = duty;
    ledc_set_duty(kFlLedcMode, kFlChCool, duty);
    ledc_update_duty(kFlLedcMode, kFlChCool);
    ledc_set_duty(kFlLedcMode, kFlChWarm, duty);
    ledc_update_duty(kFlLedcMode, kFlChWarm);
}

// ============================================================================
// Battery Gauge (BQ27220 @ 0x55) & Charger (CX25601N @ 0x6B)
// ============================================================================
static int voltageToPercent(uint16_t mv) {
    if (mv <= kDischargeCurveMv[0]) return 0;
    for (int i = 1; i < 11; ++i) {
        if (mv <= kDischargeCurveMv[i]) {
            int span = static_cast<int>(kDischargeCurveMv[i] - kDischargeCurveMv[i - 1]);
            int pct = (i - 1) * 10 + (static_cast<int>(mv - kDischargeCurveMv[i - 1]) * 10) / span;
            return std::max(0, std::min(100, pct));
        }
    }
    return 100;
}

static void refreshBatteryCache(bool force = false) {
    const uint32_t now = millis();
    if (!force && s_batCache.valid && (now - s_batCache.lastMs) < 2000U) return;
    s_batCache.lastMs = now;

    uint16_t mv = 0, rawCurrent = 0, rawSoc = 0;
    bool gotV = i2cReadU16LE(BQ27220_I2C_ADDR, kBqRegVoltage, &mv);
    if (gotV && mv >= 2500 && mv <= 5000) {
        s_bqReady = true;
        s_batCache.mv = mv;
        if (i2cReadU16LE(BQ27220_I2C_ADDR, kBqRegCurrent, &rawCurrent)) {
            s_batCache.ma = static_cast<int16_t>(rawCurrent);
        }
        bool gotSoc = i2cReadU16LE(BQ27220_I2C_ADDR, kBqRegSoc, &rawSoc);
        if (gotSoc && rawSoc >= 1 && rawSoc <= 100) {
            s_batCache.soc = static_cast<int>(rawSoc);
        } else {
            s_batCache.soc = voltageToPercent(mv);
        }
        s_batCache.valid = true;
    }

    uint8_t stat1 = 0;
    if (i2cReadRegs(CX25601N_I2C_ADDR, kCxRegStatus1, &stat1, 1, 100)) {
        s_cxReady = true;
        s_batCache.chrgStat = static_cast<uint8_t>((stat1 >> 3) & 0x03);
        s_batCache.vbusStat = static_cast<uint8_t>(stat1 & 0x07);
        s_batCache.charging = (s_batCache.chrgStat == 1 || s_batCache.chrgStat == 2 || s_batCache.chrgStat == 3);
    } else if (s_batCache.valid) {
        s_batCache.charging = (s_batCache.ma > 5);
    }
}

int getBattery() {
    refreshBatteryCache(false);
    return s_batCache.valid ? std::max(1, std::min(100, s_batCache.soc)) : 0;
}

bool isCharging() {
    refreshBatteryCache(false);
    return s_batCache.charging;
}

// ============================================================================
// Board Initialization Hooks
// ============================================================================
void _setup_gpio() {
    // Register I2C pin metadata so Bruce's bus_HAL knows sys_i2c sits on GPIO 0/1
    bruceConfigPins.sys_i2c.sda = GPIO_NUM_0;
    bruceConfigPins.sys_i2c.scl = GPIO_NUM_1;
    bruceConfigPins.i2c_bus.sda = GPIO_NUM_0;
    bruceConfigPins.i2c_bus.scl = GPIO_NUM_1;
    // No external iButton/IR/RF/buzzer header on Metalio E-Ink4-Plus; keep NC so upstream
    // default iButton=0 never claims GPIO0 (shared I2C1 SDA).
    bruceConfigPins.iButton = GPIO_NUM_NC;
    bruceConfigPins.irTx = -1;
    bruceConfigPins.irRx = -1;
    bruceConfigPins.rfTx = -1;
    bruceConfigPins.rfRx = -1;
    bruceConfigPins.buzzer = -1;

    // Initialize EPDiy parallel hardware + shared_i2c_bus (I2C1) + TCA9555 + PMIC + ANA_SW=HIGH
    const bool epdOk = EpdPanel_Init();
    Serial.printf("[Metalio] EpdPanel_Init=%d ioexp=%d pmic=%s\n", epdOk ? 1 : 0,
                  epd_board_adapter_ioexp_ok() ? 1 : 0, epd_board_adapter_pmic_name());

    // Route Bruce's system TwoWire* and PCF8563 RTC through Metalio's shared_i2c_bus
    setSysI2CBus(&s_sysWire);
#if defined(HAS_RTC)
    _rtc.setWire(&s_sysWire);
#endif

    // Configure 4-bit SDMMC Slot 0 pins before begin_storage() mounts the microSD card
    SdmmcStorage_ReleaseHold();
#ifdef USE_SD_MMC
    SD.setPins(SDMMC_CLK_PIN, SDMMC_CMD_PIN, SDMMC_D0_PIN, SDMMC_D1_PIN, SDMMC_D2_PIN, SDMMC_D3_PIN);
#endif

    // Configure direct GPIOs: BOOT button (GPIO61) and FT6336U touch INT (GPIO5)
    pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
    pinMode(TOUCH_INT_PIN, INPUT_PULLUP);

    // Reset capacitive touch controller via TCA9555 P1.2 (LOW 10ms -> HIGH 300ms)
    epd_board_adapter_tp_reset();

    // Bring up frontlight LEDC PWM (starts at 0 until Bruce applies brightness)
    initFrontlight();
    _setBrightness(0);
}

// Forward declarations for FT6336U coordinate helpers & feed task
static void mapFtRawToPortrait(int rawX, int rawY, int &lx, int &ly);
static bool hitBezelKey(int rawX, int rawY, int targetX);

static void IRAM_ATTR touchIrqHandler(void *arg) {
    (void)arg;
    if (s_touchPaused) return;
    s_touchIrqCount = s_touchIrqCount + 1;
    BaseType_t hp = pdFALSE;
    if (s_touchIrqSem != nullptr) {
        xSemaphoreGiveFromISR(s_touchIrqSem, &hp);
    }
    if (hp == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void enqueueTouchEvent(const TouchQueueItem &item) {
    portENTER_CRITICAL(&s_touchMux);
    if (s_touchCount >= kTouchQueueCap) {
        s_touchHead = (s_touchHead + 1) % kTouchQueueCap;
        --s_touchCount;
    }
    const size_t tail = (s_touchHead + s_touchCount) % kTouchQueueCap;
    s_touchQueue[tail] = item;
    ++s_touchCount;
    portEXIT_CRITICAL(&s_touchMux);
}

static bool dequeueTouchEvent(TouchQueueItem &out) {
    bool ok = false;
    portENTER_CRITICAL(&s_touchMux);
    if (s_touchCount > 0) {
        out = s_touchQueue[s_touchHead];
        s_touchHead = (s_touchHead + 1) % kTouchQueueCap;
        --s_touchCount;
        ok = true;
    }
    portEXIT_CRITICAL(&s_touchMux);
    return ok;
}

struct TouchFeedState {
    bool fingerDown = false;
    uint8_t region = 0; // 0=none, 1=screen, 2=bezel
    bool homeHeld = false;
    bool homeLongFired = false;
    uint32_t homeDownMs = 0;
    uint32_t lastTapEmitMs = 0;
    uint8_t consecErrs = 0;
};

static void touchFeedSampleOnce(TouchFeedState &st) {
    uint8_t buf[6] = {0};
    if (!i2cReadRegs(TOUCH_I2C_ADDR, kFtRegTdStatus, buf, sizeof(buf), 35)) {
        s_touchErrCount = s_touchErrCount + 1;
        if (++st.consecErrs >= 5) {
            st.fingerDown = false;
            st.region = 0;
            st.homeHeld = false;
            st.homeLongFired = false;
            s_touchDown = false;
        }
        return;
    }
    st.consecErrs = 0;
    s_touchSampleCount = s_touchSampleCount + 1;

    const uint32_t now = millis();
    const int n = buf[0] & 0x0F;
    const int ev = (buf[1] >> 6) & 0x03;
    const bool active = (n >= 1 && n <= 2 && (ev == 0 || ev == 2));

    if (active) {
        const int rawX = ((buf[1] & 0x0F) << 8) | buf[2];
        const int rawY = ((buf[3] & 0x0F) << 8) | buf[4];
        s_touchLastRawX = static_cast<int16_t>(rawX);
        s_touchLastRawY = static_cast<int16_t>(rawY);
        s_touchDown = true;

        const bool isBezel = (rawY >= 1500);
        if (st.region == 0) {
            st.region = isBezel ? 2 : 1;
        }

        if (st.region == 2) {
            // Off-screen capacitive bezel virtual keys (rawY ~= 1600)
            if (isBezel && hitBezelKey(rawX, rawY, TOUCH_VK_HOME_X)) {
                if (!st.homeHeld) {
                    st.homeHeld = true;
                    st.homeDownMs = now;
                    st.homeLongFired = false;
                } else if (!st.homeLongFired && (now - st.homeDownMs) >= 600U) {
                    st.homeLongFired = true;
                    enqueueTouchEvent({kTouchEvtBezelHomeLong, static_cast<int16_t>(rawX),
                                       static_cast<int16_t>(rawY), 0, 0});
                }
            } else if (!st.fingerDown && isBezel) {
                if (hitBezelKey(rawX, rawY, TOUCH_VK_PREV_X)) {
                    enqueueTouchEvent({kTouchEvtBezelPrev, static_cast<int16_t>(rawX),
                                       static_cast<int16_t>(rawY), 0, 0});
                } else if (hitBezelKey(rawX, rawY, TOUCH_VK_NEXT_X)) {
                    enqueueTouchEvent({kTouchEvtBezelNext, static_cast<int16_t>(rawX),
                                       static_cast<int16_t>(rawY), 0, 0});
                }
            }
        } else if (!isBezel) {
            // On-screen capacitive touch
            int lx = 0, ly = 0;
            mapFtRawToPortrait(rawX, rawY, lx, ly);
            if (!st.fingerDown && (now - st.lastTapEmitMs) >= 120U) {
                st.lastTapEmitMs = now;
                enqueueTouchEvent({kTouchEvtTap, static_cast<int16_t>(rawX), static_cast<int16_t>(rawY),
                                   static_cast<int16_t>(lx), static_cast<int16_t>(ly)});
            } else if (st.fingerDown && LongPress && (now - st.lastTapEmitMs) >= 220U) {
                st.lastTapEmitMs = now;
                enqueueTouchEvent({kTouchEvtTap, static_cast<int16_t>(rawX), static_cast<int16_t>(rawY),
                                   static_cast<int16_t>(lx), static_cast<int16_t>(ly)});
            }
        }
        st.fingerDown = true;
    } else {
        if (st.homeHeld && !st.homeLongFired) {
            enqueueTouchEvent({kTouchEvtBezelHome, s_touchLastRawX, s_touchLastRawY, 0, 0});
        }
        st.fingerDown = false;
        st.region = 0;
        st.homeHeld = false;
        st.homeLongFired = false;
        s_touchDown = false;
    }
}

static void touchFeedTask(void *arg) {
    (void)arg;
    TouchFeedState st;
    while (true) {
        if (s_touchPaused) {
            while (xSemaphoreTake(s_touchIrqSem, 0) == pdTRUE) {}
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        // IRQ is a latency hint; poll every 20ms idle / 10ms active as fallback so no tap is ever missed.
        const TickType_t wait = pdMS_TO_TICKS(st.fingerDown ? 10 : 20);
        xSemaphoreTake(s_touchIrqSem, wait);
        if (s_touchPaused) continue;
        while (xSemaphoreTake(s_touchIrqSem, 0) == pdTRUE) {}

        touchFeedSampleOnce(st);
        if (!st.fingerDown && gpio_get_level(TOUCH_INT_PIN) == 0) {
            touchFeedSampleOnce(st);
        }
    }
}

static bool initTouchController() {
    s_touchReady = false;
    s_touchGMode = 0xFF;

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) {
            ESP_LOGW(TAG_BOARD, "FT6336U init retry %d (resetting via TCA9555 P1.2)", attempt);
            epd_board_adapter_tp_reset();
        }
        uint8_t id = 0, id2 = 0, fw = 0, gmode = 0xFF;
        if (!i2cReadRegs(TOUCH_I2C_ADDR, kFtRegChipId, &id, 1, 80)) continue;
        if (id == 0x00 || id == 0xFF) continue;
        i2cReadRegs(TOUCH_I2C_ADDR, kFtRegChipId2, &id2, 1, 80);
        i2cReadRegs(TOUCH_I2C_ADDR, kFtRegFwVer, &fw, 1, 80);

        // Configure G_MODE (0xA4) = 0x00 (polling/level mode: INT stays LOW while pressed,
        // generating a clean falling edge on press — identical to Metalio touch_firmware.cc).
        if (!i2cWriteReg(TOUCH_I2C_ADDR, kFtRegGMode, 0x00, 80)) continue;
        if (!i2cReadRegs(TOUCH_I2C_ADDR, kFtRegGMode, &gmode, 1, 80)) gmode = 0x00;

        s_touchChipId = id;
        s_touchChipId2 = id2;
        s_touchFwVer = fw;
        s_touchGMode = gmode;
        s_touchReady = true;
        break;
    }

    if (!s_touchReady) {
        ESP_LOGW(TAG_BOARD, "FT6336U not ready on I2C1 @0x%02X", TOUCH_I2C_ADDR);
        return false;
    }

    if (s_touchIrqSem == nullptr) {
        s_touchIrqSem = xSemaphoreCreateBinary();
    }

    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << static_cast<uint32_t>(TOUCH_INT_PIN));
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_NEGEDGE;
    gpio_config(&io);

    esp_err_t isrErr = gpio_install_isr_service(0);
    if (isrErr != ESP_OK && isrErr != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG_BOARD, "touch gpio_install_isr_service: %s", esp_err_to_name(isrErr));
    }
    gpio_isr_handler_remove(TOUCH_INT_PIN);
    if (gpio_isr_handler_add(TOUCH_INT_PIN, touchIrqHandler, nullptr) != ESP_OK) {
        ESP_LOGW(TAG_BOARD, "touch gpio_isr_handler_add failed (polling fallback still active)");
    }

    if (s_touchFeedTask == nullptr && s_touchIrqSem != nullptr) {
        // Allocate feed task stack in PSRAM (0 bytes internal DRAM impact on Wi-Fi/BLE)
        if (xTaskCreatePinnedToCoreWithCaps(
                touchFeedTask, "touch_feed", 4096, nullptr, 4, &s_touchFeedTask, 0,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            xTaskCreatePinnedToCore(touchFeedTask, "touch_feed", 4096, nullptr, 4, &s_touchFeedTask, 0);
        }
    }

    if (s_touchIrqSem != nullptr && gpio_get_level(TOUCH_INT_PIN) == 0) {
        xSemaphoreGive(s_touchIrqSem);
    }

    return true;
}

void _post_setup_gpio() {
    // Migrate any saved brucePins.conf that still has upstream default iButton=0 (GPIO0 = I2C1 SDA)
    if (bruceConfigPins.iButton == 0 || bruceConfigPins.sys_i2c.checkConflict(bruceConfigPins.iButton)) {
        bruceConfigPins.iButton = GPIO_NUM_NC;
        bruceConfigPins.saveFile();
    }

    // Initialize FT6336U capacitive touchscreen (G_MODE=0 + GPIO5 NEGEDGE ISR + feed task)
    initTouchController();

    // Probe charger PART_INFO (CX25601N @ 0x6B) and prime battery cache (BQ27220 @ 0x55)
    if (i2cReadRegs(CX25601N_I2C_ADDR, kCxRegPartInfo, &s_cxPartInfo, 1, 100)) {
        s_cxReady = true;
    }
    refreshBatteryCache(true);

    Serial.printf(
        "[Metalio] post_setup touch=%d(id=0x%02X/0x%02X,fw=0x%02X,gmode=0x%02X,int=%d,feed=%d) bq=%d(%umV,%d%%) cx=%d(part=0x%02X,chg=%d) sd=%d\n",
        s_touchReady ? 1 : 0, s_touchChipId, s_touchChipId2, s_touchFwVer, s_touchGMode,
        gpio_get_level(TOUCH_INT_PIN), s_touchFeedTask ? 1 : 0,
        s_bqReady ? 1 : 0, (unsigned)s_batCache.mv, s_batCache.soc,
        s_cxReady ? 1 : 0, s_cxPartInfo, s_batCache.charging ? 1 : 0,
        sdcardMounted ? 1 : 0
    );
}

// ============================================================================
// Input Handling: BOOT (GPIO61), TCA9555 (VOL+/VOL-/POWER), FT6336U Touch + Bezel Keys
// ============================================================================
static void mapFtRawToPortrait(int rawX, int rawY, int &lx, int &ly) {
    int x = rawX;
    int y = rawY;
    if (rawY >= DISPLAY_WIDTH && rawX < DISPLAY_WIDTH) {
        x = rawX;
        y = rawY;
    } else if (rawX >= DISPLAY_WIDTH) {
        x = DISPLAY_WIDTH - 1 - rawY;
        y = rawX;
    }
    if (x < 0) x = 0;
    else if (x >= DISPLAY_WIDTH) x = DISPLAY_WIDTH - 1;
    if (y < 0) y = 0;
    else if (y >= DISPLAY_HEIGHT) y = DISPLAY_HEIGHT - 1;
    lx = x;
    ly = y;
}

static void mapPortraitToBruce(int lx, int ly, uint8_t rot, uint16_t &tx, uint16_t &ty) {
    // Convert portrait (0..683, 0..1215) to 2x-downscaled physical landscape canvas (0..607, 0..341)
    int cx = ly / 2;
    int cy = (DISPLAY_WIDTH - 1 - lx) / 2;
    if (cx < 0) cx = 0;
    else if (cx >= EPDIY_CANVAS_W) cx = EPDIY_CANVAS_W - 1;
    if (cy < 0) cy = 0;
    else if (cy >= EPDIY_CANVAS_H) cy = EPDIY_CANVAS_H - 1;

    switch (rot & 3) {
        case 0: // Portrait (bezel bottom): 342x608
            tx = static_cast<uint16_t>(EPDIY_CANVAS_H - 1 - cy);
            ty = static_cast<uint16_t>(cx);
            break;
        case 1: // Landscape default (bezel right): 608x342
            tx = static_cast<uint16_t>(cx);
            ty = static_cast<uint16_t>(cy);
            break;
        case 2: // Portrait 180 (bezel top): 342x608
            tx = static_cast<uint16_t>(cy);
            ty = static_cast<uint16_t>(EPDIY_CANVAS_W - 1 - cx);
            break;
        case 3: // Landscape 180 (bezel left): 608x342
        default:
            tx = static_cast<uint16_t>(EPDIY_CANVAS_W - 1 - cx);
            ty = static_cast<uint16_t>(EPDIY_CANVAS_H - 1 - cy);
            break;
    }
}

static bool hitBezelKey(int rawX, int rawY, int targetX) {
    return (std::abs(rawY - TOUCH_VK_Y) <= TOUCH_VK_TOL) && (std::abs(rawX - targetX) <= TOUCH_VK_TOL);
}

void InputHandler(void) {
    const uint32_t now = millis();

    // ---- 1. Direct BOOT button (GPIO61, active-low -> SelPress) ----
    static bool s_bootPrev = false;
    static uint32_t s_bootEdgeMs = 0;
    const bool bootNow = (digitalRead(BOOT_BTN_PIN) == LOW);
    if (bootNow && !s_bootPrev && (now - s_bootEdgeMs) > 120U) {
        s_bootEdgeMs = now;
        if (s_inputMon) Serial.println("[INPUT] key=BOOT");
        if (!wakeUpScreen()) {
            SelPress = true;
            AnyKeyPress = true;
        }
    }
    s_bootPrev = bootNow;

    // ---- 2. TCA9555 Port 1 physical keys (VOL+, VOL-, POWER) ----
    static uint32_t s_tcaPollMs = 0;
    static bool s_volUpPrev = false;
    static bool s_volDnPrev = false;
    static bool s_pwrPrev = false;
    static uint32_t s_pwrDownMs = 0;
    static bool s_pwrLongFired = false;

    const bool irqActive = (digitalRead(IOEXP_INT_PIN) == LOW);
    if (epd_board_adapter_ioexp_ok() && (irqActive || (now - s_tcaPollMs) >= 25U)) {
        s_tcaPollMs = now;
        uint8_t p1 = 0xFF;
        if (epd_board_adapter_ioexp_read_port(1, &p1)) {
            const bool volUp = ((p1 & (1u << (EPD_IO_VOL_UP & 7))) == 0);
            const bool volDn = ((p1 & (1u << (EPD_IO_VOL_DOWN & 7))) == 0);
            const bool pwr = ((p1 & (1u << (EPD_IO_POWER & 7))) == 0);

            if (volUp && !s_volUpPrev) {
                if (s_inputMon) Serial.println("[INPUT] key=VOL_UP");
                if (!wakeUpScreen()) {
                    PrevPress = true;
                    AnyKeyPress = true;
                }
            }
            if (volDn && !s_volDnPrev) {
                if (s_inputMon) Serial.println("[INPUT] key=VOL_DOWN");
                if (!wakeUpScreen()) {
                    NextPress = true;
                    AnyKeyPress = true;
                }
            }

            if (pwr && !s_pwrPrev) {
                s_pwrDownMs = now;
                s_pwrLongFired = false;
            } else if (pwr && s_pwrPrev && !s_pwrLongFired && (now - s_pwrDownMs) >= 2500U) {
                s_pwrLongFired = true;
                if (s_inputMon) {
                    Serial.println("[INPUT] key=POWER_LONG");
                } else {
                    powerOff();
                }
            } else if (!pwr && s_pwrPrev && !s_pwrLongFired && (now - s_pwrDownMs) >= 30U) {
                if (s_inputMon) Serial.println("[INPUT] key=POWER");
                if (!wakeUpScreen()) {
                    EscPress = true;
                    AnyKeyPress = true;
                }
            }

            s_volUpPrev = volUp;
            s_volDnPrev = volDn;
            s_pwrPrev = pwr;
        }
    }

    // ---- 3. FT6336U capacitive touchscreen & bezel virtual keys (drained from touch_feed queue) ----
    TouchQueueItem tev = {};
    if (dequeueTouchEvent(tev)) {
        switch (tev.kind) {
            case kTouchEvtTap: {
                BruceTouchPoint pt;
                mapPortraitToBruce(tev.lx, tev.ly, static_cast<uint8_t>(bruceConfigPins.rotation), pt.x, pt.y);
                pt.pressed = true;
                s_touchLastBx = pt.x;
                s_touchLastBy = pt.y;
                if (s_inputMon) {
                    Serial.printf("[INPUT] touch raw=(%d,%d) portrait=(%d,%d) bruce=(%u,%u) rot=%d\n",
                                  (int)tev.rawX, (int)tev.rawY, (int)tev.lx, (int)tev.ly,
                                  (unsigned)pt.x, (unsigned)pt.y, bruceConfigPins.rotation);
                }
                // E-paper stays visible even when frontlight dims/turns off: wake frontlight
                // AND still apply the tap immediately so the first touch never feels dropped.
                wakeUpScreen();
                hal_touch_apply(pt, false);
                break;
            }
            case kTouchEvtBezelHome:
                if (s_inputMon) Serial.println("[INPUT] bezel=HOME");
                wakeUpScreen();
                EscPress = true;
                AnyKeyPress = true;
                break;
            case kTouchEvtBezelHomeLong:
                if (s_inputMon) Serial.println("[INPUT] bezel=HOME_LONG");
                wakeUpScreen();
                epdiy_force_full_refresh();
                break;
            case kTouchEvtBezelPrev:
                if (s_inputMon) Serial.println("[INPUT] bezel=PREV");
                wakeUpScreen();
                PrevPress = true;
                AnyKeyPress = true;
                break;
            case kTouchEvtBezelNext:
                if (s_inputMon) Serial.println("[INPUT] bezel=NEXT");
                wakeUpScreen();
                NextPress = true;
                AnyKeyPress = true;
                break;
            default:
                break;
        }
    }
}

// ============================================================================
// Clean Power Off & Reboot
// ============================================================================
void powerOff() {
    Serial.println("[Metalio] Clean powerOff: frontlight=0, EPD sleep, PWR_KEY_PULSE train");
    Serial.flush();
    s_touchPaused = true;
    _setBrightness(0);
    tft.sleep(true);
    epd_board_adapter_pwr_key_pulse_train();
    delay(200);
    // Fallback if USB power keeps SoC awake after pulse train
    esp_deep_sleep_start();
}

void goToDeepSleep() {
    powerOff();
}

void checkReboot() {
    // Long-press POWER shutdown is handled non-blockingly inside InputHandler().
}

// ============================================================================
// Board-Specific Serial CLI Diagnostics (`metalio_diag <subcmd> [arg]`)
// Used by scripts/metalio_eink4_plus/test_device.py for automated + interactive HIL tests.
// ============================================================================
static void emitDiagJson(const JsonDocument &doc) {
    String out;
    serializeJson(doc, out);
    serialDevice->print("METALIO_DIAG_JSON:");
    serialDevice->println(out);
}

static uint32_t metalioDiagCallback(cmd *c) {
    Command command(c);
    String sub = command.getArgument("subcmd").getValue();
    String arg = command.getArgument("arg").getValue();
    sub.trim();
    sub.toLowerCase();
    arg.trim();

    if (sub == "status" || sub.isEmpty()) {
        refreshBatteryCache(true);
        EpdiyDisplayStats dstat = epdiy_get_display_stats();

        JsonDocument doc;
        doc["device"] = DEVICE_NAME;
        const char *chipModel = ESP.getChipModel();
#if defined(CONFIG_IDF_TARGET_ESP32S31)
        if (!chipModel || strcmp(chipModel, "UNKNOWN") == 0) {
            chipModel = "ESP32-S31";
        }
#endif
        doc["chip"] = chipModel;
        doc["chip_rev"] = ESP.getChipRevision();
        doc["cpu_mhz"] = ESP.getCpuFreqMHz();
        doc["flash_bytes"] = ESP.getFlashChipSize();
        doc["heap_free"] = ESP.getFreeHeap();
        doc["psram_total"] = ESP.getPsramSize();
        doc["psram_free"] = ESP.getFreePsram();
        doc["uptime_ms"] = millis();

        // Probe-only I2C scan (safe for BQ27220 — never blind-reads registers)
        JsonArray i2cArr = doc["i2c"].to<JsonArray>();
        for (uint8_t addr = 0x08; addr < 0x78; ++addr) {
            if (i2cProbeAddr(addr)) {
                char hex[8];
                snprintf(hex, sizeof(hex), "0x%02X", addr);
                i2cArr.add(hex);
            }
        }

        JsonObject epdObj = doc["epd"].to<JsonObject>();
        epdObj["ready"] = dstat.panelReady;
        epdObj["pmic"] = epd_board_adapter_pmic_name();
        epdObj["ioexp_ok"] = epd_board_adapter_ioexp_ok();
        epdObj["last_pmic_ok"] = dstat.lastPmicOk;
        epdObj["refreshes"] = dstat.refreshCount;
        epdObj["full_refreshes"] = dstat.fullRefreshCount;
        epdObj["partial_refreshes"] = dstat.partialRefreshCount;
        epdObj["last_refresh_ms"] = dstat.lastRefreshMs;
        epdObj["last_err"] = dstat.lastDrawErr;
        epdObj["width"] = tft.width();
        epdObj["height"] = tft.height();
        epdObj["rotation"] = dstat.rotation;
        epdObj["inverted"] = dstat.inverted;

        JsonObject flObj = doc["frontlight"].to<JsonObject>();
        flObj["ready"] = s_flInitialized;
        flObj["percent"] = s_flPercent;
        flObj["duty"] = s_flLastDuty;
        flObj["max_percent"] = BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT;

        JsonObject touchObj = doc["touch"].to<JsonObject>();
        touchObj["ready"] = s_touchReady;
        touchObj["chip_id"] = s_touchChipId;
        touchObj["chip_id2"] = s_touchChipId2;
        touchObj["fw_ver"] = s_touchFwVer;
        touchObj["g_mode"] = s_touchGMode;
        touchObj["int_level"] = gpio_get_level(TOUCH_INT_PIN);
        touchObj["feed_ok"] = (s_touchFeedTask != nullptr);
        touchObj["irq_count"] = static_cast<uint32_t>(s_touchIrqCount);
        touchObj["sample_count"] = static_cast<uint32_t>(s_touchSampleCount);
        touchObj["err_count"] = static_cast<uint32_t>(s_touchErrCount);
        touchObj["down"] = static_cast<bool>(s_touchDown);
        touchObj["last_raw_x"] = static_cast<int>(s_touchLastRawX);
        touchObj["last_raw_y"] = static_cast<int>(s_touchLastRawY);
        touchObj["last_x"] = static_cast<unsigned>(s_touchLastBx);
        touchObj["last_y"] = static_cast<unsigned>(s_touchLastBy);

        JsonObject batObj = doc["battery"].to<JsonObject>();
        batObj["bq_ok"] = s_bqReady;
        batObj["cx_ok"] = s_cxReady;
        batObj["cx_part"] = s_cxPartInfo;
        batObj["mv"] = s_batCache.mv;
        batObj["ma"] = s_batCache.ma;
        batObj["soc"] = s_batCache.soc;
        batObj["charging"] = s_batCache.charging;
        batObj["chrg_stat"] = s_batCache.chrgStat;
        batObj["vbus_stat"] = s_batCache.vbusStat;

        JsonObject rtcObj = doc["rtc"].to<JsonObject>();
#if defined(HAS_RTC)
        RTC_TimeTypeDef t = {};
        RTC_DateTypeDef d = {};
        _rtc.GetTime(&t);
        _rtc.GetDate(&d);
        char rtcBuf[32];
        snprintf(rtcBuf, sizeof(rtcBuf), "%04u-%02u-%02uT%02u:%02u:%02u",
                 (unsigned)d.Year, (unsigned)d.Month, (unsigned)d.Date,
                 (unsigned)t.Hours, (unsigned)t.Minutes, (unsigned)t.Seconds);
        rtcObj["iso"] = rtcBuf;
        rtcObj["sec"] = t.Seconds;
        rtcObj["ok"] = (d.Month >= 1 && d.Month <= 12 && d.Date >= 1 && d.Date <= 31 && t.Seconds < 60);
#else
        rtcObj["ok"] = false;
#endif

        JsonObject sdObj = doc["sd"].to<JsonObject>();
        sdObj["mounted"] = sdcardMounted;
        if (sdcardMounted) {
            sdObj["card_size_mb"] = static_cast<uint32_t>(SD.cardSize() / (1024ULL * 1024ULL));
            sdObj["total_mb"] = static_cast<uint32_t>(SD.totalBytes() / (1024ULL * 1024ULL));
        }

        doc["littlefs_total"] = LittleFS.totalBytes();
        doc["littlefs_used"] = LittleFS.usedBytes();
        doc["wifi_mac"] = WiFi.macAddress();

        emitDiagJson(doc);
        return true;
    }

    if (sub == "epd_pattern") {
        tft.drawDiagnosticPattern();
        EpdiyDisplayStats st = epdiy_get_display_stats();
        int eofGapMax = 0, eofWorkMax = 0;
        epd_lcd_get_stream_stats(&eofGapMax, &eofWorkMax);
        JsonDocument doc;
        doc["cmd"] = "epd_pattern";
        doc["pmic"] = epd_board_adapter_pmic_name();
        doc["pmic_ok"] = st.lastPmicOk;
        doc["err"] = st.lastDrawErr;
        doc["refresh_ms"] = st.lastRefreshMs;
        doc["full_refreshes"] = st.fullRefreshCount;
        doc["eof_gap_us"] = eofGapMax;
        doc["eof_work_us"] = eofWorkMax;
        emitDiagJson(doc);
        return st.lastPmicOk && (st.lastDrawErr == 0);
    }

    if (sub == "epd_clear") {
        epdiy_force_full_refresh();
        tft.waitFlushIdle(4000);
        serialDevice->println("METALIO_DIAG_JSON:{\"cmd\":\"epd_clear\",\"ok\":true}");
        return true;
    }

    if (sub == "frontlight") {
        int val = arg.isEmpty() ? 0 : arg.toInt();
        if (val < 0) val = 0;
        if (val > 100) val = 100;
        _setBrightness(static_cast<uint8_t>(val));
        JsonDocument doc;
        doc["cmd"] = "frontlight";
        doc["percent"] = s_flPercent;
        doc["duty"] = s_flLastDuty;
        doc["max_duty_cap"] = 102;
        doc["safe"] = (s_flLastDuty <= 102U);
        emitDiagJson(doc);
        return true;
    }

    if (sub == "sd_test") {
        // Strictly write ONLY inside /.Bruce/selftest/ — NEVER modify or delete any other SD files!
        JsonDocument doc;
        doc["cmd"] = "sd_test";
        if (!sdcardMounted) {
            sdcardMounted = setupSdCard();
        }
        doc["mounted"] = sdcardMounted;
        bool ok = false;
        int rootEntries = 0;
        if (sdcardMounted) {
            // Read-only count of existing root entries
            File root = SD.open("/");
            if (root && root.isDirectory()) {
                bool isDir = false;
                while (root.getNextFileName(&isDir) != "") { ++rootEntries; }
                root.close();
            }
            if (!SD.exists("/.Bruce")) SD.mkdir("/.Bruce");
            if (!SD.exists("/.Bruce/selftest")) SD.mkdir("/.Bruce/selftest");
            const char *testPath = "/.Bruce/selftest/rw_check.txt";
            char payload[64];
            snprintf(payload, sizeof(payload), "bruce-metalio-sd-ok-%lu", (unsigned long)millis());
            File wf = SD.open(testPath, FILE_WRITE);
            if (wf) {
                size_t wn = wf.print(payload);
                wf.flush();
                wf.close();
                File rf = SD.open(testPath, FILE_READ);
                if (rf) {
                    String readBack = rf.readString();
                    rf.close();
                    ok = (wn == strlen(payload)) && (readBack == String(payload));
                    doc["bytes"] = static_cast<int>(wn);
                }
            }
            doc["path"] = testPath;
            doc["root_entries"] = rootEntries;
        }
        doc["ok"] = ok;
        emitDiagJson(doc);
        return ok;
    }

    if (sub == "wifi_scan") {
        JsonDocument doc;
        doc["cmd"] = "wifi_scan";
        WiFi.mode(WIFI_STA);
        int n = WiFi.scanNetworks(false, true);
        doc["count"] = n;
        JsonArray aps = doc["aps"].to<JsonArray>();
        for (int i = 0; i < n && i < 5; ++i) {
            JsonObject ap = aps.add<JsonObject>();
            ap["ssid"] = WiFi.SSID(i);
            ap["rssi"] = WiFi.RSSI(i);
            ap["ch"] = WiFi.channel(i);
        }
        WiFi.scanDelete();
        if (!wifiConnected) {
            WiFi.disconnect(true, true);
            WiFi.mode(WIFI_OFF);
        }
        doc["ok"] = (n >= 0);
        emitDiagJson(doc);
        return n >= 0;
    }

    if (sub == "ble_test") {
        // Ensure Wi-Fi is stopped when idle so internal DRAM is available for NimBLE controller
        if (!wifiConnected) {
            WiFi.mode(WIFI_OFF);
        }
        JsonDocument doc;
        doc["cmd"] = "ble_test";
        doc["heap_before"] = ESP.getFreeHeap();
        bool wasInit = NimBLEDevice::isInitialized();
        bool initOk = wasInit ? true : NimBLEDevice::init("Bruce-Metalio-Test");
        bool advOk = false;
        String addrStr = "";
        if (initOk) {
            addrStr = String(NimBLEDevice::getAddress().toString().c_str());
            NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
            if (adv) {
                adv->setName("Bruce-Metalio-Test");
                advOk = adv->start();
                if (advOk) {
                    delay(200);
                    adv->stop();
                }
            }
            if (!wasInit) {
                NimBLEDevice::deinit(true);
            }
        }
        doc["init_ok"] = initOk;
        doc["adv_ok"] = advOk;
        doc["addr"] = addrStr;
        doc["shim_stage"] = metalio_nimble_adv_last_stage();
        doc["shim_rc"] = metalio_nimble_adv_last_rc();
        doc["heap_after"] = ESP.getFreeHeap();
        doc["ok"] = initOk && advOk;
        emitDiagJson(doc);
        return initOk && advOk;
    }

    if (sub == "input_mon") {
        s_inputMon = (arg == "1" || arg == "on" || arg == "true");
        JsonDocument doc;
        doc["cmd"] = "input_mon";
        doc["enabled"] = static_cast<bool>(s_inputMon);
        emitDiagJson(doc);
        return true;
    }

    if (sub == "vcom") {
        int mv = arg.isEmpty() ? EPD_VCOM_MV : arg.toInt();
        if (mv < EPD_VCOM_MIN_MV) mv = EPD_VCOM_MIN_MV;
        if (mv > 2200) mv = 2200;
        epd_set_vcom(mv);
        epdiy_force_full_refresh();
        tft.waitFlushIdle(4000);
        JsonDocument doc;
        doc["cmd"] = "vcom";
        doc["vcom_mv"] = mv;
        doc["ok"] = true;
        emitDiagJson(doc);
        return true;
    }

    if (sub == "touch_read") {
        uint8_t buf[6] = {0};
        uint8_t gmode = 0xFF;
        bool rdOk = i2cReadRegs(TOUCH_I2C_ADDR, kFtRegTdStatus, buf, sizeof(buf), 80);
        i2cReadRegs(TOUCH_I2C_ADDR, kFtRegGMode, &gmode, 1, 80);
        JsonDocument doc;
        doc["cmd"] = "touch_read";
        doc["ready"] = s_touchReady;
        doc["rd_ok"] = rdOk;
        doc["g_mode"] = gmode;
        doc["int_level"] = gpio_get_level(TOUCH_INT_PIN);
        doc["td_status"] = buf[0] & 0x0F;
        doc["event"] = (buf[1] >> 6) & 0x03;
        doc["raw_x"] = ((buf[1] & 0x0F) << 8) | buf[2];
        doc["raw_y"] = ((buf[3] & 0x0F) << 8) | buf[4];
        doc["irq_count"] = static_cast<uint32_t>(s_touchIrqCount);
        doc["sample_count"] = static_cast<uint32_t>(s_touchSampleCount);
        doc["err_count"] = static_cast<uint32_t>(s_touchErrCount);
        doc["last_raw_x"] = static_cast<int>(s_touchLastRawX);
        doc["last_raw_y"] = static_cast<int>(s_touchLastRawY);
        doc["last_x"] = static_cast<unsigned>(s_touchLastBx);
        doc["last_y"] = static_cast<unsigned>(s_touchLastBy);
        emitDiagJson(doc);
        return rdOk;
    }

    serialDevice->println(
        "Usage: metalio_diag <status|epd_pattern|epd_clear|vcom <1000..2200>|frontlight <0..100>|sd_test|wifi_scan|ble_test|input_mon <0|1>|touch_read>"
    );
    return false;
}

void createBoardSerialCommands(SimpleCLI *cli) {
    Command diag = cli->addCommand("metalio_diag", metalioDiagCallback);
    diag.addPosArg("subcmd", "status");
    diag.addPosArg("arg", "");
}
