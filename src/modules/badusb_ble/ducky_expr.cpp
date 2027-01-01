#if !defined(LITE_VERSION)
#include "ducky_expr.h"

// Recursive-descent / precedence-climbing evaluator for DuckyScript 3.0 integer expressions.
// All values are unsigned 16-bit. Errors are reported through err, never via exceptions.

static const int DUCKY_EXPR_MAX_DEPTH = 16;

struct DuckyExprParser {
    const char *p;
    DuckyExprContext *ctx;
    String *err;
    int depth;
};

// Operators, two-character ones first so that "<=" is never read as "<" and "||" never as "|".
struct DuckyExprOpDef {
    const char *text;
    uint8_t prec;
};

static const DuckyExprOpDef DUCKY_EXPR_OPS[] = {
    {"||", 1}, {"&&", 2}, {"==", 5}, {"!=", 5}, {"<=", 6}, {">=", 6}, {"<<", 7}, {">>", 7},
    {"|", 3},  {"&", 4},  {"<", 6},  {">", 6},  {"+", 8},  {"-", 8},  {"*", 9},  {"/", 9},
    {"%", 9},  {"^", 10},
};

static bool duckyExprFail(String &err, const char *msg) {
    err = msg;
    return false;
}

static bool duckyExprIsDigit(char c) {
    return c >= '0' && c <= '9';
}

static bool duckyExprIsAlpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool duckyExprIsIdentChar(char c) {
    return duckyExprIsAlpha(c) || duckyExprIsDigit(c);
}

static int duckyExprHexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void duckyExprSkipWs(DuckyExprParser &ps) {
    while (*ps.p == ' ' || *ps.p == '\t') ps.p++;
}

static const DuckyExprOpDef *duckyExprFindOp(const char *p) {
    const int count = (int)(sizeof(DUCKY_EXPR_OPS) / sizeof(DUCKY_EXPR_OPS[0]));
    for (int i = 0; i < count; i++) {
        const char *t = DUCKY_EXPR_OPS[i].text;
        if (p[0] == t[0] && (t[1] == '\0' || p[1] == t[1])) return &DUCKY_EXPR_OPS[i];
    }
    return nullptr;
}

static bool duckyExprApply(DuckyExprParser &ps, const char *t, uint16_t a, uint16_t b, uint16_t &out) {
    const char c0 = t[0];
    const char c1 = t[1];
    if (c0 == '|' && c1 == '|') {
        out = (a || b) ? 1 : 0;
    } else if (c0 == '&' && c1 == '&') {
        out = (a && b) ? 1 : 0;
    } else if (c0 == '|') {
        out = a | b;
    } else if (c0 == '&') {
        out = a & b;
    } else if (c0 == '=') {
        out = (a == b) ? 1 : 0;
    } else if (c0 == '!') {
        out = (a != b) ? 1 : 0;
    } else if (c0 == '<' && c1 == '=') {
        out = (a <= b) ? 1 : 0;
    } else if (c0 == '>' && c1 == '=') {
        out = (a >= b) ? 1 : 0;
    } else if (c0 == '<' && c1 == '<') {
        out = (b >= 16) ? 0 : (uint16_t)((uint32_t)a << b);
    } else if (c0 == '>' && c1 == '>') {
        out = (b >= 16) ? 0 : (uint16_t)(a >> b);
    } else if (c0 == '<') {
        out = (a < b) ? 1 : 0;
    } else if (c0 == '>') {
        out = (a > b) ? 1 : 0;
    } else if (c0 == '+') {
        out = (uint16_t)(a + b);
    } else if (c0 == '-') {
        out = (uint16_t)(a - b);
    } else if (c0 == '*') {
        out = (uint16_t)((uint32_t)a * b);
    } else if (c0 == '/' || c0 == '%') {
        if (b == 0) return duckyExprFail(*ps.err, "division by zero");
        out = (c0 == '/') ? (uint16_t)(a / b) : (uint16_t)(a % b);
    } else {
        // '^': integer power with 16-bit wrap. The exponent is at most 65535 by type.
        uint16_t result = 1;
        for (uint32_t i = 0; i < b; i++) result = (uint16_t)((uint32_t)result * a);
        out = result;
    }
    return true;
}

static bool duckyExprNumber(DuckyExprParser &ps, uint16_t &val) {
    uint32_t value = 0;
    int digits = 0;
    if (ps.p[0] == '0' && (ps.p[1] == 'x' || ps.p[1] == 'X')) {
        ps.p += 2;
        int d = duckyExprHexValue(*ps.p);
        while (d >= 0) {
            value = value * 16 + (uint32_t)d;
            if (value > 0xFFFF) return duckyExprFail(*ps.err, "bad number");
            digits++;
            ps.p++;
            d = duckyExprHexValue(*ps.p);
        }
    } else {
        while (duckyExprIsDigit(*ps.p)) {
            value = value * 10 + (uint32_t)(*ps.p - '0');
            if (value > 0xFFFF) return duckyExprFail(*ps.err, "bad number");
            digits++;
            ps.p++;
        }
    }
    if (digits == 0 || duckyExprIsIdentChar(*ps.p)) return duckyExprFail(*ps.err, "bad number");
    val = (uint16_t)value;
    return true;
}

static bool duckyExprVariable(DuckyExprParser &ps, uint16_t &val) {
    String name = "$";
    ps.p++; // skip '$'
    while (duckyExprIsIdentChar(*ps.p)) {
        name += *ps.p;
        ps.p++;
    }
    if (name.length() == 1) return duckyExprFail(*ps.err, "syntax error");

    if (name.startsWith("$_")) {
        if (ps.ctx->getBuiltin && ps.ctx->getBuiltin(ps.ctx->user, name, val)) return true;
    } else if (ps.ctx->vars) {
        std::map<String, uint16_t>::const_iterator it = ps.ctx->vars->find(name);
        if (it != ps.ctx->vars->end()) {
            val = it->second;
            return true;
        }
    }
    *ps.err = String("undefined variable ") + name;
    return false;
}

static bool duckyExprIdent(DuckyExprParser &ps, uint16_t &val) {
    String name;
    while (duckyExprIsIdentChar(*ps.p)) {
        name += *ps.p;
        ps.p++;
    }
    duckyExprSkipWs(ps);
    if (*ps.p != '(') {
        if (name == "TRUE") {
            val = 1;
            return true;
        }
        if (name == "FALSE") {
            val = 0;
            return true;
        }
        return duckyExprFail(*ps.err, "syntax error");
    }
    ps.p++;
    duckyExprSkipWs(ps);
    if (*ps.p != ')') return duckyExprFail(*ps.err, "syntax error");
    ps.p++;

    if (ps.ctx->callFunction && ps.ctx->callFunction(ps.ctx->user, name, val)) return true;
    *ps.err = String("unknown function ") + name;
    return false;
}

static bool duckyExprBinary(DuckyExprParser &ps, int minPrec, uint16_t &val);

static bool duckyExprPrimary(DuckyExprParser &ps, uint16_t &val) {
    duckyExprSkipWs(ps);
    const char c = *ps.p;
    if (c == '(') {
        ps.p++;
        if (!duckyExprBinary(ps, 1, val)) return false;
        duckyExprSkipWs(ps);
        if (*ps.p != ')') return duckyExprFail(*ps.err, "syntax error");
        ps.p++;
        return true;
    }
    if (duckyExprIsDigit(c)) return duckyExprNumber(ps, val);
    if (c == '$') return duckyExprVariable(ps, val);
    if (duckyExprIsAlpha(c)) return duckyExprIdent(ps, val);
    // Includes unary '-', '!', '~' which DuckyScript does not support.
    return duckyExprFail(*ps.err, "syntax error");
}

// Parses a primary followed by binary operators whose precedence is at least minPrec.
static bool duckyExprBinary(DuckyExprParser &ps, int minPrec, uint16_t &val) {
    if (ps.depth >= DUCKY_EXPR_MAX_DEPTH) return duckyExprFail(*ps.err, "expression too deep");
    ps.depth++;
    bool ok = duckyExprPrimary(ps, val);
    while (ok) {
        duckyExprSkipWs(ps);
        const DuckyExprOpDef *op = duckyExprFindOp(ps.p);
        if (op == nullptr || op->prec < minPrec) break;
        ps.p += (op->text[1] != '\0') ? 2 : 1;
        // '^' is right-associative; everything else is left-associative.
        const int nextMin = (op->text[0] == '^') ? op->prec : op->prec + 1;
        uint16_t rhs = 0;
        ok = duckyExprBinary(ps, nextMin, rhs) && duckyExprApply(ps, op->text, val, rhs, val);
    }
    ps.depth--;
    return ok;
}

bool duckyEvalExpr(const String &expr, DuckyExprContext &ctx, uint16_t &out, String &err) {
    DuckyExprParser ps;
    ps.p = expr.c_str();
    ps.ctx = &ctx;
    ps.err = &err;
    ps.depth = 0;

    uint16_t value = 0;
    if (!duckyExprBinary(ps, 1, value)) return false;
    duckyExprSkipWs(ps);
    if (*ps.p != '\0') return duckyExprFail(err, "syntax error");
    out = value;
    return true;
}

// Stores a value into a built-in (via hook) or a user variable.
static bool duckyExprStore(DuckyExprContext &ctx, const String &name, uint16_t value, String &err) {
    if (name.startsWith("$_")) {
        if (ctx.setBuiltin && ctx.setBuiltin(ctx.user, name, value)) return true;
        err = String("read-only variable ") + name;
        return false;
    }
    if (ctx.vars == nullptr) return duckyExprFail(err, "no variable storage");
    (*ctx.vars)[name] = value;
    return true;
}

int duckyTryAssign(const String &line, DuckyExprContext &ctx, String &err) {
    String text = line;
    text.trim();
    const char *p = text.c_str();

    bool hasVar = false;
    if (p[0] == 'V' && p[1] == 'A' && p[2] == 'R' && (p[3] == ' ' || p[3] == '\t')) {
        hasVar = true;
        p += 3;
        while (*p == ' ' || *p == '\t') p++;
    }
    if (*p != '$') return 0;

    String name = "$";
    p++;
    while (duckyExprIsIdentChar(*p)) {
        name += *p;
        p++;
    }
    if (name.length() == 1) {
        if (!hasVar) return 0;
        err = "bad variable name";
        return -1;
    }
    while (*p == ' ' || *p == '\t') p++;

    // "=" that is not part of "==" is an assignment.
    if (*p == '=' && p[1] != '=') {
        uint16_t value = 0;
        if (!duckyEvalExpr(String(p + 1), ctx, value, err)) return -1;
        return duckyExprStore(ctx, name, value, err) ? 1 : -1;
    }

    // Bare declaration "VAR $X" sets 0 when the variable does not exist yet.
    if (*p == '\0' && hasVar) {
        if (name.startsWith("$_")) {
            err = String("read-only variable ") + name;
            return -1;
        }
        if (ctx.vars == nullptr) {
            err = "no variable storage";
            return -1;
        }
        if (ctx.vars->find(name) == ctx.vars->end()) (*ctx.vars)[name] = 0;
        return 1;
    }
    return 0;
}
#endif
