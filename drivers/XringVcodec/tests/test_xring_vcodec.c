/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_xring_vcodec.c — Comprehensive Host TDD suite for XRING O1 Hardware
 * Video Codec (VENC VC9000E + VDEC VC9000D) & Media SMMUv3 (media2_smmu +
 * media1_smmu) clean-room freestanding cores.
 *
 * Built and executed under:
 *   1. gcc   -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   2. clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   3. Freestanding aarch64/host compile with nm -u == empty.
 */
#define _POSIX_C_SOURCE 200112L
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "XringMediaSmmuCore.h"
#include "XringVcodecCore.h"

/* ============================================================================
 * Mock 16 KiB DMA Table Pool & Virtual SMMUv3 / Hardware Model
 * ============================================================================ */

#define TEST_POOL_MAX_PAGES 64u

struct TestTablePool {
    uint64_t *vas[TEST_POOL_MAX_PAGES];
    uint64_t pas[TEST_POOL_MAX_PAGES];
    uint32_t count;
    uint32_t clean_ops;
    uint32_t inval_ops;
    uint32_t fail_after; /* 0 = unlimited */
};

static void test_pool_init(struct TestTablePool *p)
{
    memset(p, 0, sizeof(*p));
}

static void test_pool_destroy(struct TestTablePool *p)
{
    uint32_t i;
    for (i = 0u; i < p->count; ++i) {
        free(p->vas[i]);
        p->vas[i] = NULL;
    }
    p->count = 0u;
}

static int test_alloc_16k(void *ctx, uint64_t **out_va, uint64_t *out_pa)
{
    struct TestTablePool *p = (struct TestTablePool *)ctx;
    void *mem = NULL;
    if (!p || p->count >= TEST_POOL_MAX_PAGES) {
        return -1;
    }
    if (p->fail_after != 0u && p->count >= p->fail_after) {
        return -2;
    }
    if (posix_memalign(&mem, XRING_MSMMU_PAGE_SIZE_16K, XRING_MSMMU_PAGE_SIZE_16K) != 0 || !mem) {
        return -3;
    }
    memset(mem, 0, XRING_MSMMU_PAGE_SIZE_16K);
    /* Synthetic <40-bit Bank-1 physical address (16 KiB aligned) */
    uint64_t pa = 0x104000000ULL + (uint64_t)p->count * XRING_MSMMU_PAGE_SIZE_16K;
    p->vas[p->count] = (uint64_t *)mem;
    p->pas[p->count] = pa;
    p->count++;
    *out_va = (uint64_t *)mem;
    *out_pa = pa;
    return 0;
}

static void test_free_16k(void *ctx, uint64_t *va, uint64_t pa)
{
    (void)ctx;
    (void)va;
    (void)pa;
}

static uint64_t *test_pa_to_va(void *ctx, uint64_t pa)
{
    struct TestTablePool *p = (struct TestTablePool *)ctx;
    uint32_t i;
    for (i = 0u; i < p->count; ++i) {
        if (p->pas[i] == pa) {
            return p->vas[i];
        }
    }
    return NULL;
}

static void test_cache_clean(void *ctx, const void *va, size_t len)
{
    struct TestTablePool *p = (struct TestTablePool *)ctx;
    assert(va != NULL && len > 0u);
    if (p) {
        p->clean_ops++;
    }
}

static void test_cache_inval(void *ctx, void *va, size_t len)
{
    struct TestTablePool *p = (struct TestTablePool *)ctx;
    assert(va != NULL && len > 0u);
    if (p) {
        p->inval_ops++;
    }
}

/* Mock SMMUv3 MMIO Controller */
struct MockSmmuMmio {
    uint32_t cr0;
    uint32_t cr1;
    uint32_t cr2;
    uint32_t gbpa;
    bool hang_gbpa;
    uint32_t irq_ctrl;
    uint32_t gerror;
    uint32_t gerrorn;
    uint64_t strtab_base;
    uint32_t strtab_cfg;
    uint64_t cmdq_base;
    uint32_t cmdq_prod;
    uint32_t cmdq_cons;
    uint64_t evtq_base;
    uint32_t evtq_prod;
    uint32_t evtq_cons;
    bool auto_consume;
    uint32_t inject_cerror;
    uint32_t cmd_pushes;
};

static uint32_t mock_smmu_rd32(void *ctx, uint32_t off)
{
    struct MockSmmuMmio *m = (struct MockSmmuMmio *)ctx;
    switch (off) {
    case XRING_MSMMU_REG_IDR0:      return XRING_MSMMU_IDR0_LIVE;
    case XRING_MSMMU_REG_IDR1:      return XRING_MSMMU_IDR1_LIVE;
    case XRING_MSMMU_REG_IDR3:      return XRING_MSMMU_IDR3_LIVE;
    case XRING_MSMMU_REG_IDR5:      return XRING_MSMMU_IDR5_LIVE;
    case XRING_MSMMU_REG_CR0:
    case XRING_MSMMU_REG_CR0ACK:    return m->cr0;
    case XRING_MSMMU_REG_CR1:       return m->cr1;
    case XRING_MSMMU_REG_CR2:       return m->cr2;
    case XRING_MSMMU_REG_GBPA:      return m->gbpa;
    case XRING_MSMMU_REG_IRQ_CTRL:
    case XRING_MSMMU_REG_IRQ_CTRLACK: return m->irq_ctrl;
    case XRING_MSMMU_REG_GERROR:    return m->gerror;
    case XRING_MSMMU_REG_GERRORN:   return m->gerrorn;
    case XRING_MSMMU_REG_STRTAB_CFG: return m->strtab_cfg;
    case XRING_MSMMU_REG_CMDQ_PROD: return m->cmdq_prod;
    case XRING_MSMMU_REG_CMDQ_CONS: return m->cmdq_cons | (m->inject_cerror << XRING_MSMMU_CMDQ_CONS_ERR_SHIFT);
    case XRING_MSMMU_REG_EVTQ_PROD: return m->evtq_prod;
    case XRING_MSMMU_REG_EVTQ_CONS: return m->evtq_cons;
    default: return 0u;
    }
}

static void mock_smmu_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockSmmuMmio *m = (struct MockSmmuMmio *)ctx;
    switch (off) {
    case XRING_MSMMU_REG_CR0:       m->cr0 = val; break;
    case XRING_MSMMU_REG_CR1:       m->cr1 = val; break;
    case XRING_MSMMU_REG_CR2:       m->cr2 = val; break;
    case XRING_MSMMU_REG_GBPA:
        m->gbpa = m->hang_gbpa ? (val | XRING_MSMMU_GBPA_UPDATE) : (val & ~XRING_MSMMU_GBPA_UPDATE);
        break;
    case XRING_MSMMU_REG_IRQ_CTRL:  m->irq_ctrl = val; break;
    case XRING_MSMMU_REG_GERRORN:   m->gerrorn = val; break;
    case XRING_MSMMU_REG_STRTAB_CFG: m->strtab_cfg = val; break;
    case XRING_MSMMU_REG_CMDQ_PROD:
        m->cmdq_prod = val;
        m->cmd_pushes++;
        if (m->auto_consume && m->inject_cerror == 0u) {
            m->cmdq_cons = val;
        }
        break;
    case XRING_MSMMU_REG_CMDQ_CONS: m->cmdq_cons = val; break;
    case XRING_MSMMU_REG_EVTQ_PROD: m->evtq_prod = val; break;
    case XRING_MSMMU_REG_EVTQ_CONS: m->evtq_cons = val; break;
    default: break;
    }
}

static void mock_smmu_wr64(void *ctx, uint32_t off, uint64_t val)
{
    struct MockSmmuMmio *m = (struct MockSmmuMmio *)ctx;
    if (off == XRING_MSMMU_REG_STRTAB_BASE) m->strtab_base = val;
    else if (off == XRING_MSMMU_REG_CMDQ_BASE) m->cmdq_base = val;
    else if (off == XRING_MSMMU_REG_EVTQ_BASE) m->evtq_base = val;
}

/* Mock Q-channel & ID wrapper */
struct MockWrapper {
    uint32_t qch_regs[16];
    uint32_t id_regs[64];
    bool hang_qch;
};

static uint32_t mock_qch_rd32(void *ctx, uint32_t off)
{
    struct MockWrapper *w = (struct MockWrapper *)ctx;
    return w->qch_regs[off >> 2];
}

static void mock_qch_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockWrapper *w = (struct MockWrapper *)ctx;
    w->qch_regs[off >> 2] = val;
    if (w->hang_qch) {
        return;
    }
    if (off == XRING_MSMMU_TCU_QCH_CG_CTRL || off == XRING_MSMMU_TBU_QCH_CG_CTRL) {
        w->qch_regs[(off >> 2) + 1u] = (val & 0x100u) ? XRING_MSMMU_QACCEPTN_CG_ST : 0u;
    }
    if (off == XRING_MSMMU_TCU_QCH_PD_CTRL || off == XRING_MSMMU_TBU_QCH_PD_CTRL) {
        w->qch_regs[(off >> 2) + 1u] = (val & XRING_MSMMU_QREQN_PD) ? XRING_MSMMU_QACCEPTN_PD : 0u;
    }
}

static void mock_id_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockWrapper *w = (struct MockWrapper *)ctx;
    assert((off >> 2) < 64u);
    w->id_regs[off >> 2] = val;
}

/* ============================================================================
 * Mock Full Media2/VENC + Media1/VDEC Hardware Silicon
 * ============================================================================ */

struct MockVcodecSilicon {
    /* Media2 / VENC state */
    bool media2_on;
    uint32_t bus_clk_mask;
    bool tcu2_on;
    bool venc_clk_on;
    uint64_t venc_rate_hz;
    bool venc_subsys_on;
    bool tbu4_on;
    bool low_temp;
    bool fail_xsp_venc_on;
    bool fail_dvs;
    bool fail_tbu4;
    uint32_t vote_msg0;
    uint32_t vote_msg1;
    uint32_t vote_msg2;
    uint32_t vote_msg3;
    uint32_t vote_ack_delay_reads;
    uint32_t vote_ack_reads_left;
    uint32_t vote_stale_ack_reads;
    uint32_t vote_on_ret_code;
    bool vote_off_never_acks;
    uint32_t vote_udelay_calls;
    uint32_t vote_msg23_fill_ok;
    uint32_t prot_faults;
    uint32_t smc_c00_seen;
    uint32_t axife_flushes;
    struct MockWrapper tcu2_wrap;
    struct MockWrapper tbu4_wrap;
    struct MockWrapper id2_wrap;

    /* Media1 / VDEC state */
    bool media1_on;
    bool vdec_subsys_on;
    bool vdec_core_on;
    bool dpu_dvfs_blocked;
    bool tcu1_on;
    bool smmu1_hw_cfg_on;
    bool tbu0_on;
    bool dvs_vdec_unbypassed;
    bool axife1_enabled;
    bool fail_xsp_vdec_core_on;
    uint32_t gpc_vdec_poll;
    uint32_t gpc_vdec_intr;
    uint32_t m1_clkgt0;
    uint32_t m1_clkgt0_last_w1s;
    uint32_t m1_clkgt0_last_w1c;
    uint32_t m1_clkgt2;
    uint32_t m1_clkdiv2;
    uint32_t m1_rst0;
    uint32_t m1_udelay_calls;
    uint32_t axife1_flushes;
    uint32_t vdec_core_ffa_on_calls;
    uint32_t vdec_core_ffa_off_calls;
    struct MockWrapper tcu1_wrap;
    struct MockWrapper tbu0_wrap;
    struct MockWrapper id1_wrap;
};

static uint32_t mock_vote_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (off == XRING_VCODEC_VOTE_M1_EN_OFF) {
        return XRING_VCODEC_VOTE_ARB2_BIT;
    }
    if (off == XRING_VCODEC_VOTE_M1_ACK_OFF) {
        if (s->vote_stale_ack_reads > 0u) {
            s->vote_stale_ack_reads--;
            return XRING_VCODEC_VOTE_ARB2_BIT; /* Simulate pre-pickup stale ACK=1 while MSG2==0xFF */
        }
        if (s->vote_ack_reads_left > 0u) {
            s->vote_ack_reads_left--;
            return 0u; /* LPcore busy */
        }
        if (s->vote_msg1 == XRING_VCODEC_PWR_ON && s->vote_msg2 == XRING_VCODEC_VOTE_MSG_FILL) {
            s->vote_msg2 = s->vote_on_ret_code;
        }
        return XRING_VCODEC_VOTE_ARB2_BIT;
    }
    if (off == XRING_VCODEC_VOTE_ARB2_MSG2_OFF) {
        return s->vote_msg2;
    }
    if (off == XRING_VCODEC_VOTE_ARB2_MSG3_OFF) {
        return s->vote_msg3;
    }
    return 0u;
}

static void mock_vote_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (off == XRING_VCODEC_VOTE_ARB2_MSG0_OFF) s->vote_msg0 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG1_OFF) s->vote_msg1 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG2_OFF) s->vote_msg2 = val;
    else if (off == XRING_VCODEC_VOTE_ARB2_MSG3_OFF) s->vote_msg3 = val;
    else if (off == XRING_VCODEC_VOTE_M1_EN_OFF && (val & XRING_VCODEC_VOTE_ARB2_BIT)) {
        if (s->vote_msg2 == XRING_VCODEC_VOTE_MSG_FILL && s->vote_msg3 == XRING_VCODEC_VOTE_MSG_FILL) {
            s->vote_msg23_fill_ok++;
        }
        if (s->vote_msg0 == XRING_VCODEC_REG_MEDIA2_SUBSYS) {
            s->media2_on = (s->vote_msg1 == XRING_VCODEC_PWR_ON);
        } else if (s->vote_msg0 == XRING_VCODEC_REG_MEDIA1_SUBSYS) {
            s->media1_on = (s->vote_msg1 == XRING_VCODEC_PWR_ON);
        }
        if (s->vote_msg1 == XRING_VCODEC_PWR_OFF && s->vote_off_never_acks) {
            s->vote_ack_reads_left = 100000u;
        } else if (s->vote_ack_delay_reads > 0u) {
            s->vote_ack_reads_left = s->vote_ack_delay_reads;
        } else if (s->vote_msg1 == XRING_VCODEC_PWR_ON) {
            s->vote_msg2 = s->vote_on_ret_code;
        }
    }
}

static void mock_udelay(void *ctx, uint32_t us)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    assert(us > 0u);
    if (s) {
        s->vote_udelay_calls++;
    }
}

static uint32_t mock_dvs_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (off == XRING_VCODEC_DVS_LOWTEMP_OFF) {
        return s->low_temp ? (1u << XRING_VCODEC_DVS_LOWTEMP_SHIFT) : 0u;
    }
    if (off == XRING_VCODEC_DVS_RECORD_OFF) {
        return (1u << XRING_VCODEC_DVS_VENC_REC_SHIFT) | (2u << XRING_VCODEC_DVS_VDEC_REC_SHIFT);
    }
    return 0u;
}

static void mock_ffa_smc(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                         uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                         uint64_t out[8], void *ctx)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    (void)a2; (void)a5; (void)a6; (void)a7;
    memset(out, 0, sizeof(uint64_t) * 8u);
    if (a0 == XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL) {
        s->smc_c00_seen++;
        out[0] = ~0ULL;
        return;
    }
    if (a0 == XRING_VCODEC_FFA_VERSION_32) {
        out[0] = XRING_VCODEC_FFA_VERSION_1_0;
        return;
    }
    if (a0 == XRING_VCODEC_FFA_ID_GET_32) {
        out[0] = XRING_VCODEC_FFA_SUCCESS_32;
        out[2] = 0ULL;
        return;
    }
    if (a0 == XRING_VCODEC_FFA_DIRECT_REQ_64 && (a1 & 0xFFFFu) == XRING_VCODEC_FFA_XSP1_PART_ID) {
        if (a3 == XRING_VCODEC_FFA_FID_REG_ON && a4 == XRING_VCODEC_REG_VENC_SUBSYS) {
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            if (s->fail_xsp_venc_on) {
                out[3] = (uint64_t)-5;
                return;
            }
            s->venc_subsys_on = true;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_OFF && a4 == XRING_VCODEC_REG_VENC_SUBSYS) {
            s->venc_subsys_on = false;
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_ON && a4 == XRING_VCODEC_REG_VDEC_SUBSYS) {
            s->vdec_subsys_on = true;
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_OFF && a4 == XRING_VCODEC_REG_VDEC_SUBSYS) {
            s->vdec_subsys_on = false;
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_ON && a4 == XRING_VCODEC_REG_VDEC_CORE) {
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            if (s->fail_xsp_vdec_core_on) {
                out[3] = (uint64_t)-6;
                return;
            }
            s->vdec_core_on = true;
            s->vdec_core_ffa_on_calls++;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_REG_OFF && a4 == XRING_VCODEC_REG_VDEC_CORE) {
            s->vdec_core_ffa_off_calls++;
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            out[3] = 0ULL;
            return;
        }
        if (a3 == XRING_VCODEC_FFA_FID_CLK_DVFS) {
            out[0] = XRING_VCODEC_FFA_DIRECT_RESP_64;
            out[3] = s->fail_dvs ? (uint64_t)-7 : 0ULL;
            return;
        }
    }
    out[0] = XRING_VCODEC_FFA_ERROR_32;
}

static int mock_bus_clk(void *ctx, uint32_t clk_id, bool en, uint64_t rate_hz)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    (void)rate_hz;
    if (en && !s->media2_on) return -1;
    uint32_t bit = (clk_id == XRING_VCODEC_CLK_ACLK_MEDIA2_BUS) ? 1u :
                   ((clk_id == XRING_VCODEC_CLK_MEDIA2_NOC_DATA) ? 2u : 4u);
    if (en) s->bus_clk_mask |= bit; else s->bus_clk_mask &= ~bit;
    return 0;
}

static int mock_ns_flowctrl(void *ctx, uint32_t reg_id)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    (void)reg_id;
    return s->media2_on ? 0 : -1;
}

static int mock_tcu2_ctrl(void *ctx, bool on)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    int rc = xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &s->tcu2_wrap, false, on, 32u);
    if (rc == XRING_MSMMU_OK) s->tcu2_on = on;
    return rc;
}

static int mock_venc_clk(void *ctx, uint32_t clk_id, bool en, uint64_t rate_hz)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    (void)clk_id;
    if (en && !s->media2_on) return -1;
    s->venc_clk_on = en;
    s->venc_rate_hz = en ? rate_hz : 0ULL;
    return 0;
}

static int mock_xsp_reg(void *ctx, uint16_t part_id, uint32_t reg_id, bool en)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    struct XringVcodecFfaClient ffa;
    if (part_id != XRING_VCODEC_FFA_XSP1_PART_ID) return -2;
    if (reg_id == XRING_VCODEC_REG_VENC_SUBSYS && en &&
        (!s->venc_clk_on || s->venc_rate_hz != XRING_VCODEC_VENC_RATE_104M5_HZ)) {
        return -9;
    }
    if (xring_vcodec_ffa_init(&ffa, mock_ffa_smc, s) != 0) return -8;
    return xring_vcodec_ffa_regulator(&ffa, reg_id, en, NULL);
}

static int mock_dvs_lowtemp(void *ctx, bool *out_lt)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    *out_lt = s->low_temp;
    return 0;
}

static int mock_dvs_vote(void *ctx, uint32_t ch, uint32_t poll_id, uint64_t rate_hz)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    struct XringVcodecFfaClient ffa;
    (void)ch; (void)poll_id;
    if (xring_vcodec_ffa_init(&ffa, mock_ffa_smc, s) != 0) return -1;
    return xring_vcodec_ffa_clk_dvfs(&ffa, XRING_VCODEC_DVS_CFG_VENC,
                                     rate_hz > XRING_VCODEC_VENC_RATE_104M5_HZ);
}

static int mock_tbu4_ctrl(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (en && s->fail_tbu4) return -6;
    int rc = xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &s->tbu4_wrap, true, en, 32u);
    if (rc == XRING_MSMMU_OK && en) {
        xring_msmmu_program_sid_ports(mock_id_wr32, &s->id2_wrap, XRING_MSMMU_MEDIA2_VENC,
                                      sid, ssid, ssidv);
    }
    if (rc == XRING_MSMMU_OK) s->tbu4_on = en;
    return rc;
}

static int mock_axife_flush_cb(void *ctx)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (!s->venc_subsys_on) return -1;
    s->axife_flushes++;
    return 0;
}

static uint32_t mock_crg2_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (!s->media2_on || s->bus_clk_mask != 7u) {
        s->prot_faults++;
        return 0xFFFFFFFFu;
    }
    if (off == XRING_VCODEC_M2_CRG_CLKGT0_RO) return 0x0000920Du;
    if (off == XRING_VCODEC_M2_CRG_RST0_RO)   return 0x0000022Fu;
    return 0x00000044u;
}

static uint32_t mock_smmu2_ro_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (!s->media2_on || !s->tcu2_on) {
        s->prot_faults++;
        return 0xFFFFFFFFu;
    }
    if (off == XRING_MSMMU_REG_IDR0) return XRING_MSMMU_IDR0_LIVE;
    if (off == XRING_MSMMU_REG_IDR1) return XRING_MSMMU_IDR1_LIVE;
    if (off == XRING_MSMMU_REG_IDR3) return XRING_MSMMU_IDR3_LIVE;
    if (off == XRING_MSMMU_REG_IDR5) return XRING_MSMMU_IDR5_LIVE;
    return 0u;
}

static uint32_t mock_venc0_ro_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (!s->media2_on || !s->venc_subsys_on || !s->tbu4_on) {
        s->prot_faults++;
        return 0xFFFFFFFFu;
    }
    if (off == XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID) return XRING_VCODEC_VCMD_HW_ID_1_5_9;
    if (off == XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_HW_ID)  return 0x90001234u;
    if (off == XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_HWCFG) return 0x80000011u;
    return 0xBEEF0000u | (off >> 2);
}

static uint32_t mock_m1_crg_rd32(void *ctx, uint32_t off)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (off == XRING_VCODEC_M1_CRG_INTR_PU_VDEC) return s->gpc_vdec_intr;
    if (off == XRING_VCODEC_M1_CRG_CLKGT0_RO) return s->m1_clkgt0;
    if (off == XRING_VCODEC_M1_CRG_CLKGT2_RO) return s->m1_clkgt2;
    if (off == XRING_VCODEC_M1_CRG_CLKDIV2) return s->m1_clkdiv2;
    if (off == XRING_VCODEC_M1_CRG_RST0_RO) return s->m1_rst0;
    return 0u;
}

static void mock_m1_crg_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    if (off == XRING_VCODEC_M1_CRG_CLKGT0_W1S) {
        s->m1_clkgt0_last_w1s = val;
        s->m1_clkgt0 |= val;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT0_W1C) {
        s->m1_clkgt0_last_w1c = val;
        s->m1_clkgt0 &= ~val;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1S) {
        s->m1_clkgt2 |= val;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1C) {
        s->m1_clkgt2 &= ~val;
    } else if (off == XRING_VCODEC_M1_CRG_CLKDIV2) {
        s->m1_clkdiv2 = val;
    } else if (off == XRING_VCODEC_M1_CRG_RST0_W1S) {
        s->m1_rst0 |= val;
    } else if (off == XRING_VCODEC_M1_CRG_RST0_W1C) {
        s->m1_rst0 &= ~val;
    } else if (off == XRING_VCODEC_M1_CRG_DPU_DVFS_BYPASS) {
        s->dpu_dvfs_blocked = ((val & 1u) != 0u);
    } else if (off == XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC) {
        s->gpc_vdec_poll = val;
        if ((val & 1u) != 0u) {
            s->gpc_vdec_intr = XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT;
        } else {
            s->gpc_vdec_intr = XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT;
            s->vdec_core_on = false;
        }
    } else if (off == XRING_VCODEC_M1_CRG_INTR_CLR_VDEC) {
        s->gpc_vdec_intr = 0u;
    }
}

static int mock_tcu1_ctrl(void *ctx, bool en)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    int rc = xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &s->tcu1_wrap, false, en, 32u);
    if (rc == XRING_MSMMU_OK) s->tcu1_on = en;
    return rc;
}

static int mock_smmu1_hw_cfg(void *ctx, bool en)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    s->smmu1_hw_cfg_on = en;
    return 0;
}

static int mock_dvs1_ch_ctrl(void *ctx, bool unbypass)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    s->dvs_vdec_unbypassed = unbypass;
    return 0;
}

static int mock_axife1_ctrl(void *ctx, bool en)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    s->axife1_enabled = en;
    if (!en) s->axife1_flushes++;
    return 0;
}

static void mock_m1_udelay(void *ctx, uint32_t us)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    assert(us > 0u);
    s->m1_udelay_calls++;
}

static int mock_tbu0_ctrl(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    struct MockVcodecSilicon *s = (struct MockVcodecSilicon *)ctx;
    int rc = xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &s->tbu0_wrap, true, en, 32u);
    if (rc == XRING_MSMMU_OK && en) {
        xring_msmmu_program_sid_ports(mock_id_wr32, &s->id1_wrap, XRING_MSMMU_MEDIA1_VDEC,
                                      sid, ssid, ssidv);
    }
    if (rc == XRING_MSMMU_OK) s->tbu0_on = en;
    return rc;
}

/* ============================================================================
 * Unit Tests
 * ============================================================================ */

static void test_01_smmu_profiles_and_idr_caps(void)
{
    struct XringMsmmuProfile p2 = xring_msmmu_get_profile(XRING_MSMMU_MEDIA2_VENC);
    struct XringMsmmuProfile p1 = xring_msmmu_get_profile(XRING_MSMMU_MEDIA1_VDEC);
    struct XringMsmmuCaps caps;

    assert(p2.smmu_base == 0xE5400000ULL && p2.tcu_base == 0xE5600000ULL);
    assert(p2.tbu_base == 0xE5601100ULL && p2.id_base == 0xE5602000ULL);
    assert(p2.sid == 4u && p2.ssid == 8u && p2.ssidv == 1u && p2.id_port_count == 3u);
    assert(p2.min_s1_cd_max == 4u);
    assert(p2.iova_min == 0x100000000ULL && p2.iova_max == 0x200000000ULL);

    assert(p1.smmu_base == 0xE7800000ULL && p1.tcu_base == 0xE7A04000ULL);
    assert(p1.tbu_base == 0xE7A05000ULL && p1.id_base == 0xE7A03200ULL);
    assert(p1.sid == 2u && p1.ssid == 3u && p1.ssidv == 1u && p1.id_port_count == 2u);
    assert(p1.min_s1_cd_max == 2u);

    assert(xring_msmmu_decode_caps(XRING_MSMMU_IDR0_LIVE, XRING_MSMMU_IDR1_LIVE,
                                   XRING_MSMMU_IDR3_LIVE, XRING_MSMMU_IDR5_LIVE, &caps) == XRING_MSMMU_OK);
    assert(caps.s1p && caps.s2p && !caps.cohacc && caps.needs_sw_cache_maint);
    assert(caps.gran4k && caps.gran16k && caps.gran64k);
    assert(caps.oas_bits == 40u && caps.sid_bits == 8u && caps.ssid_bits == 20u);
    assert(caps.cmdq_log2size == 19u && caps.evtq_log2size == 19u);
    assert(xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) == XRING_MSMMU_OK);
    assert(xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA1_VDEC) == XRING_MSMMU_OK);

    /* Reject hardware without GRAN16K */
    caps.gran16k = false;
    assert(xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) == XRING_MSMMU_ERR_CAP);
    printf("  [PASS] test_01_smmu_profiles_and_idr_caps\n");
}

static void test_02_smmu_wrapper_qch_and_sid_ports(void)
{
    struct MockWrapper w;
    memset(&w, 0, sizeof(w));

    /* TCU on/off */
    assert(xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &w, false, true, 16u) == XRING_MSMMU_OK);
    assert((w.qch_regs[XRING_MSMMU_TCU_QCH_CG_CTRL >> 2] & XRING_MSMMU_QCH_CG_CTRL_EN) != 0u);
    assert(xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &w, false, false, 16u) == XRING_MSMMU_OK);
    assert(w.qch_regs[XRING_MSMMU_TCU_QCH_PD_CTRL >> 2] == 0u);

    /* VENC 3 ports (+0x80..+0xA0) and VDEC 2 ports (+0x00..+0x14) */
    xring_msmmu_program_sid_ports(mock_id_wr32, &w, XRING_MSMMU_MEDIA2_VENC, 4u, 8u, 1u);
    assert(w.id_regs[0x80u >> 2] == 4u && w.id_regs[0x84u >> 2] == 8u && w.id_regs[0x88u >> 2] == 1u);
    assert(w.id_regs[0x8Cu >> 2] == 4u && w.id_regs[0x90u >> 2] == 8u && w.id_regs[0x94u >> 2] == 1u);
    assert(w.id_regs[0x98u >> 2] == 4u && w.id_regs[0x9Cu >> 2] == 8u && w.id_regs[0xA0u >> 2] == 1u);

    xring_msmmu_program_sid_ports(mock_id_wr32, &w, XRING_MSMMU_MEDIA1_VDEC, 2u, 3u, 1u);
    assert(w.id_regs[0x00u >> 2] == 2u && w.id_regs[0x04u >> 2] == 3u && w.id_regs[0x08u >> 2] == 1u);
    assert(w.id_regs[0x0Cu >> 2] == 2u && w.id_regs[0x10u >> 2] == 3u && w.id_regs[0x14u >> 2] == 1u);

    /* Hung Q-channel times out cleanly */
    w.hang_qch = true;
    assert(xring_msmmu_qch_power_ctrl(mock_qch_rd32, mock_qch_wr32, &w, true, true, 8u) == XRING_MSMMU_ERR_TIMEOUT);
    printf("  [PASS] test_02_smmu_wrapper_qch_and_sid_ports\n");
}

static void test_03_smmu_ste_cd_pt16k_cohacc0_and_afbc(void)
{
    struct TestTablePool pool;
    struct XringMsmmuPtOps ops;
    struct XringMsmmuPt16k pt;
    struct XringMsmmuSte ste;
    struct XringMsmmuSteConfig scfg;
    struct XringMsmmuCd cd;
    struct XringMsmmuCdConfig ccfg;
    uint64_t pa_out = 0ULL, pte_out = 0ULL;

    test_pool_init(&pool);
    memset(&ops, 0, sizeof(ops));
    ops.alloc_table = test_alloc_16k;
    ops.free_table = test_free_16k;
    ops.pa_to_va = test_pa_to_va;
    ops.cache_clean = NULL; /* Must fail under COHACC=0! */

    assert(xring_msmmu_pt16k_init(&pt, &ops, &pool, 24u, 40u, false) == XRING_MSMMU_ERR_COHERENCY);

    ops.cache_clean = test_cache_clean;
    assert(xring_msmmu_pt16k_init(&pt, &ops, &pool, 24u, 40u, false) == XRING_MSMMU_OK);
    assert(pool.clean_ops == 1u);

    /* Reject out-of-window IOVA (< 4 GiB or >= 8 GiB), unaligned PA, and PA >= 40-bit OAS */
    assert(xring_msmmu_pt16k_map_page(&pt, 0x0FFFF0000ULL, 0x110000000ULL, XRING_MSMMU_MAP_READ) == XRING_MSMMU_ERR_IOVA_FENCE);
    assert(xring_msmmu_pt16k_map_page(&pt, 0x200000000ULL, 0x110000000ULL, XRING_MSMMU_MAP_READ) == XRING_MSMMU_ERR_IOVA_FENCE);
    assert(xring_msmmu_pt16k_map_page(&pt, 0x100000000ULL, 0x110001000ULL, XRING_MSMMU_MAP_READ) == XRING_MSMMU_ERR_ALIGN);
    assert(xring_msmmu_pt16k_map_page(&pt, 0x100000000ULL, (1ULL << 40), XRING_MSMMU_MAP_READ) == XRING_MSMMU_ERR_OAS);

    /* Map 3 scatter-gather 16 KiB pages + verify walk with sub-page offset + AFBC bit-38 */
    uint64_t sg_pas[3] = { 0x120000000ULL, 0x120040000ULL, 0x120080000ULL };
    assert(xring_msmmu_pt16k_map_sg(&pt, 0x100000000ULL, sg_pas, 3u,
                                    XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE | XRING_MSMMU_MAP_NOEXEC) == XRING_MSMMU_OK);
    assert(pt.mapped_pages == 3u);
    assert(xring_msmmu_pt16k_walk(&pt, 0x100004123ULL, &pa_out, &pte_out) == XRING_MSMMU_OK);
    assert(pa_out == (0x120040000ULL | 0x123ULL));
    assert((pte_out & XRING_MSMMU_LPAE_PTE_PXN) != 0ULL && (pte_out & XRING_MSMMU_LPAE_PTE_UXN) != 0ULL);

    assert(xring_msmmu_pt16k_map_page(&pt, 0x100010000ULL, 0x1200C0000ULL,
                                      XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_AFBC_SIDEBAND) == XRING_MSMMU_OK);
    assert(xring_msmmu_pt16k_walk(&pt, 0x100010000ULL, &pa_out, &pte_out) == XRING_MSMMU_OK);
    assert((pte_out & XRING_MSMMU_AFBC_PA_BIT38) != 0ULL);

    /* Unmap and confirm NOT_MAPPED */
    assert(xring_msmmu_pt16k_unmap_page(&pt, 0x100004000ULL) == XRING_MSMMU_OK);
    assert(xring_msmmu_pt16k_walk(&pt, 0x100004000ULL, &pa_out, NULL) == XRING_MSMMU_ERR_NOT_MAPPED);

    /* STE & CD non-coherent (COHACC=0) validation */
    memset(&ccfg, 0, sizeof(ccfg));
    ccfg.ssid = 8u; ccfg.asid = 1u; ccfg.tg0 = XRING_MSMMU_CD_TG0_16K; ccfg.t0sz = 24u;
    ccfg.ips = XRING_MSMMU_CD_IPS_40BIT; ccfg.oas_bits = 40u; ccfg.ttb0_pa = pt.l1_pa; ccfg.cohacc = false;
    assert(xring_msmmu_build_cd_s1(&cd, &ccfg, test_cache_clean, &pool) == XRING_MSMMU_OK);
    assert(xring_msmmu_cd_is_noncoherent(&cd));
    assert((cd.dw[0] & XRING_MSMMU_CD_0_V) != 0ULL && (cd.dw[0] & XRING_MSMMU_CD_0_AA64) != 0ULL);

    memset(&scfg, 0, sizeof(scfg));
    scfg.inst = XRING_MSMMU_MEDIA2_VENC;
    scfg.sid = 4u; scfg.s1_cd_max = 3u; /* Too small for SSID=8! */
    scfg.s1_fmt = XRING_MSMMU_STE_0_S1FMT_LINEAR; scfg.s1_ctx_ptr_pa = 0x104000400ULL;
    scfg.oas_bits = 40u; scfg.cohacc = false;
    assert(xring_msmmu_build_ste_s1(&ste, &scfg, test_cache_clean, &pool) == XRING_MSMMU_ERR_CAP);
    scfg.s1_cd_max = 4u;
    assert(xring_msmmu_build_ste_s1(&ste, &scfg, test_cache_clean, &pool) == XRING_MSMMU_OK);
    assert((ste.dw[0] & XRING_MSMMU_STE_0_V) != 0ULL);

    test_pool_destroy(&pool);
    printf("  [PASS] test_03_smmu_ste_cd_pt16k_cohacc0_and_afbc\n");
}

static void test_04_smmu_hw_enable_cmdq_evtq_and_ctx_map(void)
{
    struct TestTablePool pool;
    struct MockSmmuMmio mmio;
    struct XringMsmmuHwOps hw_ops;
    struct XringMsmmuHwEnableCfg ecfg;
    struct XringMsmmuContext mctx;
    struct XringMsmmuCtxInitParams ip;
    struct XringMsmmuSte ste_tbl[16];
    struct XringMsmmuCd cd_tbl[16];
    struct XringMsmmuCmd cmdq_buf[32];
    struct XringMsmmuEvtRaw evtq_buf[32];
    struct XringMsmmuEvtDecoded evt;
    uint64_t iova = 0ULL;

    test_pool_init(&pool);
    memset(&mmio, 0, sizeof(mmio));
    mmio.auto_consume = true;
    memset(ste_tbl, 0, sizeof(ste_tbl));
    memset(cd_tbl, 0, sizeof(cd_tbl));
    memset(cmdq_buf, 0, sizeof(cmdq_buf));
    memset(evtq_buf, 0, sizeof(evtq_buf));

    hw_ops.rd32 = mock_smmu_rd32;
    hw_ops.wr32 = mock_smmu_wr32;
    hw_ops.wr64 = mock_smmu_wr64;

    memset(&ecfg, 0, sizeof(ecfg));
    ecfg.strtab_base_pa = 0x104100000ULL;
    ecfg.strtab_log2size = 4u; /* 16 STEs linear */
    ecfg.strtab_2lvl = false;
    ecfg.cmdq_base_pa = 0x104110000ULL;
    ecfg.cmdq_log2size = 5u;
    ecfg.cmdq_entries = cmdq_buf;
    ecfg.cache_clean = test_cache_clean;
    ecfg.cache_ctx = &pool;
    ecfg.evtq_base_pa = 0x104120000ULL;
    ecfg.evtq_log2size = 5u;
    ecfg.cohacc = false;
    ecfg.poll_limit = 64u;

    /* Verify 128 KiB SMMUv3 MMIO window covers Page-1 EVTQ_PROD (0x100A8) & EVTQ_CONS (0x100AC) */
    assert(XRING_MSMMU_MEDIA2_SIZE == 0x20000ULL);
    assert(XRING_MSMMU_MEDIA1_SIZE == 0x20000ULL);
    assert(XRING_MSMMU_REG_EVTQ_PROD + 4ULL <= XRING_MSMMU_MEDIA2_SIZE);
    assert(XRING_MSMMU_REG_EVTQ_CONS + 4ULL <= XRING_MSMMU_MEDIA2_SIZE);

    /* Verify IRQ_CTRL=0 clear + pre-SMMUEN CFGI_ALL + TLBI_NSNH_ALL + CMD_SYNC */
    mmio.irq_ctrl = 0x7u;
    assert(xring_msmmu_hw_enable(&hw_ops, &mmio, &ecfg) == XRING_MSMMU_OK);
    assert(mmio.irq_ctrl == 0u);
    assert(mmio.cmd_pushes == 4u && mmio.cmdq_prod == 3u && mmio.cmdq_cons == 3u); /* 1 reset write + 3 cmds */
    assert((cmdq_buf[0].dw[0] & 0xFFULL) == XRING_MSMMU_CMD_CFGI_ALL);
    assert((cmdq_buf[1].dw[0] & 0xFFULL) == XRING_MSMMU_CMD_TLBI_NSNH_ALL);
    assert((cmdq_buf[2].dw[0] & 0xFFULL) == XRING_MSMMU_CMD_SYNC);
    assert((mmio.cr0 & (XRING_MSMMU_CR0_SMMUEN | XRING_MSMMU_CR0_CMDQEN | XRING_MSMMU_CR0_EVTQEN)) ==
           (XRING_MSMMU_CR0_SMMUEN | XRING_MSMMU_CR0_CMDQEN | XRING_MSMMU_CR0_EVTQEN));

    memset(&ip, 0, sizeof(ip));
    ip.inst = XRING_MSMMU_MEDIA2_VENC;
    ip.asid = 1u;
    ip.cohacc = false;
    ip.ste_slot = &ste_tbl[4];
    ip.cd_table = cd_tbl;
    ip.cd_table_pa = 0x104101000ULL;
    ip.cmdq_entries = cmdq_buf;
    ip.cmdq_base_pa = ecfg.cmdq_base_pa;
    ip.cmdq_log2_entries = 5u;
    ip.evtq_entries = evtq_buf;
    ip.evtq_base_pa = ecfg.evtq_base_pa;
    ip.evtq_log2_entries = 5u;
    ip.pt_ops.alloc_table = test_alloc_16k;
    ip.pt_ops.free_table = test_free_16k;
    ip.pt_ops.pa_to_va = test_pa_to_va;
    ip.pt_ops.cache_clean = test_cache_clean;
    ip.pt_ctx = &pool;
    ip.q_ops.rd32 = mock_smmu_rd32;
    ip.q_ops.wr32 = mock_smmu_wr32;
    ip.q_ops.cache_clean = test_cache_clean;
    ip.q_ops.cache_inval = test_cache_inval;
    ip.q_ctx = &mmio;
    ip.cache_clean = test_cache_clean;
    ip.cache_inval = test_cache_inval;
    ip.cache_ctx = &pool;

    assert(xring_msmmu_ctx_init(&mctx, &ip) == XRING_MSMMU_OK);
    assert(mctx.smmu_cmds_issued == 4u); /* CFGI_STE + CFGI_CD + TLBI_NH_ASID + SYNC */
    assert(mctx.cmdq.prod == 7u && mmio.cmd_pushes == 8u); /* Synced with 3 pre-SMMUEN cmds (+1 reset write) */

    /* Map 4 pages -> unmap -> verify TLBI + SYNC issued and cache maintained */
    uint64_t pas[4] = { 0x130000000ULL, 0x130004000ULL, 0x130008000ULL, 0x13000C000ULL };
    assert(xring_msmmu_ctx_map_sg(&mctx, pas, 4u, XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &iova) == XRING_MSMMU_OK);
    assert(iova == XRING_MSMMU_IOVA_MIN);
    assert(xring_msmmu_ctx_unmap(&mctx, iova) == XRING_MSMMU_OK);

    /* Inject F_TRANSLATION event into EVTQ and verify decode + COHACC=0 cache inval */
    evtq_buf[0].dw[0] = (uint64_t)XRING_MSMMU_EVT_F_TRANSLATION | XRING_MSMMU_EVTQ_0_SSV |
                        ((uint64_t)8u << XRING_MSMMU_EVTQ_0_SSID_SHIFT) |
                        ((uint64_t)4u << XRING_MSMMU_EVTQ_0_SID_SHIFT);
    evtq_buf[0].dw[1] = XRING_MSMMU_EVTQ_1_RNW;
    evtq_buf[0].dw[2] = 0x100040000ULL;
    evtq_buf[0].dw[3] = 0ULL;
    mmio.evtq_prod = 1u;
    assert(xring_msmmu_evtq_pop(&mctx.evtq, &evt) == XRING_MSMMU_OK);
    assert(evt.event_id == XRING_MSMMU_EVT_F_TRANSLATION && evt.sid == 4u && evt.ssid == 8u && evt.ssidv && evt.rnw);
    assert(evt.iova == 0x100040000ULL && evt.is_known_fault);
    assert(pool.inval_ops > 0u && pool.clean_ops > 0u);

    /* Clean disable */
    assert(xring_msmmu_hw_disable(&hw_ops, &mmio, 64u) == XRING_MSMMU_OK);
    assert(mmio.cr0 == 0u);

    test_pool_destroy(&pool);
    printf("  [PASS] test_04_smmu_hw_enable_cmdq_evtq_and_ctx_map\n");
}

static void test_05_policy_and_smc_0xc3000c00_hard_block(void)
{
    struct XringVcodecPolicy pol;
    struct XringVcodecFfaClient ffa;
    struct MockVcodecSilicon sil;
    uint64_t out[8];

    memset(&sil, 0, sizeof(sil));

    /* Default policy is strictly OFF */
    xring_vcodec_policy_init(&pol);
    assert(pol.hw_mode == XRING_VCODEC_HW_OFF);
    assert(!xring_vcodec_policy_allows_live_hw(&pol));

    /* QEMU bypass forces zero live HW even if hw_mode == 3 */
    xring_vcodec_policy_apply(&pol, XRING_VCODEC_HW_BRIDGE_ACTIVE, 1u, 1u);
    assert(pol.is_qemu && !xring_vcodec_policy_allows_live_hw(&pol));

    /* Invalid out-of-range knob clamps safely to OFF */
    xring_vcodec_policy_apply(&pol, 99u, 0u, 0u);
    assert(pol.hw_mode == XRING_VCODEC_HW_OFF && !xring_vcodec_policy_allows_live_hw(&pol));

    /* Valid live silicon mode */
    xring_vcodec_policy_apply(&pol, XRING_VCODEC_HW_PROBE_CYCLE, 0u, 0u);
    assert(xring_vcodec_policy_allows_live_hw(&pol));

    /* Hard block on SMC 0xC3000C00 */
    assert(xring_vcodec_smc_is_forbidden(XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL));
    assert(!xring_vcodec_smc_is_forbidden(XRING_VCODEC_FFA_DIRECT_REQ_64));
    assert(xring_vcodec_ffa_init(&ffa, mock_ffa_smc, &sil) == 0);
    assert(xring_vcodec_smc_guarded_call(&ffa, XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL,
                                         0x0Du, 0, 0, 0, 0, 0, 0, out) == XRING_VCODEC_ERR_FORBIDDEN_SMC);
    assert(ffa.forbidden_smc_blocked == 1u);
    assert(sil.smc_c00_seen == 0u); /* NEVER reached underlying smc callback! */
    printf("  [PASS] test_05_policy_and_smc_0xc3000c00_hard_block\n");
}

static void test_06_venc_power_fsm_probe1_probe2_and_rollback(void)
{
    struct MockVcodecSilicon sil;
    struct XringVcodecVencProbeOps pops;
    struct XringVcodecVencProbeResult res;

    memset(&sil, 0, sizeof(sil));
    memset(&pops, 0, sizeof(pops));
    pops.preflight.vote_mng_rd32 = mock_vote_rd32;
    pops.preflight.dvs_media_rd32 = mock_dvs_rd32;
    pops.preflight.smc = mock_ffa_smc;
    pops.preflight.smc_ctx = &sil;
    pops.preflight.ctx = &sil;

    pops.pm_ops.vote_mng_rd32 = mock_vote_rd32;
    pops.pm_ops.vote_mng_wr32 = mock_vote_wr32;
    pops.pm_ops.media2_bus_clk_ctrl = mock_bus_clk;
    pops.pm_ops.ns_flowctrl_cfg = mock_ns_flowctrl;
    pops.pm_ops.smmu_tcu_ctrl = mock_tcu2_ctrl;
    pops.pm_ops.venc_clk_ctrl = mock_venc_clk;
    pops.pm_ops.venc_xsp_regulator = mock_xsp_reg;
    pops.pm_ops.dvs_read_lowtemp = mock_dvs_lowtemp;
    pops.pm_ops.dvs_vote_rate = mock_dvs_vote;
    pops.pm_ops.smmu_tbu4_ctrl = mock_tbu4_ctrl;
    pops.pm_ops.axife_flush = mock_axife_flush_cb;
    pops.pm_ctx = &sil;

    pops.media2_crg_rd32 = mock_crg2_rd32;
    pops.smmu_rd32 = mock_smmu2_ro_rd32;
    pops.venc_rd32 = mock_venc0_ro_rd32;
    pops.ro_ctx = &sil;

    /* Probe 1 RO preflight alone: zero protected MMIO touches */
    struct XringVcodecPreflightResult pf;
    assert(xring_vcodec_run_preflight(&pops.preflight, &pf) == 0);
    assert(pf.vote_arb2_idle && pf.xsp1_online && pf.protected_mmio_touches == 0u);

    /* Probe 2 full cycle: power-on -> RO IDs/Fuses -> AXIFE flush -> power-off */
    assert(xring_vcodec_run_venc_probe(&pops, &res) == 0);
    assert(res.powered_off_clean && !sil.media2_on && !sil.venc_subsys_on && !sil.tcu2_on && !sil.tbu4_on);
    assert(sil.prot_faults == 0u && sil.smc_c00_seen == 0u && sil.axife_flushes == 1u);
    assert(res.smmu_idr_exact_match && res.smmu_caps_valid && !res.smmu_caps.cohacc);
    assert(res.vcmd_id.valid && res.vcmd_id.raw == XRING_VCODEC_VCMD_HW_ID_1_5_9);
    assert(res.vce_id.valid && res.vce_id.raw == 0x90001234u);
    assert(sil.id2_wrap.id_regs[0x80u >> 2] == 4u && sil.id2_wrap.id_regs[0x84u >> 2] == 8u);

    /* Low-temp clamping check: 960 MHz clamped to 600 MHz */
    sil.low_temp = true;
    struct XringVcodecVencPmFsm fsm;
    assert(xring_vcodec_venc_pm_init(&fsm, &pops.pm_ops, &sil) == XRING_VCODEC_PM_OK);
    assert(!xring_vcodec_venc_mmio_addr_allowed(&fsm, 0xE5300000ULL));
    assert(xring_vcodec_venc_pm_power_on(&fsm, XRING_VCODEC_VENC_RATE_960M_HZ) == XRING_VCODEC_PM_OK);
    assert(fsm.low_temp_clamped && fsm.current_rate_hz == XRING_VCODEC_VENC_RATE_600M_HZ);
    assert(xring_vcodec_venc_mmio_addr_allowed(&fsm, 0xE5300000ULL));
    assert(xring_vcodec_venc_pm_power_off(&fsm) == XRING_VCODEC_PM_OK);
    assert(!xring_vcodec_venc_mmio_addr_allowed(&fsm, 0xE5300000ULL));

    /* Rollback on xsp1 failure leaves media2 cleanly OFF */
    sil.fail_xsp_venc_on = true;
    assert(xring_vcodec_run_venc_probe(&pops, &res) != 0);
    assert(res.powered_off_clean && !sil.media2_on && !sil.tcu2_on && sil.prot_faults == 0u);
    printf("  [PASS] test_06_venc_power_fsm_probe1_probe2_and_rollback\n");
}

static void test_07_vdec_display_guard_gpc_and_submod_validation(void)
{
    struct MockVcodecSilicon sil;
    struct XringVcodecVdecPmOps vops;
    struct XringVcodecVdecPmFsm vfsm;
    struct XringVcodecVcdHwIdInfo vcd_id;
    uint32_t win_off = 0u;

    memset(&sil, 0, sizeof(sil));
    sil.media1_on = true; /* Live 3.2K DPU display owns media1_subsys! */

    memset(&vops, 0, sizeof(vops));
    vops.media1_crg_rd32 = mock_m1_crg_rd32;
    vops.media1_crg_wr32 = mock_m1_crg_wr32;
    vops.xsp_regulator = mock_xsp_reg;
    vops.smmu_tbu0_ctrl = mock_tbu0_ctrl;
    vops.smmu_tcu_ctrl = mock_tcu1_ctrl;
    vops.smmu_hw_cfg = mock_smmu1_hw_cfg;
    vops.dvs_ch_ctrl = mock_dvs1_ch_ctrl;
    vops.axife_ctrl = mock_axife1_ctrl;
    vops.udelay_fn = mock_m1_udelay;

    assert(XRING_VCODEC_M1_CRG_CLKST2 == 0x0030u);

    /* Pre-enable one TCU clock bit (bit 4) to verify exact TCU restore bitmask (only bit 19 toggled) */
    sil.m1_clkgt0 = (1u << 4);
    assert(xring_vcodec_vdec_pm_init(&vfsm, &vops, &sil, true /* preserve_media1_display */) == XRING_VCODEC_PM_OK);
    assert(vfsm.preserve_media1_display);

    /* Power on VDEC: vdec_subsys (0x11) -> TCU/SMMU/TBU0 -> DVS/CLKS -> DPU DVFS bypass + GPC -> vdec_core (0x0C) -> AXIFE */
    assert(xring_vcodec_vdec_pm_power_on(&vfsm) == XRING_VCODEC_PM_OK);
    assert(sil.vdec_subsys_on && sil.vdec_core_on && sil.dpu_dvfs_blocked && sil.tbu0_on);
    assert(sil.tcu1_on && sil.smmu1_hw_cfg_on && sil.dvs_vdec_unbypassed && sil.axife1_enabled);
    assert(sil.m1_clkgt0_last_w1s == (1u << 19) && (sil.m1_clkgt0 & XRING_VCODEC_M1_CLKGT0_TCU_MASK) == XRING_VCODEC_M1_CLKGT0_TCU_MASK);
    assert(sil.m1_clkdiv2 == XRING_VCODEC_M1_CLKDIV2_SC_GT_VDEC_HIWORD);
    assert((sil.m1_clkgt2 & XRING_VCODEC_M1_CLKGT2_VDEC_MASK) == XRING_VCODEC_M1_CLKGT2_VDEC_MASK);
    assert((sil.m1_rst0 & (XRING_VCODEC_M1_RST0_TCU_BIT | XRING_VCODEC_M1_RST0_VDEC_MASK)) ==
           (XRING_VCODEC_M1_RST0_TCU_BIT | XRING_VCODEC_M1_RST0_VDEC_MASK));
    assert(sil.m1_udelay_calls >= 2u); /* Reset deassertion settle delays */
    assert(sil.vdec_core_ffa_on_calls == 1u && sil.vdec_core_ffa_off_calls == 0u);
    assert(sil.id1_wrap.id_regs[0x00u >> 2] == 2u && sil.id1_wrap.id_regs[0x04u >> 2] == 3u && sil.id1_wrap.id_regs[0x08u >> 2] == 1u);
    assert(xring_vcodec_vdec_mmio_allowed(&vfsm));

    /* Power off VDEC: AXIFE flush -> GPC off + DPU DVFS unbypass (NO FF-A on vdec_core off!) ->
     * VDEC non-AO clocks gated -> TBU0 off -> SMMU off -> TCU off -> exact TCU clk restore -> vdec_subsys off; media1_on MUST stay true! */
    assert(xring_vcodec_vdec_pm_power_off(&vfsm) == XRING_VCODEC_PM_OK);
    assert(!sil.vdec_subsys_on && !sil.vdec_core_on && !sil.dpu_dvfs_blocked && !sil.tbu0_on);
    assert(!sil.tcu1_on && !sil.smmu1_hw_cfg_on && !sil.dvs_vdec_unbypassed && !sil.axife1_enabled && sil.axife1_flushes == 1u);
    assert(sil.m1_clkgt0_last_w1c == (1u << 19) && sil.m1_clkgt0 == (1u << 4)); /* Pre-existing bit 4 preserved! */
    assert((sil.m1_clkgt2 & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) == 0u);
    assert(sil.vdec_core_ffa_off_calls == 0u);
    assert(sil.media1_on); /* Display power domain preserved! */

    /* Rollback test: xsp_regulator(VDEC_CORE, true) fails AFTER GPC PWR_ON_DONE -> GPC MUST be disabled! */
    sil.fail_xsp_vdec_core_on = true;
    sil.gpc_vdec_intr = 0u;
    sil.gpc_vdec_poll = 0u;
    assert(xring_vcodec_vdec_pm_init(&vfsm, &vops, &sil, true) == XRING_VCODEC_PM_OK);
    assert(xring_vcodec_vdec_pm_power_on(&vfsm) == XRING_VCODEC_PM_ERR_XSP);
    assert(vfsm.fail_stage == 46u);
    assert(sil.gpc_vdec_poll == XRING_VCODEC_M1_GPC_HIMASK_DISABLE);
    assert(sil.gpc_vdec_intr == XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT);
    assert(!sil.dpu_dvfs_blocked && !sil.tbu0_on && !sil.smmu1_hw_cfg_on && !sil.tcu1_on && !sil.vdec_subsys_on);
    assert(!vfsm.vdec_gpc_on && !vfsm.vdec_core_on && sil.media1_on);
    sil.fail_xsp_vdec_core_on = false;

    /* Fast-path test: gpc_was_already_on skips GPC enable/disable and DPU DVFS bypass */
    sil.gpc_vdec_intr = XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT;
    sil.gpc_vdec_poll = 0u;
    assert(xring_vcodec_vdec_pm_init(&vfsm, &vops, &sil, true) == XRING_VCODEC_PM_OK);
    assert(xring_vcodec_vdec_pm_power_on(&vfsm) == XRING_VCODEC_PM_OK);
    assert(vfsm.gpc_was_already_on && vfsm.vdec_gpc_on && vfsm.vdec_core_on);
    assert(!sil.dpu_dvfs_blocked && sil.gpc_vdec_poll == 0u);
    assert(xring_vcodec_vdec_pm_power_off(&vfsm) == XRING_VCODEC_PM_OK);
    assert(sil.gpc_vdec_poll == 0u && sil.media1_on);

    /* VDEC submodule offsets & VC9000D HW ID (0x9001xxxx) */
    assert(xring_vcodec_validate_submod_offset(XRING_VCODEC_ENGINE_VDEC, XRING_VCODEC_SUBMOD_VCMD, 0x00u, &win_off) == XRING_VCODEC_REG_OK && win_off == 0x0000u);
    assert(xring_vcodec_validate_submod_offset(XRING_VCODEC_ENGINE_VDEC, XRING_VCODEC_SUBMOD_AXIFE0, 0x00u, &win_off) == XRING_VCODEC_REG_OK && win_off == 0x0400u);
    assert(xring_vcodec_validate_submod_offset(XRING_VCODEC_ENGINE_VDEC, XRING_VCODEC_SUBMOD_MAIN, 0x4D4u, &win_off) == XRING_VCODEC_REG_OK && win_off == 0x0CD4u);
    assert(xring_vcodec_validate_submod_offset(XRING_VCODEC_ENGINE_VDEC, XRING_VCODEC_SUBMOD_EFBC, 0x00u, &win_off) == XRING_VCODEC_REG_ERR_ABSENT);
    assert(xring_vcodec_decode_vcd_hw_id(0x90012345u, &vcd_id) == XRING_VCODEC_REG_OK && vcd_id.valid && vcd_id.product_id == 0x9001u);
    assert(xring_vcodec_decode_vcd_hw_id(0x90001234u, &vcd_id) == XRING_VCODEC_REG_ERR_HW_ID);

    /* VDEC v1.3: VCMD RREG(0x9001) 1-shot probe builder (56B = 4 cmds) word-level & edge-case checks */
    {
        uint32_t rreg_cb[32];
        uint32_t rreg_bytes = 0u, rreg_instrs = 0u;
        const uint64_t dst = 0x104001000ULL;
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), dst, &rreg_bytes) == XRING_VCODEC_VCMD_OK);
        assert(rreg_bytes == 56u);
        assert(xring_vcodec_vcmd_verify_stream(rreg_cb, rreg_bytes / 4u, &rreg_instrs) == XRING_VCODEC_VCMD_OK);
        assert(rreg_instrs == 4u);
        /* Cmd 0: RREG 1 reg @ VCMD+0x0000 -> dst+0x000 */
        assert(rreg_cb[0] == (XRING_VCODEC_VCMD_OP_RREG | (1u << 16) | XRING_VCODEC_VDEC_OFF_VCMD));
        assert(rreg_cb[1] == (uint32_t)(dst & 0xFFFFFFFFULL) && rreg_cb[2] == (uint32_t)(dst >> 32) && rreg_cb[3] == 0u);
        /* Cmd 1: RREG 64 regs @ MAIN+0x0800 -> dst+0x100 */
        assert(rreg_cb[4] == (XRING_VCODEC_VCMD_OP_RREG | (64u << 16) | XRING_VCODEC_VDEC_OFF_MAIN));
        assert(rreg_cb[5] == (uint32_t)((dst + 0x100ULL) & 0xFFFFFFFFULL) && rreg_cb[6] == (uint32_t)((dst + 0x100ULL) >> 32) && rreg_cb[7] == 0u);
        /* Cmd 2: RREG 2 regs @ MAIN+309*4 -> dst+0x200 */
        assert(rreg_cb[8] == (XRING_VCODEC_VCMD_OP_RREG | (2u << 16) | (XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u)));
        assert(rreg_cb[9] == (uint32_t)((dst + 0x200ULL) & 0xFFFFFFFFULL) && rreg_cb[10] == (uint32_t)((dst + 0x200ULL) >> 32) && rreg_cb[11] == 0u);
        /* Cmd 3: END */
        assert(rreg_cb[12] == XRING_VCODEC_VCMD_OP_END && rreg_cb[13] == 0u);
        /* Edge cases: NULL, dst=0, cap<56, misaligned, 40-bit span overflow */
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(NULL, sizeof(rreg_cb), dst, &rreg_bytes) == XRING_VCODEC_VCMD_ERR_INVAL);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), dst, NULL) == XRING_VCODEC_VCMD_ERR_INVAL);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), 0ULL, &rreg_bytes) == XRING_VCODEC_VCMD_ERR_INVAL);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, 48u, dst, &rreg_bytes) == XRING_VCODEC_VCMD_ERR_OVERFLOW);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), 0x104001004ULL, &rreg_bytes) == XRING_VCODEC_VCMD_ERR_INVAL);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), (1ULL << 40) - 0x200ULL, &rreg_bytes) == XRING_VCODEC_REG_ERR_DMA_FENCE);
        assert(xring_vcodec_build_vdec_rreg_probe_cmdbuf(rreg_cb, sizeof(rreg_cb), (1ULL << 40), &rreg_bytes) == XRING_VCODEC_REG_ERR_DMA_FENCE);
    }
    printf("  [PASS] test_07_vdec_display_guard_gpc_and_submod_validation\n");
}

static void test_08_dual_vcmd_builder_chaining_and_bridge_submit(void)
{
    struct TestTablePool pool;
    struct MockSmmuMmio mmio;
    struct XringMsmmuSte ste_tbl[16];
    struct XringMsmmuCd cd_tbl[16];
    struct XringMsmmuCmd cmdq_buf[32];
    struct XringMsmmuEvtRaw evtq_buf[32];
    struct XringVcodecBridge br;
    struct XringVcodecBridgeInitParams bp;
    uint32_t cb0[256], cb1[256], vdec_cb[256];
    uint8_t status_buf[2048], bs_buf[4096];
    uint64_t iova_y = 0ULL, iova_uv = 0ULL, iova_bs = 0ULL, iova_st = 0ULL, iova_cb0 = 0ULL, iova_cb1 = 0ULL;
    uint16_t id0 = 0u, id1 = 0u;
    uint32_t b0 = 0u, b1 = 0u, done = 0u;

    test_pool_init(&pool);
    memset(&mmio, 0, sizeof(mmio));
    mmio.auto_consume = true;
    memset(ste_tbl, 0, sizeof(ste_tbl));
    memset(cd_tbl, 0, sizeof(cd_tbl));
    memset(cmdq_buf, 0, sizeof(cmdq_buf));
    memset(evtq_buf, 0, sizeof(evtq_buf));

    memset(&bp, 0, sizeof(bp));
    bp.engine = XRING_VCODEC_ENGINE_VENC;
    bp.smmu_params.inst = XRING_MSMMU_MEDIA2_VENC;
    bp.smmu_params.asid = 1u;
    bp.smmu_params.cohacc = false;
    bp.smmu_params.ste_slot = &ste_tbl[4];
    bp.smmu_params.cd_table = cd_tbl;
    bp.smmu_params.cd_table_pa = 0x104200000ULL;
    bp.smmu_params.cmdq_entries = cmdq_buf;
    bp.smmu_params.cmdq_base_pa = 0x104210000ULL;
    bp.smmu_params.cmdq_log2_entries = 5u;
    bp.smmu_params.evtq_entries = evtq_buf;
    bp.smmu_params.evtq_base_pa = 0x104220000ULL;
    bp.smmu_params.evtq_log2_entries = 5u;
    bp.smmu_params.pt_ops.alloc_table = test_alloc_16k;
    bp.smmu_params.pt_ops.free_table = test_free_16k;
    bp.smmu_params.pt_ops.pa_to_va = test_pa_to_va;
    bp.smmu_params.pt_ops.cache_clean = test_cache_clean;
    bp.smmu_params.pt_ctx = &pool;
    bp.smmu_params.q_ops.rd32 = mock_smmu_rd32;
    bp.smmu_params.q_ops.wr32 = mock_smmu_wr32;
    bp.smmu_params.q_ops.cache_clean = test_cache_clean;
    bp.smmu_params.q_ops.cache_inval = test_cache_inval;
    bp.smmu_params.q_ctx = &mmio;
    bp.smmu_params.cache_clean = test_cache_clean;
    bp.smmu_params.cache_inval = test_cache_inval;
    bp.smmu_params.cache_ctx = &pool;
    bp.vcmd_slots = 16u;

    assert(xring_vcodec_bridge_init(&br, &bp) == 0);

    uint64_t pa1[1] = { 0x140000000ULL };
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ, &iova_y) == XRING_MSMMU_OK);
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ, &iova_uv) == XRING_MSMMU_OK);
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &iova_bs) == XRING_MSMMU_OK);
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ | XRING_MSMMU_MAP_WRITE, &iova_st) == XRING_MSMMU_OK);
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ, &iova_cb0) == XRING_MSMMU_OK);
    assert(xring_msmmu_ctx_map_sg(&br.smmu, pa1, 1u, XRING_MSMMU_MAP_READ, &iova_cb1) == XRING_MSMMU_OK);

    struct XringVcodecVencJob j0, j1;
    memset(&j0, 0, sizeof(j0));
    j0.in_y_iova = iova_y; j0.in_y_size = 16384ULL;
    j0.in_uv_iova = iova_uv; j0.in_uv_size = 16384ULL;
    j0.out_bs_iova = iova_bs; j0.out_bs_size = 16384ULL;
    j0.status_iova = iova_st;
    j0.cmdbuf_va = cb0; j0.cmdbuf_iova = iova_cb0; j0.cmdbuf_cap_bytes = sizeof(cb0);
    j1 = j0; j1.cmdbuf_va = cb1; j1.cmdbuf_iova = iova_cb1;

    assert(xring_vcodec_bridge_submit_venc(&br, &j0, &id0, &b0) == 0);
    assert(xring_vcodec_bridge_submit_venc(&br, &j1, &id1, &b1) == 0);
    /* Verify cb0's trailing JMP was automatically patched with JMP_RDY=1 pointing to cb1! */
    assert((cb0[br.vcmd_ring.slots[id0].jmp_word_off] & XRING_VCODEC_VCMD_JMP_RDY_BIT) != 0u);
    assert(cb0[br.vcmd_ring.slots[id0].jmp_word_off + 1u] == (uint32_t)(iova_cb1 & 0xFFFFFFFFULL));
    assert(cb0[br.vcmd_ring.slots[id0].jmp_word_off + 2u] == (uint32_t)(iova_cb1 >> 32));

    assert(xring_vcodec_bridge_complete(&br, XRING_VCODEC_VCMD_IRQ_END, 2u,
                                        status_buf, sizeof(status_buf),
                                        bs_buf, sizeof(bs_buf), &done) == 0);
    assert(done == 2u && br.vcmd_ring.in_flight == 0u && br.jobs_completed == 2u);
    assert(pool.clean_ops > 0u && pool.inval_ops >= 2u);

    /* Verify guaranteed-completing VENC DMA round-trip (WREG + RREG + END, zero STALL) */
    uint32_t rt_bytes = 0u, rt_instrs = 0u;
    assert(XRING_VCODEC_VCMD_REG_TIMEOUT == 0x4Cu);
    assert(XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB == 0x50u);
    assert(XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB == 0x54u);
    assert(XRING_VCODEC_VCMD_REG_EXE_LENGTH == 0x58u);
    assert(XRING_VCODEC_VCMD_REG_AXI_CFG == 0x5Cu);
    assert(XRING_VCODEC_VCMD_REG_RDY_CNT == 0x60u);
    assert(XRING_VCODEC_VCMD_REG_EXT_INT_GATE == 0x64u);
    assert(XRING_VCODEC_VCMD_REG_EXE_ID == 0x68u);
    assert(xring_vcodec_build_venc_dma_roundtrip_cmdbuf(&j0, &rt_bytes) == 0);
    assert(rt_bytes >= 32u && (rt_bytes & 7u) == 0u);
    assert(xring_vcodec_vcmd_verify_stream(cb0, rt_bytes / 4u, &rt_instrs) == XRING_VCODEC_VCMD_OK);
    assert(rt_instrs == 6u);
    assert((cb0[(rt_bytes / 4u) - 2u] & XRING_VCODEC_VCMD_OP_MASK) == XRING_VCODEC_VCMD_OP_END);

    /* Also verify VDEC VCMD job stream builder (VCD_FRAME_RDY=0x0100, Main +0x0800) */
    struct XringVcodecVdecJob dj;
    uint32_t vdec_bytes = 0u, vdec_instrs = 0u;
    memset(&dj, 0, sizeof(dj));
    dj.in_bs_iova = iova_y; dj.in_bs_size = 16384ULL;
    dj.out_pic_iova = iova_bs; dj.out_pic_size = 16384ULL;
    dj.status_iova = iova_st;
    dj.cmdbuf_va = vdec_cb; dj.cmdbuf_iova = iova_cb0; dj.cmdbuf_cap_bytes = sizeof(vdec_cb);
    assert(xring_vcodec_build_vdec_cmdbuf(&dj, &vdec_bytes) == 0);
    assert(vdec_bytes >= 32u && (vdec_bytes & 7u) == 0u);
    assert(xring_vcodec_vcmd_verify_stream(vdec_cb, vdec_bytes / 4u, &vdec_instrs) == XRING_VCODEC_VCMD_OK);
    assert(vdec_instrs >= 6u);

    test_pool_destroy(&pool);
    printf("  [PASS] test_08_dual_vcmd_builder_chaining_and_bridge_submit\n");
}

static void test_09_diag_formatter_single_line_and_truncation(void)
{
    struct XringVcodecDiagSnap snap;
    char buf[512];
    char tiny[24];
    size_t n;

    memset(&snap, 0, sizeof(snap));
    snap.hw_mode = XRING_VCODEC_HW_BRIDGE_ACTIVE;
    snap.is_qemu = false;
    snap.selftest_ok = true;
    snap.preflight_ok = true;
    snap.venc_probe_ok = true;
    snap.hw_bridge_ready = true;
    snap.vdec_display_preserved = true;
    snap.smc_c00_blocked = 0u;
    snap.hw_mmio_touches = 42u;
    snap.smmu_idr0 = XRING_MSMMU_IDR0_LIVE;
    snap.smmu_idr5 = XRING_MSMMU_IDR5_LIVE;
    snap.vcmd_hw_id = XRING_VCODEC_VCMD_HW_ID_1_5_9;
    snap.vce_hw_id = 0x90001234u;
    snap.jobs_submitted = 5u;
    snap.jobs_completed = 5u;
    snap.cache_clean_ops = 18u;
    snap.cache_inval_ops = 6u;

    n = xring_vcodec_format_diag_line(&snap, buf, sizeof(buf));
    assert(n > 0u && n < sizeof(buf));
    assert(strchr(buf, '\n') == NULL && strchr(buf, '\r') == NULL);
    assert(strstr(buf, "vcodec.hw=3") != NULL);
    assert(strstr(buf, "smcC00=0") != NULL);
    assert(strstr(buf, "ready=1") != NULL);
    assert(strstr(buf, "vce=0x90001234") != NULL);

    /* Safe truncation when buffer is tiny */
    n = xring_vcodec_format_diag_line(&snap, tiny, sizeof(tiny));
    assert(n == sizeof(tiny) - 1u && tiny[sizeof(tiny) - 1u] == '\0');
    assert(xring_vcodec_format_diag_line(&snap, NULL, 16u) == 0u);
    assert(xring_vcodec_format_diag_line(&snap, tiny, 0u) == 0u);
    printf("  [PASS] test_09_diag_formatter_single_line_and_truncation (%s)\n", buf);
}

static uint32_t g_cmdq_delay_cnt = 0u;
static void mock_cmdq_udelay(void *ctx, uint32_t us)
{
    struct MockSmmuMmio *m = (struct MockSmmuMmio *)ctx;
    assert(us > 0u);
    g_cmdq_delay_cnt++;
    if (m && g_cmdq_delay_cnt >= 3u && m->inject_cerror == 0u) {
        m->cmdq_cons = m->cmdq_prod;
    }
}

static void test_10_live_silicon_wave22_regression_fixes(void)
{
    /* 1. Live O81A silicon IDs (IDR5=0x01000072, VCMD=0x43421500, VCE=0x90009100) */
    struct XringMsmmuCaps caps;
    struct XringVcodecVcmdIdInfo vcmd;
    struct XringVcodecVceHwIdInfo vce;
    assert(xring_msmmu_decode_caps(XRING_MSMMU_IDR0_LIVE, XRING_MSMMU_IDR1_LIVE,
                                   XRING_MSMMU_IDR3_LIVE, XRING_MSMMU_IDR5_SILICON, &caps) == XRING_MSMMU_OK);
    assert(!caps.cohacc && caps.gran16k && caps.oas_bits == 40u);
    assert(xring_msmmu_validate_caps(&caps, XRING_MSMMU_MEDIA2_VENC) == XRING_MSMMU_OK);
    assert(xring_vcodec_decode_vcmd_hw_id(XRING_VCODEC_VCMD_HW_ID_SILICON, &vcmd) == XRING_VCODEC_REG_OK && vcmd.valid);
    assert(xring_vcodec_decode_vce_hw_id(XRING_VCODEC_VCE_HW_ID_SILICON, &vce) == XRING_VCODEC_REG_OK && vce.valid);

    /* 2. 4-word vote_mng + udelay poll + pre-pickup stale ACK guard + async PWR_OFF settle */
    struct MockVcodecSilicon sil;
    struct XringVcodecVencPmOps pm_ops;
    struct XringVcodecVencPmFsm fsm;
    memset(&sil, 0, sizeof(sil));
    memset(&pm_ops, 0, sizeof(pm_ops));
    pm_ops.vote_mng_rd32 = mock_vote_rd32;
    pm_ops.vote_mng_wr32 = mock_vote_wr32;
    pm_ops.media2_bus_clk_ctrl = mock_bus_clk;
    pm_ops.ns_flowctrl_cfg = mock_ns_flowctrl;
    pm_ops.smmu_tcu_ctrl = mock_tcu2_ctrl;
    pm_ops.venc_clk_ctrl = mock_venc_clk;
    pm_ops.venc_xsp_regulator = mock_xsp_reg;
    pm_ops.dvs_read_lowtemp = mock_dvs_lowtemp;
    pm_ops.dvs_vote_rate = mock_dvs_vote;
    pm_ops.smmu_tbu4_ctrl = mock_tbu4_ctrl;
    pm_ops.axife_flush = mock_axife_flush_cb;
    pm_ops.udelay = mock_udelay;

    sil.vote_stale_ack_reads = 2u; /* Catch stale ACK=1 while MSG2==0xFF before LPcore pickup */
    sil.vote_ack_delay_reads = 4u; /* Delayed LPcore ACK */
    sil.vote_off_never_acks = true; /* Async PWR_OFF must NOT fail like Wave 2.2 off=-3! */
    assert(xring_vcodec_venc_pm_init(&fsm, &pm_ops, &sil) == XRING_VCODEC_PM_OK);
    assert(xring_vcodec_venc_pm_power_on(&fsm, XRING_VCODEC_VENC_RATE_334M2_HZ) == XRING_VCODEC_PM_OK);
    assert(sil.vote_msg23_fill_ok == 1u);
    assert(sil.vote_udelay_calls >= 5u);
    assert(fsm.last_vote_msg2 == 0u);
    assert(xring_vcodec_venc_pm_power_off(&fsm) == XRING_VCODEC_PM_OK);
    assert(fsm.state == XRING_VCODEC_VENC_PM_OFF);
    assert(sil.vote_msg23_fill_ok == 2u);

    /* LPcore PWR_ON error rejection (MSG2 != 0 -> fail_stage=3) */
    memset(&sil, 0, sizeof(sil));
    sil.vote_on_ret_code = 7u;
    assert(xring_vcodec_venc_pm_init(&fsm, &pm_ops, &sil) == XRING_VCODEC_PM_OK);
    assert(xring_vcodec_venc_pm_power_on(&fsm, XRING_VCODEC_VENC_RATE_334M2_HZ) == XRING_VCODEC_PM_ERR_VOTE);
    assert(fsm.fail_stage == 3u && fsm.last_vote_msg2 == 7u);

    /* 3. SMMU GERROR clear, CR1 WB/ISH override, and CMDQ wait_drained (OK / CERROR / TIMEOUT) */
    struct MockSmmuMmio mmio;
    struct XringMsmmuHwOps hops = { mock_smmu_rd32, mock_smmu_wr32, mock_smmu_wr64 };
    struct XringMsmmuHwEnableCfg ecfg;
    struct XringMsmmuCmdq cmdq;
    struct XringMsmmuQueueOps qops = { mock_smmu_rd32, mock_smmu_wr32, test_cache_clean, test_cache_inval };
    struct XringMsmmuCmd cmd_entries[32], cmd;
    struct TestTablePool pool;
    test_pool_init(&pool);
    memset(&mmio, 0, sizeof(mmio));
    mmio.gerror = 0x1u; /* Stale GERROR_CMDQ_ERR */
    mmio.gerrorn = 0x0u;
    memset(&ecfg, 0, sizeof(ecfg));
    ecfg.strtab_base_pa = 0x104000000ULL;
    ecfg.strtab_log2size = 4u;
    ecfg.cmdq_base_pa = 0x104001000ULL;
    ecfg.cmdq_log2size = 5u;
    ecfg.evtq_base_pa = 0x104002000ULL;
    ecfg.evtq_log2size = 5u;
    ecfg.cohacc = false;
    ecfg.cr1_override = XRING_MSMMU_CR1_WB_ISH;
    ecfg.poll_limit = 64u;
    assert(xring_msmmu_hw_enable(&hops, &mmio, &ecfg) == XRING_MSMMU_OK);
    assert(mmio.gerrorn == 0x1u); /* Stale GERROR acknowledged */
    assert(mmio.cr1 == XRING_MSMMU_CR1_WB_ISH);
    assert(mmio.cr0 == (XRING_MSMMU_CR0_SMMUEN | XRING_MSMMU_CR0_CMDQEN | XRING_MSMMU_CR0_EVTQEN));

    assert(xring_msmmu_cmdq_init(&cmdq, &qops, &mmio, cmd_entries, ecfg.cmdq_base_pa, 5u, false) == XRING_MSMMU_OK);
    cmdq.cache_ctx = &pool;
    xring_msmmu_cmd_cfgi_all(&cmd);
    assert(xring_msmmu_cmdq_push(&cmdq, &cmd) == XRING_MSMMU_OK);
    g_cmdq_delay_cnt = 0u;
    assert(xring_msmmu_cmdq_wait_drained(&cmdq, 32u, mock_cmdq_udelay, &mmio) == XRING_MSMMU_OK);
    assert(g_cmdq_delay_cnt == 3u);

    /* CERROR detection in wait_drained */
    mmio.inject_cerror = 1u; /* CERROR_ILL */
    assert(xring_msmmu_cmdq_wait_drained(&cmdq, 8u, NULL, NULL) == XRING_MSMMU_ERR_CERROR);
    assert(xring_msmmu_cmdq_cerror(cmdq.cons) == 1u);

    /* TIMEOUT detection when CONS never advances */
    mmio.inject_cerror = 0u;
    assert(xring_msmmu_cmdq_push(&cmdq, &cmd) == XRING_MSMMU_OK);
    assert(xring_msmmu_cmdq_wait_drained(&cmdq, 4u, NULL, NULL) == XRING_MSMMU_ERR_TIMEOUT);

    /* 4. 1-shot read-only VCMD RREG(VC9000E HW_ID) + END smoke builder + extended diag */
    uint32_t smoke_cb[32];
    uint32_t smoke_bytes = 0u, smoke_instrs = 0u;
    assert(xring_vcodec_build_venc_id_rreg_cmdbuf(smoke_cb, 0x100000000ULL, sizeof(smoke_cb),
                                                  0x100002000ULL, &smoke_bytes) == 0);
    assert(smoke_bytes == 24u);
    assert(xring_vcodec_vcmd_verify_stream(smoke_cb, smoke_bytes / 4u, &smoke_instrs) == XRING_VCODEC_VCMD_OK);
    assert(smoke_instrs == 2u);

    struct XringVcodecDiagSnap snap;
    char dline[512];
    memset(&snap, 0, sizeof(snap));
    snap.hw_mode = 3u;
    snap.selftest_ok = true;
    snap.hw_bridge_ready = true;
    snap.vdec_display_preserved = true;
    snap.dma_loopback_ok = true;
    snap.last_fail_stage = 38u;
    snap.last_fail_rc = -13;
    snap.last_smmu_cr0 = 0x0Du;
    snap.last_smmu_cons = 0x01000000u;
    snap.last_smmu_gerr = 0x0001u;
    snap.last_vote_ack = 0x04u;
    snap.last_vote_msg2 = 0x00u;
    assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 0u);
    assert(strstr(dline, "dma=1") != NULL);
    assert(strstr(dline, "err=38:-13") != NULL);
    assert(strstr(dline, "cr0=0x0d") != NULL);
    assert(strstr(dline, "cons=0x01000000") != NULL);
    assert(strstr(dline, "gerr=0x0001") != NULL);
    assert(strstr(dline, "vack=0x04/00") != NULL);

    /* 5. v1.2 Wave 2.3 regression fixes: decode-daemon guard (including 15-char MAXCOMLEN
     *    p_comm truncations), encoder-only grant list, and MEDIA2_CRG SC_GT hiword masks */
    assert(xring_vcodec_vtpv_client_is_decode_only("mediaplaybackd"));
    assert(xring_vcodec_vtpv_client_is_decode_only("VTDecoderXPCService"));
    assert(xring_vcodec_vtpv_client_is_decode_only("VTDecoderXPCSer")); /* 15-char p_comm */
    assert(xring_vcodec_vtpv_client_is_decode_only("com.apple.WebKit.GPU"));
    assert(xring_vcodec_vtpv_client_is_decode_only("com.apple.WebKi")); /* 15-char p_comm */
    assert(xring_vcodec_vtpv_client_is_decode_only("com.apple.WebKit.WebContent"));
    assert(xring_vcodec_vtpv_client_is_decode_only("MobileSafari"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("VTEncoderXPCService"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("VTEncoderXPCSer"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("mediaserverd"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("avconferenced"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("replayd"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("vt_enc_probe"));
    assert(!xring_vcodec_vtpv_client_is_decode_only("unixnu-vt-enc-p"));
    assert(!xring_vcodec_vtpv_client_is_decode_only(""));
    assert(!xring_vcodec_vtpv_client_is_decode_only(NULL));
    assert(strstr(XRING_VCODEC_VTPV_ENC_GRANT_PROCS, "mediaplaybackd") == NULL);
    assert(strstr(XRING_VCODEC_VTPV_ENC_GRANT_PROCS, "VTDecoder") == NULL);
    assert(strstr(XRING_VCODEC_VTPV_ENC_GRANT_PROCS, "WebKit") == NULL);
    assert(strstr(XRING_VCODEC_VTPV_ENC_GRANT_PROCS, "VTEncoderXPCService") != NULL);
    assert(XRING_VCODEC_M2_CRG_CLKDIV3 == 0x0150u);
    assert(XRING_VCODEC_M2_CRG_CLKDIV8 == 0x0190u);
    assert(XRING_VCODEC_M2_CRG_CLKST5 == 0x0240u);
    assert(XRING_VCODEC_M2_CLKDIV3_SC_GT_BUS_HIWORD == 0x00800080u);
    assert(XRING_VCODEC_M2_CLKDIV8_SC_GT_NOC_HIWORD == 0x00010001u);

    /* 6. v1.3 VDEC live bring-up additions: SMMUv3 Global Bypass (GBPA.ABORT=0),
     *    vcodec.hw=4/5 policy range, and diag.vcodec VDEC fields */
    {
        struct MockSmmuMmio bp_mmio;
        memset(&bp_mmio, 0, sizeof(bp_mmio));
        bp_mmio.cr0 = XRING_MSMMU_CR0_SMMUEN;
        /* Non-ABORT GBPA attribute bits (e.g. 0x00001234) MUST be preserved when clearing ABORT */
        bp_mmio.gbpa = XRING_MSMMU_GBPA_ABORT | 0x00001234u;
        bp_mmio.gerror = 0x1u;
        assert(xring_msmmu_hw_enable_bypass(&hops, &bp_mmio, 32u) == XRING_MSMMU_OK);
        assert(bp_mmio.cr0 == 0u && bp_mmio.gbpa == 0x00001234u);
        assert(bp_mmio.gerrorn == 0x1u);

        /* Post-write GBPA_UPDATE poll timeout (pre-write GBPA_UPDATE=0 -> wr32 sets UPDATE -> post-write times out) */
        bp_mmio.hang_gbpa = true;
        bp_mmio.gbpa = XRING_MSMMU_GBPA_ABORT | 0x00001234u;
        assert(xring_msmmu_hw_enable_bypass(&hops, &bp_mmio, 8u) == XRING_MSMMU_ERR_TIMEOUT);
        assert((bp_mmio.gbpa & XRING_MSMMU_GBPA_UPDATE) != 0u && (bp_mmio.gbpa & 0x0000FFFFu) == 0x1234u);

        struct XringVcodecPolicy vpol;
        xring_vcodec_policy_init(&vpol);
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_RO_PROBE, 0u, 1u);
        assert(vpol.hw_mode == 4u && xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_RO_PROBE, 1u, 1u);
        assert(vpol.is_qemu && !xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_VCMD_DMA, 0u, 1u);
        assert(vpol.hw_mode == 5u && xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_VCMD_DMA, 1u, 1u);
        assert(vpol.is_qemu && !xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, 6u, 0u, 1u);
        assert(vpol.hw_mode == 0u && !xring_vcodec_policy_allows_live_hw(&vpol));

        snap.hw_mode = 4u;
        snap.vcd_hw_id = 0x90012010u;
        snap.vcd_build_id = 0x20240101u;
        snap.vdec_dma_mode = 0u;
        assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 0u);
        assert(strstr(dline, "vcd=0x90012010") != NULL && strstr(dline, "vdma=0") != NULL);
        snap.hw_mode = 5u;
        snap.vdec_dma_mode = 1u;
        assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 0u);
        assert(strstr(dline, "vdma=1") != NULL);
        snap.vdec_dma_mode = 2u;
        assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 0u);
        assert(strstr(dline, "vcd=0x90012010") != NULL);
        assert(strstr(dline, "vdb=0x20240101") != NULL);
        assert(strstr(dline, "vdma=2") != NULL);
    }

    test_pool_destroy(&pool);
    printf("  [PASS] test_10_live_silicon_wave22_regression_fixes\n");
}

int main(void)
{
    printf("=== XRING O1 Hardware Video Codec & Media SMMUv3 Host TDD ===\n");
    test_01_smmu_profiles_and_idr_caps();
    test_02_smmu_wrapper_qch_and_sid_ports();
    test_03_smmu_ste_cd_pt16k_cohacc0_and_afbc();
    test_04_smmu_hw_enable_cmdq_evtq_and_ctx_map();
    test_05_policy_and_smc_0xc3000c00_hard_block();
    test_06_venc_power_fsm_probe1_probe2_and_rollback();
    test_07_vdec_display_guard_gpc_and_submod_validation();
    test_08_dual_vcmd_builder_chaining_and_bridge_submit();
    test_09_diag_formatter_single_line_and_truncation();
    test_10_live_silicon_wave22_regression_fixes();
    printf("ALL 10 HOST TDD SUITES PASSED\n");
    return 0;
}
