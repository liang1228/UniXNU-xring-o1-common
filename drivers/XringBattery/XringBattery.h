// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringBattery.h — XRING O1 Dual-FG Battery & SC6601A Charger IOPMPowerSource Driver
 */
#ifndef XRING_BATTERY_H
#define XRING_BATTERY_H

#include <stdint.h>

class IOService;

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t xring_batt_ready;
extern volatile uint32_t xring_batt_fg_mask;
extern volatile uint32_t xring_batt_soc;
extern volatile uint32_t xring_batt_mv;
extern volatile int32_t  xring_batt_ma;
extern volatile uint32_t xring_batt_charging;

void xring_battery_start(IOService *nub);
void xring_battery_prepare_reboot(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_BATTERY_H */
