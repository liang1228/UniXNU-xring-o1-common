/*
 * XringMaliCsf — XNU arm64e Kernel Mode Driver Entry Points & Telemetry
 * for XRING O1 Immortalis-G925 MC16 (Mali CSF Arch v13 / Krake).
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef XRING_MALI_CSF_H
#define XRING_MALI_CSF_H

#include <stdint.h>

#ifdef __cplusplus
class IOService;
extern "C" {
#else
struct IOService;
typedef struct IOService IOService;
#endif

/* Start XringMaliCsf IOKit service (QEMU software KMD or live XRING O1 hardware KMD). */
void xring_mali_csf_start(IOService *nub);

/* Clean reversible GPU teardown prior to PSCI warm reset / shutdown. */
void xring_mali_csf_prepare_reboot(void);

/* Live telemetry exported for [VIOLIN_HB5], [VIOLIN_METAL], and [XNU_STAGE5_WATCHDOG4]. */
extern volatile uint32_t xring_mali_stage;
extern volatile uint32_t xring_mali_ready;
extern volatile uint32_t xring_mali_hw_live;
extern volatile uint32_t xring_mali_gpu_id;
extern volatile uint32_t xring_mali_glb_ver;
extern volatile uint32_t xring_mali_memrepair_ok;
extern volatile uint32_t xring_mali_selftest_ok;
extern volatile uint64_t xring_mali_exec_us;
extern volatile uint32_t xring_mali_submits;
extern volatile uint32_t xring_mali_faults;
extern volatile uint32_t xring_mali_clients;
extern volatile uint32_t xring_mali_accel_published;
extern volatile uint32_t xring_mali_as_evictions;
extern volatile uint32_t xring_mali_csg_evictions;
extern volatile uint32_t xring_mali_host_imports;

typedef struct XringMaliMetalDiag {
    uint32_t opens;
    uint32_t closes;
    uint32_t busy;
    uint32_t foreign_opens;
    uint32_t foreign_type;
    uint32_t name_reads;
    uint32_t prop_reads;
    uint32_t tunnel_calls;
    uint32_t probes;
    uint32_t grants;
    uint32_t marks_total;
    uint32_t last_mark;
    uint32_t marks[16];
    char last_opener[20];
    char last_asker[20];
    char last_starter[20];
    char report[96];
    char report2[96];
} XringMaliMetalDiag;

extern XringMaliMetalDiag xring_mali_metal_diag;
extern char xring_mali_metal_rows[32][96];
extern volatile uint32_t xring_mali_metal_rows_seq;

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_CSF_H */
