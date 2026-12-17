/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinFastFbV24Core.h
 *
 * wave3.0 / perf-120hz v2.4 — Freestanding Pure-C11 Storm #2 Fix Core:
 *
 * Live Silicon Root Causes Proven (`diag_lag_snapshot.json` #196 +
 * `diag_app_jank_snapshot.json` #203):
 *   1. Mali KMD Permanent `bo->cpuDirtied` Poisoning (`XringMaliCsfPerf120V21.cpp:866-882`):
 *      On every `backboardd` partial-damage frame (`MTLLoadActionLoad`), userspace
 *      `sync_iosurface_if_dirty()` invokes selector 26 (`syncDirtyAliases`). Because
 *      `p6_mali_should_queue_dirty_clean(bo->isRealDisplayScanout, ...)` returns false
 *      for real display scanout BOs, `cleanedAlias` stays false and execution fell into
 *      `else { bo->cpuDirtied = true; }`. Nothing ever cleared `bo->cpuDirtied` on
 *      display scanout BOs (neither `syncAllHostImportedBos` nor `endScanoutWrites`),
 *      so `xring_mali_scanout_read_wait()` saw `anyCpuDirtied == true` forever and
 *      forced `hasBbOwner = false`. Result: `v21=(rc=2, fbb=472134)` (99.9996% of
 *      same-sequence re-commits rejected out of `TBU_ZC` into 4-worker 27.34 MiB CPU
 *      `FASTFB` copy -> `kernel_task` 95.6-128.7% CPU, `78C` SoC, `-615 mA` drain,
 *      and `TBU_ZC <-> FASTFB` thrashing during app open/exit transitions).
 *      Fix:
 *        - `violin_mali_should_mark_cpu_dirtied_v24()`: NEVER poison `bo->cpuDirtied`
 *          for `is_real_display_scanout == true`; only mark `cpuDirtied` on genuine
 *          batch overflow of a non-scanout BO (`!is_real_display_scanout && !cleaned_alias`).
 *        - `violin_mali_should_clear_cpu_dirtied_on_complete_v24()`: when a GPU job
 *          completes cleanly (`completed == true`) and writes `bo->scanoutPage`, clear
 *          `bo->cpuDirtied = false` (Mali CSF L2+LSC flushed to DRAM PoC).
 *
 *   2. Defense-in-Depth 4-Slot `FASTFB` Zero-Copy Static Buffer Cache (`ViolinFastFbStaticCache`):
 *      Even if `FASTFB` IS ever entered (`perf120.tbu_recommit=0`, `gTbuFaultTripped`,
 *      non-`backboardd` GPU surface, etc.), never burn 4-worker 27.34 MiB CPU `memcpy`
 *      at 120 Hz on an unmodified GPU surface (`mali_seq > 0 && !any_cpu_dirtied`).
 *        - If a physical `FASTFB` buffer (`0..count-1`) already holds exact
 *          `(mem, pa0, mem_len, mali_seq, width, height, stride)`:
 *            * If that slot is ALREADY shown/queued on DPU (`!pending_is_tbu` and
 *              shown/queued == slot): `VIOLIN_FASTFB_SKIP_ALREADY_SHOWN` (0 copy, 0 flip).
 *            * Otherwise: `VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY` (0 copy, direct RCH9 flip).
 *        - NEVER skips `mali_seq == 0` (CPU-rendered surface), `any_cpu_dirtied`,
 *          `blank`, `fault`, or `knob_fastfb_skip == 0`.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_FASTFB_V24_CORE_H
#define VIOLIN_FASTFB_V24_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_FASTFB_V24_CORE              1u
#define VIOLIN_FASTFB_V24_MAX_SLOTS         4u
#define VIOLIN_FASTFB_V24_SELFTEST_COUNT    8u

typedef enum ViolinFastFbStaticAction {
    VIOLIN_FASTFB_COPY_AND_FLIP        = 0u,
    VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY = 1u,
    VIOLIN_FASTFB_SKIP_ALREADY_SHOWN   = 2u
} ViolinFastFbStaticAction;

typedef struct ViolinFastFbSlotTag {
    bool        valid;
    const void *mem;
    uint64_t    pa0;
    uint64_t    mem_len;
    uint64_t    mali_seq;
    uint32_t    width;
    uint32_t    height;
    uint64_t    stride;
} ViolinFastFbSlotTag;

typedef struct ViolinFastFbStaticCache {
    ViolinFastFbSlotTag slots[VIOLIN_FASTFB_V24_MAX_SLOTS];
    uint64_t            skip_no_flip_hits;
    uint64_t            flip_cached_hits;
    uint64_t            copy_misses;
} ViolinFastFbStaticCache;

/* =========================================================================
 * Part 1: Mali KMD `cpuDirtied` Anti-Poisoning Rules
 * ========================================================================= */

static inline bool violin_mali_should_mark_cpu_dirtied_v24(
    bool is_real_display_scanout,
    bool cleaned_alias)
{
    if (cleaned_alias) {
        return false;
    }
    if (is_real_display_scanout) {
        /* Real display scanout BOs are intentionally skipped by P6 dirty-clean
         * (`p6_mali_should_queue_dirty_clean` returns false); never poison
         * `bo->cpuDirtied` or `TBU_ZC` same-sequence re-commit is permanently blocked. */
        return false;
    }
    return true;
}

static inline bool violin_mali_should_clear_cpu_dirtied_on_complete_v24(
    bool     completed,
    uint64_t prev_scanout_seq,
    uint64_t write_seq,
    bool     writes_bo_page)
{
    return completed && writes_bo_page && (prev_scanout_seq < write_seq);
}

/* =========================================================================
 * Part 2: 4-Slot FASTFB Zero-Copy Static Buffer Cache
 * ========================================================================= */

static inline void violin_fastfb_static_cache_init(ViolinFastFbStaticCache *c)
{
    if (c == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < VIOLIN_FASTFB_V24_MAX_SLOTS; ++i) {
        c->slots[i].valid = false;
        c->slots[i].mem = NULL;
        c->slots[i].pa0 = 0ULL;
        c->slots[i].mem_len = 0ULL;
        c->slots[i].mali_seq = 0ULL;
        c->slots[i].width = 0u;
        c->slots[i].height = 0u;
        c->slots[i].stride = 0ULL;
    }
    c->skip_no_flip_hits = 0ULL;
    c->flip_cached_hits = 0ULL;
    c->copy_misses = 0ULL;
}

static inline void violin_fastfb_static_invalidate_slot(ViolinFastFbStaticCache *c, uint32_t slot)
{
    if (c == NULL || slot >= VIOLIN_FASTFB_V24_MAX_SLOTS) {
        return;
    }
    c->slots[slot].valid = false;
    c->slots[slot].mem = NULL;
    c->slots[slot].pa0 = 0ULL;
    c->slots[slot].mem_len = 0ULL;
    c->slots[slot].mali_seq = 0ULL;
    c->slots[slot].width = 0u;
    c->slots[slot].height = 0u;
    c->slots[slot].stride = 0ULL;
}

static inline void violin_fastfb_static_invalidate_all(ViolinFastFbStaticCache *c)
{
    if (c == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < VIOLIN_FASTFB_V24_MAX_SLOTS; ++i) {
        violin_fastfb_static_invalidate_slot(c, i);
    }
}

static inline void violin_fastfb_static_record(
    ViolinFastFbStaticCache *c,
    uint32_t    slot,
    const void *mem,
    uint64_t    pa0,
    uint64_t    mem_len,
    uint64_t    mali_seq,
    uint32_t    width,
    uint32_t    height,
    uint64_t    stride)
{
    if (c == NULL || slot >= VIOLIN_FASTFB_V24_MAX_SLOTS) {
        return;
    }
    if (mem == NULL || pa0 == 0ULL || mem_len == 0ULL || mali_seq == 0ULL ||
        width == 0u || height == 0u || stride == 0ULL) {
        violin_fastfb_static_invalidate_slot(c, slot);
        return;
    }
    c->slots[slot].valid = true;
    c->slots[slot].mem = mem;
    c->slots[slot].pa0 = pa0;
    c->slots[slot].mem_len = mem_len;
    c->slots[slot].mali_seq = mali_seq;
    c->slots[slot].width = width;
    c->slots[slot].height = height;
    c->slots[slot].stride = stride;
}

static inline int32_t violin_fastfb_static_find(
    const ViolinFastFbStaticCache *c,
    uint32_t    slot_count,
    const void *mem,
    uint64_t    pa0,
    uint64_t    mem_len,
    uint64_t    mali_seq,
    uint32_t    width,
    uint32_t    height,
    uint64_t    stride)
{
    if (c == NULL || mem == NULL || pa0 == 0ULL || mem_len == 0ULL || mali_seq == 0ULL) {
        return -1;
    }
    uint32_t lim = (slot_count <= VIOLIN_FASTFB_V24_MAX_SLOTS) ? slot_count : VIOLIN_FASTFB_V24_MAX_SLOTS;
    for (uint32_t i = 0u; i < lim; ++i) {
        const ViolinFastFbSlotTag *s = &c->slots[i];
        if (s->valid &&
            s->mem == mem &&
            s->pa0 == pa0 &&
            s->mem_len == mem_len &&
            s->mali_seq == mali_seq &&
            s->width == width &&
            s->height == height &&
            s->stride == stride) {
            return (int32_t)i;
        }
    }
    return -1;
}

/*
 * Decide FASTFB action for an incoming non-TBU frame.
 * Safety invariants:
 *   - Always returns VIOLIN_FASTFB_COPY_AND_FLIP when knob_fastfb_skip == 0,
 *     blank == true, !ready, !dpu_flip_active, dpu_fault, mali_seq == 0 (CPU-drawn),
 *     any_cpu_dirtied == true, or no cached slot matches.
 *   - Returns VIOLIN_FASTFB_SKIP_ALREADY_SHOWN iff the matching cached slot is
 *     ALREADY the active shown (or queued non-TBU) DPU scanout buffer.
 *   - Returns VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY iff a valid cached slot holds
 *     the exact pixels, so DPU can flip directly to `gDpuFlip.pa[slot]` with 0 copy.
 */
static inline ViolinFastFbStaticAction violin_fastfb_static_decide(
    ViolinFastFbStaticCache *c,
    uint32_t    knob_fastfb_skip,
    bool        ready,
    bool        blank,
    bool        dpu_flip_active,
    bool        dpu_fault,
    uint32_t    slot_count,
    const void *mem,
    uint64_t    pa0,
    uint64_t    mem_len,
    uint64_t    mali_seq,
    bool        any_cpu_dirtied,
    uint32_t    width,
    uint32_t    height,
    uint64_t    stride,
    bool        has_pending,
    bool        pending_is_tbu,
    uint32_t    pending_fastfb_idx,
    bool        shown_is_tbu,
    uint32_t    front_fastfb_idx,
    int32_t    *matched_slot_out)
{
    if (matched_slot_out != NULL) {
        *matched_slot_out = -1;
    }
    if (c == NULL || knob_fastfb_skip == 0u || !ready || blank || !dpu_flip_active || dpu_fault ||
        mem == NULL || pa0 == 0ULL || mem_len == 0ULL || mali_seq == 0ULL || any_cpu_dirtied ||
        slot_count == 0u) {
        if (c != NULL) {
            c->copy_misses++;
        }
        return VIOLIN_FASTFB_COPY_AND_FLIP;
    }
    const int32_t hit = violin_fastfb_static_find(
        c, slot_count, mem, pa0, mem_len, mali_seq, width, height, stride);
    if (hit < 0) {
        c->copy_misses++;
        return VIOLIN_FASTFB_COPY_AND_FLIP;
    }
    if (matched_slot_out != NULL) {
        *matched_slot_out = hit;
    }
    const uint32_t u_hit = (uint32_t)hit;
    const bool already_queued = has_pending && !pending_is_tbu && (pending_fastfb_idx == u_hit);
    const bool already_shown = !has_pending && !shown_is_tbu && (front_fastfb_idx == u_hit);
    if (already_queued || already_shown) {
        c->skip_no_flip_hits++;
        return VIOLIN_FASTFB_SKIP_ALREADY_SHOWN;
    }
    c->flip_cached_hits++;
    return VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY;
}

static inline bool violin_fastfb_action_skips_copy(ViolinFastFbStaticAction act)
{
    return (act == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY) ||
           (act == VIOLIN_FASTFB_SKIP_ALREADY_SHOWN);
}

static inline bool violin_fastfb_action_skips_flip(ViolinFastFbStaticAction act)
{
    return (act == VIOLIN_FASTFB_SKIP_ALREADY_SHOWN);
}

/* =========================================================================
 * Built-In 8-Check Deterministic Freestanding Self-Test
 * ========================================================================= */

static inline int violin_fastfb_v24_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;
    const uint32_t W = 3200u, H = 2136u;
    const uint64_t STR = 12800ULL;
    const uint64_t LEN = 27340800ULL;
    const void *M0 = (const void *)(uintptr_t)0x100000u;
    const void *M1 = (const void *)(uintptr_t)0x200000u;

    /* 1. Mali KMD anti-poisoning: display scanout NEVER sets cpuDirtied; non-scanout overflow does */
    if (!violin_mali_should_mark_cpu_dirtied_v24(true, false) &&
        !violin_mali_should_mark_cpu_dirtied_v24(true, true) &&
        !violin_mali_should_mark_cpu_dirtied_v24(false, true) &&
        violin_mali_should_mark_cpu_dirtied_v24(false, false)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. Mali KMD completion clears cpuDirtied iff completed && writes_page && seq advanced */
    if (violin_mali_should_clear_cpu_dirtied_on_complete_v24(true, 10ULL, 11ULL, true) &&
        !violin_mali_should_clear_cpu_dirtied_on_complete_v24(false, 10ULL, 11ULL, true) &&
        !violin_mali_should_clear_cpu_dirtied_on_complete_v24(true, 11ULL, 11ULL, true) &&
        !violin_mali_should_clear_cpu_dirtied_on_complete_v24(true, 10ULL, 11ULL, false)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -2;
    }

    /* 3. Cold FASTFB cache misses and requires COPY_AND_FLIP; after record, same shown slot skips */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        int32_t slot = -99;
        ViolinFastFbStaticAction a0 = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 42ULL, false,
            W, H, STR, false, false, 0u, false, 0u, &slot);
        violin_fastfb_static_record(&c, 1u, M0, 0x1A0000000ULL, LEN, 42ULL, W, H, STR);
        ViolinFastFbStaticAction a1 = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 42ULL, false,
            W, H, STR, false, false, 0u, false, 1u, &slot);
        if (a0 == VIOLIN_FASTFB_COPY_AND_FLIP &&
            a1 == VIOLIN_FASTFB_SKIP_ALREADY_SHOWN && slot == 1 &&
            violin_fastfb_action_skips_copy(a1) && violin_fastfb_action_skips_flip(a1)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Cached slot valid but TBU or different front slot currently shown -> FLIP_CACHED_ZERO_COPY */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        violin_fastfb_static_record(&c, 2u, M0, 0x1A0000000ULL, LEN, 99ULL, W, H, STR);
        int32_t slot1 = -1, slot2 = -1;
        ViolinFastFbStaticAction a_from_tbu = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 99ULL, false,
            W, H, STR, false, false, 0u, true, 2u, &slot1);
        ViolinFastFbStaticAction a_diff_front = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 99ULL, false,
            W, H, STR, false, false, 0u, false, 0u, &slot2);
        if (a_from_tbu == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY && slot1 == 2 &&
            a_diff_front == VIOLIN_FASTFB_FLIP_CACHED_ZERO_COPY && slot2 == 2 &&
            violin_fastfb_action_skips_copy(a_from_tbu) && !violin_fastfb_action_skips_flip(a_from_tbu)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. CPU-rendered surface (mali_seq == 0) NEVER skipped even if mem/pa0 repeated */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        violin_fastfb_static_record(&c, 0u, M0, 0x1A0000000ULL, LEN, 0ULL, W, H, STR);
        int32_t slot = -1;
        ViolinFastFbStaticAction a = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 0ULL, false,
            W, H, STR, false, false, 0u, false, 0u, &slot);
        if (a == VIOLIN_FASTFB_COPY_AND_FLIP && slot == -1 && !c.slots[0].valid) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. New mali_seq OR any_cpu_dirtied forces fresh COPY_AND_FLIP (never stale frame) */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        violin_fastfb_static_record(&c, 1u, M0, 0x1A0000000ULL, LEN, 50ULL, W, H, STR);
        int32_t s1 = -1, s2 = -1;
        ViolinFastFbStaticAction a_newseq = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 51ULL, false,
            W, H, STR, false, false, 0u, false, 1u, &s1);
        ViolinFastFbStaticAction a_dirty = violin_fastfb_static_decide(
            &c, 1u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 50ULL, true,
            W, H, STR, false, false, 0u, false, 1u, &s2);
        if (a_newseq == VIOLIN_FASTFB_COPY_AND_FLIP && a_dirty == VIOLIN_FASTFB_COPY_AND_FLIP) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Kill-switch knob_fastfb_skip == 0 AND blank ALWAYS force COPY_AND_FLIP */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        violin_fastfb_static_record(&c, 1u, M0, 0x1A0000000ULL, LEN, 77ULL, W, H, STR);
        int32_t s1 = -1, s2 = -1;
        ViolinFastFbStaticAction a_off = violin_fastfb_static_decide(
            &c, 0u, true, false, true, false, 4u, M0, 0x1A0000000ULL, LEN, 77ULL, false,
            W, H, STR, false, false, 0u, false, 1u, &s1);
        ViolinFastFbStaticAction a_blk = violin_fastfb_static_decide(
            &c, 1u, true, true, true, false, 4u, M0, 0x1A0000000ULL, LEN, 77ULL, false,
            W, H, STR, false, false, 0u, false, 1u, &s2);
        if (a_off == VIOLIN_FASTFB_COPY_AND_FLIP && a_blk == VIOLIN_FASTFB_COPY_AND_FLIP) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Slot overwrite invalidation + invalidate_all clears all cached swapchain buffers */
    {
        ViolinFastFbStaticCache c;
        violin_fastfb_static_cache_init(&c);
        violin_fastfb_static_record(&c, 0u, M0, 0x1A0000000ULL, LEN, 80ULL, W, H, STR);
        violin_fastfb_static_record(&c, 1u, M1, 0x1B0000000ULL, LEN, 81ULL, W, H, STR);
        violin_fastfb_static_invalidate_slot(&c, 0u);
        int32_t h0 = violin_fastfb_static_find(&c, 4u, M0, 0x1A0000000ULL, LEN, 80ULL, W, H, STR);
        int32_t h1 = violin_fastfb_static_find(&c, 4u, M1, 0x1B0000000ULL, LEN, 81ULL, W, H, STR);
        violin_fastfb_static_invalidate_all(&c);
        int32_t h2 = violin_fastfb_static_find(&c, 4u, M1, 0x1B0000000ULL, LEN, 81ULL, W, H, STR);
        if (h0 == -1 && h1 == 1 && h2 == -1) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_FASTFB_V24_SELFTEST_COUNT) ? 0 : -99;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_FASTFB_V24_CORE_H */
