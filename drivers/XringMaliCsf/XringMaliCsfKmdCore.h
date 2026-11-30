/*
 * Freestanding Pure C11 KMD Core State Manager for XringMaliCsf v2:
 *   - Per-client BO handle & CPU-map lease table (up to 2048 BOs)
 *   - Per-client 48-bit GPU VA range (VMA) overlap, bo_offset & aperture tracker (up to 4096 VMAs)
 *   - Global Mali CSF hardware resource allocator (AS1..AS7, CSG0..CSG7, Doorbells 1..7)
 *   - LRU Hardware Slot Multiplexer for multiplexing >7 concurrent iPadOS Metal clients
 *     onto 7 hardware AS slots (AS1..AS7) and 8 hardware CSG slots (CSG0..CSG7)
 *
 * Zero OS dependencies: unit-tested on host under ASan+UBSan and compiled
 * directly into XringMaliCsf arm64e XNU driver.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef XRING_MALI_CSF_KMD_CORE_H
#define XRING_MALI_CSF_KMD_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "XringMaliCsfCore.h"
#include "XringMaliCsfABI.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_MALI_KMD_MAX_BOS          2048U
#define XRING_MALI_KMD_MAX_VMAS         4096U
#define XRING_MALI_HOST_WC_PAGE_SIZE    16384ULL /* Safe for both 4 KiB & 16 KiB iPadOS XNU PAGE_SIZE */
#define XRING_MALI_HW_USER_AS_FIRST     1U
#define XRING_MALI_HW_USER_AS_LAST      7U
#define XRING_MALI_HW_CSG_COUNT         8U
#define XRING_MALI_HW_USER_DB_FIRST     1U
#define XRING_MALI_HW_USER_DB_LAST      7U
#define XRING_MALI_LRU_MAX_SLOTS        8U

typedef struct {
    uint64_t handle;
    uint64_t bytes;
    uint32_t flags;
    uint32_t token;          /* 1..XRING_MALI_KMD_MAX_BOS */
    uint32_t cpu_map_leases;
    uint32_t vm_map_count;
    void    *os_cookie;
    uint8_t  in_use;
} xring_mali_kmd_bo_t;

typedef struct {
    uint64_t gpu_va;
    uint64_t size;
    uint64_t bo_handle;
    uint64_t bo_offset;
    uint32_t flags;
    uint8_t  in_use;
} xring_mali_kmd_vma_t;

typedef struct {
    uint64_t next_handle;
    uint32_t live_bos;
    uint32_t live_vmas;
    uint64_t va_min;
    uint64_t va_max;
    xring_mali_kmd_bo_t  bos[XRING_MALI_KMD_MAX_BOS];
    xring_mali_kmd_vma_t vmas[XRING_MALI_KMD_MAX_VMAS];
} xring_mali_kmd_client_t;

typedef struct {
    uint32_t as_used_mask;   /* bits 1..7 represent AS1..AS7; bit 0 reserved for MCU */
    uint32_t csg_used_mask;  /* bits 0..7 represent CSG0..CSG7 */
    uint32_t db_used_mask;   /* bits 1..7 represent Doorbells 1..7; bit 0 reserved for MCU */
} xring_mali_hw_alloc_t;

/* Pure C11 LRU hardware slot multiplexer (first_hw_id..first_hw_id+slot_count-1) */
typedef struct {
    uint32_t first_hw_id;
    uint32_t slot_count;
    uint64_t clock_seq;
    uint64_t owner_id[XRING_MALI_LRU_MAX_SLOTS];
    uint64_t last_used[XRING_MALI_LRU_MAX_SLOTS];
    uint32_t pin_count[XRING_MALI_LRU_MAX_SLOTS];
} xring_mali_lru_pool_t;

/* ---- Per-Client BO & VMA State Manager ---- */
void xring_mali_kmd_client_init(
    xring_mali_kmd_client_t *cli,
    uint64_t va_min,
    uint64_t va_max);

xring_mali_err_t xring_mali_kmd_bo_register(
    xring_mali_kmd_client_t *cli,
    uint64_t bytes,
    uint32_t flags,
    void *os_cookie,
    uint64_t *handle_out);

xring_mali_kmd_bo_t *xring_mali_kmd_bo_find(
    xring_mali_kmd_client_t *cli,
    uint64_t handle);

xring_mali_kmd_bo_t *xring_mali_kmd_bo_find_by_token(
    xring_mali_kmd_client_t *cli,
    uint32_t token);

xring_mali_err_t xring_mali_kmd_bo_cpu_map_acquire(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    uint32_t *token_out,
    uint64_t *bytes_out);

xring_mali_err_t xring_mali_kmd_bo_cpu_map_release(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    uint32_t token);

/* Unregisters BO; fails with XRING_MALI_ERR_INVAL if cpu_map_leases > 0 or vm_map_count > 0 unless force != 0. */
xring_mali_err_t xring_mali_kmd_bo_unregister(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    int force,
    void **os_cookie_out);

xring_mali_err_t xring_mali_kmd_vma_add_ex(
    xring_mali_kmd_client_t *cli,
    uint64_t bo_handle,
    uint64_t gpu_va,
    uint64_t size,
    uint64_t bo_offset,
    uint32_t flags);

xring_mali_err_t xring_mali_kmd_vma_add(
    xring_mali_kmd_client_t *cli,
    uint64_t bo_handle,
    uint64_t gpu_va,
    uint64_t size,
    uint32_t flags);

xring_mali_err_t xring_mali_kmd_vma_remove(
    xring_mali_kmd_client_t *cli,
    uint64_t gpu_va,
    uint64_t size,
    uint64_t *bo_handle_out);

const xring_mali_kmd_vma_t *xring_mali_kmd_vma_find(
    const xring_mali_kmd_client_t *cli,
    uint64_t gpu_va);

/* ---- Global Hardware Resource Allocator ---- */
void xring_mali_hw_alloc_init(xring_mali_hw_alloc_t *alloc);

xring_mali_err_t xring_mali_hw_alloc_as(xring_mali_hw_alloc_t *alloc, uint32_t *as_out);
xring_mali_err_t xring_mali_hw_free_as(xring_mali_hw_alloc_t *alloc, uint32_t as_nr);

xring_mali_err_t xring_mali_hw_alloc_csg(xring_mali_hw_alloc_t *alloc, uint32_t *csg_out);
xring_mali_err_t xring_mali_hw_free_csg(xring_mali_hw_alloc_t *alloc, uint32_t csg_slot);

xring_mali_err_t xring_mali_hw_alloc_db(xring_mali_hw_alloc_t *alloc, uint32_t *db_out);
xring_mali_err_t xring_mali_hw_free_db(xring_mali_hw_alloc_t *alloc, uint32_t db_nr);

/* ---- LRU Hardware Slot Multiplexer ---- */
xring_mali_err_t xring_mali_lru_init(
    xring_mali_lru_pool_t *pool,
    uint32_t first_hw_id,
    uint32_t slot_count);

/*
 * Acquire a hardware slot for owner_id (!= 0).
 * - If owner_id already holds a slot: refreshes LRU clock, returns it, *was_resident_out=1, *evicted_owner_out=0.
 * - Else if a free slot exists: claims it, *was_resident_out=0, *evicted_owner_out=0.
 * - Else picks least-recently-used unpinned slot (pin_count == 0): evicts it, sets *evicted_owner_out.
 * - If all slots are pinned: returns XRING_MALI_ERR_OOM.
 */
xring_mali_err_t xring_mali_lru_acquire(
    xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    uint32_t *hw_id_out,
    int *was_resident_out,
    uint64_t *evicted_owner_out);

xring_mali_err_t xring_mali_lru_find(
    const xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    uint32_t *hw_id_out);

xring_mali_err_t xring_mali_lru_pin(xring_mali_lru_pool_t *pool, uint32_t hw_id);
xring_mali_err_t xring_mali_lru_unpin(xring_mali_lru_pool_t *pool, uint32_t hw_id);

/* Release a slot held by owner_id (fails with ERR_INVAL if pinned unless force != 0). */
xring_mali_err_t xring_mali_lru_release(
    xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    int force,
    uint32_t *hw_id_out);

/* Round a non-zero BO size up to 16 KiB WC page granularity; returns 0 on invalid/overflow/exceeding max BO. */
uint64_t xring_mali_align_wc_size(uint64_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_CSF_KMD_CORE_H */
