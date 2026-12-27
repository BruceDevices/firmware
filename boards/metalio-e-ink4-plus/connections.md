# Metalio E-Ink4-Plus (ESP32-S31)

- **MCU**: ESP32-S31NRV16 (Dual-Core RISC-V @ 320 MHz, 16 MB Flash, 16 MB Octal PSRAM)
- **Display**: 4.7" Parallel 8-bit E-Paper (`E0470A14-AF` / `ED047TC2`, 1216×684 physical, 2× integer-scaled 608×342 landscape logical framebuffer via EPDiy + TPS65185 / SY7636A auto-detect, default `VCOM = 1600 mV`, full `MY_WAVEFORM`, high-contrast black-ink UI tone mapping)
- **Frontlight**: Dual-channel Cool/Warm LEDC PWM (20 kHz, 10-bit, strictly capped at ≤10% duty for YX6016N LED driver protection)
- **Touch & Bezel Keys**: FT6336U (`0x38`, `G_MODE = 0x00`) capacitive touch via GPIO 5 falling-edge ISR + 20 ms fallback PSRAM `touch_feed` task + 3 bezel virtual keys (`HOME`, `PREV`, `NEXT`)
- **Storage**: 4-bit SDMMC Slot 0 microSD + LittleFS (`/.Bruce/` directory used on SD to keep user files untouched)
- **Wireless**: On-chip Wi-Fi 6 & BLE 5.4 (NimBLE with ESP-IDF 6.x extended-advertising legacy-PDU + PSRAM allocation wrappers)
- **Power & RTC**: BQ27220 fuel gauge (`0x55`), CX25601N charger (`0x6B`), PCF8563 RTC (`0x51`), TCA9555 IO expander (`0x20`)
- **Unsupported Onboard Peripherals**: No onboard GPS/GNSS, Sub-GHz RF (CC1101), NRF24, LoRa, IR, RFID/NFC, or iButton header; unused pins default to `GPIO_NUM_NC` (`-1`) with `sys_i2c` conflict protection so `GPIO 0 / 1` cannot be reclaimed

## Pinout (Hardware Rev V1.4)

| Subsystem | Signal | Pin / Address | Notes |
|---|---|---|---|
| **Shared I2C1** | SDA / SCL | GPIO 0 / GPIO 1 | 100 kHz synchronous, 10 ms clock-stretch tolerance (BQ27220) |
| **IO Expander** | TCA9555 (`0x20`) | INT: GPIO 2 | PMIC control (`P0.0..P0.2`, `P0.7`), rails (`P0.5`, `P1.2`, `P1.4`), keys (`P1.0`, `P1.1`, `P1.7`), shutdown pulse (`P1.3`) |
| **EPD Data Bus** | D0..D7 | GPIO 8..15 | ESP32-S31 dedicated LCD IOMUX `LCD_DATA0..7` |
| **EPD Control** | XCL / XLE / XOE / XSTL | GPIO 16 / 17 / 18 / 4 | Native 20 MHz pixel clock / 85 Hz frame rate |
| **EPD Gate/Mode** | MODE / SPV / BORDER / CKV | GPIO 19 / 35 / 37 / 40 | CKV driven by RMT CH1 |
| **Frontlight** | COOL / WARM PWM | GPIO 6 / GPIO 7 | Hard-capped at 10% max duty (`102/1023`) |
| **Touch** | FT6336U (`0x38`) | INT: GPIO 5, RST: TCA `P1.2` | `G_MODE=0x00` level-low IRQ + 20 ms poll; bezel keys at `rawY ≈ 1600` (`HOME=100`, `PREV=200`, `NEXT=300`) |
| **Buttons** | BOOT | GPIO 61 | Active-low (`SelPress`) |
| **Buttons (TCA)** | VOL+ / VOL- / POWER | TCA `P1.0` / `P1.1` / `P1.7` | Active-low (`PrevPress` / `NextPress` / short `EscPress`, hold 2.5 s `powerOff`) |
| **MicroSD** | SDMMC Slot 0 (4-bit) | CLK=24, CMD=25, D0..D3=20..23 | Internal pullups, 4 KB internal DMA bounce buffer, `format_if_mount_failed=false` |
| **USB Switch** | ANA_SW | GPIO 36 | Held HIGH to keep native USB-Serial/JTAG active |
| **RTC / Power** | PCF8563 / BQ27220 / CX25601N | `0x51` / `0x55` / `0x6B` | Shared on I2C1; probe-only I2C scan prevents BQ27220 lockup |

## Controls

- **Select**: `BOOT` (GPIO 61), tap center / `SEL` footer, or tap-twice on list/grid items
- **Previous / Next**: `VOL+` / `VOL-`, bezel `PREV` / `NEXT`, or touch left/right zones / footer
- **Back / Escape**: Short press `POWER`, short tap bezel `HOME`, or tap `[ x ]` / top-right zone
- **Full E-Paper De-ghost Refresh**: Long press bezel `HOME` (~600 ms)
- **Clean Power Off**: Hold `POWER` (~2.5 s) or Bruce Power Off menu (sends 15× 100 ms pulses on TCA `P1.3`)

## Diagnostics & Verification

Run `python tools/metalio_eink4_plus/test_device.py --port <PORT>` (or `--interactive`) for the full 13-test HIL suite, or use `metalio_diag <status|epd_pattern|epd_clear|vcom <1000..2200>|frontlight <0..100>|touch_read|input_mon <0|1>|sd_test|wifi_scan|ble_test>` over 115200-baud USB serial.
