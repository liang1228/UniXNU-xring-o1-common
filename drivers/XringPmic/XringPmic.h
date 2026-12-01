// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringPmic.h — XRING O1 Non-Secure SPMI Ch1 PMIC Buttons & RTC Service
 */
#ifndef XRING_PMIC_H
#define XRING_PMIC_H

#include <stdint.h>

class IOService;

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t xring_pmic_ready;
extern volatile uint32_t xring_pmic_key_mask;
extern volatile uint32_t xring_pmic_events;
extern volatile uint32_t xring_pmic_rtc_synced;
extern volatile uint32_t xring_pmic_chg_det_state;

void xring_pmic_start(IOService *nub);
void xring_pmic_prepare_reboot(void);
bool xring_pmic_is_chg_det(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_PMIC_H */
