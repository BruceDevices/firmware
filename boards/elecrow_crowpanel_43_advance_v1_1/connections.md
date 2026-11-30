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
| GT911 I2C address | 0x5D |
| UART0 RX/TX | 44 / 43 |

The RGB timing values and GPIO assignments match Elecrow's V1.1/V1.2/V1.3
Arduino reference driver. The initial target uses Arduino_GFX's RGB16 bus
and Bruce's existing GT911 touch HAL.

## Revision-specific caution

V1.1 and V1.2 are not interchangeable for backlight control. Elecrow documents
the STC8H1K28 / I2C address 0x30 backlight command mechanism for V1.2.
This V1.1 target deliberately does not send those commands or assume a PWM
backlight GPIO. Backlight initialization remains a separate revision-specific
item to verify against the V1.1 schematic/reference code before enabling it.

No RF Hat, SD card, audio, RTC, or other optional peripherals are enabled in
this first port. Their connector pin assignments and conflicts need separate
verification before Bruce exposes them as defaults.
