#ifndef BRUCE_SERIALDEVICE_H
#define BRUCE_SERIALDEVICE_H

#include <Arduino.h>

class SerialDevice {
public:
    virtual size_t println(const String &s) = 0;
    virtual size_t println(size_t n) = 0;
    virtual size_t println(uint32_t n) = 0;
    virtual size_t println() = 0;
    virtual size_t println(int n, int format = DEC) = 0;
    virtual size_t print(int n, int format = DEC) = 0;
    virtual size_t print(const String &s) = 0;
    virtual void vprintf(const char *fmt, va_list args) = 0;
    virtual int read() = 0;
    virtual size_t write(uint8_t *str, size_t size) = 0;
    void printf(const char *fmt, ...) {
        va_list args;
        va_start(args, fmt);
        vprintf(fmt, args);
        va_end(args);
    }
    virtual void flush() = 0;

    virtual int available() = 0;
    virtual String readStringUntil(char terminator) = 0;
    virtual ~SerialDevice() = default;
};

// Fans output out to two sinks and reads input from whichever one has a command ready.
// Needed while the BLE API is advertising: the console must keep working over USB, so
// pointing serialDevice at the BLE service alone left the USB CLI deaf and mute.
class TeeSerialDevice : public SerialDevice {
public:
    TeeSerialDevice(SerialDevice *primary, SerialDevice *secondary)
        : primary(primary), secondary(secondary) {}

    size_t println(const String &s) override {
        housekeeping();
        return primary->println(s) + secondary->println(s);
    }
    size_t print(const String &s) override { return housekeeping(), primary->print(s) + secondary->print(s); }
    size_t print(const int n, int format) override {
        housekeeping();
        return primary->print(n, format) + secondary->print(n, format);
    }
    size_t println() override {
        housekeeping();
        return primary->println() + secondary->println();
    }
    size_t println(size_t n) override {
        housekeeping();
        return primary->println(n) + secondary->println(n);
    }
    size_t println(const uint32_t n) override {
        housekeeping();
        return primary->println(n) + secondary->println(n);
    }
    size_t println(const int n, int format) override {
        housekeeping();
        return primary->println(n, format) + secondary->println(n, format);
    }
    void vprintf(const char *fmt, va_list args) override {
        housekeeping();
        va_list copy;
        va_copy(copy, args);
        primary->vprintf(fmt, args);
        va_end(copy);
        secondary->vprintf(fmt, copy);
        va_end(copy);
    }
    size_t write(uint8_t *str, size_t size) override {
        housekeeping();
        return primary->write(str, size) + secondary->write(str, size);
    }
    void flush() override {
        primary->flush();
        secondary->flush();
    }

    int available() override { return secondary->available() > 0 ? secondary->available() : primary->available(); }
    int read() override { return active()->read(); }
    String readStringUntil(char terminator) override { return active()->readStringUntil(terminator); }

private:
    SerialDevice *primary;
    SerialDevice *secondary;

    // BLESerialService::available() pumps its own TX tail; call it on every write or the
    // buffered tail only leaves when the CLI task happens to poll for input.
    void housekeeping() { secondary->available(); }
    SerialDevice *active() { return secondary->available() > 0 ? secondary : primary; }
};

#endif // BRUCE_SERIALDEVICE_H
