#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
// Invoke on the firmware UI/main task only, not directly from transport workers.
// Metadata optional: files[].sha256 (64 lowercase hex), compatibility_verified
// (trusted generator only), ui_keys (trusted source-reviewed native keys).
// Missing hashes require arguments.attest_installed_variant=true, except themes:
// themes always require a pinned JSON sha256.
bool handleMcpAppLifecycle(JsonObjectConst app, JsonObjectConst arguments, JsonDocument &result, String &error);
// MUST be called from stopInterpreterTask before clearing/deleting its handle.
// Without this integration launch/keys/stop fail closed, preventing handle ABA.
void mcpAppLifecycleInterpreterStopped(void *task);
void mcpAppLifecycleEnableOwnershipTracking();
