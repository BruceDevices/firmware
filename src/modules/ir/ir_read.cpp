/**
 * @file ir_read.cpp
 * @author @im.nix (https://github.com/Niximkk)
 * @author Rennan Cockles (https://github.com/rennancockles)
 * @brief Read IR signals
 * @version 0.2
 * @date 2024-08-03
 */

#include "ir_read.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/settings.h"
#include "custom_ir.h"
#include "ir_utils.h"
#include <IRrecv.h>
#include <IRutils.h>
#include <globals.h>
#if defined(BRUCE_M5STICK_S3)
#include "core/bus_HAL.h"
#include <M5Unified.h>
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <vector>
#endif

#define IR_FREQUENCY 38000
#define DUTY_CYCLE 0.330000

String uint32ToString(uint32_t value) {
    char buffer[12] = {0};
    snprintf(
        buffer,
        sizeof(buffer),
        "%02lX %02lX %02lX %02lX",
        value & 0xFF,
        (value >> 8) & 0xFF,
        (value >> 16) & 0xFF,
        (value >> 24) & 0xFF
    );
    return String(buffer);
}

String uint32ToStringInverted(uint32_t value) {
    char buffer[12] = {0};
    snprintf(
        buffer,
        sizeof(buffer),
        "%02lX %02lX %02lX %02lX",
        (value >> 24) & 0xFF,
        (value >> 16) & 0xFF,
        (value >> 8) & 0xFF,
        value & 0xFF
    );
    return String(buffer);
}

IrRead::IrRead(bool headless_mode, bool raw_mode) {
    headless = headless_mode;
    raw = raw_mode;
    setup();
}

IrRead::~IrRead() { rxDisable(); }
bool quickloop = false;

#if defined(BRUCE_M5STICK_S3)
namespace {
constexpr size_t kRmtRxCapacity = 512;
constexpr uint32_t kRmtFrameGapNs = 15000000;
constexpr uint32_t kRmtGlitchMinNs = 3180;
constexpr uint32_t kMinMarkUs = 35;
constexpr uint32_t kFrameSplitGapUs = 18000;

struct IrRun {
    bool level;
    uint32_t durationUs;
};

static void stripLowGlitches(std::vector<IrRun> &runs) {
    for (size_t i = 0; i < runs.size();) {
        if (!runs[i].level && runs[i].durationUs < kMinMarkUs) {
            if (i > 0 && i + 1 < runs.size() && runs[i - 1].level && runs[i + 1].level) {
                runs[i - 1].durationUs += runs[i].durationUs + runs[i + 1].durationUs;
                runs.erase(runs.begin() + i, runs.begin() + i + 2);
            } else {
                runs.erase(runs.begin() + i);
                if (i > 0 && i < runs.size() && runs[i - 1].level == runs[i].level) {
                    runs[i - 1].durationUs += runs[i].durationUs;
                    runs.erase(runs.begin() + i);
                }
            }
            continue;
        }
        ++i;
    }
}

static bool tryDecodePulseDistanceByPeriod(const std::vector<uint16_t> &rawUs, decode_results *results) {
    if (results == nullptr || rawUs.size() < 66) return false;

    size_t endPairs = rawUs.size() / 2U;
    for (size_t k = 32U; k < endPairs; ++k) {
        if (rawUs[2U * k + 1U] >= 6000U) {
            endPairs = k;
            break;
        }
    }
    if (endPairs < 33U) return false;

    const size_t start = endPairs - 32U;
    uint32_t hdrTotal = 0;
    for (size_t i = 0; i < 2U * start; ++i) hdrTotal += rawUs[i];

    const bool isSamsungHdr = (hdrTotal >= 7000U && hdrTotal <= 11400U);
    const bool isNecHdr = (hdrTotal >= 11500U && hdrTotal <= 16000U);
    if (!isSamsungHdr && !isNecHdr) return false;

    uint32_t value = 0;
    for (size_t b = 0; b < 32U; ++b) {
        const uint32_t period =
            static_cast<uint32_t>(rawUs[2U * (start + b)]) + rawUs[2U * (start + b) + 1U];
        value <<= 1;
        if (period >= 1900U && period <= 2600U) {
            value |= 1U;
        } else if (!(period >= 880U && period <= 1400U)) {
            return false;
        }
    }

    const uint8_t b0 = (value >> 24) & 0xFFU;
    const uint8_t b1 = (value >> 16) & 0xFFU;
    const uint8_t b2 = (value >> 8) & 0xFFU;
    const uint8_t b3 = value & 0xFFU;

    if (isSamsungHdr) {
        if (b0 != b1 || b2 != static_cast<uint8_t>(b3 ^ 0xFFU)) return false;
        results->decode_type = decode_type_t::SAMSUNG;
        results->bits = 32;
        results->value = value;
        results->address = reverseBits(b0, 8);
        results->command = reverseBits(b2, 8);
        results->repeat = false;
        results->overflow = false;
        return true;
    }

    if (isNecHdr) {
        if (b2 != static_cast<uint8_t>(b3 ^ 0xFFU)) return false;
        results->decode_type = decode_type_t::NEC;
        results->bits = 32;
        results->value = value;
        results->command = reverseBits(b2, 8);
        if (b0 == static_cast<uint8_t>(b1 ^ 0xFFU)) {
            results->address = reverseBits(b0, 8);
        } else {
            results->address = (reverseBits(b1, 8) << 8) | reverseBits(b0, 8);
        }
        results->repeat = false;
        results->overflow = false;
        return true;
    }
    return false;
}

static bool isPlausibleRawFrame(const std::vector<uint16_t> &rawUs) {
    if (rawUs.size() < 18) return false;
    if (rawUs.size() < 60 && rawUs[1] >= 9000) return false;
    size_t marksOver60 = 0;
    uint16_t maxMark = 0;
    for (size_t i = 0; i < rawUs.size(); i += 2) {
        if (rawUs[i] >= 60) ++marksOver60;
        if (rawUs[i] > maxMark) maxMark = rawUs[i];
    }
    return maxMark >= 1200 && marksOver60 >= 8;
}
} // namespace

bool IRAM_ATTR IrRead::onRmtRxDone(
    rmt_channel_handle_t chan, const rmt_rx_done_event_data_t *edata, void *user_ctx
) {
    auto *self = static_cast<IrRead *>(user_ctx);
    if (self && edata) {
        self->_rmtCount = edata->num_symbols;
        self->_rmtDone = true;
        self->_rmtArmed = false;
    }
    return false;
}

void IrRead::rxEnable() {
    rxDisable();
    setIrRxActive(true);
    lockSysI2CBus();
    M5.Speaker.end();
    unlockSysI2CBus();
    vTaskDelay(pdMS_TO_TICKS(20));
    setup_ir_pin(bruceConfigPins.irRx, INPUT_PULLUP);
    gpio_set_pull_mode(static_cast<gpio_num_t>(bruceConfigPins.irRx), GPIO_PULLUP_ONLY);

    _rmtSymbols = static_cast<rmt_symbol_word_t *>(
        heap_caps_malloc(kRmtRxCapacity * sizeof(rmt_symbol_word_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
    );
    if (_rmtSymbols) {
        rmt_rx_channel_config_t cfg = {};
        cfg.gpio_num = static_cast<gpio_num_t>(bruceConfigPins.irRx);
        cfg.clk_src = RMT_CLK_SRC_DEFAULT;
        cfg.resolution_hz = 1000000;
        cfg.mem_block_symbols = 64;
        if (rmt_new_rx_channel(&cfg, &_rmtRx) == ESP_OK && _rmtRx) {
            rmt_rx_event_callbacks_t cbs = {};
            cbs.on_recv_done = onRmtRxDone;
            if (rmt_rx_register_event_callbacks(_rmtRx, &cbs, this) == ESP_OK &&
                rmt_enable(_rmtRx) == ESP_OK) {
                gpio_set_pull_mode(static_cast<gpio_num_t>(bruceConfigPins.irRx), GPIO_PULLUP_ONLY);
                unsigned long startWait = millis();
                unsigned long highSince = 0;
                while (millis() - startWait < 30) {
                    if (digitalRead(bruceConfigPins.irRx) == HIGH) {
                        if (highSince == 0) highSince = millis();
                        if (millis() - highSince >= 10) break;
                    } else {
                        highSince = 0;
                    }
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
                rxResume();
                return;
            }
            rmt_del_channel(_rmtRx);
            _rmtRx = nullptr;
        }
        heap_caps_free(_rmtSymbols);
        _rmtSymbols = nullptr;
    }
    _isrFallback = true;
    irrecv.enableIRIn(true);
}

void IrRead::rxDisable() {
    setIrRxActive(false);
    if (_rmtRx) {
        rmt_disable(_rmtRx);
        rmt_del_channel(_rmtRx);
        _rmtRx = nullptr;
    }
    if (_rmtSymbols) {
        heap_caps_free(_rmtSymbols);
        _rmtSymbols = nullptr;
    }
    _rmtDone = false;
    _rmtArmed = false;
    _rmtCount = 0;
    if (_isrFallback) {
        _isrFallback = false;
        irrecv.disableIRIn();
    }
}

void IrRead::rxResume() {
    if (_rmtRx && _rmtSymbols) {
        if (_rmtArmed) return;
        _rmtDone = false;
        _rmtCount = 0;
        rmt_receive_config_t rcfg = {};
        rcfg.signal_range_min_ns = kRmtGlitchMinNs;
        rcfg.signal_range_max_ns = kRmtFrameGapNs;
        if (rmt_receive(_rmtRx, _rmtSymbols, kRmtRxCapacity * sizeof(rmt_symbol_word_t), &rcfg) == ESP_OK) {
            _rmtArmed = true;
        }
        return;
    }
    irrecv.resume();
}

bool IrRead::rxDecode() {
    if (!_rmtRx || !_rmtSymbols) {
        if (!irrecv.decode(&results)) return false;
        if (results.decode_type == decode_type_t::UNKNOWN && results.rawlen < 12) {
            irrecv.resume();
            return false;
        }
        return true;
    }
    if (!_rmtDone) return false;
    size_t count = _rmtCount;
    _rmtDone = false;
    if (count > kRmtRxCapacity) count = kRmtRxCapacity;

    std::vector<IrRun> runs;
    runs.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        const uint32_t durs[2] = {_rmtSymbols[i].duration0, _rmtSymbols[i].duration1};
        const bool lvls[2] = {bool(_rmtSymbols[i].level0), bool(_rmtSymbols[i].level1)};
        for (unsigned h = 0; h < 2; ++h) {
            if (!durs[h]) continue;
            if (!runs.empty() && runs.back().level == lvls[h]) {
                runs.back().durationUs += durs[h];
            } else {
                runs.push_back({lvls[h], durs[h]});
            }
        }
    }

    stripLowGlitches(runs);

    size_t bestStart = 0;
    size_t bestLen = 0;
    size_t pos = 0;
    while (pos < runs.size()) {
        while (pos < runs.size() && runs[pos].level) ++pos;
        if (pos >= runs.size()) break;
        size_t segStart = pos;
        size_t segEnd = pos;
        while (pos < runs.size()) {
            if (runs[pos].level && runs[pos].durationUs >= kFrameSplitGapUs) {
                ++pos;
                break;
            }
            if (!runs[pos].level) segEnd = pos + 1;
            ++pos;
        }
        size_t len = (segEnd > segStart) ? (segEnd - segStart) : 0;
        if (len > bestLen) {
            bestStart = segStart;
            bestLen = len;
        }
    }

    if (bestLen < 11) {
        rxResume();
        return false;
    }

    std::vector<uint16_t> rawUs;
    rawUs.reserve(bestLen);
    for (size_t i = bestStart; i < bestStart + bestLen; ++i) {
        uint32_t d = runs[i].durationUs;
        rawUs.push_back(d > UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(d));
    }
    while (rawUs.size() > 20 && rawUs[0] < 360 && rawUs[1] >= 3000) {
        rawUs.erase(rawUs.begin(), rawUs.begin() + 2);
    }

    const bool overflow = (bestStart + bestLen >= runs.size()) && (count >= kRmtRxCapacity);
    bool decoded = irrecv.decodeFromBuffer(
        &results,
        rawUs.data(),
        static_cast<uint16_t>(rawUs.size()),
        overflow
    );
    if ((!decoded || results.decode_type == decode_type_t::UNKNOWN) &&
        tryDecodePulseDistanceByPeriod(rawUs, &results)) {
        decoded = true;
    } else if (!decoded) {
        rxResume();
        return false;
    } else if (results.decode_type == decode_type_t::UNKNOWN && !isPlausibleRawFrame(rawUs)) {
        rxResume();
        return false;
    }
    if (results.decode_type == decode_type_t::UNKNOWN && results.rawlen < 12) {
        rxResume();
        return false;
    }
    return true;
}
#else
void IrRead::rxEnable() { irrecv.enableIRIn(true); }
void IrRead::rxDisable() { irrecv.disableIRIn(); }
void IrRead::rxResume() { irrecv.resume(); }
bool IrRead::rxDecode() { return irrecv.decode(&results); }
#endif

static uint32_t necCommandWithInverse(uint32_t command) {
    return (command & 0xFF) | (((~command) & 0xFF) << 8);
}

static String getParsedProtocolName(const decode_results &r) {
    switch (r.decode_type) {
        case decode_type_t::RC5: return (r.command > 0x3F) ? "RC5X" : "RC5";
        case decode_type_t::RC6: return "RC6";
        case decode_type_t::SAMSUNG: return "Samsung32";
        case decode_type_t::SONY:
            if (r.address > 0xFF) return "SIRC20";
            if (r.address > 0x1F) return "SIRC15";
            return "SIRC";
        case decode_type_t::NEC:
            return (r.address > 0xFF) ? "NECext" : "NEC";
        case decode_type_t::UNKNOWN: return "";
        default: return typeToString(r.decode_type, r.repeat);
    }
}

void IrRead::setup() {
#if !defined(BRUCE_M5STICK_S3)
    irrecv.enableIRIn();
#endif

#ifdef USE_BOOST
    hal_pmic_enable_otg();
#endif
    const std::vector<std::pair<String, int>> pins = IR_RX_PINS;
    int count = 0;
    for (auto pin : pins) {
        if (pin.second == bruceConfigPins.irRx) count++;
    }
    if (count == 0) gsetIrRxPin(true);

#if defined(BRUCE_M5STICK_S3)
    rxEnable();
#else
    setup_ir_pin(bruceConfigPins.irRx, INPUT);
#endif
    if (headless) return;
    returnToMenu = true;
    std::vector<Option> quickRemoteOptions = {
        {"TV",
         [&]() {
             quickButtons = quickButtonsTV;
             begin();
             return loop();
         }                     },
        {"AC",
         [&]() {
             quickButtons = quickButtonsAC;
             begin();
             return loop();
         }                     },
        {"FAN",
         [&]() {
             quickButtons = quickButtonsFAN;
             begin();
             return loop();
         }                     },
        {"SOUND",
         [&]() {
             quickButtons = quickButtonsSOUND;
             begin();
             return loop();
         }                     },
        {"LED STRIP", [&]() {
             quickButtons = quickButtonsLED;
             begin();
             return loop();
         }},
    };
    options = {
        {"Custom Read",
         [&]() {
             begin();
             return loop();
         }                            },
        {"Quick Remote Setup  ",
         [&]() {
             quickloop = true;
             loopOptions(quickRemoteOptions);
         }                            },
        {"Menu",                 yield},
    };
    loopOptions(options);
    rxDisable();
}

void IrRead::loop() {
    returnToMenu = false;
    while (1) {
        if (returnToMenu) break;
        if (check(EscPress)) {
            returnToMenu = true;
            button_pos = 0;
            quickloop = false;
#ifdef USE_BOOST
            hal_pmic_disable_otg();
#endif
            break;
        }

        if (_emulate_mode) {
            if (check(SelPress)) emulate_signal();
            if (check(NextPress)) {
                _emulate_mode = false;
                discard_signal();
            }
            if (check(PrevPress)) {
                _emulate_mode = false;
                save_signal();
            }
        } else {
            if (check(NextPress)) {
                if (quickloop && !_read_signal) {
                    button_pos++;
                    if (button_pos < quickButtons.size()) begin();
                } else {
                    save_signal();
                }
            }
            if (quickloop && button_pos == quickButtons.size()) save_device();
            if (check(SelPress)) {
                if (_read_signal) emulate_signal();
                else save_device();
            }
            if (check(PrevPress)) discard_signal();
            read_signal();
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void IrRead::begin() {
    _read_signal = false;

    display_banner();
    if (quickloop) {
        padprintln("Waiting for signal of button: " + String(quickButtons[button_pos]));
        padprintln("Button " + String(button_pos + 1) + " of " + String(quickButtons.size()));
    } else {
        padprintln("Waiting for signal...");
    }

    tft.println("");
    display_btn_options();

    delay(300);
    rxResume();
}

void IrRead::cls() {
    drawMainBorder();
    tft.setCursor(BORDER_PAD_X, BORDER_PAD_Y);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
}

void IrRead::display_banner() {
    cls();
    tft.setTextSize(FM);
    padprintln("IR Read");

    tft.setTextSize(FP);
    padprintln("--------------");
    padprintln("Signals captured: " + String(signals_read));
    tft.println("");
}

void IrRead::display_btn_options() {
    tft.println("");
    tft.println("");
    if (_emulate_mode) {
        padprintln("Press [OK]   to send again");
        padprintln("Press [NEXT] for new signal");
        padprintln("Press [PREV] to save signal");
    } else if (_read_signal) {
        padprintln("Press [OK]   to emulate signal");
        padprintln("Press [NEXT] to save signal");
        padprintln("Press [PREV] to discard");
    } else {
        if (quickloop) padprintln("Press [NEXT] to skip button");
        if (signals_read > 0) { padprintln("Press [OK]   to save device"); }
    }
    padprintln("Press [ESC]  to exit");
}

void IrRead::read_signal() {
    if (_read_signal || !rxDecode()) return;

    _read_signal = true;

    raw = (results.decode_type == decode_type_t::UNKNOWN) || hasACState(results.decode_type);

    display_banner();

    if (!raw) {
        String proto = getParsedProtocolName(results);
        padprintln("Protocol: " + (proto.length() ? proto : "UNKNOWN"));
        padprintln("Bits: " + String(results.bits));
    }

    padprint("RAW Data Captured:");
    String raw_signal = parse_raw_signal();
    _captured_raw_signal = raw_signal;
    tft.println(raw_signal.substring(0, 45) + (raw_signal.length() > 45 ? "..." : ""));

    display_btn_options();
    delay(500);
}

void IrRead::discard_signal() {
    if (!_read_signal) return;
    _emulate_mode = false;
    _captured_raw_signal = "";
    rxResume();
    begin();
}

void IrRead::emulate_signal() {
    IRCode code;
    if (raw) {
        code.type = "raw";
        code.frequency = IR_FREQUENCY;
        code.data = _captured_raw_signal;
    } else {
        code.type = "parsed";
        code.protocol = getParsedProtocolName(results);
        code.address = uint32ToString(results.address);
        code.command = (results.decode_type == decode_type_t::NEC)
            ? uint32ToString(necCommandWithInverse(results.command))
            : uint32ToString(results.command);
        code.bits = results.bits;
        code.data = resultToHexidecimal(&results);
        if (code.protocol == "") {
            code.type = "raw";
            code.frequency = IR_FREQUENCY;
            code.data = _captured_raw_signal;
        }
    }
    sendIRCommand(&code);
    if (code.type == "parsed" &&
        (code.protocol == "RC5" || code.protocol == "RC5X" || code.protocol == "RC6")) {
        delay(35);
        sendIRCommand(&code);
    }
    _emulate_mode = true;
    display_banner();
    tft.setTextSize(FP);
    padprintln("Signal emulated!");
    display_btn_options();
}

void IrRead::save_signal() {
    if (!_read_signal) return;
    if (!quickloop) {
        String btn_name = keyboard("Btn" + String(signals_read), 30, "Btn name:");
        if (btn_name == "\x1B") return;
        append_to_file_str(btn_name);
    } else {
        append_to_file_str(quickButtons[button_pos]);
    }
    signals_read++;
    if (quickloop) button_pos++;
    discard_signal();
    delay(100);
}

String IrRead::parse_state_signal() {
    String r = "";
    uint16_t state_len = (results.bits) / 8;
    for (uint16_t i = 0; i < state_len; i++) {
        r += ((results.state[i] < 0x10) ? "0" : "");
        r += String(results.state[i], HEX) + " ";
    }
    r.toUpperCase();
    return r;
}

String IrRead::parse_raw_signal() {

    rawcode = resultToRawArray(&results);
    raw_data_len = getCorrectedRawLength(&results);

    String signal_code = "";

    for (uint16_t i = 0; i < raw_data_len; i++) { signal_code += String(rawcode[i]) + " "; }

    delete[] rawcode;
    rawcode = nullptr;
    signal_code.trim();

    return signal_code;
}

void IrRead::append_to_file_str(const String &btn_name) {
    strDeviceContent += "name: " + btn_name + "\n";

    if (raw) {
        strDeviceContent += "type: raw\n";
        strDeviceContent += "frequency: " + String(IR_FREQUENCY) + "\n";
        strDeviceContent += "duty_cycle: " + String(DUTY_CYCLE) + "\n";
        strDeviceContent += "data: " + parse_raw_signal() + "\n";
    } else {
        strDeviceContent += "type: parsed\n";
        switch (results.decode_type) {
            case decode_type_t::RC5: {
                if (results.command > 0x3F) strDeviceContent += "protocol: RC5X\n";
                else strDeviceContent += "protocol: RC5\n";
                break;
            }
            case decode_type_t::RC6: {
                strDeviceContent += "protocol: RC6\n";
                break;
            }
            case decode_type_t::SAMSUNG: {
                strDeviceContent += "protocol: Samsung32\n";
                break;
            }
            case decode_type_t::SONY: {
                if (results.address > 0xFF) strDeviceContent += "protocol: SIRC20\n";
                else if (results.address > 0x1F) strDeviceContent += "protocol: SIRC15\n";
                else strDeviceContent += "protocol: SIRC\n";
                break;
            }
            case decode_type_t::NEC: {
                strDeviceContent += (results.address > 0xFF) ? "protocol: NECext\n" : "protocol: NEC\n";
                break;
            }
            case decode_type_t::UNKNOWN: {
                Serial.print("unknown protocol, try raw mode");
                return;
            }
            default: {
                strDeviceContent += "protocol: " + typeToString(results.decode_type, results.repeat) + "\n";
                break;
            }
        }

        strDeviceContent += "address: " + uint32ToString(results.address) + "\n";
        strDeviceContent += "command: " + uint32ToString(
            (results.decode_type == decode_type_t::NEC) ? necCommandWithInverse(results.command) : results.command
        ) + "\n";

        strDeviceContent += "bits: " + String(results.bits) + "\n";
        if (hasACState(results.decode_type)) strDeviceContent += "state: " + parse_state_signal() + "\n";
        else if (results.bits > 32)
            strDeviceContent +=
                "value: " + uint32ToString(results.value) + " " + uint32ToString(results.value >> 32) + "\n";
        else strDeviceContent += "value: " + uint32ToStringInverted(results.value) + "\n";
    }
    strDeviceContent += "#\n";
}

void IrRead::save_device() {
    if (signals_read == 0) return;

    String filename = keyboard("MyDevice", 30, "File name:");
    if (filename == "\x1B") return;

    display_banner();

    FS *fs = nullptr;

    bool sdCardAvailable = setupSdCard();
    bool littleFsAvailable = checkLittleFsSize();

    if (sdCardAvailable && littleFsAvailable) {
        options = {
            {"SD Card",  [&]() { fs = &SD; }      },
            {"LittleFS", [&]() { fs = &LittleFS; }},
        };

        loopOptions(options);
    } else if (sdCardAvailable) {
        fs = &SD;
    } else if (littleFsAvailable) {
        fs = &LittleFS;
    };

    if (fs && write_file(filename, fs)) {
        displaySuccess("File saved to " + String((fs == &SD) ? "SD Card" : "LittleFS") + ".", true);
        signals_read = 0;
        strDeviceContent = "";
        if (quickloop) {
            button_pos = 0;
            quickloop = false;
            returnToMenu = true;
            return;
        }
    } else displayError(fs ? "Error writing file." : "No storage available.", true);

    delay(1000);

    rxResume();
    begin();
}

String IrRead::loop_headless(int max_loops) {
#if defined(BRUCE_M5STICK_S3)
    int ticks = max_loops * 20;
    while (!rxDecode()) {
        if (--ticks <= 0) {
            Serial.println("timeout");
            rxDisable();
            return "";
        }
        delay(50);
    }
#else
    while (!rxDecode()) {
        max_loops -= 1;
        if (max_loops <= 0) {
            Serial.println("timeout");
            rxDisable();
            return "";
        }
        delay(1000);
    }
#endif

    rxDisable();

    if (!raw && results.decode_type == decode_type_t::UNKNOWN) {
        Serial.println("# decoding failed, try raw mode");
        return "";
    }

    if (results.overflow) {
        if (headless) Serial.println("WARN: buffer overflow, data may be truncated");
        else displayWarning("buffer overflow, data may be truncated", true);
    }

    String r = "Filetype: IR signals file\n";
    r += "Version: 1\n";
    r += "#\n";
    r += "#\n";

    strDeviceContent = "";
    append_to_file_str("Unknown");
    r += strDeviceContent;

    return r;
}

bool IrRead::write_file(String filename, FS *fs) {
    if (fs == nullptr) return false;

    if (!(*fs).exists("/BruceIR")) (*fs).mkdir("/BruceIR");

    while ((*fs).exists("/BruceIR/" + filename + ".ir")) {
        int ch = 1;
        int i = 1;

        displayWarning("File \"" + String(filename) + "\" already exists", true);
        display_banner();

        options = {
            {"Append number", [&]() { ch = 1; }},
            {"Overwrite ",    [&]() { ch = 2; }},
            {"Change name",   [&]() { ch = 3; }},
        };

        loopOptions(options);

        switch (ch) {
            case 1:
                filename += "_";
                while ((*fs).exists("/BruceIR/" + filename + String(i) + ".ir")) i++;
                filename += String(i);
                break;
            case 2: (*fs).remove("/BruceIR/" + filename + ".ir"); break;
            case 3:
                filename = keyboard(filename, 30, "File name:");
                if (filename == "\x1B") return false;
                display_banner();
                break;
        }
    }

    File file = (*fs).open("/BruceIR/" + filename + ".ir", FILE_WRITE);

    if (!file) { return false; }

    file.println("Filetype: Bruce IR File");
    file.println("Version: 1");
    file.println("#");
    file.println("# " + filename);
    file.print(strDeviceContent);

    file.close();
    delay(100);
    return true;
}
