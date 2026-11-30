#ifndef __SERIAL_CMDS_H__
#define __SERIAL_CMDS_H__

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

extern TaskHandle_t serialcmdsTaskHandle;
extern QueueHandle_t cmdQueue;
extern QueueHandle_t rspQueue;

void startSerialCommandsHandlerTask(bool initQueues = false);

bool parseSerialCommand(const String &command, bool waitForResponse = true, bool mcp = false);
#endif
