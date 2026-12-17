/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinMaliFaultRecoveryCoreV26b.h
 *
 * perf-120hz v2.6b (Wave 3.0e Mali MMU & Wedge Cure) — pure freestanding C11/C++17
 * fault-isolation, ISR mask-don't-clear, replay-guard, timeout recovery, and
 * GPU reset rate-limiter core for XringMaliCsfPerf120V26b.cpp on Xiaomi Pad 7S Pro
 * (`violin` / XRING O1 / Immortalis-G925 MC16, PAN_ARCH=13, GPU_ID=0xD8300015).
 *
 * Grounded directly in Android `avalon_r49p1-04eac0`:
 *   - `mmu/backend/mali_kbase_mmu_csf.c:297-322, 421-494` (`kbase_mmu_interrupt`):
 *     ISR masks active faulting AS bits out of `MMU_IRQ_MASK` (NEVER clears `[7:0]`
 *     in `MMU_IRQ_CLEAR` inside ISR!) and clears/unmasks ONLY AFTER `kbase_mmu_disable`
 *     + CSG termination complete.
 *   - `mmu/mali_kbase_mmu.c:3145-3179` (`kbase_mmu_disable`):
 *     `LOCK(FULL_AS) -> CACHE_CLN_INV_L2_LSC -> UNMAPPED/UPDATE -> UNLOCK`.
 *   - `csf/mali_kbase_csf.c:1765-1840, 2370-2500` & `csf/mali_kbase_csf_reset_gpu.c:285-443`:
 *     CS fault/fatal (e.g. `flt=0x69` `RESOURCE_EVICTION_TIMEOUT`) terminates the CSG,
 *     and failed CSG terminate / AS0 MCU fault / unrecoverable `blk=0x5` endpoint wedge
 *     escalates cleanly to rate-limited `GPU_SOFT_RESET` (with `HARD_RESET` fallback).
 *   - Replay guard: concurrent `doVmMap`/`doVmUnmap` on a faulted AS MUST NOT issue
 *     `AS_CMD_LOCK`/`AS_CMD_UNLOCK` before the pending fault is isolated.
 *
 * Preserves 100% of Wave 3.0d (`ViolinMaliSmoothCoreV26a.h`: P0-1, P0-2, P0-3, and
 * P0-4 AB-BA cure `VIOLIN_MALI_V26A_DEFER_DPU_WAIT == 0u`).
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_MALI_FAULT_RECOVERY_CORE_V26B_H
#define VIOLIN_MALI_FAULT_RECOVERY_CORE_V26B_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ViolinMaliSmoothCoreV26a.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_MALI_FAULT_V26B_CORE             1u
#define VIOLIN_MALI_V26B_SELFTEST_COUNT         12u

#define VIOLIN_MALI_V26B_USER_AS_MASK           0x000000FEu /* AS 1..7 page-fault bits */
#define VIOLIN_MALI_V26B_AS0_FAULT_BIT          0x00000001u /* AS 0 (MCU) page-fault bit */
#define VIOLIN_MALI_V26B_ALL_FAULT_MASK         0x000000FFu /* AS 0..7 page-fault bits */
#define VIOLIN_MALI_V26B_NON_FAULT_MASK         0xFFFF0000u /* [31:16] REQ_COMPLETE / bus bits */
#define VIOLIN_MALI_V26B_MAX_RESETS_WINDOW      4u
#define VIOLIN_MALI_V26B_RESET_WINDOW_US        60000000ULL /* 60s anti-reset-loop window */
#define VIOLIN_MALI_V26B_BLK_REASON_RES         0x5u        /* CS_STATUS_BLOCKED_REASON_RESOURCE */

typedef struct ViolinMaliAsFaultSnapshot {
    uint32_t valid;       /* 1 if captured by ISR or direct reg read */
    uint32_t fault_status;
    uint64_t fault_addr;
    uint64_t fault_extra;
    uint32_t mmu_raw;
} ViolinMaliAsFaultSnapshot;

typedef struct ViolinMaliMmuIsrPlan {
    uint32_t clear_now;        /* ONLY non-fault bits [31:16] to write to MMU_IRQ_CLEAR in ISR! */
    uint32_t mask_off_bits;    /* Active fault bits [7:0] to CLEAR from MMU_IRQ_MASK in ISR! */
    uint32_t fault_as_bits;    /* Bits [7:0] to OR into irqMmuFaultMask_ */
    bool     as0_mcu_fault;    /* True if bit 0 fired */
    bool     wake_waiters;
} ViolinMaliMmuIsrPlan;

typedef enum ViolinMaliRecoveryAction {
    VIOLIN_MALI_RECOV_NONE = 0,
    VIOLIN_MALI_RECOV_ISOLATE_AS = 1,   /* Disable AS + terminate CSG + release LRU */
    VIOLIN_MALI_RECOV_EVICT_CSG = 2,    /* CS fault/fatal (e.g. flt=0x69): disable AS + terminate CSG */
    VIOLIN_MALI_RECOV_GPU_RESET = 3,    /* Escalate to full GPU SOFT_RESET + FW reload + MCU reboot */
} ViolinMaliRecoveryAction;

typedef struct ViolinMaliResetGuard {
    uint64_t window_start_us;
    uint32_t resets_in_window;
    uint32_t total_resets;
    uint32_t suppressed_resets;
    bool     in_progress;
} ViolinMaliResetGuard;

/* =========================================================================
 * 1. ISR Mask-Don't-Clear Planner (avalon_r49p1 kbase_mmu_interrupt)
 * ========================================================================= */

static inline void violin_mali_mmu_isr_plan_v26b(
    uint32_t mmu_irq_status,
    ViolinMaliMmuIsrPlan *out)
{
    if (out == NULL) {
        return;
    }
    const uint32_t fault_bits = mmu_irq_status & VIOLIN_MALI_V26B_ALL_FAULT_MASK;
    out->fault_as_bits = fault_bits;
    out->mask_off_bits = fault_bits;
    /* Clear ONLY non-fault bits ([31:16] REQ_COMPLETE / unused upper bits) in ISR.
     * Bits [7:0] MUST remain latched in MMU_IRQ_RAWSTAT and masked in MMU_IRQ_MASK
     * until fault isolation completes (maliDisableAsLocked + CSG terminate). */
    out->clear_now = mmu_irq_status & ~VIOLIN_MALI_V26B_ALL_FAULT_MASK;
    out->as0_mcu_fault = (fault_bits & VIOLIN_MALI_V26B_AS0_FAULT_BIT) != 0u;
    out->wake_waiters = (fault_bits != 0u);
}

/* =========================================================================
 * 2. Effective Fault Mask (IRQ-Attached Latched OR Poll-Fallback RAWSTAT)
 * ========================================================================= */

static inline uint32_t violin_mali_effective_fault_mask_v26b(
    uint32_t latched_mask,
    uint32_t mmu_rawstat)
{
    return (latched_mask | (mmu_rawstat & VIOLIN_MALI_V26B_ALL_FAULT_MASK)) &
           VIOLIN_MALI_V26B_ALL_FAULT_MASK;
}

/* =========================================================================
 * 3. Concurrent VM Map/Unmap Replay Guard
 *
 * Prevents a concurrent thread's `doVmMap`/`doVmUnmap` from issuing
 * `AS_CMD_LOCK`/`AS_CMD_UNLOCK` on an AS that already has an unhandled page
 * fault (which would replay the stalled transaction in a loop).
 * ========================================================================= */

static inline bool violin_mali_as_flush_blocked_by_fault_v26b(
    uint32_t hw_as,
    uint32_t latched_mask,
    uint32_t mmu_rawstat)
{
    if (hw_as < 1u || hw_as > 7u) {
        return false;
    }
    const uint32_t eff = violin_mali_effective_fault_mask_v26b(latched_mask, mmu_rawstat);
    return (eff & (1u << hw_as)) != 0u;
}

/* =========================================================================
 * 4. Hardware-Latched AS_FAULTSTATUS Gating & Timeout Recovery Matrix
 *
 * On Mali G925, MALI_AS_FAULTSTATUS(as) remains hardware-latched across
 * UNMAPPED / UNLOCK / MMU_IRQ_CLEAR until a full GPU reset. Never act on a
 * raw AS_FAULTSTATUS register unless the corresponding AS bit is active in
 * the effective MMU fault mask (ISR-latched | MMU_IRQ_RAWSTAT[7:0]).
 * ========================================================================= */

static inline uint32_t violin_mali_active_as_fault_status_v26b(
    uint32_t hw_as,
    uint32_t raw_as_faultstatus,
    uint32_t eff_mmu_fault_mask)
{
    if (hw_as > 7u) {
        return 0u;
    }
    return ((eff_mmu_fault_mask & (1u << hw_as)) != 0u) ? raw_as_faultstatus : 0u;
}

static inline ViolinMaliRecoveryAction violin_mali_decide_timeout_recovery_v26b(
    uint32_t as_flt,
    uint32_t as0_flt,
    uint32_t cs_flt,
    uint32_t cs_fat,
    uint32_t blk_reason,
    uint32_t pending_fault_as_mask,
    bool any_other_as_faulted,
    bool csg_terminate_failed)
{
    const uint32_t pending_all = pending_fault_as_mask & VIOLIN_MALI_V26B_ALL_FAULT_MASK;
    if (as0_flt != 0u || (pending_all & VIOLIN_MALI_V26B_AS0_FAULT_BIT) != 0u || csg_terminate_failed) {
        return VIOLIN_MALI_RECOV_GPU_RESET;
    }
    if (as_flt != 0u) {
        return VIOLIN_MALI_RECOV_ISOLATE_AS;
    }
    if (cs_flt != 0u || cs_fat != 0u) {
        return VIOLIN_MALI_RECOV_EVICT_CSG;
    }
    if (blk_reason == VIOLIN_MALI_V26B_BLK_REASON_RES) {
        if ((pending_all & VIOLIN_MALI_V26B_USER_AS_MASK) != 0u || any_other_as_faulted) {
            return VIOLIN_MALI_RECOV_ISOLATE_AS;
        }
        return VIOLIN_MALI_RECOV_GPU_RESET;
    }
    return VIOLIN_MALI_RECOV_NONE;
}

/* =========================================================================
 * 5. Anti-Reset-Loop Sliding-Window Rate Limiter & Re-entrancy Guard
 * ========================================================================= */

static inline void violin_mali_reset_guard_init_v26b(ViolinMaliResetGuard *g)
{
    if (g == NULL) {
        return;
    }
    g->window_start_us = 0ULL;
    g->resets_in_window = 0u;
    g->total_resets = 0u;
    g->suppressed_resets = 0u;
    g->in_progress = false;
}

static inline bool violin_mali_reset_guard_begin_v26b(
    ViolinMaliResetGuard *g,
    uint64_t now_us)
{
    if (g == NULL) {
        return false;
    }
    if (g->in_progress) {
        g->suppressed_resets++;
        return false;
    }
    if (g->resets_in_window == 0u ||
        now_us < g->window_start_us ||
        (now_us - g->window_start_us) >= VIOLIN_MALI_V26B_RESET_WINDOW_US) {
        g->window_start_us = now_us;
        g->resets_in_window = 0u;
    }
    if (g->resets_in_window >= VIOLIN_MALI_V26B_MAX_RESETS_WINDOW) {
        g->suppressed_resets++;
        return false;
    }
    g->in_progress = true;
    g->resets_in_window++;
    g->total_resets++;
    return true;
}

static inline void violin_mali_reset_guard_end_v26b(ViolinMaliResetGuard *g)
{
    if (g == NULL) {
        return;
    }
    g->in_progress = false;
}

/* =========================================================================
 * 6. Arch 13 (Krake / G925, product_model < 14.0) AS_FAULTSTATUS Decoder
 * ========================================================================= */

static inline void violin_mali_decode_fault_source_v26b(
    uint32_t as_faultstatus,
    uint8_t *fault_code_out,
    uint8_t *access_type_out,
    uint8_t *core_id_out,
    uint8_t *utlb_id_out,
    uint8_t *ir_out)
{
    const uint32_t src = (as_faultstatus >> 16u) & 0xFFFFu;
    if (fault_code_out != NULL)  *fault_code_out  = (uint8_t)(as_faultstatus & 0xFFu);
    if (access_type_out != NULL) *access_type_out = (uint8_t)((as_faultstatus >> 8u) & 0x3u);
    if (core_id_out != NULL)     *core_id_out     = (uint8_t)((src >> 9u) & 0x7Fu);
    if (utlb_id_out != NULL)     *utlb_id_out     = (uint8_t)((src >> 8u) & 0x1u);
    if (ir_out != NULL)          *ir_out          = (uint8_t)((src >> 4u) & 0xFu);
}

/* =========================================================================
 * 7. Built-in Freestanding Boot Selftest (12/12 Deterministic Checks)
 * ========================================================================= */

static inline int violin_mali_v26b_selftest(uint32_t *passed_out)
{
    uint32_t p = 0u;

    /* 1. ISR plan: AS7 fault + non-fault bit 16 -> mask bit 7, clear ONLY bit 16 */
    {
        ViolinMaliMmuIsrPlan plan;
        violin_mali_mmu_isr_plan_v26b(0x00010080u, &plan);
        if (plan.clear_now == 0x00010000u &&
            plan.mask_off_bits == 0x00000080u &&
            plan.fault_as_bits == 0x00000080u &&
            !plan.as0_mcu_fault &&
            plan.wake_waiters &&
            (plan.clear_now & VIOLIN_MALI_V26B_ALL_FAULT_MASK) == 0u) {
            p++;
        }
    }

    /* 2. ISR plan: AS0 (MCU) fault -> as0_mcu_fault=true, clear_now=0 */
    {
        ViolinMaliMmuIsrPlan plan;
        violin_mali_mmu_isr_plan_v26b(0x00000001u, &plan);
        if (plan.clear_now == 0u &&
            plan.mask_off_bits == 0x00000001u &&
            plan.fault_as_bits == 0x00000001u &&
            plan.as0_mcu_fault &&
            plan.wake_waiters) {
            p++;
        }
    }

    /* 3. ISR plan: non-fault REQ_COMPLETE only -> clear_now=0x00800000, no wake */
    {
        ViolinMaliMmuIsrPlan plan;
        violin_mali_mmu_isr_plan_v26b(0x00800000u, &plan);
        if (plan.clear_now == 0x00800000u &&
            plan.mask_off_bits == 0u &&
            plan.fault_as_bits == 0u &&
            !plan.as0_mcu_fault &&
            !plan.wake_waiters) {
            p++;
        }
    }

    /* 4. Effective fault mask merges latched IRQ mask & poll-fallback rawstat, masks [31:8] */
    if (violin_mali_effective_fault_mask_v26b(0x00000080u, 0x00FF0000u) == 0x00000080u &&
        violin_mali_effective_fault_mask_v26b(0x00000000u, 0xFFFF0080u) == 0x00000080u &&
        violin_mali_effective_fault_mask_v26b(0x00000008u, 0x00000080u) == 0x00000088u &&
        violin_mali_effective_fault_mask_v26b(0xFFFF0000u, 0xFFFF0000u) == 0x00000000u) {
        p++;
    }

    /* 5. Concurrent VM map/unmap replay guard blocks ONLY the faulted AS */
    if (violin_mali_as_flush_blocked_by_fault_v26b(7u, 0x80u, 0u) &&
        violin_mali_as_flush_blocked_by_fault_v26b(7u, 0u, 0x80u) &&
        !violin_mali_as_flush_blocked_by_fault_v26b(1u, 0x80u, 0x80u) &&
        !violin_mali_as_flush_blocked_by_fault_v26b(0u, 0xFFu, 0xFFu) &&
        !violin_mali_as_flush_blocked_by_fault_v26b(8u, 0xFFu, 0xFFu)) {
        p++;
    }

    /* 6. Timeout decision: active AS7 fault -> ISOLATE_AS; stale latched status (effMask=0) -> NONE */
    if (violin_mali_active_as_fault_status_v26b(7u, 0x124002c3u, 0u) == 0u &&
        violin_mali_active_as_fault_status_v26b(7u, 0x124002c3u, 0x80u) == 0x124002c3u &&
        violin_mali_active_as_fault_status_v26b(0u, 0xC3u, 0u) == 0u &&
        violin_mali_active_as_fault_status_v26b(0u, 0xC3u, 0x01u) == 0xC3u &&
        violin_mali_decide_timeout_recovery_v26b(
            violin_mali_active_as_fault_status_v26b(7u, 0x124002c3u, 0x80u),
            0u, 0u, 0u, 0u, 0x80u, false, false) == VIOLIN_MALI_RECOV_ISOLATE_AS &&
        violin_mali_decide_timeout_recovery_v26b(
            violin_mali_active_as_fault_status_v26b(7u, 0x124002c3u, 0u),
            violin_mali_active_as_fault_status_v26b(0u, 0xC3u, 0u),
            0u, 0u, 0x1u, 0u, false, false) == VIOLIN_MALI_RECOV_NONE) {
        p++;
    }

    /* 7. Timeout decision: live GROUP_FAULT cs_flt=0x69 (RESOURCE_EVICTION_TIMEOUT) -> EVICT_CSG */
    if (violin_mali_decide_timeout_recovery_v26b(0u, 0u, 0x69u, 0u, 0x5u, 0u, false, false) ==
        VIOLIN_MALI_RECOV_EVICT_CSG) {
        p++;
    }

    /* 8. Timeout decision: live backboardd blk=0x5 with peer fault -> ISOLATE_AS first */
    if (violin_mali_decide_timeout_recovery_v26b(0u, 0u, 0u, 0u, 0x5u, 0x80u, false, false) ==
            VIOLIN_MALI_RECOV_ISOLATE_AS &&
        violin_mali_decide_timeout_recovery_v26b(0u, 0u, 0u, 0u, 0x5u, 0u, true, false) ==
            VIOLIN_MALI_RECOV_ISOLATE_AS) {
        p++;
    }

    /* 9. Timeout decision: pure blk=0x5 wedge OR as0_flt!=0 OR csg_terminate_failed -> GPU_RESET */
    if (violin_mali_decide_timeout_recovery_v26b(0u, 0u, 0u, 0u, 0x5u, 0u, false, false) ==
            VIOLIN_MALI_RECOV_GPU_RESET &&
        violin_mali_decide_timeout_recovery_v26b(0u, 0xC3u, 0u, 0u, 0u, 0u, false, false) ==
            VIOLIN_MALI_RECOV_GPU_RESET &&
        violin_mali_decide_timeout_recovery_v26b(0x124002c3u, 0u, 0u, 0u, 0u, 0x80u, false, true) ==
            VIOLIN_MALI_RECOV_GPU_RESET &&
        violin_mali_decide_timeout_recovery_v26b(0u, 0u, 0u, 0u, 0u, 0u, false, false) ==
            VIOLIN_MALI_RECOV_NONE) {
        p++;
    }

    /* 10. Reset guard: re-entrancy blocked + 4 resets/60s allowed, 5th suppressed */
    {
        ViolinMaliResetGuard g;
        violin_mali_reset_guard_init_v26b(&g);
        bool ok = violin_mali_reset_guard_begin_v26b(&g, 1000000ULL);
        ok = ok && !violin_mali_reset_guard_begin_v26b(&g, 1000100ULL); /* re-entrant */
        violin_mali_reset_guard_end_v26b(&g);
        for (uint32_t i = 0u; i < 3u; ++i) {
            ok = ok && violin_mali_reset_guard_begin_v26b(&g, 2000000ULL + (uint64_t)i * 1000000ULL);
            violin_mali_reset_guard_end_v26b(&g);
        }
        /* 5th within 60s must be suppressed */
        ok = ok && !violin_mali_reset_guard_begin_v26b(&g, 10000000ULL);
        if (ok && g.total_resets == 4u && g.suppressed_resets == 2u && !g.in_progress) {
            p++;
        }
    }

    /* 11. Reset guard: window re-opens after >= 60s */
    {
        ViolinMaliResetGuard g;
        violin_mali_reset_guard_init_v26b(&g);
        bool ok = true;
        for (uint32_t i = 0u; i < VIOLIN_MALI_V26B_MAX_RESETS_WINDOW; ++i) {
            ok = ok && violin_mali_reset_guard_begin_v26b(&g, 5000000ULL + (uint64_t)i * 1000ULL);
            violin_mali_reset_guard_end_v26b(&g);
        }
        ok = ok && !violin_mali_reset_guard_begin_v26b(&g, 5000000ULL + VIOLIN_MALI_V26B_RESET_WINDOW_US - 1ULL);
        ok = ok && violin_mali_reset_guard_begin_v26b(&g, 5000000ULL + VIOLIN_MALI_V26B_RESET_WINDOW_US);
        violin_mali_reset_guard_end_v26b(&g);
        if (ok && g.total_resets == 5u && g.resets_in_window == 1u && g.suppressed_resets == 1u) {
            p++;
        }
    }

    /* 12. Arch 13 fault source decoder matches live PiliNative[746] 0x124002c3 + v26a AB-BA preserved */
    {
        uint8_t code = 0u, acc = 0u, core = 0u, utlb = 0u, ir = 0u;
        violin_mali_decode_fault_source_v26b(0x124002c3u, &code, &acc, &core, &utlb, &ir);
        if (code == 0xC3u && acc == 2u && core == 9u && utlb == 0u && ir == 4u &&
            VIOLIN_MALI_V26A_DEFER_DPU_WAIT == 0u &&
            !violin_mali_scanout_defer_dpu_wait_v26(1u)) {
            p++;
        }
    }

    if (passed_out != NULL) {
        *passed_out = p;
    }
    return (p == VIOLIN_MALI_V26B_SELFTEST_COUNT) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_MALI_FAULT_RECOVERY_CORE_V26B_H */
