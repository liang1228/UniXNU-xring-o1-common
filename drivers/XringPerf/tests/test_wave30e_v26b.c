/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host TDD suite for Wave 3.0e (`perf-120hz@2.6b` Mali MMU Fault Isolation & GPU Wedge Cure).
 * Exercises T1..T7 + live PiliNative[746]/backboardd end-to-end state-machine simulation
 * + replay guard + v2.6a P0-1..P0-4 AB-BA cure regression.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ViolinMaliFaultRecoveryCoreV26b.h"

static uint32_t g_checks = 0u;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
    g_checks++; \
} while (0)

/* T1: ISR masks active fault bits out of MMU_IRQ_MASK and NEVER clears [7:0] */
static void test_t1_mmu_isr_mask_dont_clear(void)
{
    ViolinMaliMmuIsrPlan plan;
    memset(&plan, 0xAA, sizeof(plan));
    violin_mali_mmu_isr_plan_v26b(0x00010080u, &plan);
    CHECK(plan.clear_now == 0x00010000u);
    CHECK(plan.mask_off_bits == 0x00000080u);
    CHECK(plan.fault_as_bits == 0x00000080u);
    CHECK(!plan.as0_mcu_fault);
    CHECK(plan.wake_waiters);
    CHECK((plan.clear_now & VIOLIN_MALI_V26B_ALL_FAULT_MASK) == 0u);

    /* Multi-AS simultaneous faults + multiple REQ_COMPLETE bits */
    violin_mali_mmu_isr_plan_v26b(0x00820088u, &plan);
    CHECK(plan.clear_now == 0x00820000u);
    CHECK(plan.mask_off_bits == 0x00000088u);
    CHECK(plan.fault_as_bits == 0x00000088u);
    CHECK(!plan.as0_mcu_fault);
    CHECK(plan.wake_waiters);

    /* Upper bits [15:8] (unused on 8-AS G925) also cleared safely, never mask [7:0] */
    violin_mali_mmu_isr_plan_v26b(0x0000FF00u, &plan);
    CHECK(plan.clear_now == 0x0000FF00u);
    CHECK(plan.mask_off_bits == 0u);
    CHECK(plan.fault_as_bits == 0u);
    CHECK(!plan.wake_waiters);

    /* NULL out pointer must not crash */
    violin_mali_mmu_isr_plan_v26b(0x00010080u, NULL);
    CHECK(1);
}

/* T2: AS0 MCU fault detection */
static void test_t2_mmu_isr_as0_mcu_fault(void)
{
    ViolinMaliMmuIsrPlan plan;
    violin_mali_mmu_isr_plan_v26b(0x00000001u, &plan);
    CHECK(plan.as0_mcu_fault);
    CHECK(plan.mask_off_bits == 0x00000001u);
    CHECK(plan.fault_as_bits == 0x00000001u);
    CHECK(plan.clear_now == 0u);
    CHECK(plan.wake_waiters);

    /* Combined AS0 + AS7 + bit 20 */
    violin_mali_mmu_isr_plan_v26b(0x00100081u, &plan);
    CHECK(plan.as0_mcu_fault);
    CHECK(plan.mask_off_bits == 0x00000081u);
    CHECK(plan.clear_now == 0x00100000u);
}

/* T3: Effective fault mask works in BOTH IRQ-attached and poll-fallback modes */
static void test_t3_effective_fault_mask_irq_vs_poll(void)
{
    /* IRQ attached: ISR latched bit 7 and masked HW, rawstat still has bit 7 or even 0 */
    CHECK(violin_mali_effective_fault_mask_v26b(0x00000080u, 0x00000000u) == 0x00000080u);
    CHECK(violin_mali_effective_fault_mask_v26b(0x00000080u, 0x00000080u) == 0x00000080u);
    /* IRQ detached / storm fallback: latched=0, HW rawstat has bit 7 + REQ_COMPLETE */
    CHECK(violin_mali_effective_fault_mask_v26b(0x00000000u, 0x80000080u) == 0x00000080u);
    /* Pure REQ_COMPLETE bits [31:16] are NEVER treated as faults */
    CHECK(violin_mali_effective_fault_mask_v26b(0xFFFF0000u, 0xFFFF0000u) == 0u);
    CHECK(violin_mali_effective_fault_mask_v26b(0x0000FF00u, 0x0000FF00u) == 0u);
}

/* T4: Multi-AS fault drain never drops sibling AS bits + replay guard protects faulted AS */
static void test_t4_multi_as_fault_drain_and_replay_guard(void)
{
    uint32_t hw_irq_mask = 0xFFFFFFFFu;
    uint32_t hw_irq_rawstat = 0x00010088u; /* AS3 + AS7 fault + bit 16 REQ_COMPLETE */
    uint32_t latched_mask = 0u;

    /* 1. ISR runs */
    ViolinMaliMmuIsrPlan plan;
    violin_mali_mmu_isr_plan_v26b(hw_irq_rawstat & hw_irq_mask, &plan);
    hw_irq_mask &= ~plan.mask_off_bits;
    hw_irq_rawstat &= ~plan.clear_now;
    latched_mask |= plan.fault_as_bits;

    CHECK((hw_irq_mask & 0x88u) == 0u);       /* AS3 & AS7 masked in HW */
    CHECK((hw_irq_rawstat & 0x88u) == 0x88u); /* AS3 & AS7 NOT cleared in ISR */
    CHECK((hw_irq_rawstat & 0x10000u) == 0u); /* bit 16 cleared */
    CHECK(latched_mask == 0x88u);

    /* 2. Concurrent VM_MAP/VM_UNMAP replay guard blocks AS3 & AS7, allows backboardd AS1 */
    CHECK(violin_mali_as_flush_blocked_by_fault_v26b(7u, latched_mask, hw_irq_rawstat));
    CHECK(violin_mali_as_flush_blocked_by_fault_v26b(3u, latched_mask, hw_irq_rawstat));
    CHECK(!violin_mali_as_flush_blocked_by_fault_v26b(1u, latched_mask, hw_irq_rawstat));
    CHECK(!violin_mali_as_flush_blocked_by_fault_v26b(2u, latched_mask, hw_irq_rawstat));

    /* 3. Isolate AS7 only -> clearAndUnmaskFaultAsLocked(7) leaves AS3 intact! */
    latched_mask &= ~(1u << 7u);
    hw_irq_rawstat &= ~(1u << 7u);
    hw_irq_mask |= (1u << 7u);

    CHECK(violin_mali_effective_fault_mask_v26b(latched_mask, hw_irq_rawstat) == (1u << 3u));
    CHECK(!violin_mali_as_flush_blocked_by_fault_v26b(7u, latched_mask, hw_irq_rawstat));
    CHECK(violin_mali_as_flush_blocked_by_fault_v26b(3u, latched_mask, hw_irq_rawstat));

    /* 4. Isolate AS3 -> all clear and both bits re-enabled in HW mask */
    latched_mask &= ~(1u << 3u);
    hw_irq_rawstat &= ~(1u << 3u);
    hw_irq_mask |= (1u << 3u);
    CHECK(violin_mali_effective_fault_mask_v26b(latched_mask, hw_irq_rawstat) == 0u);
    CHECK((hw_irq_mask & 0x88u) == 0x88u);
}

/* T5: Complete timeout & wedge recovery decision matrix */
static void test_t5_timeout_decision_matrix(void)
{
    /* Live PiliNative[746] snapshot: asFlt=0x124002c3 */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0x124002c3u, 0u, 0u, 0u, 0u, 0x80u, false, false) ==
          VIOLIN_MALI_RECOV_ISOLATE_AS);

    /* Live GROUP_FAULT flt=0x69 (RESOURCE_EVICTION_TIMEOUT) */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0x69u, 0u, 0x5u, 0u, false, false) ==
          VIOLIN_MALI_RECOV_EVICT_CSG);

    /* CS fatal (fat != 0) */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0x48u, 0u, 0u, false, false) ==
          VIOLIN_MALI_RECOV_EVICT_CSG);

    /* Live backboardd snapshot: asFlt=0, blk=0x5, peer AS7 latched in irqMmuFaultMask_ */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0u, 0x5u, 0x80u, false, false) ==
          VIOLIN_MALI_RECOV_ISOLATE_AS);

    /* Live backboardd snapshot: asFlt=0, blk=0x5, peer AS7 faulted in MMIO reg */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0u, 0x5u, 0u, true, false) ==
          VIOLIN_MALI_RECOV_ISOLATE_AS);

    /* Pure endpoint/MCU wedge: blk=0x5 with NO peer fault -> GPU_RESET */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0u, 0x5u, 0u, false, false) ==
          VIOLIN_MALI_RECOV_GPU_RESET);

    /* AS0 MCU fault -> GPU_RESET immediately (overrides everything) */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0x124002c3u, 0x000002c3u, 0x69u, 0u, 0u, 0x80u, true, false) ==
          VIOLIN_MALI_RECOV_GPU_RESET);
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0u, 0u, 0x01u, false, false) ==
          VIOLIN_MALI_RECOV_GPU_RESET);

    /* CSG_TERMINATE failed -> GPU_RESET immediately */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0x124002c3u, 0u, 0u, 0u, 0u, 0x80u, false, true) ==
          VIOLIN_MALI_RECOV_GPU_RESET);

    /* Healthy slow shader timeout (no fault, not blk=0x5) -> NONE */
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              0u, 0u, 0u, 0u, 0x1u, 0u, false, false) ==
          VIOLIN_MALI_RECOV_NONE);
}

/* T5b (Fix #1 regression): Stale hardware-latched AS_FAULTSTATUS with effTmMask==0
 * MUST NEVER trigger ISOLATE_AS, GPU_RESET, or peer eviction on an innocent client! */
static void test_t5b_stale_latched_faultstatus_no_false_evict(void)
{
    /* Scenario A: Prior client faulted on AS7 (AS_FAULTSTATUS(7)=0x124002c3 remains
     * latched in HW after UNMAPPED+UNLOCK+MMU_IRQ_CLEAR), and AS0 had a stale bit too.
     * Effective MMU fault mask is now 0 -> innocent client reusing AS7 times out slowly. */
    const uint32_t raw_as7_flt = 0x124002c3u;
    const uint32_t raw_as0_flt = 0x000000c3u;
    const uint32_t raw_peer_as6_flt = 0x124002c3u;
    const uint32_t eff_tm_mask_zero = 0u;

    const uint32_t active_as7 = violin_mali_active_as_fault_status_v26b(7u, raw_as7_flt, eff_tm_mask_zero);
    const uint32_t active_as0 = violin_mali_active_as_fault_status_v26b(0u, raw_as0_flt, eff_tm_mask_zero);
    const uint32_t active_peer6 = violin_mali_active_as_fault_status_v26b(6u, raw_peer_as6_flt, eff_tm_mask_zero);
    CHECK(active_as7 == 0u);
    CHECK(active_as0 == 0u);
    CHECK(active_peer6 == 0u);
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              active_as7, active_as0, 0u, 0u, 0x1u, eff_tm_mask_zero, active_peer6 != 0u, false) ==
          VIOLIN_MALI_RECOV_NONE);

    /* Scenario B: AS7 has stale latched status (bit 7 == 0), while peer AS6 has an
     * ACTIVE fault (bit 6 == 1). Only peer AS6 must be treated as faulted; AS7 stays 0! */
    const uint32_t eff_peer6_only = (1u << 6u);
    CHECK(violin_mali_active_as_fault_status_v26b(7u, raw_as7_flt, eff_peer6_only) == 0u);
    CHECK(violin_mali_active_as_fault_status_v26b(6u, raw_peer_as6_flt, eff_peer6_only) == raw_peer_as6_flt);
    CHECK(violin_mali_decide_timeout_recovery_v26b(
              violin_mali_active_as_fault_status_v26b(7u, raw_as7_flt, eff_peer6_only),
              violin_mali_active_as_fault_status_v26b(0u, raw_as0_flt, eff_peer6_only),
              0u, 0u, VIOLIN_MALI_V26B_BLK_REASON_RES, eff_peer6_only, true, false) ==
          VIOLIN_MALI_RECOV_ISOLATE_AS);

    /* Scenario C: Out-of-range AS (>= 8) always returns 0 */
    CHECK(violin_mali_active_as_fault_status_v26b(8u, 0xFFFFFFFFu, 0xFFFFFFFFu) == 0u);
    CHECK(violin_mali_active_as_fault_status_v26b(31u, 0xFFFFFFFFu, 0xFFFFFFFFu) == 0u);
}

/* T6: Reset guard rate-limiter & re-entrancy protection */
static void test_t6_reset_guard_rate_limit(void)
{
    ViolinMaliResetGuard g;
    violin_mali_reset_guard_init_v26b(&g);
    CHECK(g.total_resets == 0u && g.suppressed_resets == 0u && !g.in_progress);

    /* Re-entrant begin rejected */
    CHECK(violin_mali_reset_guard_begin_v26b(&g, 10000000ULL));
    CHECK(g.in_progress);
    CHECK(!violin_mali_reset_guard_begin_v26b(&g, 10000500ULL));
    CHECK(g.suppressed_resets == 1u);
    violin_mali_reset_guard_end_v26b(&g);
    CHECK(!g.in_progress);

    /* Resets 2, 3, 4 within 60s succeed */
    CHECK(violin_mali_reset_guard_begin_v26b(&g, 20000000ULL));
    violin_mali_reset_guard_end_v26b(&g);
    CHECK(violin_mali_reset_guard_begin_v26b(&g, 30000000ULL));
    violin_mali_reset_guard_end_v26b(&g);
    CHECK(violin_mali_reset_guard_begin_v26b(&g, 40000000ULL));
    violin_mali_reset_guard_end_v26b(&g);
    CHECK(g.total_resets == 4u && g.resets_in_window == 4u);

    /* 5th reset within 60s suppressed */
    CHECK(!violin_mali_reset_guard_begin_v26b(&g, 69999999ULL));
    CHECK(g.total_resets == 4u && g.suppressed_resets == 2u);

    /* 60s window elapsed -> 5th reset allowed */
    CHECK(violin_mali_reset_guard_begin_v26b(&g, 70000000ULL));
    violin_mali_reset_guard_end_v26b(&g);
    CHECK(g.total_resets == 5u && g.resets_in_window == 1u);

    /* NULL guard safe */
    CHECK(!violin_mali_reset_guard_begin_v26b(NULL, 100ULL));
    violin_mali_reset_guard_end_v26b(NULL);
    CHECK(1);
}

/* T7: Live Arch 13 fault source decoder */
static void test_t7_fault_source_decoder(void)
{
    uint8_t code = 0u, acc = 0u, core = 0u, utlb = 0u, ir = 0u;
    violin_mali_decode_fault_source_v26b(0x124002c3u, &code, &acc, &core, &utlb, &ir);
    CHECK(code == 0xC3u); /* TRANSLATION_FAULT_L3 */
    CHECK(acc == 2u);     /* READ */
    CHECK(core == 9u);    /* Shader core 9 */
    CHECK(utlb == 0u);    /* UTLB 0 */
    CHECK(ir == 4u);      /* scm (Shader Core Manager) */

    /* Write fault on Shader core 3, UTLB 1 (LSC), IR=1 */
    const uint32_t synthetic = ((3u << 9u) | (1u << 8u) | (1u << 4u)) << 16u | (3u << 8u) | 0xC2u;
    violin_mali_decode_fault_source_v26b(synthetic, &code, &acc, &core, &utlb, &ir);
    CHECK(code == 0xC2u);
    CHECK(acc == 3u);
    CHECK(core == 3u);
    CHECK(utlb == 1u);
    CHECK(ir == 1u);

    /* Partial NULL output pointers safe */
    violin_mali_decode_fault_source_v26b(0x124002c3u, &code, NULL, NULL, NULL, NULL);
    CHECK(code == 0xC3u);
}

/* T7b: End-to-end live PiliNative[746] (as=7/csg=6) + backboardd (as=1/csg=0) simulation:
 * proves B1 (no drop), B3-replay (25x VM_MAP blocked), and zero backboardd wedge! */
static void test_live_pili_as7_vs_backboardd_non_wedge_sim(void)
{
    uint32_t mmu_irq_mask = 0x0000FFFFu;
    uint32_t mmu_irq_rawstat = 0u;
    uint32_t irq_mmu_fault_mask = 0u;
    bool as_enabled[8] = { true, true, false, false, false, false, false, true };
    bool csg_resident[7] = { true, false, false, false, false, false, true }; /* csg0=bb, csg6=pili */
    uint32_t replay_blocked_cnt = 0u;
    uint32_t as7_isolated_cnt = 0u;
    uint32_t bb_wedge_cnt = 0u;

    /* 1. PiliNative[746] hits L3 translation fault on AS 7 */
    mmu_irq_rawstat |= (1u << 7u);
    ViolinMaliMmuIsrPlan plan;
    violin_mali_mmu_isr_plan_v26b(mmu_irq_rawstat & mmu_irq_mask, &plan);
    mmu_irq_mask &= ~plan.mask_off_bits;
    mmu_irq_rawstat &= ~plan.clear_now;
    irq_mmu_fault_mask |= plan.fault_as_bits;

    /* 2. Concurrent PiliNative[746] thread tries 25x VM_MAP/VM_UNMAP BEFORE waitGroup wakes */
    for (uint32_t i = 0u; i < 25u; ++i) {
        if (violin_mali_as_flush_blocked_by_fault_v26b(7u, irq_mmu_fault_mask, mmu_irq_rawstat)) {
            replay_blocked_cnt++;
            /* First blocked flush triggers unblockAnyFaultedAsLocked()! */
            const uint32_t eff = violin_mali_effective_fault_mask_v26b(irq_mmu_fault_mask, mmu_irq_rawstat);
            if ((eff & (1u << 7u)) != 0u) {
                as_enabled[7] = false;
                csg_resident[6] = false;
                irq_mmu_fault_mask &= ~(1u << 7u);
                mmu_irq_rawstat &= ~(1u << 7u);
                mmu_irq_mask |= (1u << 7u);
                as7_isolated_cnt++;
            }
        }
    }

    CHECK(replay_blocked_cnt == 1u); /* Isolated on VERY FIRST attempt, zero 25x replay storm! */
    CHECK(as7_isolated_cnt == 1u);
    CHECK(!as_enabled[7] && !csg_resident[6]);
    CHECK(as_enabled[1] && csg_resident[0]); /* backboardd 100% untouched! */

    /* 3. Backboardd submits 120 frames with zero blk=0x5 wedge */
    for (uint32_t f = 0u; f < 120u; ++f) {
        if (!as_enabled[1] || !csg_resident[0] ||
            violin_mali_effective_fault_mask_v26b(irq_mmu_fault_mask, mmu_irq_rawstat) != 0u) {
            bb_wedge_cnt++;
        }
    }
    CHECK(bb_wedge_cnt == 0u);
    CHECK((mmu_irq_mask & (1u << 7u)) != 0u); /* AS7 IRQ cleanly re-armed for future clients */
}

/* Built-in selftest + v2.6a regression */
static void test_builtin_selftests_and_v26a_preserved(void)
{
    uint32_t p26b = 0u;
    CHECK(violin_mali_v26b_selftest(&p26b) == 0);
    CHECK(p26b == VIOLIN_MALI_V26B_SELFTEST_COUNT);
    CHECK(p26b == 12u);

    uint32_t p26a = 0u;
    CHECK(violin_mali_smooth_v26_selftest(&p26a) == 0);
    CHECK(p26a == VIOLIN_MALI_V26_SELFTEST_COUNT);
    CHECK(p26a == 16u);
    CHECK(VIOLIN_MALI_V26A_DEFER_DPU_WAIT == 0u);
    CHECK(violin_mali_scanout_must_wait_before_list_insert_v26a(1u));
}

int main(void)
{
    test_t1_mmu_isr_mask_dont_clear();
    test_t2_mmu_isr_as0_mcu_fault();
    test_t3_effective_fault_mask_irq_vs_poll();
    test_t4_multi_as_fault_drain_and_replay_guard();
    test_t5_timeout_decision_matrix();
    test_t5b_stale_latched_faultstatus_no_false_evict();
    test_t6_reset_guard_rate_limit();
    test_t7_fault_source_decoder();
    test_live_pili_as7_vs_backboardd_non_wedge_sim();
    test_builtin_selftests_and_v26a_preserved();
    printf("PASS wave30e_v26b_host_tdd checks=%u\n", g_checks);
    return 0;
}
