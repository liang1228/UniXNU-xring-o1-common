/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV91Core.h
 *
 * perf-120hz v2.2 (Wave 2.5b) — universal, app-agnostic PM v9.1 heavy-frame
 * GPU/DDR DVFS hold & Mali-busy deadline coupling, layered strictly ON TOP of
 * PlanCDvfsPolicyV9Core.h (V7 8/8 + V8 6/6 + V9 8/8 untouched).
 *
 * Live Wave 2.5 silicon root cause (`outputs/unified-pack-20261209/wave2.5-live/usb-live.log`):
 *   During heavy intermittent GPU workloads (e.g. Photos Tungsten tile renders
 *   `fr=10560..11112`: `w=9,288..16,866 us`, `mali us=7,984..10,729 us`,
 *   interleaved with 50-200 ms CPU decode/layout gaps):
 *     1. PM v9 `v9DlLevel` inspected ONLY display-swap `wait_us`, ignoring
 *        real Mali execution time (`busyUsDelta`) and live `inflightUs` from
 *        offscreen/pre-compositor renders (Photos, Safari, CoreImage, etc.).
 *     2. PM v9 `planc_v9_apply_deadline_floors()` had ZERO hold duration:
 *        a single `L2` event lifted GPU to 672 MHz for one 16 ms window only,
 *        then on the very next CPU-decode gap window `v9DlLevel==0`,
 *        `v9Dense==false`, `sparse_idle` engaged, `V8 scrollBurst` gated off,
 *        and `step_down_max=2` collapsed GPU back to 279/209 MHz and DDR to
 *        4200 Mbps within 48-144 ms — forcing the next heavy frame to run 4.3x
 *        slower at 279 MHz (`mali us=10,729 us` vs `925..1,208 us` at 1200 MHz).
 *
 * Universal Workload-Driven Fix (zero app/process names):
 *   1. `planc_v91_effective_deadline_level(wait_us, mali_busy_us_delta, inflight_us)`:
 *      Takes `max` deadline level across display GPU tail, window Mali busy
 *      time, and in-flight Mali job duration (`>= 4 ms -> L1`, `>= 8.333 ms -> L2`).
 *      Light 10/24/30 FPS video (`<= 2 ms` Mali, `< 4 ms` wait) always stays L0.
 *   2. `PlanCV91DeadlineHold`:
 *      Bounded hold (`L1`: 16 windows = 256 ms; `L2`: 22 windows = 352 ms)
 *      starting at GPU >= 672 MHz / L3 >= 768 (L1) or GPU >= 960 MHz / L3 >= 941 /
 *      DDR >= 6400 (L2), escalating up to 1200 MHz / DDR 8533 on repeated heavy
 *      frames inside the active burst, and suppressing `sparse_idle` ONLY while
 *      the heavy burst hold is active.
 *   3. Strict Zero-Lock & Thermal/Screen-Off Red Lines:
 *      - Light frames (`raw_level == 0`) NEVER refresh `hold_windows`.
 *      - Screen-off, knob-off (`perf120.deadline_boost=0`), `thermal_cap_pct < 85`,
 *        or `ddr_thermal_cap_active` IMMEDIATELY clear the hold.
 *      - After quiet gaps > 352 ms, V7/V2 hysteresis decays cleanly back to
 *        GPU <= 279 MHz & DDR <= 4200 Mbps within <= 0.5 s total.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V91_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V91_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV9Core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V91                   1u
#define PLANC_PM_V91_SELFTEST_COUNT             8u

/* Workload-agnostic heavy-GPU thresholds (aligned with 120 Hz 8.333 ms budget) */
#define PLANC_V91_HEAVY_MALI_L1_US              4000ULL  /* >= 4.0 ms Mali work or inflight -> L1 */
#define PLANC_V91_HEAVY_MALI_L2_US              8333ULL  /* >= 8.333 ms Mali work or inflight -> L2 */

/* Bounded multi-frame burst hold durations (16 ms governor windows) */
#define PLANC_V91_HOLD_L1_WINDOWS               16u      /* 16 x 16 ms = 256 ms */
#define PLANC_V91_HOLD_L2_WINDOWS               22u      /* 22 x 16 ms = 352 ms */
#define PLANC_V91_STREAK_MAX                    8u

/* Initial & escalated floors (strictly clamped to thermal cap & ddr_max_mbps) */
#define PLANC_V91_L1_GPU_FLOOR_MHZ              672u     /* idx 5 (2.4x over 279 MHz) */
#define PLANC_V91_L2_GPU_FLOOR_MHZ              960u     /* idx 7 (3.4x over 279 MHz) */
#define PLANC_V91_L1_L3_FLOOR_MHZ               768u
#define PLANC_V91_L2_L3_FLOOR_MHZ               941u
#define PLANC_V91_L1_DDR_FLOOR_MBPS             6400u
#define PLANC_V91_L2_SUSTAINED_DDR_FLOOR_MBPS   8533u

typedef struct PlanCV91DeadlineHold {
    uint32_t hold_windows;
    uint32_t floor_gpu_mhz;
    uint32_t floor_l3_mhz;
    uint32_t floor_ddr_mbps;
    uint32_t heavy_streak;
    uint64_t hold_active_windows;
    uint64_t escalations;
    uint64_t mali_triggers;
} PlanCV91DeadlineHold;

static inline void planc_v91_hold_init(PlanCV91DeadlineHold *h)
{
    if (h == NULL) {
        return;
    }
    h->hold_windows = 0u;
    h->floor_gpu_mhz = 0u;
    h->floor_l3_mhz = 0u;
    h->floor_ddr_mbps = 0u;
    h->heavy_streak = 0u;
    h->hold_active_windows = 0ULL;
    h->escalations = 0ULL;
    h->mali_triggers = 0ULL;
}

static inline void planc_v91_hold_clear(PlanCV91DeadlineHold *h)
{
    if (h == NULL) {
        return;
    }
    h->hold_windows = 0u;
    h->floor_gpu_mhz = 0u;
    h->floor_l3_mhz = 0u;
    h->floor_ddr_mbps = 0u;
    h->heavy_streak = 0u;
}

static inline uint32_t planc_v91_mali_level(uint64_t mali_busy_us_delta, uint64_t inflight_us)
{
    const uint64_t peak = (mali_busy_us_delta > inflight_us) ? mali_busy_us_delta : inflight_us;
    if (peak >= PLANC_V91_HEAVY_MALI_L2_US) {
        return 2u;
    }
    if (peak >= PLANC_V91_HEAVY_MALI_L1_US) {
        return 1u;
    }
    return 0u;
}

/*
 * Universal workload-driven deadline pressure level (0, 1, or 2):
 * combines display-swap GPU tail (`wait_us`), real window Mali busy time
 * (`mali_busy_us_delta`), and currently in-flight Mali job duration (`inflight_us`).
 */
static inline uint32_t planc_v91_effective_deadline_level(
    uint32_t wait_us,
    uint64_t mali_busy_us_delta,
    uint64_t inflight_us)
{
    const uint32_t wl = violin_v2_deadline_level(wait_us);
    const uint32_t ml = planc_v91_mali_level(mali_busy_us_delta, inflight_us);
    return (wl >= ml) ? wl : ml;
}

/*
 * Advance the bounded heavy-frame hold state by one governor window.
 * Returns the effective deadline level (0, 1, or 2) for cadence/sparse gating:
 *   - raw_level > 0: arms/escalates/refreshes hold -> returns raw_level.
 *   - raw_level == 0 while hold_windows > 0: decrements hold -> returns 1
 *     (suppresses `sparse_idle` across the inter-frame CPU decode gap, never
 *     refreshing the countdown!).
 *   - hold_windows == 0 and raw_level == 0: returns 0 (normal idle / light video).
 */
static inline uint32_t planc_v91_hold_step(
    PlanCV91DeadlineHold *h,
    uint32_t raw_level,
    bool mali_contributed,
    bool display_on,
    bool knob_on)
{
    if (h == NULL) {
        return (display_on && knob_on) ? raw_level : 0u;
    }
    if (!display_on || !knob_on) {
        planc_v91_hold_clear(h);
        return 0u;
    }
    if (raw_level > 2u) {
        raw_level = 2u;
    }

    if (raw_level > 0u) {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        const bool was_active = (h->hold_windows > 0u);
        if (h->heavy_streak < PLANC_V91_STREAK_MAX) {
            h->heavy_streak++;
        }
        if (mali_contributed) {
            h->mali_triggers++;
        }

        const uint32_t base_gpu = (raw_level >= 2u) ? PLANC_V91_L2_GPU_FLOOR_MHZ : PLANC_V91_L1_GPU_FLOOR_MHZ;
        uint32_t want_gpu = base_gpu;
        if (was_active && h->floor_gpu_mhz >= PLANC_V91_L1_GPU_FLOOR_MHZ) {
            const uint32_t cur_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, h->floor_gpu_mhz);
            uint32_t next_idx = cur_idx + raw_level;
            if (next_idx >= gpu_cnt) {
                next_idx = gpu_cnt - 1u;
            }
            if (gpu_opps[next_idx] > want_gpu) {
                want_gpu = gpu_opps[next_idx];
            }
        }
        if (want_gpu > h->floor_gpu_mhz) {
            h->floor_gpu_mhz = want_gpu;
            h->escalations++;
        }

        const uint32_t want_l3 = (h->floor_gpu_mhz >= PLANC_V91_L2_GPU_FLOOR_MHZ)
            ? PLANC_V91_L2_L3_FLOOR_MHZ : PLANC_V91_L1_L3_FLOOR_MHZ;
        if (want_l3 > h->floor_l3_mhz) {
            h->floor_l3_mhz = want_l3;
        }

        uint32_t want_ddr = PLANC_V91_L1_DDR_FLOOR_MBPS;
        if (raw_level >= 2u && h->heavy_streak >= 2u) {
            want_ddr = PLANC_V91_L2_SUSTAINED_DDR_FLOOR_MBPS;
        }
        if (want_ddr > h->floor_ddr_mbps) {
            h->floor_ddr_mbps = want_ddr;
        }

        const uint32_t want_hold = (raw_level >= 2u) ? PLANC_V91_HOLD_L2_WINDOWS : PLANC_V91_HOLD_L1_WINDOWS;
        if (want_hold > h->hold_windows) {
            h->hold_windows = want_hold;
        }
        h->hold_active_windows++;
        return raw_level;
    }

    if (h->hold_windows > 0u) {
        h->hold_windows--;
        if (h->hold_windows > 0u) {
            h->hold_active_windows++;
            return 1u;
        }
        /* Hold expired cleanly: clear floors so V7 hysteresis decays to idle */
        planc_v91_hold_clear(h);
    }
    return 0u;
}

/*
 * Apply active PM v9.1 heavy-burst hold floors to `out` and sync `dvfs_st`.
 * Enforces identical thermal & screen-off red lines as V8/V9; immediately
 * clears hold state if thermal throttling or DDR thermal cap engages.
 */
static inline bool planc_v91_apply_hold_floors(
    PlanCV91DeadlineHold *h,
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    bool screen_off,
    bool knob_on)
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
    if (out->ddr_thermal_cap_active || out->thermal_cap_pct < PLANC_V9_DEADLINE_MIN_THERM_CAP_PCT) {
        planc_v91_hold_clear(h);
        return xring_dvfs_decision_check_invariants(out);
    }
    if (h->hold_windows == 0u || h->floor_gpu_mhz == 0u) {
        return xring_dvfs_decision_check_invariants(out);
    }

    /* 1. GPU floor clamped to thermal cap */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        const uint32_t cap_idx = planc_v9_cap_idx(gpu_opps, gpu_cnt, out->thermal_cap_pct);
        uint32_t want = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, h->floor_gpu_mhz);
        if (want > cap_idx) {
            want = cap_idx;
        }
        if (gpu_opps[want] > out->gpu_mhz) {
            out->gpu_mhz = gpu_opps[want];
            if (dvfs_st != NULL) {
                dvfs_st->gpu_idx = want;
                dvfs_st->gpu_down_win = 0u;
            }
        } else if (dvfs_st != NULL && gpu_opps[want] == out->gpu_mhz) {
            dvfs_st->gpu_down_win = 0u;
        }
    }

    /* 2. L3 floor clamped to thermal cap */
    if (h->floor_l3_mhz > 0u) {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        const uint32_t cap_idx = planc_v9_cap_idx(l3_opps, l3_cnt, out->thermal_cap_pct);
        uint32_t want = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, h->floor_l3_mhz);
        if (want > cap_idx) {
            want = cap_idx;
        }
        if (l3_opps[want] > out->l3_mhz) {
            out->l3_mhz = l3_opps[want];
            if (dvfs_st != NULL) {
                dvfs_st->l3_idx = want;
                dvfs_st->l3_down_win = 0u;
            }
        } else if (dvfs_st != NULL && l3_opps[want] == out->l3_mhz) {
            dvfs_st->l3_down_win = 0u;
        }
    }

    /* 3. DDR MIN floor clamped <= ddr_max_mbps (DDR MAX untouched) */
    if (h->floor_ddr_mbps > 0u) {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        const uint32_t cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, out->ddr_max_mbps);
        uint32_t want = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, h->floor_ddr_mbps);
        if (want > cap_idx) {
            want = cap_idx;
        }
        if (ddr_opps[want] > out->ddr_min_mbps) {
            out->ddr_min_mbps = ddr_opps[want];
            if (dvfs_st != NULL) {
                dvfs_st->ddr_min_idx = want;
                dvfs_st->ddr_down_win = 0u;
            }
        } else if (dvfs_st != NULL && ddr_opps[want] == out->ddr_min_mbps) {
            dvfs_st->ddr_down_win = 0u;
        }
    }

    return xring_dvfs_decision_check_invariants(out);
}

/* =========================================================================
 * Built-In Freestanding Self-Test (8/8 checks)
 * ========================================================================= */

static inline int planc_pm_v91_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Workload-agnostic level detection across display wait, Mali busy, and inflight */
    {
        const bool light0 = (planc_v91_effective_deadline_level(1500u, 1800ULL, 0ULL) == 0u) &&
                            (planc_v91_effective_deadline_level(3999u, 3999ULL, 3999ULL) == 0u);
        const bool wait1  = (planc_v91_effective_deadline_level(4000u, 0ULL, 0ULL) == 1u);
        const bool mali1  = (planc_v91_effective_deadline_level(0u, 4500ULL, 0ULL) == 1u);
        const bool inf1   = (planc_v91_effective_deadline_level(0u, 0ULL, 5000ULL) == 1u);
        const bool wait2  = (planc_v91_effective_deadline_level(9288u, 0ULL, 0ULL) == 2u);
        const bool mali2  = (planc_v91_effective_deadline_level(0u, 10729ULL, 0ULL) == 2u);
        const bool inf2   = (planc_v91_effective_deadline_level(0u, 0ULL, 8333ULL) == 2u);
        if (light0 && wait1 && mali1 && inf1 && wait2 && mali2 && inf2) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Single L2 heavy frame (e.g. Photos w=16.8 ms) lifts immediately to 960 MHz / DDR 6400 & holds 22w */
    {
        PlanCV91DeadlineHold h;
        planc_v91_hold_init(&h);
        const uint32_t eff = planc_v91_hold_step(&h, 2u, false, true, true);
        if (eff == 2u && h.floor_gpu_mhz == 960u && h.floor_l3_mhz == 941u &&
            h.floor_ddr_mbps == 6400u && h.hold_windows == PLANC_V91_HOLD_L2_WINDOWS) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Repeated heavy frames inside burst escalate 672 -> 806 -> 1200 MHz & DDR 8533 */
    {
        PlanCV91DeadlineHold h;
        planc_v91_hold_init(&h);
        (void)planc_v91_hold_step(&h, 1u, true, true, true);
        const uint32_t g1 = h.floor_gpu_mhz;
        (void)planc_v91_hold_step(&h, 1u, true, true, true);
        const uint32_t g2 = h.floor_gpu_mhz;
        (void)planc_v91_hold_step(&h, 2u, true, true, true);
        const uint32_t g3 = h.floor_gpu_mhz;
        (void)planc_v91_hold_step(&h, 2u, true, true, true);
        const uint32_t g4 = h.floor_gpu_mhz;
        if (g1 == 672u && g2 == 806u && g3 == 1075u && g4 == 1200u &&
            h.floor_ddr_mbps == 8533u && h.mali_triggers == 4ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Intermittent heavy burst (10 ms frame every 8 windows = 128 ms gap): NEVER drops to 279 MHz */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        PlanCV9Cadence cad;
        planc_v9_cadence_init(&cad);
        PlanCV91DeadlineHold h;
        planc_v91_hold_init(&h);
        uint32_t min_gpu = 9999u, min_ddr = 99999u, sparse_during_burst = 0u;
        for (uint32_t w = 0u; w < 48u; ++w) {
            const uint32_t frm = ((w % 8u) == 0u) ? 1u : 0u;
            const uint64_t mali_us = frm ? 10000ULL : 0ULL;
            const uint32_t raw_dl = planc_v91_effective_deadline_level(0u, mali_us, 0ULL);
            const uint32_t eff_dl = planc_v91_hold_step(&h, raw_dl, raw_dl > 0u, true, true);
            const uint32_t last4 = planc_v9_cadence_push(&cad, frm);
            const bool dense = planc_v9_cadence_dense(frm, last4, false, eff_dl);
            const bool relief = planc_v9_sparse_relief(true, true, dense, mali_us, 0ULL);
            if (relief) sparse_during_burst++;
            xring_dvfs_input_t in;
            planc_v9_fill_input(&in, 80u, planc_gpu_busy_pm_v9(frm, frm, false, mali_us, 0ULL, 16000ULL, relief),
                                false, false, 48);
            xring_dvfs_decision_t dec;
            (void)xring_dvfs_v2_step(&st, &in, &dec);
            (void)planc_v91_apply_hold_floors(&h, &st, &dec, false, true);
            if (dec.gpu_mhz < min_gpu) min_gpu = dec.gpu_mhz;
            if (dec.ddr_min_mbps < min_ddr) min_ddr = dec.ddr_min_mbps;
        }
        if (min_gpu >= 960u && min_ddr >= 6400u && sparse_during_burst == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Light 24/30 FPS video (<= 2 ms Mali, < 4 ms wait): hold stays 0, sparse_idle stays 100% active */
    {
        PlanCV91DeadlineHold h;
        planc_v91_hold_init(&h);
        PlanCV9Cadence cad;
        planc_v9_cadence_init(&cad);
        uint32_t sparse_cnt = 0u;
        for (uint32_t w = 0u; w < 60u; ++w) {
            const uint32_t frm = ((w % 2u) == 0u) ? 1u : 0u;
            const uint64_t mali_us = frm ? 1800ULL : 0ULL;
            const uint32_t raw_dl = planc_v91_effective_deadline_level(frm ? 1900u : 0u, mali_us, 0ULL);
            const uint32_t eff_dl = planc_v91_hold_step(&h, raw_dl, false, true, true);
            const uint32_t last4 = planc_v9_cadence_push(&cad, frm);
            const bool dense = planc_v9_cadence_dense(frm, last4, false, eff_dl);
            if (planc_v9_sparse_relief(true, true, dense, mali_us, 0ULL)) {
                sparse_cnt++;
            }
        }
        if (h.hold_windows == 0u && h.hold_active_windows == 0ULL && sparse_cnt == 60u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Zero frequency lock: after L2 burst stops, decays back to GPU <= 279 & DDR <= 4200 within <= 40w */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        PlanCV91DeadlineHold h;
        planc_v91_hold_init(&h);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 45);
        xring_dvfs_decision_t dec;
        (void)planc_v91_hold_step(&h, 2u, true, true, true);
        (void)planc_v91_hold_step(&h, 2u, true, true, true);
        (void)xring_dvfs_v2_step(&st, &in, &dec);
        (void)planc_v91_apply_hold_floors(&h, &st, &dec, false, true);
        const uint32_t peak_gpu = dec.gpu_mhz;
        const uint32_t peak_ddr = dec.ddr_min_mbps;
        uint32_t settle = 0u;
        for (uint32_t w = 1u; w <= 45u; ++w) {
            (void)planc_v91_hold_step(&h, 0u, false, true, true);
            (void)xring_dvfs_v2_step(&st, &in, &dec);
            (void)planc_v91_apply_hold_floors(&h, &st, &dec, false, true);
            if (settle == 0u && dec.gpu_mhz <= 279u && dec.ddr_min_mbps <= 4200u) {
                settle = w;
            }
        }
        if (peak_gpu == 1200u && peak_ddr == 8533u && h.hold_windows == 0u && settle >= 22u && settle <= 40u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Thermal red lines: DERATE_L1 (<85%) & over_temp DDR thermal cap immediately clear hold */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        PlanCV91DeadlineHold h1, h2;
        planc_v91_hold_init(&h1);
        planc_v91_hold_init(&h2);
        (void)planc_v91_hold_step(&h1, 2u, true, true, true);
        (void)planc_v91_hold_step(&h2, 2u, true, true, true);
        xring_dvfs_input_t in;
        xring_dvfs_decision_t d1, d2;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 88); /* DERATE_L1 -> 75% */
        (void)xring_dvfs_v2_step(&st, &in, &d1);
        const uint32_t g1 = d1.gpu_mhz, m1 = d1.ddr_min_mbps;
        (void)planc_v91_apply_hold_floors(&h1, &st, &d1, false, true);
        planc_v9_fill_input(&in, 30u, 0u, false, false, 96); /* DERATE_L3 -> DDR cap */
        in.over_temp = true;
        (void)xring_dvfs_v2_step(&st, &in, &d2);
        const uint32_t g2 = d2.gpu_mhz, m2 = d2.ddr_min_mbps;
        (void)planc_v91_apply_hold_floors(&h2, &st, &d2, false, true);
        if (h1.hold_windows == 0u && d1.gpu_mhz == g1 && d1.ddr_min_mbps == m1 &&
            h2.hold_windows == 0u && d2.gpu_mhz == g2 && d2.ddr_min_mbps == m2 && d2.ddr_thermal_cap_active) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Screen-off and knob-off immediately clear hold (no stuck floors) */
    {
        PlanCV91DeadlineHold h1, h2;
        planc_v91_hold_init(&h1);
        planc_v91_hold_init(&h2);
        (void)planc_v91_hold_step(&h1, 2u, true, true, true);
        (void)planc_v91_hold_step(&h2, 2u, true, true, true);
        const uint32_t e_off = planc_v91_hold_step(&h1, 2u, true, false, true);
        const uint32_t e_knb = planc_v91_hold_step(&h2, 2u, true, true, false);
        if (e_off == 0u && h1.hold_windows == 0u && h1.floor_gpu_mhz == 0u &&
            e_knb == 0u && h2.hold_windows == 0u && h2.floor_gpu_mhz == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V91_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V91_CORE_H */
