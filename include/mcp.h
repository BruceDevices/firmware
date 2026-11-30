#ifndef BRUCE_MCP_H
#define BRUCE_MCP_H

#include <Arduino.h>
#include "SerialDevice.h"

// ---------------------------------------------------------------------------
// Bruce MCP — Model Context Protocol (JSON-RPC 2.0) endpoint.
//
// Lets AI agents (Hermes, Claude, Codex, ...) drive every Bruce tool over:
//   * USB serial  : newline-delimited JSON-RPC lines on the serial console
//   * BLE NUS     : same line protocol over the Nordic UART Service
//   * HTTP        : POST /mcp on the WebUI (auth required, like /cm)
//
// Tools map 1:1 to the serial CLI (see src/core/serial_commands/), so the
// full Bruce toolset is available to agents. `bruce_exec` gives raw access
// to any CLI command; `bruce_help` / `bruce_options` give on-device
// introspection.
// ---------------------------------------------------------------------------

// SerialDevice that buffers output instead of sending it anywhere.
// Used to capture CLI output for HTTP /mcp calls (serial + BLE already
// deliver output on their own channel).
class McpCaptureSerialDevice : public SerialDevice {
public:
    String out;

    size_t println(const String &s) override { out += s; out += '\n'; return s.length(); }
    size_t println(size_t n) override { return println(String(n)); }
    size_t println(uint32_t n) override { return println(String(n)); }
    size_t println() override { out += '\n'; return 1; }
    size_t println(int n, int format = DEC) override { return println(String(n, format)); }
    size_t print(int n, int format = DEC) override { return print(String(n, format)); }
    size_t print(const String &s) override { out += s; return s.length(); }
    void vprintf(const char *fmt, va_list args) override {
        char buf[512];
        vsnprintf(buf, sizeof(buf), fmt, args);
        out += buf;
    }
    int read() override { return -1; }
    size_t write(uint8_t *str, size_t size) override { out += String((const char *)str, size); return size; }
    void flush() override {}
    int available() override { return 0; }
    String readStringUntil(char) override { return String(); }
};

class Mcp {
public:
    // Lazily creates the capture device (called from handle/capture).
    static McpCaptureSerialDevice *captureDevice();

    // Handle one JSON-RPC 2.0 request. Returns the response JSON object as a
    // string, or "" for notifications (no response per JSON-RPC spec).
    // direct=true runs CLI commands synchronously on the caller (used by the
    // serial/BLE line path, which IS the CLI task); direct=false uses the
    // command queue (used by the HTTP /mcp path).
    static String handle(const String &request, bool direct = false);

    // Run a CLI command with output captured; returns captured text.
    // Safe to call from the AsyncTCP/HTTP context (same core as the CLI task).
    static String capture(const String &command, uint32_t timeoutMs = 15000);

    // Fire an agent-facing event (credential captured, scan done, cmd ok/fail...).
    // Stored in a ring buffer (drain via bruce_events tool) and, when a live
    // serial/BLE transport is active, pushed as an MCP logging notification.
    static void event(const String &kind, const String &detail);
    static String drainEvents();
};

#endif // BRUCE_MCP_H
