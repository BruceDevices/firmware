#ifndef __IR_UTILS_H
#define __IR_UTILS_H
#include <globals.h>

void setup_ir_pin(int pin, uint8_t mode);

class IrExtPowerGuard {
public:
    IrExtPowerGuard();
    ~IrExtPowerGuard();
    IrExtPowerGuard(const IrExtPowerGuard &) = delete;
    IrExtPowerGuard &operator=(const IrExtPowerGuard &) = delete;

private:
    bool _acquired = false;
};

bool isIrExtPowerActive();
void setIrRxActive(bool active);
bool isIrRxActive();

#endif
