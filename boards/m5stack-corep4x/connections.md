# M5Stack CoreP4X (SKU C157)

Build with `pio run -e m5stack-corep4x`.

Wiring below follows the official docs ([CoreP4X](https://docs.m5stack.com/en/core/CoreP4X)).
The LP GPIOs of the ESP32-P4 are listed by their GPIO number (LPG10 is GPIO 10).

## Onboard

| Function | ESP32-P4 pin | Notes |
|---|---|---|
| microSD (SPI2) | SCK 10 / MISO 8 / MOSI 7 / CS 50 | also on M5-Bus pins 11/9/7; powered from the M5IOE1 L3B rail that `M5.begin()` enables |
| IR transmitter | G49 | default IR TX pin |
| IR receiver | G13 | default IR RX pin |
| Internal I2C | SDA 11 / SCL 9 | M5PM1, M5IOE1, touch, codecs, IMU and RTC; owned by M5Unified (`sys_i2c`), exposed on M5-Bus pins 17/18 |
| Grove Port A | G18 / G16 | SDA (yellow) / SCL (white); default I2C, RF and CH9329 pins; 5V switched by `M5.Power.setExtOutput()` |
| UART0 | G38 / G37 | RXD0 / TXD0 on M5-Bus pins 13/14; default UART pins |
| USB-C debug port | G27 / G26 | USB Serial/JTAG (the `USB_PHY_SEL` eFuse is set): `Serial` and download |

## SPI modules

They share the microSD slot's SPI bus; the chip selects and the other module pins are the
free M5-Bus GPIOs listed here (M5-Bus pin number in parentheses).

| Device  | SCK | MISO | MOSI | CS         | GDO0 / CE / INT | GDO2 / RST |
| ---     | :---: | :---: | :---: | :---:      | :---:           | :---:       |
| SD Card | 10   | 8     | 7     | 50         | ---             | ---         |
| CC1101  | 10   | 8     | 7     | 21 (pin 8)  | 22 (pin 10)     | ---         |
| NRF24   | 10   | 8     | 7     | 34 (pin 23) | 23 (pin 24)     | ---         |
| PN532   | 10   | 8     | 7     | 39 (pin 21) | ---             | ---         |
| W5500   | 10   | 8     | 7     | 19 (pin 26) | 17 (pin 2)      | 20 (pin 4)  |

## Modules on Grove Port A

| Device  | SCL / RX | SDA / TX |
| ---     | :---:    | :---:    |
| PN532    | 16       | 18       |
| GPS      | 16       | 18       |
| CH9329   | 16       | 18       |

## Not driven by Bruce

- The 10/100 Mbps Ethernet PHY (IP101GRI): Bruce's Ethernet support is the SPI W5500 module.
- The ES8311 speaker path, the ES7210 microphones, the LSM6DS3TR-C IMU and the RX8130CE RTC.
- The USB-A and USB-C host ports (their 5V outputs can be switched with
  `M5.Power.setUsbOutput()`), the MIPI CSI and the Base PwrCom PoE connectors.
- Wi-Fi 6 / BLE, which a stock unit does not have: they need the optional Stamp-AddOn C6 For P4
  module (ESP-Hosted SDIO on G42..G48).
