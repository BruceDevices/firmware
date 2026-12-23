#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
#ifndef __SPI_JS_H__
#define __SPI_JS_H__

#include "helpers_js.h"

extern "C" {
JSValue native_spi_begin(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_spi_transfer(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_spi_write(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_spi_read(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_spi_end(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);

// Drops the SPI handle/CS state when the interpreter finishes a script.
// C linkage like the natives: interpreter.cpp first sees this header through mqjs_stdlib.h,
// which it includes inside extern "C".
void spi_js_release();
}

#endif
#endif
