/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding AArch64 stack-usage & zero-FP/SIMD probe for ViolinShInnerCore.h */
#include "ViolinShInnerCore.h"

uint64_t
fs_wimg_to_pte(uint32_t wimg, bool is_dram)
{
    return violin_wimg_to_pte(wimg, is_dram, VIOLIN_SH_OUTER_PATCHED);
}

uint32_t
fs_effective_sh(uint64_t pte)
{
    return violin_pte_effective_sh(pte);
}

uint32_t
fs_wc_fix_policy(uint32_t prev_wimg, uint32_t new_wimg)
{
    bool flush_pass = violin_pmap_wc_fix_needs_flush_pass(prev_wimg, new_wimg);
    bool strong_tlb = violin_pmap_wc_fix_needs_strong_tlb_sync(new_wimg);
    violin_dma_cache_op_t op = violin_pmap_wc_fix_pass3_op(new_wimg, flush_pass);
    return (flush_pass ? 1U : 0U) | (strong_tlb ? 2U : 0U) | ((uint32_t)op << 2);
}

bool
fs_atomic_closure(const violin_sh_atomic_closure_t *c)
{
    return violin_sh_closure_is_atomic_inner(c);
}
