#include "safe_write.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// The web server saves from its own task while the UI saves from the main one.
static SemaphoreHandle_t writeLock() {
    static SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    return lock;
}

static bool writeTemporary(fs::FS &fs, const String &path, JsonDocument &doc, size_t expected) {
    File file = fs.open(path, FILE_WRITE);
    if (!file) return false;
    const size_t written = serializeJsonPretty(doc, file);
    file.close();
    if (written != expected) return false;

    File check = fs.open(path, FILE_READ);
    if (!check) return false;
    const size_t stored = check.size();
    check.close();
    return stored == expected;
}

bool writeJsonFileSafely(fs::FS &fs, const String &path, JsonDocument &doc) {
    // An overflowed document is missing settings: keep the previous file instead.
    if (doc.overflowed()) return false;
    const size_t expected = measureJsonPretty(doc);
    if (expected < 5) return false;

    xSemaphoreTake(writeLock(), portMAX_DELAY);
    const String temporary = path + ".tmp";
    const bool ok = writeTemporary(fs, temporary, doc, expected) && fs.rename(temporary, path);
    xSemaphoreGive(writeLock());
    return ok;
}
