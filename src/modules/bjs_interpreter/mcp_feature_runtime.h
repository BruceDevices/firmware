#pragma once
#include <Arduino.h>
// body is a compiled-in, audited function body, NOT caller-supplied JavaScript.
// argsJson must already be schema-validated. Result must be allowlisted/redacted
// by the adapter; this runtime deliberately suppresses exception/log text.
bool evaluateMcpFeature(const String &body, const String &argsJson,
                        String &resultJson, String &error,
                        uint32_t timeoutMs = 10000,
                        const String &scriptPath = "/scripts/__mcp_feature.js");
