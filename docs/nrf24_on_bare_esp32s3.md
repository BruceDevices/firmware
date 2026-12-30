# Running the NRF spectrum scanner without an nRF24L01+ (ESP32-S3)

This is a pointer to an **external, experimental** community library, not a change to
Bruce's build. It lets the *passive* 2.4 GHz occupancy scan that Bruce exposes as
**NRF Spectrum** run on a bare ESP32-S3, using the SoC's own 2.4 GHz radio instead of
an external nRF24L01+ module.

- Library (MIT): https://github.com/kotekompotek/esp32s3-nrf24
- It reproduces the spectrum/occupancy sweep (`RF_CH` + RPD-style carrier detect) in
  software. `RF24`-based firmware can drive it unchanged through the library's
  `VirtualNRF24` shim; new code can call `S3NRF24` directly.

## Scope and limitations (please read)

- **Receive only.** Only the passive spectrum/occupancy tool is covered. The library
  deliberately does **not** implement an nRF jammer or MouseJack-style HID injection:
  the first is a denial-of-service transmitter, the second attacks other people's
  devices, and operating either is illegal in most places.
- **Early development.** Per the library's own README it has **not yet been tested
  against real nRF24L01+ hardware**, only on a single ESP32-S3 via its internal
  receive path. Treat it as a reference/experiment, not a drop-in replacement.
- Only the ESP32-S3 has the hardware this relies on; other ESP32 variants are out of
  scope. The radio is shared with Wi-Fi/BT, so it can scan only while those are idle.
- The library leans on undocumented ESP32-S3 radio registers; a different
  Arduino-ESP32 / ESP-IDF version may need adjustments.

## Minimal example (occupancy sweep, no chip)

```cpp
#include <Arduino.h>
#include <S3NRF24.h>

static S3NRF24 radio;

void setup() {
    Serial.begin(115200);
    radio.begin();                       // the SoC radio, no SPI / no nRF24 module
}

void loop() {
    static uint8_t busy[126];            // running average per channel, like the nRF24 RPD
    uint16_t rms[126];
    if (nrf_radio_rpd(busy, rms, 0)) return;   // one passive sweep of all 126 channels
    int top = 0;
    for (int i = 1; i < 126; i++) if (busy[i] > busy[top]) top = i;
    Serial.printf("peak ch %d = %.3f GHz\n", top, 2.400f + top * 0.001f);
    delay(120);
}
```

A fuller version with a live text band is in the library at `examples/NrfSpectrum`.
