# Waveshare ESP32-S3-Touch-AMOLED-2.06

ESP32-S3R8 (8 MB octal PSRAM), 32 MB QIO flash (per Waveshare docs), 2.06" CO5300 QSPI AMOLED 410x502.
Sources: https://docs.waveshare.com/ESP32-S3-Touch-AMOLED-2.06 and the official BSP in
https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-2.06.

| Function | GPIO |
|---|---|
| LCD QSPI CS / SCLK | 12 / 11 |
| LCD QSPI D0–D3 | 4, 5, 6, 7 |
| LCD RESET / TE | 8 / 13 |
| Touch FT3168 (I2C 0x38) RST / INT | 9 / 38 |
| System I2C SDA / SCL (AXP2101 0x34, PCF85063 0x51, QMI8658 0x6B, ES8311 0x18, ES7210, FT3168) | 15 / 14 |
| microSD SDMMC 1-bit CLK / CMD / D0 (CS/D3) | 2 / 1 / 3 (17) |
| I2S MCLK / SCLK / LRCK / DOUT (to ES8311) / DIN (from ES7210) | 16 / 41 / 45 / 40 / 42 |
| NS4150B amplifier enable | 46 |
| QMI8658 INT1 / RTC INT | 21 / 39 |
| BOOT button (active LOW) | 0 |
| PWR button (documented on GPIO10; read via AXP2101 IRQs, see below) | 10 |
| USB D- / D+ | 19 / 20 |
| UART0 TX / RX (pads) | 43 / 44 |

Controls in Bruce (read in `interface.cpp`):

- PWR click = next, PWR hold = select (green frame; turns red at 4 s, releasing in red does nothing;
  the AXP2101 powers the board off at ~6 s). PWR is read through the AXP2101 press/release edge IRQs:
  on the tested unit GPIO10 never changes.
- BOOT click = previous, BOOT hold = back (orange frame).
- Touch (FT3168): read directly over I2C (FT5x06 registers) only while INT (GPIO38) is low, then fed
  to Bruce with `hal_touch_apply()`. Polling it without INT fails with ESP_ERR_INVALID_STATE.
