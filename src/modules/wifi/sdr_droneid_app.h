/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SDR_DRONEID_APP_H
#define SDR_DRONEID_APP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void sdr_droneid_scan_run(int32_t target_khz, bool interactive_ui);
void sdr_droneid_scan_menu(void);

#ifdef __cplusplus
}
#endif

#endif /* SDR_DRONEID_APP_H */
