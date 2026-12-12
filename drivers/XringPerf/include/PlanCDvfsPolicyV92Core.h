/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV92Core.h
 *
 * perf-120hz v2.3 (Wave 2.6) — universal, app-agnostic PM v9.2 thermal backoff
 * and sustained-load throttling layered strictly ON TOP of PlanCDvfsPolicyV91Core.h
 * (V7 8/8 + V8 6/6 + V9 8/8 + V9.1 8/8 untouched).
 *
 * Live Wave 2.5b silicon evidence (`outputs/unified-pack-20261209/wave2.5b-live/thermal-check-live.log`):
 *   During continuous 1080p video playback (`mali us=11.1 ms`, `backboardd 44-61%`)
 *   with zero user touch, PM v9.1 accumulated `v91=(hw=55179, esc=3368, mt=43848)`
 *   over ~20 minutes and held GPU at 1075-1200 MHz + DDR at 8533-9600 Mbps even
 *   after thermal level reached `th=2`, SoC peaked at 86C (steady 73-80C), and
 *   battery reached 44.9-45.3C (12-14 W total draw).
 *
 *   Root causes:
 *     1. PM v9.1 only checked `thermal_cap_pct < 85`, ignoring `th >= 1`,
 *        `soc_temp_c >= 70C`, and `batt_temp_cc >= 41.5C` (where `cap` was 92-100%).
 *     2. PM v9.1 treated 20-minute non-interactive continuous heavy load identically
 *        to a 1-2 s interactive swipe/zoom burst, holding GPU 1200 / DDR 8533 forever.
 *
 * Universal Workload-Driven PM v9.2 Policy (zero app/process names):
 *   1. Hard Thermal Backoff Red Line (`planc_v92_thermal_backoff_active`):
 *      Triggers immediately when ANY of:
 *        - `therm_level >= 1` (`th >= 1`)
 *        - `soc_valid && soc_temp_c >= 70` (70 C)
 *        - `batt_valid && batt_temp_cc >= 4150` (41.50 C)
 *        - `ddr_thermal_cap_active` or `thermal_cap_pct < 92`
 *      Clears hold immediately (returns effective deadline level 0, 0 hold floors,
 *      increments `therm_backoffs`, and signals caller to also disable V8 scroll burst).
 *   2. Short Interactive Burst vs Sustained Steady-State Load:
 *      - While `touch_boost_active` is true, `sustained_windows` resets to 0 so
 *        interactive gestures/scrolling/launches keep full L1/L2 responsiveness.
 *      - Short bursts (`< 188` windows ~= 3.0 s without touch) retain full PM v9.1
 *        L1/L2 escalation (GPU 960..1200 MHz, DDR 6400..8533 Mbps).
 *      - Warm pre-backoff (`soc_temp_c >= 65` or `batt_temp_cc >= 4050` [40.5 C]) OR
 *        sustained non-touch heavy load (`>= 188` windows ~= 3.0 s) caps hold floors
 *        smoothly to L1 max (`GPU <= 672 MHz, L3 <= 768 MHz, DDR <= 6400 Mbps`) and
 *        stops escalation (`sustain_caps++`).
 *      - Extended passive non-touch load (`>= 375` windows ~= 6.0 s) releases hold
 *        floors completely (`0`), yielding cleanly to natural closed-loop DVFS.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V92_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V92_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV91Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V92                   1u
#define PLANC_PM_V92_SELFTEST_COUNT             8u

/* Hard thermal backoff thresholds (universal silicon/battery safety) */
#define PLANC_V92_THERM_BACKOFF_LEVEL           1u      /* th >= 1 -> immediate backoff */
#define PLANC_V92_THERM_BACKOFF_SOC_C           70      /* SoC >= 70 C -> immediate backoff */
#define PLANC_V92_THERM_BACKOFF_BATT_CC         4150    /* Battery >= 41.50 C -> immediate backoff */
#define PLANC_V92_THERM_MIN_CAP_PCT             92u     /* Any cap < 92% -> immediate backoff */

/* Warm pre-backoff & sustained non-touch load thresholds */
#define PLANC_V92_WARM_CAP_SOC_C                65      /* SoC >= 65 C -> cap to L1 (672/768/6400) */
#define PLANC_V92_WARM_CAP_BATT_CC              4050    /* Battery >= 40.50 C -> cap to L1 */
#define PLANC_V92_SUSTAIN_L1_CAP_WINDOWS        188u    /* 188 x 16 ms ~= 3.0 s continuous non-touch */
#define PLANC_V92_SUSTAIN_RELEASE_WINDOWS       375u    /* 375 x 16 ms ~= 6.0 s continuous non-touch */
#define PLANC_V92_QUIET_RESET_WINDOWS           32u     /* 32 x 16 ms = 512 ms quiet gap resets sustained timer */

/* Battery centi-C sanity bounds (-40.00 C .. +120.00 C) */
#define PLANC_V92_BATT_CC_MIN_VALID             (-4000)
#define PLANC_V92_BATT_CC_MAX_VALID             12000

typedef struct PlanCV92ThermalState {
    uint32_t therm_level;
    bool soc_valid;
    int32_t soc_temp_c;
    bool batt_valid;
    int32_t batt_temp_cc;
} PlanCV92ThermalState;

typedef struct PlanCV92SustainState {
    uint32_t sustained_windows;
    uint32_t quiet_windows;
    bool l1_capped;
    bool released;
    bool therm_backed_off;
    uint64_t therm_backoffs;
    uint64_t sustain_caps;
} PlanCV92SustainState;

static inline void planc_v92_sustain_init(PlanCV92SustainState *s)
{
    if (s == NULL) {
        return;
    }
    s->sustained_windows = 0u;
    s->quiet_windows = 0u;
    s->l1_capped = false;
    s->released = false;
    s->therm_backed_off = false;
    s->therm_backoffs = 0ULL;
    s->sustain_caps = 0ULL;
}

static inline bool planc_v92_batt_temp_sane(const PlanCV92ThermalState *th)
{
    return (th != NULL) && th->batt_valid &&
           (th->batt_temp_cc >= PLANC_V92_BATT_CC_MIN_VALID) &&
           (th->batt_temp_cc <= PLANC_V92_BATT_CC_MAX_VALID);
}

/* Hard thermal backoff check (independent of any app or process) */
static inline bool planc_v92_thermal_backoff_active(const PlanCV92ThermalState *th)
{
    if (th == NULL) {
        return false;
    }
    if (th->therm_level >= PLANC_V92_THERM_BACKOFF_LEVEL) {
        return true;
    }
    if (th->soc_valid && th->soc_temp_c >= PLANC_V92_THERM_BACKOFF_SOC_C) {
        return true;
    }
    if (planc_v92_batt_temp_sane(th) && th->batt_temp_cc >= PLANC_V92_THERM_BACKOFF_BATT_CC) {
        return true;
    }
    return false;
}

/* Warm pre-backoff check: clamp sustained bursts to L1 before hard thermal throttle */
static inline bool planc_v92_warm_cap_active(const PlanCV92ThermalState *th)
{
    if (th == NULL) {
        return false;
    }
    if (th->soc_valid && th->soc_temp_c >= PLANC_V92_WARM_CAP_SOC_C) {
        return true;
    }
    if (planc_v92_batt_temp_sane(th) && th->batt_temp_cc >= PLANC_V92_WARM_CAP_BATT_CC) {
        return true;
    }
    return false;
}

/* Clamp active PM v9.1 hold floors to L1 ceiling (GPU 672 / L3 768 / DDR 6400) */
static inline void planc_v92_clamp_hold_to_l1(PlanCV91DeadlineHold *h)
{
    if (h == NULL) {
        return;
    }
    if (h->floor_gpu_mhz > PLANC_V91_L1_GPU_FLOOR_MHZ) {
        h->floor_gpu_mhz = PLANC_V91_L1_GPU_FLOOR_MHZ;
    }
    if (h->floor_l3_mhz > PLANC_V91_L1_L3_FLOOR_MHZ) {
        h->floor_l3_mhz = PLANC_V91_L1_L3_FLOOR_MHZ;
    }
    if (h->floor_ddr_mbps > PLANC_V91_L1_DDR_FLOOR_MBPS) {
        h->floor_ddr_mbps = PLANC_V91_L1_DDR_FLOOR_MBPS;
    }
    if (h->hold_windows > PLANC_V91_HOLD_L1_WINDOWS) {
        h->hold_windows = PLANC_V91_HOLD_L1_WINDOWS;
    }
    if (h->heavy_streak > 1u) {
        h->heavy_streak = 1u;
    }
}

/*
 * Advance PM v9.2 (thermal backoff + sustained non-touch cap + PM v9.1 hold) by one window.
 * Returns effective deadline level (0, 1, or 2) for cadence/sparse gating.
 */
static inline uint32_t planc_v92_hold_step(
    PlanCV91DeadlineHold *h,
    PlanCV92SustainState *s,
    uint32_t raw_level,
    bool mali_contributed,
    bool display_on,
    bool knob_on,
    bool touch_boost_active,
    const PlanCV92ThermalState *th)
{
    if (h == NULL || s == NULL) {
        if (planc_v92_thermal_backoff_active(th)) {
            return 0u;
        }
        return planc_v91_hold_step(h, raw_level, mali_contributed, display_on, knob_on);
    }

    if (!display_on || !knob_on) {
        planc_v91_hold_clear(h);
        s->sustained_windows = 0u;
        s->quiet_windows = 0u;
        s->l1_capped = false;
        s->released = false;
        s->therm_backed_off = false;
        return 0u;
    }

    /* 1. Hard thermal red line: NEVER fight thermal throttling (even if touching) */
    if (planc_v92_thermal_backoff_active(th)) {
        const bool had_work = (raw_level > 0u) || (h->hold_windows > 0u);
        planc_v91_hold_clear(h);
        s->l1_capped = false;
        s->released = true;
        s->therm_backed_off = true;
        if (had_work) {
            s->therm_backoffs++;
        }
        return 0u;
    }
    s->therm_backed_off = false;

    /* 2. Interactive touch resets sustained passive counter */
    if (touch_boost_active) {
        s->sustained_windows = 0u;
        s->quiet_windows = 0u;
        s->released = false;
    }

    /* 3. Track continuous non-touch heavy burst duration; require >= 512 ms quiet
     *    gap (not a single 16 ms inter-frame video gap) to reset sustained timer. */
    const bool burst_present = (raw_level > 0u) || (h->hold_windows > 0u);
    if (!touch_boost_active) {
        if (burst_present) {
            s->quiet_windows = 0u;
            if (s->sustained_windows < 0xFFFFFFFFu) {
                s->sustained_windows++;
            }
        } else {
            if (s->quiet_windows < PLANC_V92_QUIET_RESET_WINDOWS) {
                s->quiet_windows++;
            }
            if (s->quiet_windows >= PLANC_V92_QUIET_RESET_WINDOWS) {
                s->sustained_windows = 0u;
                s->l1_capped = false;
                s->released = false;
            }
        }
    }

    /* 4. Extended passive non-touch load (>= 6 s): release hold completely -> natural DVFS */
    if (!touch_boost_active && s->sustained_windows >= PLANC_V92_SUSTAIN_RELEASE_WINDOWS) {
        planc_v91_hold_clear(h);
        s->l1_capped = true;
        s->released = true;
        if (raw_level > 0u) {
            s->sustain_caps++;
        }
        return 0u;
    }

    /* 5. Sustained non-touch load (>= 3 s) OR warm pre-backoff (SoC >= 65C / bat >= 40.5C):
     *    cap to L1 (GPU <= 672, L3 <= 768, DDR <= 6400) and prevent escalation. */
    const bool warm_cap = planc_v92_warm_cap_active(th);
    const bool time_cap = (!touch_boost_active && s->sustained_windows >= PLANC_V92_SUSTAIN_L1_CAP_WINDOWS);
    const bool cap_l1 = warm_cap || time_cap;
    s->l1_capped = cap_l1;
    s->released = false;

    uint32_t step_raw = raw_level;
    if (cap_l1 && step_raw > 1u) {
        step_raw = 1u;
    }

    uint32_t eff = planc_v91_hold_step(h, step_raw, mali_contributed, display_on, knob_on);
    if (cap_l1) {
        if (h->floor_gpu_mhz > PLANC_V91_L1_GPU_FLOOR_MHZ ||
            h->floor_ddr_mbps > PLANC_V91_L1_DDR_FLOOR_MBPS ||
            raw_level > 1u) {
            s->sustain_caps++;
        }
        planc_v92_clamp_hold_to_l1(h);
        if (eff > 1u) {
            eff = 1u;
        }
    }
    if (h->hold_windows == 0u && raw_level == 0u && s->quiet_windows >= PLANC_V92_QUIET_RESET_WINDOWS) {
        s->sustained_windows = 0u;
        s->l1_capped = false;
    }
    return eff;
}

/*
 * Apply PM v9.2 hold floors with hard thermal + sustained-load red lines.
 * Clears hold immediately on thermal backoff, thermal_cap_pct < 92, or DDR cap.
 */
static inline bool planc_v92_apply_hold_floors(
    PlanCV91DeadlineHold *h,
    PlanCV92SustainState *s,
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    bool screen_off,
    bool knob_on,
    const PlanCV92ThermalState *th)
{
    if (out == NULL) {
        return false;
    }
    if (h == NULL || !knob_on || screen_off) {
        if (h != NULL) {
            planc_v91_hold_clear(h);
        }
        return xring_dvfs_decision_check_invariants(out);
    }
    const bool hard_therm = planc_v92_thermal_backoff_active(th) ||
                            out->ddr_thermal_cap_active ||
                            (out->thermal_cap_pct < PLANC_V92_THERM_MIN_CAP_PCT);
    if (hard_therm) {
        const bool had_hold = (h->hold_windows > 0u);
        planc_v91_hold_clear(h);
        if (s != NULL) {
            s->therm_backed_off = true;
            if (had_hold) {
                s->therm_backoffs++;
            }
        }
        return xring_dvfs_decision_check_invariants(out);
    }
    if (s != NULL && s->released) {
        planc_v91_hold_clear(h);
        return xring_dvfs_decision_check_invariants(out);
    }
    if ((s != NULL && s->l1_capped) || planc_v92_warm_cap_active(th)) {
        planc_v92_clamp_hold_to_l1(h);
    }
    return planc_v91_apply_hold_floors(h, dvfs_st, out, screen_off, knob_on);
}

/* =========================================================================
 * Built-In Freestanding Self-Test (8/8 checks)
 * ========================================================================= */

static inline int planc_pm_v92_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;
    const PlanCV92ThermalState cool = {0u, true, 48, true, 3600};

    /* 1. Hard thermal backoff triggers on th>=1, SoC>=70C, or batt>=41.5C */
    {
        const PlanCV92ThermalState th1  = {1u, true, 55, true, 3800};
        const PlanCV92ThermalState soc70 = {0u, true, 70, true, 3800};
        const PlanCV92ThermalState bat415 = {0u, true, 55, true, 4150};
        const PlanCV92ThermalState bat_inv = {0u, true, 55, false, 9999};
        if (!planc_v92_thermal_backoff_active(&cool) &&
            planc_v92_thermal_backoff_active(&th1) &&
            planc_v92_thermal_backoff_active(&soc70) &&
            planc_v92_thermal_backoff_active(&bat415) &&
            !planc_v92_thermal_backoff_active(&bat_inv)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Active L2 hold clears IMMEDIATELY when th=2 / SoC=74C / batt=44.9C hits (even with touch) */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        (void)planc_v92_hold_step(&h, &s, 2u, true, true, true, false, &cool);
        (void)planc_v92_hold_step(&h, &s, 2u, true, true, true, false, &cool);
        const bool armed = (h.floor_gpu_mhz == 1200u && h.floor_ddr_mbps == 8533u);
        const PlanCV92ThermalState hot_w25b = {2u, true, 74, true, 4490};
        const uint32_t eff = planc_v92_hold_step(&h, &s, 2u, true, true, true, true, &hot_w25b);
        if (armed && eff == 0u && h.hold_windows == 0u && h.floor_gpu_mhz == 0u &&
            s.therm_backed_off && s.therm_backoffs == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Short interactive heavy burst (< 3 s) preserves full L1/L2 (960 -> 1200 MHz, DDR 8533) */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        uint32_t min_floor = 9999u, max_floor = 0u;
        for (uint32_t w = 0u; w < 96u; ++w) {
            const uint32_t raw = ((w % 10u) == 0u) ? 2u : 0u;
            (void)planc_v92_hold_step(&h, &s, raw, raw > 0u, true, true, false, &cool);
            if (h.floor_gpu_mhz < min_floor) min_floor = h.floor_gpu_mhz;
            if (h.floor_gpu_mhz > max_floor) max_floor = h.floor_gpu_mhz;
        }
        if (min_floor >= 960u && max_floor == 1200u && !s.l1_capped && !s.released &&
            s.sustain_caps == 0ULL && s.therm_backoffs == 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Sustained non-touch heavy load: caps to L1 (672/6400) at 3 s (w=188), releases at 6 s (w=375) */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        uint32_t gpu_w200 = 9999u, ddr_w200 = 99999u, gpu_w400 = 9999u;
        for (uint32_t w = 1u; w <= 400u; ++w) {
            (void)planc_v92_hold_step(&h, &s, 2u, true, true, true, false, &cool);
            if (w == 200u) {
                gpu_w200 = h.floor_gpu_mhz;
                ddr_w200 = h.floor_ddr_mbps;
            }
            if (w == 400u) {
                gpu_w400 = h.floor_gpu_mhz;
            }
        }
        if (gpu_w200 == PLANC_V91_L1_GPU_FLOOR_MHZ && ddr_w200 == PLANC_V91_L1_DDR_FLOOR_MBPS &&
            gpu_w400 == 0u && s.released && s.sustain_caps > 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Active touch resets sustained timer so interactive scrolling > 3 s stays full L2 */
    {
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        for (uint32_t w = 1u; w <= 260u; ++w) {
            const bool touch = ((w % 100u) == 0u);
            (void)planc_v92_hold_step(&h, &s, 2u, true, true, true, touch, &cool);
        }
        if (h.floor_gpu_mhz == 1200u && !s.l1_capped && !s.released) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Warm pre-backoff (SoC=65C or batt=40.5C) clamps immediately to L1 (672/768/6400) */
    {
        PlanCV91DeadlineHold h1, h2;
        PlanCV92SustainState s1, s2;
        planc_v91_hold_init(&h1); planc_v92_sustain_init(&s1);
        planc_v91_hold_init(&h2); planc_v92_sustain_init(&s2);
        const PlanCV92ThermalState warm_soc = {0u, true, 65, true, 3800};
        const PlanCV92ThermalState warm_bat = {0u, true, 58, true, 4050};
        (void)planc_v92_hold_step(&h1, &s1, 2u, true, true, true, false, &warm_soc);
        (void)planc_v92_hold_step(&h1, &s1, 2u, true, true, true, false, &warm_soc);
        (void)planc_v92_hold_step(&h2, &s2, 2u, true, true, true, false, &warm_bat);
        (void)planc_v92_hold_step(&h2, &s2, 2u, true, true, true, false, &warm_bat);
        if (h1.floor_gpu_mhz == 672u && h1.floor_ddr_mbps == 6400u && s1.l1_capped &&
            h2.floor_gpu_mhz == 672u && h2.floor_ddr_mbps == 6400u && s2.l1_capped) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Apply floors enforces thermal_cap_pct < 92 immediate clear (SOFT_L0/DERATE_L1) */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        PlanCV91DeadlineHold h;
        PlanCV92SustainState s;
        planc_v91_hold_init(&h);
        planc_v92_sustain_init(&s);
        (void)planc_v92_hold_step(&h, &s, 2u, true, true, true, false, &cool);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 82); /* SOFT_L1 -> 85% (< 92%) */
        xring_dvfs_decision_t dec;
        (void)xring_dvfs_v2_step(&st, &in, &dec);
        const uint32_t g0 = dec.gpu_mhz, d0 = dec.ddr_min_mbps;
        const PlanCV92ThermalState mild = {0u, true, 60, false, 0};
        const bool ok = planc_v92_apply_hold_floors(&h, &s, &st, &dec, false, true, &mild);
        if (ok && dec.thermal_cap_pct < PLANC_V92_THERM_MIN_CAP_PCT &&
            h.hold_windows == 0u && dec.gpu_mhz == g0 && dec.ddr_min_mbps == d0 &&
            s.therm_backoffs == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Screen-off and knob-off reset both hold and sustained state cleanly */
    {
        PlanCV91DeadlineHold h1, h2;
        PlanCV92SustainState s1, s2;
        planc_v91_hold_init(&h1); planc_v92_sustain_init(&s1);
        planc_v91_hold_init(&h2); planc_v92_sustain_init(&s2);
        (void)planc_v92_hold_step(&h1, &s1, 2u, true, true, true, false, &cool);
        (void)planc_v92_hold_step(&h2, &s2, 2u, true, true, true, false, &cool);
        const uint32_t e1 = planc_v92_hold_step(&h1, &s1, 2u, true, false, true, false, &cool);
        const uint32_t e2 = planc_v92_hold_step(&h2, &s2, 2u, true, true, false, false, &cool);
        if (e1 == 0u && h1.hold_windows == 0u && s1.sustained_windows == 0u &&
            e2 == 0u && h2.hold_windows == 0u && s2.sustained_windows == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V92_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V92_CORE_H */
