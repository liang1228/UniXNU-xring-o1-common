/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV95Core.h
 *
 * perf-120hz v2.7 (Wave 3.0h) — Universal, App-Agnostic PM v9.5 DDR/L3
 * Bandwidth Unlock + Thermal-Bounded Benchmark OPP Knob, layered strictly
 * ON TOP of PlanCDvfsPolicyV94Core.h (preserving V7 8/8, V8 6/6, V9 8/8,
 * V9.1 8/8, V9.2 8/8, V9.3 8/8, V9.4 10/10 untouched).
 *
 * Primary-Source Audit & Live Silicon Evidence
 * (`outputs/o1-perf-audit/REPORT.md` Section 1 / Q1, live `wave3.0g` logs):
 *   1. 1T/2T A725H DDR 4200 Mbps Trap (`PlanCDvfsPolicyV7Core.h:L467-479`):
 *      V7 checks `eff_cluster_busy[3] >= 900/650` and `mem_score >= 4200/3000`
 *      for 9600/6400 Mbps, but falls through to `eff_cluster_busy[2] >= 700`
 *      (4200 Mbps = 44% of LPDDR5T-9600 peak!) for 1T and 2T memory-bound
 *      workloads scheduled on A725H (`cluster 2`, `cpu4..7`), capping CPU 1T
 *      `64M` read to 17.57-26.90 GB/s.
 *   2. GPU Compute/Bandwidth DDR + L3 Under-Voting & Headless Screen-Off Clamp:
 *      V7 L3 DVFS inspects ONLY CPU cluster busy (`PlanCDvfsPolicyV7Core.h:L392`),
 *      leaving DSU/L3 at 239 MHz during GPU-saturated compute (`BW_VEC4`), while
 *      `gpu_busy` 650..799 pm stays at 6400 Mbps / 672 MHz and `ComboDvfsV3`
 *      clamps dark-screen headless SSH GPU microbenches to 279 MHz / 4200 Mbps.
 *   3. Controlled Benchmark Reproducibility:
 *      Provides opt-in, strictly default-OFF (`perf120.bench_opp=0`) sustainable
 *      high-OPP lock (non-turbo CPU2=3043 / CPU3=3398, L3=1594, GPU=1200,
 *      DDR=9600) with fail-closed thermal auto-disengage (`th >= 1 || SoC >= 75 C
 *      || batt >= 41.0 C || thermal_cap_pct < 92 || !soc_valid`).
 *
 * Universal Workload-Driven PM v9.5 Policy (ZERO app/process names):
 *   - Fix 1 (CPU DDR + L3 Scaling, knob `perf120.v95_ddr=1`, default 1):
 *     When cool (`!v94_thermal_backoff && !v94_warm_cap && !s92_bo && !s92_passive
 *     && !ddr_thermal_cap_active && thermal_cap_pct >= 92 && !screen_off`):
 *       * Tier 3 (`eff_c3 >= 850 || (eff_c2 >= 850 && mem_score >= 1500) || mem_score >= 2200`):
 *         DDR >= 9600 Mbps, L3 >= 1440 MHz
 *       * Tier 2 (`eff_c2 >= 850 || eff_c3 >= 750 || mem_score >= 1500`):
 *         DDR >= 8533 Mbps, L3 >= 1286 MHz
 *       * Tier 1 (`eff_c2 >= 800 || mem_score >= 1200`):
 *         DDR >= 6400 Mbps, L3 >= 1133 MHz
 *   - Fix 2 (GPU Compute/BW DDR + L3 + OPP Scaling, knob `perf120.v95_ddr=1`):
 *     When Mali GPU utilization is genuinely heavy (`eff_gpu_busy >= 650`) and cool
 *     (`!v94_thermal_backoff && !v94_warm_cap` evaluated with `eff_sust = max(s92_sust,
 *     gpu_heavy_windows)` so headless screen-off compute still enforces the 2.0 s
 *     65 C / 70 C thermal red line!), AND either:
 *       * Cool short/interactive burst (`!screen_off && !s92_passive && s92_sust < 188`), OR
 *       * Pure GPU compute burst (`screen_off` OR (`eff_gpu_busy >= 800 && gpu_ewma >= 700 && frm_delta == 0`)):
 *     lifts DDR MIN to 8533 (`>= 650`) / 9600 (`>= 800`), L3 >= 1440 MHz, and GPU
 *     to 960 (`>= 650`) / 1200 (`>= 800`) — strictly clamped by `ddr_max_mbps` and
 *     `thermal_cap_pct`. Yields 100% on idle, 30 FPS light video, and Wave 2.5b
 *     thermal / sustained passive video replays.
 *   - Fix 3 (Thermal-Bounded Bench OPP Knob, `perf120.bench_opp=0|1`, default 0):
 *     Strictly OFF by default; when `1` and thermally safe, votes sustainable
 *     non-turbo OPPs; fail-closed auto-disengage with 3 C / 1.0 C hysteresis.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V95_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V95_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV94Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V95                   1u
#define PLANC_PM_V95_SELFTEST_COUNT             12u

/* Fix 1: High-utilization CPU cluster (A725H/X925) & mem_score DDR + L3 scaling */
#define PLANC_V95_CPU2_MID_PM                   800u
#define PLANC_V95_CPU2_HIGH_PM                  850u
#define PLANC_V95_CPU3_MID_PM                   750u
#define PLANC_V95_CPU3_HIGH_PM                  850u
#define PLANC_V95_MEM_SCORE_MID                 1200u
#define PLANC_V95_MEM_SCORE_HIGH                1500u
#define PLANC_V95_MEM_SCORE_PEAK                2200u

#define PLANC_V95_CPU_T1_DDR_MBPS               6400u   /* LPDDR5T opp-7 */
#define PLANC_V95_CPU_T1_L3_MHZ                 1133u   /* L3      opp-6 */
#define PLANC_V95_CPU_T2_DDR_MBPS               8533u   /* LPDDR5T opp-8 */
#define PLANC_V95_CPU_T2_L3_MHZ                 1286u   /* L3      opp-7 */
#define PLANC_V95_CPU_T3_DDR_MBPS               9600u   /* LPDDR5T opp-9 */
#define PLANC_V95_CPU_T3_L3_MHZ                 1440u   /* L3      opp-8 */

/* Fix 2: High-utilization GPU compute/bandwidth DDR + L3 + GPU OPP scaling */
#define PLANC_V95_GPU_HEAVY_PM                  650u
#define PLANC_V95_GPU_PEAK_PM                   800u
#define PLANC_V95_GPU_COMPUTE_EWMA_PM           700u
#define PLANC_V95_GPU_MID_DDR_MBPS              8533u   /* LPDDR5T opp-8 */
#define PLANC_V95_GPU_PEAK_DDR_MBPS             9600u   /* LPDDR5T opp-9 */
#define PLANC_V95_GPU_L3_FLOOR_MHZ              1440u   /* L3      opp-8 */
#define PLANC_V95_GPU_MID_MHZ                   960u    /* Mali    opp-7 */
#define PLANC_V95_GPU_PEAK_MHZ                  1200u   /* Mali    opp-9 */

/* Fix 3: Thermal-bounded benchmark OPP knob (OFF by default, fail-closed!) */
#define PLANC_V95_BENCH_MAX_SOC_C               75      /* >= 75 C fail-closed disengage */
#define PLANC_V95_BENCH_RESUME_SOC_C            72      /* <= 72 C resume hysteresis */
#define PLANC_V95_BENCH_MAX_BATT_CC             4100    /* >= 41.00 C fail-closed disengage */
#define PLANC_V95_BENCH_RESUME_BATT_CC          4000    /* <= 40.00 C resume hysteresis */
#define PLANC_V95_BENCH_MIN_CAP_PCT             92u     /* < 92% cap fail-closed disengage */

#define PLANC_V95_BENCH_CPU0_MHZ                1795u   /* A520  opp-9  (non-turbo max) */
#define PLANC_V95_BENCH_CPU1_MHZ                1891u   /* A725L opp-9  (non-turbo max) */
#define PLANC_V95_BENCH_CPU2_MHZ                3043u   /* A725H opp-15 (non-turbo max) */
#define PLANC_V95_BENCH_CPU3_MHZ                3398u   /* X925  opp-9  (non-turbo max; NEVER 3590 turbo) */
#define PLANC_V95_BENCH_L3_MHZ                  1594u   /* L3    opp-9 */
#define PLANC_V95_BENCH_GPU_MHZ                 1200u   /* Mali  opp-9 */
#define PLANC_V95_BENCH_DDR_MBPS                9600u   /* LPDDR5T opp-9 */

typedef struct PlanCV95DdrOptState {
    uint32_t gpu_heavy_windows;
    uint32_t gpu_quiet_windows;
    uint8_t  bench_active_now;
    uint8_t  bench_therm_latched;
    uint8_t  reserved0;
    uint8_t  reserved1;
    uint64_t cpu_ddr_boost_windows;
    uint64_t gpu_ddr_boost_windows;
    uint64_t bench_opp_windows;
    uint64_t bench_therm_trips;
    uint64_t therm_yield_windows;
} PlanCV95DdrOptState;

static inline void planc_v95_state_init(PlanCV95DdrOptState *s)
{
    if (s == NULL) {
        return;
    }
    s->gpu_heavy_windows = 0u;
    s->gpu_quiet_windows = 0u;
    s->bench_active_now = 0u;
    s->bench_therm_latched = 0u;
    s->reserved0 = 0u;
    s->reserved1 = 0u;
    s->cpu_ddr_boost_windows = 0ULL;
    s->gpu_ddr_boost_windows = 0ULL;
    s->bench_opp_windows = 0ULL;
    s->bench_therm_trips = 0ULL;
    s->therm_yield_windows = 0ULL;
}

/* Exact V7 mem_score formula: sum(P-cores cpu4..9) + (sum(E-cores cpu0..3) >> 2). */
static inline uint32_t planc_v95_mem_score(const xring_dvfs_input_t *in)
{
    if (in == NULL) {
        return 0u;
    }
    uint32_t e_sum = 0u;
    uint32_t p_sum = 0u;
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        uint32_t b = in->cpu_busy_pm[c];
        if (b > XRING_DVFS_BUSY_PM_MAX) {
            b = XRING_DVFS_BUSY_PM_MAX;
        }
        if (c < 4u) {
            e_sum += b;
        } else {
            p_sum += b;
        }
    }
    return p_sum + (e_sum >> 2);
}

/* Fail-closed thermal guard for `perf120.bench_opp=1`. */
static inline bool planc_v95_bench_opp_thermal_safe(
    const PlanCV92ThermalState *raw_th,
    const xring_dvfs_decision_t *dec)
{
    if (raw_th == NULL || dec == NULL) {
        return false;
    }
    if (raw_th->therm_level >= PLANC_V92_THERM_BACKOFF_LEVEL) {
        return false;
    }
    if (!raw_th->soc_valid || raw_th->soc_temp_c >= PLANC_V95_BENCH_MAX_SOC_C) {
        return false;
    }
    if (raw_th->batt_valid) {
        if (!planc_v92_batt_temp_sane(raw_th) ||
            raw_th->batt_temp_cc >= PLANC_V95_BENCH_MAX_BATT_CC) {
            return false;
        }
    }
    if (dec->ddr_thermal_cap_active || dec->thermal_cap_pct < PLANC_V95_BENCH_MIN_CAP_PCT) {
        return false;
    }
    return true;
}

static inline bool planc_v95_bench_opp_can_resume(
    const PlanCV92ThermalState *raw_th,
    const xring_dvfs_decision_t *dec)
{
    if (!planc_v95_bench_opp_thermal_safe(raw_th, dec)) {
        return false;
    }
    if (raw_th->soc_temp_c > PLANC_V95_BENCH_RESUME_SOC_C) {
        return false;
    }
    if (raw_th->batt_valid && raw_th->batt_temp_cc > PLANC_V95_BENCH_RESUME_BATT_CC) {
        return false;
    }
    return true;
}

/* Lift L3 respecting `thermal_cap_pct` and syncing V7 hysteresis state. */
static inline bool planc_v95_lift_l3(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    uint32_t want_mhz,
    uint32_t cap_pct)
{
    if (out == NULL || want_mhz == 0u) {
        return false;
    }
    uint32_t l3_cnt = 0u;
    const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
    if (l3_opps == NULL || l3_cnt == 0u) {
        return false;
    }
    const uint32_t cap_idx = planc_v9_cap_idx(l3_opps, l3_cnt, cap_pct);
    uint32_t fl_idx = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, want_mhz);
    if (fl_idx > cap_idx) {
        fl_idx = cap_idx;
    }
    if (l3_opps[fl_idx] > out->l3_mhz) {
        out->l3_mhz = l3_opps[fl_idx];
        if (dvfs_st != NULL) {
            if (fl_idx > dvfs_st->l3_idx) {
                dvfs_st->l3_idx = fl_idx;
            }
            dvfs_st->l3_down_win = 0u;
        }
        return true;
    }
    if (dvfs_st != NULL && l3_opps[fl_idx] == out->l3_mhz) {
        const bool held = (dvfs_st->l3_down_win > 0u);
        dvfs_st->l3_down_win = 0u;
        return held;
    }
    return false;
}

/* Lift Mali GPU respecting `thermal_cap_pct` and syncing V7 hysteresis state. */
static inline bool planc_v95_lift_gpu(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    uint32_t want_mhz,
    uint32_t cap_pct)
{
    if (out == NULL || want_mhz == 0u) {
        return false;
    }
    uint32_t gpu_cnt = 0u;
    const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
    if (gpu_opps == NULL || gpu_cnt == 0u) {
        return false;
    }
    const uint32_t cap_idx = planc_v9_cap_idx(gpu_opps, gpu_cnt, cap_pct);
    uint32_t fl_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, want_mhz);
    if (fl_idx > cap_idx) {
        fl_idx = cap_idx;
    }
    if (gpu_opps[fl_idx] > out->gpu_mhz) {
        out->gpu_mhz = gpu_opps[fl_idx];
        if (dvfs_st != NULL) {
            if (fl_idx > dvfs_st->gpu_idx) {
                dvfs_st->gpu_idx = fl_idx;
            }
            dvfs_st->gpu_down_win = 0u;
        }
        return true;
    }
    if (dvfs_st != NULL && gpu_opps[fl_idx] == out->gpu_mhz) {
        const bool held = (dvfs_st->gpu_down_win > 0u);
        dvfs_st->gpu_down_win = 0u;
        return held;
    }
    return false;
}

/* Lift LPDDR5T MIN strictly <= out->ddr_max_mbps (NEVER touches DDR MAX!). */
static inline bool planc_v95_lift_ddr(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    uint32_t want_mbps)
{
    if (out == NULL || want_mbps == 0u) {
        return false;
    }
    uint32_t ddr_cnt = 0u;
    const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
    if (ddr_opps == NULL || ddr_cnt == 0u) {
        return false;
    }
    const uint32_t cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, out->ddr_max_mbps);
    uint32_t fl_idx = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, want_mbps);
    if (fl_idx > cap_idx) {
        fl_idx = cap_idx;
    }
    if (ddr_opps[fl_idx] > out->ddr_min_mbps) {
        out->ddr_min_mbps = ddr_opps[fl_idx];
        if (dvfs_st != NULL) {
            if (fl_idx > dvfs_st->ddr_min_idx) {
                dvfs_st->ddr_min_idx = fl_idx;
            }
            dvfs_st->ddr_down_win = 0u;
        }
        return true;
    }
    if (dvfs_st != NULL && ddr_opps[fl_idx] == out->ddr_min_mbps) {
        const bool held = (dvfs_st->ddr_down_win > 0u);
        dvfs_st->ddr_down_win = 0u;
        return held;
    }
    return false;
}

/*
 * Advance PM v9.5 state and apply DDR/L3 bandwidth unlock + optional
 * thermal-bounded bench OPP strictly ON TOP of PM v9.4.
 *
 * When `v95_ddr_knob_on == false && bench_opp_knob_on == false`, performs a
 * 100% transparent passthrough without altering V7..V9.4 decisions.
 */
static inline bool planc_v95_step_and_apply(
    PlanCV95DdrOptState *v95,
    const PlanCV92SustainState *s92,
    xring_dvfs_v2_state_t *dvfs_st,
    const xring_dvfs_input_t *in,
    xring_dvfs_decision_t *out,
    bool screen_off,
    bool touch_boost_active,
    uint32_t frm_delta,
    bool v94_knob_on,
    bool v95_ddr_knob_on,
    bool bench_opp_knob_on,
    const PlanCV92ThermalState *raw_th)
{
    if (out == NULL) {
        return false;
    }

    uint32_t raw_gpu = (in != NULL) ? in->gpu_busy_pm : 0u;
    if (raw_gpu > XRING_DVFS_BUSY_PM_MAX) {
        raw_gpu = XRING_DVFS_BUSY_PM_MAX;
    }
    const uint32_t gpu_ewma = (dvfs_st != NULL) ? dvfs_st->gpu_ewma_pm : raw_gpu;
    const uint32_t eff_gpu_busy = (raw_gpu > gpu_ewma) ? raw_gpu : gpu_ewma;

    /* Track continuous non-touch heavy GPU compute duration (even when screen_off) */
    if (v95 != NULL) {
        if (touch_boost_active) {
            v95->gpu_heavy_windows = 0u;
            v95->gpu_quiet_windows = 0u;
        } else if (eff_gpu_busy >= PLANC_V95_GPU_HEAVY_PM) {
            v95->gpu_quiet_windows = 0u;
            if (v95->gpu_heavy_windows < 0xFFFFFFFFu) {
                v95->gpu_heavy_windows++;
            }
        } else {
            if (v95->gpu_quiet_windows < PLANC_V92_QUIET_RESET_WINDOWS) {
                v95->gpu_quiet_windows++;
            }
            if (v95->gpu_quiet_windows >= PLANC_V92_QUIET_RESET_WINDOWS) {
                v95->gpu_heavy_windows = 0u;
            }
        }
    }

    /* Fix 3: Thermal-bounded benchmark OPP knob (OFF by default, fail-closed!) */
    if (bench_opp_knob_on) {
        const bool safe = planc_v95_bench_opp_thermal_safe(raw_th, out);
        bool engaged = false;
        if (!safe) {
            if (v95 != NULL) {
                if (v95->bench_therm_latched == 0u) {
                    v95->bench_therm_trips++;
                }
                v95->bench_therm_latched = 1u;
                v95->bench_active_now = 0u;
            }
        } else if (v95 != NULL && v95->bench_therm_latched != 0u) {
            if (planc_v95_bench_opp_can_resume(raw_th, out)) {
                v95->bench_therm_latched = 0u;
                engaged = true;
            } else {
                v95->bench_active_now = 0u;
            }
        } else {
            engaged = true;
        }

        if (engaged) {
            const uint32_t cap_pct = out->thermal_cap_pct;
            (void)planc_v94_lift_cpu_cluster(dvfs_st, out, 0u, PLANC_V95_BENCH_CPU0_MHZ, cap_pct);
            (void)planc_v94_lift_cpu_cluster(dvfs_st, out, 1u, PLANC_V95_BENCH_CPU1_MHZ, cap_pct);
            (void)planc_v94_lift_cpu_cluster(dvfs_st, out, 2u, PLANC_V95_BENCH_CPU2_MHZ, cap_pct);
            (void)planc_v94_lift_cpu_cluster(dvfs_st, out, 3u, PLANC_V95_BENCH_CPU3_MHZ, cap_pct);
            (void)planc_v95_lift_l3(dvfs_st, out, PLANC_V95_BENCH_L3_MHZ, cap_pct);
            (void)planc_v95_lift_gpu(dvfs_st, out, PLANC_V95_BENCH_GPU_MHZ, cap_pct);
            (void)planc_v95_lift_ddr(dvfs_st, out, PLANC_V95_BENCH_DDR_MBPS);
            if (v95 != NULL) {
                v95->bench_active_now = 1u;
                v95->bench_opp_windows++;
            }
            return xring_dvfs_decision_check_invariants(out);
        }
    } else if (v95 != NULL) {
        v95->bench_active_now = 0u;
        v95->bench_therm_latched = 0u;
    }

    /* Instant kill-switch: when v95_ddr == 0, preserve V7..V9.4 semantics 100% */
    if (!v95_ddr_knob_on) {
        return xring_dvfs_decision_check_invariants(out);
    }

    const uint32_t eff_c2 = out->cluster_busy_pm[2];
    const uint32_t eff_c3 = out->cluster_busy_pm[3];
    const uint32_t mem_score = planc_v95_mem_score(in);

    const uint32_t s92_sust = (s92 != NULL) ? s92->sustained_windows : 0u;
    const uint32_t v95_gpu_sust = (v95 != NULL) ? v95->gpu_heavy_windows : 0u;
    const uint32_t eff_sust = (s92_sust >= v95_gpu_sust) ? s92_sust : v95_gpu_sust;

    const bool v94_bo = planc_v94_thermal_backoff_active(raw_th, eff_sust, v94_knob_on);
    const bool v94_warm = planc_v94_warm_cap_active(raw_th, eff_sust, v94_knob_on);
    const bool s92_bo = (s92 != NULL && s92->therm_backed_off);
    const bool therm_ok = !v94_bo && !v94_warm && !s92_bo &&
                          !out->ddr_thermal_cap_active &&
                          (out->thermal_cap_pct >= PLANC_V92_THERM_MIN_CAP_PCT);

    const bool cpu_demand = (!screen_off) &&
                            ((eff_c2 >= PLANC_V95_CPU2_MID_PM) ||
                             (eff_c3 >= PLANC_V95_CPU3_MID_PM) ||
                             (mem_score >= PLANC_V95_MEM_SCORE_MID));
    const bool gpu_demand = (eff_gpu_busy >= PLANC_V95_GPU_HEAVY_PM);

    if (!therm_ok) {
        if (v95 != NULL && (cpu_demand || gpu_demand)) {
            v95->therm_yield_windows++;
        }
        return xring_dvfs_decision_check_invariants(out);
    }

    const bool s92_passive = (s92 != NULL && (s92->l1_capped || s92->released));
    const uint32_t cap_pct = out->thermal_cap_pct;

    /* Fix 1: High-utilization CPU cluster (A725H / X925) DDR + L3 bandwidth scaling */
    if (cpu_demand && !s92_passive) {
        uint32_t want_ddr = 0u;
        uint32_t want_l3 = 0u;
        if (eff_c3 >= PLANC_V95_CPU3_HIGH_PM ||
            (eff_c2 >= PLANC_V95_CPU2_HIGH_PM && mem_score >= PLANC_V95_MEM_SCORE_HIGH) ||
            mem_score >= PLANC_V95_MEM_SCORE_PEAK) {
            want_ddr = PLANC_V95_CPU_T3_DDR_MBPS;
            want_l3  = PLANC_V95_CPU_T3_L3_MHZ;
        } else if (eff_c2 >= PLANC_V95_CPU2_HIGH_PM ||
                   eff_c3 >= PLANC_V95_CPU3_MID_PM ||
                   mem_score >= PLANC_V95_MEM_SCORE_HIGH) {
            want_ddr = PLANC_V95_CPU_T2_DDR_MBPS;
            want_l3  = PLANC_V95_CPU_T2_L3_MHZ;
        } else {
            want_ddr = PLANC_V95_CPU_T1_DDR_MBPS;
            want_l3  = PLANC_V95_CPU_T1_L3_MHZ;
        }

        const bool l_ddr = planc_v95_lift_ddr(dvfs_st, out, want_ddr);
        const bool l_l3  = planc_v95_lift_l3(dvfs_st, out, want_l3, cap_pct);
        if (v95 != NULL && (l_ddr || l_l3)) {
            v95->cpu_ddr_boost_windows++;
        }
    }

    /* Fix 2: High-utilization GPU compute/bandwidth DDR + L3 + GPU OPP scaling */
    if (gpu_demand) {
        const bool short_cool_window = (!screen_off) && (!s92_passive) &&
                                       (s92_sust < PLANC_V92_SUSTAIN_L1_CAP_WINDOWS);
        const bool headless_compute  = screen_off;
        const bool offscreen_compute = (frm_delta == 0u) &&
                                       (eff_gpu_busy >= PLANC_V95_GPU_PEAK_PM) &&
                                       (gpu_ewma >= PLANC_V95_GPU_COMPUTE_EWMA_PM);
        if (short_cool_window || headless_compute || offscreen_compute) {
            const bool is_peak = (eff_gpu_busy >= PLANC_V95_GPU_PEAK_PM);
            const uint32_t want_ddr = is_peak ? PLANC_V95_GPU_PEAK_DDR_MBPS : PLANC_V95_GPU_MID_DDR_MBPS;
            const uint32_t want_gpu = is_peak ? PLANC_V95_GPU_PEAK_MHZ      : PLANC_V95_GPU_MID_MHZ;

            const bool l_ddr = planc_v95_lift_ddr(dvfs_st, out, want_ddr);
            const bool l_l3  = planc_v95_lift_l3(dvfs_st, out, PLANC_V95_GPU_L3_FLOOR_MHZ, cap_pct);
            const bool l_gpu = planc_v95_lift_gpu(dvfs_st, out, want_gpu, cap_pct);
            if (v95 != NULL && (l_ddr || l_l3 || l_gpu)) {
                v95->gpu_ddr_boost_windows++;
            }
        }
    }

    return xring_dvfs_decision_check_invariants(out);
}

/* =========================================================================
 * Built-In Freestanding Self-Test (12/12 checks, stack < 1 KiB, 0 libc)
 * ========================================================================= */

static inline void planc_v95_st_fill_in(
    xring_dvfs_input_t *in,
    uint32_t cpu_all,
    uint32_t gpu_pm,
    int32_t soc_c)
{
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        in->cpu_busy_pm[c] = cpu_all;
    }
    in->gpu_busy_pm = gpu_pm;
    in->touch_boost_active = false;
    in->frame_boost_active = false;
    in->thermal_valid = true;
    in->over_temp = false;
    in->soc_temp_c = soc_c;
}

static inline int planc_pm_v95_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t dvfs;
    xring_dvfs_input_t in;
    xring_dvfs_decision_t dec;
    PlanCV92SustainState s92;
    PlanCV95DdrOptState v95;

    const PlanCV92ThermalState cool   = { 0u, true, 48, true, 3400 };
    const PlanCV92ThermalState soc75  = { 0u, true, 75, true, 3400 };
    const PlanCV92ThermalState soc72  = { 0u, true, 72, true, 3400 };
    const PlanCV92ThermalState bat41  = { 0u, true, 50, true, 4100 };
    const PlanCV92ThermalState bat40  = { 0u, true, 50, true, 4000 };
    const PlanCV92ThermalState th1    = { 1u, true, 50, true, 3400 };
    const PlanCV92ThermalState inv_s  = { 0u, false, 30, true, 3400 };

    /* 1. mem_score exact match & >1000 clamping */
    planc_v95_st_fill_in(&in, 0u, 0u, 48);
    in.cpu_busy_pm[0] = 400u;
    in.cpu_busy_pm[4] = 1500u; /* clamped to 1000 */
    in.cpu_busy_pm[5] = 800u;
    if (planc_v95_mem_score(&in) == (1800u + (400u >> 2)) && planc_v95_mem_score(NULL) == 0u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. Fix 1: 1T saturated A725H trapped at 4200 in V7 -> unlocked to 8533 + L3 >= 1286 in V9.5 */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    in.cpu_busy_pm[4] = 980u;
    if (xring_dvfs_v2_step(&dvfs, &in, &dec) && dec.ddr_min_mbps == 4200u &&
        planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
        dec.ddr_min_mbps == 8533u && dec.ddr_max_mbps == 9600u && dec.l3_mhz >= 1286u &&
        v95.cpu_ddr_boost_windows == 1ULL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -2;
    }

    /* 3. Fix 1: 2T saturated A725H & 1T X925 unlock 9600 Mbps + L3 >= 1440 MHz */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    in.cpu_busy_pm[4] = 980u;
    in.cpu_busy_pm[5] = 980u;
    bool ok2t = xring_dvfs_v2_step(&dvfs, &in, &dec) && dec.ddr_min_mbps == 4200u &&
                planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
                dec.ddr_min_mbps == 9600u && dec.l3_mhz >= 1440u;
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    in.cpu_busy_pm[8] = 860u; /* 1T X925: V7 only gave 6400 (<900), V9.5 unlocks 9600! */
    bool okx9 = xring_dvfs_v2_step(&dvfs, &in, &dec) && dec.ddr_min_mbps == 6400u &&
                planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
                dec.ddr_min_mbps == 9600u && dec.l3_mhz >= 1440u;
    if (ok2t && okx9) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -3;
    }

    /* 4. Fix 1 mid-tier (eff_c2=820 -> 6400) & idle/light CPU (120 pm -> 0 boost) */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    in.cpu_busy_pm[4] = 820u;
    bool ok_mid = xring_dvfs_v2_step(&dvfs, &in, &dec) &&
                  planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
                  dec.ddr_min_mbps == 6400u && dec.l3_mhz >= 1133u;
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 120u, 0u, 48);
    bool ok_idle = xring_dvfs_v2_step(&dvfs, &in, &dec);
    const uint32_t ddr_idle_b = dec.ddr_min_mbps;
    ok_idle = ok_idle &&
              planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
              dec.ddr_min_mbps == ddr_idle_b && v95.cpu_ddr_boost_windows == 0ULL;
    if (ok_mid && ok_idle) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -4;
    }

    /* 5. Fix 2: Heavy GPU (700 -> 8533/1440/960; 900 -> 9600/1440/1200) fixes V7 239 MHz L3 starvation */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 50u, 700u, 48);
    bool ok_g7 = xring_dvfs_v2_step(&dvfs, &in, &dec) && dec.l3_mhz == 239u &&
                 planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
                 dec.ddr_min_mbps == 8533u && dec.l3_mhz >= 1440u && dec.gpu_mhz >= 960u;
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v95_st_fill_in(&in, 50u, 900u, 48);
    bool ok_g9 = xring_dvfs_v2_step(&dvfs, &in, &dec) &&
                 planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool) &&
                 dec.ddr_min_mbps == 9600u && dec.l3_mhz >= 1440u && dec.gpu_mhz == 1200u;
    if (ok_g7 && ok_g9) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -5;
    }

    /* 6. Fix 2: Dark-screen headless SSH GPU compute escapes 279/4200 clamp; screen-off idle stays low */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 40u, 900u, 48);
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    /* Simulate ComboDvfsV3 screen-off clamp */
    dec.gpu_mhz = 279u;
    dec.ddr_min_mbps = 4200u;
    dec.l3_mhz = 239u;
    bool ok_hl = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, false, &cool) &&
                 dec.gpu_mhz == 1200u && dec.l3_mhz >= 1440u && dec.ddr_min_mbps == 9600u;
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 40u, 0u, 48);
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    dec.gpu_mhz = 279u;
    dec.ddr_min_mbps = 4200u;
    bool ok_hli = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, false, &cool) &&
                  dec.gpu_mhz == 279u && dec.ddr_min_mbps == 4200u && v95.gpu_ddr_boost_windows == 0ULL;
    if (ok_hl && ok_hli) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -6;
    }

    /* 7. Kill-switch (v95_ddr=0, bench_opp=0): 100% passthrough */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    in.cpu_busy_pm[4] = 980u;
    in.cpu_busy_pm[5] = 980u;
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    const uint32_t ks_ddr = dec.ddr_min_mbps;
    const uint32_t ks_l3  = dec.l3_mhz;
    if (planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, false, false, &cool) &&
        dec.ddr_min_mbps == ks_ddr && dec.l3_mhz == ks_l3 &&
        v95.cpu_ddr_boost_windows == 0ULL && v95.gpu_ddr_boost_windows == 0ULL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -7;
    }

    /* 8. Thermal red line for v95_ddr=1: yields completely on th>=1, SoC>=75, batt>=41.0, cap<92 */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 76);
    in.cpu_busy_pm[4] = 980u;
    in.cpu_busy_pm[5] = 980u;
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    const uint32_t th_ddr = dec.ddr_min_mbps;
    bool y1 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &soc75) &&
              dec.ddr_min_mbps == th_ddr;
    bool y2 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &th1) &&
              dec.ddr_min_mbps == th_ddr;
    bool y3 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &bat41) &&
              dec.ddr_min_mbps == th_ddr;
    if (y1 && y2 && y3 && v95.therm_yield_windows == 3ULL && v95.cpu_ddr_boost_windows == 0ULL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -8;
    }

    /* 9. Passive sustained video red line (s92.l1_capped + frm_delta > 0): Fix 1 & Fix 2 yield */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    s92.sustained_windows = PLANC_V92_SUSTAIN_L1_CAP_WINDOWS;
    s92.l1_capped = true;
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 700u, 52);
    in.cpu_busy_pm[4] = 950u;
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    const uint32_t pv_ddr = dec.ddr_min_mbps;
    const uint32_t pv_l3  = dec.l3_mhz;
    if (planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 1u, true, true, false, &cool) &&
        dec.ddr_min_mbps == pv_ddr && dec.l3_mhz == pv_l3 &&
        v95.cpu_ddr_boost_windows == 0ULL && v95.gpu_ddr_boost_windows == 0ULL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -9;
    }

    /* 10. Fix 3 (bench_opp=1 cool): votes sustainable non-turbo high OPPs (even screen_off) */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    if (planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &cool) &&
        v95.bench_active_now == 1u && v95.bench_opp_windows == 1ULL &&
        dec.cpu_mhz[2] == PLANC_V95_BENCH_CPU2_MHZ &&
        dec.cpu_mhz[3] == PLANC_V95_BENCH_CPU3_MHZ &&
        dec.l3_mhz == PLANC_V95_BENCH_L3_MHZ &&
        dec.gpu_mhz == PLANC_V95_BENCH_GPU_MHZ &&
        dec.ddr_min_mbps == PLANC_V95_BENCH_DDR_MBPS &&
        dec.ddr_max_mbps == XRING_DVFS_DDR_MAX_MBPS &&
        !dec.turbo_active) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -10;
    }

    /* 11. Fix 3 fail-closed disengage on SoC>=75, batt>=41.0, th>=1, !soc_valid + hysteresis resume */
    bool f1 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &soc75) &&
              v95.bench_active_now == 0u;
    bool f2 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &soc72) &&
              v95.bench_active_now == 1u;
    bool f3 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &bat41) &&
              v95.bench_active_now == 0u;
    bool f4 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &bat40) &&
              v95.bench_active_now == 1u;
    bool f5 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &th1) &&
              v95.bench_active_now == 0u;
    bool f6 = planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, true, false, 0u, true, true, true, &inv_s) &&
              v95.bench_active_now == 0u;
    if (f1 && f2 && f3 && f4 && f5 && f6 && v95.bench_therm_trips >= 3ULL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -11;
    }

    /* 12. Clean idle decay: after bench_opp=0 / quiet load, returns to GPU<=279, DDR<=4200, L3<=334 */
    xring_dvfs_v2_init(&dvfs, &cfg);
    planc_v92_sustain_init(&s92);
    planc_v95_state_init(&v95);
    planc_v95_st_fill_in(&in, 20u, 0u, 48);
    (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
    (void)planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, true, &cool);
    uint32_t settle = 0u;
    for (uint32_t w = 1u; w <= 30u; ++w) {
        (void)xring_dvfs_v2_step(&dvfs, &in, &dec);
        (void)planc_v95_step_and_apply(&v95, &s92, &dvfs, &in, &dec, false, false, 0u, true, true, false, &cool);
        if (settle == 0u && dec.gpu_mhz <= 279u && dec.ddr_min_mbps <= 4200u && dec.l3_mhz <= 334u) {
            settle = w;
        }
    }
    if (settle > 0u && settle <= 24u && v95.bench_active_now == 0u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -12;
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V95_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V95_CORE_H */
