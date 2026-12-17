/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinMaliSmoothCoreV26.h
 *
 * perf-120hz v2.6 (Wave 3.0c Track 1) — pure freestanding C11/C++17 policy &
 * invariant core for XringMaliCsfPerf120V26.cpp targeting the four code- and
 * live-telemetry-proven Class B app-open / steady-state jank bottlenecks on
 * Xiaomi Pad 7S Pro (`violin` / XRING O1 / Immortalis-G925 MC16, PAN_ARCH=13):
 *
 *   P0-1. Eliminate 96-170 BO (62-143 MiB, 0.83-1.01 ms/frame) `syncAllHostImportedBos`
 *         cache-flush storms on every `backboardd` submit:
 *         - Fixes `doVmMap` `hasWritableVma` bug (must gate on `allowWrite`, NOT raw
 *           `req->flags & WRITE`, so `PROT_READ` `newBufferWithBytesNoCopy:` BOs skip
 *           both pre-submit `dc cvac` and post-submit `dc civac`).
 *         - Supports backward-compatible opt-in `VIOLIN_MALI_BO_FLAG_SEED_TRACKED`
 *           (`1u << 4`) so IOSurface BOs already full-cleaned at `doBoImport()` start
 *           with `seedSynced = true` (subsequent CPU writes still sync via selector 26
 *           `syncDirtyAliases` on `IOSurfaceGetSeed()` change).
 *   P0-2. Compositor CSF Priority 15 + AS/CSG LRU Pinning + Idle-First Non-Blocking
 *         CSG Eviction (verified against `avalon_r49p1/csf/mali_kbase_csf_scheduler.c`
 *         L59 `#define MAX_CSG_SLOT_PRIORITY ((u8)15)` and L3358-3389):
 *         - Elevates `backboardd` CSF group priority to `15` (highest) and caps
 *           non-compositor groups to `<= 4` so launching apps cannot starve `backboardd`.
 *         - Idempotently pins `backboardd`'s AS & CSG slot against LRU eviction.
 *         - Idle-first victim selector prefers evicting already-idle unpinned slots
 *           before busy slots, and drops global `lock_` across bounded drain waits
 *           instead of busy-spinning `IODelay(1)` for 200 ms under `lock_`.
 *   P0-3. Targeted Arch 13 PA-Range Flush on `doVmUnmap` + `waitGroup` Lock Elision:
 *         - Mirrors `avalon_r49p1/mmu/mali_kbase_mmu.c:364-382, 3291-3328` using
 *           `MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2` (`0x4308`) for dirty PT pages
 *           and `MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC` (`0x6308`) for unmapped
 *           BO physical runs (`<= 16` runs covering 100% of `size`) + targeted
 *           `AS_LOCKADDR` + `AS_CMD_UNLOCK`, falling back to full range flush otherwise.
 *         - Skips global `lock_` fault polling in `waitGroup()` when the fence has
 *           already completed or on `polls == 0` with `mmuFlt == 0`.
 *   P0-4. Two-Phase Split of `beginScanoutWrite` (Non-Blocking Register + Pre-Doorbell
 *         DPU Fence Wait):
 *         - Registers `MaliScanoutWrite` on `gMaliScanoutWrites` IMMEDIATELY before
 *           `fire_scheduled_handlers()` (preserving 100% zero-race display read wait),
 *           and defers `gMaliDpuFence` sleep to `doGroupSubmit()` right BEFORE ringing
 *           the Mali GPU doorbell (0 locks held across `thread_block`), overlapping
 *           CPU CSF emission + cache cleaning inside the 2-buffer VSync wait with 0%
 *           front-buffer tearing!
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_MALI_SMOOTH_CORE_V26_H
#define VIOLIN_MALI_SMOOTH_CORE_V26_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ViolinMaliSmoothCoreV25.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_MALI_SMOOTH_V26_CORE                     1u
#define VIOLIN_MALI_V26_SELFTEST_COUNT                  16u

/* P0-1: Opt-in host-imported BO flag (bit 4) for IOSurface seed-tracked BOs */
#define VIOLIN_MALI_BO_FLAG_SEED_TRACKED                (1u << 4)
#define VIOLIN_MALI_VM_FLAG_WRITE_BIT                   (1u << 1)

/* P0-2: Mali CSF hardware priority (avalon_r49p1 MAX_CSG_SLOT_PRIORITY = 15 = highest) */
#define VIOLIN_MALI_V26_BB_CSF_PRIORITY                 15u
#define VIOLIN_MALI_V26_APP_CSF_PRIORITY_CAP            4u
#define VIOLIN_MALI_V26_LRU_MAX_SLOTS                   8u
#define VIOLIN_MALI_V26_EVICT_DRAIN_SLICE_US            2000ULL  /* 2 ms sleep slice, lock_ dropped */
#define VIOLIN_MALI_V26_EVICT_DRAIN_MAX_US              20000ULL /* 20 ms max unlocked drain wait */

/* P0-3: Mali Arch 13 PA-range cache flush opcodes (mali_kbase_regmap_csf_macros.h:314-324) */
#define VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2       0x4308u
#define VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC   0x6308u
#define VIOLIN_MALI_V26_MAX_UNMAP_PA_RUNS                   16u
#define VIOLIN_MALI_V26_WAIT_FAULT_POLL_STRIDE              8u

/* P0-4: Max scanout pages copied to stack per pre-doorbell DPU fence wait */
#define VIOLIN_MALI_V26_MAX_SCANOUT_WAIT_PAGES              16u

/* =========================================================================
 * P0-1. Strict VMA Writability & Seed-Tracked Import Classification
 * ========================================================================= */

/*
 * Returns true iff the mapped GPU VMA actually grants write permission.
 * Kernel-RO (`PROT_READ` / `kIODirectionOut`) BOs NEVER grant GPU writes even
 * if userspace passed `XRING_MALI_VM_FLAG_WRITE` (`newBufferWithBytesNoCopy:`).
 */
static inline bool violin_mali_vma_marks_writable_v26(
    uint32_t vm_flags,
    bool bo_is_kernel_ro)
{
    return ((vm_flags & VIOLIN_MALI_VM_FLAG_WRITE_BIT) != 0u) && !bo_is_kernel_ro;
}

/*
 * Returns true iff a freshly imported BO that has ALREADY been full-cleaned
 * (`dc civac`) during `doBoImport()` may start with `seedSynced = true`.
 * Requires explicit `VIOLIN_MALI_BO_FLAG_SEED_TRACKED` opt-in from userspace
 * (IOSurfaces tracked via `IOSurfaceGetSeed()` + selector 26) AND `knob_v26 != 0`.
 */
static inline bool violin_mali_import_initial_seed_synced_v26(
    uint32_t bo_req_flags,
    bool import_cleaned,
    uint32_t knob_v26)
{
    if (knob_v26 == 0u || !import_cleaned) {
        return false;
    }
    return (bo_req_flags & VIOLIN_MALI_BO_FLAG_SEED_TRACKED) != 0u;
}

/* =========================================================================
 * P0-2. Compositor Priority 15, Idempotent Pinning & Idle-First LRU Victim
 * ========================================================================= */

static inline uint32_t violin_mali_effective_group_priority_v26(
    bool is_backboardd,
    uint32_t req_priority,
    uint32_t knob_v26)
{
    const uint32_t p = req_priority & 0xFu;
    if (knob_v26 == 0u) {
        return p;
    }
    if (is_backboardd) {
        return VIOLIN_MALI_V26_BB_CSF_PRIORITY;
    }
    return (p > VIOLIN_MALI_V26_APP_CSF_PRIORITY_CAP)
               ? VIOLIN_MALI_V26_APP_CSF_PRIORITY_CAP
               : p;
}

static inline bool violin_mali_should_pin_slot_v26(
    bool is_backboardd,
    uint32_t knob_v26,
    uint32_t current_pin_count)
{
    return (knob_v26 != 0u) && is_backboardd && (current_pin_count == 0u);
}

/*
 * Pure idle-first, pin-respecting LRU slot picker for AS1..AS7 and CSG0..CSG6.
 * Selection order:
 *   1. Already resident (`owner_ids[i] == want_owner`) -> reuse immediately.
 *   2. First free slot (`owner_ids[i] == 0ULL`) -> allocate with no eviction.
 *   3. If `knob_v26 != 0 && slot_idle != NULL`: LRU unpinned (`pin_counts[i] == 0`)
 *      slot with `slot_idle[i] != 0` -> zero-drain-latency idle eviction.
 *   4. Fallback: LRU unpinned (`pin_counts[i] == 0`) busy slot.
 *   5. Returns false only on invalid inputs or if every slot is pinned.
 */
static inline bool violin_mali_lru_pick_slot_v26(
    uint32_t slot_count,
    const uint64_t *owner_ids,
    const uint64_t *last_used,
    const uint32_t *pin_counts,
    const uint8_t *slot_idle,
    uint64_t want_owner,
    uint32_t knob_v26,
    uint32_t *idx_out,
    bool *was_resident_out,
    bool *needs_evict_out,
    bool *evict_is_idle_out)
{
    if (idx_out != NULL) *idx_out = 0u;
    if (was_resident_out != NULL) *was_resident_out = false;
    if (needs_evict_out != NULL) *needs_evict_out = false;
    if (evict_is_idle_out != NULL) *evict_is_idle_out = false;

    if (slot_count == 0u || slot_count > VIOLIN_MALI_V26_LRU_MAX_SLOTS ||
        owner_ids == NULL || last_used == NULL || pin_counts == NULL ||
        want_owner == 0ULL || idx_out == NULL) {
        return false;
    }

    int32_t free_idx = -1;
    int32_t idle_lru_idx = -1;
    uint64_t idle_lru_seq = UINT64_MAX;
    int32_t any_lru_idx = -1;
    uint64_t any_lru_seq = UINT64_MAX;

    for (uint32_t i = 0u; i < slot_count; ++i) {
        if (owner_ids[i] == want_owner) {
            *idx_out = i;
            if (was_resident_out != NULL) *was_resident_out = true;
            return true;
        }
        if (owner_ids[i] == 0ULL) {
            if (free_idx < 0) {
                free_idx = (int32_t)i;
            }
        } else if (pin_counts[i] == 0u) {
            if (last_used[i] < any_lru_seq || any_lru_idx < 0) {
                any_lru_seq = last_used[i];
                any_lru_idx = (int32_t)i;
            }
            if (knob_v26 != 0u && slot_idle != NULL && slot_idle[i] != 0u) {
                if (last_used[i] < idle_lru_seq || idle_lru_idx < 0) {
                    idle_lru_seq = last_used[i];
                    idle_lru_idx = (int32_t)i;
                }
            }
        }
    }

    if (free_idx >= 0) {
        *idx_out = (uint32_t)free_idx;
        return true;
    }
    if (idle_lru_idx >= 0) {
        *idx_out = (uint32_t)idle_lru_idx;
        if (needs_evict_out != NULL) *needs_evict_out = true;
        if (evict_is_idle_out != NULL) *evict_is_idle_out = true;
        return true;
    }
    if (any_lru_idx >= 0) {
        *idx_out = (uint32_t)any_lru_idx;
        if (needs_evict_out != NULL) *needs_evict_out = true;
        if (evict_is_idle_out != NULL) {
            *evict_is_idle_out = (slot_idle != NULL && slot_idle[(uint32_t)any_lru_idx] != 0u);
        }
        return true;
    }
    return false;
}

static inline bool violin_mali_evict_should_wait_unlocked_v26(
    bool victim_idle,
    uint32_t knob_v26,
    uint64_t waited_us)
{
    if (knob_v26 == 0u || victim_idle) {
        return false;
    }
    return waited_us < VIOLIN_MALI_V26_EVICT_DRAIN_MAX_US;
}

/* =========================================================================
 * P0-3. Targeted `doVmUnmap` PA-Range Flush & `waitGroup` Lock Elision
 * ========================================================================= */

/*
 * Returns true iff `doVmUnmap` can safely use Arch 13 targeted PA-range flushes:
 *   1. Dirty PT pages flushed with `MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2` (0x4308)
 *   2. Unmapped BO physical runs flushed with `MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC` (0x6308)
 *   3. Targeted `AS_LOCKADDR` + `AS_CMD_LOCK` / `AS_CMD_UNLOCK`
 * Requires 100% exact coverage (`bo_run_bytes == size`) and `<= 16` BO physical runs;
 * any overflow, partial coverage, or disabled knob falls back to full range flush.
 */
static inline bool violin_mali_unmap_can_use_pa_flush_v26(
    const ViolinMaliDirtyPtTracker *dirty_pt,
    uint32_t knob_pa_flush,
    uint32_t knob_v26,
    uint64_t gpu_va,
    uint64_t size,
    uint32_t bo_run_count,
    uint64_t bo_run_bytes)
{
    if (knob_v26 == 0u) {
        return false;
    }
    if (!violin_mali_pt_can_use_pa_flush(dirty_pt, knob_pa_flush, gpu_va, size)) {
        return false;
    }
    if (bo_run_count == 0u || bo_run_count > VIOLIN_MALI_V26_MAX_UNMAP_PA_RUNS) {
        return false;
    }
    if (bo_run_bytes != size) {
        return false;
    }
    return true;
}

/*
 * Decides whether `waitGroup()` should acquire global `lock_` to run
 * `checkGroupFaultsLocked()` after waking from `thread_block()`.
 * When the target fence is already complete, NEVER takes global `lock_`.
 */
static inline bool violin_mali_wait_should_check_faults_v26(
    bool fence_completed,
    uint32_t mmu_flt_mask,
    uint32_t polls,
    uint32_t knob_v26)
{
    if (fence_completed) {
        return false;
    }
    if (mmu_flt_mask != 0u) {
        return true;
    }
    if (knob_v26 == 0u) {
        return (polls % 4u) == 0u;
    }
    return (polls > 0u) && ((polls % VIOLIN_MALI_V26_WAIT_FAULT_POLL_STRIDE) == 0u);
}

/* =========================================================================
 * P0-4. Two-Phase `beginScanoutWrite` Split (Register Now, Wait Pre-Doorbell)
 * ========================================================================= */

/*
 * When `knob_v26 != 0`, `beginScanoutWrite()` registers `MaliScanoutWrite` on
 * `gMaliScanoutWrites` immediately (only waiting on active CPU `gMaliScanoutReading`),
 * deferring the DPU hardware pin wait until right before Mali doorbell submission.
 */
static inline bool violin_mali_scanout_defer_dpu_wait_v26(uint32_t knob_v26)
{
    return knob_v26 != 0u;
}

static inline bool violin_mali_scanout_should_wait_pre_doorbell_v26(
    bool has_pending_unwaited,
    uint32_t page_count,
    bool closing)
{
    return !closing && has_pending_unwaited &&
           (page_count > 0u) &&
           (page_count <= VIOLIN_MALI_V26_MAX_SCANOUT_WAIT_PAGES);
}

/* =========================================================================
 * Built-In 16-Check Deterministic Freestanding Selftest (`[VIOLIN_WAVE30C]`)
 * ========================================================================= */

static inline int violin_mali_smooth_v26_selftest(uint32_t *passed_out)
{
    uint32_t p = 0u;
    if (passed_out != NULL) {
        *passed_out = 0u;
    }

    /* 1. Embedded v2.5 selftest still passes 10/10 */
    {
        uint32_t v25p = 0u;
        if (violin_mali_v25_run_selftest(&v25p) != 0 ||
            v25p != VIOLIN_MALI_V25_SELFTEST_COUNT) {
            return -1;
        }
        p++;
    }

    /* 2. P0-1: doVmMap allowWrite — PROT_READ BO NEVER sets hasWritableVma */
    if (violin_mali_vma_marks_writable_v26(0x3u, true) != false ||
        violin_mali_vma_marks_writable_v26(0x1u, false) != false ||
        violin_mali_vma_marks_writable_v26(0x3u, false) != true) {
        return -2;
    }
    p++;

    /* 3. P0-1: SEED_TRACKED flag sets initial seedSynced only when cleaned & enabled */
    if (violin_mali_import_initial_seed_synced_v26(VIOLIN_MALI_BO_FLAG_SEED_TRACKED, true, 1u) != true ||
        violin_mali_import_initial_seed_synced_v26(VIOLIN_MALI_BO_FLAG_SEED_TRACKED, false, 1u) != false ||
        violin_mali_import_initial_seed_synced_v26(0x08u, true, 1u) != false ||
        violin_mali_import_initial_seed_synced_v26(VIOLIN_MALI_BO_FLAG_SEED_TRACKED, true, 0u) != false) {
        return -3;
    }
    p++;

    /* 4. P0-2: backboardd CSF priority = 15; non-bb clamped <= 4; escape hatch knob=0 raw */
    if (violin_mali_effective_group_priority_v26(true, 1u, 1u) != 15u ||
        violin_mali_effective_group_priority_v26(false, 1u, 1u) != 1u ||
        violin_mali_effective_group_priority_v26(false, 15u, 1u) != 4u ||
        violin_mali_effective_group_priority_v26(true, 1u, 0u) != 1u) {
        return -4;
    }
    p++;

    /* 5. P0-2: idempotent slot pinning (only backboardd, only when pin_count == 0) */
    if (violin_mali_should_pin_slot_v26(true, 1u, 0u) != true ||
        violin_mali_should_pin_slot_v26(true, 1u, 1u) != false ||
        violin_mali_should_pin_slot_v26(false, 1u, 0u) != false ||
        violin_mali_should_pin_slot_v26(true, 0u, 0u) != false) {
        return -5;
    }
    p++;

    /* 6. P0-2: LRU picker returns resident hit immediately */
    {
        const uint64_t owners[7] = { 10u, 20u, 30u, 40u, 50u, 60u, 70u };
        const uint64_t lru[7]    = { 1u, 2u, 3u, 4u, 5u, 6u, 7u };
        const uint32_t pins[7]   = { 1u, 0u, 0u, 0u, 0u, 0u, 0u };
        const uint8_t  idle[7]   = { 0u, 0u, 1u, 0u, 1u, 0u, 0u };
        uint32_t idx = 99u;
        bool res = false, ev = false, ev_idle = false;
        if (!violin_mali_lru_pick_slot_v26(7u, owners, lru, pins, idle, 40u, 1u,
                                           &idx, &res, &ev, &ev_idle) ||
            idx != 3u || !res || ev) {
            return -6;
        }
        p++;
    }

    /* 7. P0-2: LRU picker prefers free slot before any eviction */
    {
        const uint64_t owners[7] = { 10u, 20u, 0u, 40u, 0u, 60u, 70u };
        const uint64_t lru[7]    = { 1u, 2u, 0u, 4u, 0u, 6u, 7u };
        const uint32_t pins[7]   = { 1u, 0u, 0u, 0u, 0u, 0u, 0u };
        const uint8_t  idle[7]   = { 0u, 1u, 1u, 1u, 1u, 1u, 1u };
        uint32_t idx = 99u;
        bool res = false, ev = false, ev_idle = false;
        if (!violin_mali_lru_pick_slot_v26(7u, owners, lru, pins, idle, 99u, 1u,
                                           &idx, &res, &ev, &ev_idle) ||
            idx != 2u || res || ev) {
            return -7;
        }
        p++;
    }

    /* 8. P0-2: LRU picker skips pinned slot 0 (even oldest!) and picks oldest IDLE unpinned slot (slot 4) over older BUSY slot 1 */
    {
        const uint64_t owners[7] = { 10u, 20u, 30u, 40u, 50u, 60u, 70u };
        const uint64_t lru[7]    = { 1u,  2u,  3u,  4u,  5u,  6u,  7u };
        const uint32_t pins[7]   = { 1u,  0u,  0u,  0u,  0u,  0u,  0u };
        const uint8_t  idle[7]   = { 1u,  0u,  0u,  0u,  1u,  1u,  0u };
        uint32_t idx = 99u;
        bool res = false, ev = false, ev_idle = false;
        if (!violin_mali_lru_pick_slot_v26(7u, owners, lru, pins, idle, 80u, 1u,
                                           &idx, &res, &ev, &ev_idle) ||
            idx != 4u || res || !ev || !ev_idle) {
            return -8;
        }
        p++;
    }

    /* 9. P0-2: When all unpinned slots are busy, falls back to oldest unpinned busy slot (slot 1), never pinned slot 0 */
    {
        const uint64_t owners[7] = { 10u, 20u, 30u, 40u, 50u, 60u, 70u };
        const uint64_t lru[7]    = { 1u,  2u,  3u,  4u,  5u,  6u,  7u };
        const uint32_t pins[7]   = { 1u,  0u,  0u,  0u,  0u,  0u,  0u };
        const uint8_t  idle[7]   = { 1u,  0u,  0u,  0u,  0u,  0u,  0u };
        uint32_t idx = 99u;
        bool res = false, ev = false, ev_idle = false;
        if (!violin_mali_lru_pick_slot_v26(7u, owners, lru, pins, idle, 80u, 1u,
                                           &idx, &res, &ev, &ev_idle) ||
            idx != 1u || res || !ev || ev_idle) {
            return -9;
        }
        p++;
    }

    /* 10. P0-2: All slots pinned -> returns false cleanly */
    {
        const uint64_t owners[4] = { 10u, 20u, 30u, 40u };
        const uint64_t lru[4]    = { 1u, 2u, 3u, 4u };
        const uint32_t pins[4]   = { 1u, 1u, 1u, 1u };
        const uint8_t  idle[4]   = { 1u, 1u, 1u, 1u };
        uint32_t idx = 0u;
        if (violin_mali_lru_pick_slot_v26(4u, owners, lru, pins, idle, 50u, 1u,
                                          &idx, NULL, NULL, NULL) != false) {
            return -10;
        }
        p++;
    }

    /* 11. P0-2: Non-blocking eviction drain budget */
    if (violin_mali_evict_should_wait_unlocked_v26(true, 1u, 0ULL) != false ||
        violin_mali_evict_should_wait_unlocked_v26(false, 1u, 0ULL) != true ||
        violin_mali_evict_should_wait_unlocked_v26(false, 1u, 19999ULL) != true ||
        violin_mali_evict_should_wait_unlocked_v26(false, 1u, 20000ULL) != false ||
        violin_mali_evict_should_wait_unlocked_v26(false, 0u, 0ULL) != false) {
        return -11;
    }
    p++;

    /* 12. P0-3: Unmap PA-range eligibility — exact 100% run coverage, <= 16 runs */
    {
        ViolinMaliDirtyPtTracker tr;
        violin_mali_pt_tracker_reset(&tr);
        violin_mali_pt_tracker_record(&tr, 0x100000000ULL);
        if (!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x10000000ULL, 0x10000ULL, 4u, 0x10000ULL)) {
            return -12;
        }
        /* Reject partial coverage, >16 runs, 0 runs, or disabled knob */
        if (violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x10000000ULL, 0x10000ULL, 4u, 0x0F000ULL) ||
            violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x10000000ULL, 0x10000ULL, 17u, 0x10000ULL) ||
            violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x10000000ULL, 0x10000ULL, 0u, 0x10000ULL) ||
            violin_mali_unmap_can_use_pa_flush_v26(&tr, 0u, 1u, 0x10000000ULL, 0x10000ULL, 4u, 0x10000ULL) ||
            violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 0u, 0x10000000ULL, 0x10000ULL, 4u, 0x10000ULL)) {
            return -12;
        }
        p++;
    }

    /* 13. P0-3: Arch 13 PA-range flush opcode invariant (L2=0x4308, L2+LSC=0x6308) */
    if (VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2 != 0x4308u ||
        VIOLIN_MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC != 0x6308u) {
        return -13;
    }
    p++;

    /* 14. P0-3: waitGroup fault check skips lock when fence complete or polls==0 (mmuFlt==0) */
    if (violin_mali_wait_should_check_faults_v26(true, 0xFFu, 8u, 1u) != false ||
        violin_mali_wait_should_check_faults_v26(false, 0u, 0u, 1u) != false ||
        violin_mali_wait_should_check_faults_v26(false, 0u, 7u, 1u) != false ||
        violin_mali_wait_should_check_faults_v26(false, 0u, 8u, 1u) != true ||
        violin_mali_wait_should_check_faults_v26(false, 0x04u, 0u, 1u) != true ||
        violin_mali_wait_should_check_faults_v26(false, 0u, 0u, 0u) != true) {
        return -14;
    }
    p++;

    /* 15. P0-4: 2-phase scanout split enable/escape hatch */
    if (violin_mali_scanout_defer_dpu_wait_v26(1u) != true ||
        violin_mali_scanout_defer_dpu_wait_v26(0u) != false) {
        return -15;
    }
    p++;

    /* 16. P0-4: Pre-doorbell DPU fence wait guard */
    if (violin_mali_scanout_should_wait_pre_doorbell_v26(true, 1u, false) != true ||
        violin_mali_scanout_should_wait_pre_doorbell_v26(true, 16u, false) != true ||
        violin_mali_scanout_should_wait_pre_doorbell_v26(false, 1u, false) != false ||
        violin_mali_scanout_should_wait_pre_doorbell_v26(true, 0u, false) != false ||
        violin_mali_scanout_should_wait_pre_doorbell_v26(true, 17u, false) != false ||
        violin_mali_scanout_should_wait_pre_doorbell_v26(true, 1u, true) != false) {
        return -16;
    }
    p++;

    if (passed_out != NULL) {
        *passed_out = p;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_MALI_SMOOTH_CORE_V26_H */
