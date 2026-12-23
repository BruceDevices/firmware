#ifndef __BUNDLED_APPS_H__
#define __BUNDLED_APPS_H__

// Writes the firmware-bundled JS apps (embedded_resources/bruise_apps/) to
// LittleFS under /scripts/bruise/ (and to SD too when mounted) when the
// bundled pack version changes.
void ensureBundledApps(bool sdMounted);

#endif
