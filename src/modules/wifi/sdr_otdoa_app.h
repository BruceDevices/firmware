/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef BRUCE_SDR_OTDOA_APP_H
#define BRUCE_SDR_OTDOA_APP_H

#include <stdint.h>

void sdr_otdoa_scan_menu();
bool sdr_otdoa_scan_run(int band, int32_t target_khz, bool interactive);

#endif
