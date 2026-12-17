/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * P6MaliSeedSyncCore.h
 *
 * Freestanding pure-C11 policy & invariant core for XringMaliCsfOpt.cpp
 * read-only IOSurface alias tracking and multi-BO `seedSynced` deduplication.
 *
 * Root cause fixed:
 *   Previously `trackScanoutImport()` had `if (!gMaliScanoutLock || bo->isReadOnly) return;`,
 *   preventing backboardd's ~165-266 read-only imported app IOSurfaces from being
 *   registered in `gMaliScanoutImports`. When NativeMaliMetalV2 sent those aliases via
 *   selector 26 (`syncDirtyAliases`), they were never found -> `bo->seedSynced` stayed
 *   false (`ss=0`), forcing `syncAllHostImportedBos(true)` to clean all ~165-266 static
 *   IOSurfaces on every frame (~140 us/frame wasted).
 *
 *   Additionally, `syncDirtyAliases()` broke out of the scan loop after the first
 *   matching BO, leaving sibling BOs sharing the same page-aligned `host_alias_va_`
 *   (e.g. dual-plane '420f' or multiple texture views) with `seedSynced = false`.
 *
 * Safety invariants enforced:
 *   1. Read-only imported BOs ARE tracked for selector 26 (`syncDirtyAliases`) so every
 *      matching BO receives `seedSynced = true`, while shared physical pages for a given
 *      alias are cleaned at most once per call.
 *   2. Read-only BOs are strictly excluded from write/display-scanout consumers:
 *      `beginScanoutWrites`, `syncWrittenNonScanoutAliases`, and
 *      `xring_mali_scanout_read_begin`.
 *   3. `untrackScanoutImport` null-guards the list walk and clears node links.
 */
#ifndef VIOLIN_P6_MALI_SEED_SYNC_CORE_H
#define VIOLIN_P6_MALI_SEED_SYNC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    P6_MALI_SYNC_DO = 0,
    P6_MALI_SYNC_SKIP_DISPLAY = 1,
    P6_MALI_SYNC_SKIP_SEED = 2,
    P6_MALI_SYNC_SKIP_RO_POST = 3
} p6_mali_sync_action_t;

static inline bool
p6_mali_should_track_import(bool has_scanout_lock)
{
    return has_scanout_lock;
}

static inline bool
p6_mali_can_participate_in_write_or_scanout(bool is_read_only)
{
    return !is_read_only;
}

static inline bool
p6_mali_should_queue_dirty_clean(
    bool is_real_display_scanout,
    bool has_desc,
    uint64_t bytes,
    bool already_cleaned_this_alias,
    uint32_t found_count,
    uint32_t max_found)
{
    if (is_real_display_scanout || !has_desc || bytes == 0u) {
        return false;
    }
    if (already_cleaned_this_alias || found_count >= max_found) {
        return false;
    }
    return true;
}

static inline p6_mali_sync_action_t
p6_mali_classify_fallback_sync(
    bool has_desc,
    bool is_real_display_scanout,
    bool is_read_only,
    bool seed_synced,
    bool clean_only)
{
    if (!has_desc || is_real_display_scanout) {
        return P6_MALI_SYNC_SKIP_DISPLAY;
    }
    if (clean_only && seed_synced) {
        return P6_MALI_SYNC_SKIP_SEED;
    }
    if (clean_only || !is_read_only) {
        return P6_MALI_SYNC_DO;
    }
    return P6_MALI_SYNC_SKIP_RO_POST;
}

static inline int
p6_mali_seed_sync_run_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;

    /* 1. Tracking allowed when lock exists, rejected when lock is NULL */
    if (p6_mali_should_track_import(true) && !p6_mali_should_track_import(false)) {
        passed++;
    }
    /* 2. RO BO strictly blocked from write/scanout paths; RW BO allowed */
    if (!p6_mali_can_participate_in_write_or_scanout(true) &&
        p6_mali_can_participate_in_write_or_scanout(false)) {
        passed++;
    }
    /* 3. Dirty clean queues once per alias and skips duplicate physical clean on sibling BOs */
    if (p6_mali_should_queue_dirty_clean(false, true, 4096u, false, 0u, 64u) &&
        !p6_mali_should_queue_dirty_clean(false, true, 4096u, true, 1u, 64u) &&
        !p6_mali_should_queue_dirty_clean(true, true, 4096u, false, 0u, 64u) &&
        !p6_mali_should_queue_dirty_clean(false, true, 4096u, false, 64u, 64u)) {
        passed++;
    }
    /* 4. Pre-GPU clean_only skips seedSynced RO BO (activates ss > 0!) */
    if (p6_mali_classify_fallback_sync(true, false, true, true, true) == P6_MALI_SYNC_SKIP_SEED &&
        p6_mali_classify_fallback_sync(true, false, true, false, true) == P6_MALI_SYNC_DO) {
        passed++;
    }
    /* 5. Post-GPU (!clean_only) skips RO BO and syncs RW non-display BO */
    if (p6_mali_classify_fallback_sync(true, false, true, true, false) == P6_MALI_SYNC_SKIP_RO_POST &&
        p6_mali_classify_fallback_sync(true, false, false, true, false) == P6_MALI_SYNC_DO) {
        passed++;
    }
    /* 6. Real display scanout BO is always skipped by fallback sync */
    if (p6_mali_classify_fallback_sync(true, true, false, false, true) == P6_MALI_SYNC_SKIP_DISPLAY &&
        p6_mali_classify_fallback_sync(true, true, false, false, false) == P6_MALI_SYNC_SKIP_DISPLAY) {
        passed++;
    }

    if (passed_out != NULL) {
        *passed_out = passed;
    }
    return (passed == 6u) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_P6_MALI_SEED_SYNC_CORE_H */
