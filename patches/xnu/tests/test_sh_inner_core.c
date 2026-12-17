/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_sh_inner_core.c — Host TDD suite (GCC ASan+UBSan & Clang UBSan-trap)
 * for XRING O1 atomic 4-.o SH_INNER_MEMORY override stacked on WOMA + pmap_wc_fix.
 */
#include "ViolinShInnerCore.h"

#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%d]: %s (%s:%d)\n", g_checks, (msg), __FILE__, __LINE__); \
        g_failures++; \
    } \
} while (0)

static void
test_shareability_and_tcr_masks(void)
{
    /* Core shareability encodings */
    CHECK(VIOLIN_SH_NONE == 0x0ULL, "SH_NONE == 0x0");
    CHECK(VIOLIN_SH_DEVICE == 0x2ULL, "SH_DEVICE MUST remain 0x2");
    CHECK(VIOLIN_SH_OUTER_STOCK == 0x2ULL, "stock SH_OUTER_MEMORY == 0x2");
    CHECK(VIOLIN_SH_INNER_MEMORY == 0x3ULL, "SH_INNER_MEMORY == 0x3");
    CHECK(VIOLIN_SH_OUTER_PATCHED == VIOLIN_SH_INNER_MEMORY, "patched SH_OUTER_MEMORY == SH_INNER_MEMORY (0x3)");

    /* TCR_EL1 SH0/SH1 bit positions */
    CHECK(VIOLIN_TCR_SH0_OUTER == (2ULL << 12), "TCR_SH0_OUTER == 2 << 12");
    CHECK(VIOLIN_TCR_SH0_INNER == (3ULL << 12), "TCR_SH0_INNER == 3 << 12");
    CHECK(VIOLIN_TCR_SH1_OUTER == (2ULL << 28), "TCR_SH1_OUTER == 2 << 28");
    CHECK(VIOLIN_TCR_SH1_INNER == (3ULL << 28), "TCR_SH1_INNER == 3 << 28");
    CHECK((VIOLIN_TCR_SH0_INNER - VIOLIN_TCR_SH0_OUTER) == 0x00001000ULL, "SH0 delta == 0x1000");
    CHECK((VIOLIN_TCR_SH1_INNER - VIOLIN_TCR_SH1_OUTER) == 0x10000000ULL, "SH1 delta == 0x10000000");

    /* Exact RELEASE_ARM64_BCM2837 TCR_EL1_BOOT encoding (verified against Plan E start.o) */
    CHECK(VIOLIN_BCM2837_TCR_EL1_BOOT_OUTER == VIOLIN_BCM2837_TCR_BOOT_OUTER_HEX,
          "BCM2837 outer TCR_EL1_BOOT == 0x00080022a51a2511");
    CHECK(VIOLIN_BCM2837_TCR_EL1_BOOT_INNER == VIOLIN_BCM2837_TCR_BOOT_INNER_HEX,
          "BCM2837 inner TCR_EL1_BOOT == 0x00080022b51a3511");
    CHECK((VIOLIN_BCM2837_TCR_EL1_BOOT_INNER ^ VIOLIN_BCM2837_TCR_EL1_BOOT_OUTER) == VIOLIN_BCM2837_TCR_SH_DELTA_HEX,
          "Only SH0 bit12 & SH1 bit28 flip in TCR_EL1_BOOT");
    CHECK((VIOLIN_BCM2837_TCR_EL1_BOOT_INNER & 0x3FULL) == 17ULL,
          "47-bit TTBR0 (T0SZ=17) preserved");
    CHECK(((VIOLIN_BCM2837_TCR_EL1_BOOT_INNER >> 16) & 0x3FULL) == 26ULL,
          "38-bit TTBR1 (T1SZ=26) preserved");
    CHECK(((VIOLIN_BCM2837_TCR_EL1_BOOT_INNER >> 12) & 0x3ULL) == 3ULL,
          "TCR_EL1_BOOT.SH0 == 0b11 (INNER)");
    CHECK(((VIOLIN_BCM2837_TCR_EL1_BOOT_INNER >> 28) & 0x3ULL) == 3ULL,
          "TCR_EL1_BOOT.SH1 == 0b11 (INNER)");
    /* Verify 16KB TCR variant also flips SH0/SH1 cleanly without affecting TG0=16KB */
    uint64_t tcr_16k_outer = (VIOLIN_BCM2837_TCR_EL1_BOOT_OUTER & ~(3ULL << 14)) | VIOLIN_TCR_TG0_16KB;
    uint64_t tcr_16k_inner = (VIOLIN_BCM2837_TCR_EL1_BOOT_INNER & ~(3ULL << 14)) | VIOLIN_TCR_TG0_16KB;
    CHECK((tcr_16k_inner ^ tcr_16k_outer) == VIOLIN_BCM2837_TCR_SH_DELTA_HEX,
          "TCR_EL1_16KB only flips SH0/SH1");
    CHECK(((tcr_16k_inner >> 14) & 0x3ULL) == 2ULL, "TCR_EL1_16KB TG0 == 16KB preserved");

    /* Exact L2 Block & L3 Page PTE templates */
    CHECK(VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_OUTER == 0x601ULL, "L2 boot block outer == 0x601");
    CHECK(VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_INNER == 0x701ULL, "L2 boot block inner == 0x701");
    CHECK((VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_INNER ^ VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_OUTER) == 0x100ULL,
          "L2 block SH flips only bit 8 (0x200 -> 0x300)");

    CHECK(VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER == 0x603ULL, "L3 normal PTE outer == 0x603");
    CHECK(VIOLIN_ARM_PTE_NORMAL_LOWER_INNER == 0x703ULL, "L3 normal PTE inner == 0x703");
    CHECK((VIOLIN_ARM_PTE_NORMAL_LOWER_INNER ^ VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER) == 0x100ULL,
          "L3 normal PTE SH flips only bit 8 (0x200 -> 0x300)");
}

static void
test_wimg_to_pte_and_dma_safety(void)
{
    /* 1. Normal Write-Back (COPYBACK & DEFAULT) switch 0x200 -> 0x300 */
    uint64_t cb_outer = violin_wimg_to_pte(VIOLIN_VM_WIMG_COPYBACK, true, VIOLIN_SH_OUTER_STOCK);
    uint64_t cb_inner = violin_wimg_to_pte(VIOLIN_VM_WIMG_COPYBACK, true, VIOLIN_SH_OUTER_PATCHED);
    CHECK(cb_outer == 0x200ULL, "COPYBACK outer == 0x200");
    CHECK(cb_inner == 0x300ULL, "COPYBACK inner == 0x300");
    CHECK(violin_pte_effective_sh(cb_inner) == VIOLIN_SH_INNER_MEMORY, "COPYBACK effective SH == INNER (3)");

    uint64_t def_inner = violin_wimg_to_pte(0x99U, true, VIOLIN_SH_OUTER_PATCHED);
    CHECK(def_inner == 0x300ULL, "DEFAULT inner == 0x300");

    /* 2. Write-Through (WTHRU) switches 0x208 -> 0x308 */
    uint64_t wt_outer = violin_wimg_to_pte(VIOLIN_VM_WIMG_WTHRU, true, VIOLIN_SH_OUTER_STOCK);
    uint64_t wt_inner = violin_wimg_to_pte(VIOLIN_VM_WIMG_WTHRU, true, VIOLIN_SH_OUTER_PATCHED);
    CHECK(wt_outer == 0x208ULL, "WTHRU outer == 0x208");
    CHECK(wt_inner == 0x308ULL, "WTHRU inner == 0x308");
    CHECK(violin_pte_effective_sh(wt_inner) == VIOLIN_SH_INNER_MEMORY, "WTHRU effective SH == INNER (3)");

    /* 3. INNERWBACK stays 0x300 and now equals COPYBACK (0x300), enabling clang switch folding */
    uint64_t iwb_outer = violin_wimg_to_pte(VIOLIN_VM_WIMG_INNERWBACK, true, VIOLIN_SH_OUTER_STOCK);
    uint64_t iwb_inner = violin_wimg_to_pte(VIOLIN_VM_WIMG_INNERWBACK, true, VIOLIN_SH_OUTER_PATCHED);
    CHECK(iwb_outer == 0x300ULL && iwb_inner == 0x300ULL, "INNERWBACK invariant at 0x300");
    CHECK(iwb_inner == cb_inner, "INNERWBACK == COPYBACK == 0x300 after SH_INNER patch");
    CHECK(((iwb_inner & VIOLIN_ARM_PTE_SH_MASK) >> VIOLIN_ARM_PTE_SH_SHIFT) == 3ULL, "INNERWBACK SH == 3");

    /* 4. CRITICAL DMA SAFETY: WCOMB / RT / IO / POSTED* are IDENTICAL bit-for-bit AND arch Outer Shareable! */
    const uint32_t dma_modes[] = {
        VIOLIN_VM_WIMG_WCOMB,
        VIOLIN_VM_WIMG_RT,
        VIOLIN_VM_WIMG_IO,
        VIOLIN_VM_WIMG_POSTED,
        VIOLIN_VM_WIMG_POSTED_REORDERED,
        VIOLIN_VM_WIMG_POSTED_COMBINED_REORDERED,
    };
    for (size_t i = 0; i < sizeof(dma_modes) / sizeof(dma_modes[0]); i++) {
        for (int dram = 0; dram <= 1; dram++) {
            uint64_t p_out = violin_wimg_to_pte(dma_modes[i], dram != 0, VIOLIN_SH_OUTER_STOCK);
            uint64_t p_in  = violin_wimg_to_pte(dma_modes[i], dram != 0, VIOLIN_SH_OUTER_PATCHED);
            CHECK(p_out == p_in, "DMA WIMG PTE bit-identical between outer & inner patch");
            CHECK((p_in & (VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX)) == (VIOLIN_ARM_PTE_NX | VIOLIN_ARM_PTE_PNX),
                  "DMA WIMG PTE preserves NX|PNX");
            CHECK(violin_pte_effective_sh(p_in) == VIOLIN_SH_DEVICE,
                  "DMA WIMG PTE is architecturally Outer Shareable (ARM ARM D8.5.3)");
        }
    }

    /* 5. Verify Stage-9D VIOLIN_STAGE9D_RT_WC & WCOMB DRAM attrindx == WRITECOMB (MAIR 0x44) */
    uint64_t wc_dram = violin_wimg_to_pte(VIOLIN_VM_WIMG_WCOMB, true, VIOLIN_SH_OUTER_PATCHED);
    uint64_t rt_dram = violin_wimg_to_pte(VIOLIN_VM_WIMG_RT, true, VIOLIN_SH_OUTER_PATCHED);
    uint64_t io_mmio = violin_wimg_to_pte(VIOLIN_VM_WIMG_IO, false, VIOLIN_SH_OUTER_PATCHED);
    uint64_t io_dram = violin_wimg_to_pte(VIOLIN_VM_WIMG_IO, true, VIOLIN_SH_OUTER_PATCHED);
    CHECK(((wc_dram & VIOLIN_ARM_PTE_ATTRINDX_MASK) >> 2) == VIOLIN_CACHE_ATTRINDX_WRITECOMB, "WCOMB DRAM -> WRITECOMB");
    CHECK(((rt_dram & VIOLIN_ARM_PTE_ATTRINDX_MASK) >> 2) == VIOLIN_CACHE_ATTRINDX_WRITECOMB, "RT DRAM -> WRITECOMB (Stage-9D)");
    CHECK(((io_mmio & VIOLIN_ARM_PTE_ATTRINDX_MASK) >> 2) == VIOLIN_CACHE_ATTRINDX_DISABLE, "IO MMIO -> Device-nGnRnE");
    CHECK(((io_dram & VIOLIN_ARM_PTE_ATTRINDX_MASK) >> 2) == VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED, "IO DRAM -> Device-GRE");

    /* 6. Verify pmap_map_bd_with_options(PMAP_MAP_BD_WCOMB): even with SH=3, MAIR=0x44 / Device-GRE stays arch OSH */
    uint64_t bd_wcomb_dram = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_WRITECOMB) |
                             VIOLIN_ARM_PTE_SH(VIOLIN_SH_OUTER_PATCHED);
    uint64_t bd_wcomb_mmio = VIOLIN_ARM_PTE_ATTRINDX(VIOLIN_CACHE_ATTRINDX_POSTED_COMBINED_REORDERED) |
                             VIOLIN_ARM_PTE_SH(VIOLIN_SH_OUTER_PATCHED);
    CHECK(bd_wcomb_dram == 0x304ULL, "PMAP_MAP_BD_WCOMB DRAM attr == 0x304");
    CHECK(bd_wcomb_mmio == 0x31CULL, "PMAP_MAP_BD_WCOMB MMIO attr == 0x31C");
    CHECK(violin_pte_effective_sh(bd_wcomb_dram) == VIOLIN_SH_DEVICE,
          "PMAP_MAP_BD_WCOMB DRAM architecturally Outer Shareable");
    CHECK(violin_pte_effective_sh(bd_wcomb_mmio) == VIOLIN_SH_DEVICE,
          "PMAP_MAP_BD_WCOMB MMIO architecturally Outer Shareable");
}

static void
test_pmap_wc_fix_invariants(void)
{
    /* Pass 1: WB -> WCOMB/IO/RT triggers cache flush pass */
    CHECK(violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_COPYBACK, VIOLIN_VM_WIMG_WCOMB),
          "WB -> WCOMB triggers flush pass");
    CHECK(violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_COPYBACK, VIOLIN_VM_WIMG_IO),
          "WB -> IO triggers flush pass");
    CHECK(violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_COPYBACK, VIOLIN_VM_WIMG_RT),
          "WB -> RT triggers flush pass");
    CHECK(violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_WCOMB, VIOLIN_VM_WIMG_IO),
          "WCOMB -> IO triggers flush pass");
    CHECK(violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_IO, VIOLIN_VM_WIMG_WCOMB),
          "IO -> WCOMB triggers flush pass");

    /* Pass 1 negative: idempotent transitions & WB target do NOT trigger flush pass */
    CHECK(!violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_WCOMB, VIOLIN_VM_WIMG_WCOMB),
          "WCOMB -> WCOMB skips redundant flush");
    CHECK(!violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_IO, VIOLIN_VM_WIMG_IO),
          "IO -> IO skips redundant flush");
    CHECK(!violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_RT, VIOLIN_VM_WIMG_RT),
          "RT -> RT skips redundant flush");
    CHECK(!violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_WCOMB, VIOLIN_VM_WIMG_COPYBACK),
          "WCOMB -> WB does not trigger flush pass");
    CHECK(!violin_pmap_wc_fix_needs_flush_pass(VIOLIN_VM_WIMG_COPYBACK, VIOLIN_VM_WIMG_WTHRU),
          "WB -> WTHRU does not trigger flush pass");

    /* Pass 2: arm64_sync_tlb strong DSB */
    CHECK(violin_pmap_wc_fix_needs_strong_tlb_sync(VIOLIN_VM_WIMG_WCOMB), "WCOMB uses strong TLB sync");
    CHECK(violin_pmap_wc_fix_needs_strong_tlb_sync(VIOLIN_VM_WIMG_IO), "IO uses strong TLB sync");
    CHECK(violin_pmap_wc_fix_needs_strong_tlb_sync(VIOLIN_VM_WIMG_RT), "RT uses strong TLB sync");
    CHECK(!violin_pmap_wc_fix_needs_strong_tlb_sync(VIOLIN_VM_WIMG_COPYBACK), "WB does not force strong TLB sync");
    CHECK(!violin_pmap_wc_fix_needs_strong_tlb_sync(VIOLIN_VM_WIMG_WTHRU), "WTHRU does not force strong TLB sync");

    /* Pass 3: FlushPoC_DcacheRegion (dc civac + dsb sy) for WCOMB & IO, CleanPoC for RT */
    CHECK(violin_pmap_wc_fix_pass3_op(VIOLIN_VM_WIMG_WCOMB, true) == VIOLIN_DMA_CACHE_OP_FLUSH_POC,
          "WCOMB uses FlushPoC_DcacheRegion (clean+invalidate to PoC)");
    CHECK(violin_pmap_wc_fix_pass3_op(VIOLIN_VM_WIMG_IO, true) == VIOLIN_DMA_CACHE_OP_FLUSH_POC,
          "IO uses FlushPoC_DcacheRegion (clean+invalidate to PoC)");
    CHECK(violin_pmap_wc_fix_pass3_op(VIOLIN_VM_WIMG_RT, true) == VIOLIN_DMA_CACHE_OP_CLEAN_POC,
          "RT uses CleanPoC_DcacheRegion_Force_nopreempt_nohid");
    CHECK(violin_pmap_wc_fix_pass3_op(VIOLIN_VM_WIMG_WCOMB, false) == VIOLIN_DMA_CACHE_OP_NONE,
          "flush_pass_needed=false emits NONE");
}

static void
test_atomic_closure_b28_guard(void)
{
    violin_sh_atomic_closure_t good = {
        .tcr_el1_boot = VIOLIN_BCM2837_TCR_BOOT_INNER_HEX,
        .start_l2_block_lower = VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_INNER,
        .arm_vm_init_l2_block_lower = VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_INNER,
        .arm_vm_init_l3_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_INNER,
        .pmap_normal_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_INNER,
        .pmap_woma_outside_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_INNER,
        .sh_device_const = VIOLIN_SH_DEVICE,
    };
    CHECK(violin_sh_closure_is_atomic_inner(&good), "Atomic 4-.o Inner Shareable closure passes B2.8 check");
    CHECK(!violin_sh_closure_is_atomic_inner(NULL), "NULL closure rejected");

    /* Any single stale Outer Shareable writer MUST fail (ARM ARM B2.8 mismatched attributes) */
    violin_sh_atomic_closure_t stale_tcr = good;
    stale_tcr.tcr_el1_boot = VIOLIN_BCM2837_TCR_BOOT_OUTER_HEX;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_tcr), "Stale start.o TCR_EL1_BOOT rejected");

    violin_sh_atomic_closure_t stale_start_l2 = good;
    stale_start_l2.start_l2_block_lower = VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_OUTER;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_start_l2), "Stale start.o L2 block rejected");

    violin_sh_atomic_closure_t stale_avi_l2 = good;
    stale_avi_l2.arm_vm_init_l2_block_lower = VIOLIN_ARM_TTE_BOOT_BLOCK_LOWER_OUTER;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_avi_l2), "Stale arm_vm_init.o L2 block rejected");

    violin_sh_atomic_closure_t stale_avi_l3 = good;
    stale_avi_l3.arm_vm_init_l3_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_avi_l3), "Stale arm_vm_init.o L3 PTE rejected");

    violin_sh_atomic_closure_t stale_pmap = good;
    stale_pmap.pmap_normal_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_pmap), "Stale pmap.o normal PTE rejected");

    violin_sh_atomic_closure_t stale_woma = good;
    stale_woma.pmap_woma_outside_pte_lower = VIOLIN_ARM_PTE_NORMAL_LOWER_OUTER;
    CHECK(!violin_sh_closure_is_atomic_inner(&stale_woma), "Stale WOMA pmap_adopt_outside_page PTE rejected");

    violin_sh_atomic_closure_t bad_dev = good;
    bad_dev.sh_device_const = 0x3ULL;
    CHECK(!violin_sh_closure_is_atomic_inner(&bad_dev), "Mutated SH_DEVICE (0x3) rejected");
}

int
main(void)
{
    test_shareability_and_tcr_masks();
    test_wimg_to_pte_and_dma_safety();
    test_pmap_wc_fix_invariants();
    test_atomic_closure_b28_guard();

    if (g_failures != 0) {
        fprintf(stderr, "test_sh_inner_core: FAILED (%d/%d checks failed)\n", g_failures, g_checks);
        return 1;
    }
    printf("test_sh_inner_core: PASS (%d/%d checks)\n", g_checks, g_checks);
    return 0;
}
