#pragma once
#include <ArduinoJson.h>

// String is supplied by Arduino or the host-contract harness. Never assemble
// device/radio-controlled JSON strings with quote-only replacements.
inline String mcpTextResult(const String &text, bool isError) {
    JsonDocument doc;
    JsonObject item = doc["content"].to<JsonArray>().add<JsonObject>();
    item["type"] = "text";
    item["text"] = text;
    doc["isError"] = isError;
    String out;
    serializeJson(doc, out);
    return out;
}

inline String mcpLogNotification(const String &text) {
    JsonDocument doc;
    doc["jsonrpc"] = "2.0";
    doc["method"] = "notifications/message";
    doc["params"]["level"] = "info";
    doc["params"]["logger"] = "bruce";
    doc["params"]["data"] = text;
    String out;
    serializeJson(doc, out);
    return out;
}
