#ifndef BATT_CE_POWER_H
#define BATT_CE_POWER_H

#include "batt_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Query WinCE battery status via GetSystemPowerStatusEx2 (fUpdate=TRUE),
 * falling back to GetSystemPowerStatusEx if Ex2 returns 0. */
void batt_ce_query_power(BattRawStatus* raw_out);

/* Read the firmware display device: 1 for D0-D3, 0 for D4, -1 on failure. */
int batt_ce_display_on(void);

/* Read current UTC time via GetSystemTime into BattTime. */
void batt_ce_utc_now(BattTime* time_out);

#ifdef __cplusplus
}
#endif

#endif /* BATT_CE_POWER_H */
