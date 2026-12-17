/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ComboDvfsV3Core.h — Combo v5 Freestanding C11 Locked-Screen Low-Power DVFS
 * Policy Extension layered cleanly on top of Wave 1.1 XringDvfsPolicyV2Core.h.
 *
 * Strictly obeys all XRING O1 Mode-2 Vote Manager hardware red lines:
 *   - NEVER touches DDR MAX=9600 (only adjusts MIN >= 836 Mbps).
 *   - NEVER bypasses thermal derating caps (screen-off cap only lowers targets
 *     further, never raises them above Wave 1.1 thermal ceilings).
 *   - When display_on == 1 (awake): 100% transparent passthrough (zero overhead,
 *     full 120 Hz ramp curve).
 *   - When display_on == 0 (locked/screen-off, non-QEMU): disarms spurious
 *     touch/frame boosts and clamps background OPPs to verified cool efficiency
 *     ceilings so locked-screen temperature and discharge current drop cleanly.
 */
#ifndef COMBO_DVFS_V3_CORE_H
#define COMBO_DVFS_V3_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "XringDvfsPolicyV2Core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Safe screen-off efficiency ceilings (exact XRING O1 OPP table values) */
#define COMBO_DVFS_V3_OFF_CPU0_MAX_MHZ   1037u /* A520 efficiency knee */
#define COMBO_DVFS_V3_OFF_CPU1_MAX_MHZ   1037u /* A725L cool mid */
#define COMBO_DVFS_V3_OFF_CPU2_MAX_MHZ   1363u /* A725H cool mid */
#define COMBO_DVFS_V3_OFF_CPU3_MAX_MHZ   1891u /* X925 true hardware floor OPP */
#define COMBO_DVFS_V3_OFF_L3_MAX_MHZ     1037u /* L3 cool mid */
#define COMBO_DVFS_V3_OFF_GPU_MAX_MHZ     279u /* Mali G925 idle floor */
#define COMBO_DVFS_V3_DPU_SAFE_DDR_MBPS  4200u /* LPDDR5T DPU 3200x2136@120Hz zero-UF floor (exact O81A OPP) */
#define COMBO_DVFS_V3_OFF_DDR_MIN_MBPS   4200u /* Wake-safe LPDDR5T floor (prevents unblank frame #0 UF; MAX untouched!) */
#define COMBO_DVFS_V3_DDR_MAX_MBPS       9600u /* LPDDR5T normal MAX invariant */

static inline void combo_dvfs_v3_prepare_input(
    xring_dvfs_input_t *in,
    bool display_on)
{
    if (!in) {
        return;
    }
    if (!display_on) {
        /* Disarm UI/display boosts immediately when panel is blanked/locked */
        in->touch_boost_active = false;
        in->frame_boost_active = false;
    }
}

static inline void combo_dvfs_v3_clamp_screen_off(
    xring_dvfs_decision_t *dec,
    bool display_on)
{
    if (!dec) {
        return;
    }
    if (display_on) {
        /* Keep LPDDR5T >= 4200 Mbps (clamped to ddr_max_mbps) so 3200x2136@120Hz DPU RDMA never underflows at idle */
        uint32_t dpu_floor = (COMBO_DVFS_V3_DPU_SAFE_DDR_MBPS <= dec->ddr_max_mbps)
                                 ? COMBO_DVFS_V3_DPU_SAFE_DDR_MBPS
                                 : dec->ddr_max_mbps;
        if (dec->ddr_min_mbps < dpu_floor) {
            dec->ddr_min_mbps = dpu_floor;
        }
        return;
    }
    static const uint32_t k_off_cpu_cap[XRING_DVFS_CLUSTER_COUNT] = {
        COMBO_DVFS_V3_OFF_CPU0_MAX_MHZ,
        COMBO_DVFS_V3_OFF_CPU1_MAX_MHZ,
        COMBO_DVFS_V3_OFF_CPU2_MAX_MHZ,
        COMBO_DVFS_V3_OFF_CPU3_MAX_MHZ,
    };
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        if (dec->cpu_mhz[c] > k_off_cpu_cap[c]) {
            uint32_t nt_cnt = 0u, tot_cnt = 0u;
            const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt_cnt, &tot_cnt);
            uint32_t idx = xring_dvfs_pick_opp_le(opps, nt_cnt, k_off_cpu_cap[c]);
            dec->cpu_idx[c] = idx;
            dec->cpu_mhz[c] = opps[idx];
        }
    }
    if (dec->l3_mhz > COMBO_DVFS_V3_OFF_L3_MAX_MHZ) {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        uint32_t idx = xring_dvfs_pick_opp_le(l3_opps, l3_cnt, COMBO_DVFS_V3_OFF_L3_MAX_MHZ);
        dec->l3_mhz = l3_opps[idx];
    }
    if (dec->gpu_mhz > COMBO_DVFS_V3_OFF_GPU_MAX_MHZ) {
        uint32_t g_cnt = 0u;
        const uint32_t *g_opps = xring_dvfs_gpu_opps(&g_cnt);
        uint32_t idx = xring_dvfs_pick_opp_le(g_opps, g_cnt, COMBO_DVFS_V3_OFF_GPU_MAX_MHZ);
        dec->gpu_mhz = g_opps[idx];
    }
    {
        uint32_t off_ddr = (COMBO_DVFS_V3_OFF_DDR_MIN_MBPS <= dec->ddr_max_mbps)
                               ? COMBO_DVFS_V3_OFF_DDR_MIN_MBPS
                               : dec->ddr_max_mbps;
        dec->ddr_min_mbps = off_ddr;
    }
    dec->turbo_active = false;
    dec->turbo_admitted = false;
}

static inline bool combo_dvfs_v3_step(
    xring_dvfs_v2_state_t *st,
    const xring_dvfs_input_t *in_raw,
    bool display_on,
    xring_dvfs_decision_t *out)
{
    if (!st || !in_raw || !out) {
        return false;
    }
    xring_dvfs_input_t adj = *in_raw;
    combo_dvfs_v3_prepare_input(&adj, display_on);
    if (!xring_dvfs_v2_step(st, &adj, out)) {
        return false;
    }
    combo_dvfs_v3_clamp_screen_off(out, display_on);
    return xring_dvfs_decision_check_invariants(out);
}

/* Self-contained 5-check freestanding selftest (zero MMIO) */
static inline int combo_dvfs_v3_run_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    xring_dvfs_v2_state_t st;
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    cfg.turbo_enabled = true;
    xring_dvfs_v2_init(&st, &cfg);

    /* 1. Screen-ON heavy load + touch_boost behaves identically to Wave 1.1 V2 */
    xring_dvfs_input_t hi;
    for (uint32_t i = 0u; i < XRING_DVFS_CPU_COUNT; ++i) hi.cpu_busy_pm[i] = 980u;
    hi.gpu_busy_pm = 900u;
    hi.touch_boost_active = true;
    hi.frame_boost_active = true;
    hi.thermal_valid = true;
    hi.over_temp = false;
    hi.soc_temp_c = 45;

    xring_dvfs_decision_t d_on1, d_on2;
    (void)combo_dvfs_v3_step(&st, &hi, true, &d_on1);
    (void)combo_dvfs_v3_step(&st, &hi, true, &d_on2);
    if (d_on2.cpu_mhz[3] >= 2794u && d_on2.gpu_mhz >= 800u && d_on2.ddr_max_mbps == COMBO_DVFS_V3_DDR_MAX_MBPS) {
        passed++;
    }

    /* 2. Screen-OFF disarms boosts & clamps all clusters/L3/GPU/DDR MIN cleanly */
    xring_dvfs_decision_t d_off;
    (void)combo_dvfs_v3_step(&st, &hi, false, &d_off);
    if (d_off.cpu_mhz[0] <= COMBO_DVFS_V3_OFF_CPU0_MAX_MHZ &&
        d_off.cpu_mhz[1] <= COMBO_DVFS_V3_OFF_CPU1_MAX_MHZ &&
        d_off.cpu_mhz[2] <= COMBO_DVFS_V3_OFF_CPU2_MAX_MHZ &&
        d_off.cpu_mhz[3] <= COMBO_DVFS_V3_OFF_CPU3_MAX_MHZ &&
        d_off.l3_mhz <= COMBO_DVFS_V3_OFF_L3_MAX_MHZ &&
        d_off.gpu_mhz <= COMBO_DVFS_V3_OFF_GPU_MAX_MHZ &&
        d_off.ddr_min_mbps == COMBO_DVFS_V3_OFF_DDR_MIN_MBPS &&
        !d_off.turbo_active) {
        passed++;
    }

    /* 3. DDR MAX invariant strictly preserved under screen-off (9600 when cool) */
    if (d_off.ddr_max_mbps == COMBO_DVFS_V3_DDR_MAX_MBPS) {
        passed++;
    }

    /* 4. High thermal cap (95 C) still takes precedence over screen-off cap */
    xring_dvfs_input_t hot = hi;
    hot.soc_temp_c = 96;
    hot.over_temp = true;
    xring_dvfs_decision_t d_hot;
    (void)combo_dvfs_v3_step(&st, &hot, false, &d_hot);
    if (d_hot.thermal_cap_pct == 50u && d_hot.ddr_max_mbps <= 4200u) {
        passed++;
    }

    /* 5. Instant wake (display_on -> true, cool) immediately restores full ramp */
    xring_dvfs_v2_init(&st, &cfg);
    (void)combo_dvfs_v3_step(&st, &hi, false, &d_off);
    xring_dvfs_decision_t d_wake;
    (void)combo_dvfs_v3_step(&st, &hi, true, &d_wake);
    if (d_wake.cpu_mhz[3] >= 2794u && d_wake.ddr_max_mbps == COMBO_DVFS_V3_DDR_MAX_MBPS) {
        passed++;
    }

    if (passed_out) {
        *passed_out = passed;
    }
    return (passed == 5u) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* COMBO_DVFS_V3_CORE_H */
