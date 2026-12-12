/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinDpuTbuCoreV2.h — Pure freestanding C11/C++17 state machine for XRING O1
 * DPU RCH9 built-in TBU (0xE7013100) zero-copy direct scanout + GIC_SPI 236
 * (INTID 268) hardware VSYNC/CFG_RDY_CLR IRQ + phase-lock & anti-corruption
 * hardening (Plan C Module 0A).
 *
 * Verified hardware contracts (references/violin-v-oss):
 *   - platform/O1/flowctrl_cfg_define.h:323   -> DPU_MMU_ID QOS = 0xD (0x00000D01)
 *   - dpu_intr_helper.c:72-78, dpu_kms.c:949  -> one-shot ONL0_UNDERFLOW mask + next-commit rearm
 *   - dpu_hw_rdma_ops.c:505-525, 796          -> real RDMA/MMU fault mask = 0xFE (BIT 0 is normal TLB miss)
 *   - dksm_iommu.c                            -> EXTRA_ENTRY = 120 tail guard entries
 */
#ifndef VIOLIN_DPU_TBU_CORE_V2_H
#define VIOLIN_DPU_TBU_CORE_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_DPU_GIC_SPI                  236u
#define VIOLIN_DPU_GIC_INTID                268u

#define VIOLIN_DPU_LOGO_MIN                 0x24200000ULL
#define VIOLIN_DPU_LOGO_END                 0x34200000ULL
#define VIOLIN_DPU_TBU_SLOTS                4u
#define VIOLIN_DPU_TBU_TABLE_BYTES          0x8000u    /* 32 KiB per slot (8192 u32 entries) */
#define VIOLIN_DPU_TBU_TABLE_ENTRIES        8192u
#define VIOLIN_DPU_TBU_MAX_FB_PAGES         8000u      /* 3200*2136*4 = 6675 pages */
#define VIOLIN_DPU_TBU_EXTRA_TAIL_ENTRIES   120u       /* dksm_iommu.c EXTRA_ENTRY = 120 */

#define VIOLIN_DPU_PANEL_WIDTH              3200u
#define VIOLIN_DPU_PANEL_HEIGHT             2136u
#define VIOLIN_DPU_PANEL_STRIDE             12800ULL
#define VIOLIN_DPU_PANEL_BYTES              27340800ULL

/* Exact hardware register offsets relative to DPU base 0xE7000000 */
#define VIOLIN_DPU_REG_SCENE0_CFG_EN        0x304u
#define VIOLIN_DPU_REG_SCENE0_CFG_UPDT      0x308u
#define VIOLIN_DPU_REG_ONL0_INT_MSK         0x700u
#define VIOLIN_DPU_REG_ONL0_INTS            0x724u
#define VIOLIN_DPU_REG_ONL0_INT_RAW         0x748u
#define VIOLIN_DPU_REG_RCH9_BASE0_LOW       0x13034u
#define VIOLIN_DPU_REG_RCH9_BASE0_HIGH      0x13038u
#define VIOLIN_DPU_REG_RCH9_DBG_IRQ_RAW     0x130CCu
#define VIOLIN_DPU_REG_RCH9_DBG_IRQ_STATUS  0x130D4u

/* RCH9 Left TBU: 0x13000 + TBU_OFFSET_OF_LEFT_RCH (0x100) */
#define VIOLIN_DPU_REG_RCH9_TBU_EN          0x13100u
#define VIOLIN_DPU_REG_RCH9_TBU_BASE0_LOW   0x13104u
#define VIOLIN_DPU_REG_RCH9_TBU_BASE0_HIGH  0x13108u
#define VIOLIN_DPU_REG_RCH9_TBU_VA0         0x1311Cu
#define VIOLIN_DPU_REG_RCH9_TBU_SIZE0       0x13128u
#define VIOLIN_DPU_REG_RCH9_TBU_UPDATE_EN   0x13134u
#define VIOLIN_DPU_REG_RCH9_TBU_RESET       0x13148u

#define VIOLIN_DPU_TBU_QOS                  0xDu       /* Android flowctrl_cfg_define.h:323 DPU_MMU_ID */
#define VIOLIN_DPU_TBU_VSYNC_UPDATE_EN_BIT  (1u << 1)
#define VIOLIN_DPU_TBU_SIZE0_MAX            0xFFFFu
#define VIOLIN_DPU_TBU_IOVA_BASE            0x10000000u
#define VIOLIN_DPU_TBU_IOVA_STRIDE          0x04000000u /* 64 MiB spacing */
#define VIOLIN_DPU_TBU_IOVA_WINDOWS         48u

#define VIOLIN_DPU_ONL0_VSYNC_BIT           (1u << 0)
#define VIOLIN_DPU_ONL0_CFG_RDY_BIT         (1u << 5)
#define VIOLIN_DPU_ONL0_UNDERFLOW_BIT       (1u << 8)
#define VIOLIN_DPU_ONL0_RUN_MASK            (VIOLIN_DPU_ONL0_VSYNC_BIT | VIOLIN_DPU_ONL0_CFG_RDY_BIT)
#define VIOLIN_DPU_ONL0_ENABLE_MASK         (VIOLIN_DPU_ONL0_RUN_MASK | VIOLIN_DPU_ONL0_UNDERFLOW_BIT)

/* Real RDMA/MMU fault bits only (dpu_hw_rdma_ops.c:505-525,796):
 * BIT(1)=tlb_size_err, BIT(2)=mmu_rdma_timeout, BIT(3)=mmu_rdma_resp_err,
 * BIT(4)=rdma_timeout, BIT(5)=rdma_resp_err, BIT(6)=mem_conflict_err, BIT(7)=rdma_mem_size_err.
 * BIT(0) is normal TLB cache refill miss (excluded by Android's 0x80C0FE mask). */
#define VIOLIN_DPU_RDMA_DBG_FAULT_MASK      0xFEu

#define VIOLIN_DPU_IRQ_STORM_LIMIT          1024u
#define VIOLIN_DPU_IRQ_WINDOW_LIMIT         2048u      /* max total IRQs per 100 ms window */
#define VIOLIN_DPU_IRQ_DEFAULT_WINDOW_TICKS 2400000ULL /* 100 ms @ 24 MHz */

#define VIOLIN_DPU_VSYNC_GUARD_US           120u       /* avoid direct-MMIO writes within 120 us of VSYNC (writes <3 us) */
#define VIOLIN_DPU_VSYNC_POST_US            80u        /* land 80 us safely after VSYNC edge */
#define VIOLIN_DPU_VSYNC_MAX_WAIT_US        250u       /* strict upper bound on guard-band delay */

#define VIOLIN_DPU_TBU_SELFTEST_COUNT       18u

typedef struct ViolinDpuTbuSlot {
    void     *token;         /* opaque IOMemoryDescriptor* identity */
    uint64_t  pa0;
    uint64_t  byte_len;
    uint64_t  lru_seq;
    uint64_t  last_mali_seq;
    uint32_t  iova;
    bool      valid;
} ViolinDpuTbuSlot;

typedef struct ViolinDpuTbuCache {
    ViolinDpuTbuSlot slots[VIOLIN_DPU_TBU_SLOTS];
    int              shown_slot;    /* -1 = FastFB / static dpu_logo */
    int              pending_slot;  /* -1 = none or FastFB pending */
    bool             pending_is_tbu;
    bool             has_pending;
    uint64_t         clock;
    uint32_t         iova_gen;
    uint64_t         hits;
    uint64_t         misses;
} ViolinDpuTbuCache;

typedef struct ViolinDpuIrqState {
    uint64_t vsync_count;
    uint64_t vsync_last_ticks;
    uint64_t vsync_period_ticks;
    uint64_t latch_count;
    uint64_t underflow_count;
    uint64_t underflow_masked_count;
    uint64_t window_start_ticks;
    uint64_t window_span_ticks;
    uint32_t window_irqs;
    uint32_t zero_status_irqs;
    uint32_t storm_fallbacks;
    bool     underflow_masked;
    bool     storm_tripped;
} ViolinDpuIrqState;

/* Hardware-fenced async triple-buffer scanout tracker shared between DPU ONL0 ISR & Mali KMD.
 * Protects BOTH shown_pa (currently scanning) and pending_pa (armed for next VSYNC) whenever
 * a flip is in flight (pending_seq != 0), allowing triple-buffer surface C to render in parallel
 * with zero front-buffer tearing while 2-buffer swapchains block until CFG_RDY_CLR! */
typedef struct ViolinDpuScanoutFence {
    uint64_t shown_pa;
    uint64_t pending_pa;
    uint64_t pending_seq;
    uint64_t arm_count;
    uint64_t latch_count;
} ViolinDpuScanoutFence;

static inline void violin_dpu_fence_init(ViolinDpuScanoutFence *f)
{
    if (!f) return;
    f->shown_pa = 0ULL;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
    f->arm_count = 0ULL;
    f->latch_count = 0ULL;
}

static inline bool violin_dpu_fence_arm_pending(
    ViolinDpuScanoutFence *f,
    uint64_t next_pa,
    uint64_t seq)
{
    if (!f || seq == 0ULL) return false;
    bool promoted = false;
    if (f->pending_seq != 0ULL && f->pending_seq < seq) {
        /* Previous armed flip already latched in HW before delayed ISR notification */
        f->shown_pa = f->pending_pa;
        f->pending_pa = 0ULL;
        f->pending_seq = 0ULL;
        f->latch_count++;
        promoted = true;
    }
    f->pending_pa = next_pa;
    f->pending_seq = seq;
    f->arm_count++;
    return promoted;
}

static inline bool violin_dpu_fence_on_latch(
    ViolinDpuScanoutFence *f,
    uint64_t seq)
{
    if (!f || seq == 0ULL || f->pending_seq == 0ULL || seq != f->pending_seq) {
        return false;
    }
    f->shown_pa = f->pending_pa;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
    f->latch_count++;
    return true;
}

static inline void violin_dpu_fence_clear(ViolinDpuScanoutFence *f)
{
    if (!f) return;
    f->shown_pa = 0ULL;
    f->pending_pa = 0ULL;
    f->pending_seq = 0ULL;
}

static inline bool violin_dpu_fence_should_wait(
    const ViolinDpuScanoutFence *f,
    uint64_t page)
{
    if (!f || page == 0ULL || f->pending_seq == 0ULL) {
        return false;
    }
    return (page == f->shown_pa || page == f->pending_pa);
}

/* ---------- Geometry & PFN Table Helpers ---------- */

static inline bool violin_dpu_tbu_plan_slack_tables(
    uint64_t front_pa,
    uint64_t front_bytes,
    uint64_t table_pas_out[VIOLIN_DPU_TBU_SLOTS])
{
    if (!table_pas_out || front_bytes == 0ULL) {
        return false;
    }
    if (front_pa < VIOLIN_DPU_LOGO_MIN || front_pa >= VIOLIN_DPU_LOGO_END ||
        front_bytes > VIOLIN_DPU_LOGO_END - front_pa) {
        return false;
    }
    const uint64_t total_need = (uint64_t)VIOLIN_DPU_TBU_SLOTS * (uint64_t)VIOLIN_DPU_TBU_TABLE_BYTES;
    /* Prefer 64 KiB-aligned tail right after front framebuffer */
    uint64_t tail_base = (front_pa + front_bytes + 0xFFFFULL) & ~0xFFFFULL;
    uint64_t base = 0ULL;
    if (tail_base <= VIOLIN_DPU_LOGO_END && (VIOLIN_DPU_LOGO_END - tail_base) >= total_need) {
        base = tail_base;
    } else if ((front_pa - VIOLIN_DPU_LOGO_MIN) >= total_need) {
        base = VIOLIN_DPU_LOGO_MIN;
    } else {
        return false;
    }
    if (base + total_need > 0x100000000ULL) {
        return false;
    }
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        table_pas_out[i] = base + (uint64_t)i * (uint64_t)VIOLIN_DPU_TBU_TABLE_BYTES;
    }
    return true;
}

static inline bool violin_dpu_tbu_fill_pfn_table(
    uint32_t *table_out,
    uint32_t table_cap_entries,
    const uint64_t *page_pas,
    uint32_t page_count,
    uint32_t *written_entries_out)
{
    if (!table_out || !page_pas || page_count == 0u || page_count > VIOLIN_DPU_TBU_MAX_FB_PAGES) {
        return false;
    }
    uint32_t total = page_count + VIOLIN_DPU_TBU_EXTRA_TAIL_ENTRIES;
    if (total > table_cap_entries) {
        return false;
    }
    /* Write via volatile uint32_t* so ARM64 -O2 never emits DC ZVA or unaligned 128-bit NEON stores to Device-GRE */
    volatile uint32_t *vout = (volatile uint32_t *)table_out;
    uint32_t last_pfn = 0u;
    for (uint32_t i = 0u; i < page_count; ++i) {
        uint64_t pa = page_pas[i];
        if (pa == 0ULL || (pa & 0xFFFu) != 0ULL || (pa >> 38) != 0ULL) {
            return false;
        }
        /* Linear mode: 26-bit PFN = pa >> 12, AFBC bit 26 = 0 */
        last_pfn = (uint32_t)(pa >> 12);
        vout[i] = last_pfn;
    }
    for (uint32_t t = 0u; t < VIOLIN_DPU_TBU_EXTRA_TAIL_ENTRIES; ++t) {
        vout[page_count + t] = last_pfn;
    }
    if (written_entries_out) {
        *written_entries_out = total;
    }
    return true;
}

static inline uint32_t violin_dpu_tbu_encode_en_linear(void)
{
    /* TBU_EN=1 (bit 0), FBC_MODE=0 (bit 1), PLANE_NUM=0 (1 plane, bits 3:2),
     * QOS=0xD (bits 11:8, matching Android flowctrl_cfg_define.h:323 DPU_MMU_ID) */
    return 1u | (VIOLIN_DPU_TBU_QOS << 8);
}

static inline uint32_t violin_dpu_tbu_iova_for_gen(uint32_t gen)
{
    return VIOLIN_DPU_TBU_IOVA_BASE + (gen % VIOLIN_DPU_TBU_IOVA_WINDOWS) * VIOLIN_DPU_TBU_IOVA_STRIDE;
}

static inline bool violin_dpu_rdma_dbg_has_fault(uint32_t rdma_dbg_irq_raw)
{
    return (rdma_dbg_irq_raw & VIOLIN_DPU_RDMA_DBG_FAULT_MASK) != 0u;
}

static inline bool violin_dpu_tbu_frame_eligible(
    bool zc_enabled,
    bool fault_tripped,
    bool is_blank,
    uint32_t width,
    uint32_t height,
    uint64_t stride,
    uint64_t mem_bytes,
    uint32_t format,
    uint64_t mali_seq_now,
    uint64_t prev_mali_seq)
{
    if (!zc_enabled || fault_tripped || is_blank) {
        return false;
    }
    if (format != 1u) { /* NGP_BGRX8888 == 1 only; half-float falls back to FastFB */
        return false;
    }
    if (width != VIOLIN_DPU_PANEL_WIDTH || height != VIOLIN_DPU_PANEL_HEIGHT ||
        stride != VIOLIN_DPU_PANEL_STRIDE || mem_bytes < VIOLIN_DPU_PANEL_BYTES) {
        return false;
    }
    /* Require Mali GPU completion (L2/LSC flushed to DRAM PoC) with advancing sequence */
    if (mali_seq_now == 0ULL || mali_seq_now == prev_mali_seq) {
        return false;
    }
    return true;
}

/* ---------- 4-Slot Pinning LRU Cache ---------- */

static inline void violin_dpu_tbu_cache_init(ViolinDpuTbuCache *c)
{
    if (!c) return;
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        c->slots[i].token = NULL;
        c->slots[i].pa0 = 0ULL;
        c->slots[i].byte_len = 0ULL;
        c->slots[i].lru_seq = 0ULL;
        c->slots[i].last_mali_seq = 0ULL;
        c->slots[i].iova = 0u;
        c->slots[i].valid = false;
    }
    c->shown_slot = -1;
    c->pending_slot = -1;
    c->pending_is_tbu = false;
    c->has_pending = false;
    c->clock = 0ULL;
    c->iova_gen = 0u;
    c->hits = 0ULL;
    c->misses = 0ULL;
}

static inline uint64_t violin_dpu_tbu_cache_peek_mali_seq(
    const ViolinDpuTbuCache *c,
    const void *token,
    uint64_t pa0,
    uint64_t byte_len)
{
    if (!c || !token || pa0 == 0ULL) return 0ULL;
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        if (c->slots[i].valid && c->slots[i].token == token &&
            c->slots[i].pa0 == pa0 && c->slots[i].byte_len == byte_len) {
            return c->slots[i].last_mali_seq;
        }
    }
    return 0ULL;
}

static inline bool violin_dpu_tbu_cache_lookup_or_alloc(
    ViolinDpuTbuCache *c,
    void *token,
    uint64_t pa0,
    uint64_t byte_len,
    int *slot_out,
    bool *hit_out,
    void **evicted_token_out)
{
    if (slot_out) *slot_out = -1;
    if (hit_out) *hit_out = false;
    if (evicted_token_out) *evicted_token_out = NULL;
    if (!c || !token || pa0 == 0ULL || byte_len == 0ULL || !slot_out || !hit_out) {
        return false;
    }

    c->clock++;
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        if (c->slots[i].valid && c->slots[i].token == token &&
            c->slots[i].pa0 == pa0 && c->slots[i].byte_len == byte_len) {
            c->slots[i].lru_seq = c->clock;
            c->hits++;
            *slot_out = (int)i;
            *hit_out = true;
            return true;
        }
    }

    /* Pick an unpinned slot (NEVER evict shown_slot or pending_slot) */
    int pick = -1;
    for (uint32_t i = 0u; i < VIOLIN_DPU_TBU_SLOTS; ++i) {
        int si = (int)i;
        if (si == c->shown_slot || si == c->pending_slot) continue;
        if (!c->slots[i].valid) {
            pick = si;
            break;
        }
        if (pick < 0 || c->slots[i].lru_seq < c->slots[pick].lru_seq) {
            pick = si;
        }
    }
    if (pick < 0) {
        return false;
    }
    if (c->slots[pick].valid && evicted_token_out) {
        *evicted_token_out = c->slots[pick].token;
    }
    c->slots[pick].valid = false;
    c->slots[pick].token = NULL;
    c->misses++;
    *slot_out = pick;
    *hit_out = false;
    return true;
}

static inline void violin_dpu_tbu_cache_commit_fill(
    ViolinDpuTbuCache *c,
    int slot,
    void *token,
    uint64_t pa0,
    uint64_t byte_len,
    uint64_t mali_seq)
{
    if (!c || slot < 0 || slot >= (int)VIOLIN_DPU_TBU_SLOTS) return;
    c->slots[slot].token = token;
    c->slots[slot].pa0 = pa0;
    c->slots[slot].byte_len = byte_len;
    c->slots[slot].lru_seq = ++c->clock;
    c->slots[slot].last_mali_seq = mali_seq;
    c->slots[slot].iova = violin_dpu_tbu_iova_for_gen(c->iova_gen++);
    c->slots[slot].valid = true;
}

static inline void violin_dpu_tbu_cache_note_hit_seq(
    ViolinDpuTbuCache *c,
    int slot,
    uint64_t mali_seq)
{
    if (!c || slot < 0 || slot >= (int)VIOLIN_DPU_TBU_SLOTS) return;
    c->slots[slot].last_mali_seq = mali_seq;
    c->slots[slot].lru_seq = ++c->clock;
}

static inline void violin_dpu_tbu_cache_set_pending(ViolinDpuTbuCache *c, int slot)
{
    if (!c || slot < 0 || slot >= (int)VIOLIN_DPU_TBU_SLOTS) return;
    c->pending_slot = slot;
    c->pending_is_tbu = true;
    c->has_pending = true;
}

static inline void violin_dpu_tbu_cache_set_pending_fastfb(ViolinDpuTbuCache *c)
{
    if (!c) return;
    c->pending_slot = -1;
    c->pending_is_tbu = false;
    c->has_pending = true;
}

static inline void violin_dpu_tbu_cache_on_latch(ViolinDpuTbuCache *c, int *unpinned_slot_out)
{
    if (unpinned_slot_out) *unpinned_slot_out = -1;
    if (!c || !c->has_pending) return;
    int prev = c->shown_slot;
    int next = c->pending_is_tbu ? c->pending_slot : -1;
    c->shown_slot = next;
    c->pending_slot = -1;
    c->pending_is_tbu = false;
    c->has_pending = false;
    if (prev >= 0 && prev != next && unpinned_slot_out) {
        *unpinned_slot_out = prev;
    }
}

/* ---------- ONL0 ISR + One-Shot Underflow Mask + Storm-Breaker + VSYNC Guard ---------- */

static inline void violin_dpu_irq_init(ViolinDpuIrqState *st, uint64_t window_span_ticks)
{
    if (!st) return;
    st->vsync_count = 0ULL;
    st->vsync_last_ticks = 0ULL;
    st->vsync_period_ticks = 0ULL;
    st->latch_count = 0ULL;
    st->underflow_count = 0ULL;
    st->underflow_masked_count = 0ULL;
    st->window_start_ticks = 0ULL;
    st->window_span_ticks = (window_span_ticks != 0ULL)
        ? window_span_ticks
        : VIOLIN_DPU_IRQ_DEFAULT_WINDOW_TICKS;
    st->window_irqs = 0u;
    st->zero_status_irqs = 0u;
    st->storm_fallbacks = 0u;
    st->underflow_masked = false;
    st->storm_tripped = false;
}

static inline bool violin_dpu_irq_rearm_underflow(ViolinDpuIrqState *st)
{
    if (!st || st->storm_tripped || !st->underflow_masked) {
        return false;
    }
    st->underflow_masked = false;
    return true;
}

static inline void violin_dpu_irq_process(
    ViolinDpuIrqState *st,
    uint32_t onl0_ints,
    uint64_t now_ticks,
    uint32_t *clear_ints_out,
    bool *wake_latch_out,
    bool *mask_underflow_out,
    bool *trip_storm_out)
{
    if (clear_ints_out) *clear_ints_out = 0u;
    if (wake_latch_out) *wake_latch_out = false;
    if (mask_underflow_out) *mask_underflow_out = false;
    if (trip_storm_out) *trip_storm_out = false;
    if (!st) return;

    uint32_t handled = onl0_ints & VIOLIN_DPU_ONL0_ENABLE_MASK;
    if (clear_ints_out) *clear_ints_out = handled;

    /* Secondary storm guard: cap total IRQs per window (e.g. 2048 IRQs / 100 ms) */
    if (st->window_span_ticks > 0ULL) {
        if (st->window_start_ticks == 0ULL ||
            now_ticks < st->window_start_ticks ||
            (now_ticks - st->window_start_ticks) >= st->window_span_ticks) {
            st->window_start_ticks = now_ticks;
            st->window_irqs = 1u;
        } else {
            st->window_irqs++;
            if (!st->storm_tripped && st->window_irqs >= VIOLIN_DPU_IRQ_WINDOW_LIMIT) {
                st->storm_tripped = true;
                st->storm_fallbacks++;
                if (trip_storm_out) *trip_storm_out = true;
                return;
            }
        }
    }

    if (handled == 0u) {
        st->zero_status_irqs++;
        if (!st->storm_tripped && st->zero_status_irqs >= VIOLIN_DPU_IRQ_STORM_LIMIT) {
            st->storm_tripped = true;
            st->storm_fallbacks++;
            if (trip_storm_out) *trip_storm_out = true;
        }
        return;
    }

    st->zero_status_irqs = 0u;

    if ((handled & VIOLIN_DPU_ONL0_VSYNC_BIT) != 0u) {
        if (st->vsync_count > 0ULL && now_ticks > st->vsync_last_ticks) {
            uint64_t dt = now_ticks - st->vsync_last_ticks;
            if (st->vsync_period_ticks == 0ULL) {
                st->vsync_period_ticks = dt;
            } else if (dt > (st->vsync_period_ticks / 2ULL) && dt < (st->vsync_period_ticks * 2ULL)) {
                /* 7/8 + 1/8 EMA smoothing rejects single-tick jitter */
                st->vsync_period_ticks = (st->vsync_period_ticks * 7ULL + dt) / 8ULL;
            }
        }
        st->vsync_last_ticks = now_ticks;
        st->vsync_count++;
    }
    if ((handled & VIOLIN_DPU_ONL0_CFG_RDY_BIT) != 0u) {
        st->latch_count++;
        if (wake_latch_out) *wake_latch_out = true;
    }
    if ((handled & VIOLIN_DPU_ONL0_UNDERFLOW_BIT) != 0u) {
        st->underflow_count++;
        /* Exact Android contract (dpu_intr_helper.c:72-78): mask underflow on first hit
         * in a frame and re-enable on next frame commit so a single underflow frame never
         * floods CPU0 with 2,300+ IRQs/s. */
        if (!st->underflow_masked) {
            st->underflow_masked = true;
            st->underflow_masked_count++;
            if (mask_underflow_out) *mask_underflow_out = true;
        }
    }
}

static inline uint64_t violin_dpu_vsync_compute_deadline(
    const ViolinDpuIrqState *st,
    uint64_t now_ticks,
    uint64_t fallback_next_ticks,
    uint64_t requested_interval_ticks)
{
    if (!st || st->storm_tripped || st->vsync_count < 3ULL ||
        st->vsync_period_ticks == 0ULL || requested_interval_ticks == 0ULL) {
        return fallback_next_ticks;
    }
    uint64_t hw_period = st->vsync_period_ticks;
    uint64_t last_hw = st->vsync_last_ticks;
    if (now_ticks < last_hw || (now_ticks - last_hw) > (hw_period * 4ULL)) {
        return fallback_next_ticks;
    }
    /* Match requested cadence (e.g. 60 Hz on 120 Hz panel uses integer multiple of hw_period) */
    uint64_t step = hw_period;
    if (requested_interval_ticks > (hw_period + hw_period / 2ULL)) {
        uint64_t mult = (requested_interval_ticks + hw_period / 2ULL) / hw_period;
        if (mult < 1ULL) mult = 1ULL;
        if (mult > 4ULL) mult = 4ULL;
        step = hw_period * mult;
    }
    uint64_t min_target = now_ticks + (step / 4ULL);
    uint64_t elapsed = (min_target >= last_hw) ? (min_target - last_hw) : 0ULL;
    uint64_t k = (elapsed / step) + 1ULL;
    return last_hw + k * step;
}

/*
 * Guard-band avoidance for direct-MMIO TBU + RCH9 writes:
 * If we are within guard_us (default 600 us) of the next predicted hardware VSYNC edge,
 * return remain_us + 250 us (bounded <= 1000 us) so the caller delays past the VSYNC edge
 * before writing the 7 TBU + RCH9 registers, guaranteeing they never straddle a shadow latch.
 */
static inline uint32_t violin_dpu_vsync_guard_wait_us(
    const ViolinDpuIrqState *st,
    uint64_t now_ticks,
    uint64_t ticks_per_us,
    uint32_t guard_us)
{
    if (!st || st->storm_tripped || st->vsync_count < 3ULL ||
        st->vsync_period_ticks == 0ULL || ticks_per_us == 0ULL || guard_us == 0u) {
        return 0u;
    }
    const uint64_t per = st->vsync_period_ticks;
    const uint64_t last = st->vsync_last_ticks;
    if (now_ticks < last || (now_ticks - last) > (per * 4ULL)) {
        return 0u;
    }
    const uint64_t phase = (now_ticks - last) % per;
    const uint64_t rem_ticks = per - phase;
    const uint64_t rem_us = rem_ticks / ticks_per_us;
    if (rem_us > (uint64_t)guard_us) {
        return 0u;
    }
    uint64_t wait_us = rem_us + (uint64_t)VIOLIN_DPU_VSYNC_POST_US;
    if (wait_us > (uint64_t)VIOLIN_DPU_VSYNC_MAX_WAIT_US) {
        wait_us = (uint64_t)VIOLIN_DPU_VSYNC_MAX_WAIT_US;
    }
    return (uint32_t)wait_us;
}

/* ---------- In-Kernel Freestanding Self-Test (14 checks) ---------- */

static inline int violin_dpu_tbu_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. <4 GiB dpu_logo slack table layout */
    {
        uint64_t pas[VIOLIN_DPU_TBU_SLOTS];
        if (violin_dpu_tbu_plan_slack_tables(0x29BFF000ULL, VIOLIN_DPU_PANEL_BYTES, pas) &&
            pas[0] >= 0x29BFF000ULL + VIOLIN_DPU_PANEL_BYTES &&
            pas[3] + VIOLIN_DPU_TBU_TABLE_BYTES <= VIOLIN_DPU_LOGO_END &&
            pas[3] < 0x100000000ULL &&
            !violin_dpu_tbu_plan_slack_tables(0x100000000ULL, VIOLIN_DPU_PANEL_BYTES, pas)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. PFN table fill + 120 tail guard + bad PA rejection */
    {
        uint64_t sample_pas[4] = { 0x180000000ULL, 0x180004000ULL, 0x240008000ULL, 0x24000C000ULL };
        uint32_t tbl[132];
        uint32_t written = 0u;
        bool ok1 = violin_dpu_tbu_fill_pfn_table(tbl, 132u, sample_pas, 4u, &written) &&
                   written == 124u && tbl[0] == 0x180000u && tbl[3] == 0x24000Cu &&
                   tbl[123] == tbl[3] && ((tbl[0] & (1u << 26)) == 0u);
        sample_pas[2] = 0ULL;
        bool ok2 = !violin_dpu_tbu_fill_pfn_table(tbl, 132u, sample_pas, 4u, &written);
        if (ok1 && ok2) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 3. TBU enable (Android QOS=0xD -> 0x00000D01) & distinct 64 MiB IOVA encoding */
    if (violin_dpu_tbu_encode_en_linear() == 0x00000D01u &&
        violin_dpu_tbu_iova_for_gen(0u) == 0x10000000u &&
        violin_dpu_tbu_iova_for_gen(1u) == 0x14000000u &&
        violin_dpu_tbu_iova_for_gen(48u) == 0x10000000u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 4. Frame eligibility gating (Mali GPU only, linear BGRA, exact stride) */
    if (violin_dpu_tbu_frame_eligible(true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u, 5ULL, 4ULL) &&
        !violin_dpu_tbu_frame_eligible(true, false, true, 3200u, 2136u, 12800ULL, 27340800ULL, 1u, 5ULL, 4ULL) &&
        !violin_dpu_tbu_frame_eligible(true, true, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u, 5ULL, 4ULL) &&
        !violin_dpu_tbu_frame_eligible(true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 2u, 5ULL, 4ULL) &&
        !violin_dpu_tbu_frame_eligible(true, false, false, 3200u, 2136u, 12800ULL, 27340800ULL, 1u, 0ULL, 0ULL)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 5. 4-slot cache pinning (never evicts shown_slot or pending_slot) */
    ViolinDpuTbuCache cache;
    violin_dpu_tbu_cache_init(&cache);
    {
        int s0 = -1, s1 = -1, s2 = -1, s3 = -1, s4 = -1;
        bool hit = false;
        void *ev = NULL;
        bool ok = violin_dpu_tbu_cache_lookup_or_alloc(&cache, (void *)0x11, 0x100000000ULL, 27340800ULL, &s0, &hit, &ev);
        violin_dpu_tbu_cache_commit_fill(&cache, s0, (void *)0x11, 0x100000000ULL, 27340800ULL, 1ULL);
        violin_dpu_tbu_cache_set_pending(&cache, s0);
        int unp = -1;
        violin_dpu_tbu_cache_on_latch(&cache, &unp);
        ok = ok && violin_dpu_tbu_cache_lookup_or_alloc(&cache, (void *)0x22, 0x102000000ULL, 27340800ULL, &s1, &hit, &ev);
        violin_dpu_tbu_cache_commit_fill(&cache, s1, (void *)0x22, 0x102000000ULL, 27340800ULL, 2ULL);
        violin_dpu_tbu_cache_set_pending(&cache, s1);
        ok = ok && violin_dpu_tbu_cache_lookup_or_alloc(&cache, (void *)0x33, 0x104000000ULL, 27340800ULL, &s2, &hit, &ev);
        violin_dpu_tbu_cache_commit_fill(&cache, s2, (void *)0x33, 0x104000000ULL, 27340800ULL, 3ULL);
        ok = ok && violin_dpu_tbu_cache_lookup_or_alloc(&cache, (void *)0x44, 0x106000000ULL, 27340800ULL, &s3, &hit, &ev);
        violin_dpu_tbu_cache_commit_fill(&cache, s3, (void *)0x44, 0x106000000ULL, 27340800ULL, 4ULL);
        ok = ok && violin_dpu_tbu_cache_lookup_or_alloc(&cache, (void *)0x55, 0x108000000ULL, 27340800ULL, &s4, &hit, &ev);
        if (ok && s4 == s2 && ev == (void *)0x33 && cache.shown_slot == s0 && cache.pending_slot == s1) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 6. Latch promotion & FastFB unpin */
    {
        int unp1 = -1, unp2 = -1;
        violin_dpu_tbu_cache_on_latch(&cache, &unp1);
        violin_dpu_tbu_cache_set_pending_fastfb(&cache);
        violin_dpu_tbu_cache_on_latch(&cache, &unp2);
        if (unp1 == 0 && unp2 == 1 && cache.shown_slot == -1) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 7. RDMA_DBG_IRQ_RAW fault detection (BIT(0) TLB refill + EOF/SOF 0x50501 are non-faults) */
    if (!violin_dpu_rdma_dbg_has_fault(0u) &&
        !violin_dpu_rdma_dbg_has_fault(0x01u) &&
        !violin_dpu_rdma_dbg_has_fault(0x50501u) &&
        !violin_dpu_rdma_dbg_has_fault(0xFFFFFF01u) &&
        violin_dpu_rdma_dbg_has_fault(0x02u) &&
        violin_dpu_rdma_dbg_has_fault(0x20u) &&
        violin_dpu_rdma_dbg_has_fault(0x80u)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 8. ONL0 ISR VSYNC EMA + CFG_RDY_CLR + one-shot UNDERFLOW mask */
    ViolinDpuIrqState irq;
    violin_dpu_irq_init(&irq, 2400000ULL);
    {
        const uint64_t per = 200000ULL; /* 8333 us @ 24 MHz */
        uint64_t t = 1000000ULL;
        uint32_t clr = 0u;
        bool wl = false, mu = false, tr = false;
        for (int i = 0; i < 4; ++i) {
            violin_dpu_irq_process(&irq, VIOLIN_DPU_ONL0_VSYNC_BIT, t, &clr, &wl, &mu, &tr);
            t += per;
        }
        violin_dpu_irq_process(&irq, VIOLIN_DPU_ONL0_CFG_RDY_BIT | VIOLIN_DPU_ONL0_UNDERFLOW_BIT,
                               t, &clr, &wl, &mu, &tr);
        if (irq.vsync_count == 4ULL && irq.vsync_period_ticks == per &&
            irq.latch_count == 1ULL && irq.underflow_count == 1ULL &&
            irq.underflow_masked && irq.underflow_masked_count == 1ULL &&
            wl && mu && !tr) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 9. Hardware VSYNC phase-lock deadline projection & stale fallback */
    {
        const uint64_t per = 200000ULL;
        uint64_t last = irq.vsync_last_ticks;
        uint64_t d1 = violin_dpu_vsync_compute_deadline(&irq, last + per / 2ULL, last + per + 12345ULL, per);
        uint64_t d2 = violin_dpu_vsync_compute_deadline(&irq, last + 10ULL * per, last + 11ULL * per, per);
        if (d1 == last + per && d2 == last + 11ULL * per) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 10. One-shot underflow re-arm on next commit */
    {
        bool r1 = violin_dpu_irq_rearm_underflow(&irq);
        bool r2 = violin_dpu_irq_rearm_underflow(&irq);
        if (r1 && !r2 && !irq.underflow_masked) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 11. VSYNC guard-band avoidance: 0 us outside 120 us guard, bounded wait inside 120 us */
    {
        const uint64_t per = 200000ULL; /* 8333 us @ 24 ticks/us */
        uint64_t last = irq.vsync_last_ticks;
        uint32_t w_safe = violin_dpu_vsync_guard_wait_us(&irq, last + per - 7200ULL, 24ULL, VIOLIN_DPU_VSYNC_GUARD_US); /* 300 us left -> 0 */
        uint32_t w_edge = violin_dpu_vsync_guard_wait_us(&irq, last + per - 2400ULL, 24ULL, VIOLIN_DPU_VSYNC_GUARD_US); /* 100 us left -> 180 */
        uint32_t w_stale = violin_dpu_vsync_guard_wait_us(&irq, last + 10ULL * per, 24ULL, VIOLIN_DPU_VSYNC_GUARD_US);
        if (w_safe == 0u && w_edge == 180u && w_stale == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 12. VSYNC guard-band strict upper-bound clamp (<= 250 us) */
    {
        const uint64_t per = 200000ULL;
        uint64_t last = irq.vsync_last_ticks;
        uint32_t w_clamp = violin_dpu_vsync_guard_wait_us(&irq, last + per - 6000ULL, 24ULL, 300u); /* 250 us left -> 250+80=330 -> clamped 250 */
        if (w_clamp == VIOLIN_DPU_VSYNC_MAX_WAIT_US) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 13. Secondary window total-IRQ storm guard (catches non-zero IRQ flood like 2300+ IRQs/s) */
    {
        ViolinDpuIrqState win_irq;
        violin_dpu_irq_init(&win_irq, 2400000ULL);
        uint32_t clr = 0u;
        bool wl = false, mu = false, tripped = false;
        for (uint32_t i = 0u; i < VIOLIN_DPU_IRQ_WINDOW_LIMIT; ++i) {
            violin_dpu_irq_process(&win_irq, VIOLIN_DPU_ONL0_UNDERFLOW_BIT,
                                   1000000ULL + (uint64_t)i * 100ULL, &clr, &wl, &mu, &tripped);
        }
        if (tripped && win_irq.storm_tripped && win_irq.storm_fallbacks == 1u &&
            !violin_dpu_irq_rearm_underflow(&win_irq)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 14. Primary ONL0 zero-status IRQ storm-breaker */
    {
        ViolinDpuIrqState z_irq;
        violin_dpu_irq_init(&z_irq, 2400000ULL);
        uint32_t clr = 0u;
        bool wl = false, mu = false, tripped = false;
        for (uint32_t i = 0u; i < VIOLIN_DPU_IRQ_STORM_LIMIT; ++i) {
            /* Spread across windows so zero-status breaker triggers independently of window cap */
            violin_dpu_irq_process(&z_irq, 0u, 5000000ULL + (uint64_t)i * 3000000ULL, &clr, &wl, &mu, &tripped);
        }
        if (tripped && z_irq.storm_tripped && z_irq.storm_fallbacks == 1u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 15. Hardware scanout fence: triple-buffer (A/B/C) zero-stall pipelining */
    {
        ViolinDpuScanoutFence f;
        violin_dpu_fence_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL, paC = 0x104000000ULL;
        (void)violin_dpu_fence_arm_pending(&f, paA, 1ULL);
        bool l1 = violin_dpu_fence_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_arm_pending(&f, paB, 2ULL);
        if (l1 && f.shown_pa == paA && f.pending_pa == paB &&
            violin_dpu_fence_should_wait(&f, paA) &&
            violin_dpu_fence_should_wait(&f, paB) &&
            !violin_dpu_fence_should_wait(&f, paC)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 16. Hardware scanout fence: 2-buffer (A/B) unpins A immediately on CFG_RDY_CLR latch */
    {
        ViolinDpuScanoutFence f;
        violin_dpu_fence_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL;
        (void)violin_dpu_fence_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_arm_pending(&f, paB, 2ULL);
        bool blocked_before = violin_dpu_fence_should_wait(&f, paA);
        bool l2 = violin_dpu_fence_on_latch(&f, 2ULL);
        bool blocked_after = violin_dpu_fence_should_wait(&f, paA);
        /* Also single-buffer idle redraw (pending_seq==0) never deadlocks */
        bool idle_redraw_blocked = violin_dpu_fence_should_wait(&f, paB);
        if (blocked_before && l2 && !blocked_after && !idle_redraw_blocked && f.shown_pa == paB) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 17. Hardware scanout fence: stale-seq idempotency & auto-promote on out-of-order ISR */
    {
        ViolinDpuScanoutFence f;
        violin_dpu_fence_init(&f);
        const uint64_t paA = 0x100000000ULL, paB = 0x102000000ULL;
        (void)violin_dpu_fence_arm_pending(&f, paA, 10ULL);
        bool auto_prom = violin_dpu_fence_arm_pending(&f, paB, 11ULL);
        bool stale_ignored = !violin_dpu_fence_on_latch(&f, 10ULL);
        bool valid_latch = violin_dpu_fence_on_latch(&f, 11ULL);
        bool dup_ignored = !violin_dpu_fence_on_latch(&f, 11ULL);
        if (auto_prom && stale_ignored && valid_latch && dup_ignored &&
            f.shown_pa == paB && f.pending_seq == 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 18. Hardware scanout fence: FastFB/blank arm(0ULL) & fault clear release all pins */
    {
        ViolinDpuScanoutFence f;
        violin_dpu_fence_init(&f);
        const uint64_t paA = 0x100000000ULL;
        (void)violin_dpu_fence_arm_pending(&f, paA, 1ULL);
        (void)violin_dpu_fence_on_latch(&f, 1ULL);
        (void)violin_dpu_fence_arm_pending(&f, 0ULL, 2ULL);
        bool still_protected = violin_dpu_fence_should_wait(&f, paA);
        bool unpinned = violin_dpu_fence_on_latch(&f, 2ULL);
        bool clear_after = (f.shown_pa == 0ULL && !violin_dpu_fence_should_wait(&f, paA));
        (void)violin_dpu_fence_arm_pending(&f, paA, 3ULL);
        violin_dpu_fence_clear(&f);
        if (still_protected && unpinned && clear_after &&
            f.shown_pa == 0ULL && f.pending_pa == 0ULL && f.pending_seq == 0ULL) {
            pass++;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_DPU_TBU_SELFTEST_COUNT) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_DPU_TBU_CORE_V2_H */
