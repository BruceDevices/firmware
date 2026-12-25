#include "encoder.h"

#include "globals.h"

#include "core/powerSave.h"
// RotaryEncoder isn't in every board's lib_deps -- only boards that set
// HAS_ENCODER pull it in, so PlatformIO's LDF doesn't need to find it for
// everyone else.
#if defined(HAS_ENCODER) && defined(BRUCE_ROTARY_POLLING)
#include "rotary_poll_decoder.h"
#include <atomic>

namespace {
constexpr uint32_t SAMPLE_INTERVAL_MS = 4;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 200;
RotaryPollDecoder decoder;
std::atomic<int32_t> sampledPosition{0};
TaskHandle_t encoderTask = nullptr;
int8_t pinA = -1;
int8_t pinB = -1;

uint8_t readAB() {
    return (uint8_t(digitalRead(pinA) != LOW) << 1) | uint8_t(digitalRead(pinB) != LOW);
}

void sampleEncoder() {
    sampledPosition.store(decoder.sample(readAB()), std::memory_order_relaxed);
}

void encoderPollTask(void *) {
    const TickType_t ticks = pdMS_TO_TICKS(SAMPLE_INTERVAL_MS);
    TickType_t lastWake = xTaskGetTickCount();
    while (true) {
        sampleEncoder();
        vTaskDelayUntil(&lastWake, ticks ? ticks : 1);
    }
}
} // namespace

void hal_encoder_init(const DeviceEncoder &cfg, EncoderLatchMode mode) {
    if (cfg.pin_sel >= 0) pinMode(cfg.pin_sel, cfg.pullup ? INPUT_PULLUP : INPUT);
    if (cfg.pin_esc >= 0) pinMode(cfg.pin_esc, cfg.pullup ? INPUT_PULLUP : INPUT);
    pinA = cfg.pin_a;
    pinB = cfg.pin_b;
    pinMode(pinA, INPUT_PULLUP);
    pinMode(pinB, INPUT_PULLUP);
    decoder.begin(readAB(), mode == EncoderLatchMode::TWO03 ? 2 : 4);
    sampledPosition.store(0, std::memory_order_relaxed);
    // Keep sampling independent of rendering and button handling.
    Serial.println("Rotary V3: latch-aligned detents, 4 ms sampling");
    if (xTaskCreate(encoderPollTask, "EncoderPoll", 2048, nullptr, 3, &encoderTask) != pdPASS) {
        encoderTask = nullptr;
        Serial.println("EncoderPoll task unavailable; sampling in InputHandler");
    }
}

void hal_encoder_poll(const DeviceEncoder &cfg) {
    static uint32_t lastButtonMs = 0;
    static uint32_t lastTurnMs = 0;
    static int32_t lastPos = 0;

    // Fallback if the dedicated sampling task could not be allocated.
    if (!encoderTask) sampleEncoder();
    const int32_t pos = sampledPosition.load(std::memory_order_relaxed);
    const int32_t delta = pos - lastPos;
    lastPos = pos;
    const uint32_t now = millis();
    if (delta) lastTurnMs = now;

    const bool readButtons = now - lastButtonMs > BUTTON_DEBOUNCE_MS || LongPress;
    const bool sel = readButtons && cfg.pin_sel >= 0 && digitalRead(cfg.pin_sel) == LOW;
    const bool esc = readButtons && cfg.pin_esc >= 0 && digitalRead(cfg.pin_esc) == LOW;

    inputLock();
    if ((delta || sel || esc) && wakeUpScreen()) {
        // Waking the display should not also move/select a menu item.
        RotaryNetSteps = 0;
        rotaryClearPublished();
        inputUnlock();
        return;
    }
    if (delta) {
        RotaryNetSteps += delta;
#ifdef HAS_ENCODER_LED
        EncoderLedChange = delta > 0 ? -1 : 1;
#endif
    }
    rotaryPublishPending();
    if (sel && now - lastTurnMs > BUTTON_DEBOUNCE_MS) {
        SelPress = true;
        AnyKeyPress = true;
        lastButtonMs = now;
    }
    if (esc) {
        EscPress = true;
        AnyKeyPress = true;
        lastButtonMs = now;
    }
    inputUnlock();
}

#elif defined(HAS_ENCODER)
#include <RotaryEncoder.h>

static RotaryEncoder *halEncoder = nullptr;

static IRAM_ATTR void halEncoderTick() { halEncoder->tick(); }

static RotaryEncoder::LatchMode toLibMode(EncoderLatchMode mode) {
    switch (mode) {
        case EncoderLatchMode::FOUR3: return RotaryEncoder::LatchMode::FOUR3;
        case EncoderLatchMode::FOUR0: return RotaryEncoder::LatchMode::FOUR0;
        default: return RotaryEncoder::LatchMode::TWO03;
    }
}

void hal_encoder_init(const DeviceEncoder &cfg, EncoderLatchMode mode) {
    if (cfg.pin_sel >= 0) {
        if (cfg.pullup) pinMode(cfg.pin_sel, INPUT_PULLUP);
        else pinMode(cfg.pin_sel, INPUT);
    }
    if (cfg.pin_esc >= 0) {
        if (cfg.pullup) pinMode(cfg.pin_esc, INPUT_PULLUP);
        else pinMode(cfg.pin_esc, INPUT);
    }

    halEncoder = new RotaryEncoder(cfg.pin_a, cfg.pin_b, toLibMode(mode));
    attachInterrupt(digitalPinToInterrupt(cfg.pin_a), halEncoderTick, CHANGE);
    attachInterrupt(digitalPinToInterrupt(cfg.pin_b), halEncoderTick, CHANGE);
}

void hal_encoder_poll(const DeviceEncoder &cfg) {
    static unsigned long tm = 0;
    static unsigned long tm2 = 0; // delay between an encoder step and Select (avoid missclick)
    static unsigned long lastMoveMs = 0;
    static int posDifference = 0;
    static long lastPos = 0;

    long newPos = halEncoder->getPosition();
    if (newPos != lastPos) {
        posDifference += (newPos - lastPos);
        // Independent running total for consumers that apply the whole
        // backlog in one pass (see drainRotarySteps() in globals.h). Never
        // cleared by the stale-drop below -- it's drained exactly.
        RotaryNetSteps += (newPos - lastPos);
        lastPos = newPos;
        lastMoveMs = millis();
    } else if (posDifference != 0 && millis() - lastMoveMs > 30) {
        // Drop any stale queued steps once the encoder has stopped moving.
        posDifference = 0;
    }

    if (millis() - tm < 200 && !LongPress) return;

    bool sel = cfg.pin_sel >= 0 && digitalRead(cfg.pin_sel) == LOW;
    bool esc = cfg.pin_esc >= 0 && digitalRead(cfg.pin_esc) == LOW;

    if (posDifference != 0 || sel || esc) {
        if (!wakeUpScreen()) AnyKeyPress = true;
        else return;
    }
    if (posDifference > 0) {
        PrevPress = true;
        posDifference--;
#ifdef HAS_ENCODER_LED
        EncoderLedChange = -1;
#endif
        tm2 = millis();
    }
    if (posDifference < 0) {
        NextPress = true;
        posDifference++;
#ifdef HAS_ENCODER_LED
        EncoderLedChange = 1;
#endif
        tm2 = millis();
    }

    if (sel && millis() - tm2 > 200) {
        posDifference = 0;
        SelPress = true;
        tm = millis();
    }
    if (esc) {
        EscPress = true;
        tm = millis();
    }
}
#else
void hal_encoder_init(const DeviceEncoder &cfg, EncoderLatchMode mode) {
    (void)cfg;
    (void)mode;
}
void hal_encoder_poll(const DeviceEncoder &cfg) { (void)cfg; }
#endif
