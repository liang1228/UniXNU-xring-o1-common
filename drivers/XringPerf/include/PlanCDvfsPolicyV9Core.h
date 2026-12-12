/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * PlanCDvfsPolicyV9Core.h
 *
 * perf-120hz v2 (Wave 2.4) — freestanding pure-C11 XringPm v8 -> v9 smart
 * touch / animation DVFS policy, layered strictly ON TOP of the verified
 * PlanCDvfsPolicyV8Core.h (V7 8/8 + V8 6/6 selftests untouched).
 *
 * Wave 2.3 live-silicon evidence (live-mirror/usb-live.log, 54 heartbeats):
 *
 *   (A) Touch-to-boost latency is bounded by the blind 16 ms governor sleep.
 *       `xringPmGovernorThread` does `IOSleep(XRING_DVFS_WINDOW_MS)` and only
 *       then samples `violin_touch_seq`, so a touch-down is noticed after a
 *       uniformly distributed 0..16 ms (+ timer leeway) delay. The first
 *       response frame therefore frequently renders at idle clocks
 *       (GPU 279 MHz / CPU 334/418/691 MHz / DDR 4200), which V7's own header
 *       documents as an 81 ms cold frame on Return-to-Home.
 *       Fix: "touch sentinel" — while the screen is on, the touch driver is
 *       ready and NO touch boost is active, the 16 ms window is slept as
 *       4 x 4 ms slices and the governor runs immediately when
 *       `violin_touch_seq` moves (mean detection 8 ms -> 2 ms, worst 16 -> 4 ms).
 *       Zero extra wakeups while boosted or with the screen off.
 *
 *   (B) Sparse-frame idle power burn. HB#041..HB#053 (130 s): steady 10.0 FPS,
 *       tch=+0, Mali busy only 13 ms / 10 s (0.13 %), yet GPU held at 557 MHz,
 *       CPU at 643/1018/1555 MHz and kernel_task 10.7 %. Root cause: V7
 *       `kFrameBoostNs` = 120 ms > 100 ms frame interval, so `frame_boost_active`
 *       never expires at >= 8.3 FPS, and the frame-count heuristic reports
 *       350 pm for a 130 us frame. V8 additionally sustains its scroll burst at
 *       ANY >= 12.5 FPS cadence once entered (`was_active && frm >= 1`, 5-window
 *       hold), e.g. a 24/30 FPS video started by a tap keeps GPU 672 / DDR 6400 /
 *       L3 768 for the whole video.
 *       Fix: frame-cadence classifier (>= 3 frames per 4 windows ~= >= 47 FPS
 *       or >= 2 frames in one window = dense). Sparse cadence with <= 2 ms of
 *       real Mali execution per window gets: no frame-boost arming, Mali-time
 *       busy only (no count heuristic), and no V8 burst sustain.
 *
 *   (C) GPU-completion-bound frames. 231 steady fast-path samples:
 *       w p50 3488 us / avg 4968 us / max 32848 us (c ~ 0, f ~ 8 us).
 *       Fix: deadline boost from the display's per-frame GPU tail
 *       (ViolinFrameDeadlineCoreV2.h): late (>= 4 ms) -> GPU >= max(knee, cur+1),
 *       L3 >= 768; missed refresh (>= 8.333 ms) -> GPU >= max(knee, cur+2),
 *       DDR >= 6400. Escalates one/two OPPs per late window and decays through
 *       the unchanged V7 hysteresis (no frequency lock).
 *
 * Red lines (identical to V8): never under screen-off, never when
 * `ddr_thermal_cap_active`, never when `thermal_cap_pct < 85`, every floor is
 * clamped to the thermal cap index, DDR MAX untouched, V7/V8 state synced so
 * hysteresis decays normally. Every behaviour has a live COM4 knob:
 * `perf120.touch_kick`, `perf120.sparse_idle`, `perf120.deadline_boost`.
 */
#ifndef VIOLIN_PLANC_DVFS_POLICY_V9_CORE_H
#define VIOLIN_PLANC_DVFS_POLICY_V9_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "PlanCDvfsPolicyV8Core.h"
#include "ViolinFrameDeadlineCoreV2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_PLANC_DVFS_V9                 1u
#define PLANC_PM_V9_SELFTEST_COUNT           8u

/* (A) Touch sentinel */
#define PLANC_V9_SENTINEL_SLICE_MS           4u
#define PLANC_V9_SENTINEL_SLICES             4u
#if (PLANC_V9_SENTINEL_SLICE_MS * PLANC_V9_SENTINEL_SLICES) != XRING_DVFS_WINDOW_MS
#error "touch sentinel slices must tile exactly one XRING_DVFS_WINDOW_MS window"
#endif

/* (B) Frame cadence / sparse-frame idle relief */
#define PLANC_V9_CADENCE_WINDOWS             4u
#define PLANC_V9_DENSE_FRAMES                3u       /* >= 3 frames / 64 ms ~ >= 47 FPS */
#define PLANC_V9_SPARSE_GPU_BUSY_US          2000ULL  /* <= 2 ms Mali execution per window */

/* (C) Deadline boost */
#define PLANC_V9_DEADLINE_MIN_THERM_CAP_PCT  PLANC_V8_MIN_THERM_CAP_PCT
#define PLANC_V9_DEADLINE_DDR_FLOOR_MBPS     6400u
#define PLANC_V9_DEADLINE_L3_FLOOR_MHZ       768u

/* ------------------------------------------------------------------------- */
/* (A) Touch sentinel                                                        */
/* ------------------------------------------------------------------------- */

static inline bool planc_v9_sentinel_armed(bool knob_on, bool display_on,
                                           bool touch_ready, bool touch_boost_active)
{
    return knob_on && display_on && touch_ready && !touch_boost_active;
}

static inline uint32_t planc_v9_sentinel_slices(bool armed)
{
    return armed ? PLANC_V9_SENTINEL_SLICES : 1u;
}

static inline uint32_t planc_v9_sentinel_slice_ms(bool armed)
{
    return armed ? PLANC_V9_SENTINEL_SLICE_MS : XRING_DVFS_WINDOW_MS;
}

/* Window length in us to divide Mali busy time by: the fixed 16 ms on normal
 * windows (bit-identical to V7/V8), the true elapsed time on a sentinel-shortened
 * window (clamped to [1 ms, 16 ms]). */
static inline uint64_t planc_v9_window_us(bool kicked_early, uint64_t elapsed_us)
{
    const uint64_t full = (uint64_t)XRING_DVFS_WINDOW_MS * 1000ULL;
    if (!kicked_early) {
        return full;
    }
    if (elapsed_us < 1000ULL) {
        return 1000ULL;
    }
    return (elapsed_us > full) ? full : elapsed_us;
}

/* ------------------------------------------------------------------------- */
/* (B) Frame cadence + sparse-frame idle relief                              */
/* ------------------------------------------------------------------------- */

typedef struct PlanCV9Cadence {
    uint8_t  ring[PLANC_V9_CADENCE_WINDOWS];
    uint32_t pos;
    uint32_t sum;
    uint64_t sparse_windows;
    uint64_t dense_windows;
} PlanCV9Cadence;

static inline void planc_v9_cadence_init(PlanCV9Cadence *c)
{
    if (c == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < PLANC_V9_CADENCE_WINDOWS; ++i) {
        c->ring[i] = 0u;
    }
    c->pos = 0u;
    c->sum = 0u;
    c->sparse_windows = 0ULL;
    c->dense_windows = 0ULL;
}

/* Push this window's frame count; returns frames in the last 4 windows (incl. this one). */
static inline uint32_t planc_v9_cadence_push(PlanCV9Cadence *c, uint32_t frm_delta)
{
    if (c == NULL) {
        return frm_delta;
    }
    const uint32_t v = (frm_delta > 255u) ? 255u : frm_delta;
    c->sum -= c->ring[c->pos];
    c->ring[c->pos] = (uint8_t)v;
    c->sum += v;
    c->pos = (c->pos + 1u) % PLANC_V9_CADENCE_WINDOWS;
    return c->sum;
}

static inline bool planc_v9_cadence_dense(uint32_t frm_delta, uint32_t frames_last4,
                                          bool touch_boost_active, uint32_t deadline_level)
{
    return frm_delta >= 2u || frames_last4 >= PLANC_V9_DENSE_FRAMES ||
           touch_boost_active || deadline_level > 0u;
}

static inline bool planc_v9_sparse_relief(bool knob_on, bool display_on, bool dense,
                                          uint64_t busy_us_delta, uint64_t inflight_us)
{
    return knob_on && display_on && !dense &&
           busy_us_delta <= PLANC_V9_SPARSE_GPU_BUSY_US &&
           inflight_us < PLANC_GPU_INFLIGHT_MIN_US;
}

static inline uint32_t planc_gpu_busy_pm_v9(uint32_t sub_delta, uint32_t frm_delta,
                                            bool frame_boost_active, uint64_t busy_us_delta,
                                            uint64_t inflight_us, uint64_t window_us,
                                            bool sparse_relief)
{
    if (sparse_relief) {
        /* Real Mali execution share + live in-flight job only (no count heuristic) */
        return planc_gpu_busy_pm_v7(0u, 0u, false, busy_us_delta, inflight_us, window_us);
    }
    return planc_gpu_busy_pm_v7(sub_delta, frm_delta, frame_boost_active,
                                busy_us_delta, inflight_us, window_us);
}

static inline bool planc_v9_arm_frame_boost(uint32_t frm_delta, bool sparse_relief)
{
    return frm_delta > 0u && !sparse_relief;
}

/* V8 burst ENTRY already needs >= 3 consecutive frame windows (== dense); gating
 * the frame input by cadence only removes V8's indefinite sparse-cadence sustain. */
static inline uint32_t planc_v9_burst_frm_input(uint32_t frm_delta, bool dense, bool knob_on)
{
    return (!knob_on || dense) ? frm_delta : 0u;
}

/* ------------------------------------------------------------------------- */
/* (C) GPU deadline boost                                                    */
/* ------------------------------------------------------------------------- */

static inline uint32_t planc_v9_cap_idx(const uint32_t *opps, uint32_t cnt, uint32_t cap_pct)
{
    uint32_t cap_idx = cnt - 1u;
    if (cap_pct < 100u) {
        const uint32_t cap_mhz = (uint32_t)(((uint64_t)opps[cnt - 1u] * (uint64_t)cap_pct) / 100ULL);
        cap_idx = xring_dvfs_pick_opp_le(opps, cnt, cap_mhz);
    }
    return cap_idx;
}

static inline bool planc_v9_apply_deadline_floors(
    xring_dvfs_v2_state_t *dvfs_st,
    xring_dvfs_decision_t *out,
    uint32_t level,
    bool screen_off,
    bool knob_on)
{
    if (out == NULL) {
        return false;
    }
    if (!knob_on || level == 0u || screen_off) {
        return xring_dvfs_decision_check_invariants(out);
    }
    if (out->ddr_thermal_cap_active || out->thermal_cap_pct < PLANC_V9_DEADLINE_MIN_THERM_CAP_PCT) {
        return xring_dvfs_decision_check_invariants(out);
    }
    if (level > 2u) {
        level = 2u;
    }

    /* 1. GPU: >= max(672 MHz knee, current OPP + level), clamped to the thermal cap */
    {
        uint32_t gpu_cnt = 0u;
        const uint32_t *gpu_opps = xring_dvfs_gpu_opps(&gpu_cnt);
        const uint32_t cap_idx = planc_v9_cap_idx(gpu_opps, gpu_cnt, out->thermal_cap_pct);
        const uint32_t cur_idx = xring_dvfs_pick_opp_le(gpu_opps, gpu_cnt, out->gpu_mhz);
        const uint32_t knee_idx = xring_dvfs_pick_opp_ge(gpu_opps, gpu_cnt, P6_DVFS_GPU_KNEE_MHZ);
        uint32_t want = cur_idx + level;
        if (want > gpu_cnt - 1u) {
            want = gpu_cnt - 1u;
        }
        if (want < knee_idx) {
            want = knee_idx;
        }
        if (want > cap_idx) {
            want = cap_idx;
        }
        if (gpu_opps[want] > out->gpu_mhz) {
            out->gpu_mhz = gpu_opps[want];
            if (dvfs_st != NULL) {
                dvfs_st->gpu_idx = want;
                dvfs_st->gpu_down_win = 0u;
            }
        }
    }

    /* 2. L3 >= 768 MHz (backboardd/Mali fabric), clamped to the thermal cap */
    {
        uint32_t l3_cnt = 0u;
        const uint32_t *l3_opps = xring_dvfs_l3_opps(&l3_cnt);
        const uint32_t cap_idx = planc_v9_cap_idx(l3_opps, l3_cnt, out->thermal_cap_pct);
        uint32_t floor_idx = xring_dvfs_pick_opp_ge(l3_opps, l3_cnt, PLANC_V9_DEADLINE_L3_FLOOR_MHZ);
        if (floor_idx > cap_idx) {
            floor_idx = cap_idx;
        }
        if (out->l3_mhz < l3_opps[floor_idx]) {
            out->l3_mhz = l3_opps[floor_idx];
            if (dvfs_st != NULL) {
                dvfs_st->l3_idx = floor_idx;
                dvfs_st->l3_down_win = 0u;
            }
        }
    }

    /* 3. Missed refresh: DDR MIN >= 6400 Mbps, clamped <= ddr_max_mbps (MAX untouched) */
    if (level >= 2u) {
        uint32_t ddr_cnt = 0u;
        const uint32_t *ddr_opps = xring_dvfs_ddr_opps(&ddr_cnt);
        const uint32_t cap_idx = xring_dvfs_pick_opp_le(ddr_opps, ddr_cnt, out->ddr_max_mbps);
        uint32_t floor_idx = xring_dvfs_pick_opp_ge(ddr_opps, ddr_cnt, PLANC_V9_DEADLINE_DDR_FLOOR_MBPS);
        if (floor_idx > cap_idx) {
            floor_idx = cap_idx;
        }
        if (out->ddr_min_mbps < ddr_opps[floor_idx]) {
            out->ddr_min_mbps = ddr_opps[floor_idx];
            if (dvfs_st != NULL) {
                dvfs_st->ddr_min_idx = floor_idx;
                dvfs_st->ddr_down_win = 0u;
            }
        }
    }

    return xring_dvfs_decision_check_invariants(out);
}

/* ------------------------------------------------------------------------- */
/* Selftest helpers (also reused by host TDD)                                */
/* ------------------------------------------------------------------------- */

static inline void planc_v9_fill_input(xring_dvfs_input_t *in, uint32_t cpu_pm, uint32_t gpu_pm,
                                       bool touch, bool frame, int32_t temp_c)
{
    for (uint32_t c = 0u; c < XRING_DVFS_CPU_COUNT; ++c) {
        in->cpu_busy_pm[c] = cpu_pm;
    }
    in->gpu_busy_pm = gpu_pm;
    in->touch_boost_active = touch;
    in->frame_boost_active = frame;
    in->thermal_valid = true;
    in->over_temp = false;
    in->soc_temp_c = temp_c;
}

/* Emulates the governor's per-window GPU/frame-boost decisions for a steady
 * sparse cadence (1 tiny frame every `period` windows). Returns the GPU MHz
 * reached after `windows` windows; *cpu0_out receives the A520 MHz. */
static inline uint32_t planc_v9_sim_sparse(bool v9, uint32_t period, uint32_t windows,
                                           uint64_t busy_us_per_frame, uint32_t *cpu0_out)
{
    xring_dvfs_config_t cfg = xring_dvfs_config_default();
    cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
    xring_dvfs_v2_state_t st;
    xring_dvfs_v2_init(&st, &cfg);
    PlanCV9Cadence cad;
    planc_v9_cadence_init(&cad);
    uint32_t boost_left = 0u; /* frame boost: 120 ms ~ 8 windows */
    xring_dvfs_decision_t dec;
    dec.gpu_mhz = 0u;
    dec.cpu_mhz[0] = 0u;
    for (uint32_t w = 0u; w < windows; ++w) {
        const uint32_t frm = ((w % period) == 0u) ? 1u : 0u;
        const uint64_t busy = frm ? busy_us_per_frame : 0ULL;
        const uint32_t last4 = planc_v9_cadence_push(&cad, frm);
        const bool dense = planc_v9_cadence_dense(frm, last4, false, 0u);
        const bool relief = v9 && planc_v9_sparse_relief(true, true, dense, busy, 0ULL);
        const bool arm = v9 ? planc_v9_arm_frame_boost(frm, relief) : (frm > 0u);
        if (arm) {
            boost_left = 8u;
        }
        const bool frame_boost = (boost_left > 0u);
        if (boost_left > 0u) {
            boost_left--;
        }
        const uint32_t gpu_pm = planc_gpu_busy_pm_v9(frm, frm, frame_boost, busy, 0ULL, 16000ULL, relief);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 40u, gpu_pm, false, frame_boost, 45);
        (void)xring_dvfs_v2_step(&st, &in, &dec);
    }
    if (cpu0_out != NULL) {
        *cpu0_out = dec.cpu_mhz[0];
    }
    return dec.gpu_mhz;
}

static inline int planc_pm_v9_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Sentinel arming truth table + slice tiling + window divisor */
    {
        const bool idle_on = planc_v9_sentinel_armed(true, true, true, false);
        const bool boosted = planc_v9_sentinel_armed(true, true, true, true);
        const bool scr_off = planc_v9_sentinel_armed(true, false, true, false);
        const bool knb_off = planc_v9_sentinel_armed(false, true, true, false);
        const bool no_tch  = planc_v9_sentinel_armed(true, true, false, false);
        const bool tiles = (planc_v9_sentinel_slices(true) * planc_v9_sentinel_slice_ms(true) == XRING_DVFS_WINDOW_MS) &&
                           (planc_v9_sentinel_slices(false) * planc_v9_sentinel_slice_ms(false) == XRING_DVFS_WINDOW_MS);
        const bool div = (planc_v9_window_us(false, 4100ULL) == 16000ULL) &&
                         (planc_v9_window_us(true, 4100ULL) == 4100ULL) &&
                         (planc_v9_window_us(true, 10ULL) == 1000ULL) &&
                         (planc_v9_window_us(true, 99000ULL) == 16000ULL);
        if (idle_on && !boosted && !scr_off && !knb_off && !no_tch && tiles && div) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Cadence: 120/60 FPS dense, 30/10 FPS sparse (touch/deadline force dense) */
    {
        PlanCV9Cadence c120, c60, c30, c10;
        planc_v9_cadence_init(&c120);
        planc_v9_cadence_init(&c60);
        planc_v9_cadence_init(&c30);
        planc_v9_cadence_init(&c10);
        bool d120 = false, d60 = false, d30 = false, d10 = false;
        for (uint32_t w = 0u; w < 24u; ++w) {
            uint32_t f120 = 2u;
            uint32_t f60 = ((w % 16u) == 15u) ? 0u : 1u;      /* 60 FPS beat vs 62.5 Hz windows */
            uint32_t f30 = ((w % 2u) == 0u) ? 1u : 0u;
            uint32_t f10 = ((w % 6u) == 0u) ? 1u : 0u;
            uint32_t s120 = planc_v9_cadence_push(&c120, f120);
            uint32_t s60 = planc_v9_cadence_push(&c60, f60);
            uint32_t s30 = planc_v9_cadence_push(&c30, f30);
            uint32_t s10 = planc_v9_cadence_push(&c10, f10);
            if (w >= 4u) {
                d120 = planc_v9_cadence_dense(f120, s120, false, 0u);
                d60 = planc_v9_cadence_dense(f60, s60, false, 0u);
                if (planc_v9_cadence_dense(f30, s30, false, 0u)) d30 = true;
                if (planc_v9_cadence_dense(f10, s10, false, 0u)) d10 = true;
            }
        }
        const bool forced = planc_v9_cadence_dense(0u, 0u, true, 0u) && planc_v9_cadence_dense(0u, 0u, false, 1u);
        if (d120 && d60 && !d30 && !d10 && forced) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Sparse relief busy: 130 us clock frame 350 pm (V7) -> <= 10 pm (V9); heavy frames never relieved */
    {
        const uint32_t v7 = planc_gpu_busy_pm_v7(1u, 1u, true, 130ULL, 0ULL, 16000ULL);
        const bool relief = planc_v9_sparse_relief(true, true, false, 130ULL, 0ULL);
        const uint32_t v9 = planc_gpu_busy_pm_v9(1u, 1u, true, 130ULL, 0ULL, 16000ULL, relief);
        const bool heavy = planc_v9_sparse_relief(true, true, false, 6000ULL, 0ULL);
        const bool inflight = planc_v9_sparse_relief(true, true, false, 100ULL, 3000ULL);
        const bool knob_off = planc_v9_sparse_relief(false, true, false, 130ULL, 0ULL);
        const bool scr_off = planc_v9_sparse_relief(true, false, false, 130ULL, 0ULL);
        if (v7 == 350u && relief && v9 <= 10u && !heavy && !inflight && !knob_off && !scr_off &&
            !planc_v9_arm_frame_boost(1u, true) && planc_v9_arm_frame_boost(1u, false)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Live HB#041..053 replay (10 FPS, 130 us frames): V7 holds GPU >= 442 & CPU0 frame floor; V9 idles */
    {
        uint32_t cpu0_v7 = 0u, cpu0_v9 = 0u;
        const uint32_t gpu_v7 = planc_v9_sim_sparse(false, 6u, 96u, 130ULL, &cpu0_v7);
        const uint32_t gpu_v9 = planc_v9_sim_sparse(true, 6u, 96u, 130ULL, &cpu0_v9);
        if (gpu_v7 >= 442u && cpu0_v7 > 334u && gpu_v9 <= 279u && cpu0_v9 == 334u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. 30 FPS video after a tap: V8 sustains its burst indefinitely, V9 releases it within 6 windows */
    {
        PlanCV8ScrollBurstState v8, v9;
        planc_v8_scroll_burst_init(&v8);
        planc_v8_scroll_burst_init(&v9);
        PlanCV9Cadence cad;
        planc_v9_cadence_init(&cad);
        bool v8_active_end = false, v9_active_end = true;
        uint32_t v9_off_at = 0u;
        for (uint32_t w = 0u; w < 80u; ++w) {
            const bool touch = (w < 25u);                     /* 400 ms touch boost */
            const uint32_t frm = touch ? 2u : (((w % 2u) == 0u) ? 1u : 0u);
            const uint32_t last4 = planc_v9_cadence_push(&cad, frm);
            const bool dense = planc_v9_cadence_dense(frm, last4, touch, 0u);
            v8_active_end = planc_v8_scroll_burst_step(&v8, frm, frm, touch, false, true);
            v9_active_end = planc_v8_scroll_burst_step(&v9, planc_v9_burst_frm_input(frm, dense, true),
                                                       frm, touch, false, true);
            if (!v9_active_end && v9_off_at == 0u && w >= 25u) {
                v9_off_at = w;
            }
        }
        if (v8_active_end && !v9_active_end && v9_off_at != 0u && v9_off_at <= 25u + 6u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Deadline floors escalate from idle: late -> knee 672 + L3 768; missed -> cur+2 + DDR 6400 */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 45);
        xring_dvfs_decision_t dec;
        (void)xring_dvfs_v2_step(&st, &in, &dec);
        const uint32_t gpu0 = dec.gpu_mhz;
        const bool ok1 = planc_v9_apply_deadline_floors(&st, &dec, violin_v2_deadline_level(5000u), false, true);
        const bool late_ok = (dec.gpu_mhz == 672u && dec.l3_mhz >= 768u && st.gpu_idx == 5u);
        const bool ok2 = planc_v9_apply_deadline_floors(&st, &dec, violin_v2_deadline_level(9000u), false, true);
        const bool miss_ok = (dec.gpu_mhz == 960u && dec.ddr_min_mbps >= 6400u && dec.ddr_max_mbps == 9600u);
        if (gpu0 <= 279u && ok1 && ok2 && late_ok && miss_ok) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Red lines: knob off, screen off, thermal cap < 85 %, DDR thermal cap all block deadline floors */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 45);
        xring_dvfs_decision_t base;
        (void)xring_dvfs_v2_step(&st, &in, &base);
        xring_dvfs_decision_t d1 = base, d2 = base, d3, d4;
        (void)planc_v9_apply_deadline_floors(&st, &d1, 2u, false, false);
        (void)planc_v9_apply_deadline_floors(&st, &d2, 2u, true, true);
        planc_v9_fill_input(&in, 30u, 0u, false, false, 88);   /* DERATE_L1 -> 75 % */
        (void)xring_dvfs_v2_step(&st, &in, &d3);
        const uint32_t g3 = d3.gpu_mhz, m3 = d3.ddr_min_mbps;
        (void)planc_v9_apply_deadline_floors(&st, &d3, 2u, false, true);
        planc_v9_fill_input(&in, 30u, 0u, false, false, 96);   /* DERATE_L3 -> DDR cap */
        in.over_temp = true;
        (void)xring_dvfs_v2_step(&st, &in, &d4);
        const uint32_t g4 = d4.gpu_mhz, m4 = d4.ddr_min_mbps;
        (void)planc_v9_apply_deadline_floors(&st, &d4, 2u, false, true);
        if (d1.gpu_mhz == base.gpu_mhz && d1.ddr_min_mbps == base.ddr_min_mbps &&
            d2.gpu_mhz == base.gpu_mhz && d2.ddr_min_mbps == base.ddr_min_mbps &&
            d3.gpu_mhz == g3 && d3.ddr_min_mbps == m3 &&
            d4.gpu_mhz == g4 && d4.ddr_min_mbps == m4 && d4.ddr_thermal_cap_active) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. No frequency lock: after a missed-refresh boost, idle windows decay GPU <= 279 and DDR <= 4200 */
    {
        xring_dvfs_config_t cfg = xring_dvfs_config_default();
        cfg.decay_windows = XRING_DVFS_V2_DECAY_WINDOWS;
        xring_dvfs_v2_state_t st;
        xring_dvfs_v2_init(&st, &cfg);
        xring_dvfs_input_t in;
        planc_v9_fill_input(&in, 30u, 0u, false, false, 45);
        xring_dvfs_decision_t dec;
        (void)xring_dvfs_v2_step(&st, &in, &dec);
        (void)planc_v9_apply_deadline_floors(&st, &dec, 2u, false, true);
        (void)planc_v9_apply_deadline_floors(&st, &dec, 2u, false, true);
        const uint32_t peak_gpu = dec.gpu_mhz;
        const uint32_t peak_ddr = dec.ddr_min_mbps;
        uint32_t settle = 0u;
        for (uint32_t w = 1u; w <= 40u; ++w) {
            (void)xring_dvfs_v2_step(&st, &in, &dec);
            if (settle == 0u && dec.gpu_mhz <= 279u && dec.ddr_min_mbps <= 4200u) {
                settle = w;
            }
        }
        if (peak_gpu >= 960u && peak_ddr >= 6400u && settle != 0u && settle <= 24u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == PLANC_PM_V9_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_PLANC_DVFS_POLICY_V9_CORE_H */
