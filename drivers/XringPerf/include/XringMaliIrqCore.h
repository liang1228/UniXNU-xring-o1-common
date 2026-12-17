/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMaliIrqCore.h — Freestanding Pure C11 State Machine for XRING O1
 * Immortalis-G925 MC16 (Mali CSF Arch v13) Hardware Interrupt Engine
 * (Plan C Module 2: mali-csf-irq).
 *
 * Verified hardware contracts:
 *   - source/UniXNU-xring-o1-common/dts/xring-o1.dtsi:398-406:
 *       JOB = GIC_SPI 438 -> INTID 470 (level-high)
 *       MMU = GIC_SPI 439 -> INTID 471 (level-high)
 *       GPU = GIC_SPI 440 -> INTID 472 (level-high)
 *   - references/violin-v-oss/.../avalon_r49p1-04eac0/csf/mali_kbase_csf.c:2760-3270:
 *       JOB_IRQ_CLEAR + dmb osh MUST execute BEFORE reading CSG shared memory;
 *       CSG_REQ_SYNC_UPDATE = BIT(28), CSG_REQ_IDLE = BIT(29), PROGRESS_TIMER = BIT(31).
 *   - PRJ-064: GPU_IRQ_MASK MUST NEVER set BIT(18) (DOORBELL_MIRROR); fixed 0x00080503.
 *   - PRJ-066: MMU_IRQ_MASK = 0x0000FFFF (bits [31:16] are non-fault REQ_COMPLETE).
 */
#ifndef XRING_MALI_IRQ_CORE_H
#define XRING_MALI_IRQ_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_MALI_GIC_SPI_JOB            438u
#define XRING_MALI_GIC_SPI_MMU            439u
#define XRING_MALI_GIC_SPI_GPU            440u

#define XRING_MALI_INTID_JOB              470u
#define XRING_MALI_INTID_MMU              471u
#define XRING_MALI_INTID_GPU              472u

#define XRING_MALI_GPU_IRQ_SAFE_MASK      0x00080503u /* PRJ-064: BIT(18) strictly 0 */
#define XRING_MALI_GPU_IRQ_FORBIDDEN_BIT  (1u << 18)  /* DOORBELL_MIRROR */
#define XRING_MALI_MMU_IRQ_FAULT_MASK     0x0000FFFFu /* PRJ-066: [15:0] faults only */
#define XRING_MALI_JOB_IRQ_GLOBAL_BIT     (1u << 31)
#define XRING_MALI_JOB_IRQ_CSG_MASK       0x7FFFFFFFu

#define XRING_MALI_CSG_REQ_SYNC_UPDATE    (1u << 28)  /* avalon_r49p1 CSG_REQ_SYNC_UPDATE_SHIFT */
#define XRING_MALI_CSG_REQ_IDLE           (1u << 29)  /* avalon_r49p1 CSG_REQ_IDLE_SHIFT */
#define XRING_MALI_CSG_REQ_PROG_TIMER     (1u << 31)  /* avalon_r49p1 CSG_REQ_PROGRESS_TIMER_EVENT_SHIFT */
#define XRING_MALI_CSG_EVENT_ACK_MASK     (XRING_MALI_CSG_REQ_SYNC_UPDATE | \
                                           XRING_MALI_CSG_REQ_IDLE | \
                                           XRING_MALI_CSG_REQ_PROG_TIMER)

#define XRING_MALI_IRQ_ZERO_STORM_LIMIT   1024u
#define XRING_MALI_IRQ_WIN_STORM_LIMIT    4096u       /* max IRQs per 50 ms window */
#define XRING_MALI_IRQ_DEFAULT_WIN_TICKS  1200000ULL  /* 50 ms @ 24 MHz */
#define XRING_MALI_HYBRID_SPIN_US         60u         /* short spin before IRQ thread_block */
#define XRING_MALI_IRQ_SLICE_MS           4u          /* safety wake slice in IRQ wait */
#define XRING_MALI_IRQ_SELFTEST_COUNT     10u

typedef enum {
    XRING_MALI_WAIT_SPIN  = 0,
    XRING_MALI_WAIT_BLOCK = 1,
    XRING_MALI_WAIT_POLL  = 2,
} xring_mali_wait_mode_t;

typedef struct XringMaliIrqState {
    uint64_t job_irqs;
    uint64_t mmu_irqs;
    uint64_t gpu_irqs;
    uint64_t sync_updates;
    uint64_t idle_events;
    uint64_t mmu_fault_irqs;
    uint64_t wake_signals;
    uint64_t win_start_ticks;
    uint64_t win_span_ticks;
    uint32_t win_irqs;
    uint32_t zero_status_irqs;
    uint32_t storm_fallbacks;
    bool     storm_tripped;
} XringMaliIrqState;

static inline void xring_mali_irq_init(XringMaliIrqState *st, uint64_t win_span_ticks)
{
    if (!st) return;
    st->job_irqs = 0ULL;
    st->mmu_irqs = 0ULL;
    st->gpu_irqs = 0ULL;
    st->sync_updates = 0ULL;
    st->idle_events = 0ULL;
    st->mmu_fault_irqs = 0ULL;
    st->wake_signals = 0ULL;
    st->win_start_ticks = 0ULL;
    st->win_span_ticks = (win_span_ticks != 0ULL)
        ? win_span_ticks
        : XRING_MALI_IRQ_DEFAULT_WIN_TICKS;
    st->win_irqs = 0u;
    st->zero_status_irqs = 0u;
    st->storm_fallbacks = 0u;
    st->storm_tripped = false;
}

static inline bool xring_mali_irq_check_window_storm(
    XringMaliIrqState *st,
    uint64_t now_ticks,
    bool *trip_storm_out)
{
    if (!st || st->win_span_ticks == 0ULL) {
        return false;
    }
    if (st->win_start_ticks == 0ULL ||
        now_ticks < st->win_start_ticks ||
        (now_ticks - st->win_start_ticks) >= st->win_span_ticks) {
        st->win_start_ticks = now_ticks;
        st->win_irqs = 1u;
        return false;
    }
    st->win_irqs++;
    if (!st->storm_tripped && st->win_irqs >= XRING_MALI_IRQ_WIN_STORM_LIMIT) {
        st->storm_tripped = true;
        st->storm_fallbacks++;
        if (trip_storm_out) *trip_storm_out = true;
        return true;
    }
    return st->storm_tripped;
}

static inline void xring_mali_irq_process_job(
    XringMaliIrqState *st,
    uint32_t job_irq_status,
    uint32_t max_groups,
    uint64_t now_ticks,
    uint32_t *clear_mask_out,
    uint32_t *csg_scan_mask_out,
    bool *glb_event_out,
    bool *trip_storm_out)
{
    if (clear_mask_out) *clear_mask_out = 0u;
    if (csg_scan_mask_out) *csg_scan_mask_out = 0u;
    if (glb_event_out) *glb_event_out = false;
    if (trip_storm_out) *trip_storm_out = false;
    if (!st) return;

    if (clear_mask_out) *clear_mask_out = job_irq_status;

    if (xring_mali_irq_check_window_storm(st, now_ticks, trip_storm_out)) {
        return;
    }

    if (job_irq_status == 0u) {
        st->zero_status_irqs++;
        if (!st->storm_tripped && st->zero_status_irqs >= XRING_MALI_IRQ_ZERO_STORM_LIMIT) {
            st->storm_tripped = true;
            st->storm_fallbacks++;
            if (trip_storm_out) *trip_storm_out = true;
        }
        return;
    }

    st->zero_status_irqs = 0u;
    st->job_irqs++;

    uint32_t group_mask = (max_groups >= 31u) ? XRING_MALI_JOB_IRQ_CSG_MASK
                        : ((max_groups == 0u) ? 0u : ((1u << max_groups) - 1u));
    if (csg_scan_mask_out) {
        *csg_scan_mask_out = job_irq_status & group_mask;
    }
    if (glb_event_out) {
        *glb_event_out = ((job_irq_status & XRING_MALI_JOB_IRQ_GLOBAL_BIT) != 0u);
    }
}

/*
 * Pure C helper for avalon_r49p1 CSG event acknowledgment:
 *   - Copies CSG_OUT_IRQ_REQ -> CSG_IN_IRQ_ACK.
 *   - Syncs ONLY event toggle bits (SYNC_UPDATE | IDLE | PROGRESS_TIMER) from CSG_ACK
 *     into CSG_REQ, strictly preserving CSG_STATE[2:0] and EP_CFG[4] owned by host threads!
 */
static inline void xring_mali_csg_ack_events(
    XringMaliIrqState *st,
    uint32_t csg_req,
    uint32_t csg_ack,
    uint32_t irq_req,
    uint32_t irq_ack,
    uint32_t *next_csg_req_out,
    uint32_t *next_irq_ack_out,
    bool *need_wake_out)
{
    uint32_t diff = (csg_req ^ csg_ack) & XRING_MALI_CSG_EVENT_ACK_MASK;
    uint32_t next_req = (csg_req & ~XRING_MALI_CSG_EVENT_ACK_MASK) |
                        (csg_ack & XRING_MALI_CSG_EVENT_ACK_MASK);
    bool sync_hit = ((diff & XRING_MALI_CSG_REQ_SYNC_UPDATE) != 0u);
    bool idle_hit = ((diff & XRING_MALI_CSG_REQ_IDLE) != 0u);
    bool cs_irq_hit = (irq_req != irq_ack);

    if (st) {
        if (sync_hit) st->sync_updates++;
        if (idle_hit) st->idle_events++;
    }
    if (next_csg_req_out) *next_csg_req_out = next_req;
    if (next_irq_ack_out) *next_irq_ack_out = irq_req;
    if (need_wake_out) *need_wake_out = (sync_hit || idle_hit || cs_irq_hit || (diff != 0u));
}

static inline void xring_mali_irq_process_mmu(
    XringMaliIrqState *st,
    uint32_t mmu_irq_status,
    uint64_t now_ticks,
    uint32_t *clear_mask_out,
    uint32_t *fault_as_mask_out,
    bool *trip_storm_out)
{
    if (clear_mask_out) *clear_mask_out = 0u;
    if (fault_as_mask_out) *fault_as_mask_out = 0u;
    if (trip_storm_out) *trip_storm_out = false;
    if (!st) return;

    /* PRJ-066: Clear status bits, but ONLY [15:0] are real AS page faults */
    if (clear_mask_out) *clear_mask_out = mmu_irq_status;

    if (xring_mali_irq_check_window_storm(st, now_ticks, trip_storm_out)) {
        return;
    }

    if (mmu_irq_status == 0u) {
        st->zero_status_irqs++;
        if (!st->storm_tripped && st->zero_status_irqs >= XRING_MALI_IRQ_ZERO_STORM_LIMIT) {
            st->storm_tripped = true;
            st->storm_fallbacks++;
            if (trip_storm_out) *trip_storm_out = true;
        }
        return;
    }

    st->zero_status_irqs = 0u;
    st->mmu_irqs++;
    uint32_t faults = mmu_irq_status & XRING_MALI_MMU_IRQ_FAULT_MASK;
    if (faults != 0u) {
        st->mmu_fault_irqs++;
    }
    if (fault_as_mask_out) *fault_as_mask_out = faults;
}

static inline void xring_mali_irq_process_gpu(
    XringMaliIrqState *st,
    uint32_t gpu_irq_status,
    uint64_t now_ticks,
    uint32_t *clear_mask_out,
    bool *trip_storm_out)
{
    if (clear_mask_out) *clear_mask_out = 0u;
    if (trip_storm_out) *trip_storm_out = false;
    if (!st) return;

    /* PRJ-064: Never include BIT(18) DOORBELL_MIRROR */
    uint32_t handled = gpu_irq_status & XRING_MALI_GPU_IRQ_SAFE_MASK;
    if (clear_mask_out) *clear_mask_out = handled;

    if (xring_mali_irq_check_window_storm(st, now_ticks, trip_storm_out)) {
        return;
    }

    if (handled == 0u) {
        st->zero_status_irqs++;
        if (!st->storm_tripped && st->zero_status_irqs >= XRING_MALI_IRQ_ZERO_STORM_LIMIT) {
            st->storm_tripped = true;
            st->storm_fallbacks++;
            if (trip_storm_out) *trip_storm_out = true;
        }
        return;
    }

    st->zero_status_irqs = 0u;
    st->gpu_irqs++;
}

static inline xring_mali_wait_mode_t xring_mali_select_wait_mode(
    bool irq_active,
    uint64_t elapsed_us)
{
    if (irq_active) {
        return (elapsed_us < (uint64_t)XRING_MALI_HYBRID_SPIN_US)
            ? XRING_MALI_WAIT_SPIN
            : XRING_MALI_WAIT_BLOCK;
    }
    return (elapsed_us < 500ULL) ? XRING_MALI_WAIT_SPIN : XRING_MALI_WAIT_POLL;
}

/* ---------- 10-Check Freestanding Self-Test ---------- */

static inline int xring_mali_irq_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Exact XRING O1 INTIDs & PRJ-064/PRJ-066 masks */
    if (XRING_MALI_INTID_JOB == 470u &&
        XRING_MALI_INTID_MMU == 471u &&
        XRING_MALI_INTID_GPU == 472u &&
        XRING_MALI_GPU_IRQ_SAFE_MASK == 0x00080503u &&
        (XRING_MALI_GPU_IRQ_SAFE_MASK & XRING_MALI_GPU_IRQ_FORBIDDEN_BIT) == 0u &&
        XRING_MALI_MMU_IRQ_FAULT_MASK == 0x0000FFFFu) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. JOB IRQ processing splits CSG mask (< max_groups) and GLOBAL_IF cleanly */
    XringMaliIrqState st;
    xring_mali_irq_init(&st, XRING_MALI_IRQ_DEFAULT_WIN_TICKS);
    {
        uint32_t clr = 0u, scan = 0u;
        bool glb = false, storm = false;
        xring_mali_irq_process_job(&st, 0x80000105u, 8u, 10000ULL, &clr, &scan, &glb, &storm);
        if (clr == 0x80000105u && scan == 0x05u && glb && !storm && st.job_irqs == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. CSG SYNC_UPDATE (BIT 28) ack preserves CSG_STATE[2:0] & EP_CFG[4] */
    {
        uint32_t req = 0x00000011u; /* START(1) | EP_CFG(1<<4) */
        uint32_t ack = req | XRING_MALI_CSG_REQ_SYNC_UPDATE;
        uint32_t nreq = 0u, niack = 0u;
        bool wake = false;
        xring_mali_csg_ack_events(&st, req, ack, 0x03u, 0x00u, &nreq, &niack, &wake);
        if (nreq == (req | XRING_MALI_CSG_REQ_SYNC_UPDATE) &&
            (nreq & 0x1Fu) == (req & 0x1Fu) &&
            niack == 0x03u && wake && st.sync_updates == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. CSG IDLE (BIT 29) toggle clears cleanly without touching state bits */
    {
        uint32_t req = 0x20000001u; /* IDLE=1, STATE=START */
        uint32_t ack = 0x00000001u; /* IDLE toggled 1->0 */
        uint32_t nreq = 0u, niack = 0u;
        bool wake = false;
        xring_mali_csg_ack_events(&st, req, ack, 0u, 0u, &nreq, &niack, &wake);
        if (nreq == 0x00000001u && wake && st.idle_events == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. No-op CSG state (req==ack && irq_req==irq_ack) does not spuriously wake */
    {
        uint32_t nreq = 0u, niack = 0u;
        bool wake = true;
        xring_mali_csg_ack_events(&st, 0x11u, 0x11u, 0x5u, 0x5u, &nreq, &niack, &wake);
        if (nreq == 0x11u && niack == 0x5u && !wake) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. MMU IRQ ignores [31:16] non-fault bits (PRJ-066) and reports [15:0] AS faults */
    {
        uint32_t clr = 0u, flt = 0u;
        bool storm = false;
        xring_mali_irq_process_mmu(&st, 0x00020000u, 20000ULL, &clr, &flt, &storm);
        bool ok1 = (clr == 0x00020000u && flt == 0u && st.mmu_fault_irqs == 0ULL);
        xring_mali_irq_process_mmu(&st, 0x00020004u, 30000ULL, &clr, &flt, &storm);
        bool ok2 = (clr == 0x00020004u && flt == 0x04u && st.mmu_fault_irqs == 1ULL && !storm);
        if (ok1 && ok2) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    /* 7. GPU IRQ strips forbidden BIT(18) DOORBELL_MIRROR (PRJ-064) */
    {
        uint32_t clr = 0u;
        bool storm = false;
        xring_mali_irq_process_gpu(&st, XRING_MALI_GPU_IRQ_FORBIDDEN_BIT | 0x01u, 40000ULL, &clr, &storm);
        if (clr == 0x01u && (clr & XRING_MALI_GPU_IRQ_FORBIDDEN_BIT) == 0u && !storm && st.gpu_irqs == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -7;
        }
    }

    /* 8. Hybrid wait mode: <= 60 us spin -> IRQ block when active; 500 us spin -> poll fallback when off */
    if (xring_mali_select_wait_mode(true, 0ULL) == XRING_MALI_WAIT_SPIN &&
        xring_mali_select_wait_mode(true, 59ULL) == XRING_MALI_WAIT_SPIN &&
        xring_mali_select_wait_mode(true, 60ULL) == XRING_MALI_WAIT_BLOCK &&
        xring_mali_select_wait_mode(false, 400ULL) == XRING_MALI_WAIT_SPIN &&
        xring_mali_select_wait_mode(false, 500ULL) == XRING_MALI_WAIT_POLL) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -8;
    }

    /* 9. Primary zero-status storm-breaker (1024 consecutive zero IRQs) */
    {
        XringMaliIrqState zs;
        xring_mali_irq_init(&zs, XRING_MALI_IRQ_DEFAULT_WIN_TICKS);
        uint32_t clr = 0u, scan = 0u;
        bool glb = false, storm = false;
        for (uint32_t i = 0u; i < XRING_MALI_IRQ_ZERO_STORM_LIMIT; ++i) {
            xring_mali_irq_process_job(&zs, 0u, 8u, 100000ULL + (uint64_t)i * 2000000ULL,
                                       &clr, &scan, &glb, &storm);
        }
        if (storm && zs.storm_tripped && zs.storm_fallbacks == 1u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -9;
        }
    }

    /* 10. Secondary 50 ms window storm-breaker (4096 IRQs/50ms catches stuck non-zero IRQ) */
    {
        XringMaliIrqState ws;
        xring_mali_irq_init(&ws, XRING_MALI_IRQ_DEFAULT_WIN_TICKS);
        uint32_t clr = 0u, scan = 0u;
        bool glb = false, storm = false;
        for (uint32_t i = 0u; i < XRING_MALI_IRQ_WIN_STORM_LIMIT; ++i) {
            xring_mali_irq_process_job(&ws, 0x01u, 8u, 100000ULL + (uint64_t)i * 100ULL,
                                       &clr, &scan, &glb, &storm);
        }
        if (storm && ws.storm_tripped && ws.storm_fallbacks == 1u) {
            pass++;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == XRING_MALI_IRQ_SELFTEST_COUNT) ? 0 : -10;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_IRQ_CORE_H */
