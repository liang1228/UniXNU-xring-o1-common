// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringHallPogo.h — XRING O1 Read-Only Hall Sensor (GPIO_4/GPIO_10) &
 * Safe Opt-In Nanosic 8030 Pogo Diagnostic Probe
 */
#ifndef XRING_HALL_POGO_H
#define XRING_HALL_POGO_H

#include <stdint.h>

class IOService;

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t xring_hall_ready;
extern volatile uint32_t xring_hall_lid;
extern volatile uint32_t xring_hall_table;
extern volatile uint32_t xring_pogo_probed;

void xring_hall_pogo_start(IOService *nub);
void xring_hall_pogo_prepare_reboot(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_HALL_POGO_H */
