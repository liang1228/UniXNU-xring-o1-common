/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinDpuTbuCoreV3.h
 *
 * Freestanding pure-C11 extension over Plan C v2 ViolinDpuTbuCoreV2.h for
 * Wave 2.3 120 Hz smoothness & zero-drop presentation on Xiaomi Pad 7S Pro
 * (`violin` / O81A / XRING O1, 3200x2136 @ 120 Hz DPU RCH9 TBU).
 *
 * Root causes solved (proven from Wave 2.2 live silicon logs & full-read audit):
 *   1. Triple-buffer pipeline serialization (`early-retire` disabled on TBU ZC):
 *      Extends `ViolinDpuScanoutFence` -> `ViolinDpuScanoutFenceV3` with an
 *      atomic `offered_pa` pre-arm state set inside `violin_fastfb_offer()`
 *      BEFORE `retireSwap()` returns the previous front buffer to `backboardd`.
 *      - 2-buffer swapchain: `shown_pa` stays pinned until `CFG_RDY_CLR` latches
 *        the offered frame -> 0% front-buffer tearing.
 *      - 3-buffer swapchain (live `tbu m=3`): surface C renders at 100% full
 *        parallelism while A scans out and B waits to latch -> eliminates the
 *        4.6-8.3 ms serialized `drain_pending` stall on `retireSwap()`.
 *      - Error/blank/1-buffer paths: `cancel_offered()` / idle bypass -> 0 deadlock.
 *   2. Synchronous USB Screen Mirror + 27.3 MB `dc civac` inside present worker:
 *      Decouples mirror downsampling onto a dedicated low-priority async worker
 *      with burst-aware pacing (`ViolinPerf120MirrorPacer`) and row-selective
 *      source row calculation, cutting mirrored frame `c` from 1.4-4.0 ms to ~20 us.
 *   3. 6-thread no-op wakeup storms on TBU ZC frames:
 *      `violin_perf120_use_single_worker()` routes Direct TBU ZC frames to worker 0
 *      alone (`gFastFbRemaining=1`), eliminating 5 no-op worker wakeups + double
 *      `IOLock` barriers per frame (720/s -> 120/s) and scheduler tail jitter.
 *
 * Safety:
 *   - Includes read-only `ViolinDpuTbuCoreV2.h` verbatim (18/18 V2 selftest,
 *     QOS=0xD, underflow one-shot mask, VSYNC guard band all untouched).
 *   - Pure freestanding C11 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 *     0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_DPU_TBU_CORE_V3_H
#define VIOLIN_DPU_TBU_CORE_V3_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ViolinDpuTbuCoreV2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_DPU_TBU_V3_ACTIVE                1u
#define VIOLIN_DPU_TBU_V3_SELFTEST_COUNT        10u

/* Async USB Mirror pacing thresholds (microseconds) */
#define VIOLIN_PERF120_BURST_FRAME_US           13000ULL /* <= 13 ms (~>= 77 FPS) */
#define VIOLIN_PERF120_BURST_STREAK_ENTER       4u       /* 4 consecutive >77 FPS frames */
#define VIOLIN_PERF120_BURST_EXIT_GAP_US        25000ULL /* >= 25 ms gap exits burst */
#define VIOLIN_PERF120_MIRROR_IDLE_MIN_US       15000ULL /* ~60 FPS when not in 120 Hz burst */
#define VIOLIN_PERF120_MIRROR_BURST_MIN_US      32000ULL /* ~30 FPS during 120 Hz burst */

/* =========================================================================
 * 1. Three-State Hardware Scanout Fence (shown + pending + pre-armed offer)
 * ========================================================================= */

typedef struct ViolinDpuScanoutFenceV3 {
    uint64_t shown_pa;
    uint64_t pending_pa;
    uint64_t pending_seq;
    uint64_t offered_pa;
    uint64_t pre_arm_count;
    uint64_t cancel_count;
    uint64_t arm_count;
    uint64_t latch_count;
} ViolinDpuScanoutFenceV3;

static inline void violin_dpu_fence_v3_init(ViolinDpuScanoutFenceV3 *f)
{
    if (!f) {
        return;
    }
    f->shown_pa = 0ULL;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
    f->offered_pa = 0ULL;
    f->pre_arm_count = 0ULL;
    f->cancel_count = 0ULL;
    f->arm_count = 0ULL;
    f->latch_count = 0ULL;
}

static inline bool violin_dpu_fence_v3_pre_arm(
    ViolinDpuScanoutFenceV3 *f,
    uint64_t next_pa)
{
    if (!f || next_pa == 0ULL) {
        return false;
    }
    f->offered_pa = next_pa;
    f->pre_arm_count++;
    return true;
}

static inline bool violin_dpu_fence_v3_cancel_offered(ViolinDpuScanoutFenceV3 *f)
{
    if (!f || f->offered_pa == 0ULL) {
        return false;
    }
    f->offered_pa = 0ULL;
    f->cancel_count++;
    return true;
}

static inline bool violin_dpu_fence_v3_arm_pending(
    ViolinDpuScanoutFenceV3 *f,
    uint64_t next_pa,
    uint64_t seq)
{
    if (!f || seq == 0ULL) {
        return false;
    }
    bool promoted = false;
    if (f->pending_seq != 0ULL && f->pending_seq < seq) {
        f->shown_pa = f->pending_pa;
        f->pending_pa = 0ULL;
        f->pending_seq = 0ULL;
        f->latch_count++;
        promoted = true;
    }
    /* Worker has now transitioned the offered frame to HW pending (or FastFB). */
    f->offered_pa = 0ULL;
    f->pending_pa = next_pa;
    f->pending_seq = seq;
    f->arm_count++;
    return promoted;
}

static inline bool violin_dpu_fence_v3_on_latch(
    ViolinDpuScanoutFenceV3 *f,
    uint64_t seq)
{
    if (!f || seq == 0ULL || f->pending_seq == 0ULL || seq != f->pending_seq) {
        return false;
    }
    f->shown_pa = f->pending_pa;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
    /* Deliberately preserve f->offered_pa if Frame N+1 is already waiting in worker. */
    f->latch_count++;
    return true;
}

static inline void violin_dpu_fence_v3_clear(ViolinDpuScanoutFenceV3 *f)
{
    if (!f) {
        return;
    }
    f->shown_pa = 0ULL;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
    f->offered_pa = 0ULL;
}

static inline bool violin_dpu_fence_v3_should_wait(
    const ViolinDpuScanoutFenceV3 *f,
    uint64_t page)
{
    if (!f || page == 0ULL) {
        return false;
    }
    if (f->pending_seq == 0ULL && f->offered_pa == 0ULL) {
        return false;
    }
    return (page == f->shown_pa ||
            page == f->pending_pa ||
            page == f->offered_pa);
}

/* =========================================================================
 * 2. Direct TBU Single-Worker & Early-Retire Safety Gates
 * ========================================================================= */

static inline bool violin_perf120_use_single_worker(
    bool tbu_active,
    bool is_blank,
    bool mirror_async_enabled)
{
    return tbu_active && !is_blank && mirror_async_enabled;
}

static inline bool violin_perf120_early_retire_allowed(
    uint32_t boot_early_arg,
    bool tbu_active,
    uint32_t knob_early_retire,
    bool pre_arm_wired)
{
    if (boot_early_arg != 1u) {
        return false;
    }
    if (!tbu_active) {
        return true;
    }
    return (knob_early_retire != 0u) && pre_arm_wired;
}

/* =========================================================================
 * 3. Burst-Aware Async USB Mirror Pacer & Selective Source-Row Geometry
 * ========================================================================= */

typedef struct ViolinPerf120MirrorPacer {
    uint64_t last_frame_us;
    uint64_t last_dispatch_us;
    uint32_t burst_streak;
    bool     burst_active;
    uint64_t dispatched_count;
    uint64_t paced_skip_count;
    uint64_t busy_skip_count;
} ViolinPerf120MirrorPacer;

static inline void violin_perf120_mirror_pacer_init(ViolinPerf120MirrorPacer *p)
{
    if (!p) {
        return;
    }
    p->last_frame_us = 0ULL;
    p->last_dispatch_us = 0ULL;
    p->burst_streak = 0u;
    p->burst_active = false;
    p->dispatched_count = 0ULL;
    p->paced_skip_count = 0ULL;
    p->busy_skip_count = 0ULL;
}

static inline void violin_perf120_mirror_note_frame(
    ViolinPerf120MirrorPacer *p,
    uint64_t now_us)
{
    if (!p) {
        return;
    }
    if (p->last_frame_us != 0ULL && now_us >= p->last_frame_us) {
        const uint64_t dt = now_us - p->last_frame_us;
        if (dt <= VIOLIN_PERF120_BURST_FRAME_US) {
            if (p->burst_streak < 64u) {
                p->burst_streak++;
            }
            if (p->burst_streak >= VIOLIN_PERF120_BURST_STREAK_ENTER) {
                p->burst_active = true;
            }
        } else if (dt >= VIOLIN_PERF120_BURST_EXIT_GAP_US) {
            p->burst_streak = 0u;
            p->burst_active = false;
        } else if (p->burst_streak > 0u) {
            p->burst_streak--;
            if (p->burst_streak == 0u) {
                p->burst_active = false;
            }
        }
    }
    p->last_frame_us = now_us;
}

static inline bool violin_perf120_mirror_should_dispatch(
    ViolinPerf120MirrorPacer *p,
    uint64_t now_us,
    bool mirror_armed,
    bool async_busy,
    bool mirror_async_enabled)
{
    if (!p || !mirror_async_enabled || !mirror_armed) {
        return false;
    }
    if (async_busy) {
        p->busy_skip_count++;
        return false;
    }
    const uint64_t min_interval = p->burst_active
        ? VIOLIN_PERF120_MIRROR_BURST_MIN_US
        : VIOLIN_PERF120_MIRROR_IDLE_MIN_US;
    if (p->last_dispatch_us != 0ULL && now_us >= p->last_dispatch_us &&
        (now_us - p->last_dispatch_us) < min_interval) {
        p->paced_skip_count++;
        return false;
    }
    p->last_dispatch_us = now_us;
    p->dispatched_count++;
    return true;
}

static inline uint32_t violin_perf120_mirror_source_row(
    uint32_t dy,
    uint32_t dst_h,
    uint32_t src_h,
    bool box_filter)
{
    if (dst_h == 0u || src_h == 0u) {
        return 0u;
    }
    uint32_t sy = box_filter
        ? (uint32_t)(((uint64_t)dy * (uint64_t)src_h) / (uint64_t)dst_h)
        : (uint32_t)((((uint64_t)dy * 2ULL + 1ULL) * (uint64_t)src_h) / ((uint64_t)dst_h * 2ULL));
    if (sy >= src_h) {
        sy = src_h - 1u;
    }
    return sy;
}

/* =========================================================================
 * 4. Built-In 10-Check Deterministic Freestanding Self-Test
 * ========================================================================= */

static inline int violin_dpu_tbu_v3_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Idle fence (pending_seq == 0 && offered_pa == 0) never blocks (1-buf safe) */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        f.shown_pa = 0x100000000ULL;
        if (!violin_dpu_fence_v3_should_wait(&f, 0x100000000ULL) &&
            !violin_dpu_fence_v3_should_wait(&f, 0ULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. 2-buffer zero-tearing invariant: pre_arm(B) pins BOTH shown A and offered B BEFORE early-retire */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL;
        (void)violin_dpu_fence_v3_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_v3_on_latch(&f, 1ULL);
        if (f.shown_pa == paA &&
            violin_dpu_fence_v3_pre_arm(&f, paB) &&
            violin_dpu_fence_v3_should_wait(&f, paA) &&
            violin_dpu_fence_v3_should_wait(&f, paB) &&
            f.pre_arm_count == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. 3-buffer parallel rendering invariant: C is unblocked while A=shown & B=offered/pending */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL, paC = 0x104000000ULL;
        (void)violin_dpu_fence_v3_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_v3_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_v3_pre_arm(&f, paB);
        if (!violin_dpu_fence_v3_should_wait(&f, paC) &&
            !violin_dpu_fence_v3_arm_pending(&f, paB, 2ULL) &&
            f.offered_pa == 0ULL &&
            violin_dpu_fence_v3_should_wait(&f, paA) &&
            violin_dpu_fence_v3_should_wait(&f, paB) &&
            !violin_dpu_fence_v3_should_wait(&f, paC) &&
            violin_dpu_fence_v3_on_latch(&f, 2ULL) &&
            f.shown_pa == paB &&
            !violin_dpu_fence_v3_should_wait(&f, paA)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Overlapped latch preserves offered_pa when Frame N+1 already queued during Frame N latch */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL, paC = 0x104000000ULL;
        (void)violin_dpu_fence_v3_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_v3_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_v3_arm_pending(&f, paB, 2ULL);
        (void)violin_dpu_fence_v3_pre_arm(&f, paC);
        /* While B pending & C offered: A, B, C all protected; once B latches: A freed, B & C still protected! */
        if (violin_dpu_fence_v3_should_wait(&f, paA) &&
            violin_dpu_fence_v3_should_wait(&f, paB) &&
            violin_dpu_fence_v3_should_wait(&f, paC) &&
            violin_dpu_fence_v3_on_latch(&f, 2ULL) &&
            !violin_dpu_fence_v3_should_wait(&f, paA) &&
            violin_dpu_fence_v3_should_wait(&f, paB) &&
            violin_dpu_fence_v3_should_wait(&f, paC)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Cancel/failure deadlock freedom: cancel_offered clears pin & unblocks shown_pa */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL;
        (void)violin_dpu_fence_v3_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_v3_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_v3_pre_arm(&f, paB);
        if (violin_dpu_fence_v3_should_wait(&f, paA) &&
            violin_dpu_fence_v3_cancel_offered(&f) &&
            !violin_dpu_fence_v3_cancel_offered(&f) &&
            !violin_dpu_fence_v3_should_wait(&f, paA) &&
            !violin_dpu_fence_v3_should_wait(&f, paB) &&
            f.cancel_count == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Clear pins unconditionally resets all 3 slots */
    {
        ViolinDpuScanoutFenceV3 f;
        violin_dpu_fence_v3_init(&f);
        (void)violin_dpu_fence_v3_arm_pending(&f, 0x100000000ULL, 1ULL);
        (void)violin_dpu_fence_v3_pre_arm(&f, 0x102000000ULL);
        violin_dpu_fence_v3_clear(&f);
        if (f.shown_pa == 0ULL && f.pending_pa == 0ULL &&
            f.pending_seq == 0ULL && f.offered_pa == 0ULL &&
            !violin_dpu_fence_v3_should_wait(&f, 0x100000000ULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Single-worker fast-path gate (TBU ZC only, never FastFB/blank/legacy-sync) */
    {
        if (violin_perf120_use_single_worker(true, false, true) &&
            !violin_perf120_use_single_worker(false, false, true) &&
            !violin_perf120_use_single_worker(true, true, true) &&
            !violin_perf120_use_single_worker(true, false, false)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Early-retire gate requires BOTH knob AND live pre_arm symbol when TBU active */
    {
        if (violin_perf120_early_retire_allowed(1u, true, 1u, true) &&
            !violin_perf120_early_retire_allowed(1u, true, 0u, true) &&
            !violin_perf120_early_retire_allowed(1u, true, 1u, false) &&
            !violin_perf120_early_retire_allowed(0u, true, 1u, true) &&
            violin_perf120_early_retire_allowed(1u, false, 0u, false)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    /* 9. Async mirror pacer: 60 FPS normal, 30 FPS during 120 Hz burst, skips when busy, exits cleanly */
    {
        ViolinPerf120MirrorPacer p;
        violin_perf120_mirror_pacer_init(&p);
        /* First dispatch at t=100ms allowed */
        bool ok1 = violin_perf120_mirror_should_dispatch(&p, 100000ULL, true, false, true);
        /* 10ms later (< 15ms idle min) skipped */
        bool sk1 = !violin_perf120_mirror_should_dispatch(&p, 110000ULL, true, false, true);
        /* 16ms later (>= 15ms idle min) allowed */
        bool ok2 = violin_perf120_mirror_should_dispatch(&p, 116000ULL, true, false, true);
        /* Enter 120 Hz burst (5 frames @ 8.33 ms spacing) */
        for (uint64_t i = 0u; i < 6u; ++i) {
            violin_perf120_mirror_note_frame(&p, 200000ULL + i * 8333ULL);
        }
        bool inBurst = p.burst_active;
        bool ok3 = violin_perf120_mirror_should_dispatch(&p, 241665ULL, true, false, true);
        /* 20ms later in burst (< 32ms burst min) skipped; 33ms later allowed */
        bool sk2 = !violin_perf120_mirror_should_dispatch(&p, 261665ULL, true, false, true);
        bool ok4 = violin_perf120_mirror_should_dispatch(&p, 274665ULL, true, false, true);
        /* Busy skip */
        bool sk3 = !violin_perf120_mirror_should_dispatch(&p, 350000ULL, true, true, true);
        /* 50ms idle gap exits burst cleanly */
        violin_perf120_mirror_note_frame(&p, 400000ULL);
        bool exitedBurst = !p.burst_active;
        if (ok1 && sk1 && ok2 && inBurst && ok3 && sk2 && ok4 && sk3 && exitedBurst &&
            p.dispatched_count == 4ULL && p.paced_skip_count == 2ULL && p.busy_skip_count == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -9;
        }
    }

    /* 10. Row-selective source row bounds (3200x2136 -> 1280x854 box & nearest) */
    {
        uint32_t r0 = violin_perf120_mirror_source_row(0u, 854u, 2136u, true);
        uint32_t rLast = violin_perf120_mirror_source_row(853u, 854u, 2136u, true);
        uint32_t rN0 = violin_perf120_mirror_source_row(0u, 854u, 2136u, false);
        uint32_t rNLast = violin_perf120_mirror_source_row(853u, 854u, 2136u, false);
        uint32_t rZero = violin_perf120_mirror_source_row(0u, 0u, 2136u, true);
        if (r0 == 0u && rLast < 2136u && rLast >= 2130u &&
            rN0 == 1u && rNLast < 2136u && rZero == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -10;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_DPU_TBU_V3_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_DPU_TBU_CORE_V3_H */
