/*
 * Freestanding Pure C11 Implementation of XringMaliCsfKmdCore v2.
 * Zero libc / OS dependencies: unit-tested under Host ASan+UBSan and linked
 * directly into XringMaliCsf arm64e XNU driver.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#include "XringMaliCsfKmdCore.h"

static void kmd_zero_bytes(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) {
        p[i] = 0U;
    }
}

void xring_mali_kmd_client_init(
    xring_mali_kmd_client_t *cli,
    uint64_t va_min,
    uint64_t va_max)
{
    if (!cli) {
        return;
    }
    kmd_zero_bytes(cli, sizeof(*cli));
    cli->next_handle = 1ULL;
    cli->va_min = va_min;
    cli->va_max = va_max;
}

xring_mali_err_t xring_mali_kmd_bo_register(
    xring_mali_kmd_client_t *cli,
    uint64_t bytes,
    uint32_t flags,
    void *os_cookie,
    uint64_t *handle_out)
{
    if (!cli || !handle_out) {
        return XRING_MALI_ERR_INVAL;
    }
    *handle_out = 0ULL;
    if (bytes == 0ULL) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((bytes & (XRING_MALI_PAGE_SIZE - 1U)) != 0ULL) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (bytes > XRING_MALI_MAX_BO_BYTES) {
        return XRING_MALI_ERR_RANGE;
    }
    if ((flags & ~XRING_MALI_BO_FLAGS_MASK) != 0U) {
        return XRING_MALI_ERR_UNSUPPORTED_FLAGS;
    }

    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; i++) {
        if (!cli->bos[i].in_use) {
            uint64_t h = cli->next_handle++;
            if (h == 0ULL) {
                h = cli->next_handle++;
            }
            cli->bos[i].handle = h;
            cli->bos[i].bytes = bytes;
            cli->bos[i].flags = flags;
            cli->bos[i].token = i + 1U;
            cli->bos[i].cpu_map_leases = 0U;
            cli->bos[i].vm_map_count = 0U;
            cli->bos[i].os_cookie = os_cookie;
            cli->bos[i].in_use = 1U;
            cli->live_bos++;
            *handle_out = h;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_OOM;
}

xring_mali_kmd_bo_t *xring_mali_kmd_bo_find(
    xring_mali_kmd_client_t *cli,
    uint64_t handle)
{
    if (!cli || handle == 0ULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_BOS; i++) {
        if (cli->bos[i].in_use && cli->bos[i].handle == handle) {
            return &cli->bos[i];
        }
    }
    return NULL;
}

xring_mali_kmd_bo_t *xring_mali_kmd_bo_find_by_token(
    xring_mali_kmd_client_t *cli,
    uint32_t token)
{
    if (!cli || token == 0U || token > XRING_MALI_KMD_MAX_BOS) {
        return NULL;
    }
    xring_mali_kmd_bo_t *bo = &cli->bos[token - 1U];
    if (!bo->in_use || bo->token != token) {
        return NULL;
    }
    return bo;
}

xring_mali_err_t xring_mali_kmd_bo_cpu_map_acquire(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    uint32_t *token_out,
    uint64_t *bytes_out)
{
    if (!cli || !token_out || !bytes_out) {
        return XRING_MALI_ERR_INVAL;
    }
    *token_out = 0U;
    *bytes_out = 0ULL;
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(cli, handle);
    if (!bo) {
        return XRING_MALI_ERR_NOT_MAPPED;
    }
    if (bo->cpu_map_leases == UINT32_MAX) {
        return XRING_MALI_ERR_RANGE;
    }
    bo->cpu_map_leases++;
    *token_out = bo->token;
    *bytes_out = bo->bytes;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_kmd_bo_cpu_map_release(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    uint32_t token)
{
    if (!cli || handle == 0ULL || token == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(cli, handle);
    if (!bo || bo->token != token || bo->cpu_map_leases == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    bo->cpu_map_leases--;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_kmd_bo_unregister(
    xring_mali_kmd_client_t *cli,
    uint64_t handle,
    int force,
    void **os_cookie_out)
{
    if (!cli || handle == 0ULL) {
        return XRING_MALI_ERR_INVAL;
    }
    if (os_cookie_out) {
        *os_cookie_out = NULL;
    }
    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(cli, handle);
    if (!bo) {
        return XRING_MALI_ERR_NOT_MAPPED;
    }
    if (!force && (bo->cpu_map_leases > 0U || bo->vm_map_count > 0U)) {
        return XRING_MALI_ERR_INVAL;
    }
    if (os_cookie_out) {
        *os_cookie_out = bo->os_cookie;
    }
    kmd_zero_bytes(bo, sizeof(*bo));
    if (cli->live_bos > 0U) {
        cli->live_bos--;
    }
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_kmd_vma_add_ex(
    xring_mali_kmd_client_t *cli,
    uint64_t bo_handle,
    uint64_t gpu_va,
    uint64_t size,
    uint64_t bo_offset,
    uint32_t flags)
{
    if (!cli || size == 0ULL) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((flags & ~XRING_MALI_VM_FLAGS_MASK) != 0U) {
        return XRING_MALI_ERR_UNSUPPORTED_FLAGS;
    }
    if ((flags & XRING_MALI_VM_FLAG_READ) == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((gpu_va & (XRING_MALI_PAGE_SIZE - 1U)) != 0ULL ||
        (size & (XRING_MALI_PAGE_SIZE - 1U)) != 0ULL ||
        (bo_offset & (XRING_MALI_PAGE_SIZE - 1U)) != 0ULL) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (gpu_va < cli->va_min || gpu_va >= cli->va_max || size > (cli->va_max - gpu_va)) {
        return XRING_MALI_ERR_RANGE;
    }

    xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(cli, bo_handle);
    if (!bo) {
        return XRING_MALI_ERR_NOT_MAPPED;
    }
    if (bo_offset > bo->bytes || size > (bo->bytes - bo_offset)) {
        return XRING_MALI_ERR_RANGE;
    }

    uint64_t end = gpu_va + size;
    int free_slot = -1;
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_VMAS; i++) {
        if (!cli->vmas[i].in_use) {
            if (free_slot < 0) {
                free_slot = (int)i;
            }
            continue;
        }
        uint64_t v_start = cli->vmas[i].gpu_va;
        uint64_t v_end = v_start + cli->vmas[i].size;
        if (gpu_va < v_end && v_start < end) {
            return XRING_MALI_ERR_RANGE;
        }
    }
    if (free_slot < 0) {
        return XRING_MALI_ERR_OOM;
    }

    xring_mali_kmd_vma_t *vma = &cli->vmas[free_slot];
    vma->gpu_va = gpu_va;
    vma->size = size;
    vma->bo_handle = bo_handle;
    vma->bo_offset = bo_offset;
    vma->flags = flags;
    vma->in_use = 1U;
    cli->live_vmas++;
    bo->vm_map_count++;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_kmd_vma_add(
    xring_mali_kmd_client_t *cli,
    uint64_t bo_handle,
    uint64_t gpu_va,
    uint64_t size,
    uint32_t flags)
{
    return xring_mali_kmd_vma_add_ex(cli, bo_handle, gpu_va, size, 0ULL, flags);
}

xring_mali_err_t xring_mali_kmd_vma_remove(
    xring_mali_kmd_client_t *cli,
    uint64_t gpu_va,
    uint64_t size,
    uint64_t *bo_handle_out)
{
    if (!cli || size == 0ULL) {
        return XRING_MALI_ERR_INVAL;
    }
    if (bo_handle_out) {
        *bo_handle_out = 0ULL;
    }
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_VMAS; i++) {
        if (cli->vmas[i].in_use && cli->vmas[i].gpu_va == gpu_va) {
            if (cli->vmas[i].size != size) {
                return XRING_MALI_ERR_INVAL;
            }
            uint64_t h = cli->vmas[i].bo_handle;
            xring_mali_kmd_bo_t *bo = xring_mali_kmd_bo_find(cli, h);
            if (bo && bo->vm_map_count > 0U) {
                bo->vm_map_count--;
            }
            if (bo_handle_out) {
                *bo_handle_out = h;
            }
            kmd_zero_bytes(&cli->vmas[i], sizeof(cli->vmas[i]));
            if (cli->live_vmas > 0U) {
                cli->live_vmas--;
            }
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_NOT_MAPPED;
}

const xring_mali_kmd_vma_t *xring_mali_kmd_vma_find(
    const xring_mali_kmd_client_t *cli,
    uint64_t gpu_va)
{
    if (!cli) {
        return NULL;
    }
    for (uint32_t i = 0; i < XRING_MALI_KMD_MAX_VMAS; i++) {
        if (cli->vmas[i].in_use &&
            gpu_va >= cli->vmas[i].gpu_va &&
            gpu_va < cli->vmas[i].gpu_va + cli->vmas[i].size) {
            return &cli->vmas[i];
        }
    }
    return NULL;
}

/* ---- Global Hardware Resource Allocator ---- */
void xring_mali_hw_alloc_init(xring_mali_hw_alloc_t *alloc) {
    if (!alloc) {
        return;
    }
    alloc->as_used_mask = 1U;  /* bit 0 (AS0) reserved for MCU */
    alloc->csg_used_mask = 0U;
    alloc->db_used_mask = 1U;  /* bit 0 (Doorbell 0) reserved for MCU GLB */
}

xring_mali_err_t xring_mali_hw_alloc_as(xring_mali_hw_alloc_t *alloc, uint32_t *as_out) {
    if (!alloc || !as_out) {
        return XRING_MALI_ERR_INVAL;
    }
    for (uint32_t n = XRING_MALI_HW_USER_AS_FIRST; n <= XRING_MALI_HW_USER_AS_LAST; n++) {
        uint32_t bit = 1U << n;
        if ((alloc->as_used_mask & bit) == 0U) {
            alloc->as_used_mask |= bit;
            *as_out = n;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_OOM;
}

xring_mali_err_t xring_mali_hw_free_as(xring_mali_hw_alloc_t *alloc, uint32_t as_nr) {
    if (!alloc) {
        return XRING_MALI_ERR_INVAL;
    }
    if (as_nr < XRING_MALI_HW_USER_AS_FIRST || as_nr > XRING_MALI_HW_USER_AS_LAST) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t bit = 1U << as_nr;
    if ((alloc->as_used_mask & bit) == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    alloc->as_used_mask &= ~bit;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_hw_alloc_csg(xring_mali_hw_alloc_t *alloc, uint32_t *csg_out) {
    if (!alloc || !csg_out) {
        return XRING_MALI_ERR_INVAL;
    }
    for (uint32_t n = 0U; n < XRING_MALI_HW_CSG_COUNT; n++) {
        uint32_t bit = 1U << n;
        if ((alloc->csg_used_mask & bit) == 0U) {
            alloc->csg_used_mask |= bit;
            *csg_out = n;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_OOM;
}

xring_mali_err_t xring_mali_hw_free_csg(xring_mali_hw_alloc_t *alloc, uint32_t csg_slot) {
    if (!alloc) {
        return XRING_MALI_ERR_INVAL;
    }
    if (csg_slot >= XRING_MALI_HW_CSG_COUNT) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t bit = 1U << csg_slot;
    if ((alloc->csg_used_mask & bit) == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    alloc->csg_used_mask &= ~bit;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_hw_alloc_db(xring_mali_hw_alloc_t *alloc, uint32_t *db_out) {
    if (!alloc || !db_out) {
        return XRING_MALI_ERR_INVAL;
    }
    for (uint32_t n = XRING_MALI_HW_USER_DB_FIRST; n <= XRING_MALI_HW_USER_DB_LAST; n++) {
        uint32_t bit = 1U << n;
        if ((alloc->db_used_mask & bit) == 0U) {
            alloc->db_used_mask |= bit;
            *db_out = n;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_OOM;
}

xring_mali_err_t xring_mali_hw_free_db(xring_mali_hw_alloc_t *alloc, uint32_t db_nr) {
    if (!alloc) {
        return XRING_MALI_ERR_INVAL;
    }
    if (db_nr < XRING_MALI_HW_USER_DB_FIRST || db_nr > XRING_MALI_HW_USER_DB_LAST) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t bit = 1U << db_nr;
    if ((alloc->db_used_mask & bit) == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    alloc->db_used_mask &= ~bit;
    return XRING_MALI_OK;
}

/* ---- LRU Hardware Slot Multiplexer ---- */
xring_mali_err_t xring_mali_lru_init(
    xring_mali_lru_pool_t *pool,
    uint32_t first_hw_id,
    uint32_t slot_count)
{
    if (!pool || slot_count == 0U || slot_count > XRING_MALI_LRU_MAX_SLOTS) {
        return XRING_MALI_ERR_INVAL;
    }
    kmd_zero_bytes(pool, sizeof(*pool));
    pool->first_hw_id = first_hw_id;
    pool->slot_count = slot_count;
    pool->clock_seq = 1ULL;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lru_acquire(
    xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    uint32_t *hw_id_out,
    int *was_resident_out,
    uint64_t *evicted_owner_out)
{
    if (!pool || owner_id == 0ULL || !hw_id_out) {
        return XRING_MALI_ERR_INVAL;
    }
    if (was_resident_out) {
        *was_resident_out = 0;
    }
    if (evicted_owner_out) {
        *evicted_owner_out = 0ULL;
    }

    int free_idx = -1;
    int lru_idx = -1;
    uint64_t lru_seq = UINT64_MAX;

    for (uint32_t i = 0; i < pool->slot_count; i++) {
        if (pool->owner_id[i] == owner_id) {
            pool->last_used[i] = pool->clock_seq++;
            *hw_id_out = pool->first_hw_id + i;
            if (was_resident_out) {
                *was_resident_out = 1;
            }
            return XRING_MALI_OK;
        }
        if (pool->owner_id[i] == 0ULL) {
            if (free_idx < 0) {
                free_idx = (int)i;
            }
        } else if (pool->pin_count[i] == 0U && pool->last_used[i] < lru_seq) {
            lru_seq = pool->last_used[i];
            lru_idx = (int)i;
        }
    }

    if (free_idx >= 0) {
        pool->owner_id[free_idx] = owner_id;
        pool->last_used[free_idx] = pool->clock_seq++;
        pool->pin_count[free_idx] = 0U;
        *hw_id_out = pool->first_hw_id + (uint32_t)free_idx;
        return XRING_MALI_OK;
    }
    if (lru_idx >= 0) {
        if (evicted_owner_out) {
            *evicted_owner_out = pool->owner_id[lru_idx];
        }
        pool->owner_id[lru_idx] = owner_id;
        pool->last_used[lru_idx] = pool->clock_seq++;
        pool->pin_count[lru_idx] = 0U;
        *hw_id_out = pool->first_hw_id + (uint32_t)lru_idx;
        return XRING_MALI_OK;
    }
    return XRING_MALI_ERR_OOM;
}

xring_mali_err_t xring_mali_lru_find(
    const xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    uint32_t *hw_id_out)
{
    if (!pool || owner_id == 0ULL || !hw_id_out) {
        return XRING_MALI_ERR_INVAL;
    }
    for (uint32_t i = 0; i < pool->slot_count; i++) {
        if (pool->owner_id[i] == owner_id) {
            *hw_id_out = pool->first_hw_id + i;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_NOT_MAPPED;
}

xring_mali_err_t xring_mali_lru_pin(xring_mali_lru_pool_t *pool, uint32_t hw_id) {
    if (!pool || hw_id < pool->first_hw_id || hw_id >= pool->first_hw_id + pool->slot_count) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t idx = hw_id - pool->first_hw_id;
    if (pool->owner_id[idx] == 0ULL || pool->pin_count[idx] == UINT32_MAX) {
        return XRING_MALI_ERR_INVAL;
    }
    pool->pin_count[idx]++;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lru_unpin(xring_mali_lru_pool_t *pool, uint32_t hw_id) {
    if (!pool || hw_id < pool->first_hw_id || hw_id >= pool->first_hw_id + pool->slot_count) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t idx = hw_id - pool->first_hw_id;
    if (pool->owner_id[idx] == 0ULL || pool->pin_count[idx] == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    pool->pin_count[idx]--;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lru_release(
    xring_mali_lru_pool_t *pool,
    uint64_t owner_id,
    int force,
    uint32_t *hw_id_out)
{
    if (!pool || owner_id == 0ULL) {
        return XRING_MALI_ERR_INVAL;
    }
    for (uint32_t i = 0; i < pool->slot_count; i++) {
        if (pool->owner_id[i] == owner_id) {
            if (!force && pool->pin_count[i] > 0U) {
                return XRING_MALI_ERR_INVAL;
            }
            if (hw_id_out) {
                *hw_id_out = pool->first_hw_id + i;
            }
            pool->owner_id[i] = 0ULL;
            pool->last_used[i] = 0ULL;
            pool->pin_count[i] = 0U;
            return XRING_MALI_OK;
        }
    }
    return XRING_MALI_ERR_NOT_MAPPED;
}

uint64_t xring_mali_align_wc_size(uint64_t bytes) {
    if (bytes == 0ULL || bytes > XRING_MALI_MAX_BO_BYTES) {
        return 0ULL;
    }
    const uint64_t mask = XRING_MALI_HOST_WC_PAGE_SIZE - 1ULL;
    if (bytes > UINT64_MAX - mask) {
        return 0ULL;
    }
    uint64_t aligned = (bytes + mask) & ~mask;
    if (aligned > XRING_MALI_MAX_BO_BYTES) {
        return 0ULL;
    }
    return aligned;
}
