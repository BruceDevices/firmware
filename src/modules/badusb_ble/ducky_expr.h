#if !defined(LITE_VERSION)
#pragma once
#include <Arduino.h>
#include <map>

// Hooks let the interpreter supply built-in "$_..." variables and function calls.
struct DuckyExprContext {
    std::map<String, uint16_t> *vars = nullptr; // user variables; keys include the '$', e.g. "$FOO"
    void *user = nullptr;                        // passed back to the hooks
    // Read a built-in such as "$_JITTER_MAX". Return false if unknown. Called for names starting "$_".
    bool (*getBuiltin)(void *user, const String &name, uint16_t &out) = nullptr;
    // Write a built-in. Return false if unknown/read-only.
    bool (*setBuiltin)(void *user, const String &name, uint16_t value) = nullptr;
    // Call a user function; `name` has no parentheses, e.g. "CHECK". Return false on failure
    // (set `err` is done by the evaluator when this returns false).
    bool (*callFunction)(void *user, const String &name, uint16_t &out) = nullptr;
};

// Evaluates an expression. Returns true on success. On failure returns false and sets err.
bool duckyEvalExpr(const String &expr, DuckyExprContext &ctx, uint16_t &out, String &err);

// Handles "VAR $X = expr", "VAR $X" (declare as 0) and "$X = expr".
// Returns 0 if the line is not an assignment/declaration (err untouched), 1 on success, -1 on error.
int duckyTryAssign(const String &line, DuckyExprContext &ctx, String &err);
#endif
