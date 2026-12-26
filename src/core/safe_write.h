#ifndef __SAFE_WRITE_H__
#define __SAFE_WRITE_H__

#include <ArduinoJson.h>
#include <FS.h>

// Replaces `path` with the serialized document, or leaves the existing file untouched.
// The data goes to a temporary file first and is renamed over the target only once it is
// completely written, so a reset, hang or failed write can never leave an empty file behind.
bool writeJsonFileSafely(fs::FS &fs, const String &path, JsonDocument &doc);

#endif
