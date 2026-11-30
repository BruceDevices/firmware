# Frank Vader — ESP32-S3-N16R8 + 800×480 RGB panel

Build environment: `fv_n16r8_rgb` (defined in `boards/frank_vader.ini`).

This is a **parallel RGB** display. TFT_eSPI cannot drive it. The build selects
Arduino_GFX via `USE_ARDUINO_GFX=1` and the `DISPLAY_DEVICE_CYD_8048S043C`
profile in `lib/DisplayDrivers/src/devices/cyd_8048s043c.h`; that profile owns
all pin and timing macros, so do not add `TFT_*` pin flags to the environment.

## Panel wiring (from the device profile)

| Signal | GPIO | Signal | GPIO |
|---|---:|---|---:|
| `TFT_DE` | 40 | `TFT_PCLK` | 42 |
| `TFT_VSYNC` | 41 | `TFT_HSYNC` | 39 |
| `TFT_R0..R4` | 45, 48, 47, 21, 14 | `TFT_G0..G5` | 5, 6, 7, 15, 16, 4 |
| `TFT_B0..B4` | 8, 3, 46, 9, 1 | `TFT_BL` (backlight) | 2 |

Timings: 16 MHz PCLK, HSYNC/VSYNC front/pulse/back = 8/4/8, active-low PCLK,
rotation 0. The panel profile defines these; Bruce rotates at runtime only if
configured.

GPIO1, 2, 3 and 46 are ESP32-S3 strapping/UART pins. They are consumed by this
panel, so do not attach other peripherals to them. No touch controller is
claimed: navigation is via serial console or web UI until a touch/button input
is wired and a board `InputHandler` is added.

## Build and flash

```bash
pio pkg install -e fv_n16r8_rgb
pio run -e fv_n16r8_rgb
pio run -e fv_n16r8_rgb -t upload   # or flash Bruce-fv_n16r8_rgb.bin at 0x0
```

The merged image is written to `Bruce-fv_n16r8_rgb.bin`.
