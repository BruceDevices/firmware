# Bruce Firmware — Tool Reference (per-tool)

Bruce (bruce.computer) ESP32 offensive-security gadget. Primary control = **serial CLI** (SimpleCLI) and **WebUI** `http://bruce.local/cm?cmnd=<cmd>` (both route to the same `parseSerialCommand`). Commands verified against `src/core/serial_commands/*.cpp`.

## Control plane (how to drive it)

| Interface | How | Notes |
|---|---|---|
| Serial | `wifi on`, `subghz rx 433920000`, `badusb run_from_file x.txt` | 115200 baud (default); headless-safe |
| WebUI | `webui` (or `webui noAp`) → browse `http://bruce.local` | default login `admin`/`bruce`; AP mode ssid `bruce`/pwd `brucenet` |
| WebUI cmnd | `/cm?cmnd=<full serial command>` | `parseSerialCommand`; `nav <key>` drives the menu |
| Menu nav (headless) | `nav next/prev/esc/up/down/select/nextpage/prevpage [dur]` | then `options <idx>` to pick a menu item |
| Loader | `loader list`, `loader open <appname>` | opens a GUI app (e.g. `badusb`, `webui`, `littlefs`) |

**Board feature matrix (T-Deck)**
| Feature | T-Deck (reg) | T-Deck-Pro |
|---|---|---|
| ESP32-S3, screen, touch, RGB LED, mic? | yes (no mic) | yes |
| WiFi / BLE / JS / crypto / wire / IR | ✅ | ✅ |
| Sub-GHz (CC1101) | ✅ | ✅ |
| NFC / RFID 13.56 (PN532) | — (ext RC522/RFID2 only) | ✅ |
| Speaker / TTS / music | — | ✅ (I2S speaker) |
| USB-HID / BadUSB | — | ✅ (USB_as_HID) |
| FM (Si4713) | — | ext module (Si4713) |
| iButton / USB Keyboard / USB Mouse | wired/ext | wired/ext |

> T-Deck regular = ESP32-S3 + CC1101 + IR (pins 43/44); no NFC/mic/speaker/FM/USB-HID. T-Deck-Pro adds PN532 + mic + speaker + USB-HID. BadUSB needs `USB_as_HID` (Pro).

---

## 1. WiFi (`wifi_commands.cpp` + `WifiMenu.cpp`)

| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| connect | `wifi on` | Join a saved network; else start AP | base for attacks; get IP |
| add net | `wifi add <SSID> <pwd>` | store credential | pre-staging |
| AP mode | `wifi on` (no net) | start `bruce`/`brucenet` | evil-portal / cred capture |
| info | menu `AP info` | SSID, IP, ch, BSSID, WPS | recon |
| deauth | menu `Wifi Atks`→`Target Atks`/`Deauth Flood`/`Enhanced Deauth` | forged deauth frames to AP/client | kick clients → capture |
| beacon spam | menu `Wifi Atks`→`Beacon SPAM` | flood forged beacons | client connect/DoS |
| karma | menu `Wifi Atks`→`Karma Attack` | answer probe requests; auto evil portal | capture creds of roaming devices |
| evil portal | menu `Evil Portal` | captive-portal login page | **credential capture** |
| arp | `arp` (alias `scan hosts`) | ARP scan of subnet | host discovery |
| arp poison | menu `NetCut` | ARP spoof | MITM / deauth |
| responder | menu `Responder` | LLMNR/NBT-NS/MDNS responder | **NTLM/cred capture** |
| listen tcp | `listen` | TCP listener (default port) | receive data |
| client tcp | menu `Client TCP` | dial out | data exfil / pivot |
| telnet | menu `TelNET` | telnet client | service access |
| ssh | menu `SSH` | SSH client | access remote |
| socks | menu `SOCKS4 Proxy` | SOCKS4 on :1080 | traffic pivot |
| sniffer | `sniffer` | raw 802.11 capture | passive recon |
| chan analyzer | menu `Channel Analyzer` | per-channel signal | RF recon |
| jam detect | menu `Jam Detect` | detect jamming | environment check |
| wireguard | menu `Wireguard` | WG tunnel | secure pivot |
| wiFite | menu `WiFite` | offline/online WPA crack | WPA recovery |
| pass recovery | menu `WiFi Pass Recovery` | recover saved PSK | offline attack |
| brucegotchi | menu `Brucegotchi` | pwnagotchi-style mesh | autonomous capture |

## 2. BLE (`BleMenu.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| scan | menu `BLE Scan` | enumerate BLE devices (RSSI) | recon |
| badble | menu `Bad BLE` | DuckyScript HID over paired BLE | **HID injection** (must be paired) |
| keyboard | menu `BLE Keyboard` | advertise as BLE HID kb | injection w/o pairing |
| spam | menu `BLE Spam` | iOS/Win/Android/Samsung pairing + SourApple/AppleJuice + iBeacon | pairing spam / crash / track |
| suite | menu `BLE Suite` | vuln scan + FastPair/HFP/HID/audio attack chains | deep exploit |
| media | menu `Media Cmds` | media control (Android) | device control |
| disconnect | menu `Disconnect` | drop active BLE | reset (restart needed after badble) |

## 3. Sub-GHz / RF (`rf_commands.cpp`, alias `rf`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| rx | `subghz rx <freq_hz> [raw]` | decode/recv (default cfg freq) | keyfob capture |
| rx raw | `subghz rx raw <freq_hz>` | raw timings | unknown protocol |
| scan | `subghz scan <start_hz> <stop_hz>` | freq sweep (10s) | find transmitters |
| tx | `subghz tx <key_hex> <freq> <te> <count>` | transmit decoded | replay |
| txp | `subghz txp <proto> <freq> <bits> <key> <te> <repeat>` | transmit by protocol name | replay CAME/Linear/… |
| tx_from_file | `subghz tx_from_file <x.sub> [hideUI]` | replay `.sub` | keyfob replay |
| tx_from_buffer | `subghz tx_from_buffer` | replay from serial buffer | scripted |
| keeloqtx | `subghz keeloqtx <mf> <freq> <btn> <serial_hex> <cnt> <repeat>` | rolling-code frame | rolling fobs |
| mfcodes | `subghz mfcodes add/list/clear` | KeeLoq keystore mgmt | persist manufacturer keys |
| RfSend | `RfSend {json}` | Tasmota-style JSON tx | scripted |
| (menu) Spectrum | `Spectrum` / `RSSI Spectrum` / `SquareWave` / `Spectogram` | visual RF | recon |
| (menu) Jammer | `Jammer Intermittent` / `Jammer Full` | PWM/square jam 433M area | **signal jamming** |
| (menu) Record Raw | `Record Raw` | ESP32 RMT capture | capture |

## 4. RFID / NFC (`rfid_commands.cpp`, alias `nfc`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| read | `rfid read [timeout_ms=5000]` | read tag (UID/type/SAK/ATQA/pages) | **key/tag recon** |
| write | `rfid write [timeout]` | write captured dump to tag | re-program |
| clone | `rfid clone [timeout]` | clone UID to Magic card | **key cloning** |
| emulate | `rfid emulate [t4t|felica] [url|text <v>]` | emulate tag (ISO14443-4 / FeliCa) | pass-through / door |
| erase | `rfid erase` | clear tag | blank reusable |
| info | `rfid info` | re-print last read | verify |
| save | `rfid save [name] [bruce\|flipper]` | dump to file | archive |
| loadfile | `rfid loadfile [/path]` | load dump → write/emulate | restore |
| ndef | `rfid ndef [url\|text] [value]` | write NDEF record | tag programming |
| autotest | `rfid autotest [mode] [timeout]` | read/write/clone/emulate/**mfc** (MIFARE) | MIFARE Classic dict attack |
| reset | `rfid reset` | drop module instance | re-init |
| (menu) | `Amiibolink`/`Chameleon`/`SRIX Tool`/`Read EMV`/`Read 125kHz` | Amiibo, CHameleon Ultra, EMV, LF | niche protocols |

## 5. IR (`ir_commands.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| rx | `ir rx [raw]` | decode incoming (10s timeout) | capture remote |
| tx | `ir tx <proto> <addr(8hex)> <cmd(8hex)>` | send decoded (NEC/RC5/RC6/Samsung/…) | **control capture/replay** |
| tx_raw | `ir tx_raw <freq_hz> <samples>` | send raw timings | unknown protocol |
| tx_from_file | `ir tx_from_file <x.ir> [hideUI]` | replay `.ir` | appliance control |
| tx_from_buffer | `ir tx_from_buffer` | replay from buffer | scripted |
| IRSend | `IRSend {json}` | Tasmota JSON | scripted |
| (menu) TV-B-Gone | `TV-B-Gone` | mass "off" burst | **kill all screens** |
| (menu) Custom IR | `Custom IR` | send stored codes | control |
| (menu) IR Jammer | `IR Jammer` | jam IR | block remotes |

## 6. FM (`FMMenu.cpp`, Si4713)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| std | menu `Brdcast std` | 87.5–108 MHz audio | **traffic hijack** |
| rsvd | menu `Brdcast rsvd` | 76–87.5 MHz reserved | low-power jam |
| stop | menu `Brdcast stop` | stop | — |
| spectrum | menu `FM Spectrum` | noise scan | find free freq |
| hijack TA | menu `Hijack TA` | set 107.7 MHz + TA flag | car-radio auto-tune |
| auto | (in std/rsvd) | pick lowest-noise freq | auto placement |

## 7. NRF24 (`NRF24.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| info | menu `Information` | module status | check |
| spectrum | menu `Spectrum` | 2.4 GHz scan | recon |
| mousejack | menu `MouseJack` | inject mouse/keys via 2.4 GHz HID | **wireless HID injection** |
| jammer | menu `NRF Jammer` | band jam (WiFi/BLE/Zigbee/RC/…) | **signal jamming** |

## 8. BadUSB (`badusb_commands.cpp`) — needs `USB_as_HID`
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| run_from_file | `badusb run_from_file <x.txt>` | type DuckyScript | **HID injection** |
| run_from_buffer | `badusb run_from_buffer` | type from buffer | scripted |

## 9. JS interpreter (`interpreter_commands.cpp`, aliases `run`/`interpret`/`er`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| run file | `js <script_path>` (or `js run_from_file <p>`) | run bjs script | automation / glue |
| run buffer | `js run_from_buffer <size>` | run from buffer | scripted |
| exit | `js exit` | stop interpreter | — |

## 10. Crypto (`crypto_commands.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| encrypt | `crypto encrypt <out> <pwd>` (reads buffer) | AES-encrypt | protect secrets |
| encrypt_to_file | `crypto encrypt_to_file <out> <pwd>` | same, explicit file | — |
| decrypt | `crypto decrypt <in> <pwd>` | decrypt, print | read secrets |
| decrypt_from_file | `crypto decrypt_from_file <in> <pwd>` | decrypt file | — |
| type_from_file | `crypto type_from_file <in> <pwd>` | decrypt + type as HID | secret injection |

## 11. Storage (`storage_commands.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| list | `ls`/`dir`/`storage list <path>` | list | — |
| read | `cat`/`type`/`storage read <p>` | print file | — |
| write | `storage write <p> <size>` (buffer) | write file | stage payloads |
| remove | `rm`/`del`/`storage remove <p>` | delete | — |
| mkdir/rmdir | `md`/`mkdir`/`storage mkdir <p>`, `rmdir <p>` | dirs | — |
| md5/crc32 | `md5 <p>`, `crc32 <p>` | checksum | integrity |
| stat | `storage stat <p>` | size/mtime | — |
| rename/copy | `storage rename <a> <b>`, `storage copy <a> <b>` | move/dup | — |
| ymodem | `storage ymodem <p>` | Y-modem over serial | file transfer (128B blocks) |
| free | `storage free <sd\|littlefs>` | space | — |

## 12. Wire tools (`wire_commands.cpp`)
| Command | Syntax | What it does | Pentest use |
|---|---|---|---|
| uart begin | `wire uart begin <baud=115200> <rx=-1> <tx=-1>` | open UART bridge | **UART terminal** |
| uart send | `wire uart send <text…>` | write | console cmds |
| uart read | `wire uart read [timeout=1000]` | read | capture console |
| uart end/status | `wire uart end`, `wire uart status` | close/state | — |
| i2c scan | `wire i2c scan <sda=-1> <scl=-1>` | find addresses | **bus probing** |
| i2c read | `wire i2c read <addr> <reg> <sda> <scl> [sys]` | read reg | read chip |
| i2c write | `wire i2c write <addr> <reg> <val> <sda> <scl> [sys]` | write reg | write chip |
| spi begin | `wire spi begin <sck> <miso> <mosi> <cs> <freq=1M>` | open SPI | — |
| spi xfer | `wire spi xfer <hexbytes>` | SPI transfer | **SPI flash xfer** |
| spi flashid | `wire spi flashid` | JEDEC id | identify flash |
| spi end | `wire spi end` | release | — |
| jtag idcode | `wire jtag idcode <tck> <tms> <tdi> <tdo>` | read IDCODE | **JTAG IDCODE** |
| cont test | `wire cont test <pin_a> [pin_b]` | continuity (pin_b<0=GND) | **continuity** |
| (held) LA | `wire la capture/dump/status` | logic analyzer (disabled) | — |

## 13. Misc
| Family | Command | Syntax | What it does | Pentest use |
|---|---|---|---|---|
| GPIO | mode/set/read | `gpio mode <p> <0-9>`, `gpio set <p> <0\|1>`, `gpio read <p>` | pin I/O | control/sense |
| Power | poweroff/reboot/sleep | `poweroff`/`power off`, `reboot`/`power reboot`, `sleep`/`power sleep` | state mgmt | |
| LED | r/g/b/rgb/hex/br/effect/off | `led rgb 255 0 0`, `led hex ff0000`, `led br 50`, `led effect 3` | indicator | |
| Screen | brightness/color/clock | `screen brightness <0-255>`, `screen color rgb r g b`, `screen color hex RRGGBB`, `clock` | UI | |
| Sound | tone/play/tts | `tone <f> <d>`, `play <file\|rttl>`, `tts <text>` (speaker) | alerts/voIP | |
| Settings | settings/factory_reset | `settings` (dump), `settings <k> [v]`, `factory_reset` | config | |
| System | info/! | `info`, `!` | version/MAC/wifi | |
| System | uptime/date/free | `uptime`, `date`, `free` | state | |
| i2c | `i2c` | scan sys_i2c + i2c_bus | **bus probing** | |
| Display | `display dump\|start\|stop\|status\|info` | TFT logging | debug | |
| Nav | `nav <key>`, `options <idx>`, `optionsJSON` | drive menu | headless GUI | |
| Loader | `loader list`, `loader open <app>` | open apps | — | |

## 14. Others (`OthersMenu.cpp`)
| Feature | Menu | What it does | Pentest use |
|---|---|---|---|
| iButton | `iButton` | read/write/copy DS1990A (1-wire) | **key cloning (1-wire)** |
| USB Keyboard | `USB Keyboard` | Bruce as USB keyboard | HID |
| USB Clicker | `USB Clicker` | timed mouse clicks | automation |
| USB U2F | `USB U2F` | emulate U2F FIDO token | 2FA |
| Microphone | `Record`/`Spectrum` | mic capture / spectrum | eavesdrop |
| QRCodes | `QRCodes` | print QR (AP / string) | |
| Megalodon | `Megalodon` | easter egg | |
| Timer | `Timer` (Clock menu) | countdown + beep | |
| LoRa | `LoRa`→`Chat` | LoRa chat | long-range |
| GPS | `GpsMenu` | `Wardriving`/`Scan WiFi`/`Scan BLE`/`Scan Both`/`GPS Tracker` | **wardriving + GPS** |
