/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV93Core.h
 *
 * wave3.0 / perf-120hz v2.4 — Universal, App-Agnostic PM v9.3 App-Launch &
 * Exit-to-Home Smoothness Policy layered strictly ON TOP of PlanCDvfsPolicyV92Core.h
 * (preserving V7 8/8, V8 6/6, V9 8/8, V9.1 8/8, V9.2 8/8 untouched).
 *
 * Live Silicon Root Cause Proven (`diag_app_jank_snapshot.json` #203,
 * `usb-live.log` t=16310..16580s):
 *   1. `PLANC_V8_TOUCH_BOOST_NS` (400 ms) expired mid-launch / mid-exit while
 *      SpringBoard + dyld + app storyboard ran CPU-heavy setup (`discover[787]`
 *      212% CPU), causing V7/V9 sparse_idle to drop GPU straight to 279 MHz,
 *      DDR to 4200 Mbps, and CPU to 334/557/691/1891 MHz right before the first
 *      heavy composite/blur frame (`mali_us=31.4 ms`, `w=11.5..25.6 ms`) arrived.
 *   2. PM v9.1 bounded hold (`256/352 ms`) expired across 400-700 ms inter-frame
 *      app-load CPU pauses, AND only boosted GPU/L3/DDR without lifting CPU
 *      clusters out of idle floor during active cool transitions.
 *   3. Mali submit bursts (`sub_delta >= 4` / 16 ms during Home-exit `d_mali_sub=794`)
 *      did not trigger an immediate L1 transition boost once touch boost expired.
 *   4. Static 120 Hz zero-copy screen re-commits (`frm_delta >= 2` with `sub_delta == 0`,
 *      `busy_us_delta == 0`, `inflight_us == 0` for >= 256 ms) must NOT sustain V8
 *      scrollBurst forever at idle.
 *
 * Universal Workload-Driven PM v9.3 Policy (zero app/process names):
 *   1. Touch-to-Transition Bridge: 1000 ms (`PLANC_V93_TOUCH_BOOST_NS`), immediately
 *      disarmed on screen-off or hard PM v9.2 thermal backoff (`th >= 1`, `SoC >= 70 C`,
 *      `batt >= 41.5 C`).
 *   2. Mali Submit-Burst Trigger: `sub_delta >= 4` (or `sub_delta >= 2` for 2 consecutive
 *      windows with active frames) injects L1 transition pressure even after finger lift,
 *      strictly subject to PM v9.2 sustained non-touch caps (3s L1 cap / 6s full release)
 *      and hard thermal backoff.
 *   3. Extended Cool Transition Hold: L1 = 32 windows (512 ms), L2 = 64 windows (1.024 s)
 *      while cool (`!warm_cap && !time_cap && !released && !therm_backoff`), decaying
 *      cleanly back to idle floor (`209/279 MHz`, `4200 Mbps`) within <= 1.2 s when static.
 *   4. Mild Cool Transition CPU Floors: ONLY during active cool transition hold
 *      (`hold_windows > 0 && !s->l1_capped && !s->released && !therm_backoff && cap >= 92%`),
 *      lift CPU floors to XRING O1 efficiency knees (exact OPP entries):
 *        - L1: CPU0 >= 1037, CPU1 >= 1018, CPU2 >= 1555, CPU3 >= 2198 MHz
 *        - L2: CPU0 >= 1037, CPU1 >= 1200, CPU2 >= 2083, CPU3 >= 2592 MHz
 *      Never engages turbo (3590 MHz), always clamped to `thermal_cap_pct`, and drops to
 *      0 immediately on warm/sustained cap, thermal backoff, or screen-off.
 *   5. Static Re-Commit ScrollBurst Suppression: if `!touch_boost && sub_delta == 0 &&
 *      busy_us_delta == 0 && inflight_us == 0` for >= 16 consecutive windows (256 ms),
 *      gate V8 `scrollBurst` frame input to 0 so 120 Hz static re-commits stay at idle OPP.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V93_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V93_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV92Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V93                   1u
#define PLANC_PM_V93_SELFTEST_COUNT             8u

/* Touch-to-app-transition bridge (1.0 s cool interactive window; 0 on screen-off/thermal) */
#define PLANC_V93_TOUCH_BOOST_NS                1000000000ULL

/* Extended bounded transition holds (when cool & non-sustained) */
#define PLANC_V93_HOLD_L1_WINDOWS               32u     /* 32 x 16 ms = 512 ms */
#define PLANC_V93_HOLD_L2_WINDOWS               64u     /* 64 x 16 ms = 1024 ms */

/* Mali submit-burst detector (catches app-open / Home-exit animations on Frame #1) */
#define PLANC_V93_MALI_SUB_BURST_IMMED          4u      /* >= 4 submits in 16 ms -> L1 immediate */
#define PLANC_V93_MALI_SUB_STREAK_MIN           2u      /* >= 2 submits/win for 2 wins -> L1 */
#define PLANC_V93_MALI_SUB_STREAK_WINS          2u

/* Static 120 Hz re-commit detector (0 Mali activity for 256 ms -> suppress V8 scrollBurst) */
#define PLANC_V93_STATIC_ZERO_MALI_WINDOWS      16u     /* 16 x 16 ms = 256 ms */

/* Exact XRING O1 OPP efficiency knees for cool transition hold (strictly non-turbo!) */
#define PLANC_V93_L1_CPU0_FLOOR_MHZ             1037u   /* A520 opp-5 */
#define PLANC_V93_L1_CPU1_FLOOR_MHZ             1018u   /* A725L opp-4 */
#define PLANC_V93_L1_CPU2_FLOOR_MHZ             1555u   /* A725H opp-5 */
#define PLANC_V93_L1_CPU3_FLOOR_MHZ             2198u   /* X925 opp-2 */

#define PLANC_V93_L2_CPU0_FLOOR_MHZ             1037u   /* A520 opp-5 */
#define PLANC_V93_L2_CPU1_FLOOR_MHZ             1200u   /* A725L opp-5 */
#define PLANC_V93_L2_CPU2_FLOOR_MHZ             2083u   /* A725H opp-8 */
#define PLANC_V93_L2_CPU3_FLOOR_MHZ             2592u   /* X925 opp-4 */

typedef struct PlanCV93TransitionState {
    uint32_t sub_streak;
    uint32_t zero_mali_windows;
    uint32_t active_cpu_tier;   /* 0=none, 1=L1 knees, 2=L2 knees */
    uint64_t sub_burst_triggers;
    uint64_t cpu_floor_windows;
    uint64_t static_scroll_suppressed;
} PlanCV93TransitionState;

static inline void planc_v93_state_init(PlanCV93TransitionState *t)
{
    if (t == NULL) {
        return;
    }
    t->sub_streak = 0u;
    t->zero_mali_windows = 0u;
    t->active_cpu_tier = 0u;
    t->sub_burst_triggers = 0ULL;
    t->cpu_floor_windows = 0ULL;
    t->static_scroll_suppressed = 0ULL;
}

static inline uint64_t planc_v93_touch_boost_duration_ns(
    bool scroll_dvfs_enabled,
    bool deadline_boost_enabled,
    const PlanCV92ThermalState *th)
{
    if (planc_v92_thermal_backoff_active(th)) {
        return 0ULL;
    }
    if (scroll_dvfs_enabled && deadline_boost_enabled) {
        return PLANC_V93_TOUCH_BOOST_NS;
    }
    return scroll_dvfs_enabled ? PLANC_V8_TOUCH_BOOST_NS : 250000000ULL;
}

/*
 * Detect Mali submit bursts (e.g. app-open / exit-to-Home transition animations)
 * and zero-Mali static re-commit periods.
 * Returns augmented raw deadline level (0, 1, or 2).
 */
static inline uint32_t planc_v93_augment_raw_level(
    PlanCV93TransitionState *t,
    uint32_t raw_v91_level,
    uint32_t sub_delta,
    uint32_t frm_delta,
    uint64_t busy_us_delta,
    uint64_t inflight_us,
    bool     display_on,
    bool     knob_on,
    bool     touch_boost_active)
{
    if (t == NULL) {
        return (display_on && knob_on) ? raw_v91_level : 0u;
    }
    if (!display_on || !knob_on) {
        t->sub_streak = 0u;
        t->zero_mali_windows = 0u;
        t->active_cpu_tier = 0u;
        return 0u;
    }

    /* Track zero-Mali static re-commit windows */
    if (!touch_boost_active && sub_delta == 0u && busy_us_delta == 0ULL && inflight_us == 0ULL) {
        if (t->zero_mali_windows < 0xFFFFFFFFu) {
            t->zero_mali_windows++;
        }
    } else {
        t->zero_mali_windows = 0u;
    }

    /* Track Mali submit burst streak */
    if (sub_delta >= PLANC_V93_MALI_SUB_STREAK_MIN && (frm_delta > 0u || sub_delta >= PLANC_V93_MALI_SUB_BURST_IMMED)) {
        if (t->sub_streak < 64u) {
            t->sub_streak++;
        }
    } else {
        t->sub_streak = 0u;
    }

    uint32_t out_lvl = raw_v91_level;
    const bool sub_burst = (sub_delta >= PLANC_V93_MALI_SUB_BURST_IMMED) ||
                           (t->sub_streak >= PLANC_V93_MALI_SUB_STREAK_WINS);
    if (sub_burst && out_lvl == 0u) {
        out_lvl = 1u;
        t->sub_burst_triggers++;
    }
    return out_lvl;
}

static inline bool planc_v93_suppress_static_scroll_burst(
    PlanCV93TransitionState *t,
    uint32_t frm_delta,
    bool     touch_boost_active)
{
    if (t == NULL || touch_boost_active) {
        return false;
    }
    if (t->zero_mali_windows >= PLANC_V93_STATIC_ZERO_MALI_WINDOWS) {
        if (frm_delta > 0u) {
            t->static_scroll_suppressed++;
        }
        return true;
    }
    return false;
}

/*
 * Advance PM v9.3 (PM v9.2 thermal/sustained red lines + extended cool transition
 * holds + CPU transition tier tracking).
 */
static inline uint32_t planc_v93_hold_step(
    PlanCV91DeadlineHold    *h,
    PlanCV92SustainState    *s,
    PlanCV93TransitionState *t,
    uint32_t raw_level,
    bool     mali_contributed,
    bool     display_on,
    bool     knob_on,
    bool     touch_boost_active,
    const PlanCV92ThermalState *th)
{
    const uint32_t eff = planc_v92_hold_step(
        h, s, raw_level, mali_contributed, display_on, knob_on, touch_boost_active, th);

    if (t == NULL) {
        return eff;
    }
    if (!display_on || !knob_on || h == NULL || s == NULL ||
        s->therm_backed_off || s->released || h->hold_windows == 0u) {
        t->active_cpu_tier = 0u;
        return eff;
    }

    /* When cool and within short interactive/transition budget (not warm/sustained capped),
     * extend hold duration to bridge 400-900 ms app launch / exit CPU pauses. */
    if (!s->l1_capped) {
        if (raw_level >= 2u && h->hold_windows < PLANC_V93_HOLD_L2_WINDOWS) {
            h->hold_windows = PLANC_V93_HOLD_L2_WINDOWS;
        } else if (raw_level == 1u && h->hold_windows < PLANC_V93_HOLD_L1_WINDOWS) {
            h->hold_windows = PLANC_V93_HOLD_L1_WINDOWS;
        }
        t->active_cpu_tier = (h->floor_gpu_mhz >= PLANC_V91_L2_GPU_FLOOR_MHZ) ? 2u : 1u;
    } else {
        /* Warm pre-backoff or sustained >= 3s non-touch load: zero CPU transition floor */
        t->active_cpu_tier = 0u;
    }
    return eff;
}

/*
 * Apply PM v9.3 floors = PM v9.2 GPU/L3/DDR floors + mild cool transition CPU floors
 * (strictly non-turbo, clamped to thermal_cap_pct, disabled on screen-off / thermal / sustained).
 */
static inline bool planc_v93_apply_hold_floors(
    PlanCV91DeadlineHold       *h,
    PlanCV92SustainState       *s,
    PlanCV93TransitionState    *t,
    xring_dvfs_v2_state_t      *dvfs_st,
    xring_dvfs_decision_t      *out,
    bool                        screen_off,
    bool                        knob_on,
    const PlanCV92ThermalState *th)
{
    if (!planc_v92_apply_hold_floors(h, s, dvfs_st, out, screen_off, knob_on, th)) {
        return false;
    }
    if (out == NULL || h == NULL || s == NULL || t == NULL || !knob_on || screen_off) {
        if (t != NULL) {
            t->active_cpu_tier = 0u;
        }
        return xring_dvfs_decision_check_invariants(out);
    }
    if (s->therm_backed_off || s->released || s->l1_capped ||
        h->hold_windows == 0u || t->active_cpu_tier == 0u ||
        out->ddr_thermal_cap_active || out->thermal_cap_pct < PLANC_V92_THERM_MIN_CAP_PCT) {
        t->active_cpu_tier = 0u;
        return xring_dvfs_decision_check_invariants(out);
    }

    static const uint32_t k_l1_cpu[XRING_DVFS_CLUSTER_COUNT] = {
        PLANC_V93_L1_CPU0_FLOOR_MHZ,
        PLANC_V93_L1_CPU1_FLOOR_MHZ,
        PLANC_V93_L1_CPU2_FLOOR_MHZ,
        PLANC_V93_L1_CPU3_FLOOR_MHZ,
    };
    static const uint32_t k_l2_cpu[XRING_DVFS_CLUSTER_COUNT] = {
        PLANC_V93_L2_CPU0_FLOOR_MHZ,
        PLANC_V93_L2_CPU1_FLOOR_MHZ,
        PLANC_V93_L2_CPU2_FLOOR_MHZ,
        PLANC_V93_L2_CPU3_FLOOR_MHZ,
    };
    const uint32_t *floors = (t->active_cpu_tier >= 2u) ? k_l2_cpu : k_l1_cpu;
    bool lifted = false;

    for (uint32_t c = 0u; c < XRING_DVFS_CLUSTER_COUNT; ++c) {
        uint32_t nt_cnt = 0u, tot_cnt = 0u;
        const uint32_t *opps = xring_dvfs_cluster_opps(c, &nt_cnt, &tot_cnt);
        (void)tot_cnt;
        /* Always stay strictly inside non-turbo OPPs [0 .. nt_cnt - 1] */
        const uint32_t cap_idx = planc_v9_cap_idx(opps, nt_cnt, out->thermal_cap_pct);
        uint32_t want = xring_dvfs_pick_opp_ge(opps, nt_cnt, floors[c]);
        if (want > cap_idx) {
            want = cap_idx;
        }
        if (opps[want] > out->cpu_mhz[c]) {
            out->cpu_mhz[c] = opps[want];
            out->cpu_idx[c] = want;
            lifted = true;
            if (dvfs_st != NULL) {
                dvfs_st->cpu_idx[c] = want;
                dvfs_st->cpu_down_win[c] = 0u;
            }
        } else if (dvfs_st != NULL && opps[want] == out->cpu_mhz[c]) {
            dvfs_st->cpu_down_win[c] = 0u;
        }
    }
    if (lifted) {
        t->cpu_floor_windows++;
    }
    return xring_dvfs_decision_check_invariants(out);
}

/* =========================================================================
 * Built-In 8-Check Deterministic Freestanding Self-Test
 * ========================================================================= */

static inline int planc_pm_v93_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;
    PlanCV92ThermalState cool = { 0u, true, 45, true, 3200 };
    PlanCV92ThermalState hot  = { 1u, true, 72, true, 4200 };

    /* 1. Touch bridge = 1.0 s when cool+enabled; 0 under hard thermal backoff */
    if (planc_v93_touch_boost_duration_ns(true, true, &cool) == PLANC_V93_TOUCH_BOOST_NS &&
        planc_v93_touch_boost_duration_ns(true, true, &hot) == 0ULL &&
        planc_v93_touch_boost_duration_ns(true, false, &cool) == PLANC_V8_TOUCH_BOOST_NS) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. Mali submit burst (sub_delta >= 4) injects L1 immediately even without touch */
    {
        PlanCV93TransitionState t;
        planc_v93_state_init(&t);
        uint32_t l0 = planc_v93_augment_raw_level(&t, 0u, 1u, 1u, 500ULL, 0ULL, true, true, false);
        uint32_t l1 = planc_v93_augment_raw_level(&t, 0u, 4u, 1u, 500ULL, 0ULL, true, true, false);
        if (l0 == 0u && l1 == 1u && t.sub_burst_triggers == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Sustained 2-window submit streak (sub_delta=2 x2) triggers L1 transition boost */
    {
        PlanCV93TransitionState t;
        planc_v93_state_init(&t);
        uint32_t a = planc_v93_augment_raw_level(&t, 0u, 2u, 1u, 500ULL, 0ULL, true, true, false);
        uint32_t b = planc_v93_augment_raw_level(&t, 0u, 2u, 1u, 500ULL, 0ULL, true, true, false);
        if (a == 0u && b == 1u && t.sub_burst_triggers == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. L2 over-budget frame extends hold to 64 windows (1.024 s) and lifts CPU/GPU/DDR */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        PlanCV93TransitionState t;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        planc_v93_state_init(&t);
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t dvfs;
        xring_dvfs_v2_init(&dvfs, &cfg);
        xring_dvfs_input_t in;
        for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) in.cpu_busy_pm[c] = 80u;
        in.gpu_busy_pm = 100u;
        in.touch_boost_active = false;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 45;
        xring_dvfs_decision_t dec;
        (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
        uint32_t eff = planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, false, &cool);
        bool inv = planc_v93_apply_hold_floors(&h, &s, &t, &dvfs, &dec, false, true, &cool);
        if (eff == 2u && inv && h.hold_windows == PLANC_V93_HOLD_L2_WINDOWS &&
            dec.gpu_mhz >= PLANC_V91_L2_GPU_FLOOR_MHZ &&
            dec.ddr_min_mbps >= PLANC_V91_L1_DDR_FLOOR_MBPS &&
            dec.cpu_mhz[0] >= PLANC_V93_L2_CPU0_FLOOR_MHZ &&
            dec.cpu_mhz[2] >= PLANC_V93_L2_CPU2_FLOOR_MHZ &&
            dec.cpu_mhz[3] >= PLANC_V93_L2_CPU3_FLOOR_MHZ &&
            !dec.turbo_active && t.cpu_floor_windows == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Hard thermal backoff immediately clears BOTH GPU/DDR and CPU transition floors */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        PlanCV93TransitionState t;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        planc_v93_state_init(&t);
        (void)planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, true, &cool);
        uint32_t eff = planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, true, &hot);
        if (eff == 0u && h.hold_windows == 0u && t.active_cpu_tier == 0u && s.therm_backed_off) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. PM v9.2 sustained non-touch video (>= 3s L1 cap, >= 6s release) clears CPU floor & releases */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        PlanCV93TransitionState t;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        planc_v93_state_init(&t);
        for (uint32_t i = 0u; i < PLANC_V92_SUSTAIN_L1_CAP_WINDOWS; ++i) {
            (void)planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, false, &cool);
        }
        const bool tier_zero_at_3s = (t.active_cpu_tier == 0u && s.l1_capped && !s.released);
        for (uint32_t i = PLANC_V92_SUSTAIN_L1_CAP_WINDOWS; i < PLANC_V92_SUSTAIN_RELEASE_WINDOWS; ++i) {
            (void)planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, false, &cool);
        }
        if (tier_zero_at_3s && s.released && h.hold_windows == 0u && t.active_cpu_tier == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Zero-Mali static 120 Hz re-commits suppress V8 scrollBurst after 256 ms */
    {
        PlanCV93TransitionState t;
        planc_v93_state_init(&t);
        bool early = false;
        for (uint32_t i = 0u; i < PLANC_V93_STATIC_ZERO_MALI_WINDOWS - 1u; ++i) {
            (void)planc_v93_augment_raw_level(&t, 0u, 0u, 2u, 0ULL, 0ULL, true, true, false);
            if (planc_v93_suppress_static_scroll_burst(&t, 2u, false)) {
                early = true;
            }
        }
        (void)planc_v93_augment_raw_level(&t, 0u, 0u, 2u, 0ULL, 0ULL, true, true, false);
        const bool sup_now = planc_v93_suppress_static_scroll_burst(&t, 2u, false);
        const bool sup_touch = planc_v93_suppress_static_scroll_burst(&t, 2u, true);
        if (!early && sup_now && !sup_touch && t.static_scroll_suppressed == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Screen-off and knob-off immediately disarm transition hold and zero CPU tier */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        PlanCV93TransitionState t;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        planc_v93_state_init(&t);
        (void)planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, false, &cool);
        uint32_t e_off = planc_v93_hold_step(&h, &s, &t, 2u, true, false, true, false, &cool);
        (void)planc_v93_hold_step(&h, &s, &t, 2u, true, true, true, false, &cool);
        uint32_t e_k0  = planc_v93_hold_step(&h, &s, &t, 2u, true, true, false, false, &cool);
        if (e_off == 0u && e_k0 == 0u && h.hold_windows == 0u && t.active_cpu_tier == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V93_SELFTEST_COUNT) ? 0 : -99;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V93_CORE_H */
