#include "epdiy_glue.h"
#include "epdiy_hw_config.h"

#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>

BaseType_t FirmwareCreateTask(TaskFunction_t entry, const char* name, uint32_t stack_bytes, void* argument,
                              UBaseType_t priority, TaskHandle_t* handle, BaseType_t core, uint32_t stack_caps) {
    if (stack_caps != 0) {
        BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(entry, name, stack_bytes, argument, priority, handle, core,
                                                        stack_caps);
        if (ok == pdPASS) {
            return ok;
        }
        // Fallback to internal DRAM if SPIRAM stack creation is unavailable
        return xTaskCreatePinnedToCoreWithCaps(entry, name, stack_bytes, argument, priority, handle, core,
                                               MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return xTaskCreatePinnedToCore(entry, name, stack_bytes, argument, priority, handle, core);
}

void SdmmcStorage_ReleaseHold(void) {
    static const gpio_num_t k_sd_pins[] = {
        SDMMC_CLK_PIN, SDMMC_CMD_PIN, SDMMC_D0_PIN, SDMMC_D1_PIN, SDMMC_D2_PIN, SDMMC_D3_PIN,
    };
    for (size_t i = 0; i < sizeof(k_sd_pins) / sizeof(k_sd_pins[0]); ++i) {
        gpio_hold_dis(k_sd_pins[i]);
    }
}
