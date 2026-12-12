/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringDvfsPolicyV2Core.h — Wave 1.1 Optimized Freestanding C11 XRING O1 DVFS Policy Core
 *
 * Built strictly in isolated work/wave1-pm/ (leaving Phase-0 XringDvfsPolicyCore.h untouched),
 * incorporating real XRING O1 silicon measurements (2026-12-05 live boot_b telemetry) and
 * verified HyperOS O1 init.O1_asic.rc xres energy-efficiency knees:
 *   1. Eliminates the 16 ms single-spike ratchet bug via fast-rise / smooth-fall EWMA load
 *      filtering + smooth 3-window (48 ms) step-down decay.
 *   2. Dual-slope HyperOS O1 OEM efficiency knees (init.O1_asic.rc L375-487):
 *        - A520  (c0): knee 1037 MHz, target_load 90% below knee / 98% above knee
 *        - A725L (c1): knee 1363 MHz, target_load 90% below knee / 95% above knee
 *        - A725H (c2): knee 2544 MHz, target_load 90% below knee / 95% above knee
 *        - X925  (c3): knee 2794 MHz, target_load 95% below knee / 98% above knee
 *      Prevents moderate background loads from sitting on the high-voltage V/f cliff.
 *   3. Decoupled L3 and LPDDR5T scaling: E-cluster background activity weighted 0.5x for L3
 *      and 0.25x for LPDDR5T so E-core daemon chatter cannot pin L3=1594 MHz / DDR=9600 Mbps.
 *      Strictly maintains DDR CH1 MAX=9600 (unless >=90 C thermal cap 6400/4200).
 *   4. Proactive gentle thermal ramp starting at 75 C with 2 C release hysteresis:
 *        <75 C: 100%, 75..79 C: 92%, 80..84 C: 85% (OEM knee), 85..89 C: 75%,
 *        90..94 C: 65%..50% (+ DDR 6400), >=95 C: 50% (+ DDR 4200).
 */
#ifndef XRING_DVFS_POLICY_V2_CORE_H
#define XRING_DVFS_POLICY_V2_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringDvfsPolicyCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_DVFS_V2_DECAY_WINDOWS       3u   /* 3 x 16 ms = 48 ms smooth step-down */
#define XRING_DVFS_V2_SOFT_L0_C           75   /* 92% proactive soft ceiling */
#define XRING_DVFS_V2_SOFT_L1_C           80   /* 85% OEM efficiency knee ceiling */
#define XRING_DVFS_V2_DERATE_L1_C         85   /* 75% moderate thermal ceiling */
#define XRING_DVFS_V2_DERATE_L2_C         90   /* 65%..50% + DDR 6400 */
#define XRING_DVFS_V2_DERATE_L3_C         95   /* 50% + DDR 4200 */
#define XRING_DVFS_V2_THERM_HYST_C        2    /* 2 C release hysteresis prevents oscillation */

/* OEM HyperOS O1 (init.O1_asic.rc) dual-slope cluster knee parameters */
typedef struct {
    uint32_t knee_mhz;
    uint32_t low_target_pm;   /* target load (per mille) below/at knee (e.g. 900 = 90%) */
    uint32_t high_target_pm;  /* target load (per mille) above knee (e.g. 950/980) */
    uint32_t hispeed_busy_pm; /* sustained busy required to jump straight above knee */
    uint32_t step_down_max;   /* max OPP steps dropped per decay event */
} xring_dvfs_v2_cluster_tune_t;

typedef struct {
    xring_dvfs_config_t cfg;
    uint32_t cpu_idx[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cpu_down_win[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cpu_ewma_pm[XRING_DVFS_CLUSTER_COUNT];
    uint32_t cpu_high_streak[XRING_DVFS_CLUSTER_COUNT];
    uint32_t l3_idx;
    uint32_t l3_down_win;
    uint32_t gpu_idx;
    uint32_t gpu_down_win;
    uint32_t gpu_ewma_pm;
    uint32_t ddr_min_idx;
    uint32_t ddr_down_win;
    uint32_t active_cap_pct;
    bool     turbo_thermal_latched;
    uint32_t windows_elapsed;
} xring_dvfs_v2_state_t;

static inline xring_dvfs_v2_cluster_tune_t xring_dvfs_v2_cluster_tune(uint32_t cluster)
{
    static const xring_dvfs_v2_cluster_tune_t k_tune[XRING_DVFS_CLUSTER_COUNT] = {
        /* c0 A520  */ { 1037u, 900u, 980u, 980u, 2u },
        /* c1 A725L */ { 1363u, 900u, 950u, 950u, 2u },
        /* c2 A725H */ { 2544u, 900u, 950u, 950u, 3u },
        /* c3 X925  */ { 2794u, 950u, 980u, 980u, 2u },
    };
    return (cluster < XRING_DVFS_CLUSTER_COUNT) ? k_tune[cluster] : k_tune[0];
}

static inline void xring_dvfs_v2_init(xring_dvfs_v2_state_t *st, const xring_dvfs_config_t *cfg)
{
    if (st == NULL) {
        return;
    }
    st->cfg = (cfg != NULL) ? *cfg : xring_dvfs_config_default();
    if (cfg == NULL) {
        st->cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    }
    if (st->cfg.decay_windows == 0u) {
        st->cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    }
    if (st->cfg.frame_floor_pct > 100u) {
        st->cfg.frame_floor_pct = 100u;
    }
    if (st->cfg.turbo_resume_c >= st->cfg.turbo_trip_c) {
        st->cfg.turbo_resume_c = st->cfg.turbo_trip_c - 1;
    }
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        st->cpu_idx[c] = 0u;
        st->cpu_down_win[c] = 0u;
        st->cpu_ewma_pm[c] = 0u;
        st->cpu_high_streak[c] = 0u;
    }
    st->l3_idx = 0u;
    st->l3_down_win = 0u;
    st->gpu_idx = 0u;
    st->gpu_down_win = 0u;
    st->gpu_ewma_pm = 0u;
    st->ddr_min_idx = 0u;
    st->ddr_down_win = 0u;
    st->active_cap_pct = 100u;
    st->turbo_thermal_latched = false;
    st->windows_elapsed = 0u;
}

/*
 * Asymmetric EWMA load filter:
 *   - Rising:  50% new + 50% prev (snappy ramp within 1-2 windows = 16-32 ms, immune to single glitch)
 *   - Falling: 25% new + 75% prev (smooth decay, prevents abrupt jitter while allowing steady drop)
 */
static inline uint32_t xring_dvfs_v2_update_ewma(uint32_t prev_pm, uint32_t cur_pm, bool first_sample)
{
    if (cur_pm > XRING_DVFS_BUSY_PM_MAX) {
        cur_pm = XRING_DVFS_BUSY_PM_MAX;
    }
    if (first_sample) {
        return cur_pm;
    }
    if (cur_pm >= prev_pm) {
        return (cur_pm + prev_pm + 1u) >> 1;
    }
    return (prev_pm * 3u + cur_pm) >> 2;
}

/*
 * Proactive smooth thermal ceiling with 2 C release hysteresis:
 *   - Tightens immediately when temperature crosses a band upward.
 *   - Only relaxes upward once temperature falls at least 2 C below the band trip point.
 */
static inline uint32_t xring_dvfs_v2_eval_thermal_cap_pct(
    uint32_t prev_cap_pct,
    bool thermal_valid,
    int32_t soc_temp_c,
    bool over_temp)
{
    if (!thermal_valid) {
        return over_temp ? 75u : 100u;
    }

    /* Raw ceiling for current temperature */
    uint32_t raw = 100u;
    if (soc_temp_c >= XRING_DVFS_V2_DERATE_L3_C) {
        raw = 50u;
    } else if (soc_temp_c >= XRING_DVFS_V2_DERATE_L2_C) {
        uint32_t dt = (uint32_t)(soc_temp_c - XRING_DVFS_V2_DERATE_L2_C);
        raw = 65u - (dt * 15u) / 5u;
    } else if (soc_temp_c >= XRING_DVFS_V2_DERATE_L1_C) {
        raw = 75u;
    } else if (soc_temp_c >= XRING_DVFS_V2_SOFT_L1_C) {
        raw = 85u;
    } else if (soc_temp_c >= XRING_DVFS_V2_SOFT_L0_C) {
        raw = 92u;
    }
    if (over_temp && raw > 75u) {
        raw = 75u;
    }

    /* Immediate tightening (zero lag) */
    if (raw <= prev_cap_pct) {
        return raw;
    }

    /* Hysteretic relaxation: release once temp <= trip - 2 C (i.e. rel_t <= trip) */
    const int32_t rel_t = soc_temp_c + XRING_DVFS_V2_THERM_HYST_C;
    uint32_t relax_cap = 100u;
    if (rel_t > XRING_DVFS_V2_DERATE_L3_C) {
        relax_cap = 50u;
    } else if (rel_t > XRING_DVFS_V2_DERATE_L2_C) {
        uint32_t dt = (uint32_t)(rel_t - XRING_DVFS_V2_DERATE_L2_C);
        relax_cap = 65u - (dt * 15u) / 5u;
    } else if (rel_t > XRING_DVFS_V2_DERATE_L1_C) {
        relax_cap = 75u;
    } else if (rel_t > XRING_DVFS_V2_SOFT_L1_C) {
        relax_cap = 85u;
    } else if (rel_t > XRING_DVFS_V2_SOFT_L0_C) {
        relax_cap = 92u;
    }
    if (over_temp && relax_cap > 75u) {
        relax_cap = 75u;
    }
    return (relax_cap > prev_cap_pct) ? relax_cap : prev_cap_pct;
}

/* Smooth hysteresis transition: immediate upshift & hard-cap drop, bounded step-down after decay_windows */
static inline void xring_dvfs_v2_apply_hysteresis(
    uint32_t *cur_idx,
    uint32_t *down_win,
    uint32_t want_idx,
    uint32_t hard_cap_idx,
    uint32_t decay_windows,
    uint32_t step_down_max)
{
    if (want_idx > hard_cap_idx) {
        want_idx = hard_cap_idx;
    }
    if (want_idx > *cur_idx) {
        *cur_idx = want_idx;
        *down_win = 0u;
    } else if (*cur_idx > hard_cap_idx) {
        *cur_idx = hard_cap_idx;
        *down_win = 0u;
    } else if (want_idx < *cur_idx) {
        (*down_win)++;
        if (*down_win >= decay_windows) {
            uint32_t diff = *cur_idx - want_idx;
            if (step_down_max > 0u && diff > step_down_max) {
                *cur_idx -= step_down_max;
            } else {
                *cur_idx = want_idx;
            }
            *down_win = 0u;
        }
    } else {
        *down_win = 0u;
    }
}

/* Execute one Wave 1.1 16 ms closed-loop DVFS step */
static inline bool xring_dvfs_v2_step(
    xring_dvfs_v2_state_t *st,
    const xring_dvfs_input_t *in,
    xring_dvfs_decision_t *out)
{
    if (st == NULL || in == NULL || out == NULL) {
        return false;
    }
    static const uint8_t k_cluster_first[XRING_DVFS_CLUSTER_COUNT] = { 0u, 2u, 4u, 8u };
    static const uint8_t k_cluster_count[XRING_DVFS_CLUSTER_COUNT] = { 2u, 2u, 4u, 2u };
    const bool first_win = (st->windows_elapsed == 0u);

    uint32_t raw_cluster_busy[XRING_DVFS_CLUSTER_COUNT] = { 0u, 0u, 0u, 0u };
    uint32_t eff_cluster_busy[XRING_DVFS_CLUSTER_COUNT] = { 0u, 0u, 0u, 0u };
    uint32_t e_sum_busy = 0u;
    uint32_t p_sum_busy = 0u;

    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t max_b = 0u;
        for (uint32_t i = 0u; i < k_cluster_count[c]; ++i) {
            uint32_t b = in->cpu_busy_pm[k_cluster_first[c] + i];
            if (b > XRING_DVFS_BUSY_PM_MAX) {
                b = XRING_DVFS_BUSY_PM_MAX;
            }
            if (c < 2u) {
                e_sum_busy += b;
            } else {
                p_sum_busy += b;
            }
            if (b > max_b) {
                max_b = b;
            }
        }
        raw_cluster_busy[c] = max_b;
        st->cpu_ewma_pm[c] = xring_dvfs_v2_update_ewma(st->cpu_ewma_pm[c], max_b, first_win);
        eff_cluster_busy[c] = st->cpu_ewma_pm[c];
        out->cluster_busy_pm[c] = st->cpu_ewma_pm[c];
    }

    uint32_t raw_gpu_busy = in->gpu_busy_pm;
    if (raw_gpu_busy > XRING_DVFS_BUSY_PM_MAX) {
        raw_gpu_busy = XRING_DVFS_BUSY_PM_MAX;
    }
    st->gpu_ewma_pm = xring_dvfs_v2_update_ewma(st->gpu_ewma_pm, raw_gpu_busy, first_win);
    const uint32_t gpu_busy = (raw_gpu_busy > st->gpu_ewma_pm) ? raw_gpu_busy : st->gpu_ewma_pm;

    /* Turbo thermal latch (strictly OFF unless explicitly opted in & cool) */
    if (!in->thermal_valid || in->over_temp || in->soc_temp_c >= st->cfg.turbo_trip_c) {
        st->turbo_thermal_latched = true;
    } else if (st->turbo_thermal_latched && in->soc_temp_c <= st->cfg.turbo_resume_c) {
        st->turbo_thermal_latched = false;
    }

    const uint32_t cap_pct = xring_dvfs_v2_eval_thermal_cap_pct(
        st->active_cap_pct, in->thermal_valid, in->soc_temp_c, in->over_temp);
    st->active_cap_pct = cap_pct;
    out->thermal_cap_pct = cap_pct;

    const bool turbo_admitted = st->cfg.turbo_enabled &&
                                in->thermal_valid &&
                                !in->over_temp &&
                                !st->turbo_thermal_latched &&
                                (cap_pct == 100u);
    out->turbo_admitted = turbo_admitted;

    /* 1. 4-Cluster CPU DVFS with OEM HyperOS dual-slope knees */
    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t nt_cnt = 0u, tot_cnt = 0u;
        const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt_cnt, &tot_cnt);
        const uint32_t nt_max_idx = nt_cnt - 1u;
        const uint32_t cur_mhz = opps[st->cpu_idx[c]];
        const xring_dvfs_v2_cluster_tune_t tune = xring_dvfs_v2_cluster_tune(c);
        const uint32_t knee_idx = xring_dvfs_pick_opp_le(opps, nt_cnt, tune.knee_mhz);

        if (raw_cluster_busy[c] >= tune.hispeed_busy_pm) {
            if (st->cpu_high_streak[c] < 16u) st->cpu_high_streak[c]++;
        } else {
            st->cpu_high_streak[c] = 0u;
        }

        /* Effective load for frequency sizing: EWMA prevents 1-window spike ratcheting */
        const uint32_t load_pm = eff_cluster_busy[c];
        const uint32_t target_pm = (cur_mhz > tune.knee_mhz) ? tune.high_target_pm : tune.low_target_pm;

        uint32_t want = 0u;
        if (st->cpu_high_streak[c] >= 2u && load_pm >= tune.high_target_pm) {
            /* Sustained heavy burst >= 32 ms -> allow full non-turbo max */
            want = nt_max_idx;
        } else {
            uint32_t need = (uint32_t)(((uint64_t)cur_mhz * (uint64_t)load_pm) / (uint64_t)target_pm);
            want = xring_dvfs_pick_opp_ge(opps, nt_cnt, need);
            /* Enforce OEM efficiency knee unless sustained load exceeds high_target_pm */
            if (want > knee_idx && load_pm < tune.high_target_pm) {
                want = knee_idx;
            }
        }

        /* Frame boost: OEM scroll/render mid-tier floor (never climbs above knee) */
        if (in->frame_boost_active) {
            uint32_t fl_mhz = (uint32_t)(((uint64_t)opps[knee_idx] * (uint64_t)st->cfg.frame_floor_pct) / 100ULL);
            uint32_t fl_idx = xring_dvfs_pick_opp_ge(opps, nt_cnt, fl_mhz);
            if (fl_idx > want) want = fl_idx;
        }

        /* Touch boost: snap to OEM efficiency knee (snappy 120 Hz UI, avoids X925 3398 MHz cliff) */
        if (in->touch_boost_active) {
            if (knee_idx > want) {
                want = knee_idx;
            }
        }

        /* Thermal ceiling */
        uint32_t hard_cap_idx = nt_max_idx;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)opps[nt_max_idx] * (uint64_t)cap_pct) / 100ULL);
            hard_cap_idx = xring_dvfs_pick_opp_le(opps, nt_cnt, cap_mhz);
        }

        /* Gated X925 turbo (only if opted in, cool, AND sustained >= 980 pm busy) */
        if (c == 3u && turbo_admitted && st->cpu_high_streak[3] >= 2u && load_pm >= 950u) {
            hard_cap_idx = XRING_OPP_CPU3_TURBO_IDX;
            want = XRING_OPP_CPU3_TURBO_IDX;
        }

        xring_dvfs_v2_apply_hysteresis(&st->cpu_idx[c], &st->cpu_down_win[c],
                                       want, hard_cap_idx, st->cfg.decay_windows, tune.step_down_max);
        out->cpu_idx[c] = st->cpu_idx[c];
        out->cpu_mhz[c] = opps[st->cpu_idx[c]];
    }
    out->turbo_active = (st->cpu_idx[3] == XRING_OPP_CPU3_TURBO_IDX);

    /* 2. L3 / DSU DVFS (239..1594 MHz): P-cluster driven, E-cluster weighted 0.5x */
    {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        uint32_t p_peak = (eff_cluster_busy[2] > eff_cluster_busy[3]) ? eff_cluster_busy[2] : eff_cluster_busy[3];
        uint32_t e_peak = (eff_cluster_busy[0] > eff_cluster_busy[1]) ? eff_cluster_busy[0] : eff_cluster_busy[1];
        uint32_t eff_l3_busy = (p_peak > (e_peak >> 1)) ? p_peak : (e_peak >> 1);

        uint32_t want_l3 = 0u;
        if (eff_l3_busy >= 920u) {
            want_l3 = l3_cnt - 1u;
        } else {
            uint32_t need_l3 = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)eff_l3_busy) / 1000ULL);
            want_l3 = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, need_l3);
        }
        if (in->touch_boost_active || in->frame_boost_active) {
            uint32_t ui_l3 = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, 768u); /* OEM HyperOS scroll L3 floor */
            if (ui_l3 > want_l3) want_l3 = ui_l3;
        }
        uint32_t l3_cap_idx = l3_cnt - 1u;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
            l3_cap_idx = xring_dvfs_pick_opp_le(l3_opps, l3_cnt, cap_mhz);
        }
        xring_dvfs_v2_apply_hysteresis(&st->l3_idx, &st->l3_down_win, want_l3, l3_cap_idx, st->cfg.decay_windows, 2u);
        out->l3_mhz = l3_opps[st->l3_idx];
    }

    /* 3. Mali G925 GPU DVFS (209..1200 MHz) */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        uint32_t want_gpu = 0u;
        if (gpu_busy >= 900u) {
            want_gpu = gpu_cnt - 1u;
        } else {
            uint32_t need_gpu = (uint32_t)(((uint64_t)gpu_opps[st->gpu_idx] * (uint64_t)gpu_busy) / 850ULL);
            want_gpu = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, need_gpu);
        }
        if (in->frame_boost_active) {
            uint32_t frame_gpu_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, 442u);
            if (frame_gpu_idx > want_gpu) want_gpu = frame_gpu_idx;
        }
        uint32_t gpu_cap_idx = gpu_cnt - 1u;
        if (cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)gpu_opps[gpu_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
            gpu_cap_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, cap_mhz);
        }
        xring_dvfs_v2_apply_hysteresis(&st->gpu_idx, &st->gpu_down_win, want_gpu, gpu_cap_idx, st->cfg.decay_windows, 2u);
        out->gpu_mhz = gpu_opps[st->gpu_idx];
    }

    /* 4. LPDDR5T DVFS (836..9600 Mbps): P-cluster + GPU weighted MIN; MAX stays 9600 unless >=90 C thermal cap */
    {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        bool ddr_therm_cap = false;
        uint32_t ddr_max_mbps = XRING_DVFS_DDR_MAX_MBPS;

        if (in->thermal_valid && in->soc_temp_c >= XRING_DVFS_V2_DERATE_L3_C) {
            ddr_therm_cap = true;
            ddr_max_mbps = XRING_DVFS_DDR_THERM_L3_MBPS; /* 4200 Mbps */
        } else if ((in->thermal_valid && in->soc_temp_c >= XRING_DVFS_V2_DERATE_L2_C) || in->over_temp) {
            ddr_therm_cap = true;
            ddr_max_mbps = XRING_DVFS_DDR_THERM_L2_MBPS; /* 6400 Mbps */
        }

        /* Weighted memory demand: E-core activity weighted 0.25x so E-core daemons do not pin DDR=9600 */
        const uint32_t mem_score = p_sum_busy + (e_sum_busy >> 2);
        uint32_t want_ddr = 0u; /* idle floor = 836 Mbps */
        if (gpu_busy >= 800u || eff_cluster_busy[3] >= 900u || mem_score >= 4200u) {
            want_ddr = ddr_cnt - 1u; /* 9600 Mbps */
        } else if (gpu_busy >= 550u || eff_cluster_busy[3] >= 650u || mem_score >= 3000u) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 6400u);
        } else if (in->touch_boost_active || in->frame_boost_active || gpu_busy >= 250u ||
                   eff_cluster_busy[2] >= 700u || mem_score >= 1800u) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 4200u);
        } else if (gpu_busy >= 100u || eff_cluster_busy[2] >= 250u || eff_cluster_busy[3] >= 200u ||
                   mem_score >= 600u) {
            want_ddr = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, 2133u);
        }

        uint32_t ddr_cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, ddr_max_mbps);
        xring_dvfs_v2_apply_hysteresis(&st->ddr_min_idx, &st->ddr_down_win, want_ddr, ddr_cap_idx, st->cfg.decay_windows, 2u);

        out->ddr_thermal_cap_active = ddr_therm_cap;
        out->ddr_max_mbps = ddr_max_mbps;
        out->ddr_min_mbps = ddr_opps[st->ddr_min_idx];
    }

    st->windows_elapsed++;
    return xring_dvfs_decision_check_invariants(out);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_DVFS_POLICY_V2_CORE_H */
