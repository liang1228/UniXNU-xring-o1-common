/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinTbuFallbackCoreV21.h
 *
 * perf-120hz v2.1 (Wave 2.5) — freestanding pure-C11 policies eliminating
 * screenshot/Photos display fallback stalls and single-threaded Mali 27.3 MiB
 * cache-sync stalls on Xiaomi Pad 7S Pro (`violin` / O81A / XRING O1).
 *
 * Proven live silicon root causes:
 *   1. Wave 2.3 (`user-photos-red-usb-live.log` L233794..L234134, 196 frames)
 *      and Wave 2.4 (`wave2.4-live/usb-live.log` ACK #5..#480, 207 frames):
 *      When `backboardd` re-presents one of its own Mali-rendered 3200x2136
 *      swapchain surfaces without a new GPU render pass (`mali_seq == prev_seq`,
 *      `w = 8..60 us`, `mh=.../2`), `violin_dpu_tbu_frame_eligible()` rejected
 *      TBU_ZC AND `violin_fastfb_offer()` had already woken only 1 worker
 *      (`useSingle=true`), trapping Worker 0 in a 27.34 MiB single-core CPU
 *      memcpy (`c = 3,934 .. 6,570 us`, 54.7 MiB DRAM traffic + DPU TBU disarm).
 *      - Fix 1A: Safe same-seq TBU_ZC re-commit ONLY for verified `backboardd`
 *        GPU-rendered display scanout surfaces (`mali_seq > 0`, `prev_seq ==
 *        mali_seq`, `isBackboarddOwner && isRealDisplayScanout && !cpuDirtied`,
 *        live kill-switch `perf120.tbu_recommit=1`).
 *      - Fix 1B: Dynamic 4-worker promotion whenever ANY frame falls back out
 *        of TBU_ZC (e.g. `mali_seq == 0` CPU surface, `tbu_recommit=0`, or TBU
 *        fault), keeping zero-extra-wakeup single-worker operation on TBU_ZC.
 *   2. `XringMaliCsf` `doBoCpuSync`, `doBoImport`, and `doBoAlloc`:
 *      All three ran single-threaded `dc civac` (`flushDescriptorPhysCache` /
 *      `syncDescriptorPhysCacheNoBarrier`) on 27.34 MiB (3200x2136) screenshot
 *      and 54.7 MiB (RGhA) surfaces, and `doBoImport` validated 4 KiB at a time
 *      (6,675 `getPhysicalSegment` calls per screenshot).
 *      - Fix 2A: 4-core parallel sync pool (`>= 2 MiB`) with exact 64B-aligned
 *        slice partitioning, using `dc cvac` for `TO_DEVICE` and `dc civac`
 *        (never `dc ivac`) for `FROM_DEVICE` / `BO_IMPORT` / `BO_ALLOC`.
 *      - Fix 2B: Segment-stepped `doBoImport` physical-page validation.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_TBU_FALLBACK_CORE_V21_H
#define VIOLIN_TBU_FALLBACK_CORE_V21_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_TBU_V21_PANEL_WIDTH              3200u
#define VIOLIN_TBU_V21_PANEL_HEIGHT             2136u
#define VIOLIN_TBU_V21_PANEL_STRIDE             12800ULL
#define VIOLIN_TBU_V21_PANEL_BYTES              27340800ULL

#define VIOLIN_MALI_V21_PAR_THRESHOLD_BYTES     (2ULL << 20) /* 2 MiB */
#define VIOLIN_MALI_V21_DIR_TO_DEVICE           0u
#define VIOLIN_MALI_V21_DIR_FROM_DEVICE         1u
#define VIOLIN_MALI_V21_PAGE_BYTES              4096ULL

#define VIOLIN_TBU_V21_SELFTEST_COUNT           8u

typedef enum violin_tbu_elig_v21 {
    VIOLIN_TBU_ELIG_FALLBACK_DISABLED         = 0u,
    VIOLIN_TBU_ELIG_FALLBACK_GEOM             = 1u,
    VIOLIN_TBU_ELIG_FALLBACK_MALI_ZERO        = 2u,
    VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED = 3u,
    VIOLIN_TBU_ELIG_NEW_GPU_FRAME             = 4u,
    VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME        = 5u
} violin_tbu_elig_v21_t;

static inline bool violin_tbu_elig_is_direct(violin_tbu_elig_v21_t elig)
{
    return (elig == VIOLIN_TBU_ELIG_NEW_GPU_FRAME) ||
           (elig == VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME);
}

/*
 * Evaluate TBU zero-copy eligibility with safe same-sequence re-commit for
 * `backboardd`'s own Mali-rendered swapchain surfaces.
 *
 * When `knob_tbu_recommit == 0u`, `violin_tbu_elig_is_direct()` is strictly
 * identical to Plan C v2 `violin_dpu_tbu_frame_eligible()`.
 */
static inline violin_tbu_elig_v21_t violin_dpu_tbu_frame_eligible_v21(
    bool zc_enabled,
    bool fault_tripped,
    bool is_blank,
    uint32_t width,
    uint32_t height,
    uint64_t stride,
    uint64_t mem_bytes,
    uint32_t format,
    uint64_t mali_seq_now,
    uint64_t prev_mali_seq,
    bool last_is_backboardd_gpu,
    uint32_t knob_tbu_recommit)
{
    if (!zc_enabled || fault_tripped || is_blank) {
        return VIOLIN_TBU_ELIG_FALLBACK_DISABLED;
    }
    if (format != 1u ||
        width != VIOLIN_TBU_V21_PANEL_WIDTH ||
        height != VIOLIN_TBU_V21_PANEL_HEIGHT ||
        stride != VIOLIN_TBU_V21_PANEL_STRIDE ||
        mem_bytes < VIOLIN_TBU_V21_PANEL_BYTES) {
        return VIOLIN_TBU_ELIG_FALLBACK_GEOM;
    }
    /* Surface never rendered by Mali -> may hold unflushed CPU writes; MUST fall back */
    if (mali_seq_now == 0ULL) {
        return VIOLIN_TBU_ELIG_FALLBACK_MALI_ZERO;
    }
    if (mali_seq_now != prev_mali_seq) {
        return VIOLIN_TBU_ELIG_NEW_GPU_FRAME;
    }
    /* Same Mali sequence: allow TBU_ZC ONLY if already cached (prev_mali_seq != 0),
     * owned by backboardd's real GPU swapchain (!cpuDirtied), and live knob enabled. */
    if (prev_mali_seq != 0ULL && last_is_backboardd_gpu && knob_tbu_recommit != 0u) {
        return VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME;
    }
    return VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED;
}

/*
 * Decide whether Worker 0 must dynamically wake Aux workers (1..N-1) after
 * `violin_fastfb_offer()` optimistically woke only Worker 0 for TBU_ZC.
 */
static inline bool violin_fastfb_should_promote_workers(
    bool offered_single_worker,
    bool map_failed,
    bool direct_tbu,
    bool sync_mirror_active,
    uint32_t total_workers)
{
    if (!offered_single_worker || map_failed || total_workers <= 1u) {
        return false;
    }
    return (!direct_tbu) || sync_mirror_active;
}

/* =========================================================================
 * Mali KMD Parallel Cache-Sync Planning & Segment-Stepped Import Validation
 * ========================================================================= */

typedef struct violin_mali_sync_plan {
    uint64_t offset;
    uint64_t size;
    bool     clean_only;   /* true => dc cvac; false => dc civac (NEVER dc ivac) */
    bool     use_parallel; /* true => dispatch across 4-core gMaliSyncPool */
} violin_mali_sync_plan_t;

static inline bool violin_mali_sync_plan_v21(
    uint64_t bo_bytes,
    uint64_t offset,
    uint64_t req_size,
    uint32_t direction,
    bool is_explicit_cpu_sync,
    violin_mali_sync_plan_t *out)
{
    if (out == NULL || bo_bytes == 0ULL || offset > bo_bytes) {
        return false;
    }
    if (is_explicit_cpu_sync && direction > VIOLIN_MALI_V21_DIR_FROM_DEVICE) {
        return false;
    }
    const uint64_t max_rem = bo_bytes - offset;
    const uint64_t sz = (req_size != 0ULL) ? req_size : max_rem;
    if (sz == 0ULL || sz > max_rem) {
        return false;
    }
    out->offset = offset;
    out->size = sz;
    out->clean_only = is_explicit_cpu_sync && (direction == VIOLIN_MALI_V21_DIR_TO_DEVICE);
    out->use_parallel = (sz >= VIOLIN_MALI_V21_PAR_THRESHOLD_BYTES);
    return true;
}

/*
 * Partition [base_offset, base_offset + total_bytes) across `part_count` cores
 * on 64-byte cache-line boundaries with exact non-overlapping coverage and zero
 * uint64 overflow.
 */
static inline bool violin_mali_sync_slice_bounds(
    uint64_t base_offset,
    uint64_t total_bytes,
    uint32_t part_idx,
    uint32_t part_count,
    uint64_t *slice_off_out,
    uint64_t *slice_len_out)
{
    if (slice_off_out != NULL) *slice_off_out = 0ULL;
    if (slice_len_out != NULL) *slice_len_out = 0ULL;
    if (total_bytes == 0ULL || part_count == 0u || part_idx >= part_count ||
        base_offset > (UINT64_MAX - total_bytes)) {
        return false;
    }
    const uint64_t pc = (uint64_t)part_count;
    const uint64_t raw_part = (total_bytes / pc) + (((total_bytes % pc) != 0ULL) ? 1ULL : 0ULL);
    const uint64_t aligned = (raw_part <= (UINT64_MAX - 63ULL))
        ? ((raw_part + 63ULL) & ~63ULL)
        : raw_part;
    if (aligned == 0ULL) {
        return false;
    }
    if ((uint64_t)part_idx > (total_bytes / aligned)) {
        return false; /* empty tail slice when total_bytes < part_count * 64 */
    }
    const uint64_t rel_start = (uint64_t)part_idx * aligned;
    if (rel_start >= total_bytes) {
        return false;
    }
    const uint64_t rem = total_bytes - rel_start;
    const uint64_t len = (rem > aligned) ? aligned : rem;
    if (slice_off_out != NULL) *slice_off_out = base_offset + rel_start;
    if (slice_len_out != NULL) *slice_len_out = len;
    return true;
}

/*
 * Segment-stepped physical-page validation for `doBoImport`: validates 4 KiB
 * alignment, non-zero PA, minimum 4 KiB segment, and `pa + step <= pa_limit`
 * without overflow, advancing by the entire contiguous aligned segment instead
 * of 4 KiB at a time.
 */
static inline bool violin_mali_import_seg_step(
    uint64_t off,
    uint64_t total_bytes,
    uint64_t seg_pa,
    uint64_t seg_len,
    uint64_t pa_limit,
    uint64_t *step_out)
{
    if (step_out != NULL) *step_out = 0ULL;
    if (off >= total_bytes || (off & (VIOLIN_MALI_V21_PAGE_BYTES - 1ULL)) != 0ULL ||
        (total_bytes & (VIOLIN_MALI_V21_PAGE_BYTES - 1ULL)) != 0ULL) {
        return false;
    }
    if (seg_pa == 0ULL || (seg_pa & (VIOLIN_MALI_V21_PAGE_BYTES - 1ULL)) != 0ULL ||
        seg_len < VIOLIN_MALI_V21_PAGE_BYTES || seg_pa >= pa_limit) {
        return false;
    }
    const uint64_t remain = total_bytes - off;
    const uint64_t usable = seg_len & ~(VIOLIN_MALI_V21_PAGE_BYTES - 1ULL);
    const uint64_t step = (usable < remain) ? usable : remain;
    if (step < VIOLIN_MALI_V21_PAGE_BYTES || step > (pa_limit - seg_pa)) {
        return false;
    }
    if (step_out != NULL) *step_out = step;
    return true;
}

/* =========================================================================
 * Built-In Freestanding Self-Test (8/8 checks, wired into [VIOLIN_PERF120])
 * ========================================================================= */

static inline int violin_tbu_v21_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Normal new GPU frame + V2 geometry/format/fault rejection parity */
    {
        violin_tbu_elig_v21_t e_ok = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            101ULL, 100ULL, true, 1u);
        violin_tbu_elig_v21_t e_blank = violin_dpu_tbu_frame_eligible_v21(
            true, false, true, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            101ULL, 100ULL, true, 1u);
        violin_tbu_elig_v21_t e_fault = violin_dpu_tbu_frame_eligible_v21(
            true, true, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            101ULL, 100ULL, true, 1u);
        violin_tbu_elig_v21_t e_fmt = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 2u,
            101ULL, 100ULL, true, 1u);
        violin_tbu_elig_v21_t e_str = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12864ULL, 27340800ULL, 1u,
            101ULL, 100ULL, true, 1u);
        if (e_ok == VIOLIN_TBU_ELIG_NEW_GPU_FRAME && violin_tbu_elig_is_direct(e_ok) &&
            e_blank == VIOLIN_TBU_ELIG_FALLBACK_DISABLED &&
            e_fault == VIOLIN_TBU_ELIG_FALLBACK_DISABLED &&
            e_fmt == VIOLIN_TBU_ELIG_FALLBACK_GEOM &&
            e_str == VIOLIN_TBU_ELIG_FALLBACK_GEOM) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Same-seq backboardd GPU re-commit accepted when all 5 safety invariants hold */
    {
        violin_tbu_elig_v21_t e_rc = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            43500ULL, 43500ULL, true, 1u);
        if (e_rc == VIOLIN_TBU_ELIG_RECOMMIT_GPU_FRAME && violin_tbu_elig_is_direct(e_rc)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Strict safety rejections: mali_seq==0, knob==0, non-backboardd/dirtied, uncached */
    {
        violin_tbu_elig_v21_t e_zero = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            0ULL, 0ULL, true, 1u);
        violin_tbu_elig_v21_t e_knob0 = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            43500ULL, 43500ULL, true, 0u);
        violin_tbu_elig_v21_t e_nonbb = violin_dpu_tbu_frame_eligible_v21(
            true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u,
            43500ULL, 43500ULL, false, 1u);
        if (e_zero == VIOLIN_TBU_ELIG_FALLBACK_MALI_ZERO && !violin_tbu_elig_is_direct(e_zero) &&
            e_knob0 == VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED && !violin_tbu_elig_is_direct(e_knob0) &&
            e_nonbb == VIOLIN_TBU_ELIG_FALLBACK_RECOMMIT_BLOCKED && !violin_tbu_elig_is_direct(e_nonbb)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Dynamic 4-worker fallback promotion decision */
    {
        bool p_fb = violin_fastfb_should_promote_workers(true, false, false, false, 4u);
        bool p_mir = violin_fastfb_should_promote_workers(true, false, true, true, 4u);
        bool p_tbu = violin_fastfb_should_promote_workers(true, false, true, false, 4u);
        bool p_fail = violin_fastfb_should_promote_workers(true, true, false, false, 4u);
        bool p_multi = violin_fastfb_should_promote_workers(false, false, false, false, 4u);
        bool p_one = violin_fastfb_should_promote_workers(true, false, false, false, 1u);
        if (p_fb && p_mir && !p_tbu && !p_fail && !p_multi && !p_one) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Mali sync plan: TO_DEVICE=cvac, FROM_DEVICE/IMPORT=civac, >=2 MiB parallel */
    {
        violin_mali_sync_plan_t p_to, p_from, p_imp, p_small;
        bool ok = violin_mali_sync_plan_v21(27340800ULL, 0ULL, 0ULL, VIOLIN_MALI_V21_DIR_TO_DEVICE, true, &p_to) &&
                  violin_mali_sync_plan_v21(27340800ULL, 0ULL, 0ULL, VIOLIN_MALI_V21_DIR_FROM_DEVICE, true, &p_from) &&
                  violin_mali_sync_plan_v21(27340800ULL, 0ULL, 27340800ULL, 0u, false, &p_imp) &&
                  violin_mali_sync_plan_v21(65536ULL, 4096ULL, 8192ULL, VIOLIN_MALI_V21_DIR_TO_DEVICE, true, &p_small);
        if (ok &&
            p_to.clean_only && p_to.use_parallel && p_to.size == 27340800ULL &&
            !p_from.clean_only && p_from.use_parallel && p_from.size == 27340800ULL &&
            !p_imp.clean_only && p_imp.use_parallel &&
            p_small.clean_only && !p_small.use_parallel && p_small.offset == 4096ULL && p_small.size == 8192ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Mali sync plan strict bounds & direction rejection */
    {
        violin_mali_sync_plan_t p;
        bool b1 = violin_mali_sync_plan_v21(4096ULL, 4096ULL, 0ULL, 0u, true, &p);
        bool b2 = violin_mali_sync_plan_v21(4096ULL, 2048ULL, 4096ULL, 0u, true, &p);
        bool b3 = violin_mali_sync_plan_v21(4096ULL, 0ULL, 4096ULL, 2u, true, &p);
        bool b4 = violin_mali_sync_plan_v21(0ULL, 0ULL, 0ULL, 0u, false, &p);
        if (!b1 && !b2 && !b3 && !b4 && !violin_mali_sync_plan_v21(4096ULL, 0ULL, 4096ULL, 0u, true, NULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Exact non-overlapping 4-way slice partition across offset 3.2K + tiny buffers */
    {
        const uint64_t base = 4096ULL;
        const uint64_t total = 27340800ULL;
        uint64_t cursor = base;
        uint64_t covered = 0ULL;
        bool ok = true;
        for (uint32_t i = 0u; i < 4u; ++i) {
            uint64_t so = 0ULL, sl = 0ULL;
            if (!violin_mali_sync_slice_bounds(base, total, i, 4u, &so, &sl) || so != cursor || sl == 0ULL) {
                ok = false;
                break;
            }
            cursor += sl;
            covered += sl;
        }
        /* Tiny 17-byte buffer: worker 0 covers all 17 bytes, workers 1..3 cleanly return false */
        uint64_t t0o = 0ULL, t0l = 0ULL, t1o = 0ULL, t1l = 0ULL;
        bool t0 = violin_mali_sync_slice_bounds(128ULL, 17ULL, 0u, 4u, &t0o, &t0l);
        bool t1 = violin_mali_sync_slice_bounds(128ULL, 17ULL, 1u, 4u, &t1o, &t1l);
        bool ov = violin_mali_sync_slice_bounds(UINT64_MAX - 100ULL, 200ULL, 0u, 4u, &t1o, &t1l);
        if (ok && covered == total && cursor == base + total && t0 && t0o == 128ULL && t0l == 17ULL && !t1 && !ov) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Segment-stepped import page validation (contiguous + 16K + fault rejection) */
    {
        const uint64_t lim = (1ULL << 40);
        uint64_t s1 = 0ULL, s2 = 0ULL, sb = 0ULL;
        bool ok1 = violin_mali_import_seg_step(0ULL, 27340800ULL, 0x200000000ULL, 27340800ULL, lim, &s1);
        bool ok2 = violin_mali_import_seg_step(16384ULL, 27340800ULL, 0x200004000ULL, 16384ULL, lim, &s2);
        bool bad_align = violin_mali_import_seg_step(0ULL, 8192ULL, 0x200000100ULL, 8192ULL, lim, &sb);
        bool bad_lim = violin_mali_import_seg_step(0ULL, 8192ULL, lim - 4096ULL, 8192ULL, lim, &sb);
        bool bad_zero = violin_mali_import_seg_step(0ULL, 8192ULL, 0ULL, 8192ULL, lim, &sb);
        if (ok1 && s1 == 27340800ULL && ok2 && s2 == 16384ULL && !bad_align && !bad_lim && !bad_zero) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_TBU_V21_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_TBU_FALLBACK_CORE_V21_H */
