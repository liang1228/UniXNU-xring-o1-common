// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef XRING_CPU_PROFILE_H
#define XRING_CPU_PROFILE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern volatile uint32_t xring_cpu_prof_ready;
extern volatile uint32_t xring_cpu_prof_mask;
extern volatile uint32_t xring_cpu_freq_mhz[5];
extern volatile uint32_t xring_cpu_volt_mv[5];

void xring_cpu_profile_start(void);
void xring_cpu_profile_refresh(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_CPU_PROFILE_H */
