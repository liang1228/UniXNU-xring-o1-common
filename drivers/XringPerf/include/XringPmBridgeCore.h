/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringPmBridgeCore.h — Freestanding C11 Wave 1A/1B Power Management Bridge Core
 *
 * Bridges Phase-0 pure PM modules (XringTsensCore, XringVoteReadbackCore,
 * XringDvfsPolicyCore, XringThermalLevelCore, XringPowerSnapshot) to the XNU
 * arm64e kernel drivers (XringPmController.cpp & XringThermalSmc.cpp) while
 * keeping 100% of policy, wire encoding, security fencing, and formatting
 * testable under host ASan/UBSan and AArch64 freestanding C11/C++17.
 *
 * Hard Red Lines enforced here:
 *   1. Tsensor reads strictly fenced to 0xEB00A000..0xEB00A2FF (via XringTsensCore).
 *   2. Vote Manager writes strictly fenced to:
 *        - vote_mng_xctrlcpu@0xEB010000: CH0 (DMD) and CH2 (MAX) on arb 0..4,6 ONLY
 *          (NEVER CH1 vbat_drop, NEVER arb 5/7/8).
 *        - vote_mng_xctrlddr@0xC0003000 M2_1: CH1 (KERNEL) MAX and MIN ONLY
 *          (MAX kept at 9600 unless explicit thermal cap 6400/4200; NEVER CH0/CH5/DMD).
 *   3. AppleSMCSensorDispatcher wire contract exposes ONLY 'mTPL' (1 key) and NEVER 'mTLL'.
 *   4. kIOPMOverTemp is hard-gated OFF whenever sleep_disabled == true.
 *   5. X925 opp-10 (3590 MHz) turbo is OFF by default.
 */
#ifndef XRING_PM_BRIDGE_CORE_H
#define XRING_PM_BRIDGE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringDvfsPolicyCore.h"
#include "XringDvfsPolicyV2Core.h"
#include "XringPowerSnapshot.h"
#include "XringThermalLevelCore.h"
#include "XringTsensCore.h"
#include "XringVoteReadbackCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Safe read-only BL31 SMC function IDs verified against bl31_smc_id.h */
#define XRING_FID_BL31_SHMEM_INFO        0xC3000300ULL
#define XRING_FID_BL31_GPU_POWER_GET     0xC3002300ULL
#define XRING_FID_BL31_GPU_PROFILE_GET   0xC3002301ULL
#define XRING_FID_BL31_CPU_PROFILE_GET   0xC3002400ULL

/* LPIS_ACTRL read-only auxiliary PM status word (0xE15087A0) */
#define XRING_LPIS_PM_RESERVE_OFFSET     0x000007A0u

/* Wave 1 operating mode codes exported in snapshot & [XRING_PM] telemetry */
enum {
    XRING_PM_MODE_OFF           = 0u,
    XRING_PM_MODE_RO_WAVE1A     = 1u,
    XRING_PM_MODE_DYN_WAVE1B    = 2u,
    XRING_PM_MODE_DYN_TURBO     = 3u,
    XRING_PM_MODE_LEGACY_STATIC = 4u
};

/* AppleSMCSensorDispatcher wire constants (24A446 ABI) */
#define XRING_SMC_KEY_MTLL_FORBIDDEN     0x6D544C4Cu /* 'mTLL' — MUST NEVER BE EXPOSED */
#define XRING_SMC_THERMAL_WRITE_BYTES    88u
#define XRING_SMC_THERMAL_WRITE_PAIRS    5u

/* Raw boot-arg inputs parsed by XringPmController.cpp */
typedef struct {
    uint32_t xring_cpu_prof;
    uint32_t xring_pm;
    bool     xring_pm_present;
    uint32_t xdvfs;
    uint32_t xdvfs_dyn;
    uint32_t xdvfs_turbo;
    uint32_t xring_pm_overtemp;
    bool     sleep_disabled;
    bool     qemu_mode;
} xring_pm_boot_args_t;

/* Resolved Wave 1A/1B runtime policy */
typedef struct {
    bool     pm_enabled;
    bool     smc_dispatcher_enabled;
    bool     dyn_dvfs_enabled;
    bool     legacy_static_dvfs;
    uint32_t legacy_xdvfs_mode;
    bool     turbo_enabled;
    bool     allow_iopm_warning;
    bool     allow_iopm_overtemp;
    uint32_t mode_code;
} xring_pm_policy_cfg_t;

static inline void xring_pm_resolve_boot_cfg(
    const xring_pm_boot_args_t *raw,
    xring_pm_policy_cfg_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->pm_enabled = false;
    cfg->smc_dispatcher_enabled = false;
    cfg->dyn_dvfs_enabled = false;
    cfg->legacy_static_dvfs = false;
    cfg->legacy_xdvfs_mode = 0u;
    cfg->turbo_enabled = false;
    cfg->allow_iopm_warning = false;
    cfg->allow_iopm_overtemp = false;
    cfg->mode_code = XRING_PM_MODE_OFF;

    if (raw == NULL) {
        return;
    }

    bool pm_en = false;
    if (raw->xring_pm_present) {
        pm_en = (raw->xring_pm != 0u);
    } else {
        pm_en = (raw->xring_cpu_prof != 0u) || (raw->xdvfs_dyn != 0u) || (raw->xdvfs != 0u);
    }

    if (!pm_en) {
        return;
    }

    cfg->pm_enabled = true;
    cfg->smc_dispatcher_enabled = true;
    cfg->allow_iopm_warning = true;
    /* Hard safety gate: kIOPMOverTemp is NEVER allowed while sleep-disabled=1 */
    cfg->allow_iopm_overtemp = (!raw->sleep_disabled) && (raw->xring_pm_overtemp != 0u);

    if (raw->xdvfs_dyn >= 1u) {
        cfg->dyn_dvfs_enabled = true;
        cfg->turbo_enabled = (raw->xdvfs_dyn >= 2u) || (raw->xdvfs_turbo != 0u);
        cfg->mode_code = cfg->turbo_enabled ? XRING_PM_MODE_DYN_TURBO : XRING_PM_MODE_DYN_WAVE1B;
    } else if (raw->xdvfs >= 1u) {
        cfg->legacy_static_dvfs = true;
        cfg->legacy_xdvfs_mode = raw->xdvfs;
        cfg->mode_code = XRING_PM_MODE_LEGACY_STATIC;
    } else {
        cfg->mode_code = XRING_PM_MODE_RO_WAVE1A;
    }
}

/* BL31 FID_BL31_GPU_POWER_GET (0xC3002300) read-only decoder */
typedef struct {
    bool     valid;
    uint32_t gpu_exist;
    uint32_t gpu_subchip_on;
    uint32_t gpu_subsys_on;
} xring_bl31_gpu_power_t;

static inline bool xring_bl31_decode_gpu_power(
    uint64_t a0,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3,
    xring_bl31_gpu_power_t *out)
{
    if (out == NULL) {
        return false;
    }
    out->valid = false;
    out->gpu_exist = 0u;
    out->gpu_subchip_on = 0u;
    out->gpu_subsys_on = 0u;
    if (a0 != 0ULL) {
        return false;
    }
    out->valid = true;
    out->gpu_exist = (uint32_t)(a1 & 0xFFFFFFFFULL);
    out->gpu_subchip_on = (uint32_t)(a2 & 0xFFFFFFFFULL);
    out->gpu_subsys_on = (uint32_t)(a3 & 0xFFFFFFFFULL);
    return true;
}

/* BL31 FID_BL31_SHMEM_INFO (0xC3000300) read-only decoder */
typedef struct {
    bool     valid;
    uint64_t phys_addr;
    uint64_t size;
} xring_bl31_shmem_info_t;

static inline bool xring_bl31_decode_shmem_info(
    uint64_t a0,
    uint64_t a1,
    uint64_t a2,
    xring_bl31_shmem_info_t *out)
{
    if (out == NULL) {
        return false;
    }
    out->valid = false;
    out->phys_addr = 0ULL;
    out->size = 0ULL;
    if (a0 != 0ULL) {
        return false;
    }
    out->valid = true;
    out->phys_addr = a1;
    out->size = a2;
    return true;
}

/* AppleSMCSensorDispatcher wire dispatcher & audit counters */
typedef struct {
    uint32_t counts;
    uint32_t lists;
    uint32_t reads_total;
    uint32_t reads_by_level[XRING_THERMAL_LEVEL_COUNT];
    uint32_t writes;
    uint32_t write_keys;
    uint32_t bad_writes;
    uint32_t unsupported;
    uint32_t last_unsupported;
    int32_t  last_pid;
    uint32_t last_write_keys[XRING_SMC_THERMAL_WRITE_PAIRS];
} xring_smc_dispatch_stats_t;

static inline void xring_smc_dispatch_init(xring_smc_dispatch_stats_t *st)
{
    if (st == NULL) {
        return;
    }
    st->counts = 0u;
    st->lists = 0u;
    st->reads_total = 0u;
    for (uint32_t i = 0u; i < XRING_THERMAL_LEVEL_COUNT; ++i) {
        st->reads_by_level[i] = 0u;
    }
    st->writes = 0u;
    st->write_keys = 0u;
    st->bad_writes = 0u;
    st->unsupported = 0u;
    st->last_unsupported = 0u;
    st->last_pid = -1;
    for (uint32_t i = 0u; i < XRING_SMC_THERMAL_WRITE_PAIRS; ++i) {
        st->last_write_keys[i] = 0u;
    }
}

static inline bool xring_smc_keys_are_safe_mtpl_only(const uint32_t keys[XRING_SMC_THERMAL_SLOTS])
{
    if (keys == NULL) {
        return false;
    }
    if (keys[0] != XRING_SMC_KEY_MTPL) {
        return false;
    }
    for (uint32_t i = 0u; i < XRING_SMC_THERMAL_SLOTS; ++i) {
        if (keys[i] == XRING_SMC_KEY_MTLL_FORBIDDEN) {
            return false;
        }
        if (i > 0u && keys[i] != 0u) {
            return false;
        }
    }
    return true;
}

static inline bool xring_smc_dispatch_sel0(xring_smc_dispatch_stats_t *st, uint64_t *out_count)
{
    if (out_count == NULL) {
        return false;
    }
    *out_count = (uint64_t)XRING_SMC_THERMAL_KEY_COUNT;
    if (st != NULL) {
        st->counts++;
    }
    return true;
}

static inline bool xring_smc_dispatch_sel1(
    xring_smc_dispatch_stats_t *st,
    uint32_t out_keys[XRING_SMC_THERMAL_SLOTS])
{
    if (out_keys == NULL) {
        return false;
    }
    xring_thermal_fill_smc_keys(out_keys);
    if (!xring_smc_keys_are_safe_mtpl_only(out_keys)) {
        return false;
    }
    if (st != NULL) {
        st->lists++;
    }
    return true;
}

static inline bool xring_smc_dispatch_sel2(
    xring_smc_dispatch_stats_t *st,
    uint32_t thermal_level,
    int32_t client_pid,
    uint32_t out_values[XRING_SMC_THERMAL_SLOTS])
{
    if (out_values == NULL) {
        return false;
    }
    const uint32_t clamped = (thermal_level < XRING_THERMAL_LEVEL_COUNT)
                                 ? thermal_level
                                 : XRING_THERMAL_LEVEL_NOMINAL;
    xring_thermal_fill_smc_values(out_values, clamped);
    if (st != NULL) {
        st->reads_total++;
        st->reads_by_level[clamped]++;
        st->last_pid = client_pid;
    }
    return true;
}

static inline bool xring_smc_dispatch_sel3(
    xring_smc_dispatch_stats_t *st,
    const uint8_t *in_bytes,
    size_t len)
{
    if (st != NULL) {
        st->writes++;
    }
    if (in_bytes == NULL || len != XRING_SMC_THERMAL_WRITE_BYTES) {
        if (st != NULL) {
            st->bad_writes++;
        }
        return false;
    }
    const uint32_t n = (uint32_t)in_bytes[0];
    if (n > XRING_SMC_THERMAL_WRITE_PAIRS) {
        if (st != NULL) {
            st->bad_writes++;
        }
        return false;
    }
    if (st != NULL) {
        st->write_keys += n;
        for (uint32_t i = 0u; i < XRING_SMC_THERMAL_WRITE_PAIRS; ++i) {
            if (i < n) {
                const size_t base = 8u + (size_t)i * 16u;
                st->last_write_keys[i] =
                    ((uint32_t)in_bytes[base + 0u] << 24) |
                    ((uint32_t)in_bytes[base + 1u] << 16) |
                    ((uint32_t)in_bytes[base + 2u] << 8)  |
                    ((uint32_t)in_bytes[base + 3u]);
            } else {
                st->last_write_keys[i] = 0u;
            }
        }
    }
    return true;
}

static inline void xring_smc_dispatch_record_unsupported(
    xring_smc_dispatch_stats_t *st,
    uint32_t selector)
{
    if (st != NULL) {
        st->unsupported++;
        st->last_unsupported = selector;
    }
}

/* Safe IOPMrootDomain action gate (suppresses kIOPMOverTemp when sleep-disabled=1) */
typedef struct {
    uint32_t effective_iopm_val;
    bool     send_warning;
    bool     send_overtemp;
    bool     overtemp_suppressed;
} xring_pm_iopm_gated_action_t;

static inline void xring_pm_gate_iopm_action(
    const xring_thermal_iopm_action_t *raw,
    bool allow_warning,
    bool allow_overtemp,
    xring_pm_iopm_gated_action_t *out)
{
    if (out == NULL) {
        return;
    }
    out->effective_iopm_val = 0u;
    out->send_warning = false;
    out->send_overtemp = false;
    out->overtemp_suppressed = false;
    if (raw == NULL) {
        return;
    }
    out->effective_iopm_val = raw->effective_iopm_val;
    out->send_warning = allow_warning && raw->should_notify_warning;
    out->send_overtemp = allow_overtemp && raw->should_notify_overtemp;
    out->overtemp_suppressed = (!allow_overtemp) && raw->should_notify_overtemp;
}

/* Wave 1B fenced Vote Manager write cache & deduplicating applier */
typedef struct {
    bool     initialized;
    bool     therm_cap_active;
    uint32_t last_cpu_dmd[XRING_DVFS_CLUSTER_COUNT];
    uint32_t last_l3_dmd;
    uint32_t last_gpu_dmd;
    uint32_t last_cpu_therm_max[XRING_DVFS_CLUSTER_COUNT];
    uint32_t last_l3_therm_max;
    uint32_t last_gpu_therm_max;
    uint32_t last_ddr_max;
    uint32_t last_ddr_min;
} xring_pm_vote_cache_t;

typedef struct {
    uint32_t cpu_writes;
    uint32_t therm_cap_writes;
    uint32_t ddr_writes;
    uint32_t rejected_writes;
} xring_pm_vote_apply_result_t;

static inline void xring_pm_vote_cache_init(xring_pm_vote_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }
    cache->initialized = false;
    cache->therm_cap_active = false;
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        cache->last_cpu_dmd[c] = 0u;
        cache->last_cpu_therm_max[c] = XRING_VOTE_M2_VAL_MASK;
    }
    cache->last_l3_dmd = 0u;
    cache->last_gpu_dmd = 0u;
    cache->last_l3_therm_max = XRING_VOTE_M2_VAL_MASK;
    cache->last_gpu_therm_max = XRING_VOTE_M2_VAL_MASK;
    cache->last_ddr_max = 0u;
    cache->last_ddr_min = 0u;
}

static inline uint32_t xring_pm_compute_domain_therm_cap_mhz(
    const uint32_t *opps,
    uint32_t nt_cnt,
    uint32_t cap_pct)
{
    if (opps == NULL || nt_cnt == 0u || cap_pct >= 100u) {
        return XRING_VOTE_M2_VAL_MASK;
    }
    const uint32_t nt_max = opps[nt_cnt - 1u];
    const uint32_t cap_mhz = (uint32_t)(((uint64_t)nt_max * (uint64_t)cap_pct) / 100ULL);
    const uint32_t cap_idx = xring_dvfs_pick_opp_le(opps, nt_cnt, cap_mhz);
    return opps[cap_idx];
}

/*
 * Emit a validated DVFS decision strictly through xring_vote_fenced_write32:
 *   - xctrlcpu@0xEB010000: CH0 (DMD) for CPU0..3, L3, GPU; CH2 (MAX) for thermal cap/release.
 *   - xctrlddr@0xC0003000 M2_1: CH1 (KERNEL) MAX and MIN ONLY (NEVER CH0/CH5/DMD).
 */
static inline bool xring_pm_apply_dvfs_decision(
    xring_vote_wr32_fn cpu_wr32,
    void *cpu_ctx,
    xring_vote_wr32_fn ddr_wr32,
    void *ddr_ctx,
    const xring_dvfs_decision_t *dec,
    bool force_gpu_revote,
    xring_pm_vote_cache_t *cache,
    xring_pm_vote_apply_result_t *res)
{
    if (res != NULL) {
        res->cpu_writes = 0u;
        res->therm_cap_writes = 0u;
        res->ddr_writes = 0u;
        res->rejected_writes = 0u;
    }
    if (dec == NULL || cache == NULL || !xring_dvfs_decision_check_invariants(dec)) {
        if (res != NULL) {
            res->rejected_writes++;
        }
        return false;
    }

    uint32_t cpu_w = 0u;
    uint32_t cap_w = 0u;
    uint32_t ddr_w = 0u;
    uint32_t rej_w = 0u;

    /* 1. xctrlcpu CH0 (DMD) for CPU0..3, L3, GPU */
    if (cpu_wr32 != NULL) {
        for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
            if (!cache->initialized || cache->last_cpu_dmd[c] != dec->cpu_mhz[c]) {
                if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                              c, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                              dec->cpu_mhz[c], 0u, NULL, NULL)) {
                    cache->last_cpu_dmd[c] = dec->cpu_mhz[c];
                    cpu_w++;
                } else {
                    rej_w++;
                }
            }
        }
        if (!cache->initialized || cache->last_l3_dmd != dec->l3_mhz) {
            if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                          XRING_VOTE_ARB_L3, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                          dec->l3_mhz, 0u, NULL, NULL)) {
                cache->last_l3_dmd = dec->l3_mhz;
                cpu_w++;
            } else {
                rej_w++;
            }
        }
        if (!cache->initialized || force_gpu_revote || cache->last_gpu_dmd != dec->gpu_mhz) {
            if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                          XRING_VOTE_ARB_GPU, XRING_XCTRLCPU_CH_DVFS_DMD, XRING_VOTE_M2_DMD,
                                          dec->gpu_mhz, 0u, NULL, NULL)) {
                cache->last_gpu_dmd = dec->gpu_mhz;
                cpu_w++;
            } else {
                rej_w++;
            }
        }

        /* 2. xctrlcpu CH2 (MAX) thermal ceiling (active when cap_pct < 100, released to 0xFFFF on recovery) */
        const bool want_cap = (dec->thermal_cap_pct < 100u);
        if (want_cap || cache->therm_cap_active) {
            for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
                uint32_t nt_cnt = 0u;
                const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt_cnt, NULL);
                const uint32_t target_cap = want_cap
                    ? xring_pm_compute_domain_therm_cap_mhz(opps, nt_cnt, dec->thermal_cap_pct)
                    : XRING_VOTE_M2_VAL_MASK;
                if (cache->last_cpu_therm_max[c] != target_cap) {
                    if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                                  c, XRING_XCTRLCPU_CH_THERM_MAX, XRING_VOTE_M2_MAX,
                                                  target_cap, 0u, NULL, NULL)) {
                        cache->last_cpu_therm_max[c] = target_cap;
                        cap_w++;
                    } else {
                        rej_w++;
                    }
                }
            }
            {
                uint32_t l3_cnt = 0u;
                const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
                const uint32_t target_l3_cap = want_cap
                    ? xring_pm_compute_domain_therm_cap_mhz(l3_opps, l3_cnt, dec->thermal_cap_pct)
                    : XRING_VOTE_M2_VAL_MASK;
                if (cache->last_l3_therm_max != target_l3_cap) {
                    if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                                  XRING_VOTE_ARB_L3, XRING_XCTRLCPU_CH_THERM_MAX, XRING_VOTE_M2_MAX,
                                                  target_l3_cap, 0u, NULL, NULL)) {
                        cache->last_l3_therm_max = target_l3_cap;
                        cap_w++;
                    } else {
                        rej_w++;
                    }
                }
            }
            {
                uint32_t gpu_cnt = 0u;
                const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
                const uint32_t target_gpu_cap = want_cap
                    ? xring_pm_compute_domain_therm_cap_mhz(gpu_opps, gpu_cnt, dec->thermal_cap_pct)
                    : XRING_VOTE_M2_VAL_MASK;
                if (cache->last_gpu_therm_max != target_gpu_cap) {
                    if (xring_vote_fenced_write32(cpu_wr32, cpu_ctx, XRING_VOTE_CTRL_XCTRLCPU,
                                                  XRING_VOTE_ARB_GPU, XRING_XCTRLCPU_CH_THERM_MAX, XRING_VOTE_M2_MAX,
                                                  target_gpu_cap, 0u, NULL, NULL)) {
                        cache->last_gpu_therm_max = target_gpu_cap;
                        cap_w++;
                    } else {
                        rej_w++;
                    }
                }
            }
            cache->therm_cap_active = want_cap;
        }
    }

    /* 3. xctrlddr M2_1 CH1 (KERNEL): MAX + MIN ONLY (NEVER CH0/CH5/DMD) */
    if (ddr_wr32 != NULL) {
        const uint32_t ddr_safe_ceil = dec->ddr_thermal_cap_active
            ? dec->ddr_max_mbps
            : XRING_DDR_MAX_OPP_MBPS;
        const bool need_max = (!cache->initialized || cache->last_ddr_max != dec->ddr_max_mbps);
        const bool need_min = (!cache->initialized || cache->last_ddr_min != dec->ddr_min_mbps);
        const bool raising_max = (!cache->initialized || dec->ddr_max_mbps >= cache->last_ddr_max);

        if (raising_max) {
            if (need_max) {
                if (xring_vote_fenced_write32(ddr_wr32, ddr_ctx, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                              0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MAX,
                                              dec->ddr_max_mbps, ddr_safe_ceil, NULL, NULL)) {
                    cache->last_ddr_max = dec->ddr_max_mbps;
                    ddr_w++;
                } else {
                    rej_w++;
                }
            }
            if (need_min) {
                if (xring_vote_fenced_write32(ddr_wr32, ddr_ctx, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                              0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MIN,
                                              dec->ddr_min_mbps, ddr_safe_ceil, NULL, NULL)) {
                    cache->last_ddr_min = dec->ddr_min_mbps;
                    ddr_w++;
                } else {
                    rej_w++;
                }
            }
        } else {
            if (need_min) {
                if (xring_vote_fenced_write32(ddr_wr32, ddr_ctx, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                              0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MIN,
                                              dec->ddr_min_mbps, ddr_safe_ceil, NULL, NULL)) {
                    cache->last_ddr_min = dec->ddr_min_mbps;
                    ddr_w++;
                } else {
                    rej_w++;
                }
            }
            if (need_max) {
                if (xring_vote_fenced_write32(ddr_wr32, ddr_ctx, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                              0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MAX,
                                              dec->ddr_max_mbps, ddr_safe_ceil, NULL, NULL)) {
                    cache->last_ddr_max = dec->ddr_max_mbps;
                    ddr_w++;
                } else {
                    rej_w++;
                }
            }
        }
    }

    if (rej_w == 0u) {
        cache->initialized = true;
    }
    if (res != NULL) {
        res->cpu_writes = cpu_w;
        res->therm_cap_writes = cap_w;
        res->ddr_writes = ddr_w;
        res->rejected_writes = rej_w;
    }
    return (rej_w == 0u);
}

/* Estimate GPU busy share (0..1000 pm) from Mali submit deltas and FastFB frame deltas */
static inline uint32_t xring_pm_estimate_gpu_busy_pm(
    uint32_t submit_delta,
    uint32_t frame_delta,
    bool frame_boost_active)
{
    uint32_t sub_pm = (submit_delta >= 4u) ? 1000u : (submit_delta * 300u);
    uint32_t frm_pm = 0u;
    if (frame_delta > 0u) {
        frm_pm = frame_boost_active ? 350u : 200u;
    }
    return (sub_pm > frm_pm) ? sub_pm : frm_pm;
}

static inline uint32_t xring_pm_norm_gpu_khz_to_mhz(uint32_t raw)
{
    if (raw > 10000000u) {
        return (raw + 500000u) / 1000000u;
    }
    if (raw > 10000u) {
        return (raw + 500u) / 1000u;
    }
    return raw;
}

/*
 * Resolve true live GPU frequency (MHz) from BL31 0xC3002301 + xctrlcpu arb=6 readback:
 *   On XRING O1 silicon, BL31 0xC3002301 returns a1=max_khz (1200000), a2=min_khz (208900),
 *   a3=cur_khz (0 when idle/gated), a4=cur_mv (585-590 mV at 209 MHz idle).
 *   NEVER report a1 (max OPP ceiling) as current frequency when a3==0 or arb_dmd is known.
 */
static inline uint32_t xring_pm_resolve_gpu_cur_mhz(
    uint32_t bl31_a1,
    uint32_t bl31_a2,
    uint32_t bl31_a3,
    uint32_t vote_arb_dmd_mhz)
{
    (void)bl31_a1;
    const uint32_t a3_mhz = xring_pm_norm_gpu_khz_to_mhz(bl31_a3);
    if (a3_mhz >= 100u && a3_mhz <= 2000u) {
        return a3_mhz;
    }
    if (vote_arb_dmd_mhz >= 100u && vote_arb_dmd_mhz <= 2000u) {
        return vote_arb_dmd_mhz;
    }
    const uint32_t a2_mhz = xring_pm_norm_gpu_khz_to_mhz(bl31_a2);
    if (a2_mhz >= 100u && a2_mhz <= 2000u) {
        return a2_mhz;
    }
    return 0u;
}

/* Compact [XRING_PM2] diagnostic line (cluster busy, kernel CH0 DMD votes, residual mask, battery mA/mV) */
static inline size_t xring_pm_format_diag_line(
    const xring_power_snapshot_t *snap,
    uint32_t cpu_res_mask,
    uint32_t gov_writes,
    char *out,
    size_t cap)
{
    if (snap == NULL || out == NULL || cap == 0u) {
        return 0u;
    }
    xring_fmt_buf_t fb;
    xring_fmt_init(&fb, out, cap);

    xring_fmt_puts(&fb, "[XRING_PM2] busy=(");
    xring_fmt_u32(&fb, snap->domains[0].busy_pm); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[1].busy_pm); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[2].busy_pm); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[3].busy_pm);
    xring_fmt_puts(&fb, ") vdmd=(");
    xring_fmt_u32(&fb, snap->domains[0].vote_dmd_mhz); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[1].vote_dmd_mhz); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[2].vote_dmd_mhz); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[3].vote_dmd_mhz); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->domains[4].vote_dmd_mhz); xring_fmt_putc(&fb, ',');
    xring_fmt_u32(&fb, snap->gpu.vote_dmd_mhz);
    xring_fmt_puts(&fb, ") res=(0x"); xring_fmt_hex32(&fb, cpu_res_mask);
    xring_fmt_putc(&fb, ','); xring_fmt_u32(&fb, snap->ddr.residual_floor ? 1u : 0u);
    xring_fmt_puts(&fb, ") bat=("); xring_fmt_i32(&fb, snap->batt.current_ma);
    xring_fmt_puts(&fb, "mA,"); xring_fmt_u32(&fb, snap->batt.voltage_mv);
    xring_fmt_puts(&fb, "mV,");
    if (snap->batt.valid && snap->batt.temp_centi_c != XRING_THERMAL_NONE) {
        xring_fmt_i32(&fb, snap->batt.temp_centi_c);
    } else {
        xring_fmt_putc(&fb, '-');
    }
    xring_fmt_puts(&fb, "cC) wr="); xring_fmt_u32(&fb, gov_writes);
    return fb.pos;
}

/* Compact [XRING_PM] telemetry line formatter (single-argument safe for kprintf, zero libc) */
static inline size_t xring_pm_format_telemetry_line(
    const xring_power_snapshot_t *snap,
    uint32_t smc_ready,
    uint32_t selftest_ok,
    uint32_t gov_ticks,
    char *out,
    size_t cap)
{
    if (snap == NULL || out == NULL || cap == 0u) {
        return 0u;
    }
    xring_fmt_buf_t fb;
    xring_fmt_init(&fb, out, cap);

    xring_fmt_puts(&fb, "[XRING_PM] mode="); xring_fmt_u32(&fb, snap->mode);
    xring_fmt_puts(&fb, " cpu=");
    xring_fmt_u32(&fb, snap->domains[0].state_mhz); xring_fmt_putc(&fb, '/');
    xring_fmt_u32(&fb, snap->domains[1].state_mhz); xring_fmt_putc(&fb, '/');
    xring_fmt_u32(&fb, snap->domains[2].state_mhz); xring_fmt_putc(&fb, '/');
    xring_fmt_u32(&fb, snap->domains[3].state_mhz);
    xring_fmt_puts(&fb, " l3="); xring_fmt_u32(&fb, snap->domains[4].state_mhz);
    xring_fmt_puts(&fb, " gpu="); xring_fmt_u32(&fb, snap->gpu.state_mhz);
    xring_fmt_puts(&fb, " ddr="); xring_fmt_u32(&fb, snap->ddr.cur_mbps);
    xring_fmt_putc(&fb, '('); xring_fmt_u32(&fb, snap->ddr.vote_min_mbps);
    xring_fmt_putc(&fb, '/'); xring_fmt_u32(&fb, snap->ddr.vote_max_mbps);
    xring_fmt_putc(&fb, ')');
    xring_fmt_puts(&fb, " ts="); xring_fmt_temp_c(&fb, snap->tsens.soc_max_c);
    xring_fmt_putc(&fb, '/'); xring_fmt_temp_c(&fb, snap->tsens.soc_min_c);
    xring_fmt_putc(&fb, 'C');
    xring_fmt_puts(&fb, " th="); xring_fmt_u32(&fb, snap->thermal_level);
    xring_fmt_puts(&fb, "(iopm="); xring_fmt_u32(&fb, snap->iopm_warning);
    xring_fmt_puts(&fb, ",cap="); xring_fmt_u32(&fb, snap->thermal_cap_pct);
    xring_fmt_puts(&fb, "%) smc="); xring_fmt_u32(&fb, smc_ready);
    xring_fmt_puts(&fb, " st="); xring_fmt_u32(&fb, selftest_ok);
    xring_fmt_puts(&fb, " ticks="); xring_fmt_u32(&fb, gov_ticks);
    return fb.pos;
}

/* Freestanding in-kernel & QEMU deterministic self-test (8 invariant checks) */
typedef struct {
    bool     tsens_ok;
    bool     tsens_fence_ok;
    bool     vote_fence_ok;
    bool     dvfs_ok;
    bool     smc_mtpl_ok;
    bool     smc_no_mtll_ok;
    bool     iopm_overtemp_gated_ok;
    bool     snapshot_ok;
    uint32_t passed;
    uint32_t total;
} xring_pm_selftest_report_t;

typedef struct {
    uint32_t regs[0xC0u]; /* 0x300 bytes for tsens RO window */
    uint32_t reads;
} xring_pm_st_tsens_ctx_t;

static inline uint32_t xring_pm_st_tsens_rd32(void *ctx, uint32_t ro_off)
{
    xring_pm_st_tsens_ctx_t *c = (xring_pm_st_tsens_ctx_t *)ctx;
    c->reads++;
    if ((ro_off & 3u) != 0u || (ro_off >> 2) >= 0xC0u) {
        return 0u;
    }
    return c->regs[ro_off >> 2];
}

typedef struct {
    uint32_t cpu_writes;
    uint32_t ddr_writes;
    bool     forbidden;
    uint32_t last_ddr_max;
    uint32_t last_ddr_min;
    uint32_t last_cpu3_cap;
} xring_pm_st_vote_ctx_t;

static inline void xring_pm_st_cpu_wr32(void *ctx, uint32_t off, uint32_t val)
{
    xring_pm_st_vote_ctx_t *c = (xring_pm_st_vote_ctx_t *)ctx;
    c->cpu_writes++;
    uint32_t off_cpu3_cap = 0u;
    if (xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLCPU, XRING_VOTE_ARB_CPU3,
                                XRING_XCTRLCPU_CH_THERM_MAX, XRING_VOTE_M2_MAX, &off_cpu3_cap) &&
        off == off_cpu3_cap) {
        c->last_cpu3_cap = val & XRING_VOTE_M2_VAL_MASK;
    }
}

static inline void xring_pm_st_ddr_wr32(void *ctx, uint32_t off, uint32_t val)
{
    xring_pm_st_vote_ctx_t *c = (xring_pm_st_vote_ctx_t *)ctx;
    if (off != 0x2B0u && off != 0x2B4u) {
        c->forbidden = true;
    }
    if (off == 0x2B0u) {
        c->last_ddr_max = val & XRING_VOTE_M2_VAL_MASK;
    } else if (off == 0x2B4u) {
        c->last_ddr_min = val & XRING_VOTE_M2_VAL_MASK;
    }
    c->ddr_writes++;
}

static inline bool xring_pm_st_contains_substr(const char *hay, const char *needle)
{
    if (hay == NULL || needle == NULL || needle[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; hay[i] != '\0'; ++i) {
        size_t j = 0u;
        while (needle[j] != '\0' && hay[i + j] == needle[j]) {
            j++;
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

static inline bool xring_pm_run_core_selftest(xring_pm_selftest_report_t *rep)
{
    if (rep == NULL) {
        return false;
    }
    rep->tsens_ok = false;
    rep->tsens_fence_ok = false;
    rep->vote_fence_ok = false;
    rep->dvfs_ok = false;
    rep->smc_mtpl_ok = false;
    rep->smc_no_mtll_ok = false;
    rep->iopm_overtemp_gated_ok = false;
    rep->snapshot_ok = false;
    rep->passed = 0u;
    rep->total = 8u;

    /* 1 & 2. Tsensor 22-ch decode + hard NS-EL1 0xEB00A000..A2FF fence */
    {
        xring_pm_st_tsens_ctx_t tc;
        for (uint32_t i = 0u; i < 0xC0u; ++i) tc.regs[i] = 0u;
        tc.reads = 0u;
        for (uint32_t ch = 0u; ch < XRING_TSENS_CH_COUNT; ++ch) {
            uint32_t temp = 30u + (ch % 10u);
            tc.regs[ch] = XRING_TSENS_MSG_FAULTN_MASK | ((temp & 0x1FFu) << XRING_TSENS_MSG_TEMP_SHIFT);
        }
        /* Global monitor 0x200: max=39, min=30 */
        tc.regs[XRING_TSENS_MMSG_RO_OFFSET >> 2] = (39u << XRING_TSENS_MMSG_MAX_SHIFT) |
                                                   (30u << XRING_TSENS_MMSG_MIN_SHIFT);
        xring_tsens_snapshot_t ts;
        uint32_t valid = xring_tsens_sample_all(xring_pm_st_tsens_rd32, &tc, &ts);
        rep->tsens_ok = (valid == XRING_TSENS_CH_COUNT) &&
                        (ts.soc_max_c == 39) && (ts.soc_min_c == 30) && !ts.mmsg_mismatch;

        uint32_t prev_reads = tc.reads;
        uint32_t dummy = 0u;
        bool f1 = !xring_tsens_fenced_read32(xring_pm_st_tsens_rd32, &tc, 0x0000u, &dummy);
        bool f2 = !xring_tsens_fenced_read32(xring_pm_st_tsens_rd32, &tc, 0x1FFCu, &dummy);
        bool f3 = !xring_tsens_fenced_read32(xring_pm_st_tsens_rd32, &tc, 0x2300u, &dummy);
        bool f4 = !xring_tsens_fenced_read32(xring_pm_st_tsens_rd32, &tc, 0x2002u, &dummy);
        rep->tsens_fence_ok = f1 && f2 && f3 && f4 && (tc.reads == prev_reads);
    }

    /* 3. Vote Manager write-channel whitelist fence */
    {
        xring_pm_st_vote_ctx_t vc;
        vc.cpu_writes = 0u;
        vc.ddr_writes = 0u;
        vc.forbidden = false;
        vc.last_ddr_max = 0u;
        vc.last_ddr_min = 0u;
        vc.last_cpu3_cap = 0u;
        bool r_vbat = !xring_vote_fenced_write32(xring_pm_st_cpu_wr32, &vc, XRING_VOTE_CTRL_XCTRLCPU,
                                                0u, XRING_XCTRLCPU_CH_VBAT_DROP, XRING_VOTE_M2_MAX,
                                                1000u, 0u, NULL, NULL);
        bool r_ddr_ch0 = !xring_vote_fenced_write32(xring_pm_st_ddr_wr32, &vc, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                                   0u, XRING_DDR_CH_TEMPERATURE, XRING_VOTE_M2_MAX,
                                                   9600u, 0u, NULL, NULL);
        bool r_ddr_ch5 = !xring_vote_fenced_write32(xring_pm_st_ddr_wr32, &vc, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                                   0u, XRING_DDR_CH_DPU, XRING_VOTE_M2_MIN,
                                                   4200u, 0u, NULL, NULL);
        bool r_ddr_lowmax = !xring_vote_fenced_write32(xring_pm_st_ddr_wr32, &vc, XRING_VOTE_CTRL_XCTRLDDR_M2_1,
                                                      0u, XRING_DDR_CH_KERNEL, XRING_VOTE_M2_MAX,
                                                      4200u, 0u, NULL, NULL);
        bool r_lpctrl = !xring_vote_fenced_write32(xring_pm_st_cpu_wr32, &vc, XRING_VOTE_CTRL_LPCTRL,
                                                  0u, 0u, XRING_VOTE_M2_DMD, 100u, 0u, NULL, NULL);
        rep->vote_fence_ok = r_vbat && r_ddr_ch0 && r_ddr_ch5 && r_ddr_lowmax && r_lpctrl &&
                             (vc.cpu_writes == 0u) && (vc.ddr_writes == 0u);
    }

    /* 4. DVFS idle -> 92 C thermal derate -> 70 C release end-to-end */
    {
        xring_pm_st_vote_ctx_t vc;
        vc.cpu_writes = 0u;
        vc.ddr_writes = 0u;
        vc.forbidden = false;
        vc.last_ddr_max = 0u;
        vc.last_ddr_min = 0u;
        vc.last_cpu3_cap = 0u;
        xring_dvfs_state_t dvfs;
        xring_dvfs_init(&dvfs, NULL);
        xring_pm_vote_cache_t cache;
        xring_pm_vote_cache_init(&cache);
        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 0u;
        in.gpu_busy_pm = 0u;
        in.touch_boost_active = false;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 40;
        xring_dvfs_decision_t dec;
        xring_pm_vote_apply_result_t ar;

        bool s1 = xring_dvfs_step(&dvfs, &in, &dec) &&
                  xring_pm_apply_dvfs_decision(xring_pm_st_cpu_wr32, &vc, xring_pm_st_ddr_wr32, &vc,
                                               &dec, false, &cache, &ar) &&
                  (vc.last_ddr_max == 9600u) && (vc.last_ddr_min == 836u);

        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 950u;
        in.gpu_busy_pm = 900u;
        in.soc_temp_c = 92;
        bool s2 = xring_dvfs_step(&dvfs, &in, &dec) &&
                  xring_pm_apply_dvfs_decision(xring_pm_st_cpu_wr32, &vc, xring_pm_st_ddr_wr32, &vc,
                                               &dec, false, &cache, &ar) &&
                  (dec.thermal_cap_pct == 65u) && (vc.last_cpu3_cap == 2198u) && (vc.last_ddr_max == 6400u);

        in.soc_temp_c = 70;
        bool s3 = xring_dvfs_step(&dvfs, &in, &dec) &&
                  xring_pm_apply_dvfs_decision(xring_pm_st_cpu_wr32, &vc, xring_pm_st_ddr_wr32, &vc,
                                               &dec, false, &cache, &ar) &&
                  (dec.thermal_cap_pct == 100u) && (vc.last_cpu3_cap == 0xFFFFu) && (vc.last_ddr_max == 9600u);

        rep->dvfs_ok = s1 && s2 && s3 && !vc.forbidden;
    }

    /* 5 & 6. AppleSMCSensorDispatcher 'mTPL'-only contract & 'mTLL' ban */
    {
        xring_smc_dispatch_stats_t sst;
        xring_smc_dispatch_init(&sst);
        uint64_t cnt = 0ULL;
        uint32_t keys[XRING_SMC_THERMAL_SLOTS];
        uint32_t vals[XRING_SMC_THERMAL_SLOTS];
        uint8_t wr[XRING_SMC_THERMAL_WRITE_BYTES];
        for (uint32_t i = 0u; i < XRING_SMC_THERMAL_WRITE_BYTES; ++i) wr[i] = 0u;
        wr[0] = 1u;
        bool ok0 = xring_smc_dispatch_sel0(&sst, &cnt) && (cnt == 1ULL);
        bool ok1 = xring_smc_dispatch_sel1(&sst, keys);
        bool ok2 = xring_smc_dispatch_sel2(&sst, XRING_THERMAL_LEVEL_MODERATE, 42, vals) &&
                   (vals[0] == XRING_THERMAL_LEVEL_MODERATE);
        bool ok3 = xring_smc_dispatch_sel3(&sst, wr, sizeof(wr));
        wr[0] = 6u;
        bool ok3_rej = !xring_smc_dispatch_sel3(&sst, wr, sizeof(wr));
        rep->smc_mtpl_ok = ok0 && ok1 && ok2 && ok3 && ok3_rej;

        bool clean_keys = xring_smc_keys_are_safe_mtpl_only(keys);
        keys[1] = XRING_SMC_KEY_MTLL_FORBIDDEN;
        bool catch_mtll = !xring_smc_keys_are_safe_mtpl_only(keys);
        rep->smc_no_mtll_ok = clean_keys && catch_mtll;
    }

    /* 7. kIOPMOverTemp hard gate */
    {
        xring_thermal_iopm_state_t ist;
        xring_thermal_iopm_init(&ist);
        xring_thermal_iopm_action_t raw_act;
        xring_pm_iopm_gated_action_t gated;
        xring_thermal_iopm_step(&ist, XRING_THERMAL_LEVEL_SLEEPING, 5000000000ULL, &raw_act);
        xring_pm_gate_iopm_action(&raw_act, true, false, &gated);
        rep->iopm_overtemp_gated_ok = raw_act.should_notify_overtemp &&
                                      (gated.effective_iopm_val == XRING_IOPM_THERMAL_TRAP) &&
                                      !gated.send_overtemp &&
                                      gated.overtemp_suppressed;
    }

    /* 8. Snapshot formatter sanity */
    {
        xring_power_snapshot_t snap;
        xring_power_snapshot_make_qemu_synthetic(&snap);
        char buf[XRING_POWER_SNAPSHOT_TEXT_CAP];
        size_t n = xring_power_snapshot_format(&snap, buf, sizeof(buf));
        rep->snapshot_ok = (n > 200u) && (n <= sizeof(buf)) &&
                           xring_pm_st_contains_substr(buf, "version=1 available=1") &&
                           xring_pm_st_contains_substr(buf, "ddr valid=1 cur_mbps=836");
    }

    rep->passed = (uint32_t)rep->tsens_ok +
                  (uint32_t)rep->tsens_fence_ok +
                  (uint32_t)rep->vote_fence_ok +
                  (uint32_t)rep->dvfs_ok +
                  (uint32_t)rep->smc_mtpl_ok +
                  (uint32_t)rep->smc_no_mtll_ok +
                  (uint32_t)rep->iopm_overtemp_gated_ok +
                  (uint32_t)rep->snapshot_ok;
    return (rep->passed == rep->total);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_PM_BRIDGE_CORE_H */
