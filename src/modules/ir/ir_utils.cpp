#include "ir_utils.h"

#if defined(ARDUINO_M5STICK_S3)
#include "core/bus_HAL.h"
#include <M5Unified.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static int s_irBoostDepth = 0;
static bool s_irBoostPrev = false;

static SemaphoreHandle_t getIrBoostMutex() {
    static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    return mutex;
}
#endif
#if defined(BRUCE_M5STICK_S3)
static volatile bool s_irRxActive = false;
#endif

void setup_ir_pin(int pin, uint8_t mode) {
    if (bruceConfigPins.SDCARD_bus.checkConflict(pin)) sdcardSPI.end();
    gpio_reset_pin((gpio_num_t)pin);
    pinMode(pin, mode);
}

IrExtPowerGuard::IrExtPowerGuard() {
#if defined(ARDUINO_M5STICK_S3)
    SemaphoreHandle_t m = getIrBoostMutex();
    if (m) xSemaphoreTake(m, portMAX_DELAY);
    bool turnedOn = false;
    if (s_irBoostDepth == 0) {
        lockSysI2CBus();
        s_irBoostPrev = M5.Power.getExtOutput();
        if (!s_irBoostPrev) {
            M5.Power.setExtOutput(true);
            turnedOn = true;
        }
        unlockSysI2CBus();
    }
    s_irBoostDepth++;
    _acquired = true;
    if (m) xSemaphoreGive(m);
    if (turnedOn) vTaskDelay(pdMS_TO_TICKS(100));
#endif
}

bool isIrExtPowerActive() {
#if defined(ARDUINO_M5STICK_S3)
    return s_irBoostDepth > 0;
#else
    return false;
#endif
}

void setIrRxActive(bool active) {
#if defined(BRUCE_M5STICK_S3)
    s_irRxActive = active;
#else
    (void)active;
#endif
}

bool isIrRxActive() {
#if defined(BRUCE_M5STICK_S3)
    return s_irRxActive;
#else
    return false;
#endif
}

IrExtPowerGuard::~IrExtPowerGuard() {
#if defined(ARDUINO_M5STICK_S3)
    if (!_acquired) return;
    SemaphoreHandle_t m = getIrBoostMutex();
    if (m) xSemaphoreTake(m, portMAX_DELAY);
    if (s_irBoostDepth > 0) {
        s_irBoostDepth--;
        if (s_irBoostDepth == 0 && !s_irBoostPrev) {
            lockSysI2CBus();
            M5.Power.setExtOutput(false);
            unlockSysI2CBus();
        }
    }
    if (m) xSemaphoreGive(m);
#endif
}
