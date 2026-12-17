/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinShInnerCore.h — Freestanding C11/C++17 specification & invariant core
 * for the XRING O1 (`violin`, RELEASE_ARM64_BCM2837) atomic 4-.o SH_INNER_MEMORY
 * override stacked on Plan E WOMA + vcodec-v2.6 pmap_wc_fix.
 *
 * Clean-room, zero external/kernel header dependencies (only <stdint.h> & <stdbool.h>).
 */
#ifndef VIOLIN_SH_INNER_CORE_H
#define VIOLIN_SH_INNER_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. ARMv8/v9 Stage-1 Shareability & MAIR Constants (proc_reg.h contract)
 * ============================================================================ */
#define VIOLIN_SH_NONE                  0x0ULL
#define VIOLIN_SH_DEVICE                0x2ULL  /* MUST remain 0x2 (never mutated) */
#define VIOLIN_SH_OUTER_STOCK           0x2ULL
#define VIOLIN_SH_INNER_MEMORY          0x3ULL
#define VIOLIN_SH_OUTER_PATCHED         0x3ULL  /* SH_OUTER_MEMORY -> 0x3 (Inner Shareable) */

#define VIOLIN_ARM_PTE_TYPE_VALID       0x0000000000000003ULL
#define VIOLIN_ARM_TTE_TYPE_BLOCK       0x0000000000000000ULL
#define VIOLIN_ARM_TTE_VALID            0x0000000000000001ULL
#define VIOLIN_ARM_PTE_AF               0x0000000000000400ULL
#define VIOLIN_ARM_TTE_BLOCK_AF         0x0000000000000400ULL
#define VIOLIN_ARM_PTE_PNX              (1ULL << 53)
#define VIOLIN_ARM_PTE_NX               (1ULL << 54)

#define VIOLIN_ARM_PTE_SH_SHIFT         8U
#define VIOLIN_ARM_PTE_SH_MASK          (0x3ULL << VIOLIN_ARM_PTE_SH_SHIFT)
#define VIOLIN_ARM_PTE_SH(x)            (((uint64_t)(x) & 0x3ULL) << VIOLIN_ARM_PTE_SH_SHIFT)
#define VIOLIN_ARM_TTE_BLOCK_SH(x)      VIOLIN_ARM_PTE_SH(x)

#define VIOLIN_ARM_PTE_ATTRINDX_SHIFT   2U
#define VIOLIN_ARM_PTE_ATTRINDX_MASK    (0x7ULL << VIOLIN_ARM_PTE_ATTRINDX_SHIFT)
#define VIOLIN_ARM_PTE_ATTRINDX(x)      (((uint64_t)(x) & 0x7ULL) << VIOLIN_ARM_PTE_ATTRINDX_SHIFT)

/* XNU non-XS MAIR indices (BCM2837: HAS_FEAT_XS == 0) */
#define VIOLIN_CACHE_ATTRINDX_WRITEBACK                 0x0U  /* MAIR 0xFF: Normal IWBWA/OWBWA */
#define VIOLIN_CACHE_ATTRINDX_WRITECOMB                 0x1U  /* MAIR 0x44: Normal INC/ONC */
#define VIOLIN_CACHE_ATTRINDX_WRITETHRU                 0x2U  /* MAIR 0xBB: Normal IWT/OWT */
#define VIOLIN_CACHE_ATTRINDX_DISABLE                   0x3U  /* MAIR 0x00: Device-nGnRnE */
#define VIOLIN_CACHE_ATTRINDX_RESERVED                  0x4U  /* MAIR 0xFF (reserved) */
#define VIOLIN_CACHE_ATTRINDX_INNERWRITEBACK            VIOLIN_CACHE_ATTRINDX_WRITEBACK  /* XNU non-XS alias */
#define VIOLIN_CACHE_ATTRINDX_POSTED                    0x5U  /* MAIR 0x04: Device-nGnRE */
#define VIOLIN_CACHE_ATTRINDX_POSTED_REORDERED          0x6U  /* MAIR 0x08: Device-nGRE */
#define VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED 0x7U  /* MAIR 0x0C: Device-GRE */
#define VIOLIN_CACHE_ATTRINDX_DEFAULT                   VIOLIN_CACHE_ATTRINDX_WRITEBACK
/* Stage-9D VIOLIN_STAGE9D_RT_WC: RT uses Normal Non-Cacheable (allows unaligned NEON) */
#define VIOLIN_CACHE_ATTRINDX_RT                        VIOLIN_CACHE_ATTRINDX_WRITECOMB

#define VIOLIN_MAIR_DISABLE                     0x00U
#define VIOLIN_MAIR_POSTED                      0x04U
#define VIOLIN_MAIR_POSTED_REORDERED            0x08U
#define VIOLIN_MAIR_POSTED_COMBINED_REORDERED   0x0CU
#define VIOLIN_MAIR_WRITECOMB                   0x44U
#define VIOLIN_MAIR_WRITETHRU                   0xBBU
#define VIOLIN_MAIR_WRITEBACK                   0xFFU

/* ============================================================================
 * 2. ARMv8/v9 TCR_EL1 Bitfields & RELEASE_ARM64_BCM2837 Exact Encodings
 * ============================================================================ */
#define VIOLIN_TCR_T0SZ_SHIFT           0U
#define VIOLIN_TCR_IRGN0_WBWA           (1ULL << 8)
#define VIOLIN_TCR_ORGN0_WBWA           (1ULL << 10)
#define VIOLIN_TCR_SH0_SHIFT            12U
#define VIOLIN_TCR_SH0_MASK             (3ULL << VIOLIN_TCR_SH0_SHIFT)
#define VIOLIN_TCR_SH0_NONE             (0ULL << VIOLIN_TCR_SH0_SHIFT)
#define VIOLIN_TCR_SH0_OUTER            (2ULL << VIOLIN_TCR_SH0_SHIFT)
#define VIOLIN_TCR_SH0_INNER            (3ULL << VIOLIN_TCR_SH0_SHIFT)
#define VIOLIN_TCR_TG0_4KB              (0ULL << 14)
#define VIOLIN_TCR_TG0_16KB             (2ULL << 14)

#define VIOLIN_TCR_T1SZ_SHIFT           16U
#define VIOLIN_TCR_IRGN1_WBWA           (1ULL << 24)
#define VIOLIN_TCR_ORGN1_WBWA           (1ULL << 26)
#define VIOLIN_TCR_SH1_SHIFT            28U
#define VIOLIN_TCR_SH1_MASK             (3ULL << VIOLIN_TCR_SH1_SHIFT)
#define VIOLIN_TCR_SH1_NONE             (0ULL << VIOLIN_TCR_SH1_SHIFT)
#define VIOLIN_TCR_SH1_OUTER            (2ULL << VIOLIN_TCR_SH1_SHIFT)
#define VIOLIN_TCR_SH1_INNER            (3ULL << VIOLIN_TCR_SH1_SHIFT)
#define VIOLIN_TCR_TG1_4KB              (2ULL << 30)

#define VIOLIN_TCR_IPS_40BITS           (2ULL << 32)
#define VIOLIN_TCR_TBI0                 (1ULL << 37)
#define VIOLIN_TCR_TBID0                (1ULL << 51)

/* BCM2837 violin 47-bit TTBR0 (T0SZ=17) + 38-bit TTBR1 (T1SZ=26), 4 KiB granule */
#define VIOLIN_BCM2837_T0SZ_BOOT        17ULL
#define VIOLIN_BCM2837_T1SZ_BOOT        26ULL

#define VIOLIN_BCM2837_TCR_EL1_COMMON \
    (VIOLIN_TCR_IPS_40BITS | VIOLIN_TCR_ORGN0_WBWA | VIOLIN_TCR_IRGN0_WBWA | \
     (VIOLIN_BCM2837_T0SZ_BOOT << VIOLIN_TCR_T0SZ_SHIFT) | \
     VIOLIN_TCR_ORGN1_WBWA | VIOLIN_TCR_IRGN1_WBWA | VIOLIN_TCR_TG1_4KB | \
     (VIOLIN_BCM2837_T1SZ_BOOT << VIOLIN_TCR_T1SZ_SHIFT) | \
     VIOLIN_TCR_TG0_4KB | VIOLIN_TCR_TBI0 | VIOLIN_TCR_TBID0)

#define VIOLIN_BCM2837_TCR_EL1_BOOT_OUTER \
    (VIOLIN_BCM2837_TCR_EL1_COMMON | VIOLIN_TCR_SH0_OUTER | VIOLIN_TCR_SH1_OUTER)
#define VIOLIN_BCM2837_TCR_EL1_BOOT_INNER \
    (VIOLIN_BCM2837_TCR_EL1_COMMON | VIOLIN_TCR_SH0_INNER | VIOLIN_TCR_SH1_INNER)

/* Exact expected 64-bit values verified against Plan E start.o disassembly */
#define VIOLIN_BCM2837_TCR_BOOT_OUTER_HEX   0x00080022a51a2511ULL
#define VIOLIN_BCM2837_TCR_BOOT_INNER_HEX   0x00080022b51a3511ULL
#define VIOLIN_BCM2837_TCR_SH_DELTA_HEX     0x0000000010001000ULL

/* Exact boot L2 block & L3 page lower templates (BCM2837: __ARM_KERNEL_PROTECT__ == 0) */
#define VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_OUTER \
    (VIOLIN_ARM_TTE_TYPE_BLOCK | VIOLIN_ARM_TTE_VALID | \
     VIOLIN_ARM_TTE_BLOCK_SH(VIOLIN_SH_OUTER_STOCK) | \
     VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITEBACK) | VIOLIN_ARM_TTE_BLOCK_AF)
#define VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_INNER \
    (VIOLIN_ARM_TTE_TYPE_BLOCK | VIOLIN_ARM_TTE_VALID | \
     VIOLIN_ARM_TTE_BLOCK_SH(VIOLIN_SH_INNER_MEMORY) | \
     VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITEBACK) | VIOLIN_ARM_TTE_BLOCK_AF)

#define VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER \
    (VIOLIN_ARM_PTE_TYPE_VALID | VIOLIN_ARM_PTE_SH(VIOLIN_SH_OUTER_STOCK) | \
     VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITEBACK) | VIOLIN_ARM_PTE_AF)
#define VIOLIN_ARM_PTE_NORMAL_LOWER_INNER \
    (VIOLIN_ARM_PTE_TYPE_VALID | VIOLIN_ARM_PTE_SH(VIOLIN_SH_INNER_MEMORY) | \
     VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITEBACK) | VIOLIN_ARM_PTE_AF)

/* ============================================================================
 * 3. XNU VM_WIMG_* Encodings (exact osfmk/arm/memory_types.h values) & DMA Model
 * ============================================================================ */
#define VIOLIN_VM_WIMG_MASK                       0xFFU
#define VIOLIN_VM_WIMG_COPYBACK                   0x02U
#define VIOLIN_VM_WIMG_DEFAULT                    VIOLIN_VM_WIMG_COPYBACK
#define VIOLIN_VM_WIMG_WCOMB                      0x06U
#define VIOLIN_VM_WIMG_IO                         0x07U
#define VIOLIN_VM_WIMG_WTHRU                      0x0BU
#define VIOLIN_VM_WIMG_INNERWBACK                 0x12U
#define VIOLIN_VM_WIMG_RT                         0x17U  /* BCM2837: !HAS_UCNORMAL_MEM -> VM_WIMG_IO | VM_MEM_RT */
#define VIOLIN_VM_WIMG_POSTED_COMBINED_REORDERED  0x26U
#define VIOLIN_VM_WIMG_POSTED                     0x27U
#define VIOLIN_VM_WIMG_POSTED_REORDERED           0x2EU

typedef enum {
    VIOLIN_DMA_CACHE_OP_NONE = 0,
    VIOLIN_DMA_CACHE_OP_CLEAN_POC = 1,  /* CleanPoC_DcacheRegion_Force_nopreempt_nohid (RT) */
    VIOLIN_DMA_CACHE_OP_FLUSH_POC = 2   /* FlushPoC_DcacheRegion: dc civac + dsb sy (WCOMB/IO) */
} violin_dma_cache_op_t;

static inline uint8_t
violin_mair_byte_for_attrindx(uint32_t attrindx)
{
    switch (attrindx & 0x7U) {
    case VIOLIN_CACHE_ATTRINDX_WRITEBACK:                 return VIOLIN_MAIR_WRITEBACK;
    case VIOLIN_CACHE_ATTRINDX_WRITECOMB:                 return VIOLIN_MAIR_WRITECOMB;
    case VIOLIN_CACHE_ATTRINDX_WRITETHRU:                 return VIOLIN_MAIR_WRITETHRU;
    case VIOLIN_CACHE_ATTRINDX_DISABLE:                   return VIOLIN_MAIR_DISABLE;
    case VIOLIN_CACHE_ATTRINDX_RESERVED:                  return VIOLIN_MAIR_WRITEBACK;
    case VIOLIN_CACHE_ATTRINDX_POSTED:                    return VIOLIN_MAIR_POSTED;
    case VIOLIN_CACHE_ATTRINDX_POSTED_REORDERED:          return VIOLIN_MAIR_POSTED_REORDERED;
    case VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED: return VIOLIN_MAIR_POSTED_COMBINED_REORDERED;
    default:                                              return VIOLIN_MAIR_WRITEBACK;
    }
}

/*
 * ARMv8/v9 ARM (DDI 0487, B2.7.2 / D8.5.3):
 * All Device memory (MAIR[7:4] == 0x0) and all Normal Inner Non-Cacheable,
 * Outer Non-Cacheable memory (MAIR == 0x44) are architecturally Outer Shareable
 * regardless of the Stage-1 descriptor SH[9:8] field.
 */
static inline bool
violin_mair_is_arch_outer_shareable(uint8_t mair_byte)
{
    if ((mair_byte & 0xF0U) == 0x00U) {
        return true;  /* Device-nGnRnE / nGnRE / nGRE / GRE */
    }
    if (mair_byte == VIOLIN_MAIR_WRITECOMB) {
        return true;  /* Normal Inner Non-Cacheable, Outer Non-Cacheable */
    }
    return false;
}

static inline uint64_t
violin_wimg_to_pte(uint32_t wimg, bool is_dram_or_valid, uint64_t sh_outer_val)
{
    uint64_t pte = 0ULL;
    switch (wimg & VIOLIN_VM_WIMG_MASK) {
    case VIOLIN_VM_WIMG_IO:
        pte = is_dram_or_valid
            ? VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED)
            : VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_DISABLE);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_RT:
        pte = is_dram_or_valid
            ? VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_RT)
            : VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_POSTED:
        pte = is_dram_or_valid
            ? VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED)
            : VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_POSTED_REORDERED:
        pte = is_dram_or_valid
            ? VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED)
            : VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_REORDERED);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_POSTED_COMBINED_REORDERED:
        pte = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_WCOMB:
        pte = is_dram_or_valid
            ? VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITECOMB)
            : VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED);
        pte |= VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX;
        break;
    case VIOLIN_VM_WIMG_WTHRU:
        pte = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITETHRU) |
              VIOLIN_ARM_PTE_SH(sh_outer_val);
        break;
    case VIOLIN_VM_WIMG_COPYBACK:
        pte = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITEBACK) |
              VIOLIN_ARM_PTE_SH(sh_outer_val);
        break;
    case VIOLIN_VM_WIMG_INNERWBACK:
        pte = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_INNERWRITEBACK) |
              VIOLIN_ARM_PTE_SH(VIOLIN_SH_INNER_MEMORY);
        break;
    default:
        pte = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_DEFAULT) |
              VIOLIN_ARM_PTE_SH(sh_outer_val);
        break;
    }
    return pte;
}

/* Effective architectural shareability of a Stage-1 PTE: 0=NSH, 2=OSH, 3=ISH */
static inline uint32_t
violin_pte_effective_sh(uint64_t pte)
{
    uint32_t attrindx = (uint32_t)((pte & VIOLIN_ARM_PTE_ATTRINDX_MASK) >> VIOLIN_ARM_PTE_ATTRINDX_SHIFT);
    uint8_t mair = violin_mair_byte_for_attrindx(attrindx);
    if (violin_mair_is_arch_outer_shareable(mair)) {
        return (uint32_t)VIOLIN_SH_DEVICE; /* Architecturally Outer Shareable (0x2) */
    }
    return (uint32_t)((pte & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT);
}

/*
 * Exact pmap_wc_fix (vcodec-v2.6) transition invariants stacked in pmap_sh_inner.o:
 *   Pass 1: rt_cache_flush_pass_needed for RT, WCOMB, IO transitions
 *   Pass 2: strong DSB in arm64_sync_tlb for RT, WCOMB, IO
 *   Pass 3: FlushPoC_DcacheRegion (dc civac + dsb sy) for WCOMB/IO,
 *           CleanPoC_DcacheRegion_Force_nopreempt_nohid for RT
 */
static inline bool
violin_pmap_wc_fix_needs_flush_pass(uint32_t wimg_prev, uint32_t wimg_new)
{
    uint32_t prev = wimg_prev & VIOLIN_VM_WIMG_MASK;
    uint32_t cur = wimg_new & VIOLIN_VM_WIMG_MASK;
    if (cur == VIOLIN_VM_WIMG_RT && prev != VIOLIN_VM_WIMG_RT) {
        return true;
    }
    if ((cur == VIOLIN_VM_WIMG_WCOMB || cur == VIOLIN_VM_WIMG_IO) && prev != cur) {
        return true;
    }
    return false;
}

static inline bool
violin_pmap_wc_fix_needs_strong_tlb_sync(uint32_t cacheattr)
{
    uint32_t cur = cacheattr & VIOLIN_VM_WIMG_MASK;
    return (cur == VIOLIN_VM_WIMG_RT) ||
           (cur == VIOLIN_VM_WIMG_WCOMB) ||
           (cur == VIOLIN_VM_WIMG_IO);
}

static inline violin_dma_cache_op_t
violin_pmap_wc_fix_pass3_op(uint32_t cacheattr, bool flush_pass_needed)
{
    uint32_t cur = cacheattr & VIOLIN_VM_WIMG_MASK;
    if (!flush_pass_needed) {
        return VIOLIN_DMA_CACHE_OP_NONE;
    }
    if (cur == VIOLIN_VM_WIMG_WCOMB || cur == VIOLIN_VM_WIMG_IO) {
        return VIOLIN_DMA_CACHE_OP_FLUSH_POC;
    }
    return VIOLIN_DMA_CACHE_OP_CLEAN_POC;
}

/*
 * ARM ARM B2.8 Atomicity Check (Mismatched Memory Attributes):
 * Every Normal WB PTE/TTE writer (start.o, arm_vm_init.o, pmap.o, plus TCR SH0/SH1)
 * MUST agree on the exact same Shareability encoding (0x3 for Inner Shareable).
 */
typedef struct {
    uint64_t tcr_el1_boot;
    uint64_t start_l2_block_lower;
    uint64_t arm_vm_init_l2_block_lower;
    uint64_t arm_vm_init_l3_pte_lower;
    uint64_t pmap_normal_pte_lower;
    uint64_t pmap_woma_outside_pte_lower;
    uint64_t sh_device_const;
} violin_sh_atomic_closure_t;

static inline bool
violin_sh_closure_is_atomic_inner(const violin_sh_atomic_closure_t *c)
{
    if (!c) {
        return false;
    }
    uint64_t sh0 = (c->tcr_el1_boot & VIOLIN_TCR_SH0_MASK) >> VIOLIN_TCR_SH0_SHIFT;
    uint64_t sh1 = (c->tcr_el1_boot & VIOLIN_TCR_SH1_MASK) >> VIOLIN_TCR_SH1_SHIFT;
    uint64_t s_l2 = (c->start_l2_block_lower & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT;
    uint64_t a_l2 = (c->arm_vm_init_l2_block_lower & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT;
    uint64_t a_l3 = (c->arm_vm_init_l3_pte_lower & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT;
    uint64_t p_wb = (c->pmap_normal_pte_lower & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT;
    uint64_t p_wm = (c->pmap_woma_outside_pte_lower & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT;

    return (sh0 == VIOLIN_SH_INNER_MEMORY) &&
           (sh1 == VIOLIN_SH_INNER_MEMORY) &&
           (s_l2 == VIOLIN_SH_INNER_MEMORY) &&
           (a_l2 == VIOLIN_SH_INNER_MEMORY) &&
           (a_l3 == VIOLIN_SH_INNER_MEMORY) &&
           (p_wb == VIOLIN_SH_INNER_MEMORY) &&
           (p_wm == VIOLIN_SH_INNER_MEMORY) &&
           (c->sh_device_const == VIOLIN_SH_DEVICE);
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_SH_INNER_CORE_H */
