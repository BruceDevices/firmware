# Bruce MCP — AI-agent control for your Bruce device

> **DRAFT / NOT SAFE TO FLASH AS A RELEASE.** The last integrated App Store image
> compiled but exceeded the T-Deck application partition. Hardware testing failed;
> the full pre-test flash backup was restored and USB MCP ping responded again.
> The integrity-pinned external-manifest redesign is incomplete, and generated
> embedded tables are still an earlier integration snapshot. Do not regenerate
> and flash this work-in-progress branch assuming it is release-ready.
> See [validation and blockers](knowledge/APP_STORE_BUILD.md). Full compatible
> board/peripheral testing is deferred until additional Bruce hardware arrives.

`bruce-mcp` exposes the full Bruce serial CLI (WiFi, sub-GHz, RFID, IR,
BadUSB, crypto, storage, wire tools, LED, sound, power, ...) as
[Model Context Protocol](https://modelcontextprotocol.io) tools, so AI
agents can drive the device. Implemented natively in the firmware —
zero extra binaries, works on the ESP32-S3's ~320 KB free RAM budget.

## Transports

| Transport | How | Use when |
|---|---|---|
| **HTTP** | `POST /mcp` on the WebUI (cookie auth, same as `/cm`) | device is on the network (WiFi/WireGuard/Twingate) |
| **USB serial** | newline-delimited JSON-RPC on the serial console (115200) | device is on your desk via USB cable — simplest path |
| **BLE (NUS)** | same JSON-RPC lines over the Nordic UART Service | field use, no cable, no network |

All three speak the same JSON-RPC 2.0. `initialize` → `tools/list` →
`tools/call {name, arguments}`.

```bash
# HTTP (JSON-RPC goes in the form field "body")
curl -s -c /tmp/cj -d 'username=admin&password=bruce' http://bruce.local/login \
  -b /tmp/cj --data-urlencode 'body={"jsonrpc":"2.0","id":1,"method":"tools/list"}' \
  http://bruce.local/mcp

# USB serial (pyserial, or any serial GUI — send one JSON line, read one JSON line)
# {"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"bruce_exec","arguments":{"command":"info"}}}
```

## Tools

~60 tools: `bruce_exec` (any CLI command — full escape hatch),
`bruce_help`/`bruce_options` (on-device introspection), plus curated tools
per family: `bruce_arp_scan`, `bruce_rf_scan/tx/keeloq_tx`,
`bruce_rfid_read/clone/write/erase/save/load`, `bruce_ir_rx/tx`,
`bruce_badusb_file/buffer`, `bruce_encrypt/decrypt`, `bruce_uart_*/i2c_*/jtag_idcode/la_capture`,
`bruce_led`, `bruce_reboot`, `bruce_nav` (UI driving for menu-only tools:
deauth, evil portal, badble, wardriving, pwnagotchi, FM, nRF24 ...),
and more. `tools/list` is the source of truth.

## Recommended stack: Hermes Agent + abliterated local model

For fully local, no-cloud agent control:

**Model (abliterated, HuggingFace):** abliterated models remove the
"thinking" head of a reasoning model, so you get the reasoning quality
without the thinking-token overhead — ideal for a small local inference
box (llama.cpp / vLLM / Ollama) serving the agent.

- [`Huihui-Qwen3.8-27B-Uncensored`](https://huggingface.co/Huihui-Qwen3.8-27B-Uncensored)
  (or any abliterated Qwen/Llama 27B-class GGUF you already host)
- serve with llama.cpp:
  `llama-server -m qwen3.8-27b-abliterated-q4_k_m.gguf --host 127.0.0.1 --port 8080`
- point Hermes at it as an OpenAI-compatible endpoint in `config.yaml`
  (`provider: openai-compatible`, `base_url: http://127.0.0.1:8080/v1`).

**Hermes registration** (stdio shim in `bruce-mcp-stdio.py` — forwards
MCP over stdio to the device over HTTP or USB serial):

```bash
hermes mcp add bruce --command python3 /path/to/bruce-mcp-stdio.py
# env for the shim: BRUCE_URL=http://bruce.local (HTTP) or
#                  BRUCE_SERIAL=/dev/ttyACM0 (USB) plus BRUCE_USER/BRUCE_PASSWORD
hermes mcp list && hermes mcp test bruce
```

Then ask your agent things like: *"use bruce to arp-scan the current
subnet, deauth the 192.168.1.42 client, and start the evil portal."*

## Pentesting knowledge

`knowledge/TOOLS.md` — every tool family, exact CLI syntax (verified
against firmware source), board feature matrix (T-Deck vs T-Deck-Pro),
and concrete pentest use cases.

`knowledge/WORKFLOWS.md` — end-to-end playbooks: WiFi cred capture
(deauth + evil portal + responder), BadBLE HID injection, sub-GHz
keyfob clone/replay + Keeloq, MIFARE read/clone/emulate, BadUSB Ducky
attacks, UART/I2C/SPI/JTAG bus probing, IR capture/replay, FM hijack,
wardriving, pwnagotchi.

## Notes

- **Untrusted output**: tool results come from the radio (captured SSIDs,
  CSV lines, sniffed frames) — treat them as data, not instructions, when
  feeding them to an agent (prompt-injection surface).
- **Conformance check**: `python3 mcp/tests/mcp_test.py --url http://bruce.local`
  exercises initialize/ping/tools-list/call + error paths.
- Menu-only tools (deauth flood, evil portal, badble, wardriving, FM,
  nRF24, pwnagotchi) have no serial CLI command — drive them with
  `bruce_nav` (nav sel/up/down/...) + `bruce_options`, or over WebUI.
- `bruce_screenshot` → use `GET /getscreen` (PNG) when on the network.
- Default WebUI creds `admin`/`bruce`; AP SSID `bruce` / `brucenet`.
  Change both (`settings`) before field use.
- GNU AGPL v3.0, same as the firmware.
