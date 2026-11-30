#include "mcp_feature_runtime.h"
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
#include "interpreter.h"
#include "helpers_js.h"
#include <atomic>
extern "C" {
#include "mqjs_stdlib.h"
}
namespace {
constexpr size_t kHeapReserve = 49152;
constexpr size_t kMinArena = 32768;
constexpr size_t kInternalCap = 65536;
constexpr size_t kPsramCap = 131072;
constexpr size_t kMaxInput = 8192;
constexpr size_t kMaxOutput = 8192;
std::atomic_flag active = ATOMIC_FLAG_INIT;
struct Guard { ~Guard() { active.clear(); } };
struct Deadline { uint32_t start; uint32_t duration; bool expired; };
int interrupt(JSContext *, void *opaque) {
    auto *d = static_cast<Deadline *>(opaque);
    if (static_cast<uint32_t>(millis() - d->start) >= d->duration) d->expired = true;
    return d->expired;
}
void discardLog(void *, const void *, size_t) {}
}
bool evaluateMcpFeature(const String &body, const String &argsJson,
                        String &resultJson, String &error, uint32_t timeoutMs, const String &scriptPath) {
    resultJson = "";
    error = "";
    if (active.test_and_set()) { error = "feature_runtime_busy"; return false; }
    Guard guard;
    if (interpreterTaskHandler != nullptr) { error = "interpreter_busy"; return false; }
    if (!timeoutMs || timeoutMs > 10000 || body.length() > kMaxInput ||
        argsJson.length() > kMaxInput) { error = "feature_limits_exceeded"; return false; }
    if (!scriptPath.startsWith("/") || scriptPath.length()>255 || scriptPath.indexOf("..")>=0 || scriptPath.indexOf('\\')>=0) { error="invalid_compiled_script_path"; return false; }
    // Pass arguments as data, never splice caller JSON into executable source.
    String source;
    if (!source.reserve(body.length() + 128)) { error = "feature_out_of_memory"; return false; }
    source = "JSON.stringify((function(args){\"use strict\";\n";
    source += body;
    source += "\n})(JSON.parse(__mcpArgs)))";
    const bool psram = psramFound();
    const size_t largest = psram ? ESP.getMaxAllocPsram() : ESP.getMaxAllocHeap();
    const size_t freeHeap = ESP.getFreeHeap();
    if (freeHeap <= kHeapReserve + kMinArena) { error = "feature_out_of_memory"; return false; }
    size_t arenaSize = psram ? kPsramCap : kInternalCap;
    if (largest <= kMinArena + 8192) { error = "feature_out_of_memory"; return false; }
    if (arenaSize > largest - 8192) arenaSize = largest - 8192;
    if (!psram && arenaSize > freeHeap - kHeapReserve) arenaSize = freeHeap - kHeapReserve;
    void *arena = psram ? ps_malloc(arenaSize) : malloc(arenaSize);
    if (!arena) { error = "feature_out_of_memory"; return false; }
    JSContext *ctx = JS_NewContext(arena, arenaSize, &js_stdlib);
    if (!ctx) { free(arena); error = "feature_context_failed"; return false; }
    Deadline deadline{millis(), timeoutMs, false};
    JS_SetContextOpaque(ctx, &deadline);
    JS_SetInterruptHandler(ctx, interrupt);
    JS_SetLogFunc(ctx, discardLog);
    JSValue global = JS_GetGlobalObject(ctx);
    bool setupOk = true;
    auto set = [&](const char *name, JSValue value) {
        if (JS_IsException(value) || JS_IsException(JS_SetPropertyStr(ctx, global, name, value))) setupOk = false;
    };
    set("__mcpArgs", JS_NewString(ctx, argsJson.c_str()));
    set("__dirpath", JS_NewString(ctx, scriptPath.substring(0, scriptPath.lastIndexOf('/')).c_str()));
    set("__filepath", JS_NewString(ctx, scriptPath.c_str()));
    set("BRUCE_VERSION", JS_NewString(ctx, BRUCE_VERSION));
    set("BRUCE_PRICOLOR", JS_NewInt32(ctx, bruceConfig.priColor));
    set("BRUCE_SECCOLOR", JS_NewInt32(ctx, bruceConfig.secColor));
    set("BRUCE_BGCOLOR", JS_NewInt32(ctx, bruceConfig.bgColor));
    JSValue value = setupOk ? JS_Eval(ctx, source.c_str(), source.length(), "mcp_feature", 0) : JS_EXCEPTION;
    bool ok = false;
    if (!JS_IsException(value) && !interrupt(ctx, &deadline)) {
        JSCStringBuf buf;
        size_t len = 0;
        const char *text = JS_ToCStringLen(ctx, &len, value, &buf);
        if (text && len <= kMaxOutput && !(len == 9 && memcmp(text, "undefined", 9) == 0)) {
            if (resultJson.reserve(len + 1)) { resultJson.concat(text, len); ok = resultJson.length() == len; }
        }
    }
    if (!ok) { resultJson = ""; error = deadline.expired ? "feature_timeout" : "feature_evaluation_failed"; }
    JS_FreeContext(ctx);
    free(arena);
    return ok;
}
#else
bool evaluateMcpFeature(const String &, const String &, String &resultJson,
                        String &error, uint32_t, const String &) {
    resultJson = ""; error = "interpreter_unsupported"; return false;
}
#endif
