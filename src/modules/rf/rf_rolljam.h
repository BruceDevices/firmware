#ifndef __RF_ROLLJAM_H__
#define __RF_ROLLJAM_H__

#include "structs.h"

struct RollJamCapture {
    RfCodes code1;
    RfCodes code2;
    float frequency;
    bool captured;
};

void rf_rolljam();

#endif
