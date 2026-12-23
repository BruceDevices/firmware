#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
#include "spi_js.h"

#include "core/bus_HAL.h"

// Bus leased by spi.begin() and used by every other native_spi_* call.
// The underlying SPIClass comes from acquireSPIBus() (display bus wins,
// otherwise the shared auxiliary bus), so no teardown of the bus itself.
static SPIClass *jsSpiBus = nullptr;
static int8_t jsSpiCs = -1;
static uint32_t jsSpiFreq = 1000000;
static uint8_t jsSpiMode = 0;

void spi_js_release() {
    jsSpiBus = nullptr;
    jsSpiCs = -1;
}

#define SPI_REQUIRE_READY(ctx)                                                                     \
    do {                                                                                           \
        if (jsSpiBus == nullptr)                                                                   \
            return JS_ThrowInternalError(ctx, "spi not initialized: call spi.begin(...) first"); \
    } while (0)

// Copies a JS string/Uint8Array argument into a byte vector. Returns false
// (and throws) on unsupported types.
static bool spiArgBytes(JSContext *ctx, JSValue arg, std::vector<uint8_t> &out, const char *what) {
    if (JS_IsString(ctx, arg)) {
        JSCStringBuf sb;
        size_t len = 0;
        const char *s = JS_ToCStringLen(ctx, &len, arg, &sb);
        if (!s) {
            JS_ThrowTypeError(ctx, "%s: invalid string argument", what);
            return false;
        }
        out.assign((const uint8_t *)s, (const uint8_t *)s + len);
        return true;
    }
    if (JS_IsTypedArray(ctx, arg)) {
        size_t len = 0;
        const char *b = JS_GetTypedArrayBuffer(ctx, &len, arg);
        if (!b) {
            JS_ThrowTypeError(ctx, "%s: invalid typed array argument", what);
            return false;
        }
        out.assign((const uint8_t *)b, (const uint8_t *)b + len);
        return true;
    }
    JS_ThrowTypeError(ctx, "%s: arg must be Uint8Array or string", what);
    return false;
}

JSValue native_spi_begin(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    if (argc < 5 || !JS_IsNumber(ctx, argv[0]) || !JS_IsNumber(ctx, argv[1]) || !JS_IsNumber(ctx, argv[2]) ||
        !JS_IsNumber(ctx, argv[3]) || !JS_IsNumber(ctx, argv[4])) {
        return JS_ThrowTypeError(ctx, "spi.begin(sck, miso, mosi, cs, hz[, mode]) is required");
    }
    int sck = 0, miso = 0, mosi = 0, cs = 0, mode = 0;
    uint32_t hz = 0;
    JS_ToInt32(ctx, &sck, argv[0]);
    JS_ToInt32(ctx, &miso, argv[1]);
    JS_ToInt32(ctx, &mosi, argv[2]);
    JS_ToInt32(ctx, &cs, argv[3]);
    JS_ToUint32(ctx, &hz, argv[4]);
    if (argc > 5 && JS_IsNumber(ctx, argv[5])) JS_ToInt32(ctx, &mode, argv[5]);
    if (sck < 0 || miso < 0 || mosi < 0 || cs < 0 || sck > 48 || miso > 48 || mosi > 48 || cs > 48)
        return JS_ThrowRangeError(ctx, "spi.begin: pins must be 0..48");
    if (hz < 1000 || hz > 40000000) return JS_ThrowRangeError(ctx, "spi.begin: hz must be 1k..40MHz");
    if (mode < 0 || mode > 3) return JS_ThrowRangeError(ctx, "spi.begin: mode must be 0..3");

    spi_js_release();
    SPIClass *bus = acquireSPIBus((gpio_num_t)sck, (gpio_num_t)miso, (gpio_num_t)mosi);
    if (bus == nullptr) {
        return JS_ThrowInternalError(ctx, "spi.begin: no hardware SPI bus for those pins");
    }
    jsSpiBus = bus;
    jsSpiCs = (int8_t)cs;
    jsSpiFreq = hz;
    jsSpiMode = (uint8_t)mode;
    pinMode(jsSpiCs, OUTPUT);
    digitalWrite(jsSpiCs, HIGH);
    return JS_NewBool(true);
}

JSValue native_spi_transfer(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    SPI_REQUIRE_READY(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "spi.transfer: arg0 must be Uint8Array or string");
    std::vector<uint8_t> tx;
    if (!spiArgBytes(ctx, argv[0], tx, "spi.transfer")) return JS_NULL;
    std::vector<uint8_t> rx(tx.size());
    jsSpiBus->beginTransaction(SPISettings(jsSpiFreq, MSBFIRST, jsSpiMode));
    digitalWrite(jsSpiCs, LOW);
    for (size_t i = 0; i < tx.size(); i++) rx[i] = jsSpiBus->transfer(tx[i]);
    digitalWrite(jsSpiCs, HIGH);
    jsSpiBus->endTransaction();
    return JS_NewUint8ArrayCopy(ctx, rx.empty() ? (const uint8_t *)"" : rx.data(), rx.size());
}

JSValue native_spi_write(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    SPI_REQUIRE_READY(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "spi.write: arg0 must be Uint8Array or string");
    std::vector<uint8_t> tx;
    if (!spiArgBytes(ctx, argv[0], tx, "spi.write")) return JS_NULL;
    jsSpiBus->beginTransaction(SPISettings(jsSpiFreq, MSBFIRST, jsSpiMode));
    digitalWrite(jsSpiCs, LOW);
    for (uint8_t b : tx) jsSpiBus->transfer(b);
    digitalWrite(jsSpiCs, HIGH);
    jsSpiBus->endTransaction();
    return JS_NewBool(true);
}

JSValue native_spi_read(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    SPI_REQUIRE_READY(ctx);
    int len = 0;
    if (argc > 0 && JS_IsNumber(ctx, argv[0])) JS_ToInt32(ctx, &len, argv[0]);
    if (len < 0) len = 0;
    if (len > 512) len = 512;
    std::vector<uint8_t> rx(len);
    jsSpiBus->beginTransaction(SPISettings(jsSpiFreq, MSBFIRST, jsSpiMode));
    digitalWrite(jsSpiCs, LOW);
    for (int i = 0; i < len; i++) rx[i] = jsSpiBus->transfer(0);
    digitalWrite(jsSpiCs, HIGH);
    jsSpiBus->endTransaction();
    return JS_NewUint8ArrayCopy(ctx, rx.empty() ? (const uint8_t *)"" : rx.data(), rx.size());
}

JSValue native_spi_end(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    spi_js_release();
    return JS_UNDEFINED;
}

#endif
