# Changelog

## bruise 0.1.0 — 2026-12-23

First bruise release, built on upstream Bruce 1.17 (`2b6ba4d4`) plus the changes
that went into PR #3217 (RF/BLE/WiFi/jammer/LED hardware fixes and five new RF
tools), then hard-forked for the LilyGo T-Embed CC1101 Plus.

### Wave 0 — foundation
- Dual OTA partition layout for T-Embed CC1101 (`custom_16Mb_ota.csv`): two 5.5 MB
  app slots (was a single 4.44 MB slot with ~54 KB headroom) + 4.9 MB LittleFS.
- Rebrand to **bruise 0.1**: version strings, `bruise-<env>.bin` outputs,
  `bruise.local` mDNS, default AP `bruise`/`bruise123`.
- Boot dashboard (clock, date, UTC/IST world clock, battery, WiFi, uptime;
  optional weather line from Open-Meteo when `/weather.txt` holds `lat,lon`).
- Category-first main menu: Remotes, Signal Lab, Media, Games, Maker Lab, Apps, System.
- Stripped hardware the T-Embed CC1101 Plus does not have (LoRa, FM, Ethernet/W5500,
  GPS menus and sources behind `BRUCE_NO_*` flags; NRF24 stays, it is onboard).

### Wave 1 — quick wins
- Logic Analyzer enabled (menu + serial `wire la capture/dump/status`), captures now
  complete on idle lines (buffer harvest + level-aware edge extraction).
- Bundled JS apps installed to LittleFS and SD on first boot: Snake, Breakout,
  Tetris, Dino, Pingpong, Calculator, Pomodoro, Tone Generator, GIF Viewer,
  E-Reader, Decoder Studio, BLE Chat, I2C/SPI probes, require() demo.
- Dashboard world clock; direct Music Player entry; Wire Tools Esc fixes.

### Wave 2 — daily carry & smart home
- Remotes favorites from `/bruise/remotes.txt` (`sub`/`ir`/`js`), creatable and
  deletable from the Remotes menu in-menu.
- Smart Home panel: Home Assistant REST (live states + toggle), config in
  `/bruise/homeassistant.txt` and `/bruise/home.txt`, HTTPS-capable, capped reads.

### Wave 3 — media & maker lab
- Power Monitor screen (BQ27220 gauge + BQ25896 PMIC telemetry).
- Tone/function generator JS app; voice memo manager; LED-ring Pomodoro blink.

### Wave 4 — signal lab
- Decoder Studio JS app (capture/decode/replay/save).
- BLE Chat beacon (`bruise-chat:` advertisement names) and native CC1101
  packet-mode Peer Chat (GFSK, sync word, CRC, RSSI, freq presets); two-device
  radio test pending a second board.

### Wave 5 — games & toys
- Encoder-native Snake, Breakout, Tetris plus upstream Dino/Pingpong/Megalodon,
  GIF viewer, e-reader.

### Wave 6 — companion & JS platform
- JS `i2c.read/writeRead` implemented (Uint8Array), `i2c.scan` dense-array fix.
- New `spi` JS module (begin/transfer/write/read/end over the shared SPI HAL).
- Local user modules via `require()` (disk search, `module.exports`, caching).
- Phone remote page at `/remote` (big-button `nav` controller) alongside the
  full WebUI with screen mirror and file manager.

### Review hardening
- Independent code/security review of the full branch; fixes for smart-home
  freeze/body caps, unbounded config/file reads (1 MiB `readBigFile` cap),
  favorites temp-file deletes, installer SD-marker trust, ReverseShell random
  AP password, BLE HID availability guards, and category Esc propagation.
- Verified builds: `lilygo-t-embed-cc1101` and LITE board `CYD-2432S028`.
