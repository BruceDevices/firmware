#pragma once

#include <stdint.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#ifdef __cplusplus
extern "C" {
#endif

BaseType_t FirmwareCreateTask(TaskFunction_t entry, const char* name, uint32_t stack_bytes, void* argument,
                              UBaseType_t priority, TaskHandle_t* handle, BaseType_t core, uint32_t stack_caps);

void SdmmcStorage_ReleaseHold(void);

esp_err_t FlashBusAcquire(void);
void FlashBusRelease(void);

#ifdef __cplusplus
}
#endif
