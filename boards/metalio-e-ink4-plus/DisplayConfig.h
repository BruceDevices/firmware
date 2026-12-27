#ifndef DISPLAY_DRIVERS_CONFIG_H
#define DISPLAY_DRIVERS_CONFIG_H

#include <stdint.h>

enum DisplayBus : uint8_t {
    DISPLAY_BUS_HWSPI = 0,
    DISPLAY_BUS_QSPI = 1,
    DISPLAY_BUS_PAR8Q = 2,
    DISPLAY_BUS_RGB = 3,
    DISPLAY_BUS_DSI = 4,
    DISPLAY_BUS_PAR8 = 5,
    DISPLAY_BUS_LGFX_SPI = 16,
    DISPLAY_BUS_LGFX_I2C = 17,
    DISPLAY_BUS_LGFX_PAR8 = 18,
};

struct DisplayConfig {
    uint8_t bus;
    uint16_t driver;
    int16_t width, height;
    int16_t memWidth, memHeight;
    int16_t offsetX, offsetY;
    int16_t colOfs1, rowOfs1;
    int16_t colOfs2, rowOfs2;
    uint8_t rotation;
    bool ips;
    bool invert;
    uint8_t rgbOrder;
    int16_t cs, dc, rst, busy;
    int16_t sclk, mosi, miso;
    int16_t bl;
    int8_t spiHost;
    uint8_t spiMode;
    uint32_t freqWrite, freqRead;
    bool spi3wire, useLock, busShared;
    int16_t d[8];
    int16_t wr, rd;
    int8_t i2cPort;
    int16_t sda, scl;
    uint8_t i2cAddr;
    int16_t de, vsync, hsync, pclk;
    int16_t r[5], g[6], b[5];
    bool hsyncPol, vsyncPol, pclkActiveNeg;
    uint16_t hsyncFrontPorch, hsyncPulseWidth, hsyncBackPorch;
    uint16_t vsyncFrontPorch, vsyncPulseWidth, vsyncBackPorch;
    uint32_t prefSpeed;
    uint32_t dsiLaneBitRate;
    uint32_t rgbBounceBufPx;
    const void *initOps;
    uint32_t initOpsLen;
    uint16_t pageHeight;
    uint16_t resetDuration;
    bool pulldownRst;
    bool beginSpi;
};

extern DisplayConfig displayConfig;

#endif // DISPLAY_DRIVERS_CONFIG_H
