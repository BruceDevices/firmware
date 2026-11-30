#include "mcp.h"
#include "mcp_json.h"
#include "mcp_apps.h"
#include "globals.h"
#include "serialcmds.h"

#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// ---------------------------------------------------------------------------
// Bruce MCP (Model Context Protocol) — JSON-RPC 2.0 over USB serial, BLE NUS,
// and HTTP POST /mcp. See include/mcp.h and docs/mcp.md.
// ---------------------------------------------------------------------------

static McpCaptureSerialDevice *mcpCap = nullptr;

McpCaptureSerialDevice *Mcp::captureDevice() {
    if (!mcpCap) mcpCap = new McpCaptureSerialDevice();
    return mcpCap;
}

// --- event ring (agent-facing notifications: cred captured, scan done, cmd ok/fail) ---
struct McpEvent {
    String kind;
    String text;
    uint32_t ts;
};
static McpEvent mcpEvents[16];
static int mcpEventHead = 0;
static int mcpEventCount = 0;
static SemaphoreHandle_t mcpEventMutex = nullptr;

static void mcpEventLockInit() {
    if (!mcpEventMutex) mcpEventMutex = xSemaphoreCreateMutex();
}

void Mcp::event(const String &kind, const String &detail) {
    String text = kind + ": " + detail;
    mcpEventLockInit();
    xSemaphoreTake(mcpEventMutex, portMAX_DELAY);
    int slot = mcpEventHead;
    mcpEvents[slot].kind = kind;
    mcpEvents[slot].text = text;
    mcpEvents[slot].ts = millis();
    mcpEventHead = (slot + 1) % 16;
    if (mcpEventCount < 16) mcpEventCount++;
    xSemaphoreGive(mcpEventMutex);

    // push as MCP logging notification when a live serial/BLE transport is up
    // (not while output is being captured for an HTTP /mcp call)
    auto *cap = captureDevice();
    if (serialDevice && serialDevice != (SerialDevice *)cap) {
        serialDevice->println(mcpLogNotification(text));
    }
}

String Mcp::drainEvents() {
    JsonDocument doc;
    JsonArray arr = doc["events"].to<JsonArray>();
    mcpEventLockInit();
    xSemaphoreTake(mcpEventMutex, portMAX_DELAY);
    for (int i = 0; i < mcpEventCount; i++) {
        int idx = (mcpEventHead - 1 - i + 16) % 16;
        JsonObject o = arr.add<JsonObject>();
        o["kind"] = mcpEvents[idx].kind;
        o["text"] = mcpEvents[idx].text;
        o["ts"] = mcpEvents[idx].ts;
    }
    mcpEventCount = 0;
    mcpEventHead = 0;
    xSemaphoreGive(mcpEventMutex);
    String out;
    serializeJson(doc, out);
    return out;
}

// --- JSON-RPC helpers -------------------------------------------------------

static String rpcResult(const JsonDocument &doc, int id, bool idNull, const String &resultJson) {
    (void) id;
    (void) idNull;
    String r = "{\"jsonrpc\":\"2.0\",\"id\":";
    String preservedId;serializeJson(doc["id"],preservedId);
    r += preservedId;
    r += ",\"result\":" + resultJson + "}";
    return r;
}

static String rpcError(int id, bool idNull, int code, const String &msg, const JsonDocument *request = nullptr) {
    JsonDocument response;
    response["jsonrpc"]="2.0";
    if(request) response["id"]=(*request)["id"];
    else if(idNull) response["id"]=nullptr;
    else response["id"]=id;
    response["error"]["code"]=code;
    response["error"]["message"]=msg;
    String out;serializeJson(response,out);return out;
}

// Run a CLI command with output captured. Returns captured text.
// ok is set to the CLI parse result.
static String runCli(const String &cmd, bool &ok, uint32_t timeoutMs = 20000) {
    auto *cap = Mcp::captureDevice();
    cap->out = "";
    // drain stale responses
    bool d;
    while (xQueueReceive(rspQueue, &d, 0) == pdTRUE) {}
    SerialDevice *saved = serialDevice;
    serialDevice = cap;
    parseSerialCommand(cmd, true, true); // enqueue; CLI task executes + signals rspQueue
    ok = false;
    uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs) {
        if (xQueueReceive(rspQueue, &ok, 0) == pdTRUE) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    serialDevice = saved;
    String out = cap->out;
    while (out.endsWith("\n")) out.remove(out.length() - 1);
    if (out.length() == 0 && !ok) out = "ERROR: command failed: " + cmd;
    return out;
}

// --- tool definitions -------------------------------------------------------

struct ToolDef {
    const char *name;
    const char *desc;
    const char *schema;
};

static const ToolDef kTools[] = {
    {"bruce_exec",
     "Run any Bruce serial CLI command verbatim (full firmware command set; use bruce_help for syntax).",
     "{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\",\"description\":\"CLI command line\"},\"timeout_ms\":{\"type\":\"integer\",\"description\":\"Optional timeout in ms, default 20000\"}},\"required\":[\"command\"]}"},
    {"bruce_help",
     "On-device usage/help for a command or topic.",
     "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\",\"description\":\"command or topic, e.g. 'rf' or 'rf tx'\"}}}"},
    {"bruce_options",
     "Device options/settings for a topic (JSON), optionally run it.",
     "{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\",\"description\":\"options topic\"},\"run\":{\"type\":\"boolean\",\"description\":\"apply/run instead of list\"}}}"},
    {"bruce_systeminfo",
     "Device info: version, board, free heap, uptime.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_wifi_status", "Show current WiFi connection state.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_wifi_connect",
     "Connect WiFi client to an AP.",
     "{\"type\":\"object\",\"properties\":{\"ssid\":{\"type\":\"string\"},\"password\":{\"type\":\"string\"}},\"required\":[\"ssid\",\"password\"]}"},
    {"bruce_arp_scan",
     "ARP scan of the current subnet (host discovery).",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_tcp_listen",
     "Open a TCP listener (port) to catch connections / forward to the console.",
     "{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"integer\",\"default\":4444}},\"required\":[\"port\"]}"},
    {"bruce_sniffer",
     "Start raw WiFi packet sniffer (streaming to console/serial).",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_responder",
     "LLMNR/NBT-NS responder for credential capture on the current network.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_rf_scan",
     "Sub-GHz spectrum scan between two frequencies (CC1101).",
     "{\"type\":\"object\",\"properties\":{\"start_frequency\":{\"type\":\"integer\",\"description\":\"Hz\"},\"stop_frequency\":{\"type\":\"integer\",\"description\":\"Hz\"}},\"required\":[\"start_frequency\",\"stop_frequency\"]}"},
    {"bruce_rf_rx",
     "Receive sub-GHz traffic on a frequency.",
     "{\"type\":\"object\",\"properties\":{\"frequency\":{\"type\":\"integer\",\"description\":\"Hz\"}}}"},
    {"bruce_rf_tx",
     "Transmit a stored/decoded sub-GHz key (rf add entry).",
     "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"integer\",\"description\":\"stored code index\"},\"frequency\":{\"type\":\"integer\",\"default\":433920000},\"te\":{\"type\":\"integer\",\"default\":0},\"count\":{\"type\":\"integer\",\"default\":10}},\"required\":[\"key\"]}"},
    {"bruce_rf_txp",
     "Transmit a known sub-GHz protocol (e.g. holtek/keeloq raw).",
     "{\"type\":\"object\",\"properties\":{\"protocol\":{\"type\":\"string\"},\"frequency\":{\"type\":\"integer\",\"default\":433920000},\"bits\":{\"type\":\"integer\",\"default\":24},\"key\":{\"type\":\"integer\",\"default\":0},\"te\":{\"type\":\"integer\",\"default\":0},\"repeat\":{\"type\":\"integer\",\"default\":10}},\"required\":[\"protocol\"]}"},
    {"bruce_rf_keeloq_tx",
     "Transmit a Keeloq-encoded code.",
     "{\"type\":\"object\",\"properties\":{\"manufacturer\":{\"type\":\"string\"},\"frequency\":{\"type\":\"integer\",\"default\":433920000},\"button\":{\"type\":\"integer\",\"default\":1},\"serial\":{\"type\":\"integer\",\"default\":0},\"counter\":{\"type\":\"integer\",\"default\":1},\"repeat\":{\"type\":\"integer\",\"default\":10}},\"required\":[\"manufacturer\"]}"},
    {"bruce_rf_list", "List stored sub-GHz codes.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_rf_add", "Add a stored sub-GHz code entry.",
     "{\"type\":\"object\",\"properties\":{\"entry\":{\"type\":\"string\"}},\"required\":[\"entry\"]}"},
    {"bruce_rf_clear", "Clear stored sub-GHz codes.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_rf_tx_from_file",
     "Transmit a captured sub-GHz burst from a stored .subghz file.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_rfid_read", "Read a proxim/MIFARE tag (NFC, T-Deck-Pro only).",
     "{\"type\":\"object\",\"properties\":{\"timeout\":{\"type\":\"integer\",\"default\":5000}}}"},
    {"bruce_rfid_info", "Show details of the last read tag.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_rfid_clone", "Clone a tag into the Bruce internal keyfob memory.",
     "{\"type\":\"object\",\"properties\":{\"timeout\":{\"type\":\"integer\",\"default\":5000}}}"},
    {"bruce_rfid_write", "Write/patch a tag block.",
     "{\"type\":\"object\",\"properties\":{\"timeout\":{\"type\":\"integer\",\"default\":5000}}}"},
    {"bruce_rfid_erase", "Erase a tag.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_rfid_save", "Save a tag dump to a file.",
     "{\"type\":\"object\",\"properties\":{\"filename\":{\"type\":\"string\",\"default\":\"rfid_dump\"},\"format\":{\"type\":\"string\",\"default\":\"bruce\"}}}"},
    {"bruce_rfid_load", "Load a tag dump from a file.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\",\"default\":\"/BruceRFID/rfid_dump.rfid\"}}}"},
    {"bruce_rfid_autotest",
     "Full read/write/erase autotest of a tag.",
     "{\"type\":\"object\",\"properties\":{\"mode\":{\"type\":\"string\",\"default\":\"read-write\"},\"timeout\":{\"type\":\"integer\",\"default\":5000}}}"},
    {"bruce_ir_rx", "Capture IR remote signals (TV etc.).",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_ir_tx",
     "Transmit an IR protocol (nec/rc5/rc6/samsung...).",
     "{\"type\":\"object\",\"properties\":{\"protocol\":{\"type\":\"string\"}},\"required\":[\"protocol\"]}"},
    {"bruce_ir_tx_file", "Replay a captured IR file.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_badusb_file",
     "Run a BadUSB HID script from a file (Ducky syntax; needs USB-HID board).",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_badusb_buffer",
     "Run a BadUSB HID script from an inline script string.",
     "{\"type\":\"object\",\"properties\":{\"script\":{\"type\":\"string\",\"description\":\"Ducky script\"}},\"required\":[\"script\"]}"},
    {"bruce_encrypt", "Encrypt a file with a password (AES).",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"},\"password\":{\"type\":\"string\"}},\"required\":[\"filepath\",\"password\"]}"},
    {"bruce_decrypt", "Decrypt a file with a password.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"},\"password\":{\"type\":\"string\"}},\"required\":[\"filepath\",\"password\"]}"},
    {"bruce_ls", "List files on the SD card / LittleFS.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\",\"default\":\"\"}}}"},
    {"bruce_cat", "Print a file's contents.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_write_file",
     "Write text to a file (size = bytes to read from serial input).",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"},\"size\":{\"type\":\"integer\",\"default\":0}},\"required\":[\"filepath\"]}"},
    {"bruce_md5", "MD5 hash of a file.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_crc32", "CRC32 of a file.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_stat", "File stat info.",
     "{\"type\":\"object\",\"properties\":{\"filepath\":{\"type\":\"string\"}},\"required\":[\"filepath\"]}"},
    {"bruce_free", "Free storage space.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_uart_begin", "Configure UART bus (baud, rx, tx; -1 = default).",
     "{\"type\":\"object\",\"properties\":{\"baud\":{\"type\":\"integer\",\"default\":115200},\"rx\":{\"type\":\"integer\",\"default\":-1},\"tx\":{\"type\":\"integer\",\"default\":-1}}}"},
    {"bruce_uart_send", "Send bytes over the UART bus.",
     "{\"type\":\"object\",\"properties\":{\"data\":{\"type\":\"string\"}},\"required\":[\"data\"]}"},
    {"bruce_uart_read", "Read from the UART bus.",
     "{\"type\":\"object\",\"properties\":{\"timeout\":{\"type\":\"integer\",\"default\":1000}}}"},
    {"bruce_i2c_scan", "I2C bus scan.",
     "{\"type\":\"object\",\"properties\":{\"sda\":{\"type\":\"integer\",\"default\":-1},\"scl\":{\"type\":\"integer\",\"default\":-1}}}"},
    {"bruce_i2c_read", "Read an I2C register.",
     "{\"type\":\"object\",\"properties\":{\"addr\":{\"type\":\"integer\"},\"reg\":{\"type\":\"integer\"},\"sda\":{\"type\":\"integer\",\"default\":-1},\"scl\":{\"type\":\"integer\",\"default\":-1}},\"required\":[\"addr\",\"reg\"]}"},
    {"bruce_i2c_write", "Write an I2C register.",
     "{\"type\":\"object\",\"properties\":{\"addr\":{\"type\":\"integer\"},\"reg\":{\"type\":\"integer\"},\"value\":{\"type\":\"integer\"},\"sda\":{\"type\":\"integer\",\"default\":-1},\"scl\":{\"type\":\"integer\",\"default\":-1}},\"required\":[\"addr\",\"reg\",\"value\"]}"},
    {"bruce_spi_flashid", "Read an SPI flash ID.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_jtag_idcode", "JTAG IDCODE read (tck/tms/tdi/tdo; -1 = default).",
     "{\"type\":\"object\",\"properties\":{\"tck\":{\"type\":\"integer\",\"default\":-1},\"tms\":{\"type\":\"integer\",\"default\":-1},\"tdi\":{\"type\":\"integer\",\"default\":-1},\"tdo\":{\"type\":\"integer\",\"default\":-1}}}"},
    {"bruce_la_capture",
     "Logic-analyzer capture (res samples/s, depth, pins; -1 = session pins).",
     "{\"type\":\"object\",\"properties\":{\"res\":{\"type\":\"integer\",\"default\":1000000},\"depth\":{\"type\":\"integer\",\"default\":2048},\"pin1\":{\"type\":\"integer\",\"default\":-1},\"pin2\":{\"type\":\"integer\",\"default\":-1},\"pin3\":{\"type\":\"integer\",\"default\":-1},\"pin4\":{\"type\":\"integer\",\"default\":-1}}}"},
    {"bruce_continuity",
     "Continuity test between two pins (pin_b < 0 = vs GND).",
     "{\"type\":\"object\",\"properties\":{\"pin_a\":{\"type\":\"integer\"},\"pin_b\":{\"type\":\"integer\",\"default\":-1}},\"required\":[\"pin_a\"]}"},
    {"bruce_led",
     "Set the LED (red/green/blue 0-255, hex color, rgb, or effect name).",
     "{\"type\":\"object\",\"properties\":{\"channel\":{\"type\":\"string\",\"enum\":[\"red\",\"green\",\"blue\",\"hex\",\"rgb\",\"effect\",\"brightness\",\"off\"]},\"value\":{\"type\":\"string\"},\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},\"b\":{\"type\":\"integer\"}},\"required\":[\"channel\"]}"},
    {"bruce_beep", "Tone/beep (frequency Hz, duration ms).",
     "{\"type\":\"object\",\"properties\":{\"frequency\":{\"type\":\"integer\",\"default\":1000},\"duration\":{\"type\":\"integer\",\"default\":100}},\"required\":[\"frequency\"]}"},
    {"bruce_play", "Play a stored sound/song.",
     "{\"type\":\"object\",\"properties\":{\"song\":{\"type\":\"string\"}},\"required\":[\"song\"]}"},
    {"bruce_brightness", "Set screen brightness (0-100).",
     "{\"type\":\"object\",\"properties\":{\"value\":{\"type\":\"integer\",\"default\":50}},\"required\":[\"value\"]}"},
    {"bruce_clock", "Show/enable the clock on screen.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_reboot", "Reboot Bruce.", "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_sleep", "Enter sleep mode.", "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_poweroff", "Power off.", "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_nav",
     "Drive the UI (sel/esc/up/down/next/prev) for menu-driven tools (BLE, NFC, FM, Pwnagotchi, ...).",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"sel\",\"esc\",\"up\",\"down\",\"next\",\"prev\"]},\"duration\":{\"type\":\"integer\",\"default\":0}},\"required\":[\"action\"]}"},
    {"bruce_display", "Set the screen display option.",
     "{\"type\":\"object\",\"properties\":{\"option\":{\"type\":\"string\"}},\"required\":[\"option\"]}"},
    {"bruce_date", "Current date/time.", "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_screenshot",
     "Capture the screen (PNG). Over HTTP use GET /getscreen; over serial this returns a hint.",
     "{\"type\":\"object\",\"properties\":{}}"},
    {"bruce_events",
     "Drain and return device events (command success/fail, credential captures, scan/capture completions). Empty when no new events.",
     "{\"type\":\"object\",\"properties\":{}}"},
};

static String toolsListJson(size_t start) {
    JsonDocument doc;
    JsonArray tools = doc["tools"].to<JsonArray>();
    const size_t baseCount=sizeof(kTools)/sizeof(kTools[0]);
    const size_t total=baseCount+mcpAppsCount();
    size_t end=start+4;
    if(end>total) end=total;
    for(size_t index=start;index<end;++index) {
        if(index>=baseCount) { mcpAppsAppendTool(tools,index-baseCount);continue; }
        const auto &t=kTools[index];
        JsonObject o=tools.add<JsonObject>();
        o["name"]=t.name;o["description"]=t.desc;
        JsonDocument schema;deserializeJson(schema,t.schema);o["inputSchema"]=schema;
    }
    if(end<total) doc["nextCursor"]=String(end);
    String out;
    serializeJson(doc, out);
    return out;
}

// Build the CLI command line for a tool + args
static String buildCmd(const String &name, JsonDocument &a, bool &ok) {
    auto s = [&](const char *k) -> String { return a.containsKey(k) ? a[k].as<String>() : String(); };
    auto i = [&](const char *k, int d) -> int { return a.containsKey(k) ? a[k].as<int>() : d; };
    ok = true; // all branches below are known tools
    if (name == "bruce_exec") return s("command");
    if (name == "bruce_help") return "help " + s("topic");
    if (name == "bruce_options") return (a["run"] | false) ? "options run" : "optionsJSON " + s("topic");
    if (name == "bruce_systeminfo") return "info";
    if (name == "bruce_wifi_status") return "wifi status";
    if (name == "bruce_wifi_connect") return "wifi connect " + s("ssid") + " " + s("password");
    if (name == "bruce_arp_scan") return "arp";
    if (name == "bruce_tcp_listen") return "listen " + String(i("port", 4444));
    if (name == "bruce_sniffer") return "sniffer";
    if (name == "bruce_responder") return "responder";
    if (name == "bruce_rf_scan") return "rf scan " + String(i("start_frequency", 300000000)) + " " + String(i("stop_frequency", 930000000));
    if (name == "bruce_rf_rx") return "rf rx " + String(i("frequency", -1));
    if (name == "bruce_rf_tx") return "rf tx " + String(i("key", 0)) + " " + String(i("frequency", 433920000)) + " " + String(i("te", 0)) + " " + String(i("count", 10));
    if (name == "bruce_rf_txp") return "rf txp " + s("protocol") + " " + String(i("frequency", 433920000)) + " " + String(i("bits", 24)) + " " + String(i("key", 0)) + " " + String(i("te", 0)) + " " + String(i("repeat", 10));
    if (name == "bruce_rf_keeloq_tx") return "rf keeloqtx " + s("manufacturer") + " " + String(i("frequency", 433920000)) + " " + String(i("button", 1)) + " " + String(i("serial", 0)) + " " + String(i("counter", 1)) + " " + String(i("repeat", 10));
    if (name == "bruce_rf_list") return "rf list";
    if (name == "bruce_rf_add") return "rf add " + s("entry");
    if (name == "bruce_rf_clear") return "rf clear";
    if (name == "bruce_rf_tx_from_file") return "rf tx_from_file " + s("filepath");
    if (name == "bruce_rfid_read") return "rfid read " + String(i("timeout", 5000));
    if (name == "bruce_rfid_info") return "rfid info";
    if (name == "bruce_rfid_clone") return "rfid clone " + String(i("timeout", 5000));
    if (name == "bruce_rfid_write") return "rfid write " + String(i("timeout", 5000));
    if (name == "bruce_rfid_erase") return "rfid erase";
    if (name == "bruce_rfid_save") return "rfid save " + s("filename") + " " + s("format");
    if (name == "bruce_rfid_load") return "rfid loadfile " + s("filepath");
    if (name == "bruce_rfid_autotest") return "rfid autotest " + s("mode") + " " + String(i("timeout", 5000));
    if (name == "bruce_ir_rx") return "ir rx";
    if (name == "bruce_ir_tx") return "ir tx " + s("protocol");
    if (name == "bruce_ir_tx_file") return "ir tx_from_file " + s("filepath");
    if (name == "bruce_badusb_file") return "badusb run_from_file " + s("filepath");
    if (name == "bruce_badusb_buffer") return "badusb run_from_buffer";
    if (name == "bruce_encrypt") return "encrypt " + s("filepath") + " " + s("password");
    if (name == "bruce_decrypt") return "decrypt " + s("filepath") + " " + s("password");
    if (name == "bruce_ls") return "ls " + s("filepath");
    if (name == "bruce_cat") return "cat " + s("filepath");
    if (name == "bruce_write_file") return "write " + s("filepath") + " " + String(i("size", 0));
    if (name == "bruce_md5") return "md5 " + s("filepath");
    if (name == "bruce_crc32") return "crc32 " + s("filepath");
    if (name == "bruce_stat") return "stat " + s("filepath");
    if (name == "bruce_free") return "free";
    if (name == "bruce_uart_begin") return "uart begin " + String(i("baud", 115200)) + " " + String(i("rx", -1)) + " " + String(i("tx", -1));
    if (name == "bruce_uart_send") return "uart send";
    if (name == "bruce_uart_read") return "uart read " + String(i("timeout", 1000));
    if (name == "bruce_i2c_scan") return "i2c scan " + String(i("sda", -1)) + " " + String(i("scl", -1));
    if (name == "bruce_i2c_read") return "i2c read " + String(i("addr", 0)) + " " + String(i("reg", 0)) + " " + String(i("sda", -1)) + " " + String(i("scl", -1));
    if (name == "bruce_i2c_write") return "i2c write " + String(i("addr", 0)) + " " + String(i("reg", 0)) + " " + String(i("value", 0)) + " " + String(i("sda", -1)) + " " + String(i("scl", -1));
    if (name == "bruce_spi_flashid") return "spi flashid";
    if (name == "bruce_jtag_idcode") return "jtag idcode " + String(i("tck", -1)) + " " + String(i("tms", -1)) + " " + String(i("tdi", -1)) + " " + String(i("tdo", -1));
    if (name == "bruce_la_capture") return "la capture " + String(i("res", 1000000)) + " " + String(i("depth", 2048)) + " " + String(i("pin1", -1)) + " " + String(i("pin2", -1)) + " " + String(i("pin3", -1)) + " " + String(i("pin4", -1));
    if (name == "bruce_continuity") return "cont test " + String(i("pin_a", 0)) + " " + String(i("pin_b", -1));
    if (name == "bruce_led") {
        String c = s("channel");
        if (c == "red" || c == "green" || c == "blue") return "led " + c + " " + s("value");
        if (c == "hex") return "led hex " + s("value");
        if (c == "rgb") return "led rgb " + String(i("r", 255)) + " " + String(i("g", 0)) + " " + String(i("b", 0));
        if (c == "effect") return "led effect " + s("value");
        if (c == "brightness") return "led brightness " + s("value");
        if (c == "off") return "led off";
    }
    if (name == "bruce_beep") return "tone " + String(i("frequency", 1000)) + " " + String(i("duration", 100));
    if (name == "bruce_play") return "play " + s("song");
    if (name == "bruce_brightness") return "screen brightness " + String(i("value", 50));
    if (name == "bruce_clock") return "screen clock";
    if (name == "bruce_reboot") return "reboot";
    if (name == "bruce_sleep") return "sleep";
    if (name == "bruce_poweroff") return "poweroff";
    if (name == "bruce_nav") return "nav " + s("action") + " " + String(i("duration", 0));
    if (name == "bruce_display") return "display " + s("option");
    if (name == "bruce_date") return "date";
    if (name == "bruce_screenshot") return "info"; // placeholder; real screenshot is GET /getscreen
    ok = false;
    return "unknown tool " + name;
}

static String callTool(const String &name, JsonDocument &a, bool direct) {
    if (mcpAppsIsTool(name)) return mcpAppsCall(name, a);
    if (name == "bruce_events") {
        return mcpTextResult(Mcp::drainEvents(), false);
    }
    bool ok = false;
    String cmd = buildCmd(name, a, ok);
    if (!ok) {
        return mcpTextResult("unknown tool: " + name, true);
    }
    String out;
    if (direct) {
        // synchronous on the CLI task: swap in the capture device, parse inline
        auto *cap = Mcp::captureDevice();
        cap->out = "";
        SerialDevice *saved = serialDevice;
        serialDevice = cap;
        ok = serialCli.parse(cmd);
        serialDevice = saved;
        out = cap->out;
        while (out.endsWith("\n")) out.remove(out.length() - 1);
        if (out.length() == 0 && !ok) out = "ERROR: command failed: " + cmd;
    } else {
        out = runCli(cmd, ok);
    }
    Mcp::event(ok ? "cmd-ok" : "cmd-fail", name);
    return mcpTextResult(out.length() ? out : "(no output)", !ok);
}

String Mcp::handle(const String &request, bool direct) {
    JsonDocument doc;
    if (deserializeJson(doc, request) != DeserializationError::Ok)
        return rpcError(0, true, -32700, "Parse error");
    bool idNull = doc["id"].isNull();
    int id = idNull ? 0 : (int) doc["id"];
    String method = doc["method"];
    if (method == "initialize") {
        String r = "{\"protocolVersion\":\"2025-03-26\","
                   "\"capabilities\":{\"tools\":{\"listChanged\":false}},"
                   "\"serverInfo\":{\"name\":\"bruce-mcp\",\"version\":\""
                   + String(BRUCE_VERSION) + "\"}}";
        return rpcResult(doc, id, idNull, r);
    }
    if (method == "notifications/initialized") return "";
    if (method == "ping") return rpcResult(doc, id, idNull, "{}");
    if (method == "tools/list") {
        size_t start=0;
        if(!doc["params"]["cursor"].isNull()) {
            if(!doc["params"]["cursor"].is<const char *>()) return rpcError(id,idNull,-32602,"Invalid tool-list cursor",&doc);
            String cursor=doc["params"]["cursor"].as<String>();
            if(cursor.isEmpty() || cursor.length()>6) return rpcError(id,idNull,-32602,"Invalid tool-list cursor",&doc);
            for(unsigned j=0;j<cursor.length();++j) if(cursor[j]<'0' || cursor[j]>'9') return rpcError(id,idNull,-32602,"Invalid tool-list cursor",&doc);
            start=cursor.toInt();
            if(start>=sizeof(kTools)/sizeof(kTools[0])+mcpAppsCount()) return rpcError(id,idNull,-32602,"Invalid tool-list cursor",&doc);
        }
        return rpcResult(doc,id,idNull,toolsListJson(start));
    }
    if (method == "tools/call") {
        String name = doc["params"]["name"] | String("");
        JsonDocument args = doc["params"]["arguments"];
        return rpcResult(doc, id, idNull, callTool(name, args, direct));
    }
    return rpcError(id, idNull, -32601, "Method not found: " + method, &doc);
}

String Mcp::capture(const String &command, uint32_t timeoutMs) {
    bool ok = false;
    return runCli(command, ok, timeoutMs);
}
