#include "DisplayDrivers.h"

#include <Adafruit_GFX.h>
#include <Arduino.h>
#include <SPI.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

#include "epdiy/epd_board_adapter.h"
#include "epdiy/epd_panel.h"
#include "epdiy/epdiy.h"
#include "epdiy/render.h"
#include "epdiy/waveforms/my_waveform.h"

static const char *TAG_EPDISP = "EpdiyDisp";

// Global displayConfig symbol expected by Bruce core
DisplayConfig displayConfig = {
    /* bus        */ (uint8_t)DISPLAY_BUS_PAR8,
    /* driver     */ 0,
    /* width      */ TFT_WIDTH,
    /* height     */ TFT_HEIGHT,
    /* memWidth   */ TFT_WIDTH,
    /* memHeight  */ TFT_HEIGHT,
    /* offsetX    */ 0,
    /* offsetY    */ 0,
    /* colOfs1    */ 0,
    /* rowOfs1    */ 0,
    /* colOfs2    */ 0,
    /* rowOfs2    */ 0,
    /* rotation   */ (uint8_t)ROTATION,
    /* ips        */ false,
    /* invert     */ true,
    /* rgbOrder   */ 0,
    /* cs..bl     */ -1, -1, -1, -1, -1, -1, -1, -1,
    /* spi        */ 0, 0, 0, 0, false, false, false,
    /* d[8]       */ {8, 9, 10, 11, 12, 13, 14, 15},
    /* wr, rd     */ -1, -1,
    /* i2c        */ 1, 0, 1, 0x20,
    /* rgb/dsi    */ -1, -1, -1, -1,
                     {-1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1},
                     false, false, false, 0, 0, 0, 0, 0, 0, 0, 0, 0, nullptr, 0,
    /* epaper     */ 0, 2, false, false,
};

// Track active instance for board helper calls (e.g., long-press HOME full refresh)
static tft_display *s_activeDisplay = nullptr;

// Gamma=2.4 LUT mapping 0..255 -> 0..15 (0=jet black, 15=paper white).
// Stronger gamma darkens mid-grays for rich, crisp contrast on ED047TC2 / E0470A14-AF.
static uint8_t s_gammaLut[256];
static bool s_gammaLutReady = false;

static void initGammaLut() {
    if (s_gammaLutReady) return;
    for (int i = 0; i < 256; ++i) {
        float norm = static_cast<float>(i) / 255.0f;
        int level = static_cast<int>(std::lround(std::pow(norm, 2.4f) * 15.0f));
        if (level < 0) level = 0;
        if (level > 15) level = 15;
        s_gammaLut[i] = static_cast<uint8_t>(level);
    }
    s_gammaLut[0] = 0;
    s_gammaLut[255] = 15;
    s_gammaLutReady = true;
}

// ============================================================================
// PSRAM-backed 16-bit RGB565 Adafruit_GFX Canvas with exact dirty-rect tracking
// Backing store is always 608x342 (physical EPDiy 1216x684 divided by 2).
// ============================================================================
class PsramCanvas16 : public Adafruit_GFX {
public:
    PsramCanvas16(int16_t w, int16_t h) : Adafruit_GFX(w, h) {
        size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * sizeof(uint16_t);
        _buf = static_cast<uint16_t *>(heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!_buf) {
            _buf = static_cast<uint16_t *>(heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT));
        }
        clearDirty();
    }

    ~PsramCanvas16() override {
        if (_buf) {
            heap_caps_free(_buf);
            _buf = nullptr;
        }
    }

    uint16_t *getBuffer() { return _buf; }
    const uint16_t *getBuffer() const { return _buf; }

    void drawPixel(int16_t x, int16_t y, uint16_t color) override {
        if (!_buf || x < 0 || y < 0 || x >= _width || y >= _height) return;
        int16_t cx = x;
        int16_t cy = y;
        switch (rotation) {
            case 1:
                cx = WIDTH - 1 - y;
                cy = x;
                break;
            case 2:
                cx = WIDTH - 1 - x;
                cy = HEIGHT - 1 - y;
                break;
            case 3:
                cx = y;
                cy = HEIGHT - 1 - x;
                break;
            default: break;
        }
        uint16_t &dst = _buf[static_cast<size_t>(cy) * static_cast<size_t>(WIDTH) + static_cast<size_t>(cx)];
        if (dst != color) {
            dst = color;
            markDirtyPoint(cx, cy);
        }
    }

    void fillScreen(uint16_t color) override {
        if (!_buf) return;
        const size_t total = static_cast<size_t>(WIDTH) * static_cast<size_t>(HEIGHT);
        bool changed = false;
        for (size_t i = 0; i < total; ++i) {
            if (_buf[i] != color) {
                _buf[i] = color;
                changed = true;
            }
        }
        if (changed) {
            markDirtyRect(0, 0, WIDTH - 1, HEIGHT - 1);
        }
    }

    void writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override {
        if (!_buf || w <= 0) return;
        if (rotation == 0) {
            if (y < 0 || y >= HEIGHT) return;
            int16_t x0 = std::max<int16_t>(0, x);
            int16_t x1 = std::min<int16_t>(WIDTH - 1, static_cast<int16_t>(x + w - 1));
            if (x0 > x1) return;
            uint16_t *row = _buf + static_cast<size_t>(y) * static_cast<size_t>(WIDTH);
            int16_t first = -1, last = -1;
            for (int16_t i = x0; i <= x1; ++i) {
                if (row[i] != color) {
                    row[i] = color;
                    if (first < 0) first = i;
                    last = i;
                }
            }
            if (first >= 0) markDirtyRect(first, y, last, y);
            return;
        }
        Adafruit_GFX::writeFastHLine(x, y, w, color);
    }

    void writeFillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override {
        if (!_buf || w <= 0 || h <= 0) return;
        if (rotation == 0) {
            int16_t x0 = std::max<int16_t>(0, x);
            int16_t y0 = std::max<int16_t>(0, y);
            int16_t x1 = std::min<int16_t>(WIDTH - 1, static_cast<int16_t>(x + w - 1));
            int16_t y1 = std::min<int16_t>(HEIGHT - 1, static_cast<int16_t>(y + h - 1));
            if (x0 > x1 || y0 > y1) return;
            int16_t minX = WIDTH, minY = HEIGHT, maxX = -1, maxY = -1;
            for (int16_t row = y0; row <= y1; ++row) {
                uint16_t *dst = _buf + static_cast<size_t>(row) * static_cast<size_t>(WIDTH);
                for (int16_t col = x0; col <= x1; ++col) {
                    if (dst[col] != color) {
                        dst[col] = color;
                        if (col < minX) minX = col;
                        if (col > maxX) maxX = col;
                        if (row < minY) minY = row;
                        if (row > maxY) maxY = row;
                    }
                }
            }
            if (maxX >= minX) markDirtyRect(minX, minY, maxX, maxY);
            return;
        }
        Adafruit_GFX::writeFillRect(x, y, w, h, color);
    }

    bool isDirty() const { return _dirty; }
    uint32_t firstDirtyMs() const { return _firstDirtyMs; }
    uint32_t lastDrawMs() const { return _lastDrawMs; }

    void markAllDirty() {
        markDirtyRect(0, 0, WIDTH - 1, HEIGHT - 1);
    }

    bool consumeDirtyRect(int16_t &x0, int16_t &y0, int16_t &x1, int16_t &y1) {
        if (!_dirty) return false;
        x0 = _dirtyMinX;
        y0 = _dirtyMinY;
        x1 = _dirtyMaxX;
        y1 = _dirtyMaxY;
        clearDirty();
        return x1 >= x0 && y1 >= y0;
    }

private:
    void clearDirty() {
        _dirty = false;
        _dirtyMinX = WIDTH;
        _dirtyMinY = HEIGHT;
        _dirtyMaxX = -1;
        _dirtyMaxY = -1;
    }

    void markDirtyPoint(int16_t cx, int16_t cy) {
        const uint32_t now = millis();
        if (!_dirty) {
            _dirty = true;
            _firstDirtyMs = now;
            _dirtyMinX = _dirtyMaxX = cx;
            _dirtyMinY = _dirtyMaxY = cy;
        } else {
            if (cx < _dirtyMinX) _dirtyMinX = cx;
            if (cx > _dirtyMaxX) _dirtyMaxX = cx;
            if (cy < _dirtyMinY) _dirtyMinY = cy;
            if (cy > _dirtyMaxY) _dirtyMaxY = cy;
        }
        _lastDrawMs = now;
    }

    void markDirtyRect(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
        const uint32_t now = millis();
        if (!_dirty) {
            _dirty = true;
            _firstDirtyMs = now;
            _dirtyMinX = x0;
            _dirtyMinY = y0;
            _dirtyMaxX = x1;
            _dirtyMaxY = y1;
        } else {
            if (x0 < _dirtyMinX) _dirtyMinX = x0;
            if (y0 < _dirtyMinY) _dirtyMinY = y0;
            if (x1 > _dirtyMaxX) _dirtyMaxX = x1;
            if (y1 > _dirtyMaxY) _dirtyMaxY = y1;
        }
        _lastDrawMs = now;
    }

    uint16_t *_buf = nullptr;
    bool _dirty = false;
    int16_t _dirtyMinX = 0;
    int16_t _dirtyMinY = 0;
    int16_t _dirtyMaxX = -1;
    int16_t _dirtyMaxY = -1;
    uint32_t _firstDirtyMs = 0;
    uint32_t _lastDrawMs = 0;
};

// ============================================================================
// tft_display implementation (EPDiy parallel backend)
// ============================================================================
struct CanvasGuard {
    SemaphoreHandle_t mu;
    bool locked;
    explicit CanvasGuard(SemaphoreHandle_t m) : mu(m), locked(false) {
        if (mu) locked = (xSemaphoreTake(mu, portMAX_DELAY) == pdTRUE);
    }
    ~CanvasGuard() {
        if (locked && mu) xSemaphoreGive(mu);
    }
};

tft_display::tft_display(int16_t _W, int16_t _H) {
    (void)_W;
    (void)_H;
    s_activeDisplay = this;
}

tft_display::~tft_display() {
    if (_flushTask) {
        vTaskDeleteWithCaps(_flushTask);
        _flushTask = nullptr;
    }
    delete _canvas;
    _canvas = nullptr;
    if (_canvasMutex) {
        vSemaphoreDelete(_canvasMutex);
        _canvasMutex = nullptr;
    }
    if (_epdMutex) {
        vSemaphoreDelete(_epdMutex);
        _epdMutex = nullptr;
    }
    if (s_activeDisplay == this) s_activeDisplay = nullptr;
}

void tft_display::begin(uint32_t speed) {
    (void)speed;
    if (_initialized) return;
    initGammaLut();

    if (!_canvasMutex) _canvasMutex = xSemaphoreCreateMutex();
    if (!_epdMutex) _epdMutex = xSemaphoreCreateMutex();

    if (!_canvas) {
        _canvas = new PsramCanvas16(EPDIY_CANVAS_W, EPDIY_CANVAS_H);
        if (!_canvas || !_canvas->getBuffer()) {
            ESP_LOGE(TAG_EPDISP, "Failed to allocate PSRAM canvas (%dx%d)", EPDIY_CANVAS_W, EPDIY_CANVAS_H);
        }
    }

    // Ensure EPDiy hardware is initialized (idempotent if already initialized in _setup_gpio)
    if (!EpdPanel_IsReady()) {
        EpdPanel_Init();
    }
    // Backing canvas is 608x342 2x integer-scaled to 1216x684 -> rows (2r, 2r+1) are identical
    epd_set_row_double(true);
    _lastPmicOk = EpdPanel_IsReady();

    // Default Bruce rotation (ROTATION=1 -> landscape 608x342, bezel keys on right)
    setRotation(ROTATION);
    setTextSize(1);
    setTextColor(TFT_WHITE, TFT_BLACK);

    // Clear physical panel to a clean white baseline on first boot
    if (EpdPanel_IsReady()) {
        EpdiyHighlevelState *hl = EpdPanel_GetHighlevelState();
        if (hl && hl->front_fb) {
            epd_poweron();
            if (epd_board_adapter_pmic_ok()) {
                epd_clear();
                epd_hl_set_all_white(hl);
                memset(hl->back_fb, 0xFF, static_cast<size_t>(epd_width() / 2) * static_cast<size_t>(epd_height()));
                _lastPmicOk = true;
            } else {
                _lastPmicOk = false;
            }
            epd_poweroff();
        }
    }

    _initialized = true;

    if (!_flushTask) {
        // Pin flush coordinator task to Core 1 with PSRAM stack (saves 8 KB internal DRAM for Wi-Fi/BLE)
        if (xTaskCreatePinnedToCoreWithCaps(
                flushTaskEntry, "epd_flush", 8192, this, 3, &_flushTask, 1,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            xTaskCreatePinnedToCore(flushTaskEntry, "epd_flush", 8192, this, 3, &_flushTask, 1);
        }
    }
}

void tft_display::init(uint8_t tc) {
    (void)tc;
    begin();
}

void tft_display::setRotation(uint8_t r) {
    _rotation = static_cast<uint8_t>(r & 3);
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        // Bruce r=0 (portrait, bezel bottom)  -> canvas k=3 (cx=y, cy=341-x) -> 342x608
        // Bruce r=1 (landscape, bezel right)  -> canvas k=0 (cx=x, cy=y)     -> 608x342
        // Bruce r=2 (portrait 180, bezel top) -> canvas k=1 (cx=607-y, cy=x) -> 342x608
        // Bruce r=3 (landscape 180, bezel L)  -> canvas k=2 (cx=607-x, cy=341-y) -> 608x342
        _canvas->setRotation(static_cast<uint8_t>((_rotation + 3) & 3));
    }
}

uint8_t tft_display::rgb565ToGray4(uint16_t color, bool inverted) {
    const uint16_t r = ((color >> 11) & 0x1F) * 255U / 31U;
    const uint16_t g = ((color >> 5) & 0x3F) * 255U / 63U;
    const uint16_t b = (color & 0x1F) * 255U / 31U;
    const uint16_t luma = (r * 299U + g * 587U + b * 114U) / 1000U;
    const uint16_t vmax = std::max(r, std::max(g, b));
    const uint16_t vmin = std::min(r, std::min(g, b));
    const uint16_t chroma = vmax - vmin;

    if (inverted) {
        // Dark-mode UI -> crisp black ink on pure white paper.
        // Black/near-black background maps cleanly to white paper (15).
        if (vmax <= 12U) return 15U;
        // Saturated UI foreground colors (e.g. Bruce purple 0xA80F, secondary 0xCB76,
        // red/blue/green/cyan/yellow icons, borders, and text) drive full dark ink so
        // low-green hues like purple do not wash out to light gray.
        if (chroma >= 36U) {
            uint32_t strength = std::max(luma, vmax);
            uint32_t boosted = (strength * 3U) / 2U;
            if (boosted > 255U) boosted = 255U;
            return s_gammaLut[255U - boosted];
        }
        // Achromatic grayscale (white text, grays, 16-level ramp, B&W images) preserves
        // full 16-level smoothness with dark-ink gamma=2.4.
        return s_gammaLut[255U - luma];
    }

    return s_gammaLut[luma > 255U ? 255U : luma];
}

void tft_display::flushTaskEntry(void *arg) {
    static_cast<tft_display *>(arg)->flushTaskLoop();
}

void tft_display::flushTaskLoop() {
    static constexpr uint32_t kDebounceQuietMs = 75;
    static constexpr uint32_t kMaxCoalesceMs = 350;

    while (true) {
        // Wait for either an explicit flush signal or periodic debounce check (15 ms)
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(15));

        if (_flushSuspended || !_canvas || !EpdPanel_IsReady()) {
            continue;
        }

        bool shouldFlush = false;
        bool forceFull = false;

        if (_flushRequested) {
            shouldFlush = true;
            forceFull = _forceFullRequested;
            _flushRequested = false;
            _forceFullRequested = false;
        } else {
            CanvasGuard lock(_canvasMutex);
            if (_canvas->isDirty()) {
                const uint32_t now = millis();
                const uint32_t quietMs = now - _canvas->lastDrawMs();
                const uint32_t ageMs = now - _canvas->firstDirtyMs();
                if (quietMs >= kDebounceQuietMs || ageMs >= kMaxCoalesceMs) {
                    shouldFlush = true;
                }
            }
        }

        if (shouldFlush) {
            performFlush(forceFull);
        }
    }
}

void tft_display::performFlush(bool forceFull) {
    if (!EpdPanel_IsReady() || !_canvas || !_canvas->getBuffer()) return;
    EpdiyHighlevelState *hl = EpdPanel_GetHighlevelState();
    if (!hl || !hl->front_fb || !hl->back_fb) return;

    if (_epdMutex) xSemaphoreTake(_epdMutex, portMAX_DELAY);
    _flushingNow = true;

    int16_t x0 = 0, y0 = 0, x1 = EPDIY_CANVAS_W - 1, y1 = EPDIY_CANVAS_H - 1;
    bool hasDirty = false;
    bool anyFbChange = false;
    bool hasMidGray = false;

    {
        CanvasGuard lock(_canvasMutex);
        if (forceFull) {
            _canvas->consumeDirtyRect(x0, y0, x1, y1);
            x0 = 0;
            y0 = 0;
            x1 = EPDIY_CANVAS_W - 1;
            y1 = EPDIY_CANVAS_H - 1;
            hasDirty = true;
        } else {
            hasDirty = _canvas->consumeDirtyRect(x0, y0, x1, y1);
        }

        if (hasDirty) {
            const uint16_t *srcBuf = _canvas->getBuffer();
            uint8_t *frontFb = hl->front_fb;
            const uint8_t *backFb = hl->back_fb;
            const bool inv = _inverted;

            for (int16_t cy = y0; cy <= y1; ++cy) {
                const uint16_t *srcRow = srcBuf + static_cast<size_t>(cy) * EPDIY_CANVAS_W;
                uint8_t *dstRow0 = frontFb + static_cast<size_t>(cy * 2) * EPDIY_CANVAS_W;
                uint8_t *dstRow1 = dstRow0 + EPDIY_CANVAS_W;
                const uint8_t *bkRow0 = backFb + static_cast<size_t>(cy * 2) * EPDIY_CANVAS_W;
                for (int16_t cx = x0; cx <= x1; ++cx) {
                    const uint8_t g4 = rgb565ToGray4(srcRow[cx], inv);
                    if (g4 > 1 && g4 < 14) hasMidGray = true;
                    const uint8_t packed = static_cast<uint8_t>((g4 << 4) | g4);
                    dstRow0[cx] = packed;
                    dstRow1[cx] = packed;
                    if (bkRow0[cx] != packed) anyFbChange = true;
                }
            }
        }
    }

    if (!hasDirty || (!forceFull && !anyFbChange)) {
        _flushingNow = false;
        if (_epdMutex) xSemaphoreGive(_epdMutex);
        return;
    }

    const uint32_t dirtyPixels = static_cast<uint32_t>(x1 - x0 + 1) * static_cast<uint32_t>(y1 - y0 + 1);
    const uint32_t totalPixels = static_cast<uint32_t>(EPDIY_CANVAS_W) * static_cast<uint32_t>(EPDIY_CANVAS_H);
    const bool largeChange = (dirtyPixels * 100U) >= (totalPixels * 85U);
    const bool doFull = forceFull || (_refreshCount == 0) || (_partialsSinceFull >= 10) ||
                        (largeChange && _partialsSinceFull >= 3);

    const int64_t tStart = esp_timer_get_time();
    epd_poweron();
    const bool pmicOk = epd_board_adapter_pmic_ok();
    _lastPmicOk = pmicOk;

    enum EpdDrawError err = EPD_DRAW_SUCCESS;
    if (pmicOk) {
        const int temp = static_cast<int>(epd_ambient_temperature());
        if (doFull) {
            epd_hl_waveform(hl, &MY_WAVEFORM);
            err = epd_hl_update_screen_full(hl, MODE_GC16, temp);
            if (err == EPD_DRAW_SUCCESS) {
                ++_fullRefreshCount;
                _partialsSinceFull = 0;
            }
        } else {
            // Map logical dirty rect [x0..x1, y0..y1] -> physical 2x rect
            EpdRect area;
            area.x = static_cast<int>(x0) * 2;
            area.y = static_cast<int>(y0) * 2;
            area.width = static_cast<int>(x1 - x0 + 1) * 2;
            area.height = static_cast<int>(y1 - y0 + 1) * 2;

            // Use full MY_WAVEFORM (complete DU / full GL16) instead of trimmed fast waveforms
            // so blacks drive all the way to crisp, dark newspaper-ink density.
            epd_hl_waveform(hl, &MY_WAVEFORM);
            const bool useDu = (!hasMidGray) && ((dirtyPixels * 100U) <= (totalPixels * 60U));
            err = epd_hl_update_area(hl, useDu ? MODE_DU : MODE_GL16, temp, area);
            if (err == EPD_DRAW_SUCCESS) {
                ++_partialRefreshCount;
                ++_partialsSinceFull;
            }
        }
        ++_refreshCount;
    } else {
        err = EPD_DRAW_EMPTY_LINE_QUEUE;
    }
    epd_poweroff();

    _lastDrawErr = static_cast<int>(err);
    _lastRefreshMs = static_cast<uint32_t>((esp_timer_get_time() - tStart) / 1000);
    _flushingNow = false;
    if (_epdMutex) xSemaphoreGive(_epdMutex);
}

void tft_display::display(bool fullRefresh) {
    if (!_initialized) return;
    if (fullRefresh) _forceFullRequested = true;
    _flushRequested = true;
    if (_flushTask) {
        xTaskNotifyGive(_flushTask);
    } else {
        performFlush(fullRefresh);
    }
}

void tft_display::waitFlushIdle(uint32_t timeoutMs) {
    const uint32_t start = millis();
    while ((_flushRequested || _flushingNow) && (millis() - start < timeoutMs)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void tft_display::suspendFlushing(bool suspend) {
    _flushSuspended = suspend;
    if (suspend) {
        waitFlushIdle(3000);
    }
}

EpdiyDisplayStats tft_display::getStats() const {
    EpdiyDisplayStats st = {};
    st.panelReady = EpdPanel_IsReady();
    st.lastPmicOk = _lastPmicOk;
    st.refreshCount = _refreshCount;
    st.fullRefreshCount = _fullRefreshCount;
    st.partialRefreshCount = _partialRefreshCount;
    st.lastRefreshMs = _lastRefreshMs;
    st.lastDrawErr = _lastDrawErr;
    st.inverted = _inverted;
    st.rotation = _rotation;
    return st;
}

void tft_display::drawDiagnosticPattern() {
    if (!_canvas) return;
    const int16_t W = width();
    const int16_t H = height();
    // Draw a crisp diagnostic pattern: white background, black border, corner markers,
    // 16-level grayscale ramp, and centered label.
    const uint16_t bg = _inverted ? TFT_BLACK : TFT_WHITE;
    const uint16_t fg = _inverted ? TFT_WHITE : TFT_BLACK;
    fillScreen(bg);
    drawRect(0, 0, W, H, fg);
    drawRect(2, 2, W - 4, H - 4, fg);
    // Corner markers to verify orientation & touch alignment
    fillRect(8, 8, 28, 28, fg);
    drawRect(W - 36, 8, 28, 28, fg);
    drawRect(8, H - 36, 28, 28, fg);
    fillCircle(W - 22, H - 22, 12, fg);

    // 16-step grayscale bar across the middle
    const int16_t barY = H / 2 - 20;
    const int16_t barH = 56;
    const int16_t marginX = 24;
    const int16_t barW = W - marginX * 2;
    for (int i = 0; i < 16; ++i) {
        uint8_t v = static_cast<uint8_t>(i * 17);
        uint16_t c = color565(v, v, v);
        int16_t sx = marginX + (barW * i) / 16;
        int16_t sw = (barW * (i + 1)) / 16 - (barW * i) / 16;
        fillRect(sx, barY, sw, barH, c);
    }
    drawRect(marginX - 1, barY - 1, barW + 2, barH + 2, fg);

    setTextColor(fg, bg);
    setTextSize(3);
    drawCentreString("BRUCE x METALIO E-INK4+", W / 2, 24, 1);
    setTextSize(2);
    char info[64];
    snprintf(info, sizeof(info), "608x342 -> 1216x684  rot=%u", (unsigned)_rotation);
    drawCentreString(info, W / 2, 62, 1);
    drawCentreString("TL=[SOLID]  TR=[BOX]  BL=[BOX]  BR=[DOT]", W / 2, H - 56, 1);

    // Synchronous full GC16 flush so CLI callers immediately get timing & PWR_GOOD
    performFlush(true);
}

// ============================================================================
// Drawing primitives forwarding to PsramCanvas16
// ============================================================================
void tft_display::drawPixel(int32_t x, int32_t y, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawPixel(static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<uint16_t>(color));
}

void tft_display::drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawLine(x0, y0, x1, y1, static_cast<uint16_t>(color));
}

void tft_display::drawFastHLine(int32_t x, int32_t y, int32_t w, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawFastHLine(x, y, w, static_cast<uint16_t>(color));
}

void tft_display::drawFastVLine(int32_t x, int32_t y, int32_t h, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawFastVLine(x, y, h, static_cast<uint16_t>(color));
}

void tft_display::drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawRect(x, y, w, h, static_cast<uint16_t>(color));
}

void tft_display::fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->fillRect(x, y, w, h, static_cast<uint16_t>(color));
}

void tft_display::fillRectHGradient(
    int16_t x, int16_t y, int16_t w, int16_t h, uint32_t color1, uint32_t color2
) {
    (void)color2;
    fillRect(x, y, w, h, color1);
}

void tft_display::fillRectVGradient(
    int16_t x, int16_t y, int16_t w, int16_t h, uint32_t color1, uint32_t color2
) {
    (void)color2;
    fillRect(x, y, w, h, color1);
}

void tft_display::fillScreen(uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->fillScreen(static_cast<uint16_t>(color));
}

void tft_display::drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawRoundRect(x, y, w, h, r, static_cast<uint16_t>(color));
}

void tft_display::fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->fillRoundRect(x, y, w, h, r, static_cast<uint16_t>(color));
}

void tft_display::drawCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawCircle(x0, y0, r, static_cast<uint16_t>(color));
}

void tft_display::fillCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->fillCircle(x0, y0, r, static_cast<uint16_t>(color));
}

void tft_display::drawTriangle(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color
) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->drawTriangle(x0, y0, x1, y1, x2, y2, static_cast<uint16_t>(color));
}

void tft_display::fillTriangle(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color
) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->fillTriangle(x0, y0, x1, y1, x2, y2, static_cast<uint16_t>(color));
}

void tft_display::drawEllipse(int16_t x0, int16_t y0, int32_t rx, int32_t ry, uint16_t color) {
    if (!_canvas || rx < 0 || ry < 0) return;
    CanvasGuard lock(_canvasMutex);
    if (rx == 0 || ry == 0) {
        _canvas->drawLine(x0 - rx, y0 - ry, x0 + rx, y0 + ry, color);
        return;
    }
    const float frx = static_cast<float>(rx);
    const float fry = static_cast<float>(ry);
    for (int32_t x = -rx; x <= rx; ++x) {
        const float t = static_cast<float>(x) / frx;
        const int32_t y = static_cast<int32_t>(std::lround(fry * std::sqrt(std::max(0.0f, 1.0f - t * t))));
        _canvas->drawPixel(x0 + x, y0 + y, color);
        _canvas->drawPixel(x0 + x, y0 - y, color);
    }
    for (int32_t y = -ry; y <= ry; ++y) {
        const float t = static_cast<float>(y) / fry;
        const int32_t x = static_cast<int32_t>(std::lround(frx * std::sqrt(std::max(0.0f, 1.0f - t * t))));
        _canvas->drawPixel(x0 + x, y0 + y, color);
        _canvas->drawPixel(x0 - x, y0 + y, color);
    }
}

void tft_display::fillEllipse(int16_t x0, int16_t y0, int32_t rx, int32_t ry, uint16_t color) {
    if (!_canvas || rx < 0 || ry < 0 || ry == 0) return;
    CanvasGuard lock(_canvasMutex);
    const float frx = static_cast<float>(rx);
    const float fry = static_cast<float>(ry);
    for (int32_t y = -ry; y <= ry; ++y) {
        const float t = static_cast<float>(y) / fry;
        const int32_t x = static_cast<int32_t>(std::lround(frx * std::sqrt(std::max(0.0f, 1.0f - t * t))));
        _canvas->drawFastHLine(x0 - x, y0 + y, x * 2 + 1, color);
    }
}

void tft_display::drawArc(
    int32_t x, int32_t y, int32_t r, int32_t ir, uint32_t startAngle, uint32_t endAngle,
    uint32_t fg_color, uint32_t bg_color, bool smoothArc
) {
    (void)bg_color;
    (void)smoothArc;
    if (!_canvas || r <= 0) return;
    CanvasGuard lock(_canvasMutex);
    const uint16_t c = static_cast<uint16_t>(fg_color);
    const float start = static_cast<float>(startAngle + 90);
    float sweep = static_cast<float>(endAngle) - static_cast<float>(startAngle);
    if (sweep <= 0.0f) sweep += 360.0f;
    if (sweep > 360.0f) sweep = 360.0f;
    const int32_t outer2 = r * r;
    const int32_t inner2 = ir > 0 ? ir * ir : 0;
    for (int32_t dy = -r; dy <= r; ++dy) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            const int32_t d2 = dx * dx + dy * dy;
            if (d2 > outer2 || d2 < inner2) continue;
            float a = std::atan2(static_cast<float>(dy), static_cast<float>(dx)) * 180.0f / 3.14159265f;
            float rel = a - start;
            while (rel < 0.0f) rel += 360.0f;
            while (rel >= 360.0f) rel -= 360.0f;
            if (rel <= sweep) _canvas->drawPixel(x + dx, y + dy, c);
        }
    }
}

void tft_display::drawWideLine(
    float ax, float ay, float bx, float by, float wd, uint32_t fg_color, uint32_t bg_color
) {
    (void)bg_color;
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    const uint16_t c = static_cast<uint16_t>(fg_color);
    float dx = bx - ax;
    float dy = by - ay;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len == 0.0f) {
        _canvas->drawPixel(static_cast<int16_t>(ax), static_cast<int16_t>(ay), c);
        return;
    }
    float nx = -dy / len;
    float ny = dx / len;
    int32_t half = static_cast<int32_t>(std::ceil(wd / 2.0f));
    for (int32_t i = -half; i <= half; ++i) {
        float ox = nx * static_cast<float>(i);
        float oy = ny * static_cast<float>(i);
        _canvas->drawLine(
            static_cast<int16_t>(ax + ox),
            static_cast<int16_t>(ay + oy),
            static_cast<int16_t>(bx + ox),
            static_cast<int16_t>(by + oy),
            c
        );
    }
}

void tft_display::drawXBitmap(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, uint16_t color
) {
    if (!_canvas || !bitmap) return;
    CanvasGuard lock(_canvasMutex);
    const int16_t rowBytes = (w + 7) / 8;
    for (int16_t j = 0; j < h; ++j) {
        for (int16_t i = 0; i < w; ++i) {
            uint8_t byte = bitmap[j * rowBytes + (i >> 3)];
            if (byte & (0x80 >> (i & 7))) _canvas->drawPixel(x + i, y + j, color);
        }
    }
}

void tft_display::drawXBitmap(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, uint16_t color, uint16_t bg
) {
    if (!_canvas || !bitmap) return;
    CanvasGuard lock(_canvasMutex);
    const int16_t rowBytes = (w + 7) / 8;
    for (int16_t j = 0; j < h; ++j) {
        for (int16_t i = 0; i < w; ++i) {
            uint8_t byte = bitmap[j * rowBytes + (i >> 3)];
            bool bit = (byte & (0x80 >> (i & 7))) != 0;
            _canvas->drawPixel(x + i, y + j, bit ? color : bg);
        }
    }
}

void tft_display::pushImage(int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t *data) {
    if (!_canvas || !data) return;
    CanvasGuard lock(_canvasMutex);
    for (int32_t row = 0; row < h; ++row) {
        for (int32_t col = 0; col < w; ++col) {
            uint16_t color = data[row * w + col];
            if (_swapBytes) color = static_cast<uint16_t>((color >> 8) | (color << 8));
            _canvas->drawPixel(x + col, y + row, color);
        }
    }
}

void tft_display::pushImage(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t *data) {
    pushImage(x, y, w, h, static_cast<const uint16_t *>(data));
}

void tft_display::pushImage(
    int32_t x, int32_t y, int32_t w, int32_t h, uint8_t *data, bool bpp8, uint16_t *cmap
) {
    if (!_canvas || !data || !bpp8 || !cmap) return;
    CanvasGuard lock(_canvasMutex);
    for (int32_t row = 0; row < h; ++row) {
        for (int32_t col = 0; col < w; ++col) {
            _canvas->drawPixel(x + col, y + row, cmap[data[row * w + col]]);
        }
    }
}

void tft_display::pushImage(
    int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t *data, bool bpp8, uint16_t *cmap
) {
    pushImage(x, y, w, h, const_cast<uint8_t *>(data), bpp8, cmap);
}

void tft_display::invertDisplay(bool i) {
    if (_inverted == i) return;
    _inverted = i;
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        _canvas->markAllDirty();
    }
    display(true);
}

void tft_display::sleep(bool value) {
    suspendFlushing(value);
    if (value && EpdPanel_IsReady()) {
        if (_epdMutex) xSemaphoreTake(_epdMutex, portMAX_DELAY);
        epd_board_adapter_pmic_enter_sleep();
        if (_epdMutex) xSemaphoreGive(_epdMutex);
    }
}

void tft_display::setSwapBytes(bool swap) { _swapBytes = swap; }
bool tft_display::getSwapBytes() const { return _swapBytes; }

uint16_t tft_display::color565(uint8_t r, uint8_t g, uint8_t b) const {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

int16_t tft_display::textWidth(const String &s, uint8_t font) const { return textWidth(s.c_str(), font); }

int16_t tft_display::textWidth(const char *s, uint8_t font) const {
    (void)font;
    if (!_canvas || !s) return 0;
    int16_t x1, y1;
    uint16_t w = 0, h = 0;
    _canvas->getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
    return static_cast<int16_t>(w);
}

void tft_display::setCursor(int16_t x, int16_t y) {
    if (!_canvas) return;
    CanvasGuard lock(_canvasMutex);
    _canvas->setCursor(x, y);
}

int16_t tft_display::getCursorX() const { return _canvas ? _canvas->getCursorX() : 0; }
int16_t tft_display::getCursorY() const { return _canvas ? _canvas->getCursorY() : 0; }

void tft_display::setTextSize(uint8_t s) {
    _textSize = s ? s : 1;
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        _canvas->setTextSize(_textSize);
    }
}

void tft_display::setTextColor(uint16_t c) {
    _textColor = c;
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        _canvas->setTextColor(c);
    }
}

void tft_display::setTextColor(uint16_t c, uint16_t b, bool bgfill) {
    (void)bgfill;
    _textColor = c;
    _textBgColor = b;
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        _canvas->setTextColor(c, b);
    }
}

void tft_display::setTextDatum(uint8_t d) { _textDatum = d; }
uint8_t tft_display::getTextDatum() const { return _textDatum; }
void tft_display::setTextFont(uint8_t f) { _textFont = f; }

void tft_display::setTextWrap(bool wrapX, bool wrapY) {
    (void)wrapY;
    if (_canvas) {
        CanvasGuard lock(_canvasMutex);
        _canvas->setTextWrap(wrapX);
    }
}

int16_t tft_display::drawAlignedString(const String &s, int32_t x, int32_t y, uint8_t datum) {
    if (!_canvas) return 0;
    CanvasGuard lock(_canvasMutex);
    int16_t x1, y1;
    uint16_t w = 0, h = 0;
    _canvas->getTextBounds(s.c_str(), 0, 0, &x1, &y1, &w, &h);
    int32_t cx = x;
    int32_t cy = y;
    switch (datum) {
        case TC_DATUM: cx -= w / 2; break;
        case TR_DATUM: cx -= w; break;
        case ML_DATUM: cy -= h / 2; break;
        case MC_DATUM:
            cx -= w / 2;
            cy -= h / 2;
            break;
        case MR_DATUM:
            cx -= w;
            cy -= h / 2;
            break;
        case BC_DATUM:
            cx -= w / 2;
            cy -= h;
            break;
        case BR_DATUM:
            cx -= w;
            cy -= h;
            break;
        case BL_DATUM: cy -= h; break;
        default: break;
    }
    const int16_t oldX = _canvas->getCursorX();
    const int16_t oldY = _canvas->getCursorY();
    _canvas->setCursor(cx, cy);
    _canvas->print(s);
    _canvas->setCursor(oldX, oldY);
    return static_cast<int16_t>(w);
}

int16_t tft_display::drawString(const String &string, int32_t x, int32_t y, uint8_t font) {
    (void)font;
    return drawAlignedString(string, x, y, _textDatum);
}

int16_t tft_display::drawCentreString(const String &string, int32_t x, int32_t y, uint8_t font) {
    (void)font;
    return drawAlignedString(string, x, y, TC_DATUM);
}

int16_t tft_display::drawRightString(const String &string, int32_t x, int32_t y, uint8_t font) {
    (void)font;
    return drawAlignedString(string, x, y, TR_DATUM);
}

size_t tft_display::write(uint8_t c) {
    if (!_canvas) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->write(c);
}

size_t tft_display::write(const uint8_t *buffer, size_t size) {
    if (!_canvas || !buffer) return 0;
    CanvasGuard lock(_canvasMutex);
    size_t written = 0;
    for (size_t i = 0; i < size; ++i) written += _canvas->write(buffer[i]);
    return written;
}

size_t tft_display::print(const char *val) {
    if (!_canvas || !val) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->print(val);
}

size_t tft_display::println(const char *val) {
    if (!_canvas || !val) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->println(val);
}

size_t tft_display::print(const String &val) {
    if (!_canvas) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->print(val);
}

size_t tft_display::println(const String &val) {
    if (!_canvas) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->println(val);
}

size_t tft_display::println() {
    if (!_canvas) return 0;
    CanvasGuard lock(_canvasMutex);
    return _canvas->println();
}

size_t tft_display::printf(const char *fmt, ...) {
    if (!_canvas || !fmt) return 0;
    va_list args;
    va_start(args, fmt);
    char stackBuf[160];
    int len = vsnprintf(stackBuf, sizeof(stackBuf), fmt, args);
    va_end(args);
    if (len < 0) return 0;
    if (static_cast<size_t>(len) < sizeof(stackBuf)) return print(stackBuf);
    std::unique_ptr<char[]> buf(new char[len + 1]);
    va_start(args, fmt);
    vsnprintf(buf.get(), len + 1, fmt, args);
    va_end(args);
    return print(buf.get());
}

int16_t tft_display::width() const {
    if (_canvas) return _canvas->width();
    return (_rotation & 1) ? EPDIY_CANVAS_W : EPDIY_CANVAS_H;
}

int16_t tft_display::height() const {
    if (_canvas) return _canvas->height();
    return (_rotation & 1) ? EPDIY_CANVAS_H : EPDIY_CANVAS_W;
}

SPIClass &tft_display::getSPIinstance() const { return SPI; }
void tft_display::writecommand(uint8_t c) { (void)c; }
uint32_t tft_display::getTextColor() const { return _textColor; }
uint32_t tft_display::getTextBgColor() const { return _textBgColor; }
uint8_t tft_display::getTextSize() const { return _textSize; }
uint8_t tft_display::getRotation() const { return _rotation; }
int16_t tft_display::fontHeight(int16_t font) const {
    (void)font;
    return static_cast<int16_t>(_textSize * 8);
}
PsramCanvas16 *tft_display::native() { return _canvas; }

void epdiy_force_full_refresh() {
    if (s_activeDisplay) s_activeDisplay->display(true);
}

EpdiyDisplayStats epdiy_get_display_stats() {
    if (s_activeDisplay) return s_activeDisplay->getStats();
    EpdiyDisplayStats empty = {};
    return empty;
}

// ============================================================================
// Software RGB565 tft_sprite (identical API to DisplayDrivers/backends/swsprite)
// ============================================================================
tft_sprite::tft_sprite(tft_display *parent) : _display(parent) {}

void *tft_sprite::createSprite(int16_t w, int16_t h, uint8_t frames) {
    (void)frames;
    if (w <= 0 || h <= 0) return nullptr;
    _width = w;
    _height = h;
    _buffer.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    return _buffer.data();
}

void tft_sprite::deleteSprite() {
    _buffer.clear();
    _buffer.shrink_to_fit();
    _width = _height = 0;
}

void tft_sprite::fillScreen(uint32_t color) { fillRect(0, 0, _width, _height, color); }
void tft_sprite::setColorDepth(uint8_t depth) { _colorDepth = depth; }
void tft_sprite::setCursor(int16_t x, int16_t y) {
    _cursorX = x;
    _cursorY = y;
}
void tft_sprite::setTextColor(uint16_t c) { _textColor = c; }
void tft_sprite::setTextColor(uint16_t c, uint16_t b) {
    _textColor = c;
    _textBgColor = b;
}
void tft_sprite::setTextSize(uint8_t s) { _textSize = s ? s : 1; }
void tft_sprite::setTextDatum(uint8_t d) { _textDatum = d; }

void tft_sprite::fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (!_hasBuffer() || w <= 0 || h <= 0) return;
    int32_t x0 = std::max<int32_t>(0, x);
    int32_t y0 = std::max<int32_t>(0, y);
    int32_t x1 = std::min<int32_t>(_width, x + w);
    int32_t y1 = std::min<int32_t>(_height, y + h);
    uint16_t c = static_cast<uint16_t>(color);
    for (int32_t row = y0; row < y1; ++row) {
        uint16_t *line = &_buffer[static_cast<size_t>(row) * static_cast<size_t>(_width)];
        std::fill(line + x0, line + x1, c);
    }
}

void tft_sprite::drawFastVLine(int32_t x, int32_t y, int32_t h, uint32_t color) {
    fillRect(x, y, 1, h, color);
}

void tft_sprite::fillCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (!_hasBuffer() || r < 0) return;
    uint16_t c = static_cast<uint16_t>(color);
    for (int32_t y = -r; y <= r; ++y) {
        int32_t dx = static_cast<int32_t>(std::sqrt(static_cast<float>(r * r - y * y)));
        drawHLine(x0 - dx, y0 + y, dx * 2, c);
    }
}

void tft_sprite::drawCircle(int32_t x0, int32_t y0, int32_t r, uint32_t color) {
    if (!_hasBuffer() || r < 0) return;
    int32_t f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r;
    auto plot = [&](int32_t px, int32_t py) { setPixel(px, py, static_cast<uint16_t>(color)); };
    plot(x0, y0 + r);
    plot(x0, y0 - r);
    plot(x0 + r, y0);
    plot(x0 - r, y0);
    while (x < y) {
        if (f >= 0) {
            y--;
            ddF_y += 2;
            f += ddF_y;
        }
        x++;
        ddF_x += 2;
        f += ddF_x;
        plot(x0 + x, y0 + y);
        plot(x0 - x, y0 + y);
        plot(x0 + x, y0 - y);
        plot(x0 - x, y0 - y);
        plot(x0 + y, y0 + x);
        plot(x0 - y, y0 + x);
        plot(x0 + y, y0 - x);
        plot(x0 - y, y0 - x);
    }
}

void tft_sprite::fillEllipse(int16_t x0, int16_t y0, int32_t rx, int32_t ry, uint16_t color) {
    if (!_hasBuffer() || rx < 0 || ry < 0) return;
    int32_t rx2 = rx * rx, ry2 = ry * ry, x = 0, y = ry;
    int64_t px = 0, py = 2LL * rx2 * y;
    int64_t p = std::llround(ry2 - (rx2 * ry) + (0.25 * rx2));
    while (px < py) {
        ++x;
        px += 2LL * ry2;
        if (p < 0) p += ry2 + px;
        else {
            --y;
            py -= 2LL * rx2;
            p += ry2 + px - py;
        }
        drawHLine(x0 - x, y0 + y, x * 2, color);
        drawHLine(x0 - x, y0 - y, x * 2, color);
    }
    p = std::llround(ry2 * (x + 0.5) * (x + 0.5) + rx2 * (y - 1) * (y - 1) - rx2 * ry2);
    while (y >= 0) {
        drawHLine(x0 - x, y0 + y, x * 2, color);
        drawHLine(x0 - x, y0 - y, x * 2, color);
        --y;
        py -= 2LL * rx2;
        if (p > 0) p += rx2 - py;
        else {
            ++x;
            px += 2LL * ry2;
            p += rx2 - py + px;
        }
    }
}

void tft_sprite::fillTriangle(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color
) {
    if (!_hasBuffer()) return;
    uint16_t c = static_cast<uint16_t>(color);
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    if (y1 > y2) { std::swap(y1, y2); std::swap(x1, x2); }
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    auto drawSpan = [&](int32_t y, int32_t xa, int32_t xb) {
        if (y < 0 || y >= _height) return;
        if (xa > xb) std::swap(xa, xb);
        xa = std::max<int32_t>(0, xa);
        xb = std::min<int32_t>(_width - 1, xb);
        drawHLine(xa, y, xb - xa + 1, c);
    };
    auto edge = [](int32_t y0, int32_t x0, int32_t y1, int32_t x1, int32_t y) -> int32_t {
        if (y1 == y0) return x0;
        return x0 + (x1 - x0) * (y - y0) / (y1 - y0);
    };
    for (int32_t y = y0; y <= y1; ++y) drawSpan(y, edge(y0, x0, y2, x2, y), edge(y0, x0, y1, x1, y));
    for (int32_t y = y1; y <= y2; ++y) drawSpan(y, edge(y0, x0, y2, x2, y), edge(y1, x1, y2, x2, y));
}

void tft_sprite::pushSprite(int32_t x, int32_t y, uint32_t transparent) {
    if (!_hasBuffer() || !_display) return;
    if (transparent == TFT_TRANSPARENT) {
        for (int32_t j = 0; j < _height; ++j) {
            const uint16_t *row = &_buffer[static_cast<size_t>(j) * static_cast<size_t>(_width)];
            for (int32_t i = 0; i < _width; ++i) {
                uint16_t color = row[i];
                if (color != static_cast<uint16_t>(transparent)) _display->drawPixel(x + i, y + j, color);
            }
        }
    } else {
        _display->pushImage(x, y, _width, _height, _buffer.data());
    }
}

void tft_sprite::pushToSprite(tft_sprite *dest, int32_t x, int32_t y, uint32_t transparent) {
    if (!dest || !_hasBuffer() || !dest->_hasBuffer()) return;
    for (int32_t j = 0; j < _height; ++j) {
        for (int32_t i = 0; i < _width; ++i) {
            uint16_t color = _buffer[static_cast<size_t>(j) * static_cast<size_t>(_width) + static_cast<size_t>(i)];
            if (color == static_cast<uint16_t>(transparent)) continue;
            dest->setPixel(x + i, y + j, color);
        }
    }
}

int16_t tft_sprite::width() const { return _width; }
int16_t tft_sprite::height() const { return _height; }
int16_t tft_sprite::fontHeight(int16_t font) const {
    (void)font;
    return static_cast<int16_t>(_textSize * 8);
}

void tft_sprite::drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
    if (!_hasBuffer()) return;
    int32_t dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int32_t dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    while (true) {
        setPixel(x0, y0, static_cast<uint16_t>(color));
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void tft_sprite::drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    drawLine(x, y, x + w - 1, y, color);
    drawLine(x, y, x, y + h - 1, color);
    drawLine(x + w - 1, y, x + w - 1, y + h - 1, color);
    drawLine(x, y + h - 1, x + w - 1, y + h - 1, color);
}

void tft_sprite::drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    (void)r;
    drawRect(x, y, w, h, color);
}

void tft_sprite::fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
    (void)r;
    fillRect(x, y, w, h, color);
}

void tft_sprite::drawPixel(int32_t x, int32_t y, uint32_t color) {
    setPixel(x, y, static_cast<uint16_t>(color));
}

void tft_sprite::drawXBitmap(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, uint16_t color, uint16_t bg
) {
    if (!_hasBuffer() || !bitmap) return;
    const int16_t rowBytes = (w + 7) / 8;
    for (int16_t j = 0; j < h; ++j) {
        for (int16_t i = 0; i < w; ++i) {
            uint8_t byte = bitmap[j * rowBytes + (i >> 3)];
            bool bit = (byte & (0x80 >> (i & 7))) != 0;
            setPixel(x + i, y + j, bit ? color : bg);
        }
    }
}

void tft_sprite::pushImage(int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t *data) {
    if (!_hasBuffer() || !data) return;
    for (int32_t row = 0; row < h; ++row) {
        for (int32_t col = 0; col < w; ++col) setPixel(x + col, y + row, data[row * w + col]);
    }
}

void tft_sprite::pushImage(
    int32_t x, int32_t y, int32_t w, int32_t h, uint8_t *data, bool bpp8, uint16_t *cmap
) {
    if (!_hasBuffer() || !data || !bpp8 || !cmap) return;
    for (int32_t row = 0; row < h; ++row) {
        for (int32_t col = 0; col < w; ++col) setPixel(x + col, y + row, cmap[data[row * w + col]]);
    }
}

void tft_sprite::pushImage(
    int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t *data, bool bpp8, uint16_t *cmap
) {
    pushImage(x, y, w, h, const_cast<uint8_t *>(data), bpp8, cmap);
}

void tft_sprite::fillRectHGradient(
    int16_t x, int16_t y, int16_t w, int16_t h, uint32_t color1, uint32_t color2
) {
    (void)color2;
    fillRect(x, y, w, h, color1);
}

void tft_sprite::fillRectVGradient(
    int16_t x, int16_t y, int16_t w, int16_t h, uint32_t color1, uint32_t color2
) {
    (void)color2;
    fillRect(x, y, w, h, color1);
}

int16_t tft_sprite::drawString(const String &string, int32_t x, int32_t y, uint8_t font) {
    (void)font;
    setCursor(x, y);
    return string.length();
}

bool tft_sprite::_hasBuffer() const { return !_buffer.empty() && _width > 0 && _height > 0; }

void tft_sprite::setPixel(int32_t x, int32_t y, uint16_t color) {
    if (x < 0 || y < 0 || x >= _width || y >= _height) return;
    _buffer[static_cast<size_t>(y) * static_cast<size_t>(_width) + static_cast<size_t>(x)] = color;
}

void tft_sprite::drawHLine(int32_t x, int32_t y, int32_t w, uint16_t color) {
    if (y < 0 || y >= _height || w <= 0) return;
    int32_t x0 = std::max<int32_t>(0, x);
    int32_t x1 = std::min<int32_t>(_width, x + w);
    if (x0 >= x1) return;
    std::fill(
        _buffer.begin() + static_cast<size_t>(y) * static_cast<size_t>(_width) + x0,
        _buffer.begin() + static_cast<size_t>(y) * static_cast<size_t>(_width) + x1,
        color
    );
}
