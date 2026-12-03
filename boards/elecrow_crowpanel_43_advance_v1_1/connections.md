# Elecrow CrowPanel Advance 4.3 V1.1

Initial Bruce board target for **DIS01943A V1.1**.

## Confirmed display and touch wiring

| Function | ESP32-S3 GPIO |
|---|---:|
| RGB DE | 42 |
| RGB VSYNC | 41 |
| RGB HSYNC | 40 |
| RGB PCLK | 39 |
| RGB R0–R4 | 7, 17, 18, 3, 46 |
| RGB G0–G5 | 9, 10, 11, 12, 13, 14 |
| RGB B0–B4 | 21, 47, 48, 45, 38 |
| GT911 SDA | 15 |
| GT911 SCL | 16 |
| GT911 INT | 1 |
| GT911 I2C address | 0x5D |
| STC8H1K28 board controller | I2C 0x30 |
| UART0 RX/TX | 44 / 43 |

The RGB pin assignments and timing values match Elecrow's Arduino reference
driver. The target uses Arduino_GFX's RGB16 bus and Bruce's existing GT911
touch HAL.

## Board controller and backlight

The V1.1 Eagle schematic includes an STC8H1K28 controller (U13). Its I2C bus
shares GPIO15/16 with the GT911. The controller drives the GT911 reset and
LCD backlight-enable signals.

The Elecrow reference sketch sends command 250 to activate the touch panel,
then holds ESP32 GPIO1 (GT911 INT) low during the reset window. Bruce's
interface performs that sequence before initializing the GT911.

Backlight brightness is controlled through I2C address 0x30: command 0 is
maximum brightness and 245 is off. The board interface maps Bruce's 0–100%
brightness setting to that command range.

## Deliberately not enabled

No RF Hat, SD card, audio, RTC, or optional external peripherals are enabled
as defaults in this first port. Their connector assignments and conflicts need
separate verification before Bruce exposes them as default pin mappings.
