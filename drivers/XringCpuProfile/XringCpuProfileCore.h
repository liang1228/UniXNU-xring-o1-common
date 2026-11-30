// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringCpuProfileCore.h — Pure C11 XRING O1 Read-Only BL31 CPU Cluster Frequency/Voltage Core
 *
 * Verified against references/violin-v-oss:
 *   - platform/O1/common/smc_id/bl31_smc_id.h:
 *       BL31_CPU_PROFILE_GROUP = 0x24
 *       FID_BL31_CPU_PROFILE_GET = make_fid(0x24, 0x00) = 0xC3002400
 *   - xring-modules/drivers/cpufreq/xr_cpufreq-hw.c:127-147:
 *       arm_smccc_smc(FID_BL31_CPU_PROFILE_GET, cluster, 0, ...) ->
 *         a0 = status (0 == OK), a1 = freq_KHz, a2 = logic_volt_mv, a3 = mem_volt_mv
 *   - xring-dts/O1/soc/xring_o1_cpu.dtsi:
 *       5 domains (0..4): cluster0 (2xA520), cluster1 (2xA725L),
 *       cluster2 (4xA725H), cluster3 (2xX925), cluster4 (L3/DSU).
 */
#ifndef XRING_CPU_PROFILE_CORE_H
#define XRING_CPU_PROFILE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_FID_BL31_CPU_PROFILE_GET 0xC3002400ULL
#define XRING_CPU_CLUSTER_MAX          5u
#define XRING_CPU_FREQ_KHZ_MIN         100000u   /* 100 MHz */
#define XRING_CPU_FREQ_KHZ_MAX         5000000u  /* 5.0 GHz */
#define XRING_CPU_VOLT_MV_MIN          300u
#define XRING_CPU_VOLT_MV_MAX          1500u

typedef struct {
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} xring_cpu_smc_res_t;

typedef struct {
    bool     valid;
    uint32_t freq_khz;
    uint32_t freq_mhz;
    uint16_t logic_volt_mv;
    uint16_t mem_volt_mv;
} xring_cpu_cluster_profile_t;

typedef struct {
    uint32_t valid_mask;
    xring_cpu_cluster_profile_t clusters[XRING_CPU_CLUSTER_MAX];
} xring_cpu_profile_snapshot_t;

typedef void (*xring_cpu_smc_fn)(void *ctx, uint64_t fid, uint64_t arg1, xring_cpu_smc_res_t *out);

static inline bool xring_cpu_profile_decode_res(
    const xring_cpu_smc_res_t *res,
    xring_cpu_cluster_profile_t *out)
{
    if (res == NULL || out == NULL) {
        return false;
    }
    out->valid = false;
    out->freq_khz = 0u;
    out->freq_mhz = 0u;
    out->logic_volt_mv = 0u;
    out->mem_volt_mv = 0u;

    if (res->a0 != 0ULL) {
        return false;
    }
    if (res->a1 < XRING_CPU_FREQ_KHZ_MIN || res->a1 > XRING_CPU_FREQ_KHZ_MAX) {
        return false;
    }
    if (res->a2 > 0ULL && (res->a2 < XRING_CPU_VOLT_MV_MIN || res->a2 > XRING_CPU_VOLT_MV_MAX)) {
        return false;
    }
    if (res->a3 > 0ULL && (res->a3 < XRING_CPU_VOLT_MV_MIN || res->a3 > XRING_CPU_VOLT_MV_MAX)) {
        return false;
    }

    out->valid = true;
    out->freq_khz = (uint32_t)res->a1;
    out->freq_mhz = (uint32_t)((res->a1 + 500ULL) / 1000ULL);
    out->logic_volt_mv = (uint16_t)res->a2;
    out->mem_volt_mv = (uint16_t)res->a3;
    return true;
}

static inline uint32_t xring_cpu_profile_sample_all(
    xring_cpu_smc_fn smc_fn,
    void *ctx,
    xring_cpu_profile_snapshot_t *snap)
{
    if (snap == NULL) {
        return 0u;
    }
    snap->valid_mask = 0u;
    for (uint32_t i = 0u; i < XRING_CPU_CLUSTER_MAX; ++i) {
        snap->clusters[i].valid = false;
        snap->clusters[i].freq_khz = 0u;
        snap->clusters[i].freq_mhz = 0u;
        snap->clusters[i].logic_volt_mv = 0u;
        snap->clusters[i].mem_volt_mv = 0u;
    }
    if (smc_fn == NULL) {
        return 0u;
    }
    uint32_t ok_count = 0u;
    for (uint32_t c = 0u; c < XRING_CPU_CLUSTER_MAX; ++c) {
        xring_cpu_smc_res_t res = { 1ULL, 0ULL, 0ULL, 0ULL };
        smc_fn(ctx, XRING_FID_BL31_CPU_PROFILE_GET, (uint64_t)c, &res);
        if (xring_cpu_profile_decode_res(&res, &snap->clusters[c])) {
            snap->valid_mask |= (1u << c);
            ok_count++;
        }
    }
    return ok_count;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CPU_PROFILE_CORE_H */
