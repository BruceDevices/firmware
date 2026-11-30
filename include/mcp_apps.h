#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void mcpAppsBindUiTask();
void mcpAppsPoll();
size_t mcpAppsCount();
void mcpAppsAppendTool(JsonArray tools, size_t index);
bool mcpAppsIsTool(const String &name);
String mcpAppsCall(const String &name, JsonDocument &arguments);
