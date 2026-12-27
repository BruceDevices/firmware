#ifndef METALIO_SYS_WIRE_H
#define METALIO_SYS_WIRE_H

#include <Wire.h>
#include <cstring>
#include <driver/i2c_master.h>

#include "epdiy/shared_i2c_bus.h"

// Bridges Bruce's TwoWire* system I2C API (PCF8563 RTC, i2c scan, busHAL) onto
// Metalio's ESP-IDF v6 i2c_master shared_i2c_bus (I2C_NUM_1, SDA=GPIO0, SCL=GPIO1,
// 100 kHz synchronous with 10 ms clock-stretching tolerance for BQ27220).
// Never tears down or re-initializes the underlying ESP-IDF bus handle.
class MetalioSysWireAdapter : public TwoWire {
public:
    MetalioSysWireAdapter() : TwoWire(255) {}

    bool end() override { return true; }

    bool setClock(uint32_t freq) override {
        (void)freq;
        return true;
    }

    void beginTransmission(uint8_t address) override {
        _addr = static_cast<uint8_t>(address & 0x7F);
        _txLen = 0;
        _pendingRestart = false;
    }

    size_t write(uint8_t data) override {
        if (_txLen >= sizeof(_txBuf)) return 0;
        _txBuf[_txLen++] = data;
        return 1;
    }

    size_t write(const uint8_t *buf, size_t len) override {
        if (!buf || len == 0) return 0;
        size_t avail = sizeof(_txBuf) - _txLen;
        if (len > avail) len = avail;
        memcpy(_txBuf + _txLen, buf, len);
        _txLen += len;
        return len;
    }

    uint8_t endTransmission(bool stopBit) override {
        if (!stopBit) {
            // Defer write until the paired requestFrom() so both execute as a single
            // atomic repeated-start transaction under shared_i2c_bus_lock().
            _pendingRestart = true;
            return 0;
        }
        _pendingRestart = false;
        if (!shared_i2c_bus_lock(150)) return 5; // timeout
        esp_err_t err = ESP_OK;
        if (_txLen == 0) {
            // Address-only probe (safe for BQ27220; never blind-reads registers).
            err = shared_i2c_bus_probe_locked(I2C_NUM_1, _addr, 50);
        } else {
            err = shared_i2c_bus_transmit_locked(I2C_NUM_1, _addr, _txBuf, _txLen, 150);
        }
        shared_i2c_bus_unlock();
        _txLen = 0;
        if (err == ESP_OK) return 0;
        if (err == ESP_ERR_TIMEOUT) return 5;
        return 2; // NACK / error
    }

    uint8_t endTransmission() override { return endTransmission(true); }

    size_t requestFrom(uint8_t address, size_t len, bool stopBit) override {
        (void)stopBit;
        const uint8_t addr = static_cast<uint8_t>(address & 0x7F);
        _rxLen = 0;
        _rxPos = 0;
        if (len == 0) {
            _pendingRestart = false;
            _txLen = 0;
            return 0;
        }
        if (len > sizeof(_rxBuf)) len = sizeof(_rxBuf);
        if (!shared_i2c_bus_lock(150)) {
            _pendingRestart = false;
            _txLen = 0;
            return 0;
        }
        esp_err_t err = ESP_FAIL;
        if (_pendingRestart && _txLen > 0 && addr == _addr) {
            err = shared_i2c_bus_transmit_receive_locked(
                I2C_NUM_1, addr, _txBuf, _txLen, _rxBuf, len, 150
            );
        } else {
            err = shared_i2c_bus_receive_locked(I2C_NUM_1, addr, _rxBuf, len, 150);
        }
        shared_i2c_bus_unlock();
        _pendingRestart = false;
        _txLen = 0;
        if (err == ESP_OK) {
            _rxLen = len;
            return len;
        }
        return 0;
    }

    size_t requestFrom(uint8_t address, size_t len) override { return requestFrom(address, len, true); }

    int available() override { return static_cast<int>(_rxLen - _rxPos); }
    int read() override { return (_rxPos < _rxLen) ? _rxBuf[_rxPos++] : -1; }
    int peek() override { return (_rxPos < _rxLen) ? _rxBuf[_rxPos] : -1; }

    void onReceive(const std::function<void(int)> &) override {}
    void onRequest(const std::function<void()> &) override {}

private:
    uint8_t _addr = 0;
    uint8_t _txBuf[288] = {};
    size_t _txLen = 0;
    bool _pendingRestart = false;
    uint8_t _rxBuf[288] = {};
    size_t _rxLen = 0;
    size_t _rxPos = 0;
};

#endif // METALIO_SYS_WIRE_H
