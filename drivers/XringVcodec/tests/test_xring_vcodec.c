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
#include "XringVdecH264IdrCore.h"
#include "XringD5500AbiCore.h"
#include "XringVdecH264Core.h"
#include "XringH264TestVectors.h"
#include "XringVdecHevcCore.h"
#include "XringHevcTestVectors.h"
#include "XringBframeTestVectors.h"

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
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_H264_IDR, 0u, 1u);
        assert(vpol.hw_mode == 6u && xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_H264_IDR, 1u, 1u);
        assert(vpol.is_qemu && !xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_HEVC8_IDR, 0u, 1u);
        assert(vpol.hw_mode == 7u && xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_HEVC8_IDR, 1u, 1u);
        assert(vpol.is_qemu && !xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_HEVC10_IDR, 0u, 1u);
        assert(vpol.hw_mode == 8u && xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, XRING_VCODEC_HW_VDEC_HEVC10_IDR, 1u, 1u);
        assert(vpol.is_qemu && !xring_vcodec_policy_allows_live_hw(&vpol));
        xring_vcodec_policy_apply(&vpol, 9u, 0u, 1u);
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

/* ============================================================================
 * Suite 11: Gate 0 VDEC Teardown Order Trap + Q-channel udelay(10) + Stages 61..66
 * ============================================================================ */

struct Gate0MockCtx {
    bool media1_on;
    bool vdec_subsys_on;
    bool vdec_core_on;
    bool vdec_clks_non_ao_on;
    bool tbu0_on;
    bool tcu_on;
    bool smmu_on;
    bool axife_on;
    bool gpc_on;
    bool clk_before_tbu0_violation;
    uint32_t event_count;
    uint32_t events[32];
    uint32_t udelay_calls;
    uint32_t udelay_last_us;
    uint32_t fail_mask; /* bit 1=axife, 2=gpc_off, 3=tbu0_off, 4=smmu_off, 5=tcu_off, 6=xsp_off */
    uint32_t qch_delay_polls;
    uint32_t qch_poll_cnt;
    uint32_t qch_regs[8];
};

enum Gate0Event {
    G0_EVT_AXIFE_OFF = 1,
    G0_EVT_GPC_OFF   = 2,
    G0_EVT_TBU0_OFF  = 3,
    G0_EVT_SMMU_OFF  = 4,
    G0_EVT_TCU_OFF   = 5,
    G0_EVT_CLKGT2_W1C = 6,
    G0_EVT_XSP_SUBSYS_OFF = 7
};

static void g0_push_evt(struct Gate0MockCtx *g, uint32_t ev)
{
    if (g->event_count < 32u) g->events[g->event_count++] = ev;
}

static void g0_udelay(void *ctx, uint32_t us)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    g->udelay_calls++;
    g->udelay_last_us = us;
}

static uint32_t g0_qch_rd32(void *ctx, uint32_t off)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    uint32_t idx = off >> 2;
    if (off == XRING_MSMMU_TBU_QCH_CG_STATE || off == XRING_MSMMU_TBU_QCH_PD_STATE) {
        if (g->qch_poll_cnt < g->qch_delay_polls) {
            g->qch_poll_cnt++;
            return g->qch_regs[idx]; /* old state until delay completes */
        }
        /* Flip to match requested ctrl state */
        if (off == XRING_MSMMU_TBU_QCH_CG_STATE) {
            uint32_t ctrl = g->qch_regs[XRING_MSMMU_TBU_QCH_CG_CTRL >> 2];
            g->qch_regs[idx] = (ctrl & 0x100u) ? XRING_MSMMU_QACCEPTN_CG_ST : 0u;
        } else {
            uint32_t ctrl = g->qch_regs[XRING_MSMMU_TBU_QCH_PD_CTRL >> 2];
            g->qch_regs[idx] = (ctrl & XRING_MSMMU_QREQN_PD) ? XRING_MSMMU_QACCEPTN_PD : 0u;
        }
    }
    return g->qch_regs[idx];
}

static void g0_qch_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    g->qch_regs[off >> 2] = val;
    g->qch_poll_cnt = 0u;
}

static uint32_t g0_m1_rd32(void *ctx, uint32_t off)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    if (off == XRING_VCODEC_M1_CRG_INTR_PU_VDEC) {
        if (!g->gpc_on && (g->fail_mask & (1u << 2))) return 0u; /* stall PWR_OFF_DONE */
        return g->gpc_on ? XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT : XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT;
    }
    if (off == XRING_VCODEC_M1_CRG_CLKGT0_RO) return (1u << 4);
    if (off == XRING_VCODEC_M1_CRG_RST0_RO) return XRING_VCODEC_M1_RST0_TCU_BIT | XRING_VCODEC_M1_RST0_VDEC_MASK;
    return 0u;
}

static void g0_m1_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1S) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) g->vdec_clks_non_ao_on = true;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1C) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) {
            g->vdec_clks_non_ao_on = false;
            g0_push_evt(g, G0_EVT_CLKGT2_W1C);
        }
    } else if (off == XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC) {
        if (val == XRING_VCODEC_M1_GPC_HIMASK_ENABLE) {
            g->gpc_on = true;
        } else {
            g->gpc_on = false;
            g0_push_evt(g, G0_EVT_GPC_OFF);
        }
    }
}

static int g0_xsp_reg(void *ctx, uint16_t pid, uint32_t rid, bool en)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    assert(pid == XRING_VCODEC_FFA_XSP1_PART_ID);
    assert(!(rid == XRING_VCODEC_REG_MEDIA1_SUBSYS && !en)); /* Display MUST NEVER be voted OFF */
    if (rid == XRING_VCODEC_REG_VDEC_SUBSYS) {
        if (!en) {
            g0_push_evt(g, G0_EVT_XSP_SUBSYS_OFF);
            if (g->fail_mask & (1u << 6)) return -1;
        }
        g->vdec_subsys_on = en;
        return 0;
    }
    if (rid == XRING_VCODEC_REG_VDEC_CORE && en) {
        g->vdec_core_on = true;
        return 0;
    }
    return -1;
}

static int g0_tbu0(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    (void)sid; (void)ssid; (void)ssidv;
    if (!en) {
        g0_push_evt(g, G0_EVT_TBU0_OFF);
        /* CRITICAL GATE 0 HARDWARE TRAP: fail immediately if CLKGT2_W1C already ran! */
        if (!g->vdec_clks_non_ao_on) {
            g->clk_before_tbu0_violation = true;
            return XRING_MSMMU_ERR_TIMEOUT;
        }
        if (g->fail_mask & (1u << 3)) return XRING_MSMMU_ERR_TIMEOUT;
    }
    g->tbu0_on = en;
    return 0;
}

static int g0_smmu_cfg(void *ctx, bool en)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    if (!en) {
        g0_push_evt(g, G0_EVT_SMMU_OFF);
        if (g->fail_mask & (1u << 4)) return XRING_MSMMU_ERR_TIMEOUT;
    }
    g->smmu_on = en;
    return 0;
}

static int g0_tcu(void *ctx, bool en)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    if (!en) {
        g0_push_evt(g, G0_EVT_TCU_OFF);
        if (!g->vdec_clks_non_ao_on) {
            g->clk_before_tbu0_violation = true;
            return XRING_MSMMU_ERR_TIMEOUT;
        }
        if (g->fail_mask & (1u << 5)) return XRING_MSMMU_ERR_TIMEOUT;
    }
    g->tcu_on = en;
    return 0;
}

static int g0_axife(void *ctx, bool en)
{
    struct Gate0MockCtx *g = (struct Gate0MockCtx *)ctx;
    if (!en) {
        g0_push_evt(g, G0_EVT_AXIFE_OFF);
        if (g->fail_mask & (1u << 1)) return -1;
    }
    g->axife_on = en;
    return 0;
}

static void test_11_gate0_vdec_teardown_order_and_udelay(void)
{
    struct Gate0MockCtx g;
    struct XringVcodecVdecPmOps ops;
    struct XringVcodecVdecPmFsm fsm;
    uint32_t cg_st = 0u, pd_st = 0u;

    /* 1. Verify xring_msmmu_qch_power_ctrl_ex invokes udelay(10) on delayed Q-channel convergence */
    memset(&g, 0, sizeof(g));
    g.qch_delay_polls = 3u;
    assert(xring_msmmu_qch_power_ctrl_ex(g0_qch_rd32, g0_qch_wr32, &g, true, true, 32u,
                                         g0_udelay, &g, &cg_st, &pd_st) == XRING_MSMMU_OK);
    assert(g.udelay_calls == 6u && g.udelay_last_us == 10u);
    assert((cg_st & XRING_MSMMU_QACCEPTN_CG_ST) != 0u && (pd_st & XRING_MSMMU_QACCEPTN_PD) != 0u);
    assert(xring_msmmu_qch_power_ctrl_ex(g0_qch_rd32, g0_qch_wr32, &g, true, false, 32u,
                                         g0_udelay, &g, &cg_st, &pd_st) == XRING_MSMMU_OK);
    /* Power-off: CG is already asserted (0 udelay on initial CG_SET check), then 3 udelay on PD=0 + 3 on CG=0 = 6 (+6 = 12) */
    assert(g.udelay_calls == 12u && cg_st == 0u && pd_st == 0u);

    /* 2. Verify strict Gate 0 teardown order:
     *    AXIFE -> GPC_OFF -> TBU0_OFF -> SMMU_OFF -> TCU_OFF -> CLKGT2_W1C -> XSP_SUBSYS_OFF */
    memset(&ops, 0, sizeof(ops));
    ops.media1_crg_rd32 = g0_m1_rd32;
    ops.media1_crg_wr32 = g0_m1_wr32;
    ops.xsp_regulator = g0_xsp_reg;
    ops.smmu_tbu0_ctrl = g0_tbu0;
    ops.smmu_hw_cfg = g0_smmu_cfg;
    ops.smmu_tcu_ctrl = g0_tcu;
    ops.axife_ctrl = g0_axife;
    ops.udelay_fn = g0_udelay;

    memset(&g, 0, sizeof(g));
    g.media1_on = true;
    assert(xring_vcodec_vdec_pm_init(&fsm, &ops, &g, true) == XRING_VCODEC_PM_OK);
    assert(xring_vcodec_vdec_pm_power_on(&fsm) == XRING_VCODEC_PM_OK);
    assert(g.vdec_clks_non_ao_on && g.tbu0_on && g.tcu_on && g.smmu_on && g.axife_on);

    assert(xring_vcodec_vdec_pm_power_off(&fsm) == XRING_VCODEC_PM_OK);
    assert(!g.clk_before_tbu0_violation);
    assert(!g.vdec_clks_non_ao_on && !g.tbu0_on && !g.tcu_on && !g.smmu_on && !g.vdec_subsys_on);
    assert(g.media1_on);
    assert(fsm.fail_stage == 0u && fsm.last_error == XRING_VCODEC_PM_OK);
    assert(g.event_count == 7u);
    assert(g.events[0] == G0_EVT_AXIFE_OFF);
    assert(g.events[1] == G0_EVT_GPC_OFF);
    assert(g.events[2] == G0_EVT_TBU0_OFF);
    assert(g.events[3] == G0_EVT_SMMU_OFF);
    assert(g.events[4] == G0_EVT_TCU_OFF);
    assert(g.events[5] == G0_EVT_CLKGT2_W1C);
    assert(g.events[6] == G0_EVT_XSP_SUBSYS_OFF);

    /* 3. Verify granular teardown failure stages 61..66 */
    const uint32_t exp_stages[6] = { 61u, 62u, 63u, 64u, 65u, 66u };
    const int exp_rcs[6] = {
        XRING_VCODEC_PM_ERR_AXIFE, XRING_VCODEC_PM_ERR_GPC,
        XRING_VCODEC_PM_ERR_SMMU, XRING_VCODEC_PM_ERR_SMMU,
        XRING_VCODEC_PM_ERR_SMMU, XRING_VCODEC_PM_ERR_XSP
    };
    for (uint32_t k = 0u; k < 6u; ++k) {
        memset(&g, 0, sizeof(g));
        g.media1_on = true;
        assert(xring_vcodec_vdec_pm_init(&fsm, &ops, &g, true) == XRING_VCODEC_PM_OK);
        fsm.gpc_poll_limit = 8u;
        assert(xring_vcodec_vdec_pm_power_on(&fsm) == XRING_VCODEC_PM_OK);
        g.fail_mask = (1u << (k + 1u));
        assert(xring_vcodec_vdec_pm_power_off(&fsm) == exp_rcs[k]);
        assert(fsm.fail_stage == exp_stages[k] && fsm.last_error == exp_rcs[k]);
        assert(g.media1_on);
    }

    printf("  [PASS] test_11_gate0_vdec_teardown_order_and_udelay\n");
}

/* ============================================================================
 * Suite 12: Slice 2A-1 VC9000D H.264 IDR SWREG/VCMD/CRC-32 + Mock DMA Round-Trip
 * ============================================================================ */

static void test_12_slice2a1_h264_idr_swreg_vcmd_crc32_mock_decode(void)
{
    /* 1. Standard IEEE 802.3 CRC-32 check ("123456789" -> 0xCBF43926) + incremental update */
    const uint8_t std_vec[9] = { '1','2','3','4','5','6','7','8','9' };
    assert(xring_vdec_crc32(std_vec, sizeof(std_vec)) == 0xCBF43926u);
    uint32_t inc = xring_vdec_crc32_update(0xFFFFFFFFu, std_vec, 4u);
    inc = xring_vdec_crc32_update(inc, std_vec + 4u, 5u);
    assert((~inc) == 0xCBF43926u);

    /* 2. Embedded 64x64 H.264 Baseline CAVLC IDR Annex-B bitstream sanity */
    assert(XRING_VDEC_S2A1_IDR_SLICE_LEN == 1604u);
    assert(kXringVdecS2a1IdrSliceAnnexB[0] == 0x00u && kXringVdecS2a1IdrSliceAnnexB[1] == 0x00u &&
           kXringVdecS2a1IdrSliceAnnexB[2] == 0x00u && kXringVdecS2a1IdrSliceAnnexB[3] == 0x01u &&
           (kXringVdecS2a1IdrSliceAnnexB[4] & 0x1Fu) == 5u);

    /* 3. Silicon-exact VC9000D H264HIGH10 (0x0F) + PPU0 (bld=0x1FDE) SWREG layout */
    struct XringVdecH264IdrParams p = xring_vdec_s2a1_default_params();
    struct XringVdecH264IdrBuffers b;
    uint32_t regs[XRING_VC9000D_SWREG_COUNT];
    uint32_t cmdbuf[1024];
    uint32_t cmd_bytes = 0u;

    b.stream_pa  = 0x104002000ULL;
    b.qtable_pa  = 0x104003000ULL;
    b.dpb_y_pa   = 0x104004000ULL;
    b.dpb_uv_pa  = 0x104005000ULL;
    b.dpb_dmv_pa = 0x104006000ULL;
    b.ppu_y_pa   = 0x104008000ULL;
    b.ppu_uv_pa  = 0x104009000ULL;
    b.status_pa  = 0x104001000ULL;

    assert(xring_vdec_h264_idr_build_regs(&p, &b, regs) == 0);
    assert(regs[1] == XRING_VC9000D_SW1_DEC_E);
    assert(regs[2] == 0x00003400u); /* DEC_TAB_SWAP=3, DEC_CLK_GATE_E=1 */
    assert((regs[3] >> 27) == XRING_VC9000D_DEC_MODE_H264_HIGH10);
    assert(((regs[3] >> 8) & 1u) == 1u); /* EC_BYPASS=1 */
    assert(((regs[3] >> 5) & 1u) == 1u); /* REF_READ_DIS=1 */
    assert(((regs[3] >> 3) & 1u) == 1u); /* L2_SHAPER_E=1 */
    assert(((regs[4] >> 19) & 0x1FFFu) == 8u); /* PIC_WIDTH_IN_CBS = 4 << 1 */
    assert(((regs[4] >> 6) & 0x1FFFu) == 8u);  /* PIC_HEIGHT_IN_CBS = 4 << 1 */
    assert(((regs[5] >> 19) & 0x1Fu) == 0x1Eu); /* chroma_qp_index_offset = -2 */
    assert(regs[6] == XRING_VDEC_S2A1_IDR_SLICE_LEN);
    assert(((regs[7] >> 31) & 1u) == 0u);       /* CABAC_E = 0 (CAVLC) */
    assert(((regs[7] >> 16) & 0x1Fu) == 4u);    /* FRAMENUM_LEN = 4 */
    assert(((regs[8] >> 17) & 0x7FFu) == 2u);   /* REFPIC_MK_LEN = 2 */
    assert(((regs[8] >> 16) & 1u) == 1u);       /* IDR_PIC_E = 1 */
    assert(((regs[12] >> 13) & 7u) == 3u && ((regs[12] >> 10) & 7u) == 4u); /* MIN/MAX_CB_SIZE */
    assert(((regs[13] >> 31) & 1u) == 1u && ((regs[13] >> 24) & 0x7Fu) == 26u); /* START_CODE_E & INIT_QP */
    assert(((regs[20] >> 16) & 0xFFFu) == 16u && (regs[20] & 0xFFFu) == 16u); /* PIC_WIDTH/HEIGHT_4X4 */
    assert(regs[168] == 1u && regs[169] == 0x04002000u);
    assert(regs[170] == 0u && regs[171] == 0u);
    assert(regs[172] == 0u && regs[173] == 0u);
    assert(regs[174] == 1u && regs[175] == 0x04003000u); /* H264RunAsic DWL_MEM_USAGE_IN_CABAC_INIT */
    assert(regs[176] == 0u && regs[177] == 0u);
    assert(regs[258] == 4096u && regs[259] == 0u);
    assert(regs[265] == 0x04010000u && regs[275] == 0x84FFFFC0u);
    assert(regs[297] == 0x00402000u && regs[314] == 0x01000100u && regs[317] == 0x00001812u);
    assert(regs[353] == 0x08000001u); /* PP_IN_FORMAT_U=1, ch0 enabled */
    assert(regs[384] == 0x08000004u); /* shaper_bypass=1, shaper_pad_e=1, NV12 raster */
    assert(regs[385] == 1u && regs[386] == 0x04008000u);
    assert(regs[387] == 1u && regs[388] == 0x04009000u);
    assert(regs[391] == 0x00400040u); /* Y/C stride = 64 bytes */
    assert(regs[393] == 0x00200020u); /* PP_IN = 64 >> 1 = 32 (bld=0x1FDE crop_step_rshift=1) */
    assert(regs[395] == 0x00400040u); /* PP_OUT = 64x64 */
    assert(regs[397] == 0x01000000u && regs[398] == 0x01000000u);

    /* Reject bad alignment / >40-bit PA */
    struct XringVdecH264IdrBuffers bad_b = b;
    bad_b.stream_pa = 0x104002004ULL;
    assert(xring_vdec_h264_idr_build_regs(&p, &bad_b, regs) == -5);
    bad_b = b;
    bad_b.ppu_y_pa = (1ULL << 40);
    assert(xring_vdec_h264_idr_build_regs(&p, &bad_b, regs) == -5);

    /* 4. Build VCMD stream + execute in Mock VC9000D VCMD DMA interpreter */
    assert(xring_vdec_h264_idr_build_vcmd(regs, b.status_pa, cmdbuf, sizeof(cmdbuf), &cmd_bytes) == XRING_VCODEC_VCMD_OK);
    assert(cmd_bytes == XRING_VDEC_S2A1_VCMD_BYTES);

    uint32_t hw_axife[64];
    uint32_t hw_main[XRING_VC9000D_SWREG_COUNT];
    uint32_t status_mem[XRING_VDEC_S2A1_STATUS_WORDS];
    memset(hw_axife, 0, sizeof(hw_axife));
    memset(hw_main, 0, sizeof(hw_main));
    memset(status_mem, 0, sizeof(status_mem));
    bool saw_cfg_before_enable = false;
    bool saw_stall_0100 = false;
    bool saw_clrint_rw1c = false;
    bool saw_end = false;
    uint32_t off = 0u, nwords = cmd_bytes / 4u;
    while (off < nwords) {
        uint32_t w = cmdbuf[off];
        uint32_t op = w & XRING_VCODEC_VCMD_OP_MASK;
        if (op == XRING_VCODEC_VCMD_OP_WREG) {
            uint32_t cnt = xring_vcodec_vcmd_decode_len(w);
            uint32_t reg_off = w & 0xFFFFu;
            for (uint32_t i = 0u; i < cnt; ++i) {
                uint32_t v = cmdbuf[off + 1u + i];
                if (reg_off >= XRING_VCODEC_VDEC_OFF_MAIN) {
                    uint32_t idx = (reg_off - XRING_VCODEC_VDEC_OFF_MAIN) / 4u + i;
                    assert(idx < XRING_VC9000D_SWREG_COUNT);
                    hw_main[idx] = v;
                    if (idx == 1u && (v & XRING_VC9000D_SW1_DEC_E) != 0u) {
                        /* Config regs MUST already be latched before DEC_E=1! */
                        assert((hw_main[3] >> 27) == XRING_VC9000D_DEC_MODE_H264_HIGH10);
                        assert(hw_main[353] == 0x08000001u);
                        saw_cfg_before_enable = true;
                        /* Simulate VC9000D decode completion setting DEC_RDY_INT | DEC_IRQ */
                        hw_main[0] = 0x90011033u;
                        hw_main[1] = XRING_VC9000D_SW1_DEC_RDY_INT | XRING_VC9000D_SW1_DEC_IRQ;
                        hw_main[63] = 12345u;
                    }
                } else if (reg_off >= XRING_VCODEC_VDEC_OFF_AXIFE) {
                    uint32_t idx = (reg_off - XRING_VCODEC_VDEC_OFF_AXIFE) / 4u + i;
                    if (idx < 64u) hw_axife[idx] = v;
                }
            }
            off += ((cnt + 2u) >> 1) << 1;
        } else if (op == XRING_VCODEC_VCMD_OP_STALL) {
            assert((w & 0xFFFFu) == XRING_VCODEC_VCMD_VCD_RDY_MASK);
            assert(cmdbuf[off + 1u] == 0u);
            assert(saw_cfg_before_enable);
            saw_stall_0100 = true;
            off += 2u;
        } else if (op == XRING_VCODEC_VCMD_OP_RREG) {
            uint32_t cnt = xring_vcodec_vcmd_decode_len(w);
            uint32_t reg_off = w & 0xFFFFu;
            uint64_t dst = ((uint64_t)cmdbuf[off + 2u] << 32) | (uint64_t)cmdbuf[off + 1u];
            assert(dst >= b.status_pa && (dst - b.status_pa) < sizeof(status_mem));
            uint32_t dst_idx = (uint32_t)((dst - b.status_pa) / 4ULL);
            uint32_t src_idx = (reg_off - XRING_VCODEC_VDEC_OFF_MAIN) / 4u;
            for (uint32_t i = 0u; i < cnt; ++i) {
                status_mem[dst_idx + i] = hw_main[src_idx + i];
            }
            off += 4u;
        } else if (op == XRING_VCODEC_VCMD_OP_CLRINT) {
            uint32_t mode = (w >> 25) & 3u;
            uint32_t reg_off = w & 0xFFFFu;
            uint32_t mask = cmdbuf[off + 1u];
            assert(mode == XRING_VCODEC_VCMD_CLRINT_VCD_RW1C);
            assert(reg_off == XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT);
            assert(mask == XRING_VC9000D_SW1_CLRINT_MASK);
            hw_main[1] &= ~mask;
            saw_clrint_rw1c = true;
            off += 2u;
        } else if (op == XRING_VCODEC_VCMD_OP_END) {
            assert(cmdbuf[off + 1u] == 0u);
            saw_end = true;
            off += 2u;
        } else {
            assert(false && "unexpected VCMD opcode");
        }
    }
    assert(saw_cfg_before_enable && saw_stall_0100 && saw_clrint_rw1c && saw_end);
    assert(hw_axife[XRING_VCODEC_AXIFE_REG_FRONTEND_EN / 4u] == 2u);
    assert(status_mem[0] == 0x90011033u);
    assert(status_mem[1] == (XRING_VC9000D_SW1_DEC_RDY_INT | XRING_VC9000D_SW1_DEC_IRQ));
    assert(status_mem[7] == 12345u);
    assert(hw_main[1] == 0u); /* CLRINT cleared IRQ bits */

    /* 5. Verify status & NV12 CRC error/mismatch checks + diag.vcodec s2a1 formatter */
    uint8_t dummy_y[XRING_VDEC_S2A1_Y_SIZE];
    uint8_t dummy_uv[XRING_VDEC_S2A1_UV_SIZE];
    struct XringVdecS2a1VerifyResult vres;
    memset(dummy_y, 0xA5, sizeof(dummy_y));
    memset(dummy_uv, 0x5A, sizeof(dummy_uv));
    assert(xring_vdec_s2a1_verify_output(status_mem[1], XRING_VCODEC_VCMD_IRQ_END, dummy_y, dummy_uv, &vres) == -11);
    assert(vres.status_ok && !vres.y_crc_match && !vres.uv_crc_match && !vres.all_pass);
    assert(xring_vdec_s2a1_verify_output(XRING_VC9000D_SW1_DEC_ERROR_INT, XRING_VCODEC_VCMD_IRQ_END, dummy_y, dummy_uv, &vres) == -10);
    assert(!vres.status_ok && !vres.all_pass);
    assert(!xring_vdec_h264_idr_status_ok(status_mem[1], XRING_VCODEC_VCMD_IRQ_TIMEOUT));

    struct XringVcodecDiagSnap snap;
    char dline[512];
    memset(&snap, 0, sizeof(snap));
    snap.hw_mode = XRING_VCODEC_HW_VDEC_H264_IDR;
    snap.selftest_ok = true;
    snap.vdec_display_preserved = true;
    snap.vcd_hw_id = 0x90011033u;
    snap.vcd_build_id = 0x00001FDEu;
    snap.vdec_dma_mode = 2u;
    snap.s2a1_ran = true;
    snap.s2a1_pass = true;
    snap.s2a1_crc_match = true;
    snap.s2a1_dec_swreg1 = status_mem[1];
    snap.s2a1_y_crc32 = XRING_VDEC_S2A1_EXPECTED_Y_CRC32;
    snap.s2a1_uv_crc32 = XRING_VDEC_S2A1_EXPECTED_UV_CRC32;
    snap.s2a1_nv12_crc32 = XRING_VDEC_S2A1_EXPECTED_NV12_CRC32;
    snap.s2a1_dt_us = 312u;
    snap.s2a1_err = 0;
    size_t dn = xring_vcodec_format_diag_line(&snap, dline, sizeof(dline));
    assert(dn > 40u && dn < sizeof(dline) && strchr(dline, '\n') == NULL);
    assert(strstr(dline, "vcodec.hw=6") != NULL);
    assert(strstr(dline, "s2a1=PASS") != NULL);
    assert(strstr(dline, "sw1=0x00001100") != NULL);
    assert(strstr(dline, "y_crc=0x79b2afb3") != NULL);
    assert(strstr(dline, "uv_crc=0x2ddd891c") != NULL);
    assert(strstr(dline, "match=1") != NULL);
    assert(strstr(dline, "dt_us=312") != NULL);

    printf("  [PASS] test_12_slice2a1_h264_idr_swreg_vcmd_crc32_mock_decode\n");
}

static void test_13_d5500_abi_avcc_ring_and_normalizer(void)
{
    /* 1. Verify exact 24A446 H264H8.videodecoder ABI struct sizes & offsets */
    assert(sizeof(struct XringD5500CreateIn) == 0x110u);
    assert(sizeof(struct XringD5500CreateOut) == 0x48u);
    assert(sizeof(struct XringD5500DestroyIn) == 0x04u);
    assert(sizeof(struct XringD5500DestroyOut) == 0x84u);
    assert(sizeof(struct XringD5500DecodeIn) == 0x858u);
    assert(sizeof(struct XringD5500ResultRec) == 0x410u);
    assert(sizeof(struct XringD5500MapIn) == 0x08u);
    assert(sizeof(struct XringD5500UnmapIn) == 0x04u);
    assert(sizeof(struct XringD5500CryptIn) == 0x18u);
    assert(sizeof(struct XringD5500CallbackIn) == 0x10u);
    assert(sizeof(struct XringD5500StatusOut) == 0x04u);

    /* 2. avcC extradata parser (valid + truncated + wrong version) */
    static const uint8_t avcc_ok[] = {
        0x01u, 0x64u, 0x00u, 0x28u, 0xFFu, 0xE1u, 0x00u, 0x05u,
        0x67u, 0x64u, 0x00u, 0x28u, 0xACu,
        0x01u, 0x00u, 0x04u,
        0x68u, 0xEEu, 0x3Cu, 0xB0u
    };
    uint8_t annexb[64];
    struct XringD5500AvccInfo ainfo;
    assert(xring_d5500_parse_avcc(avcc_ok, sizeof(avcc_ok), annexb, sizeof(annexb), &ainfo) == 0);
    assert(ainfo.nal_length_size == 4u && ainfo.profile_idc == 100u && ainfo.level_idc == 40u);
    assert(ainfo.sps_count == 1u && ainfo.pps_count == 1u && ainfo.annexb_len == 17u);
    assert(annexb[0] == 0u && annexb[1] == 0u && annexb[2] == 0u && annexb[3] == 1u && annexb[4] == 0x67u);
    assert(annexb[9] == 0u && annexb[10] == 0u && annexb[11] == 0u && annexb[12] == 1u && annexb[13] == 0x68u);

    uint8_t avcc_bad[16];
    memcpy(avcc_bad, avcc_ok, sizeof(avcc_bad));
    avcc_bad[0] = 2u;
    assert(xring_d5500_parse_avcc(avcc_bad, sizeof(avcc_bad), annexb, sizeof(annexb), &ainfo) < 0);
    assert(xring_d5500_parse_avcc(avcc_ok, 5u, annexb, sizeof(annexb), &ainfo) < 0);

    /* 3. Ring-buffer linearizer (contiguous + wrap-around + OOB) */
    uint8_t ring[64];
    for (uint32_t i = 0u; i < 64u; ++i) ring[i] = (uint8_t)(i + 1u);
    uint8_t out_lin[32];
    assert(xring_d5500_ring_copy(ring, 64u, 10u, 16u, out_lin, sizeof(out_lin)) == 0);
    assert(out_lin[0] == 11u && out_lin[15] == 26u);
    assert(xring_d5500_ring_copy(ring, 64u, 56u, 16u, out_lin, sizeof(out_lin)) == 0);
    assert(out_lin[0] == 57u && out_lin[7] == 64u && out_lin[8] == 1u && out_lin[15] == 8u);
    assert(xring_d5500_ring_copy(ring, 64u, 64u, 4u, out_lin, sizeof(out_lin)) < 0);
    assert(xring_d5500_ring_copy(ring, 64u, 0u, 65u, out_lin, sizeof(out_lin)) < 0);

    /* 4. Universal AU normalizer: Annex-B, nal_offsets[], and 4B/2B AVCC */
    uint8_t norm[128];
    size_t nlen = 0u;
    static const uint8_t raw_annexb[] = { 0u, 0u, 0u, 1u, 0x65u, 0x11u, 0x22u };
    assert(xring_d5500_normalize_au_to_annexb(raw_annexb, sizeof(raw_annexb), NULL, NULL, 0u, 4u, norm, sizeof(norm), &nlen) == 0);
    assert(nlen == sizeof(raw_annexb) && memcmp(norm, raw_annexb, nlen) == 0);

    static const uint8_t raw_avcc4[] = { 0u, 0u, 0u, 3u, 0x67u, 0x42u, 0xC0u, 0u, 0u, 0u, 2u, 0x65u, 0x88u };
    assert(xring_d5500_normalize_au_to_annexb(raw_avcc4, sizeof(raw_avcc4), NULL, NULL, 0u, 4u, norm, sizeof(norm), &nlen) == 0);
    assert(nlen == 13u && norm[3] == 1u && norm[4] == 0x67u && norm[10] == 1u && norm[11] == 0x65u);

    static const uint8_t raw_nal_blob[] = { 0x67u, 0x42u, 0x68u, 0xCEu, 0x65u, 0x88u, 0x84u };
    const uint32_t noffs[3] = { 0u, 2u, 4u };
    const uint32_t nsizes[3] = { 2u, 2u, 3u };
    assert(xring_d5500_normalize_au_to_annexb(raw_nal_blob, sizeof(raw_nal_blob), noffs, nsizes, 3u, 4u, norm, sizeof(norm), &nlen) == 0);
    assert(nlen == 19u && norm[4] == 0x67u && norm[10] == 0x68u && norm[16] == 0x65u);

    /* 5. Cropped NV12 plane copy (16x16 coded -> 12x10 cropped at (2, 2)) */
    uint8_t src_y[16 * 16], src_uv[16 * 8], dst_y[16 * 10], dst_uv[16 * 5];
    for (uint32_t r = 0u; r < 16u; ++r)
        for (uint32_t c = 0u; c < 16u; ++c) src_y[r * 16u + c] = (uint8_t)(r * 16u + c);
    for (uint32_t r = 0u; r < 8u; ++r)
        for (uint32_t c = 0u; c < 16u; ++c) src_uv[r * 16u + c] = (uint8_t)(0x80u + r * 8u + c);
    memset(dst_y, 0, sizeof(dst_y));
    memset(dst_uv, 0, sizeof(dst_uv));
    assert(xring_d5500_copy_nv12_cropped(src_y, 16u, src_uv, 16u, dst_y, 16u, dst_uv, 16u, 2u, 2u, 12u, 10u) == 0);
    assert(dst_y[0] == (2u * 16u + 2u) && dst_y[9u * 16u + 11u] == (11u * 16u + 13u));
    assert(dst_uv[0] == (0x80u + 1u * 8u + 2u) && dst_uv[4u * 16u + 11u] == (0x80u + 5u * 8u + 13u));
    assert(xring_d5500_copy_nv12_cropped(src_y, 16u, src_uv, 16u, dst_y, 16u, dst_uv, 16u, 1u, 0u, 12u, 10u) < 0);

    /* 6. Result record, async BufferPool refCount state machine (success vs error),
     *    70-frame slot wraparound & Ring::release +0x10 pad contract (24A446 H264H8 ABI) */
    struct XringD5500ResultRec rec;
    xring_d5500_fill_result_rec(&rec, 17u, 5u, 0x400u, 0x620u, 0u, 0u);
    assert(rec.frame_num == 17u && rec.released_count == 0u && rec.decode_err == 0u && rec.decrypt_err == 0u);
    assert(rec.display_buf_index == 5u && rec.ring_release_offset == 0x400u && rec.ring_release_size == 0x620u);
    xring_d5500_result_rec_add_release(&rec, 5u);
    assert(rec.released_count == 1u && rec.released_buf_indices[0] == 5u);
    xring_d5500_result_rec_add_release(&rec, XRING_D5500_INVALID_BUF_INDEX);
    xring_d5500_result_rec_add_release(&rec, 0xFFFFu);
    assert(rec.released_count == 1u);

    /* Model H264H8!0x2bd625940 exact BufferPool refCount (getBuffer -> ref=2) for success & error */
    {
        /* Success (decodeErr == 0): 1 release in released_buf_indices[] + 1 in DisplayCallback = 0 */
        int ref_ok = 2;
        xring_d5500_build_async_result_rec(&rec, 1u, 18u, 0x100u, 0x80u, 0u, 0u);
        assert(rec.decode_err == 0u && rec.released_count == 1u && rec.released_buf_indices[0] == 18u);
        for (uint16_t i = 0u; i < rec.released_count; ++i) {
            if (rec.released_buf_indices[i] == 18u) ref_ok--;
        }
        ref_ok--; /* AppleD5500DisplayCallback releases display_buf_index once on success */
        assert(ref_ok == 0);

        /* Error (decodeErr != 0): 0 in released_buf_indices[] + 2 in DisplayCallback ("releasing again!") = 0 */
        int ref_err = 2;
        xring_d5500_build_async_result_rec(&rec, 2u, 18u, 0x190u, 0x80u, 11u, 0u);
        assert(rec.decode_err == 11u && rec.released_count == 0u && rec.display_buf_index == 18u);
        for (uint16_t i = 0u; i < rec.released_count; ++i) {
            if (rec.released_buf_indices[i] == 18u) ref_err--;
        }
        ref_err -= 2; /* H264H8!0x2bd625c7c + 0x2bd625cc4 double-release on decodeErr != 0 */
        assert(ref_err == 0);

        /* Invalid output index never appended even on success */
        xring_d5500_build_async_result_rec(&rec, 3u, XRING_D5500_INVALID_BUF_INDEX, 0x220u, 0x40u, 0u, 0u);
        assert(rec.released_count == 0u);

        /* 70-frame multi-slot wraparound (slot = (f-1) % 62) & Ring::release +0x10 pad */
        const size_t ring_sz = 0x20000u;
        const uint32_t res_base = 0x10000u;
        uint32_t prev_f = 0u;
        for (uint32_t f = 1u; f <= 70u; ++f) {
            uint32_t slot = (f - 1u) % XRING_D5500_DEFAULT_RESULT_SLOTS;
            uint32_t roff = (f * 0x100u) & 0xFF00u;
            uint32_t bsz = 0x70u + (f & 0xFu);
            size_t slot_off = 0u;
            assert(xring_d5500_result_slot_offset(res_base, slot, ring_sz, &slot_off) == 0);
            assert(slot_off == (size_t)res_base + (size_t)slot * XRING_D5500_RESULT_REC_SIZE);
            assert(slot_off + XRING_D5500_RESULT_REC_SIZE <= ring_sz);
            xring_d5500_build_async_result_rec(&rec, f, f & 0xFu, roff, bsz, 0u, 0u);
            assert(rec.frame_num == f && (f - prev_f) == 1u);
            assert(rec.ring_release_offset == roff && rec.ring_release_size == bsz);
            assert(rec.ring_release_size + XRING_D5500_RING_ALLOC_PAD == bsz + 0x10u);
            prev_f = f;
        }
    }
    size_t soff = 0u;
    assert(xring_d5500_result_slot_offset(0x10000u, 61u, 0x20000u, &soff) == 0);
    assert(soff == 0x10000u + 61u * 0x410u);
    assert(xring_d5500_result_slot_offset(0x1FF00u, 0u, 0x20000u, &soff) < 0);

    /* 7. v2.1/v2.3 Slice 2B: hvcC extradata parser (Main 8-bit + Main10 10-bit), P010 vs packed FourCC & crop copy */
    {
        uint8_t hvcc_ab[256];
        struct XringD5500HvccInfo hi;
        assert(xring_d5500_parse_hvcc(kXringHevc8IdrHvcc, XRING_HEVC8_IDR_HVCC_LEN, hvcc_ab, sizeof(hvcc_ab), &hi) == 0);
        assert(hi.nal_length_size == 4u && hi.vps_count == 1u && hi.sps_count == 1u && hi.pps_count == 1u);
        assert(hi.bit_depth_luma == 8u && hi.bit_depth_chroma == 8u && hi.annexb_len > 32u);
        assert(xring_d5500_parse_hvcc(kXringHevc10IdrHvcc, XRING_HEVC10_IDR_HVCC_LEN, hvcc_ab, sizeof(hvcc_ab), &hi) == 0);
        assert(hi.nal_length_size == 4u && hi.vps_count == 1u && hi.sps_count == 1u && hi.pps_count == 1u);
        assert(hi.bit_depth_luma == 10u && hi.bit_depth_chroma == 10u && hi.annexb_len > 32u);
        assert(xring_d5500_parse_hvcc(kXringHevc10IdrHvcc, 10u, hvcc_ab, sizeof(hvcc_ab), &hi) < 0);

        assert(xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_X420));
        assert(xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_XF20));
        assert(!xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_P420));
        assert(!xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_PF20));
        assert(xring_d5500_fourcc_is_10bit_packed(XRING_D5500_FOURCC_P420));
        assert(xring_d5500_fourcc_is_10bit_packed(XRING_D5500_FOURCC_PF20));
        assert(!xring_d5500_fourcc_is_10bit_packed(XRING_D5500_FOURCC_X420));
        assert(!xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_420V));
        assert(!xring_d5500_fourcc_is_10bit_p010(XRING_D5500_FOURCC_420F));

        uint16_t sp_y[16 * 16], sp_uv[16 * 8], dp_y[16 * 10], dp_uv[16 * 5];
        uint8_t dn_y[16 * 10], dn_uv[16 * 5];
        for (uint32_t r = 0u; r < 16u; ++r)
            for (uint32_t c = 0u; c < 16u; ++c) sp_y[r * 16u + c] = (uint16_t)(((r * 16u + c) << 8) | 0xC0u);
        for (uint32_t r = 0u; r < 8u; ++r)
            for (uint32_t c = 0u; c < 16u; ++c) sp_uv[r * 16u + c] = (uint16_t)(((0x40u + r * 8u + c) << 8) | 0x40u);
        memset(dp_y, 0, sizeof(dp_y));
        memset(dp_uv, 0, sizeof(dp_uv));
        assert(xring_d5500_copy_p010_cropped((const uint8_t *)sp_y, 32u, (const uint8_t *)sp_uv, 32u,
                                             (uint8_t *)dp_y, 32u, (uint8_t *)dp_uv, 32u, 2u, 2u, 12u, 10u) == 0);
        assert(dp_y[0] == sp_y[2u * 16u + 2u] && dp_y[9u * 16u + 11u] == sp_y[11u * 16u + 13u]);
        assert(dp_uv[0] == sp_uv[1u * 16u + 2u] && dp_uv[4u * 16u + 11u] == sp_uv[5u * 16u + 13u]);
        memset(dn_y, 0, sizeof(dn_y));
        memset(dn_uv, 0, sizeof(dn_uv));
        assert(xring_d5500_copy_p010_to_nv12_cropped((const uint8_t *)sp_y, 32u, (const uint8_t *)sp_uv, 32u,
                                                     dn_y, 16u, dn_uv, 16u, 2u, 2u, 12u, 10u) == 0);
        assert(dn_y[0] == (uint8_t)(2u * 16u + 2u) && dn_y[9u * 16u + 11u] == (uint8_t)(11u * 16u + 13u));
        assert(dn_uv[0] == (uint8_t)(0x40u + 1u * 8u + 2u) && dn_uv[4u * 16u + 11u] == (uint8_t)(0x40u + 5u * 8u + 13u));
    }

    printf("  [PASS] test_13_d5500_abi_avcc_ring_and_normalizer\n");
}

static void verify_h264_multiframe_clip(const char *tag,
                                        const uint8_t *bs,
                                        size_t len,
                                        uint16_t exp_w,
                                        uint16_t exp_h,
                                        uint16_t exp_coded_w,
                                        uint16_t exp_coded_h,
                                        uint8_t exp_cabac,
                                        uint8_t exp_8x8)
{
    static struct XringH264Sps sps[XRING_H264_MAX_SPS];
    static struct XringH264Pps pps[XRING_H264_MAX_PPS];
    static struct XringH264Dpb dpb;
    static uint8_t rbsp[XRING_H264_RBSP_SCRATCH_BYTES];
    static uint8_t qtable[4096];
    static uint32_t regs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];
    memset(sps, 0, sizeof(sps));
    memset(pps, 0, sizeof(pps));

    size_t pos = 0u, au_start = 0u;
    bool in_au_vcl = false;
    uint32_t fidx = 0u;

    while (pos <= len) {
        bool flush_au = false;
        size_t sc_len = 0u;
        if (pos == len) {
            flush_au = in_au_vcl;
        } else if (pos + 4u <= len && bs[pos] == 0u && bs[pos + 1u] == 0u && bs[pos + 2u] == 0u && bs[pos + 3u] == 1u) {
            sc_len = 4u;
        } else if (pos + 3u <= len && bs[pos] == 0u && bs[pos + 1u] == 0u && bs[pos + 2u] == 1u) {
            sc_len = 3u;
        }
        if (sc_len != 0u && pos + sc_len < len) {
            uint8_t nt = bs[pos + sc_len] & 0x1Fu;
            if (in_au_vcl && (nt == 7u || nt == 8u || nt == 9u || nt == 5u || nt == 1u)) {
                flush_au = true;
            }
        }
        if (flush_au) {
            struct XringH264AuScanResult scan;
            struct XringH264SliceHeader sh;
            assert(xring_h264_scan_annexb_au(bs + au_start, pos - au_start, sps, pps, rbsp, &scan) == 0);
            assert(xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                                 bs + au_start + scan.slice_payload_offset,
                                                 scan.slice_payload_len, sps, pps,
                                                 rbsp, sizeof(rbsp), &sh) == 0);
            const struct XringH264Pps *p = &pps[sh.pps_id];
            const struct XringH264Sps *s = &sps[p->sps_id];
            assert(s->display_width == exp_w && s->display_height == exp_h);
            assert(s->coded_width == exp_coded_w && s->coded_height == exp_coded_h);
            assert(p->entropy_coding_mode_flag == exp_cabac);
            assert(p->transform_8x8_mode_flag == exp_8x8);
            if (fidx == 0u) {
                assert(sh.is_idr);
                xring_h264_dpb_reset(&dpb, s->max_num_ref_frames, s->max_num_ref_frames + 1u);
            } else {
                assert(!sh.is_idr && sh.slice_type == XRING_H264_SLICE_P);
            }
            uint8_t pidx = xring_h264_dpb_pick_free_pool_idx(&dpb);
            /* Never alias any active DPB reference slot! */
            for (uint32_t r = 0u; r < XRING_H264_MAX_DPB_REFS; ++r) {
                if (dpb.refs[r].in_use) assert(dpb.refs[r].pool_idx != pidx);
            }
            int32_t poc = xring_h264_compute_poc(&dpb, s, &sh);
            assert(poc == (int32_t)(fidx * 2u));
            assert(xring_vdec_h264_build_qtable(&dpb, s, p, poc, qtable, sizeof(qtable)) == 0);
            assert(xring_vdec_crc32(qtable, XRING_H264_CABAC_TABLE_BYTES) == XRING_H264_CABAC_TABLE_CRC32);
            /* Verify current POC stored at QTABLE + 0xE60 + 32*4 and progressive field1=0 */
            uint32_t *qw = (uint32_t *)qtable;
            assert((int32_t)qw[(XRING_H264_QTABLE_POC_OFFSET / 4u) + 32u] == poc);
            assert(qw[(XRING_H264_QTABLE_POC_OFFSET / 4u) + 33u] == 0u);
            assert(XRING_H264_QTABLE_SCALE_OFFSET == 0xEF0u);

            struct XringVdecH264FrameBuffers fb;
            memset(&fb, 0, sizeof(fb));
            fb.stream_pa = 0x100000000ULL;
            fb.stream_len = (uint32_t)scan.vcl_stream_len;
            fb.stream_buf_len = 65536u;
            fb.qtable_pa = 0x100100000ULL;
            fb.vert_mv_pa = 0x100110000ULL;
            fb.aux_edge_pa = 0x100120000ULL;
            fb.vert_filt_pa = 0x100130000ULL;
            for (uint32_t k = 0u; k < XRING_H264_MAX_DPB_POOL; ++k) {
                fb.pool_y_pa[k] = 0x101000000ULL + (uint64_t)k * 0x400000ULL;
                fb.pool_uv_pa[k] = 0x101200000ULL + (uint64_t)k * 0x400000ULL;
                fb.pool_dmv_pa[k] = 0x101300000ULL + (uint64_t)k * 0x400000ULL;
            }
            fb.cur_dpb_y_pa = fb.pool_y_pa[pidx];
            fb.cur_dpb_uv_pa = fb.pool_uv_pa[pidx];
            fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[pidx];
            fb.ppu_y_pa = 0x108000000ULL;
            fb.ppu_uv_pa = 0x108200000ULL;
            fb.ppu_y_stride = s->coded_width;
            fb.ppu_uv_stride = s->coded_width;
            fb.status_pa = 0x1000F0000ULL;

            assert(xring_vdec_h264_build_regs(s, p, &sh, &dpb, &fb, 1u, regs) == 0);
            assert((regs[3] >> 27) == XRING_VC9000D_DEC_MODE_H264_HIGH10);
            assert(((regs[3] >> 19) & 1u) == 1u); /* PIC_TOPFIELD_E=1 (progressive) */
            assert(((regs[3] >> 15) & 1u) == 0u); /* DEC_OUT_DIS=0 so DPB writes out */
            assert(((regs[3] >> 8) & 1u) == 1u);  /* DEC_OUT_EC_BYPASS=1 */
            assert(((regs[3] >> 7) & 1u) == 0u);  /* fid=57=0 (NOT low-latency!) */
            assert(((regs[3] >> 6) & 1u) == 0u);  /* fid=58=0 (VCMD 0x43421500 uses swreg[297]!) */
            assert(((regs[3] >> 5) & 1u) == 0u);  /* fid=59=0 (NOT SKIP_MODE!) */
            assert(((regs[3] >> 3) & 1u) == 1u);  /* fid=61=1 */
            assert(((regs[3] >> 2) & 1u) == 1u);  /* fid=62=1 (H264DecInit normal mode) */
            assert(((regs[7] >> 31) & 1u) == exp_cabac);
            assert(((regs[8] >> 28) & 1u) == exp_8x8);
            assert(((regs[8] >> 16) & 1u) == (fidx == 0u ? 1u : 0u));
            assert((regs[8] & 0xFFFFu) == 0u);    /* 8-bit BIT_DEPTH_Y/C_MINUS8=0, NOT idr_pic_id! */
            assert((regs[12] >> 16) == sh.idr_pic_id);
            assert((regs[12] & 0xFFFFu) == ((3u << 13) | (4u << 10)));
            assert(regs[297] == 0x00406000u);     /* DWLPrepareCmds@0x57ea8 for H264HIGH10 */
            if (fidx == 0u) assert(regs[39] == 0u);
            else if (fidx == 1u) assert(regs[39] == 0x80000000u);
            else if (fidx == 2u) assert(regs[39] == 0xC0000000u);
            /* Verify swreg[174..175] = qtable_pa (CABAC/POC/Scaling) & swreg[170..173/176..177] = 0 */
            assert(regs[170] == 0u && regs[171] == 0u && regs[172] == 0u && regs[173] == 0u);
            assert(regs[174] == (uint32_t)(fb.qtable_pa >> 32) &&
                   regs[175] == (uint32_t)(fb.qtable_pa & 0xFFFFFFFFULL));
            assert(regs[176] == 0u && regs[177] == 0u);
            /* Verify PPU0 crop_step_rshift=1 geometry */
            assert(regs[393] == ((((uint32_t)exp_coded_w >> 1) << 16) | ((uint32_t)exp_coded_h >> 1)));
            assert(regs[395] == (((uint32_t)exp_coded_w << 16) | (uint32_t)exp_coded_h));
            /* Verify zero NULL-PA ref slots in swreg[64..165] */
            for (uint32_t r = 0u; r < 16u; ++r) {
                uint64_t ry = ((uint64_t)regs[66u + r * 2u] << 32) | regs[67u + r * 2u];
                assert(ry != 0ULL);
            }
            uint32_t cbytes = 0u;
            assert(xring_vdec_hevc_build_vcmd(regs, fb.status_pa, vcmd, sizeof(vcmd), &cbytes) == 0);
            assert(cbytes == XRING_HEVC_VCMD_EXPECTED_BYTES);
            assert((vcmd[0] & 0xFFFFu) == XRING_VCODEC_VCMD_REG_EXT_INT_GATE &&
                   vcmd[1] == XRING_HEVC_VCMD_REG25_MASK);

            xring_h264_dpb_mark_after_decode(&dpb, s, &sh, pidx, poc);
            fidx++;
            au_start = pos;
            in_au_vcl = false;
            if (pos == len) break;
        }
        if (sc_len != 0u && pos + sc_len < len) {
            uint8_t nt = bs[pos + sc_len] & 0x1Fu;
            if (nt == 5u || nt == 1u) in_au_vcl = true;
            pos += sc_len;
        } else {
            pos++;
        }
    }
    assert(fidx == 3u);
    (void)tag;
}

static void test_14_h264_multiframe_baseline_main_high_dpb_cabac_swreg(void)
{
    verify_h264_multiframe_clip("baseline_64x64_ipp",
                                kXringTv_baseline_64x64_ipp_annexb, XRING_TV_BASELINE_64X64_IPP_LEN,
                                64u, 64u, 64u, 64u, 0u, 0u);
    verify_h264_multiframe_clip("main_128x96_cabac_ipp",
                                kXringTv_main_128x96_cabac_ipp_annexb, XRING_TV_MAIN_128X96_CABAC_IPP_LEN,
                                128u, 96u, 128u, 96u, 1u, 0u);
    verify_h264_multiframe_clip("high_128x96_8x8_ipp",
                                kXringTv_high_128x96_8x8_ipp_annexb, XRING_TV_HIGH_128X96_8X8_IPP_LEN,
                                128u, 96u, 128u, 96u, 1u, 1u);
    verify_h264_multiframe_clip("high_192x108_crop_ipp",
                                kXringTv_high_192x108_crop_ipp_annexb, XRING_TV_HIGH_192X108_CROP_IPP_LEN,
                                192u, 108u, 192u, 112u, 1u, 1u);
    printf("  [PASS] test_14_h264_multiframe_baseline_main_high_dpb_cabac_swreg\n");
}

static void test_15_h264_dpb_mmco_sliding_window_and_bslice_reject(void)
{
    struct XringH264Sps sps;
    struct XringH264SliceHeader sh;
    struct XringH264Dpb dpb;
    memset(&sps, 0, sizeof(sps));
    sps.valid = true;
    sps.log2_max_frame_num_minus4 = 0u; /* max_fn = 16 */
    sps.pic_order_cnt_type = 0u;
    sps.log2_max_pic_order_cnt_lsb_minus4 = 0u; /* max_lsb = 16 */
    sps.max_num_ref_frames = 3u;

    /* 1. Sliding window eviction when refs exceed max_num_ref_frames=3 */
    xring_h264_dpb_reset(&dpb, 3u, 4u);
    for (uint16_t fn = 0u; fn < 5u; ++fn) {
        memset(&sh, 0, sizeof(sh));
        sh.valid = true;
        sh.nal_ref_idc = 2u;
        sh.is_idr = (fn == 0u);
        sh.frame_num = fn;
        sh.pic_order_cnt_lsb = (uint32_t)((fn * 4u) & 15u);
        uint8_t pidx = xring_h264_dpb_pick_free_pool_idx(&dpb);
        int32_t poc = xring_h264_compute_poc(&dpb, &sps, &sh);
        if (fn == 4u) assert(poc == 16); /* POC Type 0 MSB wraparound verified! */
        xring_h264_dpb_mark_after_decode(&dpb, &sps, &sh, pidx, poc);
    }
    /* Exactly 3 active refs remain (fn 2, 3, 4; fn 0 & 1 evicted by sliding window) */
    uint32_t active = 0u;
    for (uint32_t i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (dpb.refs[i].in_use) {
            active++;
            assert(dpb.refs[i].frame_num >= 2u && dpb.refs[i].frame_num <= 4u);
        }
    }
    assert(active == 3u);

    /* 2. P-slice initial RefPicList0 sorts short-term descending by pic_num, then long-term ascending */
    dpb.refs[0].is_long_term = true;
    dpb.refs[0].long_term_frame_idx = 0u;
    uint8_t pinit[XRING_H264_MAX_DPB_REFS];
    xring_h264_build_p_init_reflist(&dpb, &sps, 5u, pinit);
    /* First two entries must be the two short-term refs descending, 3rd entry must be long-term slot 0 */
    assert(!dpb.refs[pinit[0]].is_long_term && !dpb.refs[pinit[1]].is_long_term);
    assert(dpb.refs[pinit[0]].pic_num > dpb.refs[pinit[1]].pic_num);
    assert(pinit[2] == 0u && dpb.refs[pinit[2]].is_long_term);

    /* 3. MMCO 5 clears entire DPB */
    memset(&sh, 0, sizeof(sh));
    sh.valid = true; sh.nal_ref_idc = 2u; sh.frame_num = 5u;
    sh.adaptive_ref_pic_marking_mode_flag = 1u; sh.mmco_count = 1u; sh.mmco[0].op = 5u;
    xring_h264_dpb_mark_after_decode(&dpb, &sps, &sh, 0u, 0);
    active = 0u;
    for (uint32_t i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (dpb.refs[i].in_use) active++;
    }
    assert(active == 1u);

    /* 4. SP-slice (slice_type=3) cleanly rejected with -19 (B-slices accepted in v2.6 Suite 21!) */
    static struct XringH264Sps sps_tbl[XRING_H264_MAX_SPS];
    static struct XringH264Pps pps_tbl[XRING_H264_MAX_PPS];
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    sps_tbl[0] = sps;
    pps_tbl[0].valid = true; pps_tbl[0].sps_id = 0u;
    /* ue(0)=1 (first_mb=0), ue(3)=00100 (slice_type=3 SP-slice), ue(0)=1 (pps_id=0) -> 0b10010010 = 0x92 */
    const uint8_t spslice_nal[4] = { 0x92u, 0x00u, 0x00u, 0x80u };
    uint8_t rbsp[32];
    assert(xring_h264_parse_slice_header(0x41u, spslice_nal, sizeof(spslice_nal),
                                         sps_tbl, pps_tbl, rbsp, sizeof(rbsp), &sh) == -19);

    printf("  [PASS] test_15_h264_dpb_mmco_sliding_window_and_spslice_reject\n");
}

static void test_16_mode6_dt_us_wrap_guard_and_d5500_validation(void)
{
    /* Fix for v1.4 Mode 6 dt_us wrap (2909813436 -> safe monotonic bounded us) */
    assert(xring_vcodec_safe_dt_us(10000ULL, 10000ULL + 12000ULL, 24000000ULL, 999u) == 500u);
    assert(xring_vcodec_safe_dt_us(50000ULL, 49000ULL, 24000000ULL, 250u) == 250u); /* backward wrap */
    assert(xring_vcodec_safe_dt_us(0ULL, 24000000ULL * 90ULL, 24000000ULL, 300u) == 300u); /* >60s skew */
    assert(xring_vcodec_safe_dt_us(0ULL, 1000ULL, 0ULL, 400u) == 400u); /* zero freq */
    assert(xring_vcodec_safe_dt_us(0ULL, 0xFFFFFFFFFFFF0000ULL, 24000000ULL, 500u) == 500u); /* overflow */

    /* CreateDecoder bounds & 24A446 codec/extradata validation */
    struct XringD5500CreateIn cin;
    struct XringD5500CreateOut cout;
    memset(&cin, 0, sizeof(cin));
    cin.width = 1920u; cin.height = 1088u; cin.codec = XRING_D5500_CODEC_H264;
    cin.extradata_packed = (4u << 24) | 0x30u;
    cin.nalu_length_size = 4u;
    cin.ring_surface_id = 0x1234u;
    assert(xring_d5500_validate_create(&cin) == 0);
    assert(xring_d5500_create_extradata_len(&cin) == 0x30u);
    assert(xring_d5500_create_nalu_len_size(&cin) == 4u);
    cin.codec = XRING_D5500_CODEC_HEVC;
    assert(xring_d5500_validate_create(&cin) == 0); /* HEVC accepted in Slice 2B (v2.1)! */
    cin.width = 3840u; cin.height = 2176u;
    assert(xring_d5500_validate_create(&cin) == 0); /* 4K HEVC accepted */
    cin.codec = 4u;
    assert(xring_d5500_validate_create(&cin) == -4); /* Unknown codec rejected */
    cin.codec = XRING_D5500_CODEC_H264;
    cin.width = 3842u; cin.height = 1088u;
    assert(xring_d5500_validate_create(&cin) < 0);
    cin.width = 64u; cin.height = 8u;
    assert(xring_d5500_validate_create(&cin) < 0);
    xring_d5500_fill_create_out(&cout, 0u, 0u);
    assert(cout.dpb_size == 16u && cout.status == 0u && cout.max_in_flight == 4u && cout.capabilities == 0x3u);

    /* CreateOut.info_words[] (24A446 H264H8 GetProperty(10) H.264 8b cropped + HEVC Main10 10b) */
    xring_d5500_fill_create_out_info(&cout, 16u, 4u, 192u, 112u, 192u, 108u, 1u, 0u, 0u, 0u);
    assert(cout.info_words[XRING_D5500_INFO_CODED_W_MBS] == 12u);
    assert(cout.info_words[XRING_D5500_INFO_CODED_H_MBS] == 7u);
    assert(cout.info_words[XRING_D5500_INFO_FULL_RANGE] == 0u);
    assert(cout.info_words[XRING_D5500_INFO_CHROMA_FORMAT_IDC] == 1u);
    assert(cout.info_words[XRING_D5500_INFO_BIT_DEPTH_LUMA_M8] == 0u);
    assert(cout.info_words[XRING_D5500_INFO_BIT_DEPTH_CHROMA_M8] == 0u);
    assert(cout.info_words[XRING_D5500_INFO_DISPLAY_WIDTH] == 192u);
    assert(cout.info_words[XRING_D5500_INFO_DISPLAY_HEIGHT] == 108u);
    xring_d5500_fill_create_out_info(&cout, 16u, 4u, 128u, 96u, 128u, 96u, 1u, 2u, 2u, 1u);
    assert(cout.info_words[XRING_D5500_INFO_CODED_W_MBS] == 8u);
    assert(cout.info_words[XRING_D5500_INFO_CODED_H_MBS] == 6u);
    assert(cout.info_words[XRING_D5500_INFO_FULL_RANGE] == 1u);
    assert(cout.info_words[XRING_D5500_INFO_CHROMA_FORMAT_IDC] == 1u);
    assert(cout.info_words[XRING_D5500_INFO_BIT_DEPTH_LUMA_M8] == 2u);
    assert(cout.info_words[XRING_D5500_INFO_BIT_DEPTH_CHROMA_M8] == 2u);
    assert(cout.info_words[XRING_D5500_INFO_DISPLAY_WIDTH] == 128u);
    assert(cout.info_words[XRING_D5500_INFO_DISPLAY_HEIGHT] == 96u);

    printf("  [PASS] test_16_mode6_dt_us_wrap_guard_and_d5500_validation\n");
}

/* ============================================================================
 * Suite 17 & 18: Slice 2B HEVC Main (8-bit NV12) & Main10 (10-bit P010LE)
 * ============================================================================ */

static void verify_hevc_multiframe_clip(const char *tag,
                                        const uint8_t *bs,
                                        size_t len,
                                        uint16_t exp_disp_w,
                                        uint16_t exp_disp_h,
                                        uint16_t exp_coded_w,
                                        uint16_t exp_coded_h,
                                        uint8_t exp_bdepth,
                                        uint32_t exp_frames,
                                        bool run_mock_vcmd)
{
    static struct XringHevcVps vps[XRING_HEVC_MAX_VPS];
    static struct XringHevcSps sps[XRING_HEVC_MAX_SPS];
    static struct XringHevcPps pps[XRING_HEVC_MAX_PPS];
    static struct XringHevcDpb dpb;
    static struct XringHevcScanScratch scratch;
    static uint16_t tile_info[128];
    static uint8_t scale_dma[XRING_HEVC_SCALING_LIST_DMA_BYTES];
    static uint32_t regs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];

    memset(vps, 0, sizeof(vps));
    memset(sps, 0, sizeof(sps));
    memset(pps, 0, sizeof(pps));

    size_t pos = 0u, au_start = 0u;
    bool in_au_vcl = false;
    uint32_t fidx = 0u;

    while (pos <= len) {
        bool flush_au = false;
        size_t sc_len = 0u;
        if (pos == len) {
            flush_au = in_au_vcl;
        } else if (pos + 4u <= len && bs[pos] == 0u && bs[pos + 1u] == 0u && bs[pos + 2u] == 0u && bs[pos + 3u] == 1u) {
            sc_len = 4u;
        } else if (pos + 3u <= len && bs[pos] == 0u && bs[pos + 1u] == 0u && bs[pos + 2u] == 1u) {
            sc_len = 3u;
        }
        if (sc_len != 0u && pos + sc_len + 1u < len) {
            uint8_t nt = (uint8_t)((bs[pos + sc_len] >> 1) & 0x3Fu);
            if (in_au_vcl && (nt == XRING_HEVC_NAL_VPS || nt == XRING_HEVC_NAL_SPS ||
                              nt == XRING_HEVC_NAL_PPS || nt == 35u ||
                              nt < 32u)) {
                flush_au = true;
            }
        }
        if (flush_au) {
            struct XringHevcAuScanResult scan;
            struct XringHevcSliceHeader sh;
            assert(xring_hevc_scan_annexb_au(bs + au_start, pos - au_start, vps, sps, pps, &scratch, &scan) == 0);
            assert(scan.has_vcl);
            assert(xring_hevc_parse_slice_header(scan.slice_nal_hdr0, scan.slice_nal_hdr1,
                                                 bs + au_start + scan.slice_payload_offset,
                                                 scan.slice_payload_len, sps, pps,
                                                 scratch.rbsp, sizeof(scratch.rbsp), &sh) == 0);
            const struct XringHevcPps *p = &pps[sh.pps_id];
            const struct XringHevcSps *s = &sps[p->sps_id];
            assert(s->valid && p->valid);
            assert(s->display_width == exp_disp_w && s->display_height == exp_disp_h);
            assert(s->pic_width == exp_coded_w && s->pic_height == exp_coded_h);
            assert(s->bit_depth_luma == exp_bdepth && s->bit_depth_chroma == exp_bdepth);

            if (fidx == 0u) {
                assert(sh.is_idr && sh.hw_skip_bits == 0u);
                xring_hevc_dpb_reset(&dpb, 6u);
            } else {
                assert(!sh.is_idr && sh.slice_type == XRING_HEVC_SLICE_P);
                assert(sh.hw_skip_bits > 0u); /* Critical VC9000D P-slice HW_SKIP_BITS! */
            }

            int32_t poc = xring_hevc_compute_poc(&dpb, s, &sh);
            assert(poc == (int32_t)fidx);
            xring_hevc_dpb_prepare_refs(&dpb, s, &sh, poc);
            if (fidx == 0u) {
                assert(dpb.ref_count == 0u);
            } else {
                assert(dpb.ref_count >= 1u);
                assert(dpb.ref_poc_diff[0] > 0);
            }

            uint8_t pidx = xring_hevc_dpb_pick_free_pool_idx(&dpb);
            for (uint32_t r = 0u; r < XRING_HEVC_MAX_REFS; ++r) {
                if (dpb.slots[r].in_use) assert(dpb.slots[r].pool_idx != pidx);
            }

            memset(tile_info, 0, sizeof(tile_info));
            assert(xring_vdec_hevc_build_tile_info(s, p, tile_info, sizeof(tile_info)) == 0);
            assert(tile_info[0] >= 1u && tile_info[1] >= 1u);
            xring_hevc_pack_scaling_list_dma(p->pps_scaling_list_data_present ? &p->scaling : &s->scaling,
                                             scale_dma, sizeof(scale_dma));

            struct XringVdecHevcFrameBuffers fb;
            memset(&fb, 0, sizeof(fb));
            fb.stream_pa = 0x104002000ULL;
            fb.stream_len = (uint32_t)scan.vcl_stream_len;
            fb.stream_buf_len = 65536u;
            fb.tile_info_pa = 0x104003000ULL;
            fb.scale_list_pa = 0x104004000ULL;
            fb.vert_filt_pa = 0x104010000ULL;
            fb.sao_filt_pa = 0x104050000ULL;
            fb.bsd_ctrl_pa = 0x104080000ULL;
            fb.vert_mv_pa = 0x104090000ULL;
            fb.aux_edge_pa = 0x1040A0000ULL;
            for (uint32_t k = 0u; k < XRING_HEVC_MAX_DPB_POOL; ++k) {
                fb.pool_y_pa[k] = 0x105000000ULL + (uint64_t)k * 0x400000ULL;
                fb.pool_uv_pa[k] = 0x105200000ULL + (uint64_t)k * 0x400000ULL;
                fb.pool_dmv_pa[k] = 0x105300000ULL + (uint64_t)k * 0x400000ULL;
            }
            fb.cur_dpb_y_pa = fb.pool_y_pa[pidx];
            fb.cur_dpb_uv_pa = fb.pool_uv_pa[pidx];
            fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[pidx];
            fb.ppu_y_pa = 0x10A000000ULL;
            fb.ppu_uv_pa = 0x10A200000ULL;
            fb.ppu_out_mode = (exp_bdepth > 8u) ? XRING_HEVC_PPU0_OUT_P010_10BIT : XRING_HEVC_PPU0_OUT_NV12_8BIT;
            fb.status_pa = 0x104001000ULL;

            assert(xring_vdec_hevc_build_regs(s, p, &sh, &dpb, &fb, 1u, regs) == 0);
            assert(regs[1] == XRING_VC9000D_SW1_DEC_E);
            assert(regs[2] == XRING_VC9000D_SW2_HEVC_SWAP);
            /* P0-1 anti-regression: normal full-frame HEVC (low_latency==0, skip_dpb==0) */
            assert((regs[3] >> 27) == XRING_VC9000D_DEC_MODE_HEVC);
            assert(((regs[3] >> 15) & 1u) == 0u); /* DEC_OUT_DIS=0 */
            assert(((regs[3] >> 12) & 1u) == 1u); /* WRITE_MVS_E=1 */
            assert(((regs[3] >> 8) & 1u) == 1u);  /* DEC_OUT_EC_BYPASS=1 (RFC off) */
            assert(((regs[3] >> 7) & 1u) == 0u);  /* fid=57=0 (NOT low-latency!) */
            assert(((regs[3] >> 5) & 1u) == 0u);  /* fid=59=0 (NOT skip/parasitic DPB!) */
            assert(((regs[3] >> 3) & 1u) == 1u);  /* fid=61=1 (SetCommonConfigRegs) */
            assert(((regs[3] >> 2) & 1u) == 1u);  /* fid=62=1 (HevcDecInit normal mode) */
            assert(((regs[3] >> 1) & 1u) == 0u);  /* fid=63=0 (NO ext stream-status polling!) */
            assert((regs[3] & 1u) == 0u);         /* fid=64=0 */
            assert(regs[176] == 0u && regs[177] == 0u); /* HWIF_LG_STREAM_STATUS_BASE=0 */
            /* P1-2 anti-regression: TEMPO_MVP_E (fid=77, swreg[5][11]) on non-IDR P/B */
            assert(((regs[5] >> 11) & 1u) == ((s->temporal_mvp_enabled && !sh.is_idr) ? 1u : 0u));
            /* P0-2 anti-regression: single-core XRING O1 (matches Mode 6 H.264 PASS) */
            assert(regs[58] == 0x00006210u);
            assert((regs[58] & 0x60000000u) == 0u);
            assert(regs[317] == 0x00001812u);
            /* P1-3 hygiene */
            assert(regs[268] == 0u && regs[269] == 0u);
            assert(((regs[8] >> 6) & 3u) == (uint32_t)(exp_bdepth - 8u));
            assert(((regs[8] >> 4) & 3u) == (uint32_t)(exp_bdepth - 8u));
            assert((regs[9] & 0x3FFFu) == sh.hw_skip_bits);
            assert(((regs[13] >> 31) & 1u) == 1u); /* START_CODE_E=1 */
            uint32_t ctb_mask = (1u << s->log2_max_cb_size) - 1u;
            assert(((regs[20] >> 31) & 1u) == (((exp_coded_w & ctb_mask) != 0u) ? 1u : 0u));
            assert(((regs[20] >> 30) & 1u) == (((exp_coded_h & ctb_mask) != 0u) ? 1u : 0u));
            uint32_t exp_dstr = xring_vdec_hevc_dec_stride(exp_coded_w, exp_bdepth);
            assert(regs[314] == ((exp_dstr << 16) | exp_dstr));
            assert(regs[353] == 0x08000001u);
            /* P1-1 anti-regression: PPU0 NV12 vs true P010LE (MSB-aligned, NOT I010!) */
            if (exp_bdepth > 8u) {
                assert(regs[384] == 0x08040004u);
                assert(((regs[384] >> 11) & 3u) == 0u);
            } else {
                assert(regs[384] == 0x08000004u);
            }
            assert(regs[384] == (exp_bdepth > 8u ? XRING_HEVC_PPU0_SW384_P010_10BIT : XRING_HEVC_PPU0_SW384_NV12_8BIT));
            uint32_t exp_pstr = (exp_bdepth > 8u) ? ((uint32_t)exp_coded_w * 2u) : (uint32_t)exp_coded_w;
            assert(regs[391] == ((exp_pstr << 16) | exp_pstr));
            assert(regs[393] == ((((uint32_t)exp_coded_w >> 1) << 16) | ((uint32_t)exp_coded_h >> 1)));
            assert(regs[395] == (((uint32_t)exp_coded_w << 16) | (uint32_t)exp_coded_h));

            /* Verify zero NULL-PA reference slots */
            for (uint32_t r = 0u; r < XRING_HEVC_MAX_REFS; ++r) {
                uint64_t ry = ((uint64_t)regs[66u + r * 2u] << 32) | regs[67u + r * 2u];
                assert(ry != 0ULL);
            }

            uint32_t cbytes = 0u;
            assert(xring_vdec_hevc_build_vcmd(regs, fb.status_pa, vcmd, sizeof(vcmd), &cbytes) == XRING_VCODEC_VCMD_OK);
            assert(cbytes == XRING_HEVC_VCMD_EXPECTED_BYTES);

            if (run_mock_vcmd && fidx == 0u) {
                uint32_t hw_vcmd_reg25 = 0u, hw_axife[64], hw_main[XRING_VC9000D_SWREG_COUNT], st_mem[8];
                memset(hw_axife, 0, sizeof(hw_axife));
                memset(hw_main, 0, sizeof(hw_main));
                memset(st_mem, 0, sizeof(st_mem));
                bool saw_reg25 = false, saw_kick = false, saw_stall = false, saw_clr = false, saw_end = false;
                uint32_t off = 0u, nw = cbytes / 4u;
                while (off < nw) {
                    uint32_t w = vcmd[off];
                    uint32_t op = w & XRING_VCODEC_VCMD_OP_MASK;
                    if (op == XRING_VCODEC_VCMD_OP_WREG) {
                        uint32_t cnt = xring_vcodec_vcmd_decode_len(w);
                        uint32_t roff = w & 0xFFFFu;
                        if (roff == XRING_VCODEC_VCMD_REG_EXT_INT_GATE) {
                            hw_vcmd_reg25 = vcmd[off + 1u];
                            saw_reg25 = true;
                        } else if (roff >= XRING_VCODEC_VDEC_OFF_MAIN) {
                            uint32_t base = (roff - XRING_VCODEC_VDEC_OFF_MAIN) / 4u;
                            for (uint32_t i = 0u; i < cnt; ++i) {
                                hw_main[base + i] = vcmd[off + 1u + i];
                                if (base + i == 1u && (vcmd[off + 1u + i] & XRING_VC9000D_SW1_DEC_E) != 0u) {
                                    assert((hw_main[3] >> 27) == XRING_VC9000D_DEC_MODE_HEVC);
                                    assert(hw_main[384] == regs[384]);
                                    saw_kick = true;
                                    hw_main[0] = 0x90011033u;
                                    hw_main[1] = XRING_VC9000D_SW1_DEC_RDY_INT | XRING_VC9000D_SW1_DEC_IRQ;
                                    hw_main[63] = 54321u;
                                }
                            }
                        } else if (roff >= XRING_VCODEC_VDEC_OFF_AXIFE) {
                            uint32_t base = (roff - XRING_VCODEC_VDEC_OFF_AXIFE) / 4u;
                            for (uint32_t i = 0u; i < cnt && base + i < 64u; ++i) hw_axife[base + i] = vcmd[off + 1u + i];
                        }
                        off += ((cnt + 2u) >> 1) << 1;
                    } else if (op == XRING_VCODEC_VCMD_OP_STALL) {
                        assert((w & 0xFFFFu) == XRING_VCODEC_VCMD_VCD_RDY_MASK && saw_kick);
                        saw_stall = true;
                        off += 2u;
                    } else if (op == XRING_VCODEC_VCMD_OP_RREG) {
                        uint32_t cnt = xring_vcodec_vcmd_decode_len(w);
                        uint32_t roff = w & 0xFFFFu;
                        uint64_t dst = ((uint64_t)vcmd[off + 2u] << 32) | vcmd[off + 1u];
                        uint32_t di = (uint32_t)((dst - fb.status_pa) / 4ULL);
                        uint32_t si = (roff - XRING_VCODEC_VDEC_OFF_MAIN) / 4u;
                        for (uint32_t i = 0u; i < cnt; ++i) st_mem[di + i] = hw_main[si + i];
                        off += 4u;
                    } else if (op == XRING_VCODEC_VCMD_OP_CLRINT) {
                        assert(((w >> 25) & 3u) == XRING_VCODEC_VCMD_CLRINT_VCD_RW1C);
                        hw_main[1] &= ~vcmd[off + 1u];
                        saw_clr = true;
                        off += 2u;
                    } else if (op == XRING_VCODEC_VCMD_OP_END) {
                        saw_end = true;
                        off += 2u;
                    } else {
                        assert(false && "unexpected HEVC VCMD opcode");
                    }
                }
                assert(saw_reg25 && hw_vcmd_reg25 == XRING_HEVC_VCMD_REG25_MASK);
                assert(saw_kick && saw_stall && saw_clr && saw_end);
                assert(hw_axife[XRING_VCODEC_AXIFE_REG_FRONTEND_EN / 4u] == 2u);
                assert(st_mem[0] == 0x90011033u && st_mem[7] == 54321u && hw_main[1] == 0u);
            }

            xring_hevc_dpb_insert_current(&dpb, pidx, poc);
            fidx++;
            au_start = pos;
            in_au_vcl = false;
            if (pos == len) break;
        }
        if (sc_len != 0u && pos + sc_len + 1u < len) {
            uint8_t nt = (uint8_t)((bs[pos + sc_len] >> 1) & 0x3Fu);
            if (nt < 32u) in_au_vcl = true;
            pos += sc_len;
        } else {
            pos++;
        }
    }
    assert(fidx == exp_frames);
    (void)tag;
}

static void test_17_hevc_main_8bit_idr_multiframe_dpb_swreg_vcmd_mode7(void)
{
    verify_hevc_multiframe_clip("hevc8_64x64_idr",
                                kXringHevc8IdrAnnexB, XRING_HEVC8_IDR_ANNEXB_LEN,
                                64u, 64u, 64u, 64u, 8u, 1u, true);
    verify_hevc_multiframe_clip("hevc_main_128x96_ipp",
                                kXringHtv_hevc_main_128x96_ipp_annexb, XRING_HTV_HEVC_MAIN_128X96_IPP_LEN,
                                128u, 96u, 128u, 96u, 8u, 3u, false);
    verify_hevc_multiframe_clip("hevc_main_192x108_crop_ipp",
                                kXringHtv_hevc_main_192x108_crop_ipp_annexb, XRING_HTV_HEVC_MAIN_192X108_CROP_IPP_LEN,
                                192u, 108u, 192u, 112u, 8u, 3u, false);
    printf("  [PASS] test_17_hevc_main_8bit_idr_multiframe_dpb_swreg_vcmd_mode7\n");
}

static void test_18_hevc_main10_10bit_p010_scaling_verify_and_mode8_diag(void)
{
    /* 1. HEVC Main10 10-bit 64x64 IDR + 128x96 I+P+P with full P010LE SWREG + Mock VCMD */
    verify_hevc_multiframe_clip("hevc10_64x64_idr",
                                kXringHevc10IdrAnnexB, XRING_HEVC10_IDR_ANNEXB_LEN,
                                64u, 64u, 64u, 64u, 10u, 1u, true);
    verify_hevc_multiframe_clip("hevc_main10_128x96_ipp",
                                kXringHtv_hevc_main10_128x96_ipp_annexb, XRING_HTV_HEVC_MAIN10_128X96_IPP_LEN,
                                128u, 96u, 128u, 96u, 10u, 3u, false);

    /* 2. Scaling list default fill + transposed 1008B DMA pack sanity */
    struct XringHevcScalingList sl;
    uint8_t dma[XRING_HEVC_SCALING_LIST_DMA_BYTES];
    xring_hevc_fill_default_scaling_list(&sl);
    assert(sl.sl4x4[0][0] == 16u && sl.sl8x8[0][0] == 16u && sl.sl8x8[0][63] == 115u);
    assert(sl.dc[0] == 16u && sl.dc[7] == 16u);
    xring_hevc_pack_scaling_list_dma(&sl, dma, sizeof(dma));
    assert(dma[0] == 16u && dma[16] == 16u && dma[111] == 16u && dma[112] == 16u && dma[175] == 115u);

    /* 3. Mode 7 / Mode 8 S2B output CRC verifier (PASS, mismatch -11, HW err -10) */
    uint8_t ybuf[XRING_HEVC_S2B_P010_Y_BYTES];
    uint8_t uvbuf[XRING_HEVC_S2B_P010_UV_BYTES];
    struct XringVdecS2bVerifyResult vr;
    for (uint32_t i = 0u; i < sizeof(ybuf); ++i) ybuf[i] = (uint8_t)(i * 7u + 3u);
    for (uint32_t i = 0u; i < sizeof(uvbuf); ++i) uvbuf[i] = (uint8_t)(i * 11u + 5u);
    uint32_t yc = xring_vdec_crc32(ybuf, sizeof(ybuf));
    uint32_t uvc = xring_vdec_crc32(uvbuf, sizeof(uvbuf));
    uint32_t fc = ~xring_vdec_crc32_update(xring_vdec_crc32_update(0xFFFFFFFFu, ybuf, sizeof(ybuf)), uvbuf, sizeof(uvbuf));
    uint32_t ok_sw1 = XRING_VC9000D_SW1_DEC_RDY_INT | XRING_VC9000D_SW1_DEC_IRQ;
    assert(xring_vdec_hevc_verify_s2b_output(ok_sw1, XRING_VCODEC_VCMD_IRQ_END,
                                             ybuf, sizeof(ybuf), uvbuf, sizeof(uvbuf),
                                             yc, uvc, fc, &vr) == 0);
    assert(vr.all_pass && vr.status_ok && vr.y_crc_match && vr.uv_crc_match && vr.full_crc_match);
    assert(xring_vdec_hevc_verify_s2b_output(ok_sw1, XRING_VCODEC_VCMD_IRQ_END,
                                             ybuf, sizeof(ybuf), uvbuf, sizeof(uvbuf),
                                             yc ^ 1u, uvc, fc, &vr) == -11);
    assert(vr.status_ok && !vr.y_crc_match && !vr.all_pass);
    assert(xring_vdec_hevc_verify_s2b_output(XRING_VC9000D_SW1_DEC_ERROR_INT, XRING_VCODEC_VCMD_IRQ_END,
                                             ybuf, sizeof(ybuf), uvbuf, sizeof(uvbuf),
                                             yc, uvc, fc, &vr) == -10);
    assert(!vr.status_ok && !vr.all_pass);

    /* 4. Mode 7 & Mode 8 diag.vcodec formatter check */
    struct XringVcodecDiagSnap snap;
    char dline[512];
    memset(&snap, 0, sizeof(snap));
    snap.hw_mode = XRING_VCODEC_HW_VDEC_HEVC8_IDR;
    snap.selftest_ok = true;
    snap.vdec_display_preserved = true;
    snap.s2b_ran = true;
    snap.s2b_mode = 7u;
    snap.s2b_pass = true;
    snap.s2b_crc_match = true;
    snap.s2b_dec_swreg1 = ok_sw1;
    snap.s2b_y_crc32 = XRING_HEVC8_IDR_Y_CRC32;
    snap.s2b_uv_crc32 = XRING_HEVC8_IDR_UV_CRC32;
    snap.s2b_full_crc32 = XRING_HEVC8_IDR_NV12_CRC32;
    snap.s2b_dt_us = 288u;
    assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 40u);
    assert(strstr(dline, "vcodec.hw=7") != NULL && strstr(dline, "s2b7=PASS") != NULL);
    assert(strstr(dline, "full=0x652d300b") != NULL && strstr(dline, "match=1") != NULL);

    snap.hw_mode = XRING_VCODEC_HW_VDEC_HEVC10_IDR;
    snap.s2b_mode = 8u;
    snap.s2b_y_crc32 = XRING_HEVC10_IDR_P010_Y_CRC32;
    snap.s2b_uv_crc32 = XRING_HEVC10_IDR_P010_UV_CRC32;
    snap.s2b_full_crc32 = XRING_HEVC10_IDR_P010_CRC32;
    assert(xring_vcodec_format_diag_line(&snap, dline, sizeof(dline)) > 40u);
    assert(strstr(dline, "vcodec.hw=8") != NULL && strstr(dline, "s2b8=PASS") != NULL);
    assert(strstr(dline, "full=0x9c7bcafd") != NULL);

    printf("  [PASS] test_18_hevc_main10_10bit_p010_scaling_verify_and_mode8_diag\n");
}

/* ============================================================================
 * Suite 19 (v2.4): H264HIGH10 QTABLE Offset (0xEF0) + swreg[174..175] +
 *                  Android-Exact Two-Tier VC9000D/VCMD Fault Recovery
 * ============================================================================ */

struct RecovMockCtx {
    bool     media1_on;
    bool     vdec_subsys_on;
    bool     vdec_core_on;
    bool     gpc_on;
    bool     vdec_clks_non_ao_on;
    bool     tcu_on;
    bool     smmu_on;
    bool     tbu0_on;
    bool     axife_on;
    bool     fail_axife_flush;
    uint32_t vcd_sw1;
    uint32_t vcd_abort_clear_after;
    uint32_t vcd_abort_polls;
    bool     fail_vcmd_abort;
    uint32_t vcmd_abort_calls;
    uint32_t vcmd_reset_calls;
    uint32_t last_udelay_us;
    uint32_t udelay_100us_calls;
    uint32_t smmu_bypass_calls;
    uint32_t axife_flush_calls;
    uint32_t axife_enable_calls;
    uint32_t tbu0_unlink_calls;
    uint32_t tbu0_relink_calls;
    uint32_t rst0_w1c_while_tbu0_linked;
    uint32_t dpu_bits_22_6_touched;
    uint32_t rst0_vdec_writes;
    bool     media1_off_voted;
    bool     clk_before_tbu0_violation;
};

static uint32_t rec_m1_rd32(void *ctx, uint32_t off)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (off == XRING_VCODEC_M1_CRG_INTR_PU_VDEC) {
        return m->gpc_on ? XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT : XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT;
    }
    if (off == XRING_VCODEC_M1_CRG_CLKGT0_RO) return (1u << 4);
    if (off == XRING_VCODEC_M1_CRG_RST0_RO) return XRING_VCODEC_M1_RST0_TCU_BIT | XRING_VCODEC_M1_RST0_VDEC_MASK;
    return 0u;
}

static void rec_m1_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (off == XRING_VCODEC_M1_CRG_RST0_W1C || off == XRING_VCODEC_M1_CRG_RST0_W1S) {
        if ((val & 0x007FFFC0u) != 0u) {
            m->dpu_bits_22_6_touched++;
        }
        if ((val & XRING_VCODEC_M1_RST0_VDEC_MASK) != 0u) {
            m->rst0_vdec_writes++;
            if (off == XRING_VCODEC_M1_CRG_RST0_W1C && m->tbu0_on) {
                m->rst0_w1c_while_tbu0_linked++;
            }
        }
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1S) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) m->vdec_clks_non_ao_on = true;
    } else if (off == XRING_VCODEC_M1_CRG_CLKGT2_W1C) {
        if ((val & XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK) != 0u) m->vdec_clks_non_ao_on = false;
    } else if (off == XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC) {
        m->gpc_on = (val == XRING_VCODEC_M1_GPC_HIMASK_ENABLE);
    }
}

static int rec_xsp_reg(void *ctx, uint16_t pid, uint32_t rid, bool en)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    assert(pid == XRING_VCODEC_FFA_XSP1_PART_ID);
    if (rid == XRING_VCODEC_REG_MEDIA1_SUBSYS && !en) {
        m->media1_off_voted = true;
        return -1;
    }
    if (rid == XRING_VCODEC_REG_VDEC_SUBSYS) {
        m->vdec_subsys_on = en;
        return 0;
    }
    if (rid == XRING_VCODEC_REG_VDEC_CORE && en) {
        m->vdec_core_on = true;
        return 0;
    }
    return -1;
}

static int rec_tbu0(void *ctx, bool en, uint32_t sid, uint32_t ssid, uint32_t ssidv)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    (void)sid; (void)ssid; (void)ssidv;
    if (!en) {
        m->tbu0_unlink_calls++;
        if (!m->vdec_clks_non_ao_on) {
            m->clk_before_tbu0_violation = true;
            return XRING_MSMMU_ERR_TIMEOUT;
        }
    } else {
        m->tbu0_relink_calls++;
    }
    m->tbu0_on = en;
    return 0;
}

static int rec_smmu_cfg(void *ctx, bool en)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    m->smmu_on = en;
    return 0;
}

static int rec_tcu(void *ctx, bool en)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (!en && !m->vdec_clks_non_ao_on) {
        m->clk_before_tbu0_violation = true;
        return XRING_MSMMU_ERR_TIMEOUT;
    }
    m->tcu_on = en;
    return 0;
}

static int rec_axife(void *ctx, bool en)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (!en) {
        m->axife_flush_calls++;
        if (m->fail_axife_flush) {
            m->axife_on = false;
            return -1; /* Simulate AXIFEFlush timeout on wedged bus */
        }
    } else {
        m->axife_enable_calls++;
    }
    m->axife_on = en;
    return 0;
}

static void rec_udelay(void *ctx, uint32_t us)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (m) {
        m->last_udelay_us = us;
        if (us == 100u) m->udelay_100us_calls++;
    }
}

static int rec_vcmd_abort(void *ctx)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    m->vcmd_abort_calls++;
    return m->fail_vcmd_abort ? -1 : 0;
}

static void rec_vcmd_reset(void *ctx)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    m->vcmd_reset_calls++;
}

static uint32_t rec_vcd_rd32(void *ctx, uint32_t off)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (off == XRING_VCODEC_VCD_REG_INTERRUPT) {
        if ((m->vcd_sw1 & XRING_VCODEC_VCD_SW1_DEC_ABORT_E) != 0u &&
            (m->vcd_sw1 & XRING_VCODEC_VCD_SW1_DEC_E) != 0u) {
            m->vcd_abort_polls++;
            if (m->vcd_abort_polls >= m->vcd_abort_clear_after) {
                m->vcd_sw1 &= ~XRING_VCODEC_VCD_SW1_DEC_E;
                m->vcd_sw1 |= XRING_VCODEC_VCD_SW1_DEC_ABORT_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ;
            }
        }
        return m->vcd_sw1;
    }
    return 0u;
}

static void rec_vcd_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    if (off == XRING_VCODEC_VCD_REG_INTERRUPT) {
        if (val == 0u) {
            m->vcd_sw1 = 0u;
        } else if ((val & XRING_VCODEC_VCD_SW1_DEC_ABORT_E) != 0u) {
            m->vcd_sw1 |= XRING_VCODEC_VCD_SW1_DEC_ABORT_E;
        } else {
            /* RW1C clear of IRQ status bits [25:8] */
            m->vcd_sw1 &= ~(val & XRING_VCODEC_VCD_SW1_CLRINT_MASK);
        }
    }
}

static int rec_smmu_bypass(void *ctx)
{
    struct RecovMockCtx *m = (struct RecovMockCtx *)ctx;
    /* media1_smmu bypass MUST ONLY run with TBU0 unlinked! */
    assert(!m->tbu0_on);
    m->smmu_bypass_calls++;
    return XRING_MSMMU_OK;
}

static void test_19_vdec_two_tier_fault_recovery_and_h264_high10_qtable(void)
{
    /* 1. Verify H264HIGH10 (DEC_MODE=0x0F) QTABLE layout:
     *    - CABAC init table at +0x000..0xE5F
     *    - POC table at +0xE60..0xEE7 (w[32]=cur_poc, w[33]=0 for progressive)
     *    - Pad zeroed at +0xEE8..0xEEF (8 bytes)
     *    - Scaling lists at +0xEF0..0xFCF (224 bytes = 6x4x4 + 2x8x8, BE32 words) */
    {
        struct XringH264Dpb dpb;
        struct XringH264Sps sps;
        struct XringH264Pps pps;
        uint8_t qtable[XRING_H264_QTABLE_TOTAL_BYTES];
        memset(&sps, 0, sizeof(sps));
        memset(&pps, 0, sizeof(pps));
        xring_h264_dpb_reset(&dpb, 2u, 3u);
        sps.valid = true;
        pps.valid = true;
        pps.scaling.present = true;
        for (uint32_t m = 0u; m < 6u; ++m) {
            for (uint32_t k = 0u; k < 16u; ++k) {
                pps.scaling.list4x4[m][k] = (uint8_t)(0x10u + m * 16u + k);
            }
        }
        for (uint32_t m = 0u; m < 2u; ++m) {
            for (uint32_t k = 0u; k < 64u; ++k) {
                pps.scaling.list8x8[m][k] = (uint8_t)(0x80u + m * 64u + k);
            }
        }
        memset(qtable, 0xCC, sizeof(qtable));
        assert(xring_vdec_h264_build_qtable(&dpb, &sps, &pps, 42, qtable, sizeof(qtable)) == 0);
        const uint32_t *qw = (const uint32_t *)qtable;
        assert(qw[0xEE0u / 4u] == 42u);
        assert(qw[0xEE4u / 4u] == 0u);
        assert(qw[0xEE8u / 4u] == 0u && qw[0xEECu / 4u] == 0u);
        /* First 4x4 scaling word at +0xEF0 is rev(0x10, 0x11, 0x12, 0x13) -> 0x10111213 */
        assert(qw[0xEF0u / 4u] == 0x10111213u);
        /* First 8x8 scaling word at +0xEF0 + 6*16 = +0xF50 -> rev(0x80, 0x81, 0x82, 0x83) */
        assert(qw[0xF50u / 4u] == 0x80818283u);
        /* Final 8x8 scaling word at +0xFCC = +0xFD0 - 4 -> rev(0xFC, 0xFD, 0xFE, 0xFF) */
        assert(qw[0xFCCu / 4u] == 0xFCFDFEFFu);
        assert(XRING_H264_QTABLE_SCALE_OFFSET + 224u == XRING_H264_QTABLE_TOTAL_BYTES);

        /* H3/H4: Synthetic High-Profile multi-IDR with idr_pic_id=0x1234 -> swreg[12][31:16],
         * leaving swreg[8][15:0]=0 (BIT_DEPTH_Y/C_MINUS8 untouched!) & MIN/MAX_CB_SIZE intact */
        struct XringH264SliceHeader sh;
        struct XringVdecH264FrameBuffers fb;
        uint32_t hregs[XRING_VC9000D_SWREG_COUNT];
        memset(&sh, 0, sizeof(sh));
        memset(&fb, 0, sizeof(fb));
        sps.pic_width_in_mbs = 8u; sps.pic_height_in_mbs = 6u;
        sps.coded_width = 128u; sps.coded_height = 96u;
        sps.max_num_ref_frames = 2u; sps.pic_order_cnt_type = 0u;
        sh.valid = true; sh.is_idr = true; sh.nal_ref_idc = 3u;
        sh.idr_pic_id = 0x1234u; sh.frame_num = 0u;
        fb.stream_pa = 0x104002000ULL; fb.stream_len = 256u; fb.stream_buf_len = 4096u;
        fb.qtable_pa = 0x104003000ULL; fb.vert_mv_pa = 0x104004000ULL;
        fb.aux_edge_pa = 0x104005000ULL; fb.vert_filt_pa = 0x104006000ULL;
        fb.cur_dpb_y_pa = 0x104010000ULL; fb.cur_dpb_uv_pa = 0x104020000ULL; fb.cur_dpb_dmv_pa = 0x104030000ULL;
        fb.ppu_y_pa = 0x104040000ULL; fb.ppu_uv_pa = 0x104050000ULL;
        fb.ppu_y_stride = 128u; fb.ppu_uv_stride = 128u; fb.status_pa = 0x104001000ULL;
        assert(xring_vdec_h264_build_regs(&sps, &pps, &sh, &dpb, &fb, 1u, hregs) == 0);
        assert((hregs[8] & 0xFFFFu) == 0u); /* BIT_DEPTH_Y/C_MINUS8=0, NOT 0x1234! */
        assert((hregs[12] >> 16) == 0x1234u);
        assert((hregs[12] & 0xFFFFu) == ((3u << 13) | (4u << 10)));
        assert((hregs[3] & 0xE0u) == 0u && (hregs[3] & 0x10Cu) == 0x10Cu);
        assert(hregs[297] == 0x00406000u);
    }

    /* 2. Exhaustive fault classification matrix (Android xring_vdec.ko two-tier model) */
    {
        uint32_t ok_sw1 = XRING_VCODEC_VCD_SW1_DEC_RDY_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ;
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END, ok_sw1, 0u) ==
               XRING_VCODEC_FAULT_NONE);
        /* Case A: clean DEC_ERROR_INT (0x00010100) / DEC_BUFFER_INT / DEC_ASO_INT with IRQ_END=1, DEC_E=0 */
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END,
                                                XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                                0u) == XRING_VCODEC_FAULT_SOFT_VCMD_RESET);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END,
                                                XRING_VCODEC_VCD_SW1_DEC_BUFFER_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                                0u) == XRING_VCODEC_FAULT_SOFT_VCMD_RESET);
        /* Case B: VCMD timeout (irq=0), BUS_ERR, CMD_ERR, TIMEOUT, ABORT, stuck DEC_E=1, DEC_BUS_INT, DEC_TIMEOUT_INT */
        assert(xring_vcodec_vdec_classify_fault(0u, 0u, 0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END | XRING_VCODEC_VCMD_IRQ_BUS_ERR,
                                                ok_sw1, 0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END | XRING_VCODEC_VCMD_IRQ_CMD_ERR,
                                                ok_sw1, 0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END | XRING_VCODEC_VCMD_IRQ_TIMEOUT,
                                                ok_sw1, 0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END | XRING_VCODEC_VCMD_IRQ_ABORT,
                                                ok_sw1, 0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END, ok_sw1,
                                                XRING_VCODEC_VCD_SW1_DEC_E) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END,
                                                XRING_VCODEC_VCD_SW1_DEC_BUS_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                                0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(xring_vcodec_vdec_classify_fault(XRING_VCODEC_VCMD_IRQ_END,
                                                XRING_VCODEC_VCD_SW1_DEC_TIMEOUT_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                                0u) == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
    }

    /* 3. Execute Case A, Case B (clean AXIFE), and Case B (wedged AXIFEFlush timeout) on mock Media1/VDEC */
    {
        struct RecovMockCtx m;
        struct XringVcodecVdecPmOps pm_ops;
        struct XringVcodecVdecPmFsm fsm;
        struct XringVcodecVdecRecoverOps rops;
        struct XringVcodecVdecRecoverResult res;

        memset(&pm_ops, 0, sizeof(pm_ops));
        pm_ops.media1_crg_rd32 = rec_m1_rd32;
        pm_ops.media1_crg_wr32 = rec_m1_wr32;
        pm_ops.xsp_regulator = rec_xsp_reg;
        pm_ops.smmu_tbu0_ctrl = rec_tbu0;
        pm_ops.smmu_hw_cfg = rec_smmu_cfg;
        pm_ops.smmu_tcu_ctrl = rec_tcu;
        pm_ops.axife_ctrl = rec_axife;
        pm_ops.udelay_fn = rec_udelay;

        memset(&rops, 0, sizeof(rops));
        rops.vcmd_abort = rec_vcmd_abort;
        rops.vcmd_reset = rec_vcmd_reset;
        rops.vcd_rd32 = rec_vcd_rd32;
        rops.vcd_wr32 = rec_vcd_wr32;
        rops.smmu_enable_bypass = rec_smmu_bypass;
        rops.udelay_fn = rec_udelay;
        rops.abort_poll_limit = 16u;

        memset(&m, 0, sizeof(m));
        m.media1_on = true;
        assert(xring_vcodec_vdec_pm_init(&fsm, &pm_ops, &m, true) == XRING_VCODEC_PM_OK);
        assert(xring_vcodec_vdec_pm_power_on(&fsm) == XRING_VCODEC_PM_OK);
        assert(rec_axife(&m, true) == 0);
        fsm.axife_enabled = true;
        assert(m.tbu0_on && m.axife_on && m.vdec_clks_non_ao_on);

        /* 3a. Case 1: sw1=0x00010100 DEC_ERROR_INT with clean VCMD IRQ_END=1, DEC_E=0
         *     -> VCMD reset ONLY; ZERO VCMD abort, ZERO AXIFEFlush, ZERO RST0 write, ZERO TBU0 unlink! */
        uint32_t axife_flush_before = m.axife_flush_calls;
        uint32_t tbu0_unlink_before = m.tbu0_unlink_calls;
        uint32_t rst0_before = m.rst0_vdec_writes;
        m.vcd_sw1 = XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ;
        assert(xring_vcodec_vdec_recover_fault(
                   &fsm, &rops, &m, XRING_VCODEC_VCMD_IRQ_END,
                   XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                   m.vcd_sw1, &res) == 0);
        assert(res.action == XRING_VCODEC_FAULT_SOFT_VCMD_RESET);
        assert(!res.vcmd_aborted && !res.vcd_aborted && !res.axife_flushed && !res.power_cycled);
        assert(res.vcmd_reset_count == 1u);
        assert(m.vcmd_abort_calls == 0u);
        assert(m.axife_flush_calls == axife_flush_before);
        assert(m.tbu0_unlink_calls == tbu0_unlink_before);
        assert(m.rst0_vdec_writes == rst0_before);
        assert(m.axife_on && m.tbu0_on && m.vcd_sw1 == 0u);
        assert(m.rst0_w1c_while_tbu0_linked == 0u && m.dpu_bits_22_6_touched == 0u);
        assert(!m.media1_off_voted && !m.clk_before_tbu0_violation);

        /* 3b. Case 2A: Timeout (irq=0) with un-written 0xDEADBEEF RREG poison sentinel & stuck DEC_E=1
         *     where VCMD abort + VCD abort + AXIFEFlush succeed -> soft VCMD reset + AXIFEEnable,
         *     NO power cycle (must NOT falsely trigger DEC_BUS_INT from bit 13 of 0xDEADBEEF!). */
        m.vcd_sw1 = XRING_VCODEC_VCD_SW1_DEC_E;
        m.vcd_abort_polls = 0u;
        m.vcd_abort_clear_after = 3u;
        m.fail_vcmd_abort = false;
        m.fail_axife_flush = false;
        assert(xring_vcodec_vdec_recover_fault(&fsm, &rops, &m, 0u, XRING_VCODEC_RREG_POISON_SENTINEL,
                                               m.vcd_sw1, &res) == 0);
        assert(res.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(res.vcmd_aborted && res.vcmd_abort_idle);
        assert(res.vcd_aborted && res.vcd_abort_cleared);
        assert(res.axife_flushed && res.axife_flush_rc == 0);
        assert(!res.power_cycled && res.axife_enable_rc == 0 && res.vcmd_reset_count == 1u);
        assert(m.vcd_abort_polls == 3u && m.vcd_sw1 == 0u);
        assert(m.tbu0_on && m.axife_on && m.smmu_bypass_calls == 0u);
        assert(m.rst0_w1c_while_tbu0_linked == 0u && m.dpu_bits_22_6_touched == 0u);
        assert(!m.media1_off_voted && !m.clk_before_tbu0_violation);

        /* 3c. Case 2B (real DEC_BUS_INT on clean VCMD END): forces full ordered power cycle */
        m.vcd_sw1 = 0u;
        m.fail_vcmd_abort = false;
        m.fail_axife_flush = false;
        assert(xring_vcodec_vdec_recover_fault(&fsm, &rops, &m, XRING_VCODEC_VCMD_IRQ_END,
                                               XRING_VCODEC_VCD_SW1_DEC_BUS_INT | XRING_VCODEC_VCD_SW1_DEC_IRQ,
                                               0u, &res) == 0);
        assert(res.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(res.power_cycled && res.power_off_rc == 0 && res.power_on_rc == 0);
        assert(m.smmu_bypass_calls == 1u && m.udelay_100us_calls == 1u);
        assert(m.tbu0_on && m.axife_on && m.rst0_w1c_while_tbu0_linked == 0u);

        /* 3d. Case 2B (VCMD BUS_ERR): forces full ordered xring_vdec_reset power cycle (+100us GPC margin) */
        m.vcd_sw1 = XRING_VCODEC_VCD_SW1_DEC_E;
        m.vcd_abort_polls = 0u;
        m.vcd_abort_clear_after = 2u;
        m.fail_axife_flush = false;
        assert(xring_vcodec_vdec_recover_fault(&fsm, &rops, &m, XRING_VCODEC_VCMD_IRQ_BUS_ERR,
                                               XRING_VCODEC_RREG_POISON_SENTINEL, m.vcd_sw1, &res) == 0);
        assert(res.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(res.vcmd_aborted && res.vcd_aborted && res.vcd_abort_cleared && res.axife_flushed);
        assert(res.power_cycled && res.power_off_rc == 0 && res.power_on_rc == 0);
        assert(res.smmu_bypass_rc == XRING_MSMMU_OK && res.tbu0_relink_rc == 0 && res.axife_enable_rc == 0);
        assert(res.vcmd_reset_count == 1u && m.udelay_100us_calls == 2u);
        assert(m.tbu0_on && m.axife_on && m.smmu_bypass_calls == 2u);
        assert(m.rst0_w1c_while_tbu0_linked == 0u && m.dpu_bits_22_6_touched == 0u);
        assert(!m.media1_off_voted && !m.clk_before_tbu0_violation);

        /* 3e. Case 2B with wedged bus where VCMD abort, VCD abort & AXIFEFlush all time out:
         *     vdec_pm_power_off MUST still finish GPC/TBU0/SMMU/TCU/CLKGT2/XSP teardown,
         *     and subsequent vdec_pm_power_on + bypass + TBU0 relink + AXIFE enable MUST recover cleanly! */
        m.vcd_sw1 = XRING_VCODEC_VCD_SW1_DEC_E;
        m.vcd_abort_polls = 0u;
        m.vcd_abort_clear_after = 100u;
        m.fail_vcmd_abort = true;
        m.fail_axife_flush = true;
        assert(xring_vcodec_vdec_recover_fault(&fsm, &rops, &m, XRING_VCODEC_VCMD_IRQ_TIMEOUT,
                                               XRING_VCODEC_RREG_POISON_SENTINEL, m.vcd_sw1, &res) == 0);
        assert(res.action == XRING_VCODEC_FAULT_HARD_POWER_CYCLE);
        assert(res.vcmd_aborted && !res.vcmd_abort_idle);
        assert(res.vcd_aborted && !res.vcd_abort_cleared);
        assert(res.axife_flushed && res.axife_flush_rc != 0);
        assert(res.power_cycled && res.power_off_rc == 0); /* axife already marked disabled before power_off */
        assert(res.power_on_rc == 0 && res.smmu_bypass_rc == XRING_MSMMU_OK &&
               res.tbu0_relink_rc == 0 && res.axife_enable_rc == 0 && res.status == 0);
        assert(m.udelay_100us_calls == 3u && m.tbu0_on && m.axife_on && m.smmu_bypass_calls == 3u);
        assert(m.rst0_w1c_while_tbu0_linked == 0u && m.dpu_bits_22_6_touched == 0u);
        assert(!m.media1_off_voted && !m.clk_before_tbu0_violation);

        /* Clean shutdown after recovery */
        m.fail_axife_flush = false;
        assert(xring_vcodec_vdec_pm_power_off(&fsm) == XRING_VCODEC_PM_OK);
        assert(!m.vdec_subsys_on && !m.tbu0_on && !m.axife_on && m.media1_on);
    }

    printf("  [PASS] test_19_vdec_two_tier_fault_recovery_and_h264_high10_qtable\n");
}

/* ============================================================================
 * Suite 20 (v2.5): AVCC/HVCC 00 00 01 XX (256..511 B) Normalizer Clash Fix &
 *                  All-9-Clips Exact H264H8 AVCC/HVCC End-to-End Pipeline
 * ============================================================================ */

static void verify_h264_clip_via_avcc_ring(const char *tag,
                                           const uint8_t *annexb_bs,
                                           size_t annexb_len,
                                           uint32_t exp_frames,
                                           uint32_t exp_clash_nals)
{
    static struct XringH264Sps sps[XRING_H264_MAX_SPS];
    static struct XringH264Pps pps[XRING_H264_MAX_PPS];
    static struct XringH264Dpb dpb;
    static uint8_t rbsp[XRING_H264_RBSP_SCRATCH_BYTES];
    static uint8_t avcc_in[8192];
    static uint8_t norm_out[8192];
    static uint8_t qtable[4096];
    static uint32_t regs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];

    memset(sps, 0, sizeof(sps));
    memset(pps, 0, sizeof(pps));

    /* Split Annex-B clip exactly like vt_d5500_probe: SPS/PPS -> CreateDecoder extradata,
     * each VCL NAL -> 4-byte BE AVCC frame in ring -> normalize -> scan -> slice -> regs! */
    size_t pos = 0u;
    const uint8_t *vcl_ptrs[8];
    size_t vcl_lens[8];
    uint32_t vcl_cnt = 0u;
    uint8_t ed_avcc[512];
    size_t ed_len = 0u;

    while (pos + 3u < annexb_len) {
        size_t sc_len = 0u;
        if (pos + 4u <= annexb_len && !annexb_bs[pos] && !annexb_bs[pos + 1u] &&
            !annexb_bs[pos + 2u] && annexb_bs[pos + 3u] == 1u) {
            sc_len = 4u;
        } else if (!annexb_bs[pos] && !annexb_bs[pos + 1u] && annexb_bs[pos + 2u] == 1u) {
            sc_len = 3u;
        } else {
            pos++;
            continue;
        }
        size_t ns = pos + sc_len;
        size_t ne = ns + 1u;
        while (ne + 2u < annexb_len) {
            if (!annexb_bs[ne] && !annexb_bs[ne + 1u] &&
                (annexb_bs[ne + 2u] == 1u || (ne + 3u < annexb_len && !annexb_bs[ne + 2u] && annexb_bs[ne + 3u] == 1u))) {
                break;
            }
            ne++;
        }
        if (ne + 2u >= annexb_len) ne = annexb_len;
        size_t nlen = ne - ns;
        uint8_t nt = (uint8_t)(annexb_bs[ns] & 0x1Fu);
        if (nt == 7u || nt == 8u) {
            assert(ed_len + 4u + nlen <= sizeof(ed_avcc));
            ed_avcc[ed_len++] = (uint8_t)((nlen >> 24) & 0xFFu);
            ed_avcc[ed_len++] = (uint8_t)((nlen >> 16) & 0xFFu);
            ed_avcc[ed_len++] = (uint8_t)((nlen >> 8) & 0xFFu);
            ed_avcc[ed_len++] = (uint8_t)(nlen & 0xFFu);
            memcpy(ed_avcc + ed_len, annexb_bs + ns, nlen);
            ed_len += nlen;
        } else if ((nt == 5u || nt == 1u) && vcl_cnt < 8u) {
            vcl_ptrs[vcl_cnt] = annexb_bs + ns;
            vcl_lens[vcl_cnt] = nlen;
            vcl_cnt++;
        }
        pos = ne;
    }
    assert(vcl_cnt == exp_frames && ed_len > 8u);

    /* CreateDecoder extradata normalize + scan */
    size_t norm_ed_len = 0u;
    assert(xring_d5500_normalize_au_to_annexb(ed_avcc, ed_len, NULL, NULL, 0u, 4u,
                                              norm_out, sizeof(norm_out), &norm_ed_len) == 0);
    {
        struct XringH264AuScanResult ed_scan;
        (void)xring_h264_scan_annexb_au(norm_out, norm_ed_len, sps, pps, rbsp, &ed_scan);
        assert(ed_scan.sps_updated >= 1u && ed_scan.pps_updated >= 1u);
    }

    uint32_t clash_seen = 0u;
    for (uint32_t f = 0u; f < vcl_cnt; ++f) {
        size_t nl = vcl_lens[f];
        assert(4u + nl <= sizeof(avcc_in));
        avcc_in[0] = (uint8_t)((nl >> 24) & 0xFFu);
        avcc_in[1] = (uint8_t)((nl >> 16) & 0xFFu);
        avcc_in[2] = (uint8_t)((nl >> 8) & 0xFFu);
        avcc_in[3] = (uint8_t)(nl & 0xFFu);
        memcpy(avcc_in + 4u, vcl_ptrs[f], nl);
        if (avcc_in[0] == 0u && avcc_in[1] == 0u && avcc_in[2] == 1u) {
            clash_seen++;
        }

        size_t norm_len = 0u;
        assert(xring_d5500_normalize_au_to_annexb(avcc_in, 4u + nl, NULL, NULL, 0u, 4u,
                                                  norm_out, sizeof(norm_out), &norm_len) == 0);
        assert(norm_len == 4u + nl);
        assert(norm_out[0] == 0u && norm_out[1] == 0u && norm_out[2] == 0u && norm_out[3] == 1u);
        assert(memcmp(norm_out + 4u, vcl_ptrs[f], nl) == 0);

        struct XringH264AuScanResult scan;
        struct XringH264SliceHeader sh;
        assert(xring_h264_scan_annexb_au(norm_out, norm_len, sps, pps, rbsp, &scan) == 0);
        assert(scan.has_vcl_slice && scan.slice_nal_hdr == vcl_ptrs[f][0]);
        assert(xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                             norm_out + scan.slice_payload_offset,
                                             scan.slice_payload_len, sps, pps,
                                             rbsp, sizeof(rbsp), &sh) == 0);
        const struct XringH264Pps *p = &pps[sh.pps_id];
        const struct XringH264Sps *s = &sps[p->sps_id];
        if (f == 0u) {
            assert(sh.is_idr);
            xring_h264_dpb_reset(&dpb, s->max_num_ref_frames, s->max_num_ref_frames + 1u);
        } else {
            assert(!sh.is_idr && sh.slice_type == XRING_H264_SLICE_P);
        }
        uint8_t pidx = xring_h264_dpb_pick_free_pool_idx(&dpb);
        int32_t poc = xring_h264_compute_poc(&dpb, s, &sh);
        assert(xring_vdec_h264_build_qtable(&dpb, s, p, poc, qtable, sizeof(qtable)) == 0);

        struct XringVdecH264FrameBuffers fb;
        memset(&fb, 0, sizeof(fb));
        fb.stream_pa = 0x104002000ULL;
        fb.stream_len = (uint32_t)scan.vcl_stream_len;
        fb.stream_buf_len = 65536u;
        fb.qtable_pa = 0x104003000ULL;
        fb.vert_mv_pa = 0x104004000ULL;
        fb.aux_edge_pa = 0x104005000ULL;
        fb.vert_filt_pa = 0x104006000ULL;
        for (uint32_t k = 0u; k < XRING_H264_MAX_DPB_POOL; ++k) {
            fb.pool_y_pa[k] = 0x105000000ULL + (uint64_t)k * 0x400000ULL;
            fb.pool_uv_pa[k] = 0x105200000ULL + (uint64_t)k * 0x400000ULL;
            fb.pool_dmv_pa[k] = 0x105300000ULL + (uint64_t)k * 0x400000ULL;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[pidx];
        fb.cur_dpb_uv_pa = fb.pool_uv_pa[pidx];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[pidx];
        fb.ppu_y_pa = 0x108000000ULL;
        fb.ppu_uv_pa = 0x108200000ULL;
        fb.ppu_y_stride = s->coded_width;
        fb.ppu_uv_stride = s->coded_width;
        fb.status_pa = 0x104001000ULL;
        uint32_t cbytes = 0u;
        assert(xring_vdec_h264_build_regs(s, p, &sh, &dpb, &fb, 1u, regs) == 0);
        assert(xring_vdec_hevc_build_vcmd(regs, fb.status_pa, vcmd, sizeof(vcmd), &cbytes) == 0);
        assert(cbytes == XRING_HEVC_VCMD_EXPECTED_BYTES);
        xring_h264_dpb_mark_after_decode(&dpb, s, &sh, pidx, poc);
    }
    assert(clash_seen == exp_clash_nals);
    (void)tag;
}

static void verify_hevc_clip_via_hvcc_ring(const char *tag,
                                           const uint8_t *annexb_bs,
                                           size_t annexb_len,
                                           uint32_t exp_frames,
                                           uint32_t exp_clash_nals)
{
    static struct XringHevcVps vps[XRING_HEVC_MAX_VPS];
    static struct XringHevcSps sps[XRING_HEVC_MAX_SPS];
    static struct XringHevcPps pps[XRING_HEVC_MAX_PPS];
    static struct XringHevcDpb dpb;
    static struct XringHevcScanScratch scratch;
    static uint8_t hvcc_in[8192];
    static uint8_t norm_out[8192];
    static uint16_t tile_info[128];
    static uint8_t scale_dma[XRING_HEVC_SCALING_LIST_DMA_BYTES];
    static uint32_t regs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];

    memset(vps, 0, sizeof(vps));
    memset(sps, 0, sizeof(sps));
    memset(pps, 0, sizeof(pps));

    size_t pos = 0u;
    const uint8_t *vcl_ptrs[8];
    size_t vcl_lens[8];
    uint32_t vcl_cnt = 0u;
    uint8_t ed_hvcc[512];
    size_t ed_len = 0u;

    while (pos + 3u < annexb_len) {
        size_t sc_len = 0u;
        if (pos + 4u <= annexb_len && !annexb_bs[pos] && !annexb_bs[pos + 1u] &&
            !annexb_bs[pos + 2u] && annexb_bs[pos + 3u] == 1u) {
            sc_len = 4u;
        } else if (!annexb_bs[pos] && !annexb_bs[pos + 1u] && annexb_bs[pos + 2u] == 1u) {
            sc_len = 3u;
        } else {
            pos++;
            continue;
        }
        size_t ns = pos + sc_len;
        size_t ne = ns + 1u;
        while (ne + 2u < annexb_len) {
            if (!annexb_bs[ne] && !annexb_bs[ne + 1u] &&
                (annexb_bs[ne + 2u] == 1u || (ne + 3u < annexb_len && !annexb_bs[ne + 2u] && annexb_bs[ne + 3u] == 1u))) {
                break;
            }
            ne++;
        }
        if (ne + 2u >= annexb_len) ne = annexb_len;
        size_t nlen = ne - ns;
        uint8_t nt = (uint8_t)((annexb_bs[ns] >> 1) & 0x3Fu);
        if (nt == 32u || nt == 33u || nt == 34u) {
            assert(ed_len + 4u + nlen <= sizeof(ed_hvcc));
            ed_hvcc[ed_len++] = (uint8_t)((nlen >> 24) & 0xFFu);
            ed_hvcc[ed_len++] = (uint8_t)((nlen >> 16) & 0xFFu);
            ed_hvcc[ed_len++] = (uint8_t)((nlen >> 8) & 0xFFu);
            ed_hvcc[ed_len++] = (uint8_t)(nlen & 0xFFu);
            memcpy(ed_hvcc + ed_len, annexb_bs + ns, nlen);
            ed_len += nlen;
        } else if (nt < 32u && vcl_cnt < 8u) {
            vcl_ptrs[vcl_cnt] = annexb_bs + ns;
            vcl_lens[vcl_cnt] = nlen;
            vcl_cnt++;
        }
        pos = ne;
    }
    assert(vcl_cnt == exp_frames && ed_len > 16u);

    size_t norm_ed_len = 0u;
    assert(xring_d5500_normalize_au_to_annexb(ed_hvcc, ed_len, NULL, NULL, 0u, 4u,
                                              norm_out, sizeof(norm_out), &norm_ed_len) == 0);
    {
        struct XringHevcAuScanResult ed_scan;
        (void)xring_hevc_scan_annexb_au(norm_out, norm_ed_len, vps, sps, pps, &scratch, &ed_scan);
        assert(ed_scan.vps_updated >= 1u && ed_scan.sps_updated >= 1u && ed_scan.pps_updated >= 1u);
    }

    uint32_t clash_seen = 0u;
    for (uint32_t f = 0u; f < vcl_cnt; ++f) {
        size_t nl = vcl_lens[f];
        assert(4u + nl <= sizeof(hvcc_in));
        hvcc_in[0] = (uint8_t)((nl >> 24) & 0xFFu);
        hvcc_in[1] = (uint8_t)((nl >> 16) & 0xFFu);
        hvcc_in[2] = (uint8_t)((nl >> 8) & 0xFFu);
        hvcc_in[3] = (uint8_t)(nl & 0xFFu);
        memcpy(hvcc_in + 4u, vcl_ptrs[f], nl);
        if (hvcc_in[0] == 0u && hvcc_in[1] == 0u && hvcc_in[2] == 1u) {
            clash_seen++;
        }

        size_t norm_len = 0u;
        assert(xring_d5500_normalize_au_to_annexb(hvcc_in, 4u + nl, NULL, NULL, 0u, 4u,
                                                  norm_out, sizeof(norm_out), &norm_len) == 0);
        assert(norm_len == 4u + nl);
        assert(norm_out[0] == 0u && norm_out[1] == 0u && norm_out[2] == 0u && norm_out[3] == 1u);
        assert(memcmp(norm_out + 4u, vcl_ptrs[f], nl) == 0);

        struct XringHevcAuScanResult scan;
        struct XringHevcSliceHeader sh;
        assert(xring_hevc_scan_annexb_au(norm_out, norm_len, vps, sps, pps, &scratch, &scan) == 0);
        assert(scan.has_vcl && scan.slice_nal_hdr0 == vcl_ptrs[f][0] && scan.slice_nal_hdr1 == vcl_ptrs[f][1]);
        assert(xring_hevc_parse_slice_header(scan.slice_nal_hdr0, scan.slice_nal_hdr1,
                                             norm_out + scan.slice_payload_offset,
                                             scan.slice_payload_len, sps, pps,
                                             scratch.rbsp, sizeof(scratch.rbsp), &sh) == 0);
        const struct XringHevcPps *p = &pps[sh.pps_id];
        const struct XringHevcSps *s = &sps[p->sps_id];
        if (f == 0u) {
            assert(sh.is_idr);
            xring_hevc_dpb_reset(&dpb, 6u);
        } else {
            assert(!sh.is_idr && sh.slice_type == XRING_HEVC_SLICE_P && sh.hw_skip_bits > 0u);
        }
        int32_t poc = xring_hevc_compute_poc(&dpb, s, &sh);
        xring_hevc_dpb_prepare_refs(&dpb, s, &sh, poc);
        uint8_t pidx = xring_hevc_dpb_pick_free_pool_idx(&dpb);
        assert(xring_vdec_hevc_build_tile_info(s, p, tile_info, sizeof(tile_info)) == 0);
        xring_hevc_pack_scaling_list_dma(p->pps_scaling_list_data_present ? &p->scaling : &s->scaling,
                                         scale_dma, sizeof(scale_dma));

        struct XringVdecHevcFrameBuffers fb;
        memset(&fb, 0, sizeof(fb));
        fb.stream_pa = 0x104002000ULL;
        fb.stream_len = (uint32_t)scan.vcl_stream_len;
        fb.stream_buf_len = 65536u;
        fb.tile_info_pa = 0x104003000ULL;
        fb.scale_list_pa = 0x104004000ULL;
        fb.vert_filt_pa = 0x104010000ULL;
        fb.sao_filt_pa = 0x104050000ULL;
        fb.bsd_ctrl_pa = 0x104080000ULL;
        fb.vert_mv_pa = 0x104090000ULL;
        fb.aux_edge_pa = 0x1040A0000ULL;
        for (uint32_t k = 0u; k < XRING_HEVC_MAX_DPB_POOL; ++k) {
            fb.pool_y_pa[k] = 0x105000000ULL + (uint64_t)k * 0x400000ULL;
            fb.pool_uv_pa[k] = 0x105200000ULL + (uint64_t)k * 0x400000ULL;
            fb.pool_dmv_pa[k] = 0x105300000ULL + (uint64_t)k * 0x400000ULL;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[pidx];
        fb.cur_dpb_uv_pa = fb.pool_uv_pa[pidx];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[pidx];
        fb.ppu_y_pa = 0x10A000000ULL;
        fb.ppu_uv_pa = 0x10A200000ULL;
        fb.ppu_out_mode = (s->bit_depth_luma > 8u) ? XRING_HEVC_PPU0_OUT_P010_10BIT : XRING_HEVC_PPU0_OUT_NV12_8BIT;
        fb.status_pa = 0x104001000ULL;
        uint32_t cbytes = 0u;
        assert(xring_vdec_hevc_build_regs(s, p, &sh, &dpb, &fb, 1u, regs) == 0);
        assert(xring_vdec_hevc_build_vcmd(regs, fb.status_pa, vcmd, sizeof(vcmd), &cbytes) == 0);
        assert(cbytes == XRING_HEVC_VCMD_EXPECTED_BYTES);
        xring_hevc_dpb_insert_current(&dpb, pidx, poc);
    }
    assert(clash_seen == exp_clash_nals);
    (void)tag;
}

static void test_20_avcc_hvcc_000001xx_clash_and_all9_clips_e2e(void)
{
    /* 1. Feed ALL 9 vt_d5500_probe clips via exact 4-byte BE AVCC/HVCC ring framing,
     *    proving ALL 7 previously-clashing 256..511B NALs (00 00 01 XX) now decode cleanly! */
    verify_h264_clip_via_avcc_ring("baseline_64x64_ipp",
                                   kXringTv_baseline_64x64_ipp_annexb, XRING_TV_BASELINE_64X64_IPP_LEN, 3u, 0u);
    verify_h264_clip_via_avcc_ring("main_128x96_cabac_ipp",
                                   kXringTv_main_128x96_cabac_ipp_annexb, XRING_TV_MAIN_128X96_CABAC_IPP_LEN, 3u, 2u);
    verify_h264_clip_via_avcc_ring("high_128x96_8x8_ipp",
                                   kXringTv_high_128x96_8x8_ipp_annexb, XRING_TV_HIGH_128X96_8X8_IPP_LEN, 3u, 2u);
    verify_h264_clip_via_avcc_ring("high_192x108_crop_ipp",
                                   kXringTv_high_192x108_crop_ipp_annexb, XRING_TV_HIGH_192X108_CROP_IPP_LEN, 3u, 2u);
    verify_hevc_clip_via_hvcc_ring("hevc8_64x64_idr",
                                   kXringHevc8IdrAnnexB, XRING_HEVC8_IDR_ANNEXB_LEN, 1u, 0u);
    verify_hevc_clip_via_hvcc_ring("hevc10_64x64_idr",
                                   kXringHevc10IdrAnnexB, XRING_HEVC10_IDR_ANNEXB_LEN, 1u, 0u);
    verify_hevc_clip_via_hvcc_ring("hevc_main_128x96_ipp",
                                   kXringHtv_hevc_main_128x96_ipp_annexb, XRING_HTV_HEVC_MAIN_128X96_IPP_LEN, 3u, 0u);
    verify_hevc_clip_via_hvcc_ring("hevc_main10_128x96_ipp",
                                   kXringHtv_hevc_main10_128x96_ipp_annexb, XRING_HTV_HEVC_MAIN10_128X96_IPP_LEN, 3u, 0u);
    verify_hevc_clip_via_hvcc_ring("hevc_main_192x108_crop_ipp",
                                   kXringHtv_hevc_main_192x108_crop_ipp_annexb, XRING_HTV_HEVC_MAIN_192X108_CROP_IPP_LEN, 3u, 1u);

    /* 2. Exhaustive boundary lengths {2, 3, 254, 255, 256, 257, 304, 314, 337, 344, 349, 398, 483, 511, 512, 65536}
     *    for BOTH H.264 (0x41) and HEVC (0x02 0x01) + avcc_len_bytes = 0 (default 4) & 4 + 1B EOSEQ/EOSTREAM */
    static uint8_t in_buf[65552];
    static uint8_t out_buf[65552];
    static const uint32_t kLens[16] = {
        2u, 3u, 254u, 255u, 256u, 257u, 304u, 314u, 337u, 344u, 349u, 398u, 483u, 511u, 512u, 65536u
    };
    for (uint32_t idx = 0u; idx < 16u; ++idx) {
        uint32_t nlen = kLens[idx];
        for (uint32_t is_hevc = 0u; is_hevc < 2u; ++is_hevc) {
            size_t olen = 0u;
            uint8_t hdr0 = is_hevc ? 0x02u : 0x41u;
            uint8_t hdr1 = is_hevc ? 0x01u : 0x9Au;
            in_buf[0] = (uint8_t)((nlen >> 24) & 0xFFu);
            in_buf[1] = (uint8_t)((nlen >> 16) & 0xFFu);
            in_buf[2] = (uint8_t)((nlen >> 8) & 0xFFu);
            in_buf[3] = (uint8_t)(nlen & 0xFFu);
            in_buf[4] = hdr0;
            in_buf[5] = hdr1;
            for (uint32_t k = 2u; k < nlen; ++k) in_buf[4u + k] = (uint8_t)((k * 13u + 7u) & 0xFFu);
            uint8_t lb_arg = (idx & 1u) ? 0u : 4u; /* test both explicit 4 and default 0 */
            assert(xring_d5500_normalize_au_to_annexb(in_buf, 4u + nlen, NULL, NULL, 0u, lb_arg,
                                                      out_buf, sizeof(out_buf), &olen) == 0);
            assert(olen == 4u + nlen);
            assert(out_buf[0] == 0u && out_buf[1] == 0u && out_buf[2] == 0u && out_buf[3] == 1u);
            assert(out_buf[4] == hdr0 && out_buf[5] == hdr1 && memcmp(out_buf + 4u, in_buf + 4u, nlen) == 0);
        }
    }
    /* 1-byte H.264 EOSEQ (0x0A) & EOSTREAM (0x0B) + 1-byte avcc_len_bytes */
    {
        size_t olen = 0u;
        static const uint8_t eoseq[5] = { 0u, 0u, 0u, 1u, 0x0Au };
        static const uint8_t eostrm[5] = { 0u, 0u, 0u, 1u, 0x0Bu };
        static const uint8_t stub5[5] = { 0u, 0u, 0u, 1u, 0x65u };
        static const uint8_t avcc1[4] = { 3u, 0x65u, 0x88u, 0x84u };
        assert(xring_d5500_normalize_au_to_annexb(eoseq, 5u, NULL, NULL, 0u, 4u, out_buf, sizeof(out_buf), &olen) == 0 && olen == 5u && out_buf[4] == 0x0Au);
        assert(xring_d5500_normalize_au_to_annexb(eostrm, 5u, NULL, NULL, 0u, 4u, out_buf, sizeof(out_buf), &olen) == 0 && olen == 5u && out_buf[4] == 0x0Bu);
        /* 5-byte Annex-B stub 00 00 00 01 65 falls through nlen==1 guard to Annex-B and stays intact */
        assert(xring_d5500_normalize_au_to_annexb(stub5, 5u, NULL, NULL, 0u, 4u, out_buf, sizeof(out_buf), &olen) == 0 && olen == 5u && memcmp(out_buf, stub5, 5u) == 0);
        assert(xring_d5500_normalize_au_to_annexb(avcc1, 4u, NULL, NULL, 0u, 1u, out_buf, sizeof(out_buf), &olen) == 0 && olen == 7u && out_buf[3] == 1u && out_buf[4] == 0x65u);
    }

    /* 3. Multi-NAL AVCC AU where BOTH NALs fall in [256..511] (300 B SEI + 349 B P-slice) */
    {
        size_t p = 0u, olen = 0u;
        const uint32_t l0 = 300u, l1 = 349u;
        in_buf[p++] = 0u; in_buf[p++] = 0u; in_buf[p++] = 1u; in_buf[p++] = 0x2Cu;
        in_buf[p++] = 0x06u; /* SEI */
        for (uint32_t k = 1u; k < l0; ++k) in_buf[p++] = 0x22u;
        in_buf[p++] = 0u; in_buf[p++] = 0u; in_buf[p++] = 1u; in_buf[p++] = 0x5Du;
        in_buf[p++] = 0x41u; /* P-slice */
        for (uint32_t k = 1u; k < l1; ++k) in_buf[p++] = 0x33u;
        assert(xring_d5500_normalize_au_to_annexb(in_buf, p, NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == p);
        assert(out_buf[3] == 1u && out_buf[4] == 0x06u);
        assert(out_buf[4u + l0 + 3u] == 1u && out_buf[4u + l0 + 4u] == 0x41u);
    }

    /* 4. Path A (nal_count > 0) with 4-byte AVCC-prefixed 00 00 01 5D entry strips length cleanly */
    {
        size_t olen = 0u;
        in_buf[0] = 0u; in_buf[1] = 0u; in_buf[2] = 1u; in_buf[3] = 0x5Du;
        in_buf[4] = 0x41u;
        for (uint32_t k = 1u; k < 349u; ++k) in_buf[4u + k] = 0x55u;
        uint32_t noffs[1] = { 0u };
        uint32_t nsizes[1] = { 353u };
        assert(xring_d5500_normalize_au_to_annexb(in_buf, 353u, noffs, nsizes, 1u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == 353u && out_buf[0] == 0u && out_buf[1] == 0u &&
               out_buf[2] == 0u && out_buf[3] == 1u && out_buf[4] == 0x41u);
    }

    /* 5. Adversarial 3-byte Annex-B clash-length AUs:
     *    - 325 B: 00 00 01 41 9A ... (exact 4 + 0x0141, src[4]=0x9A bit7=1)
     *    - 361 B: 00 00 01 65 88 ... (exact 4 + 0x0165, src[4]=0x88 bit7=1)
     *    MUST reject AVCC and preserve 3-byte Annex-B byte-for-byte! */
    {
        size_t olen = 0u;
        in_buf[0] = 0u; in_buf[1] = 0u; in_buf[2] = 1u; in_buf[3] = 0x41u; in_buf[4] = 0x9Au;
        for (uint32_t k = 5u; k < 325u; ++k) in_buf[k] = (uint8_t)(k & 0xFFu);
        assert(xring_d5500_normalize_au_to_annexb(in_buf, 325u, NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == 325u && memcmp(out_buf, in_buf, 325u) == 0);

        in_buf[0] = 0u; in_buf[1] = 0u; in_buf[2] = 1u; in_buf[3] = 0x65u; in_buf[4] = 0x88u;
        for (uint32_t k = 5u; k < 361u; ++k) in_buf[k] = (uint8_t)(k & 0xFFu);
        assert(xring_d5500_normalize_au_to_annexb(in_buf, 361u, NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == 361u && memcmp(out_buf, in_buf, 361u) == 0);
    }

    /* 6. Genuine 4-byte Annex-B, leading zero-padded Annex-B, 2-byte AVCC, & malformed/overflow errors */
    {
        size_t olen = 0u;
        static const uint8_t ab4[] = { 0u, 0u, 0u, 1u, 0x65u, 0x88u, 0x84u, 0x21u, 0xA0u };
        assert(xring_d5500_normalize_au_to_annexb(ab4, sizeof(ab4), NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == sizeof(ab4) && memcmp(out_buf, ab4, sizeof(ab4)) == 0);

        static const uint8_t ab_pad[] = { 0u, 0u, 0u, 0u, 0u, 0u, 1u, 0x65u, 0x88u, 0x11u };
        assert(xring_d5500_normalize_au_to_annexb(ab_pad, sizeof(ab_pad), NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == sizeof(ab_pad) && memcmp(out_buf, ab_pad, sizeof(ab_pad)) == 0);

        static const uint8_t avcc2[] = { 0u, 3u, 0x65u, 0x88u, 0x84u };
        assert(xring_d5500_normalize_au_to_annexb(avcc2, sizeof(avcc2), NULL, NULL, 0u, 2u,
                                                  out_buf, sizeof(out_buf), &olen) == 0);
        assert(olen == 7u && out_buf[3] == 1u && out_buf[4] == 0x65u && out_buf[6] == 0x84u);

        /* Malformed AVCC (truncated, zero-length, forbidden_zero_bit=1) -> -7; dst_cap overflow -> -4 */
        static const uint8_t trunc_avcc[] = { 0u, 0u, 0u, 0x32u, 0x41u, 0x00u };
        static const uint8_t zero_avcc[] = { 0u, 0u, 0u, 0u };
        static const uint8_t fzb1_avcc[] = { 0u, 0u, 0u, 2u, 0x81u, 0x00u };
        assert(xring_d5500_normalize_au_to_annexb(trunc_avcc, sizeof(trunc_avcc), NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == -7);
        assert(xring_d5500_normalize_au_to_annexb(zero_avcc, sizeof(zero_avcc), NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == -7);
        assert(xring_d5500_normalize_au_to_annexb(fzb1_avcc, sizeof(fzb1_avcc), NULL, NULL, 0u, 4u,
                                                  out_buf, sizeof(out_buf), &olen) == -7);
        assert(xring_d5500_normalize_au_to_annexb(avcc2, sizeof(avcc2), NULL, NULL, 0u, 2u,
                                                  out_buf, 5u, &olen) == -4);
    }

    /* 7. H.264 Portrait 1080x1920 (68x120 MBs) & 4K 3840x2160 (240x135 MBs) SPS acceptance,
     *    plus >4K (241 MBs) clean rejection (-13) */
    {
        struct SpsBitWriter {
            uint8_t buf[64];
            size_t  bitpos;
        };
        /* Helper lambda-style inline encoder via local macro */
        #define BW_PUT1(bw, b) do { \
            if ((b) & 1u) (bw).buf[(bw).bitpos >> 3] |= (uint8_t)(1u << (7u - ((bw).bitpos & 7u))); \
            (bw).bitpos++; \
        } while (0)
        #define BW_PUTN(bw, v, n) do { \
            for (int _k = (int)(n) - 1; _k >= 0; --_k) BW_PUT1((bw), ((v) >> _k) & 1u); \
        } while (0)
        #define BW_PUTUE(bw, val) do { \
            uint32_t _c = (uint32_t)(val) + 1u; \
            uint32_t _bits = 0u; \
            for (uint32_t _t = _c; _t > 1u; _t >>= 1) _bits++; \
            for (uint32_t _z = 0u; _z < _bits; ++_z) BW_PUT1((bw), 0u); \
            BW_PUTN((bw), _c, _bits + 1u); \
        } while (0)

        struct { uint32_t w_mbs; uint32_t h_mbs; uint32_t crop_r; uint32_t crop_b; int exp_rc; uint16_t exp_dw; uint16_t exp_dh; } cases[3] = {
            {  68u, 120u, 4u, 0u,   0, 1080u, 1920u }, /* Portrait 1080x1920 (coded 1088x1920) */
            { 240u, 135u, 0u, 0u,   0, 3840u, 2160u }, /* 4K 3840x2160 */
            { 241u, 135u, 0u, 0u, -13,    0u,    0u }, /* >4K rejected cleanly */
        };
        for (uint32_t ci = 0u; ci < 3u; ++ci) {
            struct SpsBitWriter bw;
            memset(&bw, 0, sizeof(bw));
            BW_PUTN(bw, 66u, 8u);   /* profile_idc = Baseline (66) */
            BW_PUTN(bw, 0xC0u, 8u); /* constraint flags */
            BW_PUTN(bw, 51u, 8u);   /* level_idc = 5.1 */
            BW_PUTUE(bw, 0u);       /* sps_id */
            BW_PUTUE(bw, 0u);       /* log2_max_frame_num_minus4 */
            BW_PUTUE(bw, 2u);       /* pic_order_cnt_type = 2 */
            BW_PUTUE(bw, 2u);       /* max_num_ref_frames */
            BW_PUT1(bw, 0u);        /* gaps_in_frame_num_value_allowed_flag */
            BW_PUTUE(bw, cases[ci].w_mbs - 1u);
            BW_PUTUE(bw, cases[ci].h_mbs - 1u);
            BW_PUT1(bw, 1u);        /* frame_mbs_only_flag = 1 */
            BW_PUT1(bw, 1u);        /* direct_8x8_inference_flag = 1 */
            if (cases[ci].crop_r || cases[ci].crop_b) {
                BW_PUT1(bw, 1u);    /* frame_cropping_flag */
                BW_PUTUE(bw, 0u);
                BW_PUTUE(bw, cases[ci].crop_r);
                BW_PUTUE(bw, 0u);
                BW_PUTUE(bw, cases[ci].crop_b);
            } else {
                BW_PUT1(bw, 0u);
            }
            BW_PUT1(bw, 0u);        /* vui_parameters_present_flag */
            BW_PUT1(bw, 1u);        /* rbsp_stop_one_bit */

            uint8_t rbsp_tmp[XRING_H264_RBSP_SCRATCH_BYTES];
            struct XringH264Sps sps_out;
            size_t nbytes = (bw.bitpos + 7u) >> 3;
            int prc = xring_h264_parse_sps(bw.buf, nbytes, rbsp_tmp, sizeof(rbsp_tmp), &sps_out);
            assert(prc == cases[ci].exp_rc);
            if (prc == 0) {
                assert(sps_out.valid && sps_out.coded_width == cases[ci].w_mbs * 16u &&
                       sps_out.coded_height == cases[ci].h_mbs * 16u &&
                       sps_out.display_width == cases[ci].exp_dw &&
                       sps_out.display_height == cases[ci].exp_dh);
            }
        }
        #undef BW_PUTUE
        #undef BW_PUTN
        #undef BW_PUT1
    }
    assert(XRING_H264_MAX_CODED_W == 3840u && XRING_H264_MAX_CODED_H == 2176u);

    printf("  [PASS] test_20_avcc_hvcc_000001xx_clash_and_all9_clips_e2e\n");
}

/* ============================================================================
 * Suite 21 (v2.6 / wave3.0): H.264 & HEVC Full B-Pyramid + StFoll Fix +
 *                            L1 Swap + Explicit Bipred + Boot-Default Policy
 * ============================================================================ */

struct T21NalSpan {
    const uint8_t *ptr;
    size_t         len;
    uint8_t        nal_type;
};

static size_t t21_split_annexb(const uint8_t *buf, size_t len, bool is_hevc,
                               struct T21NalSpan *out, size_t max_out)
{
    size_t count = 0u, i = 0u;
    while (i + 3u < len && count < max_out) {
        size_t sc = 0u;
        if (buf[i] == 0u && buf[i + 1u] == 0u && buf[i + 2u] == 1u) {
            sc = 3u;
        } else if (i + 4u <= len && buf[i] == 0u && buf[i + 1u] == 0u &&
                   buf[i + 2u] == 0u && buf[i + 3u] == 1u) {
            sc = 4u;
        } else {
            ++i;
            continue;
        }
        size_t start = i + sc;
        size_t j = start;
        while (j + 2u < len) {
            if (buf[j] == 0u && buf[j + 1u] == 0u &&
                (buf[j + 2u] == 1u ||
                 (j + 3u < len && buf[j + 2u] == 0u && buf[j + 3u] == 1u))) {
                break;
            }
            ++j;
        }
        if (j + 2u >= len) j = len;
        if (j > start) {
            out[count].ptr = buf + start;
            out[count].len = j - start;
            out[count].nal_type = is_hevc
                                      ? (uint8_t)((buf[start] >> 1) & 0x3Fu)
                                      : (uint8_t)(buf[start] & 0x1Fu);
            count++;
        }
        i = j;
    }
    return count;
}

static size_t t21_build_avcc_au(const struct T21NalSpan *nals, size_t count,
                                uint8_t *dst, size_t cap)
{
    size_t pos = 0u;
    for (size_t i = 0u; i < count; ++i) {
        assert(pos + 4u + nals[i].len <= cap);
        uint32_t L = (uint32_t)nals[i].len;
        dst[pos + 0u] = (uint8_t)((L >> 24) & 0xFFu);
        dst[pos + 1u] = (uint8_t)((L >> 16) & 0xFFu);
        dst[pos + 2u] = (uint8_t)((L >> 8) & 0xFFu);
        dst[pos + 3u] = (uint8_t)(L & 0xFFu);
        memcpy(dst + pos + 4u, nals[i].ptr, nals[i].len);
        pos += 4u + nals[i].len;
    }
    return pos;
}

static void t21_verify_h264_bpyramid(const uint8_t *annexb, size_t annexb_len,
                                     uint32_t exp_w, uint32_t exp_h,
                                     uint32_t nframes,
                                     const uint32_t *disp_idx,
                                     const int32_t *norm_dts,
                                     bool expect_high_8x8)
{
    static struct XringH264Sps sps_tbl[XRING_H264_MAX_SPS];
    static struct XringH264Pps pps_tbl[XRING_H264_MAX_PPS];
    static struct XringH264Dpb dpb;
    static uint8_t rbsp[4096];
    static uint8_t avcc_buf[16384];
    static uint8_t norm_buf[16384];
    static uint8_t qtable[XRING_H264_QTABLE_TOTAL_BYTES];
    static uint32_t swregs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];

    struct T21NalSpan nals[64], ps_nals[8], vcl_nals[16];
    size_t ncnt = t21_split_annexb(annexb, annexb_len, false, nals, 64u);
    size_t ps_cnt = 0u, vcl_cnt = 0u;
    for (size_t i = 0u; i < ncnt; ++i) {
        if ((nals[i].nal_type == 7u || nals[i].nal_type == 8u) && ps_cnt < 8u) {
            ps_nals[ps_cnt++] = nals[i];
        } else if ((nals[i].nal_type == 1u || nals[i].nal_type == 5u) && vcl_cnt < 16u) {
            vcl_nals[vcl_cnt++] = nals[i];
        }
    }
    assert(ps_cnt >= 2u && vcl_cnt == nframes);

    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    size_t ps_avcc_len = t21_build_avcc_au(ps_nals, ps_cnt, avcc_buf, sizeof(avcc_buf));
    size_t ps_norm_len = 0u;
    assert(xring_d5500_normalize_au_to_annexb(avcc_buf, ps_avcc_len, NULL, NULL, 0u, 4u,
                                              norm_buf, sizeof(norm_buf), &ps_norm_len) == 0);
    struct XringH264AuScanResult ps_scan;
    (void)xring_h264_scan_annexb_au(norm_buf, ps_norm_len, sps_tbl, pps_tbl, rbsp, &ps_scan);
    assert(ps_scan.sps_updated >= 1u && ps_scan.pps_updated >= 1u);

    uint32_t b_seen = 0u, b_ref_seen = 0u, b_nonref_seen = 0u, b_diff_l0_l1 = 0u;
    bool dpb_inited = false;
    for (uint32_t f = 0u; f < nframes; ++f) {
        size_t au_avcc_len = t21_build_avcc_au(&vcl_nals[f], 1u, avcc_buf, sizeof(avcc_buf));
        size_t au_norm_len = 0u;
        assert(xring_d5500_normalize_au_to_annexb(avcc_buf, au_avcc_len, NULL, NULL, 0u, 4u,
                                                  norm_buf, sizeof(norm_buf), &au_norm_len) == 0);
        struct XringH264AuScanResult scan;
        assert(xring_h264_scan_annexb_au(norm_buf, au_norm_len, sps_tbl, pps_tbl, rbsp, &scan) == 0);

        struct XringH264SliceHeader sh;
        assert(xring_h264_parse_slice_header(scan.slice_nal_hdr,
                                             norm_buf + scan.slice_payload_offset,
                                             scan.slice_payload_len,
                                             sps_tbl, pps_tbl, rbsp, sizeof(rbsp), &sh) == 0);
        assert(sh.valid);
        const struct XringH264Pps *pps = &pps_tbl[sh.pps_id];
        const struct XringH264Sps *sps = &sps_tbl[pps->sps_id];
        if (!dpb_inited) {
            uint32_t want = (uint32_t)sps->max_num_ref_frames + 1u;
            if (want < 2u) want = 2u;
            xring_h264_dpb_reset(&dpb, sps->max_num_ref_frames, want);
            dpb_inited = true;
            assert(sps->display_width == exp_w && sps->display_height == exp_h);
            if (expect_high_8x8) {
                assert(pps->transform_8x8_mode_flag == 1u && pps->weighted_bipred_idc == 2u);
            }
        }

        uint8_t cur_pool = xring_h264_dpb_pick_free_pool_idx(&dpb);
        int32_t cur_poc = xring_h264_compute_poc(&dpb, sps, &sh);
        assert(dpb.last_poc == cur_poc);
        assert(cur_poc == (int32_t)(disp_idx[f] * 2u));
        assert(norm_dts[f] <= (int32_t)disp_idx[f]);

        assert(xring_vdec_h264_build_qtable(&dpb, sps, pps, cur_poc, qtable, sizeof(qtable)) == 0);
        const uint32_t *qw = (const uint32_t *)qtable;
        uint32_t poc_w = XRING_H264_QTABLE_POC_OFFSET / 4u;
        assert((int32_t)qw[poc_w + 32u] == cur_poc && qw[poc_w + 33u] == 0u);

        struct XringVdecH264FrameBuffers fb;
        memset(&fb, 0, sizeof(fb));
        fb.stream_pa = 0x10000000ULL;
        fb.stream_len = (uint32_t)scan.vcl_stream_len;
        fb.stream_buf_len = (uint32_t)((scan.vcl_stream_len + 0xFFFu) & ~0xFFFu);
        fb.qtable_pa = 0x10100000ULL; fb.vert_mv_pa = 0x10200000ULL;
        fb.aux_edge_pa = 0x10300000ULL; fb.vert_filt_pa = 0x10400000ULL;
        for (uint32_t k = 0u; k < dpb.pool_size; ++k) {
            fb.pool_y_pa[k] = 0x20000000ULL + (uint64_t)k * 0x100000ULL;
            fb.pool_uv_pa[k] = fb.pool_y_pa[k] + 0x40000ULL;
            fb.pool_dmv_pa[k] = fb.pool_y_pa[k] + 0x80000ULL;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[cur_pool];
        fb.cur_dpb_uv_pa = fb.pool_uv_pa[cur_pool];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[cur_pool];
        fb.ppu_y_pa = 0x30000000ULL; fb.ppu_uv_pa = 0x30040000ULL;
        fb.ppu_y_stride = sps->coded_width; fb.ppu_uv_stride = sps->coded_width;
        fb.status_pa = 0x10500000ULL;

        assert(xring_vdec_h264_build_regs(sps, pps, &sh, &dpb, &fb, 1u, swregs) == 0);
        uint32_t cmd_bytes = 0u;
        assert(xring_vdec_hevc_build_vcmd(swregs, fb.status_pa, vcmd, sizeof(vcmd), &cmd_bytes) == 0);
        assert(cmd_bytes == XRING_HEVC_VCMD_EXPECTED_BYTES);

        for (uint32_t r = 0u; r < 5u; ++r) assert(swregs[14u + r] == swregs[42u + r]);
        assert((swregs[19] & 0x3FFu) == (swregs[47] & 0x3FFu));

        uint32_t write_mvs = (swregs[3] >> 12) & 1u;
        if (sh.nal_ref_idc == 0u) {
            assert(write_mvs == 0u && sh.refpic_mk_len == 0u);
        } else {
            assert(write_mvs == 1u && sh.refpic_mk_len > 0u);
        }

        if (sh.slice_type == XRING_H264_SLICE_B) {
            b_seen++;
            if (sh.nal_ref_idc > 0u) b_ref_seen++; else b_nonref_seen++;
            uint32_t l0_0 = swregs[14] & 0x1Fu;
            uint32_t l1_0 = (swregs[14] >> 5) & 0x1Fu;
            assert(dpb.refs[l0_0].in_use && dpb.refs[l1_0].in_use);
            assert(dpb.refs[l0_0].poc < cur_poc && dpb.refs[l1_0].poc > cur_poc);
            if (l0_0 != l1_0) b_diff_l0_l1++;
        }

        uint32_t refs_before = 0u, refs_after = 0u;
        for (uint32_t r = 0u; r < XRING_H264_MAX_DPB_REFS; ++r) if (dpb.refs[r].in_use) refs_before++;
        xring_h264_dpb_mark_after_decode(&dpb, sps, &sh, cur_pool, cur_poc);
        for (uint32_t r = 0u; r < XRING_H264_MAX_DPB_REFS; ++r) if (dpb.refs[r].in_use) refs_after++;
        if (sh.nal_ref_idc == 0u) assert(refs_after == refs_before);
    }
    assert(b_seen == 6u && b_ref_seen == 2u && b_nonref_seen == 4u && b_diff_l0_l1 == 6u);
}

static void t21_verify_hevc_bpyramid(const uint8_t *annexb, size_t annexb_len,
                                     uint32_t exp_w, uint32_t exp_h,
                                     uint32_t nframes, bool is_10bit,
                                     const uint32_t *disp_idx)
{
    static struct XringHevcVps vps_tbl[XRING_HEVC_MAX_VPS];
    static struct XringHevcSps sps_tbl[XRING_HEVC_MAX_SPS];
    static struct XringHevcPps pps_tbl[XRING_HEVC_MAX_PPS];
    static struct XringHevcScanScratch scratch;
    static struct XringHevcDpb dpb;
    static uint8_t avcc_buf[16384];
    static uint8_t norm_buf[16384];
    static uint8_t tile_buf[4096];
    static uint8_t scale_buf[4096];
    static uint32_t swregs[XRING_VC9000D_SWREG_COUNT];
    static uint32_t vcmd[1024];

    struct T21NalSpan nals[64], ps_nals[8], vcl_nals[16];
    size_t ncnt = t21_split_annexb(annexb, annexb_len, true, nals, 64u);
    size_t ps_cnt = 0u, vcl_cnt = 0u;
    for (size_t i = 0u; i < ncnt; ++i) {
        if ((nals[i].nal_type == 32u || nals[i].nal_type == 33u || nals[i].nal_type == 34u) && ps_cnt < 8u) {
            ps_nals[ps_cnt++] = nals[i];
        } else if (nals[i].nal_type < 32u && vcl_cnt < 16u) {
            vcl_nals[vcl_cnt++] = nals[i];
        }
    }
    assert(ps_cnt >= 3u && vcl_cnt == nframes);

    memset(vps_tbl, 0, sizeof(vps_tbl));
    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));
    memset(&scratch, 0, sizeof(scratch));

    size_t ps_avcc_len = t21_build_avcc_au(ps_nals, ps_cnt, avcc_buf, sizeof(avcc_buf));
    size_t ps_norm_len = 0u;
    assert(xring_d5500_normalize_au_to_annexb(avcc_buf, ps_avcc_len, NULL, NULL, 0u, 4u,
                                              norm_buf, sizeof(norm_buf), &ps_norm_len) == 0);
    struct XringHevcAuScanResult ps_scan;
    (void)xring_hevc_scan_annexb_au(norm_buf, ps_norm_len, vps_tbl, sps_tbl, pps_tbl, &scratch, &ps_scan);
    assert(ps_scan.vps_updated >= 1u && ps_scan.sps_updated >= 1u && ps_scan.pps_updated >= 1u);

    uint32_t b_seen = 0u, b_diff_l0_l1 = 0u;
    bool dpb_inited = false;
    for (uint32_t f = 0u; f < nframes; ++f) {
        size_t au_avcc_len = t21_build_avcc_au(&vcl_nals[f], 1u, avcc_buf, sizeof(avcc_buf));
        size_t au_norm_len = 0u;
        assert(xring_d5500_normalize_au_to_annexb(avcc_buf, au_avcc_len, NULL, NULL, 0u, 4u,
                                                  norm_buf, sizeof(norm_buf), &au_norm_len) == 0);
        struct XringHevcAuScanResult scan;
        assert(xring_hevc_scan_annexb_au(norm_buf, au_norm_len, vps_tbl, sps_tbl, pps_tbl,
                                         &scratch, &scan) == 0);
        struct XringHevcSliceHeader sh;
        assert(xring_hevc_parse_slice_header(scan.slice_nal_hdr0, scan.slice_nal_hdr1,
                                             norm_buf + scan.slice_payload_offset,
                                             scan.slice_payload_len,
                                             sps_tbl, pps_tbl,
                                             scratch.rbsp, sizeof(scratch.rbsp), &sh) == 0);
        const struct XringHevcPps *pps = &pps_tbl[sh.pps_id];
        const struct XringHevcSps *sps = &sps_tbl[pps->sps_id];
        if (!dpb_inited) {
            uint32_t max_r = (sps->max_dec_pic_buffering > 0u) ? (uint32_t)sps->max_dec_pic_buffering : 6u;
            xring_hevc_dpb_reset(&dpb, max_r + 1u);
            dpb_inited = true;
            assert(sps->display_width == exp_w && sps->display_height == exp_h);
            assert(sps->bit_depth_luma == (is_10bit ? 10u : 8u));
        }

        int32_t cur_poc = xring_hevc_compute_poc(&dpb, sps, &sh);
        assert(cur_poc == (int32_t)disp_idx[f]);
        xring_hevc_dpb_prepare_refs(&dpb, sps, &sh, cur_poc);
        uint8_t cur_pool = xring_hevc_dpb_pick_free_pool_idx(&dpb);

        memset(tile_buf, 0, sizeof(tile_buf));
        assert(xring_vdec_hevc_build_tile_info(sps, pps, (uint16_t *)tile_buf, sizeof(tile_buf)) == 0);
        xring_hevc_pack_scaling_list_dma(pps->pps_scaling_list_data_present ? &pps->scaling : &sps->scaling,
                                         scale_buf, sizeof(scale_buf));

        struct XringVdecHevcFrameBuffers fb;
        memset(&fb, 0, sizeof(fb));
        fb.stream_pa = 0x10000000ULL;
        fb.stream_len = (uint32_t)scan.vcl_stream_len;
        fb.stream_buf_len = (uint32_t)((scan.vcl_stream_len + 0xFFFu) & ~0xFFFu);
        fb.tile_info_pa = 0x10100000ULL; fb.scale_list_pa = 0x10110000ULL;
        fb.vert_filt_pa = 0x10200000ULL; fb.sao_filt_pa = 0x10210000ULL;
        fb.bsd_ctrl_pa = 0x10220000ULL; fb.vert_mv_pa = 0x10230000ULL;
        fb.aux_edge_pa = 0x10240000ULL;
        for (uint32_t k = 0u; k < dpb.pool_count; ++k) {
            fb.pool_y_pa[k] = 0x20000000ULL + (uint64_t)k * 0x100000ULL;
            fb.pool_uv_pa[k] = fb.pool_y_pa[k] + 0x40000ULL;
            fb.pool_dmv_pa[k] = fb.pool_y_pa[k] + 0x80000ULL;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[cur_pool];
        fb.cur_dpb_uv_pa = fb.pool_uv_pa[cur_pool];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[cur_pool];
        fb.ppu_y_pa = 0x30000000ULL; fb.ppu_uv_pa = 0x30040000ULL;
        fb.ppu_out_mode = is_10bit ? XRING_HEVC_PPU0_OUT_P010_10BIT : XRING_HEVC_PPU0_OUT_NV12_8BIT;
        fb.status_pa = 0x10500000ULL;

        assert(xring_vdec_hevc_build_regs(sps, pps, &sh, &dpb, &fb, 1u, swregs) == 0);
        uint32_t cmd_bytes = 0u;
        assert(xring_vdec_hevc_build_vcmd(swregs, fb.status_pa, vcmd, sizeof(vcmd), &cmd_bytes) == 0);
        assert(cmd_bytes == XRING_HEVC_VCMD_EXPECTED_BYTES);

        uint32_t exp_ref_frames = (dpb.num_poc_total_curr > 1u) ? (uint32_t)dpb.num_poc_total_curr : 1u;
        assert((swregs[4] & 0x1Fu) == exp_ref_frames);

        if (sh.slice_type == XRING_HEVC_SLICE_B) {
            b_seen++;
            uint8_t l0_0 = dpb.ref_pic_list0[0];
            uint8_t l1_0 = dpb.ref_pic_list1[0];
            assert((swregs[14] & 0x1Fu) == l0_0 && ((swregs[14] >> 5) & 0x1Fu) == l1_0);
            assert(dpb.ref_poc_diff[l0_0] > 0 && dpb.ref_poc_diff[l1_0] < 0);
            if (l0_0 != l1_0) b_diff_l0_l1++;
        }
        if (is_10bit) {
            assert(((swregs[8] >> 4) & 0xFu) == 0xAu);
            assert(swregs[384] == XRING_HEVC_PPU0_SW384_P010_10BIT);
        }
        xring_hevc_dpb_insert_current(&dpb, cur_pool, cur_poc);
    }
    assert(b_seen == 6u && b_diff_l0_l1 == 6u);
}

struct T21BitWriter {
    uint8_t *buf;
    size_t   cap;
    size_t   bitpos;
};

static void t21_bw_u(struct T21BitWriter *bw, uint32_t val, uint32_t n)
{
    for (uint32_t i = 0u; i < n; ++i) {
        uint32_t bit = (val >> (n - 1u - i)) & 1u;
        size_t byte_i = bw->bitpos >> 3;
        uint32_t shift = 7u - (uint32_t)(bw->bitpos & 7u);
        if (byte_i < bw->cap && bit) bw->buf[byte_i] |= (uint8_t)(1u << shift);
        bw->bitpos++;
    }
}

static void t21_bw_ue(struct T21BitWriter *bw, uint32_t v)
{
    uint32_t code = v + 1u, bits = 0u, t = code;
    while (t > 1u) { t >>= 1; bits++; }
    t21_bw_u(bw, 0u, bits);
    t21_bw_u(bw, code, bits + 1u);
}

static void t21_bw_se(struct T21BitWriter *bw, int32_t v)
{
    uint32_t code = (v > 0) ? (uint32_t)(v * 2 - 1) : (uint32_t)(-v * 2);
    t21_bw_ue(bw, code);
}

static void test_21_h264_hevc_bframe_pyramid_stfoll_and_boot_default(void)
{
    /* 1. All 4 real FFmpeg 9-frame B-pyramid clips (I P B_ref B B P B_ref B B) */
    t21_verify_h264_bpyramid(kXringTv_h264_main_128x96_ibbp_annexb, XRING_TV_H264_MAIN_128X96_IBBP_LEN,
                             XRING_TV_H264_MAIN_128X96_IBBP_W, XRING_TV_H264_MAIN_128X96_IBBP_H,
                             XRING_TV_H264_MAIN_128X96_IBBP_NFRAMES,
                             kXringTv_h264_main_128x96_ibbp_disp_idx, kXringTv_h264_main_128x96_ibbp_dts, false);
    t21_verify_h264_bpyramid(kXringTv_h264_high_192x108_crop_ibbp_annexb, XRING_TV_H264_HIGH_192X108_CROP_IBBP_LEN,
                             XRING_TV_H264_HIGH_192X108_CROP_IBBP_W, XRING_TV_H264_HIGH_192X108_CROP_IBBP_H,
                             XRING_TV_H264_HIGH_192X108_CROP_IBBP_NFRAMES,
                             kXringTv_h264_high_192x108_crop_ibbp_disp_idx, kXringTv_h264_high_192x108_crop_ibbp_dts, true);
    t21_verify_hevc_bpyramid(kXringHtv_hevc_main_128x96_ibbp_annexb, XRING_HTV_HEVC_MAIN_128X96_IBBP_LEN,
                             XRING_HTV_HEVC_MAIN_128X96_IBBP_W, XRING_HTV_HEVC_MAIN_128X96_IBBP_H,
                             XRING_HTV_HEVC_MAIN_128X96_IBBP_NFRAMES, false,
                             kXringHtv_hevc_main_128x96_ibbp_disp_idx);
    t21_verify_hevc_bpyramid(kXringHtv_hevc_main10_128x96_ibbp_annexb, XRING_HTV_HEVC_MAIN10_128X96_IBBP_LEN,
                             XRING_HTV_HEVC_MAIN10_128X96_IBBP_W, XRING_HTV_HEVC_MAIN10_128X96_IBBP_H,
                             XRING_HTV_HEVC_MAIN10_128X96_IBBP_NFRAMES, true,
                             kXringHtv_hevc_main10_128x96_ibbp_disp_idx);

    /* 2. H.264 8.2.4.2.4 L1 swap when all active refs are past (POC < cur_poc) */
    {
        struct XringH264Dpb dpb;
        xring_h264_dpb_reset(&dpb, 4u, 6u);
        dpb.refs[0].in_use = true; dpb.refs[0].poc = 0; dpb.refs[0].pool_idx = 0u;
        dpb.refs[2].in_use = true; dpb.refs[2].poc = 4; dpb.refs[2].pool_idx = 1u;
        uint8_t l0[16], l1[16];
        xring_h264_build_b_init_reflists(&dpb, 8, l0, l1);
        assert(l0[0] == 2u && l0[1] == 0u);
        assert(l1[0] == 0u && l1[1] == 2u);
    }

    /* 3. Synthetic H.264 B-slice: direct_spatial + L0/L1 override + L0/L1 RPLM + explicit bipred + MMCO */
    {
        static struct XringH264Sps sps_tbl[XRING_H264_MAX_SPS];
        static struct XringH264Pps pps_tbl[XRING_H264_MAX_PPS];
        memset(sps_tbl, 0, sizeof(sps_tbl));
        memset(pps_tbl, 0, sizeof(pps_tbl));
        sps_tbl[0].valid = true;
        sps_tbl[0].log2_max_frame_num_minus4 = 0u;
        sps_tbl[0].pic_order_cnt_type = 0u;
        sps_tbl[0].log2_max_pic_order_cnt_lsb_minus4 = 2u;
        sps_tbl[0].max_num_ref_frames = 4u;
        pps_tbl[0].valid = true;
        pps_tbl[0].sps_id = 0u;
        pps_tbl[0].entropy_coding_mode_flag = 1u;
        pps_tbl[0].weighted_bipred_idc = 1u;

        uint8_t payload[64];
        memset(payload, 0, sizeof(payload));
        struct T21BitWriter bw = { payload, sizeof(payload), 0u };
        t21_bw_ue(&bw, 0u); t21_bw_ue(&bw, 1u); t21_bw_ue(&bw, 0u);
        t21_bw_u(&bw, 3u, 4u); t21_bw_u(&bw, 10u, 6u);
        t21_bw_u(&bw, 1u, 1u); /* direct_spatial_mv_pred_flag = 1 */
        t21_bw_u(&bw, 1u, 1u); t21_bw_ue(&bw, 1u); t21_bw_ue(&bw, 0u); /* L0=2, L1=1 */
        t21_bw_u(&bw, 1u, 1u); t21_bw_ue(&bw, 0u); t21_bw_ue(&bw, 1u); t21_bw_ue(&bw, 3u); /* RPLM L0 */
        t21_bw_u(&bw, 1u, 1u); t21_bw_ue(&bw, 1u); t21_bw_ue(&bw, 0u); t21_bw_ue(&bw, 3u); /* RPLM L1 */
        t21_bw_ue(&bw, 5u); t21_bw_ue(&bw, 5u); /* weight denoms */
        t21_bw_u(&bw, 1u, 1u); t21_bw_se(&bw, 32); t21_bw_se(&bw, 0);
        t21_bw_u(&bw, 1u, 1u); t21_bw_se(&bw, 32); t21_bw_se(&bw, 0); t21_bw_se(&bw, 32); t21_bw_se(&bw, 0);
        t21_bw_u(&bw, 0u, 1u); t21_bw_u(&bw, 0u, 1u);
        t21_bw_u(&bw, 1u, 1u); t21_bw_se(&bw, 30); t21_bw_se(&bw, -1);
        t21_bw_u(&bw, 0u, 1u);
        size_t mk_start = bw.bitpos;
        t21_bw_u(&bw, 1u, 1u); t21_bw_ue(&bw, 1u); t21_bw_ue(&bw, 2u); t21_bw_ue(&bw, 0u);
        size_t mk_bits = bw.bitpos - mk_start;
        t21_bw_ue(&bw, 2u); t21_bw_se(&bw, -3); t21_bw_u(&bw, 1u, 1u);

        uint8_t rbsp[256];
        struct XringH264SliceHeader sh;
        assert(xring_h264_parse_slice_header(0x41u, payload, (bw.bitpos + 7u) / 8u,
                                             sps_tbl, pps_tbl, rbsp, sizeof(rbsp), &sh) == 0);
        assert(sh.valid && sh.slice_type == XRING_H264_SLICE_B && sh.direct_spatial_mv_pred_flag == 1u);
        assert(sh.num_ref_idx_l0_active == 2u && sh.num_ref_idx_l1_active == 1u);
        assert(sh.poc_length_hw == 6u && sh.refpic_mk_len == (uint16_t)mk_bits);
        assert(sh.mmco_count == 1u && sh.mmco[0].op == 1u && sh.mmco[0].arg1 == 2u);
        assert(sh.cabac_init_idc == 2u && sh.slice_qp_delta == -3);
    }

    /* 4. HEVC critical silicon fix: StFoll > 0 -> swreg[4][4:0] == max(NumPocTotalCurr,1) != ref_count,
     *    plus BLA DPB clear, RADL_R prev_tid0 guard, and LT prev_msb_cycle reset at i == num_lt_sps */
    {
        struct XringHevcSps sps;
        struct XringHevcPps pps;
        struct XringHevcSliceHeader sh;
        struct XringHevcDpb dpb;
        struct XringVdecHevcFrameBuffers fb;
        static uint32_t regs[XRING_VC9000D_SWREG_COUNT];
        memset(&sps, 0, sizeof(sps));
        memset(&pps, 0, sizeof(pps));
        memset(&sh, 0, sizeof(sh));
        memset(&fb, 0, sizeof(fb));
        sps.valid = true; sps.pic_width = 128u; sps.pic_height = 96u;
        sps.display_width = 128u; sps.display_height = 96u;
        sps.chroma_format_idc = 1u; sps.bit_depth_luma = 8u; sps.bit_depth_chroma = 8u;
        sps.log2_max_poc_lsb = 8u; sps.log2_min_cb_size = 3u; sps.log2_max_cb_size = 6u;
        sps.log2_min_tb_size = 2u; sps.log2_max_tb_size = 5u;
        pps.valid = true; pps.sps_id = 0u; pps.init_qp = 26u;
        pps.num_ref_idx_l0_default_active = 1u; pps.num_ref_idx_l1_default_active = 1u;

        /* 4a. RADL_R preserves prev_tid0; BLA forces poc_msb=0 and clears DPB */
        xring_hevc_dpb_reset(&dpb, 6u);
        dpb.prev_tid0_poc_msb = 256; dpb.prev_tid0_poc_lsb = 200; dpb.has_prev_tid0 = true;
        dpb.slots[0].in_use = true; dpb.slots[0].poc = 456; dpb.slots[0].pool_idx = 0u;
        sh.nal_unit_type = 7u; sh.nuh_temporal_id_plus1 = 1u; sh.slice_poc_lsb = 210u;
        assert(xring_hevc_compute_poc(&dpb, &sps, &sh) == 466 && dpb.prev_tid0_poc_lsb == 200);
        sh.nal_unit_type = 16u; sh.is_irap = true; sh.is_idr = false; sh.slice_poc_lsb = 4u;
        assert(xring_hevc_compute_poc(&dpb, &sps, &sh) == 4);
        xring_hevc_dpb_prepare_refs(&dpb, &sps, &sh, 4);
        assert(!dpb.slots[0].in_use && dpb.num_poc_total_curr == 0u);

        /* 4b. LT prev_msb_cycle reset at i == num_lt_sps */
        dpb.slots[0].in_use = true; dpb.slots[0].poc = 0;   dpb.slots[0].pool_idx = 0u;
        dpb.slots[1].in_use = true; dpb.slots[1].poc = 256; dpb.slots[1].pool_idx = 1u;
        memset(&sh, 0, sizeof(sh));
        sh.nal_unit_type = 1u; sh.num_lt_sps = 1u; sh.num_lt_total = 2u;
        sh.lt_poc_lsb[0] = 0; sh.lt_used[0] = 1u; sh.lt_delta_msb_present[0] = 1u; sh.lt_delta_msb_cycle[0] = 2u;
        sh.lt_poc_lsb[1] = 0; sh.lt_used[1] = 1u; sh.lt_delta_msb_present[1] = 1u; sh.lt_delta_msb_cycle[1] = 1u;
        xring_hevc_dpb_prepare_refs(&dpb, &sps, &sh, 512);
        assert(dpb.ref_count == 2u && dpb.num_poc_total_curr == 2u && dpb.ref_lterm_mask == 0xC000u);

        /* 4c. StFoll > 0: ref_count=3, num_poc_total_curr=2 -> swreg[4][4:0] == 2 */
        xring_hevc_dpb_reset(&dpb, 6u);
        dpb.slots[0].in_use = true; dpb.slots[0].poc = 0; dpb.slots[0].pool_idx = 0u;
        dpb.slots[1].in_use = true; dpb.slots[1].poc = 4; dpb.slots[1].pool_idx = 1u;
        dpb.slots[2].in_use = true; dpb.slots[2].poc = 2; dpb.slots[2].pool_idx = 2u;
        memset(&sh, 0, sizeof(sh));
        sh.nal_unit_type = 0u; sh.slice_type = XRING_HEVC_SLICE_B;
        sh.active_st_rps.num_neg_pics = 1u;
        sh.active_st_rps.delta_poc_s0[0] = -1; sh.active_st_rps.used_s0[0] = 1u;
        sh.active_st_rps.num_pos_pics = 2u;
        sh.active_st_rps.delta_poc_s1[0] = +1; sh.active_st_rps.used_s1[0] = 1u;
        sh.active_st_rps.delta_poc_s1[1] = +3; sh.active_st_rps.used_s1[1] = 0u; /* StFoll! */
        xring_hevc_dpb_prepare_refs(&dpb, &sps, &sh, 1);
        assert(dpb.ref_count == 3u && dpb.num_poc_total_curr == 2u);
        fb.stream_pa = 0x10000000ULL; fb.stream_len = 64u; fb.stream_buf_len = 4096u;
        fb.tile_info_pa = 0x10100000ULL; fb.scale_list_pa = 0x10110000ULL;
        fb.vert_filt_pa = 0x10200000ULL; fb.sao_filt_pa = 0x10210000ULL;
        fb.bsd_ctrl_pa = 0x10220000ULL; fb.vert_mv_pa = 0x10230000ULL; fb.aux_edge_pa = 0x10240000ULL;
        for (uint32_t k = 0u; k < 6u; ++k) {
            fb.pool_y_pa[k] = 0x20000000ULL + (uint64_t)k * 0x100000ULL;
            fb.pool_uv_pa[k] = fb.pool_y_pa[k] + 0x40000ULL;
            fb.pool_dmv_pa[k] = fb.pool_y_pa[k] + 0x80000ULL;
        }
        fb.cur_dpb_y_pa = fb.pool_y_pa[3]; fb.cur_dpb_uv_pa = fb.pool_uv_pa[3];
        fb.cur_dpb_dmv_pa = fb.pool_dmv_pa[3];
        fb.ppu_y_pa = 0x30000000ULL; fb.ppu_uv_pa = 0x30040000ULL;
        fb.ppu_out_mode = XRING_HEVC_PPU0_OUT_NV12_8BIT;
        fb.status_pa = 0x10500000ULL;
        assert(xring_vdec_hevc_build_regs(&sps, &pps, &sh, &dpb, &fb, 1u, regs) == 0);
        assert((regs[4] & 0x1Fu) == 2u);
        assert(dpb.ref_pic_list0[0] == 0u && dpb.ref_pic_list0[1] == 2u);
        assert(dpb.ref_pic_list1[0] == 2u && dpb.ref_pic_list1[1] == 0u);
    }

    /* 5. Safe boot-default vcodec.d5500=1 (!isQemu) truth table + AV1 av1C/OBU sanity */
    assert(xring_d5500_boot_default_enable(false, 0u, 0u) == 1u);
    assert(xring_d5500_boot_default_enable(true,  0u, 0u) == 0u);
    assert(xring_d5500_boot_default_enable(true,  1u, 0u) == 1u);
    assert(xring_d5500_boot_default_enable(false, 0u, 1u) == 0u);
    assert(xring_d5500_boot_default_enable(true,  1u, 1u) == 0u);
    assert(XRING_AV1_64X64_AV1C_LEN == 16u && kXringAv1_64x64_av1c[0] == 0x81u && kXringAv1_64x64_av1c[2] == 0x0Cu);
    assert(XRING_AV1_64X64_SAMPLE_LEN == 659u && kXringAv1_64x64_sample[0] == 0x0Au && kXringAv1_64x64_sample[12] == 0x32u);

    printf("  [PASS] test_21_h264_hevc_bframe_pyramid_stfoll_and_boot_default\n");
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
    test_11_gate0_vdec_teardown_order_and_udelay();
    test_12_slice2a1_h264_idr_swreg_vcmd_crc32_mock_decode();
    test_13_d5500_abi_avcc_ring_and_normalizer();
    test_14_h264_multiframe_baseline_main_high_dpb_cabac_swreg();
    test_15_h264_dpb_mmco_sliding_window_and_bslice_reject();
    test_16_mode6_dt_us_wrap_guard_and_d5500_validation();
    test_17_hevc_main_8bit_idr_multiframe_dpb_swreg_vcmd_mode7();
    test_18_hevc_main10_10bit_p010_scaling_verify_and_mode8_diag();
    test_19_vdec_two_tier_fault_recovery_and_h264_high10_qtable();
    test_20_avcc_hvcc_000001xx_clash_and_all9_clips_e2e();
    test_21_h264_hevc_bframe_pyramid_stfoll_and_boot_default();
    printf("ALL 21 HOST TDD SUITES PASSED\n");
    return 0;
}
