#include "epd_display.h"
#include "waveforms/my_waveform.h"

// Minimal display table for Metalio E-Ink4-Plus (E0470A14-AF 34-pin, 8-bit source bus, 1216x684).
// Unused EPDiy display tables and large built-in waveforms are intentionally omitted to save flash.
const EpdDisplay_t E0470A14_AF = {
    .width = 1216,
    .height = 684,
    .bus_width = 8,
    .bus_speed = 20,
    .default_waveform = &MY_WAVEFORM,
    .display_type = DISPLAY_TYPE_GENERIC,
};
