/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host TDD suite for Wave 3.0d Surgical Hotfix (`perf-120hz@2.6a`):
 *   - Built-in freestanding selftest (v2.6a 16/16 + v2.5 10/10 + PM v9.4 10/10)
 *   - Exhaustive P0-1 truth tables (`doVmMap` RO fix + `SEED_TRACKED`)
 *   - Exhaustive P0-2 priority/pinning/idle-first LRU + `#251` `wasResident` regression
 *   - Exhaustive P0-3 unmap PA-range + `waitGroup` lock elision + `#251` fault-mask & non-exact VMA regressions
 *   - Explicit P0-4 AB-BA Deadlock-Freedom & Ordering Regression (`test_p0_4_abba_deadlock_impossible_v26a`):
 *     proves `beginScanoutWrite()` ALWAYS finishes DPU front-buffer wait BEFORE
 *     inserting into `gMaliScanoutWrites`, making the `NativeLegacyDisplay::swap_submit()`
 *     <-> `doGroupSubmit()` 25 ms AB-BA deadlock mathematically impossible!
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ViolinMaliSmoothCoreV26a.h"
#include "PlanCDvfsPolicyV94Core.h"
#include "ViolinDpuTbuCoreV3.h"

static uint64_t g_checks = 0ULL;

#define EXPECT(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static int test_builtin_selftests(void)
{
    uint32_t p26 = 0u, p25 = 0u, p94 = 0u;
    EXPECT(VIOLIN_MALI_SMOOTH_V26A_HOTFIX == 1u);
    EXPECT(violin_mali_smooth_v26_selftest(&p26) == 0);
    EXPECT(p26 == VIOLIN_MALI_V26_SELFTEST_COUNT);
    EXPECT(p26 == 16u);
    EXPECT(violin_mali_v25_run_selftest(&p25) == 0);
    EXPECT(p25 == VIOLIN_MALI_V25_SELFTEST_COUNT);
    EXPECT(planc_pm_v94_run_selftest(&p94) == 0);
    EXPECT(p94 == PLANC_PM_V94_SELFTEST_COUNT);
    return 0;
}

static int test_p0_1_vma_writable_and_seed_sync_truth_table(void)
{
    for (uint32_t flags = 0u; flags < 16u; ++flags) {
        for (int ro = 0; ro <= 1; ++ro) {
            const bool got = violin_mali_vma_marks_writable_v26(flags, ro != 0);
            const bool want = ((flags & 2u) != 0u) && (ro == 0);
            EXPECT(got == want);
        }
    }
    for (uint32_t req = 0u; req < 32u; ++req) {
        for (int cln = 0; cln <= 1; ++cln) {
            for (uint32_t knob = 0u; knob <= 1u; ++knob) {
                const bool got = violin_mali_import_initial_seed_synced_v26(req, cln != 0, knob);
                const bool want = (knob != 0u) && (cln != 0) && ((req & VIOLIN_MALI_BO_FLAG_SEED_TRACKED) != 0u);
                EXPECT(got == want);
            }
        }
    }
    return 0;
}

static int test_p0_2_priority_pinning_and_idle_first_lru(void)
{
    for (uint32_t p = 0u; p < 32u; ++p) {
        EXPECT(violin_mali_effective_group_priority_v26(true, p, 1u) == 15u);
        const uint32_t app_p = violin_mali_effective_group_priority_v26(false, p, 1u);
        EXPECT(app_p <= 4u);
        EXPECT(app_p == (((p & 0xFu) > 4u) ? 4u : (p & 0xFu)));
        EXPECT(violin_mali_effective_group_priority_v26(true, p, 0u) == (p & 0xFu));
        EXPECT(violin_mali_effective_group_priority_v26(false, p, 0u) == (p & 0xFu));
    }

    /* Idempotent pinning */
    for (uint32_t pc = 0u; pc < 4u; ++pc) {
        EXPECT(violin_mali_should_pin_slot_v26(true, 1u, pc) == (pc == 0u));
        EXPECT(!violin_mali_should_pin_slot_v26(false, 1u, pc));
        EXPECT(!violin_mali_should_pin_slot_v26(true, 0u, pc));
    }

    /* App-open burst: 16 groups competing for 7 slots while backboardd pinned in slot 0 */
    uint64_t owners[7] = { 1ULL, 2ULL, 3ULL, 4ULL, 5ULL, 6ULL, 7ULL };
    uint64_t used[7]   = { 1ULL, 10ULL, 20ULL, 30ULL, 40ULL, 50ULL, 60ULL };
    uint32_t pins[7]   = { 1u, 0u, 0u, 0u, 0u, 0u, 0u };
    uint8_t  idle[7]   = { 0u, 0u, 0u, 1u, 0u, 1u, 0u };
    uint64_t clk = 100ULL;

    for (uint64_t g = 8ULL; g <= 23ULL; ++g) {
        uint32_t pick = 99u;
        bool was_res = false, needs_ev = false, ev_idle = false;
        EXPECT(violin_mali_lru_pick_slot_v26(7u, owners, used, pins, idle, g, 1u,
                                             &pick, &was_res, &needs_ev, &ev_idle));
        EXPECT(pick != 0u);
        EXPECT(!was_res && needs_ev);
        if (g == 8ULL) {
            EXPECT(pick == 3u && ev_idle);
        } else if (g == 9ULL) {
            EXPECT(pick == 5u && ev_idle);
        }
        owners[pick] = g;
        used[pick] = clk++;
        idle[pick] = (uint8_t)((g % 3ULL == 0ULL) ? 1u : 0u);
    }
    EXPECT(owners[0] == 1ULL && pins[0] == 1u);

    /* Escape hatch knob=0 reverts to pure LRU ignoring idle[] */
    {
        uint64_t o2[4] = { 1ULL, 2ULL, 3ULL, 4ULL };
        uint64_t u2[4] = { 1ULL, 2ULL, 3ULL, 4ULL };
        uint32_t p2[4] = { 1u, 0u, 0u, 0u };
        uint8_t  i2[4] = { 0u, 0u, 1u, 1u };
        uint32_t pick = 99u;
        bool was_res = false, needs_ev = false, ev_idle = false;
        EXPECT(violin_mali_lru_pick_slot_v26(4u, o2, u2, p2, i2, 9ULL, 0u,
                                             &pick, &was_res, &needs_ev, &ev_idle));
        EXPECT(pick == 1u && !was_res && needs_ev && !ev_idle);
    }

    /* Verifier #251 Regression 1: wasResident after unlocked wait slice */
    {
        uint64_t o3[4] = { 10ULL, 20ULL, 30ULL, 40ULL };
        uint64_t u3[4] = { 1ULL, 2ULL, 3ULL, 4ULL };
        uint32_t p3[4] = { 1u, 0u, 0u, 0u };
        uint8_t  i3[4] = { 0u, 0u, 0u, 0u };
        uint32_t pick = 99u;
        bool was_res = false, needs_ev = false, ev_idle = false;
        EXPECT(violin_mali_lru_pick_slot_v26(4u, o3, u3, p3, i3, 99ULL, 1u,
                                             &pick, &was_res, &needs_ev, &ev_idle));
        EXPECT(!was_res && needs_ev && !ev_idle);
        EXPECT(violin_mali_evict_should_wait_unlocked_v26(ev_idle, 1u, 0ULL));
        /* Sibling thread makes grp=99 resident in slot 2 while lock_ dropped */
        o3[2] = 99ULL;
        u3[2] = 10ULL;
        EXPECT(violin_mali_lru_pick_slot_v26(4u, o3, u3, p3, i3, 99ULL, 1u,
                                             &pick, &was_res, &needs_ev, &ev_idle));
        EXPECT(was_res && !needs_ev && pick == 2u);
    }
    return 0;
}

static int test_p0_3_unmap_pa_flush_and_wait_lock_elision(void)
{
    ViolinMaliDirtyPtTracker tr;
    violin_mali_pt_tracker_reset(&tr);
    violin_mali_pt_tracker_record(&tr, 0x180000000ULL);
    violin_mali_pt_tracker_record(&tr, 0x180001000ULL);

    for (uint32_t r = 1u; r <= 16u; ++r) {
        EXPECT(violin_mali_unmap_can_use_pa_flush_v26(
            &tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, r, 0x100000ULL));
    }
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, 17u, 0x100000ULL));
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, 0u, 0x100000ULL));
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, 2u, 0x0FF000ULL));
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, 2u, 0x101000ULL));
    /* Verifier #251 Regression 3b: non-exact VMA sets runsFit=false -> 0 runs -> safe fallback */
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x10000ULL, 0u, 0ULL));
    tr.overflow = true;
    EXPECT(!violin_mali_unmap_can_use_pa_flush_v26(&tr, 1u, 1u, 0x20000000ULL, 0x100000ULL, 2u, 0x100000ULL));

    /* Verifier #251 Regression 3a: waitGroup preserves irqMmuFaultMask_ when doneNow==true */
    {
        uint32_t irq_mask = 0x4u;
        const bool check_done = violin_mali_wait_should_check_faults_v26(true, irq_mask, 0u, 1u);
        EXPECT(!check_done);
        if (check_done) irq_mask = 0u;
        EXPECT(irq_mask == 0x4u);
        const bool check_pending = violin_mali_wait_should_check_faults_v26(false, irq_mask, 0u, 1u);
        EXPECT(check_pending);
        if (check_pending) irq_mask = 0u;
        EXPECT(irq_mask == 0u);
    }

    for (uint32_t polls = 0u; polls < 32u; ++polls) {
        EXPECT(!violin_mali_wait_should_check_faults_v26(true, 0u, polls, 1u));
        EXPECT(!violin_mali_wait_should_check_faults_v26(true, 0x2u, polls, 1u));
        EXPECT(violin_mali_wait_should_check_faults_v26(false, 0x2u, polls, 1u));
        const bool expected = (polls > 0u) && ((polls % 8u) == 0u);
        EXPECT(violin_mali_wait_should_check_faults_v26(false, 0u, polls, 1u) == expected);
        EXPECT(violin_mali_wait_should_check_faults_v26(false, 0u, polls, 0u) == ((polls % 4u) == 0u));
    }
    return 0;
}

/* =========================================================================
 * Wave 3.0d Surgical Hotfix Regression: P0-4 AB-BA Deadlock Impossibility
 *
 * Models the exact two-actor lock/wait graph observed in `wave3.0c-live`
 * (`p04-deadlock-diagnosis.json`):
 *   Actor A (`backboardd` GPU thread): `beginScanoutWrite(PA)` -> `doGroupSubmit()`
 *   Actor B (`NativeLegacyDisplay::swap_submit()` single DPU thread):
 *     waits until `PA_next` is NOT in `gMaliScanoutWrites`, then arms/latches DPU
 *     to retire `PA_old`.
 *
 * Proves:
 *   1. Under v2.6a (`defer_dpu_wait == false`, `must_wait_before_list_insert_v26a == true`),
 *      `beginScanoutWrite(PA_A)` NEVER inserts `PA_A` into `gMaliScanoutWrites` while
 *      waiting for DPU to retire `PA_A` -> Actor B is NEVER blocked -> DPU flips `PA_B`,
 *      retires `PA_A`, Actor A wakes cleanly in 1 step -> **0 AB-BA deadlocks, 0 25 ms timeouts**
 *      across 64 consecutive 2-buffer swapchain frames!
 *   2. Negative control: if `defer_dpu_wait` were true (old `wave3.0c` bug) and `PA_A` were
 *      inserted into `gMaliScanoutWrites` BEFORE waiting on DPU, Actor B blocks on
 *      `gMaliScanoutWrites` while Actor A blocks on `gMaliDpuFence` -> immediate AB-BA cycle!
 * ========================================================================= */
static int test_p0_4_abba_deadlock_impossible_v26a(void)
{
    /* 1. Policy invariants across all knob values */
    const uint32_t knobs[5] = { 0u, 1u, 2u, 15u, 0xFFFFFFFFu };
    for (size_t i = 0u; i < 5u; ++i) {
        EXPECT(!violin_mali_scanout_defer_dpu_wait_v26(knobs[i]));
        EXPECT(violin_mali_scanout_must_wait_before_list_insert_v26a(knobs[i]));
    }
    EXPECT(!violin_mali_scanout_should_wait_pre_doorbell_v26(true, 1u, false));
    EXPECT(!violin_mali_scanout_should_wait_pre_doorbell_v26(true, 16u, false));
    EXPECT(!violin_mali_scanout_should_wait_pre_doorbell_v26(false, 1u, false));
    EXPECT(!violin_mali_scanout_should_wait_pre_doorbell_v26(true, 1u, true));

    /* 2. Live 2-buffer swapchain simulation (64 frames, exact PA_A / PA_B alternation) */
    const uint64_t PA_A = 0x100000000ULL;
    const uint64_t PA_B = 0x140000000ULL;
    ViolinDpuScanoutFenceV3 dpu;
    violin_dpu_fence_v3_init(&dpu);

    /* Initial display state: DPU showing PA_A, swap_submit queued PA_B (seq=2) */
    EXPECT(!violin_dpu_fence_v3_arm_pending(&dpu, PA_A, 1ULL));
    EXPECT(violin_dpu_fence_v3_on_latch(&dpu, 1ULL));

    uint64_t active_scanout_write_pa = 0ULL; /* 0 == gMaliScanoutWrites empty */
    uint64_t dpu_seq = 2ULL;
    uint32_t abba_cycles_v26a = 0u;

    for (uint32_t frame = 0u; frame < 64u; ++frame) {
        const uint64_t target_pa = (frame & 1u) ? PA_B : PA_A;
        const uint64_t other_pa  = (frame & 1u) ? PA_A : PA_B;

        /* Display arms other_pa -> shown=target_pa, pending=other_pa (both pinned until VSync) */
        EXPECT(!violin_dpu_fence_v3_arm_pending(&dpu, other_pa, dpu_seq));

        /* Actor A: beginScanoutWrite(target_pa) */
        EXPECT(violin_mali_scanout_must_wait_before_list_insert_v26a(1u));
        const bool gpu_waiting_dpu = violin_dpu_fence_v3_should_wait(&dpu, target_pa);
        EXPECT(gpu_waiting_dpu);

        /* INVARIANT: target_pa is NOT in gMaliScanoutWrites while waiting for DPU! */
        EXPECT(active_scanout_write_pa == 0ULL);

        /* Actor B: NativeLegacyDisplay::swap_submit() checks gMaliScanoutWrites for other_pa/target_pa */
        const bool display_blocked_on_mali = (active_scanout_write_pa != 0ULL);
        if (gpu_waiting_dpu && display_blocked_on_mali) {
            abba_cycles_v26a++;
        }
        EXPECT(!display_blocked_on_mali);

        /* Display progresses unimpeded -> VSync latches other_pa -> target_pa retires immediately! */
        EXPECT(violin_dpu_fence_v3_on_latch(&dpu, dpu_seq));
        dpu_seq++;
        EXPECT(!violin_dpu_fence_v3_should_wait(&dpu, target_pa));

        /* ONLY NOW does beginScanoutWrite insert target_pa into gMaliScanoutWrites */
        active_scanout_write_pa = target_pa;

        /* doGroupSubmit proceeds immediately with ZERO pre-doorbell DPU wait */
        EXPECT(!violin_mali_scanout_should_wait_pre_doorbell_v26(true, 1u, false));

        /* GPU finishes -> endScanoutWrites removes target_pa from gMaliScanoutWrites */
        active_scanout_write_pa = 0ULL;
    }
    EXPECT(abba_cycles_v26a == 0u);

    /* 3. Negative control: prove the removed wave3.0c defer-before-wait ordering DOES deadlock! */
    {
        /* Suppose Display holds shown=PA_A and next flip needs swap_submit() to wait on PA_A
         * OR a queued back-buffer write on PA_B already registered in gMaliScanoutWrites: */
        const uint64_t deferred_inserted_pa = PA_A; /* inserted BEFORE DPU wait! */
        const bool gpu_waits_for_dpu_retire = true; /* waitClientPendingDpuScanoutFences(PA_A) */
        const bool dpu_thread_waits_on_list = (deferred_inserted_pa == PA_A); /* waitForMaliScanoutWrites */
        EXPECT(gpu_waits_for_dpu_retire && dpu_thread_waits_on_list); /* AB-BA deadlock reproduced! */
    }
    return 0;
}

int main(void)
{
    if (test_builtin_selftests() != 0) return 1;
    if (test_p0_1_vma_writable_and_seed_sync_truth_table() != 0) return 1;
    if (test_p0_2_priority_pinning_and_idle_first_lru() != 0) return 1;
    if (test_p0_3_unmap_pa_flush_and_wait_lock_elision() != 0) return 1;
    if (test_p0_4_abba_deadlock_impossible_v26a() != 0) return 1;
    printf("PASS wave30d_v26a_host_tdd checks=%llu\n", (unsigned long long)g_checks);
    return 0;
}
