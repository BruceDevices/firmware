# M5Stack StopWatch (SKU C152)

Official documentation: https://docs.m5stack.com/en/core/StopWatch

Build with:

```sh
pio run -e m5stack-stopwatch
```

## MCU & memory

| What | Value |
|---|---|
| MCU | ESP32-S3R8 @ 240 MHz |
| Flash | 16 MB QIO (`custom_16Mb.csv`) |
| PSRAM | 8 MB OPI (`qio_opi`) |
| USB | Native USB-OTG / USB-Serial-JTAG (`VID 0x303A / PID 0x1001`, CDC on boot, BadUSB/HID) |

**Download mode:** connect USB-C and hold the power button (~2 s) until the green LED blinks, then release. Double-click the power button to power off.

## Round AMOLED display (CO5300, QSPI)

The physical glass is a 1.75" circular 466x466 CO5300 AMOLED (468x468 active area at offset `+6, +0` inside the 480x480 controller GRAM).

Because Bruce's UI is rectangular (status bar, corners, top-right close `X`, touch footer, keyboard), rendering across the full 466x466 bounding box clips all four corners off the round bezel. This board target instead centers a **320x320 inscribed safe square** (`466 / sqrt(2) ~= 329.5 px`; corners sit at radius `226.3 px < 233 px`, leaving ~6.7 px bezel margin):

- Active viewport: `320x320` at controller offsets `col = 80 (6 + 74)`, `row = 74 (0 + 74)` — all even-aligned for CO5300's 2 px alignment requirement.
- Outer ring: cleared once to `0x0000` at boot so the circular bezel stays pitch black (AMOLED pixels physically off).
- Software rotation (`Arduino_Canvas` in OPI PSRAM, ~200 KB) keeps the CO5300 at hardware rotation 0 while supporting all four Bruce rotations (`0..3`) dead-center.
- Brightness: CO5300 register `0x51` (`_setBrightness()`, no PWM backlight pin).

| Signal | GPIO |
|---|---|
| OLED_CS | 39 |
| OLED_SCLK | 40 |
| OLED_D0 | 41 |
| OLED_D1 | 42 |
| OLED_D2 | 46 |
| OLED_D3 | 45 |
| OLED_TE | 38 (input pull-up) |
| OLED_RST | M5IOE1 PYG5 (`PYB_OLED_RST`) |
| AMOLED 3.3 V rail | M5IOE1 PYG8 (`PYB_L3B_EN`) |

## Touch (CST820B or CST9217)

StopWatch batches ship with either **CST820B (`0x15`)** or **CST9217 (`0x5A`)** on the internal I2C bus (`Wire1`, G47/G48). `_post_setup_gpio()` probes both addresses at boot and configures `TouchDrvCSTXXX` accordingly.

Raw physical coordinates (`0..467`) are rotated and offset by `-74 px` into the `320x320` viewport, clamping touches on the outer black bezel onto the nearest viewport edge so the bottom `PREV / SEL / NEXT` footer and close `X` remain comfortable to tap.

| Signal | GPIO |
|---|---|
| SDA / SCL | 47 / 48 (`Wire1`, system I2C) |
| TP_INT | 13 |
| TP_RST | M5IOE1 PYG4 (`PYB_TP_RST`) |

## Buttons

| Button | GPIO | Bruce mapping (`HAS_2_BUTTONS`) |
|---|---|---|
| KEYB (Blue, upper-right) | 1 | Click = `Next`, Double-click / Hold = `Sel` (also deep-sleep wake) |
| KEYA (Yellow, upper-left) | 2 | Click = `Prev`, Double-click / Hold = `Esc` |
| Power (Red) | M5PM1 | Managed by PMIC (single = on/reset, double = power off, hold 2 s = download mode) |

## System I2C bus (`Wire1`, SDA = G47, SCL = G48 @ 100 kHz)

| Device | Address | Notes |
|---|---|---|
| CST820B / CST9217 | `0x15` / `0x5A` | Capacitive touch (runtime-probed) |
| ES8311 | `0x18` | Audio codec (speaker DAC + MEMS mic ADC) |
| RX8130CE | `0x32` | Onboard RTC (not wired to Bruce's RTC HAL yet) |
| M5IOE1 | `0x4F` | IO expander (AMOLED/audio rails, resets, motor, speaker amp) |
| BMI270 | `0x68` | 6-axis IMU (soft-reset to suspend at boot to save battery) |
| M5PM1 | `0x6E` | Power manager (rails, battery ADC, `CHG_STAT` PMG2, `CHG_PROG` PMG3, Port A 5V boost) |

## Audio (ES8311 + MEMS mic + AW8737A)

| Signal | GPIO |
|---|---|
| I2S_MCLK | 18 |
| I2S_BCLK | 17 |
| I2S_LRCK / WS | 15 |
| I2S_ASDOUT (mic -> ESP) | 16 |
| I2S_DSDIN (ESP -> speaker) | 21 |
| Audio power rail | M5IOE1 PYG3 (`PYB_AU_EN`) |
| Speaker amp enable | M5IOE1 PYG10 (`PYB_SPK_EN`) |

## Expansion interfaces

### Port A (HY2.0-4P Grove)

| Wire | Signal | Default Bruce role |
|---|---|---|
| Black | GND | — |
| Red | 5V (`M5PM1` boost enabled at boot) | Power for Grove modules |
| Yellow | G10 | `i2c_bus.sda`, `irTx`, `rfTx`, `gps_bus.tx` |
| White | G11 | `i2c_bus.scl`, `irRx`, `rfRx`, `gps_bus.rx` |

### Rear 2.54 mm bus (7P + 6P)

- Free GPIOs: `G3`, `G4`, `G5`, `G6`, `G7`, `G8`, `G9`, `G0` (BOOT).
- `MUX_IO_1 / MUX_IO_2`: `G43 (UART0_TX)` / `G44 (UART0_RX)` by default (`M5IOE1 PYG1` is left untouched).
- `3V3_L2` output (pin 1, max 200 mA).
- **Hardware erratum (official M5Stack notice):** on `v1.0` units, pin 14 may be silkscreened `BAT` but is actually **`5V IN`** (external 5 V input). Do **not** connect a lithium battery to pin 14 on `v1.0` hardware.
