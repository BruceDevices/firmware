#include "epaper.h"

#if defined(E_PAPER_DISPLAY)
#include <atomic>
#include <globals.h>

// How often the task looks at the dirty flag while idle.
#ifndef EPAPER_POLL_MS
#define EPAPER_POLL_MS 50
#endif
// Drawing must stay quiet this long before a refresh starts, so a screen that is
// built from many calls is shown once, complete, instead of in pieces.
#ifndef EPAPER_SETTLE_MS
#define EPAPER_SETTLE_MS 120
#endif
// ...but never wait longer than this: screens that redraw continuously (spectrum,
// scanners, clocks) still get shown, at whatever pace the panel can manage.
#ifndef EPAPER_MAX_WAIT_MS
#define EPAPER_MAX_WAIT_MS 1000
#endif

static SemaphoreHandle_t epaperLock = nullptr;
static std::atomic<bool> fullRefreshPending{false};

static void epaperFlush(bool fullRefresh) {
    if (epaperLock) xSemaphoreTake(epaperLock, portMAX_DELAY);
    tft.display(fullRefresh);
    if (epaperLock) xSemaphoreGive(epaperLock);
}

static void epaperRefreshTask(void *) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(EPAPER_POLL_MS));
        if (!tft.takeDirty()) continue;

        const unsigned long start = millis();
        do {
            vTaskDelay(pdMS_TO_TICKS(EPAPER_SETTLE_MS));
        } while (tft.takeDirty() && millis() - start < EPAPER_MAX_WAIT_MS);

        // Sleep mode (powerSave.cpp) parks the panel; draws are already blocked
        // by tft_logger, so there is nothing new to show until it wakes.
        if (isSleeping) continue;
        epaperFlush(fullRefreshPending.exchange(false));
    }
}

void epaperStartRefreshTask() {
    static TaskHandle_t handle = nullptr;
    if (handle) return;
    epaperLock = xSemaphoreCreateMutex();
    // Below loopTask/InputHandler (2): a refresh blocks on the panel's BUSY line for
    // up to ~1.5s and must never hold up input or the UI.
    xTaskCreate(epaperRefreshTask, "epaper", 4096, nullptr, 1, &handle);
}

void epaperFlushNow(bool fullRefresh) {
    tft.takeDirty();
    epaperFlush(fullRefreshPending.exchange(false) || fullRefresh);
}

void epaperRequestFullRefresh() { fullRefreshPending.store(true); }

#else
void epaperStartRefreshTask() {}
void epaperFlushNow(bool) {}
void epaperRequestFullRefresh() {}
#endif
