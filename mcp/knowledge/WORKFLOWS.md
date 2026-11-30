# Bruce Firmware — Pentesting Playbooks (end-to-end)

Commands are serial-CLI exact (verified from `serial_commands/*.cpp`). GUI-only steps marked **[menu]** are driven via `nav`/`options` or WebUI. Prereqs: correct board (see matrix), module present, target in range.

## (a) WiFi recon + deauth + evil portal + credential capture
**Goal:** capture 802.1X/NTLM creds from a victim.
1. `wifi on` — join target net (or `wifi add <SSID> <pwd>` then `wifi on`). *Expect:* `Ip: <x>`.
2. **[menu]** `Wifi Atks → Target Atks` (get victim MAC+channel) — recon the victim.
3. `arp` — enumerate hosts (ARP scan). *Expect:* IP↔MAC table.
4. **[menu]** `Wifi Atks → Deauth Flood` (or `Enhanced Deauth`) to the victim BSSID — kicks client offline. *Caveat:* needs monitor mode; 2.4 GHz only.
5. `wifi off` → start portal: **[menu]** `Evil Portal` (or `wifi on` in AP mode). *Expect:* portal on `bruce`/`brucenet` (or custom SSID); creds → `/creds`.
6. Client reconnects → enter creds at portal → captured. `storage read /creds` (or browse `/creds`). *Caveat:* set `settings PasswordMode` to control what's logged.
**Alt cred path:** **[menu]** `Responder` (LLMNR/NBT-NS/MDNS) to force NTLMv1/2 from Windows; `[menu]` `WiFi Pass Recovery` for offline PSK.
**Caveats:** T-Deck reg has WiFi (both). Karma: `[menu] Wifi Atks → Karma Attack` to auto-portal roaming devices.

## (b) BLE recon + BadBLE HID injection
**Goal:** inject keys into a paired BLE keyboard/device.
1. **[menu]** `BLE Scan` — enumerate + note target MAC/RSSI.
2. **Pair target first** (device must be pre-paired to Bruce). *Caveat:* BadBLE only works on already-paired devices.
3. **[menu]** `Bad BLE` → pick target → DuckyScript runs. *Expect:* keystrokes appear on target.
4. No pairing? use **[menu]** `BLE Keyboard` (advertise as HID kb) then type; or `js` script.
5. **Reset:** `power reboot` after a BadBLE session (BLE stack must reinit).
**Caveats:** BLE is on both boards. SourApple/AppleJuice pairing spam = iOS crash. Modern/patched targets resist.

## (c) Sub-GHz keyfob scan/copy/replay + Keeloq
**Goal:** clone a rolling-code keyfob / replay a garage command.
1. `settings rfFreq 433920` (or match your fob band 315/390/433/868 MHz).
2. `subghz rx 433920000` (press fob button) — *Expect:* `Protocol: <name>`, `Key: <hex>`. `subghz rx raw 433920000` if undecoded.
3. Find band if unknown: `subghz scan 300000000 900000000`.
4. Save: **[menu]** `RF → Save` (→ `/BruceRF/<x>.sub`).
5. Replay: `subghz tx_from_file /BruceRF/<x>.sub` or `subghz tx <key_hex> 433920000 <te> 10`.
6. Protocol-name tx: `subghz txp CAME 433920000 12 0xA5A 0 10`.
7. **Keeloq (rolling):** learn key → `subghz mfcodes add <mf>;<keyhex>;<type>`; then `subghz keeloqtx <mf> 433920000 1 <serial_hex> <counter> 10`.
**Caveats:** CC1101 on both T-Decks. Rolling codes need the manufacturer key (keystore). Range/antenna matters; some fobs use encryption.

## (d) NFC/RFID tag read/clone/emulate + MIFARE
**Goal:** read, clone, or emulate an access tag.
1. **Module:** Pro = PN532 (built). Reg = wire RC522/RFID2 (select in `settings rfidModule`).
2. `rfid read 5000` — *Expect:* UID, type, SAK, ATQA, pages hex.
3. Clone: `rfid clone 5000` (place Magic/blank card) — writes captured dump.
4. Emulate (door pass): `rfid emulate` (or `rfid emulate t4t` / `rfid emulate felica` for NDEF/FeliCa).
5. MIFARE Classic: `rfid autotest mfc 5000` (dict-attack dump) → `rfid autotest mfc-clone`.
6. Program NDEF: `rfid ndef url https://target` (or `rfid ndef text hello`).
7. Archive: `rfid save mytag bruce`; restore `rfid loadfile /mytag.rfid`.
**Caveats:** PN532 emulates NDEF/ISO14443-4 + FeliCa only. 125 kHz (EM4100) = `Read 125kHz`. Clonable tags need blank that supports block-0 write.

## (e) BadUSB Ducky scripts + payloads
**Goal:** HID-inject a payload into a target OS.
1. **Prereq:** `USB_as_HID` board (T-Deck-Pro); target USB port; script on device (`.txt`).
2. Upload: WebUI → Files → upload, or `storage write /script.txt <size>` then type payload, or `storage ymodem /script.txt`.
3. Ducky syntax (`.txt`): `DEFAULTDELAY 100`, `REBOOT`, `DELAY 500`, `GUI R`, `STRING cmd /c powershell -nop …`, `ENTER`, `GUI R`.
4. Run: `badusb run_from_file /script.txt` (or **[menu]** `Others → BadUSB`). *Expect:* script types out on target.
5. Exfil: `badusb run_from_buffer` after `storage write`.
**Payloads:** PowerShell/Python reverse shell, `powershell -enc <b64>`, `sudo su`, `reg add Run`, netsh portproxy.
**Caveats:** reg T-Deck has no USB-HID (Pro only). `USB_as_HID` needed; reinit serial after.

## (f) UART/I2C/SPI/JTAG bus probing on captured hardware
**Goal:** identify + talk to a captured board's buses.
1. **I2C recon:** `i2c` (auto, both buses) or `wire i2c scan -1 -1` (cfg pins) → *Expect:* `FOUND N device(s): 0x50 …`.
2. Read/write: `wire i2c read <addr> <reg> <sda> <scl>` / `wire i2c write <addr> <reg> <val> <sda> <scl>`.
3. **UART console:** `wire uart begin 115200 -1 -1` → `wire uart read 2000` (capture boot/uart log) → `wire uart send "cmd"`.
4. **SPI:** `wire spi begin <sck> <miso> <mosi> <cs> 1000000` → `wire spi flashid` (JEDEC id) → `wire spi xfer <hexbytes>` → `wire spi end`.
5. **JTAG:** `wire jtag idcode <tck> <tms> <tdi> <tdo>` — *Expect:* 32-bit IDCODE (identify CPU).
6. **Continuity:** `wire cont test <pin_a> -1` (vs GND) to map pins.
**Caveats:** pin numbers are GPIO; `-1` = configured pins. Watch 3.3 V. `wire la` (logic analyzer) is held back in this build.

## (g) IR control capture/replay
**Goal:** learn a remote's code and replay it.
1. **Prereq:** IR emitter (built on T-Deck reg pins 43/44) + receiver (KY-022 / M5 IR unit).
2. Point receiver at target, press its remote: `ir rx` — *Expect:* `Protocol: <NEC…>`, address, command. `ir rx raw` if undecoded.
3. Replay: `ir tx <proto> <addr(8hex)> <cmd(8hex)>` (e.g. `ir tx NEC 04000000 08000000`).
4. Raw: `ir tx_raw 38000 <samples>` (freq + timing list).
5. Library: `ir tx_from_file /LG_AKB…_power.ir` (or **[menu]** `Custom IR`).
6. Mass-off: **[menu]** `TV-B-Gone` — bursts all TV codes.
**Caveat:** IR needs line-of-sight; sunlight interference; 38/36/56 kHz carriers.

## (h) FM traffic hijack
**Goal:** broadcast on a free/reserved FM freq (car audio).
1. **Prereq:** Si4713 module wired (Pro or ext); audio via 3.5 mm (P3) from phone.
2. `FM Spectrum` — find lowest-noise freq.
3. **[menu]** `FM → Brdcast std` (87.5–108) or `Brdcast rsvd` (76–87.5). *Expect:* "broadcasting".
4. **Hijack TA:** `[menu] Hijack TA` — set 107.7 MHz + TA flag (cars auto-tune).
5. Stop: `[menu] Brdcast stop`.
**Caveats:** FM needs Si4713 (Pro/ext; reg T-Deck lacks it). May be illegal. Car auto-tune support is WIP.

## (i) Wardriving + GPS
**Goal:** map APs with coordinates.
1. **Prereq:** GPS module (ext; not on T-Deck). `settings` GPS pins.
2. **[menu]** `GPS → Wardriving` — logs SSID/BSSID/channel + lat/long to SD.
3. **[menu]** `Scan WiFi Networks` / `Scan BLE Devices` / `Scan Both` (with/without GPS).
4. `storage read /<wigle_file>` to export (wigle CSV format; `settings wigleBasicToken <tok>` for upload).
**Caveat:** GPS = external UART module; T-Deck reg/Pro don't include it by default.

## (j) pwnagotchi mesh (autonomous capture)
**Goal:** hands-off, long-run handshake capture + BLE p2p mesh.
1. **[menu]** `Wifi → Brucegotchi` — starts pwnagotchi loop (scan → deauth → handshake capture → `pwnagotchi.pkl` + `handshakes`).
2. **[menu]** `Wifi → WiFite` (offline/online WPA crack on captured handshakes).
3. BLE p2p/mesh: `Brucegotchi` pairs Bruce units over BLE to share handshakes (PwnGrid).
4. Pull data: `storage read /pwnagotchi.pkl`, or `storage free sd`.
**Caveats:** LITE_VERSION disables pwnagotchi. Needs SD for storage.

---
## Cross-cutting caveats
- **Headless menu driving:** `nav next` … `options <idx>` (0-based) to select; `optionsJSON` to list current options. WebUI: `/cm?cmnd=nav next` etc.
- **Files:** payloads in `/BruceRF` (`.sub`), `/infrared` (`.ir`), `/nfc` (`.rfid`), `/portals` (evil portal). External: Flipper Zero SubGhz/IR DB.
- **`_readFileFromSerial`** (buffer cmds like `badusb run_from_buffer`, `js run_from_buffer`, `crypto encrypt`): send the payload bytes on serial after the command.
- **Restart-after** rules: BadBLE (reboot), some WiFi attacks (cleanly stop WebUI), BLE stack reinit.
