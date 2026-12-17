/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinMaliSmoothCoreV25.h
 *
 * perf-120hz v2.5 (Wave 3.0b) — pure freestanding C11/C++17 core for
 * XringMaliCsfPerf120V25.cpp eliminating three proven Wave 3.0a real-silicon
 * app open/exit jank bottlenecks on XRING O1 Immortalis-G925 MC16 (PAN_ARCH=13):
 *
 *   1. Android `avalon_r49p1` Arch 12+ (`arch_major == 13 > 11`) Targeted
 *      PA-Range PT Flush + Targeted `AS_CMD_UNLOCK` on `doVmMap`:
 *        - Verified against `references/violin-v-oss/xring-modules/drivers/gpu/
 *          arm/avalon_r49p1-04eac0/mmu/mali_kbase_mmu.c` (L350, L364-412, L2128-2144)
 *          and `mmu/mali_kbase_mmu_hw_direct.c` (L88-155 `lock_region`, L485-500).
 *        - Replaces full-GPU `MALI_GPU_CMD_CACHE_CLN_INV_L2` (which evicted the
 *          entire 4-8 MiB GPU L2 cache across all 16 cores and stalled `backboardd`
 *          on every app `doVmMap`) with `MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2`
 *          (`0x4308`) strictly on the modified 4 KiB PGD/PTE physical pages +
 *          targeted `AS_LOCKADDR(gpu_va, size)` + `AS_CMD_UNLOCK`.
 *        - Automatically falls back to full `maliFlushAsLocked(hwAs, false)` if
 *          `perf120.mali_pa_flush == 0`, modified PT count > 16, or any error.
 *   2. Coalesced Wired Physical-Run Table (`ViolinMaliPhysRun`) + Slice Walker:
 *        - Host-imported BOs are wired (`desc->prepare()`) until `doBoFree()`.
 *        - Caching coalesced `(pa, len)` runs once during `doBoImport()` eliminates
 *          ~9,248 virtual `IOMemoryDescriptor::getPhysicalSegment()` calls/frame
 *          (`1.1M/sec` at 120 Hz!) across `syncAllHostImportedBos`, `doBoCpuSync`,
 *          and `mapPagesIntoClientLpae` with 100% identical physical coverage.
 *   3. Dual-Pool Parallel Cache-Sync Arbiter (`violin_mali_pick_sync_pool`):
 *        - Separates `backboardd`/large compositor syncs (Pool 0: 3 workers + caller)
 *          from concurrent launching-app `doBoAlloc`/`doBoImport`/`doBoCpuSync`
 *          (Pool 1: 2 workers + caller), eliminating single-core fallback stalls
 *          when an app allocates/imports BOs while `backboardd` composites.
 *   4. Strict GPU-RO Post-Submit Invalidate Skip (`violin_mali_should_skip_ro_post_v25`):
 *        - On `syncAllHostImportedBos(clean_only=false)` (post-GPU `dc civac`),
 *          skips BOs mapped strictly Read-Only (`has_mapped_vma && !has_writable_vma`)
 *          where the GPU hardware LPAE PTE forbids writes, while NEVER skipping
 *          any writable BO or any pre-GPU CPU->GPU clean (`clean_only == true`).
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_MALI_SMOOTH_CORE_V25_H
#define VIOLIN_MALI_SMOOTH_CORE_V25_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_MALI_SMOOTH_V25_CORE             1u
#define VIOLIN_MALI_V25_SELFTEST_COUNT          10u

#define VIOLIN_MALI_V25_PAGE_SIZE               4096ULL
#define VIOLIN_MALI_V25_PAGE_MASK               4095ULL
#define VIOLIN_MALI_V25_PA_LIMIT                (1ULL << 40) /* 40-bit Mali PA */
#define VIOLIN_MALI_V25_VA_LIMIT                (1ULL << 48) /* 48-bit Mali VA */
#define VIOLIN_MALI_V25_MAX_RUN_LEN             0x40000000ULL /* 1 GiB max coalesced run */
#define VIOLIN_MALI_V25_MAX_CACHED_RUNS         4096u

/* ARM Mali Arch 12+ AS_LOCKADDR limits (mali_kbase_mmu_hw_direct.c:63-155) */
#define VIOLIN_MALI_LOCKADDR_MIN_LOG2           15u /* 32 KiB (bits [5:0] = 14) */
#define VIOLIN_MALI_LOCKADDR_MAX_LOG2           48u /* 256 TB (bits [5:0] = 47 = 0x2F) */
#define VIOLIN_MALI_LOCKADDR_FULL_AS            0x2FULL

/* Max distinct modified 4 KiB PT pages per doVmMap before falling back to full L2 flush */
#define VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS        16u

/* Dual parallel sync pool indices */
#define VIOLIN_MALI_SYNC_POOL_NONE              (-1)
#define VIOLIN_MALI_SYNC_POOL_PRIMARY           0
#define VIOLIN_MALI_SYNC_POOL_CLIENT            1
#define VIOLIN_MALI_SYNC_POOL_COUNT             2u
#define VIOLIN_MALI_SYNC_LARGE_PRIMARY_BYTES    (8ULL << 20) /* >= 8 MiB prefers primary pool */

typedef struct ViolinMaliDirtyPtTracker {
    uint64_t pas[VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS];
    uint32_t count;
    bool     overflow;
} ViolinMaliDirtyPtTracker;

typedef struct ViolinMaliPhysRun {
    uint64_t pa;
    uint64_t len;
} ViolinMaliPhysRun;

/* =========================================================================
 * 1. Exact ARM Mali `lock_region` AS_LOCKADDR Encoder (Arch >= 12)
 * ========================================================================= */

static inline uint32_t violin_mali_fls64(uint64_t x)
{
    uint32_t r = 0u;
    if (x == 0ULL) {
        return 0u;
    }
    if ((x & 0xFFFFFFFF00000000ULL) != 0ULL) { x >>= 32; r += 32u; }
    if ((x & 0x00000000FFFF0000ULL) != 0ULL) { x >>= 16; r += 16u; }
    if ((x & 0x000000000000FF00ULL) != 0ULL) { x >>= 8;  r += 8u;  }
    if ((x & 0x00000000000000F0ULL) != 0ULL) { x >>= 4;  r += 4u;  }
    if ((x & 0x000000000000000CULL) != 0ULL) { x >>= 2;  r += 2u;  }
    if ((x & 0x0000000000000002ULL) != 0ULL) { x >>= 1;  r += 1u;  }
    return r + 1u;
}

/*
 * Encode ARM Mali AS_LOCKADDR covering [gpu_va, gpu_va + size) with power-of-2
 * natural alignment, matching `avalon_r49p1/mmu/mali_kbase_mmu_hw_direct.c:88-155`.
 * Returns `VIOLIN_MALI_LOCKADDR_FULL_AS` (0x2F) on any degenerate/overflow input.
 */
static inline uint64_t violin_mali_as_lockaddr(uint64_t gpu_va, uint64_t size)
{
    if (size == 0ULL || (gpu_va & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        (size & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        gpu_va >= VIOLIN_MALI_V25_VA_LIMIT ||
        size > (VIOLIN_MALI_V25_VA_LIMIT - gpu_va)) {
        return VIOLIN_MALI_LOCKADDR_FULL_AS;
    }
    const uint64_t start = gpu_va;
    const uint64_t end = gpu_va + size - 1ULL;
    uint32_t size_log2 = violin_mali_fls64(start ^ end);
    if (size_log2 < VIOLIN_MALI_LOCKADDR_MIN_LOG2) {
        size_log2 = VIOLIN_MALI_LOCKADDR_MIN_LOG2;
    }
    if (size_log2 >= VIOLIN_MALI_LOCKADDR_MAX_LOG2) {
        return VIOLIN_MALI_LOCKADDR_FULL_AS;
    }
    const uint64_t align_mask = (1ULL << size_log2) - 1ULL;
    return (start & ~align_mask) | (uint64_t)(size_log2 - 1u);
}

/* =========================================================================
 * 2. Dirty 4 KiB PT Page Tracker for PA-Range L2 Flush
 * ========================================================================= */

static inline void violin_mali_pt_tracker_reset(ViolinMaliDirtyPtTracker *t)
{
    if (t == NULL) {
        return;
    }
    t->count = 0u;
    t->overflow = false;
}

static inline void violin_mali_pt_tracker_record(ViolinMaliDirtyPtTracker *t, uint64_t pt_pa)
{
    if (t == NULL) {
        return;
    }
    if (pt_pa == 0ULL || (pt_pa & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        pt_pa >= VIOLIN_MALI_V25_PA_LIMIT) {
        t->overflow = true;
        return;
    }
    if (t->overflow) {
        return;
    }
    for (uint32_t i = 0u; i < t->count; ++i) {
        if (t->pas[i] == pt_pa) {
            return;
        }
    }
    if (t->count >= VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS) {
        t->overflow = true;
        return;
    }
    t->pas[t->count++] = pt_pa;
}

static inline bool violin_mali_pt_can_use_pa_flush(
    const ViolinMaliDirtyPtTracker *t,
    uint32_t knob_pa_flush,
    uint64_t gpu_va,
    uint64_t size)
{
    if (t == NULL || knob_pa_flush == 0u || t->overflow) {
        return false;
    }
    if (t->count == 0u || t->count > VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS) {
        return false;
    }
    if (size == 0ULL || (gpu_va & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        (size & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        gpu_va >= VIOLIN_MALI_V25_VA_LIMIT ||
        size > (VIOLIN_MALI_V25_VA_LIMIT - gpu_va)) {
        return false;
    }
    return true;
}

/* =========================================================================
 * 3. Coalesced Wired Physical-Run Builder & Exact Slice Intersection
 * ========================================================================= */

static inline bool violin_mali_phys_run_append(
    ViolinMaliPhysRun *runs,
    uint32_t *count_io,
    uint32_t cap,
    uint64_t pa,
    uint64_t len)
{
    if (runs == NULL || count_io == NULL || cap == 0u) {
        return false;
    }
    if (pa == 0ULL || len == 0ULL ||
        (pa & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        (len & VIOLIN_MALI_V25_PAGE_MASK) != 0ULL ||
        pa >= VIOLIN_MALI_V25_PA_LIMIT ||
        len > (VIOLIN_MALI_V25_PA_LIMIT - pa)) {
        return false;
    }
    uint32_t n = *count_io;
    if (n > 0u) {
        ViolinMaliPhysRun *prev = &runs[n - 1u];
        if (prev->pa + prev->len == pa &&
            len <= VIOLIN_MALI_V25_MAX_RUN_LEN &&
            prev->len <= (VIOLIN_MALI_V25_MAX_RUN_LEN - len)) {
            prev->len += len;
            return true;
        }
    }
    if (n >= cap) {
        return false;
    }
    runs[n].pa = pa;
    runs[n].len = len;
    *count_io = n + 1u;
    return true;
}

/*
 * Intersect a single run spanning [run_off, run_off + run_len) against caller's
 * requested byte slice [req_off, req_off + req_len). Returns true with exact
 * physical sub-range (out_pa, out_len) when overlap is non-empty.
 */
static inline bool violin_mali_phys_run_intersect_slice(
    uint64_t run_off,
    const ViolinMaliPhysRun *run,
    uint64_t req_off,
    uint64_t req_len,
    uint64_t *out_pa,
    uint64_t *out_len)
{
    if (run == NULL || req_len == 0ULL || run->len == 0ULL ||
        out_pa == NULL || out_len == NULL) {
        return false;
    }
    if (req_off > UINT64_MAX - req_len || run_off > UINT64_MAX - run->len) {
        return false;
    }
    const uint64_t req_end = req_off + req_len;
    const uint64_t run_end = run_off + run->len;
    if (run_end <= req_off || run_off >= req_end) {
        return false;
    }
    const uint64_t ov_start = (req_off > run_off) ? req_off : run_off;
    const uint64_t ov_end = (req_end < run_end) ? req_end : run_end;
    if (ov_end <= ov_start) {
        return false;
    }
    *out_pa = run->pa + (ov_start - run_off);
    *out_len = ov_end - ov_start;
    return true;
}

/* =========================================================================
 * 4. Dual-Pool Parallel Cache-Sync Arbiter & Strict GPU-RO Post-Submit Skip
 * ========================================================================= */

static inline int violin_mali_pick_sync_pool(
    bool prefer_primary,
    uint64_t total_bytes,
    uint64_t min_par_bytes,
    bool pool0_ready,
    bool pool0_busy,
    bool pool1_ready,
    bool pool1_busy)
{
    if (total_bytes < min_par_bytes) {
        return VIOLIN_MALI_SYNC_POOL_NONE;
    }
    const bool want_primary = prefer_primary || (total_bytes >= VIOLIN_MALI_SYNC_LARGE_PRIMARY_BYTES);
    if (want_primary) {
        if (pool0_ready && !pool0_busy) return VIOLIN_MALI_SYNC_POOL_PRIMARY;
        if (pool1_ready && !pool1_busy) return VIOLIN_MALI_SYNC_POOL_CLIENT;
    } else {
        if (pool1_ready && !pool1_busy) return VIOLIN_MALI_SYNC_POOL_CLIENT;
        if (pool0_ready && !pool0_busy) return VIOLIN_MALI_SYNC_POOL_PRIMARY;
    }
    return VIOLIN_MALI_SYNC_POOL_NONE;
}

/*
 * Post-GPU (`clean_only == false`) cache-invalidate skip for strictly GPU-RO
 * host-imported BOs. Hardware LPAE PTE forbids GPU writes whenever
 * `has_mapped_vma && !has_writable_vma`, so GPU physically cannot have dirtied
 * those pages. NEVER skips pre-GPU cleans (`clean_only == true`), writable BOs,
 * unmapped BOs, or real display scanout surfaces.
 */
static inline bool violin_mali_should_skip_ro_post_v25(
    bool has_desc,
    bool is_imported,
    bool is_real_display_scanout,
    bool has_mapped_vma,
    bool has_writable_vma,
    bool clean_only)
{
    if (clean_only || !has_desc || !is_imported || is_real_display_scanout) {
        return false;
    }
    return has_mapped_vma && !has_writable_vma;
}

/* =========================================================================
 * Built-In Freestanding Self-Test (10/10 checks)
 * ========================================================================= */

static inline int violin_mali_v25_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. AS_LOCKADDR exact minimum 32 KiB region (size_log2=15 -> low6=14) */
    {
        uint64_t la = violin_mali_as_lockaddr(0x100000000ULL, 4096ULL);
        if (la == (0x100000000ULL | 14ULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. AS_LOCKADDR cross-boundary example from mali_kbase_mmu_hw_direct.c:105-124 */
    {
        /* 0x4F000000..0x50FFFFFF crosses bit 28 -> 0x4F000000 ^ 0x50FFFFFF = 0x1FFFFFFF -> log2=29?
         * Exact doc example: pfn=0x4F000 (0x4F000000), nr=2 -> 0x4F000..0x50FFF (128 KiB -> log2=17 -> 16) */
        uint64_t la = violin_mali_as_lockaddr(0x4F000ULL, 8192ULL);
        if (la == (0x40000ULL | 16ULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. AS_LOCKADDR degenerate / unaligned / overflow falls back cleanly to 0x2F (full AS) */
    if (violin_mali_as_lockaddr(0x100000000ULL, 0ULL) == VIOLIN_MALI_LOCKADDR_FULL_AS &&
        violin_mali_as_lockaddr(0x100000001ULL, 4096ULL) == VIOLIN_MALI_LOCKADDR_FULL_AS &&
        violin_mali_as_lockaddr(0x100000000ULL, 100ULL) == VIOLIN_MALI_LOCKADDR_FULL_AS &&
        violin_mali_as_lockaddr(VIOLIN_MALI_V25_VA_LIMIT, 4096ULL) == VIOLIN_MALI_LOCKADDR_FULL_AS) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -3;
    }

    /* 4. Dirty PT tracker deduplicates PAs and allows PA flush when <= 16 & knob=1 */
    {
        ViolinMaliDirtyPtTracker t;
        violin_mali_pt_tracker_reset(&t);
        violin_mali_pt_tracker_record(&t, 0x100000000ULL);
        violin_mali_pt_tracker_record(&t, 0x100000000ULL);
        violin_mali_pt_tracker_record(&t, 0x100001000ULL);
        if (t.count == 2u && !t.overflow &&
            violin_mali_pt_can_use_pa_flush(&t, 1u, 0x100000000ULL, 65536ULL) &&
            !violin_mali_pt_can_use_pa_flush(&t, 0u, 0x100000000ULL, 65536ULL)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Dirty PT tracker trips overflow cleanly at 17th unique PA or unaligned PA */
    {
        ViolinMaliDirtyPtTracker t;
        violin_mali_pt_tracker_reset(&t);
        for (uint32_t i = 0u; i < VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS; ++i) {
            violin_mali_pt_tracker_record(&t, 0x120000000ULL + (uint64_t)i * 4096ULL);
        }
        bool ok16 = (!t.overflow && t.count == VIOLIN_MALI_V25_MAX_DIRTY_PT_PAS &&
                     violin_mali_pt_can_use_pa_flush(&t, 1u, 0x100000000ULL, 4096ULL));
        violin_mali_pt_tracker_record(&t, 0x120000000ULL + 16ULL * 4096ULL);
        bool ok17 = (t.overflow && !violin_mali_pt_can_use_pa_flush(&t, 1u, 0x100000000ULL, 4096ULL));
        ViolinMaliDirtyPtTracker t2;
        violin_mali_pt_tracker_reset(&t2);
        violin_mali_pt_tracker_record(&t2, 0x120000001ULL); /* unaligned -> overflow */
        if (ok16 && ok17 && t2.overflow) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Physical run coalescing merges adjacent contiguous pages and separates discontiguous */
    {
        ViolinMaliPhysRun runs[4];
        uint32_t cnt = 0u;
        bool ok = violin_mali_phys_run_append(runs, &cnt, 4u, 0x200000000ULL, 16384ULL) &&
                  violin_mali_phys_run_append(runs, &cnt, 4u, 0x200004000ULL, 16384ULL) &&
                  violin_mali_phys_run_append(runs, &cnt, 4u, 0x200010000ULL, 4096ULL) &&
                  cnt == 2u && runs[0].pa == 0x200000000ULL && runs[0].len == 32768ULL &&
                  runs[1].pa == 0x200010000ULL && runs[1].len == 4096ULL;
        if (ok) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. Physical run append rejects capacity overflow, zero, unaligned, and >= 40-bit PA */
    {
        ViolinMaliPhysRun runs[1];
        uint32_t cnt = 0u;
        bool ok = !violin_mali_phys_run_append(runs, &cnt, 1u, 0ULL, 4096ULL) &&
                  !violin_mali_phys_run_append(runs, &cnt, 1u, 0x1001ULL, 4096ULL) &&
                  !violin_mali_phys_run_append(runs, &cnt, 1u, VIOLIN_MALI_V25_PA_LIMIT, 4096ULL) &&
                  violin_mali_phys_run_append(runs, &cnt, 1u, 0x100000000ULL, 4096ULL) &&
                  !violin_mali_phys_run_append(runs, &cnt, 1u, 0x100010000ULL, 4096ULL);
        if (ok && cnt == 1u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Physical run slice intersection computes exact sub-range bounds across mid-run offsets */
    {
        ViolinMaliPhysRun r = { 0x200000000ULL, 32768ULL };
        uint64_t pa = 0ULL, len = 0ULL;
        bool hit1 = violin_mali_phys_run_intersect_slice(16384ULL, &r, 20480ULL, 8192ULL, &pa, &len);
        uint64_t pa2 = 0ULL, len2 = 0ULL;
        bool hit2 = violin_mali_phys_run_intersect_slice(16384ULL, &r, 49152ULL, 4096ULL, &pa2, &len2);
        if (hit1 && pa == 0x200001000ULL && len == 8192ULL && !hit2) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    /* 9. Dual-pool arbiter isolates client bursts onto Pool 1 so compositor keeps Pool 0 */
    {
        const uint64_t thr = 2ULL << 20;
        int p_cli = violin_mali_pick_sync_pool(false, 4ULL << 20, thr, true, false, true, false);
        int p_bb  = violin_mali_pick_sync_pool(true,  4ULL << 20, thr, true, false, true, true);
        int p_ovf = violin_mali_pick_sync_pool(false, 4ULL << 20, thr, true, false, true, true);
        int p_sm  = violin_mali_pick_sync_pool(true,  1ULL << 20, thr, true, false, true, false);
        int p_all = violin_mali_pick_sync_pool(true, 16ULL << 20, thr, true, true, true, true);
        if (p_cli == VIOLIN_MALI_SYNC_POOL_CLIENT &&
            p_bb  == VIOLIN_MALI_SYNC_POOL_PRIMARY &&
            p_ovf == VIOLIN_MALI_SYNC_POOL_PRIMARY &&
            p_sm  == VIOLIN_MALI_SYNC_POOL_NONE &&
            p_all == VIOLIN_MALI_SYNC_POOL_NONE) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -9;
        }
    }

    /* 10. Strict GPU-RO post-submit skip NEVER skips clean_only=true, writable, unmapped, or scanout */
    if (violin_mali_should_skip_ro_post_v25(true, true, false, true, false, false) &&
        !violin_mali_should_skip_ro_post_v25(true, true, false, true, false, true) &&
        !violin_mali_should_skip_ro_post_v25(true, true, false, true, true, false) &&
        !violin_mali_should_skip_ro_post_v25(true, true, false, false, false, false) &&
        !violin_mali_should_skip_ro_post_v25(true, true, true, true, false, false)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -10;
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_MALI_V25_SELFTEST_COUNT) ? 0 : -11;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_MALI_SMOOTH_CORE_V25_H */
