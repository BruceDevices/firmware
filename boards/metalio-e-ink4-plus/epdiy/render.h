#pragma once

#include <stdbool.h>
#include "epdiy.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the EPD renderer and its render context.
 */
void epd_renderer_init(enum EpdInitOptions options);

/**
 * Deinitialize the EPD renderer and free up its resources.
 */
void epd_renderer_deinit();

/**
 * Enable/disable 2x vertical row-doubling fast path when physical rows (2r, 2r+1)
 * are identical (cuts PSRAM bandwidth and LUT compute in half at native 20 MHz PCLK).
 */
void epd_set_row_double(bool enable);

#ifdef __cplusplus
}
#endif
