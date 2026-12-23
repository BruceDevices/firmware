#include "bundled_apps.h"

#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)

#include <LittleFS.h>

#include "bundledApps.h"
#include "core/sd_functions.h"

#define BUNDLED_APPS_VERSION "8"
#define BUNDLED_APPS_DIR "/scripts/bruise"
#define BUNDLED_APPS_MARKER BUNDLED_APPS_DIR "/.version"

static void installBundledAppsTo(FS &fs) {
    String installed;
    String markerPath = BUNDLED_APPS_MARKER;
    if (fs.exists(markerPath)) {
        File f = fs.open(markerPath, "r");
        if (f) {
            installed = f.readString();
            installed.trim();
            f.close();
        }
    }
    if (installed == BUNDLED_APPS_VERSION) return;

    // LittleFS/SD mkdir is not recursive: create the parent first.
    if (!fs.exists("/scripts")) fs.mkdir("/scripts");
    if (!fs.exists(BUNDLED_APPS_DIR)) fs.mkdir(BUNDLED_APPS_DIR);
    for (unsigned i = 0; i < kBundledAppsCount; i++) {
        String path = String(BUNDLED_APPS_DIR) + "/" + kBundledApps[i].filename;
        int slash = path.lastIndexOf('/');
        if (slash > 0) {
            String parent = path.substring(0, slash);
            if (!fs.exists(parent)) fs.mkdir(parent); // single level below the pack dir
        }
        File f = fs.open(path, "w");
        if (f) {
            f.write((const uint8_t *)kBundledApps[i].content, strlen_P(kBundledApps[i].content));
            f.close();
            Serial.println("[bundled_apps] installed " + path);
        } else {
            Serial.println("[bundled_apps] FAILED to write " + path);
        }
    }
    File marker = fs.open(markerPath, "w");
    if (marker) {
        marker.println(BUNDLED_APPS_VERSION);
        marker.close();
    }
}

void ensureBundledApps(bool sdMounted) {
    installBundledAppsTo(LittleFS);
    // The Scripts menu prefers SD when it has a /scripts folder, so mirror
    // the pack there too or bundled apps would vanish with a card inserted.
    if (sdMounted) installBundledAppsTo(SD);
}

#endif
