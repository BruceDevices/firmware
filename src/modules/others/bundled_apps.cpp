#include "bundled_apps.h"

#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)

#include <LittleFS.h>

#include "bundledApps.h"

#define BUNDLED_APPS_VERSION "1"
#define BUNDLED_APPS_DIR "/scripts/bruise"
#define BUNDLED_APPS_MARKER BUNDLED_APPS_DIR "/.version"

void ensureBundledApps() {
    String installed;
    if (LittleFS.exists(BUNDLED_APPS_MARKER)) {
        File f = LittleFS.open(BUNDLED_APPS_MARKER, "r");
        if (f) {
            installed = f.readString();
            installed.trim();
            f.close();
        }
    }
    if (installed == BUNDLED_APPS_VERSION) return;

    // LittleFS.mkdir is not recursive: create the parent first.
    if (!LittleFS.exists("/scripts")) LittleFS.mkdir("/scripts");
    if (!LittleFS.exists(BUNDLED_APPS_DIR)) LittleFS.mkdir(BUNDLED_APPS_DIR);
    for (unsigned i = 0; i < kBundledAppsCount; i++) {
        String path = String(BUNDLED_APPS_DIR) + "/" + kBundledApps[i].filename;
        File f = LittleFS.open(path, "w");
        if (f) {
            f.write((const uint8_t *)kBundledApps[i].content, strlen_P(kBundledApps[i].content));
            f.close();
            Serial.println("[bundled_apps] installed " + path);
        } else {
            Serial.println("[bundled_apps] FAILED to write " + path);
        }
    }
    File marker = LittleFS.open(BUNDLED_APPS_MARKER, "w");
    if (marker) {
        marker.println(BUNDLED_APPS_VERSION);
        marker.close();
    }
}

#endif
