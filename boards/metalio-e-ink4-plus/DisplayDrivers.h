#ifndef DISPLAY_DRIVERS_H
#define DISPLAY_DRIVERS_H

// Board-local DisplayDrivers replacement for Metalio E-Ink4-Plus (EPDiy parallel backend).
// Keeps the upstream lib/DisplayDrivers git submodule completely unmodified.
#if defined(__has_include)
#if __has_include(<DisplayDrivers_User_Setup.h>)
#include <DisplayDrivers_User_Setup.h>
#endif
#endif

#include <pins_arduino.h>

class SPIClass;
class TFT_eSPI;
class tft_sprite;
class tft_logger;

#include "DisplayConfig.h"
#include "tft_defines.h"
#include "epdiy_display.h"

#endif // DISPLAY_DRIVERS_H
