/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV94Core.h
 *
 * perf-120hz v2.5 (Wave 3.0b) — universal, app-agnostic PM v9.4 chassis-aware
 * thermal transient discrimination & interactive launch/exit tail smoothing,
 * layered strictly ON TOP of PlanCDvfsPolicyV93Core.h (V7 8/8 + V8 6/6 +
 * V9 8/8 + V9.1 8/8 + V9.2 8/8 + V9.3 8/8 untouched).
 *
 * Live Wave 3.0a silicon forensic evidence
 * (`outputs/unified-pack-20261209/wave3.0a-live/diag_wave30a_app_jank.json`,
 *  `stage5-final-hygiene.json`, `stage1-com4-raw.log`):
 *   1. Premature 70 C / 65 C transient single-core hotspot kill on a cool tablet:
 *      During user app open/exit bursts, `v92_tb` jumped `216 -> 663` (`+447`
 *      windows = `7.15 s` of completely killed touch boost, scroll burst, and
 *      transition hold!) and `v92_sc` jumped `152 -> 419` (`+267` windows =
 *      `4.27 s` of L1 clamping), even though live battery was ice-cold
 *      (`28.5..30.1 C`), `soc_min` was `46..49 C`, `th=0`, and `cap=100%`!
 *      Root cause: `PLANC_V92_THERM_BACKOFF_SOC_C = 70` and
 *      `PLANC_V92_WARM_CAP_SOC_C = 65` treated a 1-2 s 3nm X925 single-core
 *      launch transient identically to a 20-minute 1080p video chassis heat-soak
 *      (`batt=44.9..45.3 C`, `th=2`).
 *   2. Premature mid-animation drop after 400 ms touch boost:
 *      App open/exit animations + cold launches span `500..1200 ms` after finger
 *      lift with `140..342%` multi-core CPU load and `2` Mali submits per 16 ms
 *      window (below v9.3's `sub_delta >= 4` trigger), so `v93_cf` fired only
 *      `+20` windows across `3,321` frames while CPU/GPU dropped back to
 *      `691/1891 MHz` / `209 MHz` / `4200 Mbps` mid-transition.
 *
 * Universal Workload-Driven PM v9.4 Policy (ZERO app/process names):
 *   1. Chassis-Aware Thermal Backoff (`planc_v94_thermal_backoff_active`):
 *      - ALWAYS backs off unconditionally on ANY of:
 *          * `th >= 1` (thermal pressure Moderate+)
 *          * `batt_valid && batt_temp_cc >= 4150` (41.50 C)
 *          * `soc_valid && soc_temp_c >= 78` (78 C absolute SoC ceiling)
 *          * `ddr_thermal_cap_active || thermal_cap_pct < 92` (80 C+ derate)
 *      - In the `70..77 C` SoC band, backs off ONLY when chassis is warm or
 *        load is sustained (or battery telemetry missing — fail-closed!):
 *          * `!batt_sane` (fail-closed -> exact v9.2 70 C behavior!)
 *          * `batt_temp_cc >= 3850` (38.50 C warm chassis)
 *          * `sustained_windows >= 125` (>= 2.0 s continuous non-touch load)
 *      - Warm L1 cap (`planc_v94_warm_cap_active`) similarly ALWAYS engages on
 *        `batt >= 40.50 C` or `soc >= 75 C`, and in `65..74 C` engages when
 *        `!batt_sane || batt >= 38.00 C || sustained >= 125`.
 *      - Result: 20-minute non-touch 1080p video hits `sustained >= 125` at 2.0 s
 *        and keeps 100% identical v9.2 thermal protection (`65 C`/`70 C`/`3 s`/`6 s`/
 *        `40.5 C`/`41.5 C`), while cool-chassis 1-2 s interactive launches are
 *        spared false boost kills (`transient_soc_spared++`).
 *   2. Activity-Gated Post-Touch Interactive Launch/Exit Tail:
 *      - Touch arms a `50`-window (`800 ms`) interactive window (`post_touch_windows`)
 *        when cool and display is on (cleared immediately on screen-off or thermal
 *        backoff).
 *      - Within `post_touch_windows > 0` (cool, `!warm_cap`, `sustained < 188`),
 *        ONLY when real rendering or CPU launch burst is present
 *        (`frm_delta >= 2 || sub_delta >= 2 || cpu_p_peak_pm >= 450 || dl_level >= 1`),
 *        arms a `10`-window (`160 ms`) transition tail:
 *          * Tier 1: A725H >= 2381, X925 >= 2592, L3 >= 941, GPU >= 672, DDR >= 6400
 *          * Tier 2 (`dl_level >= 2 || (cpu_p_peak_pm >= 700 && (sub_delta >= 2 || frm_delta >= 2))`):
 *            A725H >= 2678, X925 >= 2976, L3 >= 1133, GPU >= 960, DDR >= 8533
 *      - On static idle screens (even after an accidental tap), zero activity ->
 *        tail is NOT re-armed -> returns smoothly to `209 MHz` GPU / `4200` DDR.
 *   3. Instant Runtime Kill-Switch (`v94_knob_on == false`):
 *      - Reverts 100% transparently to exact PM v9.3 + PM v9.2 semantics.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V94_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V94_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV93Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V94                   1u
#define PLANC_PM_V94_SELFTEST_COUNT             10u

/* Chassis-aware thermal thresholds (universal silicon + battery protection) */
#define PLANC_V94_ABS_BACKOFF_SOC_C             78      /* >= 78 C ALWAYS hard backoff */
#define PLANC_V94_ABS_WARM_SOC_C                75      /* >= 75 C ALWAYS warm L1 cap */
#define PLANC_V94_CHASSIS_BACKOFF_BATT_CC       3850    /* >= 38.50 C enables 70 C SoC backoff */
#define PLANC_V94_CHASSIS_WARM_BATT_CC          3800    /* >= 38.00 C enables 65 C SoC warm cap */
#define PLANC_V94_SUSTAIN_THERM_WINDOWS         125u    /* 125 x 16 ms = 2.0 s continuous non-touch */

/* Activity-gated interactive launch/exit tail parameters */
#define PLANC_V94_POST_TOUCH_WINDOWS            50u     /* 50 x 16 ms = 800 ms post-touch window */
#define PLANC_V94_TAIL_HOLD_WINDOWS             10u     /* 10 x 16 ms = 160 ms per active burst */
#define PLANC_V94_ACTIVE_CPU_P_PM               450u    /* P-cluster busy >= 45% -> active launch */
#define PLANC_V94_HEAVY_CPU_P_PM                700u    /* P-cluster busy >= 70% + GPU -> Tier 2 */

/* Exact O81A OPP table values for PM v9.4 Tier 1 & Tier 2 interactive transition floors */
#define PLANC_V94_T1_CPU2_MHZ                   2381u   /* A725H opp-10 */
#define PLANC_V94_T1_CPU3_MHZ                   2592u   /* X925  opp-4  */
#define PLANC_V94_T1_L3_MHZ                     941u    /* L3    opp-5  */
#define PLANC_V94_T1_GPU_MHZ                    672u    /* Mali  opp-5  */
#define PLANC_V94_T1_DDR_MBPS                   6400u   /* DDR   opp-7  */

#define PLANC_V94_T2_CPU2_MHZ                   2678u   /* A725H opp-12 */
#define PLANC_V94_T2_CPU3_MHZ                   2976u   /* X925  opp-6  */
#define PLANC_V94_T2_L3_MHZ                     1133u   /* L3    opp-6  */
#define PLANC_V94_T2_GPU_MHZ                    960u    /* Mali  opp-7  */
#define PLANC_V94_T2_DDR_MBPS                   8533u   /* DDR   opp-8  */

typedef struct PlanCV94SmoothState {
    uint32_t post_touch_windows;
    uint32_t tail_hold_windows;
    uint8_t  tail_tier;                 /* 0 = inactive, 1 = T1, 2 = T2 */
    uint8_t  last_spared_flag;          /* 1 if current window spared transient 70..77 C */
    uint64_t transient_soc_spared;      /* cool-chassis 70..77 C windows spared false backoff */
    uint64_t tail_boost_windows;        /* total windows where v9.4 tail applied floors */
    uint64_t tier2_windows;             /* subset of tail windows at Tier 2 */
} PlanCV94SmoothState;

static inline void planc_v94_state_init(PlanCV94SmoothState *s)
{
    if (s == NULL) {
        return;
    }
    s->post_touch_windows = 0u;
    s->tail_hold_windows = 0u;
    s->tail_tier = 0u;
    s->last_spared_flag = 0u;
    s->transient_soc_spared = 0ULL;
    s->tail_boost_windows = 0ULL;
    s->tier2_windows = 0ULL;
}

static inline void planc_v94_state_clear_active(PlanCV94SmoothState *s)
{
    if (s == NULL) {
        return;
    }
    s->post_touch_windows = 0u;
    s->tail_hold_windows = 0u;
    s->tail_tier = 0u;
    s->last_spared_flag = 0u;
}

/*
 * Chassis-aware hard thermal backoff decision.
 * Fail-closed when battery telemetry is unavailable (`!planc_v92_batt_temp_sane`).
 * When `v94_knob_on == false`, delegates 100% to `planc_v92_thermal_backoff_active`.
 */
static inline bool planc_v94_thermal_backoff_active(
    const PlanCV92ThermalState *th,
    uint32_t sustained_windows,
    bool v94_knob_on)
{
    if (th == NULL) {
        return false;
    }
    if (!v94_knob_on) {
        return planc_v92_thermal_backoff_active(th);
    }
    if (th->therm_level >= PLANC_V92_THERM_BACKOFF_LEVEL) {
        return true;
    }
    const bool batt_sane = planc_v92_batt_temp_sane(th);
    if (batt_sane && th->batt_temp_cc >= PLANC_V92_THERM_BACKOFF_BATT_CC) {
        return true;
    }
    if (th->soc_valid) {
        if (th->soc_temp_c >= PLANC_V94_ABS_BACKOFF_SOC_C) {
            return true;
        }
        if (th->soc_temp_c >= PLANC_V92_THERM_BACKOFF_SOC_C) {
            const bool chassis_warm = !batt_sane ||
                                      (th->batt_temp_cc >= PLANC_V94_CHASSIS_BACKOFF_BATT_CC) ||
                                      (sustained_windows >= PLANC_V94_SUSTAIN_THERM_WINDOWS);
            if (chassis_warm) {
                return true;
            }
        }
    }
    return false;
}

/*
 * Chassis-aware warm pre-backoff L1 cap decision.
 */
static inline bool planc_v94_warm_cap_active(
    const PlanCV92ThermalState *th,
    uint32_t sustained_windows,
    bool v94_knob_on)
{
    if (th == NULL) {
        return false;
    }
    if (!v94_knob_on) {
        return planc_v92_warm_cap_active(th);
    }
    const bool batt_sane = planc_v92_batt_temp_sane(th);
    if (batt_sane && th->batt_temp_cc >= PLANC_V92_WARM_CAP_BATT_CC) {
        return true;
    }
    if (th->soc_valid) {
        if (th->soc_temp_c >= PLANC_V94_ABS_WARM_SOC_C) {
            return true;
        }
        if (th->soc_temp_c >= PLANC_V92_WARM_CAP_SOC_C) {
            const bool chassis_warm = !batt_sane ||
                                      (th->batt_temp_cc >= PLANC_V94_CHASSIS_WARM_BATT_CC) ||
                                      (sustained_windows >= PLANC_V94_SUSTAIN_THERM_WINDOWS);
            if (chassis_warm) {
                return true;
            }
        }
    }
    return false;
}

/*
 * Build an effective `PlanCV92ThermalState` for downstream v9.2/v9.3 helpers so
 * that cool-chassis transient 65..77 C CPU hotspot spikes do NOT falsely trip
 * v9.2's hard 70 C backoff / 65 C warm cap, while every true thermal event
 * (th >= 1, batt >= 40.5/41.5 C, soc >= 75/78 C, warm chassis, sustained >= 2 s,
 * or invalid battery sensor) passes through completely unaltered!
 */
static inline PlanCV92ThermalState planc_v94_effective_v92_thermal(
    const PlanCV92ThermalState *raw_th,
    uint32_t sustained_windows,
    bool v94_knob_on,
    bool *spared_backoff_out)
{
    PlanCV92ThermalState eff = { 0u, false, 30, false, 0 };
    if (spared_backoff_out != NULL) {
        *spared_backoff_out = false;
    }
    if (raw_th == NULL) {
        return eff;
    }
    eff = *raw_th;
    if (!v94_knob_on || !raw_th->soc_valid) {
        return eff;
    }
    const bool raw_bo = planc_v92_thermal_backoff_active(raw_th);
    const bool v94_bo = planc_v94_thermal_backoff_active(raw_th, sustained_windows, true);
    const bool v94_warm = planc_v94_warm_cap_active(raw_th, sustained_windows, true);
    if (!v94_warm && eff.soc_temp_c >= PLANC_V92_WARM_CAP_SOC_C) {
        /* Cool chassis transient 65..74 C: clamp effective view below 65 C for
         * v9.2/v9.3 hold helpers only. (If th >= 1, eff.therm_level still enforces
         * hard v9.2 backoff.) Real XringDvfsPolicyV2Core still sees raw soc_temp_c! */
        eff.soc_temp_c = PLANC_V92_WARM_CAP_SOC_C - 1;
        if (raw_bo && !v94_bo && spared_backoff_out != NULL) {
            *spared_backoff_out = true;
        }
    } else if (!v94_bo && v94_warm && eff.soc_temp_c >= PLANC_V92_THERM_BACKOFF_SOC_C) {
        /* Cool chassis 75..77 C (or 70..74 C with batt 38.0..38.49 C):
         * warm L1 cap IS active, hard backoff is not. */
        eff.soc_temp_c = PLANC_V92_THERM_BACKOFF_SOC_C - 1;
        if (raw_bo && spared_backoff_out != NULL) {
            *spared_backoff_out = true;
        }
    }
    return eff;
}

/*
 * Chassis-aware touch boost duration (ns) for PM v9.4.
 */
static inline uint64_t planc_v94_touch_boost_duration_ns(
    bool scroll_dvfs_on,
    bool deadline_boost_on,
    const PlanCV92ThermalState *raw_th,
    uint32_t sustained_windows,
    bool v94_knob_on)
{
    if (!v94_knob_on) {
        return planc_v93_touch_boost_duration_ns(scroll_dvfs_on, deadline_boost_on, raw_th);
    }
    const PlanCV92ThermalState eff = planc_v94_effective_v92_thermal(
        raw_th, sustained_windows, true, NULL);
    return planc_v93_touch_boost_duration_ns(scroll_dvfs_on, deadline_boost_on, &eff);
}

/*
 * Advance PM v9.4 interactive launch/exit tail state machine by one 16 ms window.
 */
static inline uint8_t planc_v94_tail_step(
    PlanCV94SmoothState *v94,
    const PlanCV92SustainState *s92,
    bool display_on,
    bool dl_knob_on,
    bool v94_knob_on,
    bool touch_boost_active,
    uint32_t dl_level,
    uint32_t sub_delta,
    uint32_t frm_delta,
    uint32_t cpu_p_peak_pm,
    const PlanCV92ThermalState *raw_th,
    bool spared_this_window)
{
    if (v94 == NULL) {
        return 0u;
    }
    v94->last_spared_flag = spared_this_window ? 1u : 0u;
    if (spared_this_window) {
        v94->transient_soc_spared++;
    }
    if (!display_on || !dl_knob_on || !v94_knob_on) {
        planc_v94_state_clear_active(v94);
        return 0u;
    }
    const uint32_t sust = (s92 != NULL) ? s92->sustained_windows : 0u;
    if (planc_v94_thermal_backoff_active(raw_th, sust, true) ||
        (s92 != NULL && (s92->therm_backed_off || s92->released))) {
        planc_v94_state_clear_active(v94);
        return 0u;
    }
    const bool warm = planc_v94_warm_cap_active(raw_th, sust, true) ||
                      (s92 != NULL && s92->l1_capped);
    if (warm) {
        v94->tail_hold_windows = 0u;
        v94->tail_tier = 0u;
        if (touch_boost_active) {
            v94->post_touch_windows = PLANC_V94_POST_TOUCH_WINDOWS;
        } else if (v94->post_touch_windows > 0u) {
            v94->post_touch_windows--;
        }
        return 0u;
    }

    if (touch_boost_active) {
        v94->post_touch_windows = PLANC_V94_POST_TOUCH_WINDOWS;
    } else if (v94->post_touch_windows > 0u) {
        v94->post_touch_windows--;
    }

    const bool active_work = (frm_delta >= 2u) ||
                             (sub_delta >= 2u) ||
                             (cpu_p_peak_pm >= PLANC_V94_ACTIVE_CPU_P_PM) ||
                             (dl_level >= 1u);
    const bool heavy_work  = (dl_level >= 2u) ||
                             (cpu_p_peak_pm >= PLANC_V94_HEAVY_CPU_P_PM &&
                              (sub_delta >= 2u || frm_delta >= 2u));

    if (v94->post_touch_windows > 0u && active_work) {
        v94->tail_hold_windows = PLANC_V94_TAIL_HOLD_WINDOWS;
        if (heavy_work) {
            v94->tail_tier = 2u;
        } else if (v94->tail_tier < 1u) {
            v94->tail_tier = 1u;
        }
    } else if (v94->tail_hold_windows > 0u) {
        v94->tail_hold_windows--;
        if (v94->tail_hold_windows == 0u) {
            v94->tail_tier = 0u;
        } else if (v94->tail_tier > 1u && !heavy_work) {
            /* Step Tier 2 smoothly down to Tier 1 once heavy peak passes */
            v94->tail_tier = 1u;
        }
    } else {
        v94->tail_tier = 0u;
    }

    return v94->tail_tier;
}

/* Helper: lift a single non-turbo CPU cluster respecting `thermal_cap_pct` */
static inline bool planc_v94_lift_cpu_cluster(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    uint32_t cluster,
    uint32_t want_mhz,
    uint32_t cap_pct)
{
    if (out == NULL || cluster >= XRING_DVFS_CLUSTER_COUNT) {
        return false;
    }
    uint32_t nt_cnt = 0u, tot_cnt = 0u;
    const uint32_t *opps = xring_dvfs_cluster_opps(cluster, &nt_cnt, &tot_cnt);
    (void)tot_cnt;
    if (opps == NULL || nt_cnt == 0u) {
        return false;
    }
    const uint32_t cap_idx = planc_v9_cap_idx(opps, nt_cnt, cap_pct);
    uint32_t want = xring_dvfs_pick_opp_ge(opps, nt_cnt, want_mhz);
    if (want > cap_idx) {
        want = cap_idx;
    }
    if (opps[want] > out->cpu_mhz[cluster]) {
        out->cpu_mhz[cluster] = opps[want];
        out->cpu_idx[cluster] = want;
        if (dvfs_st != NULL) {
            dvfs_st->cpu_idx[cluster] = want;
            dvfs_st->cpu_down_win[cluster] = 0u;
        }
        return true;
    }
    if (dvfs_st != NULL && opps[want] == out->cpu_mhz[cluster]) {
        dvfs_st->cpu_down_win[cluster] = 0u;
    }
    return false;
}

/*
 * Apply PM v9.4 interactive launch/exit tail floors cleanly ON TOP of PM v9.3,
 * strictly bounded by hard thermal ceilings and DDR MAX invariants.
 */
static inline bool planc_v94_apply_floors(
    PlanCV94SmoothState *v94,
    const PlanCV92SustainState *s92,
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    bool screen_off,
    bool dl_knob_on,
    bool v94_knob_on,
    const PlanCV92ThermalState *raw_th)
{
    if (out == NULL) {
        return false;
    }
    if (v94 == NULL || !v94_knob_on || !dl_knob_on || screen_off) {
        if (v94 != NULL && (!v94_knob_on || !dl_knob_on || screen_off)) {
            planc_v94_state_clear_active(v94);
        }
        return xring_dvfs_decision_check_invariants(out);
    }
    const uint32_t sust = (s92 != NULL) ? s92->sustained_windows : 0u;
    const bool hard_therm = planc_v94_thermal_backoff_active(raw_th, sust, true) ||
                            out->ddr_thermal_cap_active ||
                            (out->thermal_cap_pct < PLANC_V92_THERM_MIN_CAP_PCT);
    if (hard_therm || (s92 != NULL && (s92->therm_backed_off || s92->released))) {
        planc_v94_state_clear_active(v94);
        return xring_dvfs_decision_check_invariants(out);
    }
    if (v94->tail_hold_windows == 0u || v94->tail_tier == 0u ||
        planc_v94_warm_cap_active(raw_th, sust, true) ||
        (s92 != NULL && s92->l1_capped)) {
        return xring_dvfs_decision_check_invariants(out);
    }

    const uint32_t cap_pct = out->thermal_cap_pct;
    const bool is_t2 = (v94->tail_tier >= 2u);
    const uint32_t want_c2  = is_t2 ? PLANC_V94_T2_CPU2_MHZ : PLANC_V94_T1_CPU2_MHZ;
    const uint32_t want_c3  = is_t2 ? PLANC_V94_T2_CPU3_MHZ : PLANC_V94_T1_CPU3_MHZ;
    const uint32_t want_l3  = is_t2 ? PLANC_V94_T2_L3_MHZ   : PLANC_V94_T1_L3_MHZ;
    const uint32_t want_gpu = is_t2 ? PLANC_V94_T2_GPU_MHZ  : PLANC_V94_T1_GPU_MHZ;
    const uint32_t want_ddr = is_t2 ? PLANC_V94_T2_DDR_MBPS : PLANC_V94_T1_DDR_MBPS;

    bool raised = false;
    if (planc_v94_lift_cpu_cluster(dvfs_st, out, 2u, want_c2, cap_pct)) {
        raised = true;
    }
    if (planc_v94_lift_cpu_cluster(dvfs_st, out, 3u, want_c3, cap_pct)) {
        raised = true;
    }

    /* Lift L3 respecting cap_pct */
    {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        if (l3_opps != NULL && l3_cnt > 0u) {
            uint32_t l3_cap_idx = l3_cnt - 1u;
            if (cap_pct < 100u) {
                uint32_t cap_mhz = (uint32_t)(((uint64_t)l3_opps[l3_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
                l3_cap_idx = xring_dvfs_pick_opp_le(l3_opps, l3_cnt, cap_mhz);
            }
            uint32_t fl_idx = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, want_l3);
            if (fl_idx > l3_cap_idx) fl_idx = l3_cap_idx;
            if (l3_opps[fl_idx] > out->l3_mhz) {
                out->l3_mhz = l3_opps[fl_idx];
                if (dvfs_st != NULL && fl_idx > dvfs_st->l3_idx) {
                    dvfs_st->l3_idx = fl_idx;
                    dvfs_st->l3_down_win = 0u;
                }
                raised = true;
            }
        }
    }

    /* Lift GPU respecting cap_pct */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        if (gpu_opps != NULL && gpu_cnt > 0u) {
            uint32_t gpu_cap_idx = gpu_cnt - 1u;
            if (cap_pct < 100u) {
                uint32_t cap_mhz = (uint32_t)(((uint64_t)gpu_opps[gpu_cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
                gpu_cap_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, cap_mhz);
            }
            uint32_t fl_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, want_gpu);
            if (fl_idx > gpu_cap_idx) fl_idx = gpu_cap_idx;
            if (gpu_opps[fl_idx] > out->gpu_mhz) {
                out->gpu_mhz = gpu_opps[fl_idx];
                if (dvfs_st != NULL && fl_idx > dvfs_st->gpu_idx) {
                    dvfs_st->gpu_idx = fl_idx;
                    dvfs_st->gpu_down_win = 0u;
                }
                raised = true;
            }
        }
    }

    /* Lift DDR MIN strictly <= out->ddr_max_mbps (NEVER touches DDR MAX!) */
    {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        if (ddr_opps != NULL && ddr_cnt > 0u) {
            uint32_t ddr_cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, out->ddr_max_mbps);
            uint32_t fl_idx = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, want_ddr);
            if (fl_idx > ddr_cap_idx) fl_idx = ddr_cap_idx;
            if (ddr_opps[fl_idx] > out->ddr_min_mbps) {
                out->ddr_min_mbps = ddr_opps[fl_idx];
                if (dvfs_st != NULL && fl_idx > dvfs_st->ddr_min_idx) {
                    dvfs_st->ddr_min_idx = fl_idx;
                    dvfs_st->ddr_down_win = 0u;
                }
                raised = true;
            }
        }
    }

    if (raised) {
        v94->tail_boost_windows++;
        if (is_t2) {
            v94->tier2_windows++;
        }
    }
    return xring_dvfs_decision_check_invariants(out);
}

/* =========================================================================
 * Built-In Freestanding Self-Test (10/10 checks)
 * ========================================================================= */

static inline int planc_pm_v94_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;
    const PlanCV92ThermalState cool_spike = { 0u, true, 73, true, 3010 }; /* wave3.0a exact scenario */
    const PlanCV92ThermalState hot_abs    = { 0u, true, 78, true, 3010 };
    const PlanCV92ThermalState warm_batt  = { 0u, true, 71, true, 3850 };
    const PlanCV92ThermalState hot_batt   = { 0u, true, 52, true, 4150 };
    const PlanCV92ThermalState th1        = { 1u, true, 52, true, 3010 };
    const PlanCV92ThermalState no_batt    = { 0u, true, 70, false, 0 };

    /* 1. Cool-chassis 73 C transient spared backoff & warm cap when short burst */
    if (!planc_v94_thermal_backoff_active(&cool_spike, 10u, true) &&
        !planc_v94_warm_cap_active(&cool_spike, 10u, true)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. Hard safety red lines ALWAYS fire: th>=1, batt>=41.5C, soc>=78C, warm chassis 71C/38.5C */
    if (planc_v94_thermal_backoff_active(&th1, 0u, true) &&
        planc_v94_thermal_backoff_active(&hot_batt, 0u, true) &&
        planc_v94_thermal_backoff_active(&hot_abs, 0u, true) &&
        planc_v94_thermal_backoff_active(&warm_batt, 0u, true)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -2;
    }

    /* 3. Fail-closed when battery telemetry unavailable (70 C backs off just like v9.2!) */
    if (planc_v94_thermal_backoff_active(&no_batt, 0u, true) &&
        planc_v94_warm_cap_active(&no_batt, 0u, true)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -3;
    }

    /* 4. Sustained non-touch >= 2.0 s (125 windows) restores exact v9.2 65 C / 70 C video safety */
    {
        const PlanCV92ThermalState vid66 = { 0u, true, 66, true, 3400 };
        if (!planc_v94_warm_cap_active(&vid66, 124u, true) &&
            planc_v94_warm_cap_active(&vid66, 125u, true) &&
            !planc_v94_thermal_backoff_active(&cool_spike, 124u, true) &&
            planc_v94_thermal_backoff_active(&cool_spike, 125u, true)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Effective v9.2 thermal view spares cool 73 C transient (reports spared=true) while preserving >= 78 C */
    {
        bool spared1 = false, spared2 = false;
        PlanCV92ThermalState e1 = planc_v94_effective_v92_thermal(&cool_spike, 5u, true, &spared1);
        PlanCV92ThermalState e2 = planc_v94_effective_v92_thermal(&hot_abs, 5u, true, &spared2);
        if (spared1 && !planc_v92_thermal_backoff_active(&e1) && !planc_v92_warm_cap_active(&e1) &&
            !spared2 && planc_v92_thermal_backoff_active(&e2)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Kill-switch (v94_knob_on=false) reverts 100% identically to v9.2/v9.3 */
    {
        uint64_t tb_v94 = planc_v94_touch_boost_duration_ns(true, true, &cool_spike, 5u, true);
        uint64_t tb_off = planc_v94_touch_boost_duration_ns(true, true, &cool_spike, 5u, false);
        if (planc_v94_thermal_backoff_active(&cool_spike, 0u, false) &&
            tb_v94 == PLANC_V93_TOUCH_BOOST_NS && tb_off == 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Activity-gated post-touch launch tail: active launch -> Tier 1 / Tier 2; static idle -> 0 */
    {
        PlanCV94SmoothState v94;
        PlanCV92SustainState s92;
        planc_v94_state_init(&v94);
        planc_v92_sustain_init(&s92);
        /* Touch without any activity (e.g. accidental tap on static screen) -> tier 0 */
        uint8_t t_idle = planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 0u, 0u, 100u, &cool_spike, true);
        /* Post-touch app launch (2 Mali submits + 550 pm P-cluster) -> Tier 1 */
        uint8_t t_t1 = planc_v94_tail_step(&v94, &s92, true, true, true, false, 0u, 2u, 2u, 550u, &cool_spike, false);
        /* Heavy concurrent launch + compositor (750 pm P-cluster + 3 submits) -> Tier 2 */
        uint8_t t_t2 = planc_v94_tail_step(&v94, &s92, true, true, true, false, 0u, 3u, 2u, 750u, &cool_spike, false);
        if (t_idle == 0u && t_t1 == 1u && t_t2 == 2u && v94.transient_soc_spared == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Floor application lifts idle decision to exact T1 / T2 OPPs while preserving DDR MAX=9600 & turbo=false */
    {
        PlanCV94SmoothState v94;
        PlanCV92SustainState s92;
        xring_dvfs_v2_state_t dvfs;
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_init(&dvfs, &cfg);
        planc_v94_state_init(&v94);
        planc_v92_sustain_init(&s92);
        xring_dvfs_input_t in;
        for (uint32_t i = 0u; i < XRING_DVFS_CPU_COUNT; ++i) in.cpu_busy_pm[i] = 50u;
        in.gpu_busy_pm = 50u;
        in.touch_boost_active = false;
        in.frame_boost_active = false;
        in.thermal_valid = true;
        in.over_temp = false;
        in.soc_temp_c = 55;
        xring_dvfs_decision_t dec;
        bool ok = xring_dvfs_v2_step(&dvfs, &in, &dec);
        (void)planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 3u, 2u, 750u, &cool_spike, false);
        ok = ok && planc_v94_apply_floors(&v94, &s92, &dvfs, &dec, false, true, true, &cool_spike);
        if (ok &&
            dec.cpu_mhz[2] >= PLANC_V94_T2_CPU2_MHZ &&
            dec.cpu_mhz[3] >= PLANC_V94_T2_CPU3_MHZ &&
            dec.l3_mhz >= PLANC_V94_T2_L3_MHZ &&
            dec.gpu_mhz >= PLANC_V94_T2_GPU_MHZ &&
            dec.ddr_min_mbps >= PLANC_V94_T2_DDR_MBPS &&
            dec.ddr_max_mbps == XRING_DVFS_DDR_MAX_MBPS &&
            !dec.turbo_active &&
            v94.tail_boost_windows == 1ULL && v94.tier2_windows == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    /* 9. Screen-off and hard thermal immediately clear v9.4 tail state (0 stuck boost) */
    {
        PlanCV94SmoothState v94;
        PlanCV92SustainState s92;
        planc_v94_state_init(&v94);
        planc_v92_sustain_init(&s92);
        (void)planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 3u, 2u, 750u, &cool_spike, false);
        uint8_t t_off = planc_v94_tail_step(&v94, &s92, false, true, true, true, 0u, 3u, 2u, 750u, &cool_spike, false);
        (void)planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 3u, 2u, 750u, &cool_spike, false);
        uint8_t t_hot = planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 3u, 2u, 750u, &hot_abs, false);
        if (t_off == 0u && t_hot == 0u && v94.post_touch_windows == 0u && v94.tail_hold_windows == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -9;
        }
    }

    /* 10. Clean idle decay: after 10 quiet windows post-burst, tail drops cleanly to 0 */
    {
        PlanCV94SmoothState v94;
        PlanCV92SustainState s92;
        planc_v94_state_init(&v94);
        planc_v92_sustain_init(&s92);
        (void)planc_v94_tail_step(&v94, &s92, true, true, true, true, 0u, 3u, 2u, 750u, &cool_spike, false);
        uint8_t last_t = 2u;
        for (uint32_t w = 0u; w < PLANC_V94_TAIL_HOLD_WINDOWS; ++w) {
            last_t = planc_v94_tail_step(&v94, &s92, true, true, true, false, 0u, 0u, 0u, 100u, &cool_spike, false);
        }
        if (last_t == 0u && v94.tail_hold_windows == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -10;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V94_SELFTEST_COUNT) ? 0 : -11;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V94_CORE_H */
