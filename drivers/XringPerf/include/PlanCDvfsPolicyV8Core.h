/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV8Core.h
 *
 * Freestanding pure-C11 Wave 2.3 extension over PlanCDvfsPolicyV7Core.h for
 * 120 Hz inertial scrolling & animation smoothness on XRING O1 (`violin`).
 *
 * Live Silicon Root Cause Solved (`usb-live.log` t=170,190,770,790,800,820):
 *   During active 120 Hz inertial/momentum scrolling (76-94 FPS, 1,000-1,323
 *   Mali submits / 10s, 1.1-2.1 s Mali busy / 10s) after `kTouchBoostNs`
 *   (250 ms) expires on finger lift:
 *     - V7's `frame_boost_active` held GPU at only 442 MHz and DDR at 4200 Mbps.
 *     - When a 16 ms window saw 1 frame / 300-550 pm GPU busy, V7 downclocked
 *       GPU all the way to 279 MHz and DDR to 4200 Mbps mid-scroll, causing
 *       multi-ms stalls on the next Liquid Glass / blur frame.
 *
 * Surgical Fix:
 *   1. Sustained high-FPS burst detector (`PlanCV8ScrollBurstState`):
 *        - Triggers ONLY on genuine >60 FPS UI bursts (`frm_delta >= 2` in 16 ms,
 *          OR `frm_delta >= 1` for >= 3 consecutive 16 ms windows, OR touch-boost
 *          coupled with active frames/submits).
 *        - NEVER triggers on idle (0 FPS) or low-rate status/clock ticks (1-20 FPS).
 *        - Holds for 5 windows (80 ms) across brief inter-frame lulls, then decays
 *          cleanly to 0 so idle power remains 100% identical to Wave 2.2
 *          (GPU 209-279 MHz, CPU0 334 MHz, DDR 4200 Mbps).
 *   2. During active `scroll_burst_active` (strictly gated by `!screen_off`,
 *      `!out->ddr_thermal_cap_active`, and `out->thermal_cap_pct >= 85u`):
 *        - GPU floor = 672 MHz efficiency knee (matches touch boost).
 *        - DDR floor = 6400 Mbps (sustains 3200x2136x120Hz DPU + Mali G925).
 *        - L3 floor  = 768 MHz.
 *      Also syncs `st->{gpu_idx,ddr_min_idx,l3_idx}` so V7 hysteresis steps down
 *      smoothly back to idle when the scroll ends.
 *   3. Touch-boost hold extended 250 ms -> 400 ms (`PLANC_V8_TOUCH_BOOST_NS`) to
 *      bridge finger-lift smoothly into inertial momentum scroll.
 *
 * Red Lines Preserved 100%:
 *   - Includes `PlanCDvfsPolicyV7Core.h` verbatim (8/8 V7 selftest untouched).
 *   - DDR MAX=9600, thermal derating caps, screen-off caps, idle floors intact.
 *   - Live A/B knob `perf120.scroll_dvfs` (`0` reverts identically to V7).
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V8_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V8_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV7Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V8                1u
#define PLANC_PM_V8_SELFTEST_COUNT          6u

#define PLANC_V8_TOUCH_BOOST_NS             400000000ULL /* 400 ms flick-to-scroll bridge */
#define PLANC_V8_BURST_STREAK_ENTER         3u           /* 3 consecutive 16 ms active windows (~>=60 FPS) */
#define PLANC_V8_BURST_HOLD_WINDOWS         5u           /* 80 ms coast across brief lulls */
#define PLANC_V8_BURST_GPU_FLOOR_MHZ        672u         /* XRING O1 GPU efficiency knee */
#define PLANC_V8_BURST_DDR_FLOOR_MBPS       6400u        /* 120 Hz DPU + Mali bandwidth floor */
#define PLANC_V8_BURST_L3_FLOOR_MHZ         768u         /* L3 floor for backboardd/Mali */
#define PLANC_V8_MIN_THERM_CAP_PCT          85u          /* disable scroll floors under HOT/DERATE_L1+ (<85%) */

typedef struct PlanCV8ScrollBurstState {
    uint32_t consec_frame_windows;
    uint32_t hold_windows;
    bool     active;
    uint64_t active_ticks;
    uint64_t enter_count;
} PlanCV8ScrollBurstState;

static inline void planc_v8_scroll_burst_init(PlanCV8ScrollBurstState *st)
{
    if (!st) {
        return;
    }
    st->consec_frame_windows = 0u;
    st->hold_windows = 0u;
    st->active = false;
    st->active_ticks = 0ULL;
    st->enter_count = 0ULL;
}

static inline bool planc_v8_scroll_burst_step(
    PlanCV8ScrollBurstState *st,
    uint32_t frm_delta,
    uint32_t sub_delta,
    bool touch_boost_active,
    bool screen_off,
    bool scroll_dvfs_enabled)
{
    if (!st) {
        return false;
    }
    if (screen_off || !scroll_dvfs_enabled) {
        st->consec_frame_windows = 0u;
        st->hold_windows = 0u;
        st->active = false;
        return false;
    }

    const bool was_active = st->active;
    bool triggered = false;

    if (frm_delta >= 2u) {
        /* >= 2 frames in a single 16 ms window (>= 62.5 FPS): unambiguous 120 Hz animation */
        if (st->consec_frame_windows < 64u) {
            st->consec_frame_windows++;
        }
        triggered = true;
    } else if (frm_delta >= 1u) {
        if (st->consec_frame_windows < 64u) {
            st->consec_frame_windows++;
        }
        if (st->consec_frame_windows >= PLANC_V8_BURST_STREAK_ENTER ||
            touch_boost_active || was_active) {
            triggered = true;
        }
    } else {
        st->consec_frame_windows = 0u;
        if (touch_boost_active && sub_delta >= 2u) {
            triggered = true;
        }
    }

    if (triggered) {
        st->hold_windows = PLANC_V8_BURST_HOLD_WINDOWS;
        st->active = true;
        if (!was_active) {
            st->enter_count++;
        }
    } else if (st->hold_windows > 0u) {
        st->hold_windows--;
        st->active = (st->hold_windows > 0u);
    } else {
        st->active = false;
    }

    if (st->active) {
        st->active_ticks++;
    }
    return st->active;
}

static inline bool planc_v8_apply_scroll_floors(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    bool scroll_burst_active,
    bool screen_off)
{
    if (!out) {
        return false;
    }
    if (!scroll_burst_active || screen_off) {
        return xring_dvfs_decision_check_invariants(out);
    }
    /* Strict thermal red line: never raise floors under thermal derating (<85%) or DDR cap */
    if (out->ddr_thermal_cap_active || out->thermal_cap_pct < PLANC_V8_MIN_THERM_CAP_PCT) {
        return xring_dvfs_decision_check_invariants(out);
    }

    /* 1. GPU floor: 672 MHz efficiency knee, clamped to thermal_cap_pct */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        uint32_t gpu_cap_idx = gpu_cnt - 1u;
        if (out->thermal_cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)gpu_opps[gpu_cnt - 1u] *
                                           (uint64_t)out->thermal_cap_pct) / 100ULL);
            gpu_cap_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, cap_mhz);
        }
        uint32_t floor_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, PLANC_V8_BURST_GPU_FLOOR_MHZ);
        if (floor_idx > gpu_cap_idx) {
            floor_idx = gpu_cap_idx;
        }
        const uint32_t floor_mhz = gpu_opps[floor_idx];
        if (out->gpu_mhz < floor_mhz) {
            out->gpu_mhz = floor_mhz;
            if (dvfs_st) {
                dvfs_st->gpu_idx = floor_idx;
                dvfs_st->gpu_down_win = 0u;
            }
        }
    }

    /* 2. DDR min floor: 6400 Mbps, strictly clamped <= out->ddr_max_mbps */
    {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        uint32_t ddr_cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, out->ddr_max_mbps);
        uint32_t floor_idx = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, PLANC_V8_BURST_DDR_FLOOR_MBPS);
        if (floor_idx > ddr_cap_idx) {
            floor_idx = ddr_cap_idx;
        }
        const uint32_t floor_mbps = ddr_opps[floor_idx];
        if (out->ddr_min_mbps < floor_mbps) {
            out->ddr_min_mbps = floor_mbps;
            if (dvfs_st) {
                dvfs_st->ddr_min_idx = floor_idx;
                dvfs_st->ddr_down_win = 0u;
            }
        }
    }

    /* 3. L3 floor: 768 MHz, clamped to thermal_cap_pct */
    {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        uint32_t l3_cap_idx = l3_cnt - 1u;
        if (out->thermal_cap_pct < 100u) {
            uint32_t cap_mhz = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] *
                                           (uint64_t)out->thermal_cap_pct) / 100ULL);
            l3_cap_idx = xring_dvfs_pick_opp_le(l3_opps, l3_cnt, cap_mhz);
        }
        uint32_t floor_idx = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, PLANC_V8_BURST_L3_FLOOR_MHZ);
        if (floor_idx > l3_cap_idx) {
            floor_idx = l3_cap_idx;
        }
        const uint32_t floor_mhz = l3_opps[floor_idx];
        if (out->l3_mhz < floor_mhz) {
            out->l3_mhz = floor_mhz;
            if (dvfs_st) {
                dvfs_st->l3_idx = floor_idx;
                dvfs_st->l3_down_win = 0u;
            }
        }
    }

    return xring_dvfs_decision_check_invariants(out);
}

/* =========================================================================
 * Built-In 6-Check Deterministic Freestanding Self-Test
 * ========================================================================= */

static inline int planc_pm_v8_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Idle (0 FPS) and slow clock ticks (1 frame every 10 windows) NEVER activate burst */
    {
        PlanCV8ScrollBurstState st;
        planc_v8_scroll_burst_init(&st);
        bool any = false;
        for (uint32_t i = 0u; i < 40u; ++i) {
            uint32_t frm = ((i % 10u) == 0u) ? 1u : 0u;
            if (planc_v8_scroll_burst_step(&st, frm, 0u, false, false, true)) {
                any = true;
            }
        }
        if (!any && !st.active && st.enter_count == 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. 120 Hz burst (frm_delta=2) enters immediately and raises GPU->672 & DDR->6400 */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t dvfs;
        xring_dvfs_v2_init(&dvfs, &cfg);
        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 50u;
        in.gpu_busy_pm = 200u;
        in.touch_boost_active = false;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 45;

        xring_dvfs_decision_t dec;
        bool step_ok = xring_dvfs_v2_step(&dvfs, &in, &dec);
        PlanCV8ScrollBurstState sb;
        planc_v8_scroll_burst_init(&sb);
        bool act = planc_v8_scroll_burst_step(&sb, 2u, 2u, false, false, true);
        bool inv_ok = planc_v8_apply_scroll_floors(&dvfs, &dec, act, false);
        if (step_ok && act && inv_ok &&
            dec.gpu_mhz >= 672u && dec.ddr_min_mbps >= 6400u && dec.l3_mhz >= 768u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Inertial momentum scroll (1 frame/window x3 after finger lift) activates cleanly */
    {
        PlanCV8ScrollBurstState st;
        planc_v8_scroll_burst_init(&st);
        bool a1 = planc_v8_scroll_burst_step(&st, 1u, 1u, false, false, true);
        bool a2 = planc_v8_scroll_burst_step(&st, 1u, 1u, false, false, true);
        bool a3 = planc_v8_scroll_burst_step(&st, 1u, 1u, false, false, true);
        if (!a1 && !a2 && a3 && st.enter_count == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Clean decay within 5 idle windows (80 ms) -> zero idle frequency lock */
    {
        PlanCV8ScrollBurstState st;
        planc_v8_scroll_burst_init(&st);
        (void)planc_v8_scroll_burst_step(&st, 2u, 2u, false, false, true);
        bool stillAt4 = false;
        for (uint32_t i = 0u; i < 4u; ++i) {
            stillAt4 = planc_v8_scroll_burst_step(&st, 0u, 0u, false, false, true);
        }
        bool offAt5 = !planc_v8_scroll_burst_step(&st, 0u, 0u, false, false, true);
        if (stillAt4 && offAt5 && !st.active) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Screen-off and thermal derating (<85% / >=85 C) strictly block scroll floors */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t dvfs;
        xring_dvfs_v2_init(&dvfs, &cfg);
        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 10u;
        in.gpu_busy_pm = 0u;
        in.touch_boost_active = false;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 88; /* DERATE_L1 -> thermal_cap_pct == 75% < 85% */

        xring_dvfs_decision_t dec;
        (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
        const uint32_t gpu_before = dec.gpu_mhz;
        const uint32_t ddr_before = dec.ddr_min_mbps;
        bool inv1 = planc_v8_apply_scroll_floors(&dvfs, &dec, true, false);
        bool therm_blocked = (dec.gpu_mhz == gpu_before && dec.ddr_min_mbps == ddr_before);

        PlanCV8ScrollBurstState sb;
        planc_v8_scroll_burst_init(&sb);
        bool off_act = planc_v8_scroll_burst_step(&sb, 2u, 2u, true, true, true);
        in.soc_temp_c = 40;
        (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
        const uint32_t gpu_off = dec.gpu_mhz;
        const uint32_t ddr_off = dec.ddr_min_mbps;
        bool inv2 = planc_v8_apply_scroll_floors(&dvfs, &dec, true, true);
        bool screen_off_blocked = (dec.gpu_mhz == gpu_off && dec.ddr_min_mbps == ddr_off);

        if (inv1 && inv2 && !off_act && therm_blocked && screen_off_blocked) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Live A/B knob disabled (`scroll_dvfs_enabled=false`) cleanly reverts to V7 */
    {
        PlanCV8ScrollBurstState st;
        planc_v8_scroll_burst_init(&st);
        (void)planc_v8_scroll_burst_step(&st, 2u, 2u, true, false, true);
        bool afterOff = planc_v8_scroll_burst_step(&st, 2u, 2u, true, false, false);
        if (!afterOff && !st.active && st.hold_windows == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V8_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V8_CORE_H */
