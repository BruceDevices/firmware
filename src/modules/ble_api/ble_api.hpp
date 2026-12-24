#ifndef BLE_API_HPP
#define BLE_API_HPP
#if !defined(LITE_VERSION)
#include "services/BLESerialService.h"
#include "services/BatteryService.hpp"

class BLE_API {
public:
    BLE_API();
    void setup();
    void end();
    bool isRunning() const { return pServer != nullptr; }
    void update_mtu(uint16_t mtu);
    void on_disconnect();

private:
    NimBLEServer *pServer = nullptr;
    BatteryService battery_service;
    BLESerialService serial_service;
    TeeSerialDevice *bleConsole = nullptr; // non-null only while advertising
};
#endif
#endif // BLE_API_HPP
