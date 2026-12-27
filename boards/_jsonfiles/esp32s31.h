#ifndef GENERIC_S31_H
#define GENERIC_S31_H

#include "soc/soc_caps.h"
#include <stdint.h>

#ifndef USB_VID
#define USB_VID 0x303a
#endif
#ifndef USB_PID
#define USB_PID 0x1001
#endif

static const uint8_t TX = 37;
static const uint8_t RX = 38;

static const uint8_t SDA = 0;
static const uint8_t SCL = 1;

static const uint8_t SS = 10;
static const uint8_t MOSI = 11;
static const uint8_t MISO = 13;
static const uint8_t SCK = 12;

static const uint8_t A0 = 1;
static const uint8_t A1 = 2;
static const uint8_t A2 = 3;
static const uint8_t A3 = 4;
static const uint8_t A4 = 5;
static const uint8_t A5 = 6;
static const uint8_t A6 = 7;
static const uint8_t A7 = 8;

#endif /* GENERIC_S31_H */
