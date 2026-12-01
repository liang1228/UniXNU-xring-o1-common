/*
 * Freestanding Pure C11 Implementation of XringMaliCsfCore.
 * Zero libc dependencies: builds cleanly for Host TDD, bare-metal ARM64 probes,
 * and XNU arm64e kernel drivers.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#include "XringMaliCsfCore.h"
#include "XringMaliCsfRegs.h"

static void zero_bytes(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) {
        p[i] = 0U;
    }
}

static uint32_t read_le32(const uint8_t *p, size_t off) {
    return ((uint32_t)p[off + 0U]) |
           ((uint32_t)p[off + 1U] << 8U) |
           ((uint32_t)p[off + 2U] << 16U) |
           ((uint32_t)p[off + 3U] << 24U);
}

static uint8_t resolve_fw_memattr(uint32_t flags, int coherency_none) {
    uint32_t cm = flags & MALI_CSF_FLAG_CACHE_MODE_MASK;
    if (coherency_none) {
        /* Matches avalon_r49p1 convert_mem_flags() on COHERENCY_NONE SoCs */
        if (cm == MALI_CSF_FLAG_CACHE_CACHED_COH || cm == MALI_CSF_FLAG_CACHE_UNCACHED_COH) {
            cm = MALI_CSF_FLAG_CACHE_NONE;
        }
    }
    switch (cm) {
        case MALI_CSF_FLAG_CACHE_CACHED:
            return MALI_MEMATTR_IDX_IMPL_DEF;
        case MALI_CSF_FLAG_CACHE_UNCACHED_COH:
        case MALI_CSF_FLAG_CACHE_CACHED_COH:
            return MALI_MEMATTR_IDX_SHARED;
        case MALI_CSF_FLAG_CACHE_NONE:
        default:
            return MALI_MEMATTR_IDX_NON_CACHEABLE;
    }
}

xring_mali_err_t xring_mali_fw_parse(
    const uint8_t *fw_bytes,
    size_t fw_size,
    int coherency_none,
    xring_mali_fw_info_t *out_info)
{
    if (!fw_bytes || !out_info) {
        return XRING_MALI_ERR_INVAL;
    }
    if (fw_size < MALI_CSF_FW_HDR_MIN_SIZE) {
        return XRING_MALI_ERR_TRUNCATED;
    }

    zero_bytes(out_info, sizeof(*out_info));
    out_info->shared_section_idx = -1;

    uint32_t magic = read_le32(fw_bytes, 0x00U);
    if (magic != MALI_CSF_FW_MAGIC) {
        return XRING_MALI_ERR_BAD_MAGIC;
    }

    uint8_t ver_minor = fw_bytes[0x04U];
    uint8_t ver_major = fw_bytes[0x05U];
    if (ver_major != MALI_CSF_FW_VER_MAJOR || ver_minor != MALI_CSF_FW_VER_MINOR) {
        return XRING_MALI_ERR_BAD_VERSION;
    }

    uint32_t version_hash = read_le32(fw_bytes, 0x08U);
    uint32_t header_end = read_le32(fw_bytes, 0x10U);
    if (header_end < MALI_CSF_FW_HDR_MIN_SIZE || (size_t)header_end > fw_size) {
        return XRING_MALI_ERR_TRUNCATED;
    }

    out_info->ver_major = ver_major;
    out_info->ver_minor = ver_minor;
    out_info->version_hash = version_hash;
    out_info->header_end = header_end;

    size_t off = MALI_CSF_FW_HDR_MIN_SIZE;
    while (off < (size_t)header_end) {
        if (off + 4U > (size_t)header_end) {
            return XRING_MALI_ERR_TRUNCATED;
        }
        uint32_t hdr_word = read_le32(fw_bytes, off);
        uint32_t etype = hdr_word & 0xFFU;
        uint32_t esize = (hdr_word >> 8U) & 0xFFU;
        if (esize < 4U || off + (size_t)esize > (size_t)header_end) {
            return XRING_MALI_ERR_TRUNCATED;
        }

        if (etype == MALI_CSF_ENTRY_INTERFACE) {
            if (esize < 24U) {
                return XRING_MALI_ERR_TRUNCATED;
            }
            if (out_info->section_count >= XRING_MALI_FW_MAX_SECTIONS) {
                return XRING_MALI_ERR_OOM;
            }

            uint32_t flags = read_le32(fw_bytes, off + 4U);
            uint32_t va_start = read_le32(fw_bytes, off + 8U);
            uint32_t va_end = read_le32(fw_bytes, off + 12U);
            uint32_t data_start = read_le32(fw_bytes, off + 16U);
            uint32_t data_end = read_le32(fw_bytes, off + 20U);

            if ((flags & ~MALI_CSF_SUPPORTED_FLAGS) != 0U) {
                return XRING_MALI_ERR_UNSUPPORTED_FLAGS;
            }
            if (va_end < va_start || data_end < data_start) {
                return XRING_MALI_ERR_INVAL;
            }
            if ((size_t)data_end > fw_size) {
                return XRING_MALI_ERR_TRUNCATED;
            }
            if ((va_start & (XRING_MALI_PAGE_SIZE - 1U)) != 0U ||
                (va_end & (XRING_MALI_PAGE_SIZE - 1U)) != 0U) {
                return XRING_MALI_ERR_UNALIGNED;
            }
            if ((data_end - data_start) > (va_end - va_start)) {
                return XRING_MALI_ERR_RANGE;
            }

            xring_mali_fw_section_t *sec = &out_info->sections[out_info->section_count];
            sec->flags = flags;
            sec->va_start = va_start;
            sec->va_end = va_end;
            sec->data_start = data_start;
            sec->data_end = data_end;
            sec->num_pages = (va_end - va_start) >> XRING_MALI_PAGE_SHIFT;
            sec->memattr_idx = resolve_fw_memattr(flags, coherency_none);
            sec->is_read = (flags & MALI_CSF_FLAG_READ) ? 1U : 0U;
            sec->is_write = (flags & MALI_CSF_FLAG_WRITE) ? 1U : 0U;
            sec->is_exec = (flags & MALI_CSF_FLAG_EXECUTE) ? 1U : 0U;
            sec->is_protected = (flags & MALI_CSF_FLAG_PROTECTED) ? 1U : 0U;
            sec->is_shared = (flags & MALI_CSF_FLAG_SHARED) ? 1U : 0U;
            sec->is_zero = (flags & MALI_CSF_FLAG_ZERO) ? 1U : 0U;

            if (sec->is_shared) {
                out_info->shared_section_idx = (int32_t)out_info->section_count;
            }
            if (!sec->is_protected) {
                out_info->mapped_pages_non_prot += sec->num_pages;
            }
            out_info->section_count++;
        } else if (etype == MALI_CSF_ENTRY_BUILD_INFO && esize >= 12U) {
            uint32_t b_off = read_le32(fw_bytes, off + 4U);
            uint32_t b_sz = read_le32(fw_bytes, off + 8U);
            if ((size_t)b_off + (size_t)b_sz <= fw_size) {
                out_info->build_info_offset = b_off;
                out_info->build_info_size = b_sz;
            }
        }

        off += (size_t)esize;
    }

    if (out_info->shared_section_idx < 0) {
        return XRING_MALI_ERR_NO_SHARED_IFACE;
    }
    return XRING_MALI_OK;
}

/* ---- 48-bit AArch64 4K LPAE MMU Table Builder ---- */
#define LPAE_ENTRY_TYPE_MASK    3ULL
#define LPAE_ENTRY_PTE          3ULL
#define LPAE_ENTRY_ATE_L3       3ULL
#define LPAE_ENTRY_AF           (1ULL << 10)
#define LPAE_ENTRY_SH_INNER     (3ULL << 8)
#define LPAE_ENTRY_AP_RW        (1ULL << 6)
#define LPAE_ENTRY_AP_RO        (3ULL << 6)
#define LPAE_ENTRY_NX           (1ULL << 54)
#define LPAE_PA_MASK            0x000000FFFFFFF000ULL /* 40-bit PA, 4K aligned */

static uint64_t *lpae_table_from_pa(const xring_mali_lpae_ctx_t *ctx, uint64_t pa) {
    if (ctx->ops) {
        return (uint64_t *)ctx->ops->pa_to_cpu(ctx->ops_cookie, pa);
    }
    if (pa < ctx->pool_phys_base ||
        pa >= ctx->pool_phys_base + (uint64_t)ctx->used_tables * XRING_MALI_PAGE_SIZE) {
        return NULL;
    }
    uint64_t delta = pa - ctx->pool_phys_base;
    return (uint64_t *)(ctx->pool_cpu_base + delta);
}

static void lpae_flush_table(const xring_mali_lpae_ctx_t *ctx, uint64_t *tbl) {
    if (ctx->ops && ctx->ops->flush_page && tbl) {
        ctx->ops->flush_page(ctx->ops_cookie, (uint8_t *)tbl);
    }
}

static xring_mali_err_t lpae_alloc_table(
    xring_mali_lpae_ctx_t *ctx,
    uint64_t *pa_out,
    uint64_t **cpu_out)
{
    if (ctx->used_tables >= ctx->max_tables) {
        return XRING_MALI_ERR_OOM;
    }
    if (ctx->ops) {
        uint64_t pa = 0ULL;
        uint8_t *cpu = NULL;
        xring_mali_err_t err = ctx->ops->alloc_page(ctx->ops_cookie, &pa, &cpu);
        if (err != XRING_MALI_OK) {
            return err;
        }
        if (!cpu || (pa & (XRING_MALI_PAGE_SIZE - 1U)) != 0ULL || pa >= (1ULL << 40)) {
            return XRING_MALI_ERR_RANGE;
        }
        zero_bytes(cpu, XRING_MALI_PAGE_SIZE);
        lpae_flush_table(ctx, (uint64_t *)cpu);
        ctx->used_tables++;
        *pa_out = pa;
        *cpu_out = (uint64_t *)cpu;
        return XRING_MALI_OK;
    }
    uint64_t offset = (uint64_t)ctx->used_tables * (uint64_t)XRING_MALI_PAGE_SIZE;
    uint8_t *cpu = ctx->pool_cpu_base + offset;
    zero_bytes(cpu, XRING_MALI_PAGE_SIZE);
    ctx->used_tables++;
    *pa_out = ctx->pool_phys_base + offset;
    *cpu_out = (uint64_t *)cpu;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lpae_init(
    xring_mali_lpae_ctx_t *ctx,
    uint8_t *pool_cpu_base,
    uint64_t pool_phys_base,
    uint32_t max_tables)
{
    if (!ctx || !pool_cpu_base || max_tables == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((((uintptr_t)pool_cpu_base) & (XRING_MALI_PAGE_SIZE - 1U)) != 0U ||
        (pool_phys_base & (XRING_MALI_PAGE_SIZE - 1U)) != 0U) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (pool_phys_base + (uint64_t)max_tables * XRING_MALI_PAGE_SIZE > (1ULL << 40)) {
        return XRING_MALI_ERR_RANGE;
    }

    zero_bytes(ctx, sizeof(*ctx));
    ctx->pool_cpu_base = pool_cpu_base;
    ctx->pool_phys_base = pool_phys_base;
    ctx->max_tables = max_tables;
    ctx->used_tables = 0U;

    uint64_t pgd_pa = 0;
    uint64_t *pgd_cpu = NULL;
    xring_mali_err_t err = lpae_alloc_table(ctx, &pgd_pa, &pgd_cpu);
    if (err == XRING_MALI_OK) {
        ctx->pgd_pa = pgd_pa;
        ctx->pgd_cpu = (uint8_t *)pgd_cpu;
    }
    return err;
}

xring_mali_err_t xring_mali_lpae_init_dynamic(
    xring_mali_lpae_ctx_t *ctx,
    const xring_mali_lpae_ops_t *ops,
    void *ops_cookie,
    uint32_t max_tables)
{
    if (!ctx || !ops || !ops->alloc_page || !ops->pa_to_cpu || max_tables == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    zero_bytes(ctx, sizeof(*ctx));
    ctx->ops = ops;
    ctx->ops_cookie = ops_cookie;
    ctx->max_tables = max_tables;
    ctx->used_tables = 0U;

    uint64_t pgd_pa = 0;
    uint64_t *pgd_cpu = NULL;
    xring_mali_err_t err = lpae_alloc_table(ctx, &pgd_pa, &pgd_cpu);
    if (err == XRING_MALI_OK) {
        ctx->pgd_pa = pgd_pa;
        ctx->pgd_cpu = (uint8_t *)pgd_cpu;
    }
    return err;
}

uint64_t xring_mali_lpae_pgd_pa(const xring_mali_lpae_ctx_t *ctx) {
    return ctx ? ctx->pgd_pa : 0ULL;
}

xring_mali_err_t xring_mali_lpae_map_page(
    xring_mali_lpae_ctx_t *ctx,
    uint64_t va,
    uint64_t pa,
    xring_mali_map_attr_t attr)
{
    if (!ctx || !ctx->pgd_cpu || ctx->used_tables == 0U || attr.memattr_idx > 7U) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((va & (XRING_MALI_PAGE_SIZE - 1U)) != 0U ||
        (pa & (XRING_MALI_PAGE_SIZE - 1U)) != 0U) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (va >= (1ULL << 48) || pa >= (1ULL << 40)) {
        return XRING_MALI_ERR_RANGE;
    }

    static const uint32_t shifts[4] = { 39U, 30U, 21U, 12U };
    uint64_t *tbl = (uint64_t *)ctx->pgd_cpu;

    for (uint32_t lvl = 0U; lvl < 3U; lvl++) {
        uint32_t idx = (uint32_t)((va >> shifts[lvl]) & 0x1FFULL);
        uint64_t ent = tbl[idx];
        if ((ent & LPAE_ENTRY_TYPE_MASK) == 0ULL) {
            uint64_t child_pa = 0;
            uint64_t *child_cpu = NULL;
            xring_mali_err_t err = lpae_alloc_table(ctx, &child_pa, &child_cpu);
            if (err != XRING_MALI_OK) {
                return err;
            }
            tbl[idx] = (child_pa & LPAE_PA_MASK) | LPAE_ENTRY_AF | LPAE_ENTRY_PTE;
            lpae_flush_table(ctx, tbl);
            tbl = child_cpu;
        } else {
            uint64_t child_pa = ent & LPAE_PA_MASK;
            tbl = lpae_table_from_pa(ctx, child_pa);
            if (!tbl) {
                return XRING_MALI_ERR_RANGE;
            }
        }
    }

    uint32_t l3_idx = (uint32_t)((va >> shifts[3]) & 0x1FFULL);
    uint64_t pte = (pa & LPAE_PA_MASK) |
                   ((uint64_t)(attr.memattr_idx & 7U) << 2U) |
                   LPAE_ENTRY_AF |
                   LPAE_ENTRY_ATE_L3;
    if (attr.write) {
        pte |= LPAE_ENTRY_AP_RW;
    } else if (attr.read) {
        pte |= LPAE_ENTRY_AP_RO;
    }
    if (attr.share_inner) {
        pte |= LPAE_ENTRY_SH_INNER;
    }
    if (!attr.exec) {
        pte |= LPAE_ENTRY_NX;
    }
    tbl[l3_idx] = pte;
    lpae_flush_table(ctx, tbl);
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lpae_unmap_page(
    xring_mali_lpae_ctx_t *ctx,
    uint64_t va)
{
    if (!ctx || !ctx->pgd_cpu || ctx->used_tables == 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((va & (XRING_MALI_PAGE_SIZE - 1U)) != 0U) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (va >= (1ULL << 48)) {
        return XRING_MALI_ERR_RANGE;
    }

    static const uint32_t shifts[4] = { 39U, 30U, 21U, 12U };
    uint64_t *tbl = (uint64_t *)ctx->pgd_cpu;

    for (uint32_t lvl = 0U; lvl < 3U; lvl++) {
        uint32_t idx = (uint32_t)((va >> shifts[lvl]) & 0x1FFULL);
        uint64_t ent = tbl[idx];
        if ((ent & LPAE_ENTRY_TYPE_MASK) != LPAE_ENTRY_PTE) {
            return XRING_MALI_ERR_NOT_MAPPED;
        }
        uint64_t child_pa = ent & LPAE_PA_MASK;
        tbl = lpae_table_from_pa(ctx, child_pa);
        if (!tbl) {
            return XRING_MALI_ERR_RANGE;
        }
    }

    uint32_t l3_idx = (uint32_t)((va >> shifts[3]) & 0x1FFULL);
    if ((tbl[l3_idx] & LPAE_ENTRY_TYPE_MASK) != LPAE_ENTRY_ATE_L3) {
        return XRING_MALI_ERR_NOT_MAPPED;
    }
    tbl[l3_idx] = 0ULL;
    lpae_flush_table(ctx, tbl);
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_lpae_translate(
    const xring_mali_lpae_ctx_t *ctx,
    uint64_t va,
    uint64_t *pa_out,
    uint64_t *pte_out)
{
    if (!ctx || !ctx->pgd_cpu || ctx->used_tables == 0U || !pa_out) {
        return XRING_MALI_ERR_INVAL;
    }
    if (va >= (1ULL << 48)) {
        return XRING_MALI_ERR_RANGE;
    }

    static const uint32_t shifts[4] = { 39U, 30U, 21U, 12U };
    const uint64_t *tbl = (const uint64_t *)ctx->pgd_cpu;

    for (uint32_t lvl = 0U; lvl < 3U; lvl++) {
        uint32_t idx = (uint32_t)((va >> shifts[lvl]) & 0x1FFULL);
        uint64_t ent = tbl[idx];
        if ((ent & LPAE_ENTRY_TYPE_MASK) != LPAE_ENTRY_PTE) {
            return XRING_MALI_ERR_NOT_MAPPED;
        }
        uint64_t child_pa = ent & LPAE_PA_MASK;
        tbl = lpae_table_from_pa(ctx, child_pa);
        if (!tbl) {
            return XRING_MALI_ERR_RANGE;
        }
    }

    uint32_t l3_idx = (uint32_t)((va >> shifts[3]) & 0x1FFULL);
    uint64_t leaf = tbl[l3_idx];
    if ((leaf & LPAE_ENTRY_TYPE_MASK) != LPAE_ENTRY_ATE_L3) {
        return XRING_MALI_ERR_NOT_MAPPED;
    }
    *pa_out = (leaf & LPAE_PA_MASK) | (va & (XRING_MALI_PAGE_SIZE - 1U));
    if (pte_out) {
        *pte_out = leaf;
    }
    return XRING_MALI_OK;
}

/* ---- CSF Global Shared Interface Helpers ---- */
xring_mali_err_t xring_mali_glb_parse_header(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    xring_mali_glb_info_t *out_glb)
{
    if (!shared_mem || !out_glb || shared_size < 0x100U) {
        return XRING_MALI_ERR_INVAL;
    }
    zero_bytes(out_glb, sizeof(*out_glb));

    uint32_t ver = read_le32(shared_mem, MALI_GLB_VERSION);
    if (ver == 0U) {
        return XRING_MALI_ERR_BAD_VERSION;
    }

    uint32_t in_va = read_le32(shared_mem, MALI_GLB_INPUT_VA);
    uint32_t out_va = read_le32(shared_mem, MALI_GLB_OUTPUT_VA);
    if (in_va < shared_va_start || out_va < shared_va_start) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t in_off = in_va - shared_va_start;
    uint32_t out_off = out_va - shared_va_start;
    if (in_off + 64U > shared_size || out_off + 64U > shared_size) {
        return XRING_MALI_ERR_RANGE;
    }

    out_glb->version = ver;
    out_glb->ver_major = (uint8_t)((ver >> 24U) & 0xFFU);
    out_glb->ver_minor = (uint8_t)((ver >> 16U) & 0xFFU);
    out_glb->ver_patch = (uint16_t)(ver & 0xFFFFU);
    out_glb->features = read_le32(shared_mem, MALI_GLB_FEATURES);
    out_glb->input_va = in_va;
    out_glb->output_va = out_va;
    out_glb->input_offset = in_off;
    out_glb->output_offset = out_off;
    out_glb->group_num = read_le32(shared_mem, MALI_GLB_GROUP_NUM);
    out_glb->group_stride = read_le32(shared_mem, MALI_GLB_GROUP_STRIDE);
    out_glb->prfcnt_size = read_le32(shared_mem, MALI_GLB_PRFCNT_SIZE);
    out_glb->instr_features = read_le32(shared_mem, MALI_GLB_INSTR_FEATURES);
    return XRING_MALI_OK;
}

uint32_t xring_mali_glb_toggle_req(uint32_t cur_req, uint32_t cur_ack, uint32_t mask) {
    return (cur_req & ~mask) | ((~cur_ack) & mask);
}

int xring_mali_glb_is_acked(uint32_t req, uint32_t ack, uint32_t mask) {
    return ((req & mask) == (ack & mask)) ? 1 : 0;
}

/* ---- CSG & CS Shared Interface Capability Parsers ---- */
xring_mali_err_t xring_mali_csg_parse_info(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    const xring_mali_glb_info_t *glb,
    uint32_t csg_idx,
    xring_mali_csg_info_t *out_csg)
{
    if (!shared_mem || !glb || !out_csg) {
        return XRING_MALI_ERR_INVAL;
    }
    if (csg_idx >= glb->group_num || glb->group_stride < 0x40U) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t off = MALI_GROUP_CONTROL_0 + csg_idx * glb->group_stride;
    if (off + glb->group_stride > shared_size) {
        return XRING_MALI_ERR_RANGE;
    }

    zero_bytes(out_csg, sizeof(*out_csg));
    uint32_t in_va = read_le32(shared_mem, off + MALI_GROUP_INPUT_VA);
    uint32_t out_va = read_le32(shared_mem, off + MALI_GROUP_OUTPUT_VA);
    if (in_va < shared_va_start || out_va < shared_va_start) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t in_off = in_va - shared_va_start;
    uint32_t out_off = out_va - shared_va_start;
    if (in_off + 0x60U > shared_size || out_off + 0x40U > shared_size) {
        return XRING_MALI_ERR_RANGE;
    }

    out_csg->features = read_le32(shared_mem, off + MALI_GROUP_FEATURES);
    out_csg->input_va = in_va;
    out_csg->output_va = out_va;
    out_csg->input_offset = in_off;
    out_csg->output_offset = out_off;
    out_csg->suspend_size = read_le32(shared_mem, off + MALI_GROUP_SUSPEND_SIZE);
    out_csg->protm_suspend_size = read_le32(shared_mem, off + MALI_GROUP_PROTM_SUSPEND_SIZE);
    out_csg->stream_num = read_le32(shared_mem, off + MALI_GROUP_STREAM_NUM);
    out_csg->stream_stride = read_le32(shared_mem, off + MALI_GROUP_STREAM_STRIDE);
    out_csg->group_ctrl_offset = off;
    return XRING_MALI_OK;
}

xring_mali_err_t xring_mali_cs_parse_info(
    const uint8_t *shared_mem,
    uint32_t shared_va_start,
    uint32_t shared_size,
    const xring_mali_csg_info_t *csg,
    uint32_t cs_idx,
    xring_mali_cs_info_t *out_cs)
{
    if (!shared_mem || !csg || !out_cs) {
        return XRING_MALI_ERR_INVAL;
    }
    if (cs_idx >= csg->stream_num || csg->stream_stride < 12U) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t off = csg->group_ctrl_offset + MALI_STREAM_CONTROL_0 + cs_idx * csg->stream_stride;
    if (off + 12U > shared_size) {
        return XRING_MALI_ERR_RANGE;
    }

    zero_bytes(out_cs, sizeof(*out_cs));
    uint32_t in_va = read_le32(shared_mem, off + MALI_STREAM_INPUT_VA);
    uint32_t out_va = read_le32(shared_mem, off + MALI_STREAM_OUTPUT_VA);
    if (in_va < shared_va_start || out_va < shared_va_start) {
        return XRING_MALI_ERR_RANGE;
    }
    uint32_t in_off = in_va - shared_va_start;
    uint32_t out_off = out_va - shared_va_start;
    if (in_off + 0x60U > shared_size || out_off + 0xA0U > shared_size) {
        return XRING_MALI_ERR_RANGE;
    }

    out_cs->features = read_le32(shared_mem, off + MALI_STREAM_FEATURES);
    out_cs->input_va = in_va;
    out_cs->output_va = out_va;
    out_cs->input_offset = in_off;
    out_cs->output_offset = out_off;
    return XRING_MALI_OK;
}

/* ---- Mali Arch v13 64-bit CSF Instruction Encoders (Mesa v13.xml) ---- */
uint64_t xring_mali_cs_nop(void) {
    return ((uint64_t)MALI_CS_OP_NOP << 56U);
}

uint64_t xring_mali_cs_move48(uint8_t dst_reg, uint64_t imm48) {
    return ((uint64_t)MALI_CS_OP_MOVE48 << 56U) |
           ((uint64_t)dst_reg << 48U) |
           (imm48 & 0x0000FFFFFFFFFFFFULL);
}

uint64_t xring_mali_cs_move32(uint8_t dst_reg, uint32_t imm32) {
    return ((uint64_t)MALI_CS_OP_MOVE32 << 56U) |
           ((uint64_t)dst_reg << 48U) |
           (uint64_t)imm32;
}

uint64_t xring_mali_cs_store_multiple(uint8_t base_reg, uint8_t addr_reg, uint16_t mask, int16_t offset) {
    return ((uint64_t)MALI_CS_OP_STORE_MULTIPLE << 56U) |
           ((uint64_t)base_reg << 48U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)mask << 16U) |
           (uint64_t)(uint16_t)offset;
}

uint64_t xring_mali_cs_wait(uint16_t wait_mask) {
    return ((uint64_t)MALI_CS_OP_WAIT << 56U) |
           ((uint64_t)wait_mask << 16U);
}

uint64_t xring_mali_cs_call(uint8_t addr_reg, uint8_t len_reg) {
    return ((uint64_t)MALI_CS_OP_CALL << 56U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)len_reg << 32U);
}

uint64_t xring_mali_cs_flush_cache2(
    uint8_t l2_mode, uint8_t lsc_mode, uint8_t other_mode,
    uint16_t wait_mask, uint8_t flush_id_reg, uint8_t signal_slot)
{
    return ((uint64_t)MALI_CS_OP_FLUSH_CACHE2 << 56U) |
           ((uint64_t)(signal_slot & 0xFU) << 48U) |
           ((uint64_t)flush_id_reg << 40U) |
           ((uint64_t)wait_mask << 16U) |
           ((uint64_t)(other_mode & 0xFU) << 8U) |
           ((uint64_t)(lsc_mode & 0xFU) << 4U) |
           ((uint64_t)(l2_mode & 0xFU));
}

uint64_t xring_mali_cs_sync_set32(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot)
{
    return ((uint64_t)MALI_CS_OP_SYNC_SET32 << 56U) |
           ((uint64_t)(signal_slot & 0xFU) << 48U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)data_reg << 32U) |
           ((uint64_t)wait_mask << 16U) |
           ((uint64_t)(scope & 3U) << 1U);
}

uint64_t xring_mali_cs_sync_add32(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot)
{
    return ((uint64_t)MALI_CS_OP_SYNC_ADD32 << 56U) |
           ((uint64_t)(signal_slot & 0xFU) << 48U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)data_reg << 32U) |
           ((uint64_t)wait_mask << 16U) |
           ((uint64_t)(scope & 3U) << 1U);
}

uint64_t xring_mali_cs_sync_set64(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot)
{
    return ((uint64_t)MALI_CS_OP_SYNC_SET64 << 56U) |
           ((uint64_t)(signal_slot & 0xFU) << 48U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)data_reg << 32U) |
           ((uint64_t)wait_mask << 16U) |
           ((uint64_t)(scope & 3U) << 1U);
}

uint64_t xring_mali_cs_sync_add64(
    uint8_t data_reg, uint8_t addr_reg, uint8_t scope, uint16_t wait_mask, uint8_t signal_slot)
{
    return ((uint64_t)MALI_CS_OP_SYNC_ADD64 << 56U) |
           ((uint64_t)(signal_slot & 0xFU) << 48U) |
           ((uint64_t)addr_reg << 40U) |
           ((uint64_t)data_reg << 32U) |
           ((uint64_t)wait_mask << 16U) |
           ((uint64_t)(scope & 3U) << 1U);
}

xring_mali_err_t xring_mali_cs_encode_submit_packet(
    uint64_t out_pkt[XRING_MALI_SUBMIT_PKT_QWORDS],
    uint32_t cs_reg_count,
    uint64_t stream_addr,
    uint32_t stream_size,
    uint32_t latest_flush,
    uint64_t fence_gpu_va,
    uint64_t next_fence)
{
    if (!out_pkt) {
        return XRING_MALI_ERR_INVAL;
    }
    if (cs_reg_count < 8U || cs_reg_count > 256U || (cs_reg_count & 3U) != 0U) {
        return XRING_MALI_ERR_INVAL;
    }
    if ((stream_size & 7U) != 0U) {
        return XRING_MALI_ERR_UNALIGNED;
    }
    if (stream_size != 0U && (stream_addr == 0ULL || (stream_addr & 7ULL) != 0ULL || stream_addr >= (1ULL << 48))) {
        return XRING_MALI_ERR_INVAL;
    }
    /* Mali CSF SYNC_SET64 targets a 16-byte sync64 object and raises CS_INVALID_INSTRUCTION (0x49)
     * if fence_gpu_va is not 16-byte aligned. */
    if (fence_gpu_va == 0ULL || (fence_gpu_va & 15ULL) != 0ULL || fence_gpu_va >= (1ULL << 48)) {
        return XRING_MALI_ERR_INVAL;
    }
    if (next_fence >= (1ULL << 48)) {
        return XRING_MALI_ERR_RANGE;
    }

    const uint8_t k0 = (uint8_t)(cs_reg_count - 4U); /* 64-bit pair k0:k1 */
    const uint8_t k2 = (uint8_t)(cs_reg_count - 2U); /* 64-bit pair k2:k3 */

    /* 1. Pre-call cache invalidation/clean guarded by latest_flush */
    out_pkt[0] = xring_mali_cs_move32(k2, latest_flush);
    out_pkt[1] = xring_mali_cs_flush_cache2(
        MALI_CS_FLUSH_MODE_CLEAN_AND_INV,
        MALI_CS_FLUSH_MODE_CLEAN_AND_INV,
        MALI_CS_FLUSH_MODE_INVALIDATE,
        0U, k2, 0U);
    out_pkt[2] = xring_mali_cs_wait(0xFFFFU);

    /* 2. Indirect CALL into userspace PanVK command stream (or NOPs for fence-only barrier) */
    if (stream_size > 0U) {
        out_pkt[3] = xring_mali_cs_move48(k0, stream_addr);
        out_pkt[4] = xring_mali_cs_move32(k2, stream_size);
        out_pkt[5] = xring_mali_cs_call(k0, k2);
    } else {
        out_pkt[3] = xring_mali_cs_nop();
        out_pkt[4] = xring_mali_cs_nop();
        out_pkt[5] = xring_mali_cs_nop();
    }

    /* 3. Drain all scoreboard slots and flush GPU L2/LSC to DRAM for COHERENCY_NONE CPU visibility */
    out_pkt[6] = xring_mali_cs_move32(k2, 0U);
    out_pkt[7] = xring_mali_cs_flush_cache2(
        MALI_CS_FLUSH_MODE_CLEAN_AND_INV,
        MALI_CS_FLUSH_MODE_CLEAN_AND_INV,
        MALI_CS_FLUSH_MODE_INVALIDATE,
        0xFFFFU, k2, 0U);
    out_pkt[8] = xring_mali_cs_wait(0xFFFFU);

    /* 4. Signal 64-bit monotonic fence in shared WC fence page */
    out_pkt[9]  = xring_mali_cs_move48(k0, fence_gpu_va);
    out_pkt[10] = xring_mali_cs_move48(k2, next_fence);
    out_pkt[11] = xring_mali_cs_sync_set64(k2, k0, MALI_CS_SYNC_SCOPE_SYSTEM, 0xFFFFU, 0U);
    out_pkt[12] = xring_mali_cs_wait(0xFFFFU);

    /* 5. Pad to exact 128-byte (16-qword) ring slot boundary */
    out_pkt[13] = xring_mali_cs_nop();
    out_pkt[14] = xring_mali_cs_nop();
    out_pkt[15] = xring_mali_cs_nop();
    return XRING_MALI_OK;
}

uint64_t xring_mali_tiler_encode_chunk_ptr(uint64_t next_chunk_va, uint32_t chunk_size) {
    if (next_chunk_va == 0ULL) {
        return 0ULL;
    }
    if ((next_chunk_va & 0xFFFULL) != 0ULL || (chunk_size & 0xFFFU) != 0ULL) {
        return 0ULL;
    }
    uint64_t enc_size = ((uint64_t)(chunk_size >> 12U)) & 0xFFFULL;
    uint64_t enc_addr = next_chunk_va & ~0xFFFULL;
    return enc_addr | enc_size;
}

/* ---- Krake v13 & XRING O1 Platform Helpers ---- */
uint32_t xring_mali_calc_memrepair_mask(uint64_t shader_mask) {
    uint32_t count = 0U;
    uint32_t mask = 0U;
    for (uint32_t i = 0U; i < 64U; i++) {
        if ((shader_mask & (1ULL << i)) != 0ULL) {
            if (count < 32U) {
                mask |= (1U << count);
            }
            count++;
        }
    }
    return mask;
}

uint32_t xring_mali_amba_enable_rmw(uint32_t cur_val, uint32_t coherency_protocol) {
    return (cur_val & ~MALI_AMBA_ENABLE_COHERENCY_MASK) |
           (coherency_protocol & MALI_AMBA_ENABLE_COHERENCY_MASK);
}

uint32_t xring_mali_csg_ep_req_lo(
    uint8_t compute_max, uint8_t fragment_max, uint8_t tiler_max, uint8_t priority)
{
    return ((uint32_t)compute_max) |
           ((uint32_t)fragment_max << 8U) |
           ((uint32_t)(tiler_max & 0xFU) << 16U) |
           ((uint32_t)(priority & 0xFU) << 28U);
}

uint32_t xring_mali_mmu_irq_page_faults(uint32_t rawstat) {
    return rawstat & MALI_MMU_IRQ_PAGE_FAULT_MASK;
}
