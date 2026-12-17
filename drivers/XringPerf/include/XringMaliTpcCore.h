/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMaliTpcCore.h — Freestanding Pure C11 XRING O1 GPU_XCTRL TPC Flow-Control
 * & QoS Arbitration Engine (Plan C v6: eliminates DPU RCH9 underflows under heavy
 * Immortalis-G925 MC16 blur/compositing load).
 *
 * Verified hardware contracts (references/violin-v-oss):
 *   - platform/O1/gpu_xctrl.h:332-583:
 *       GPU_XCTRL base = 0xE9E00000 (4 KiB NS-safe; all TPC offsets 0x100..0x19C < 0x800).
 *       TPC_NORMAL_CRG_CONFIG0..9 = 0x0100..0x0124 (10 common dynamic-throttle regs).
 *       TPC0..3_CRG_CONFIG0..3    = 0x0130, 0x0150, 0x0170, 0x0190 (stride 0x20).
 *   - platform/O1/flowctrl_cfg_define.h:418,452:
 *       MAIN_GPU_COMMON_ID = {0,0,0,0,0,0, 0xFFFFFF03, 0x01010101, 0xFFFFFF03, 0x01010101}
 *       MAIN_GPU_ID        = {cfg0, 0xFFFF, 0x22222210, 0xA2222210, 0xA2222222, 0x10001000}
 *   - platform/O1/common/qos_map/include/flowctrl_header.h:18-29:
 *       GPU_QOS_960..1400  = 0x0040407D (TPC_EN | STATIC_R/W | DYN_R/W | OUTSTANDING_EN |
 *                            AR_MAX=64 | AW_MAX=64, bit 7 AFBC_ADDR_SCRAMBLE_EN = 0).
 *   - xring-modules/drivers/regulator/xr_ip_regulator_core.c:726:
 *       Applied on every GPU_SUBSYS_ID power-on before Mali jobs submit.
 */
#ifndef XRING_MALI_TPC_CORE_H
#define XRING_MALI_TPC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_GPU_XCTRL_PHYS_BASE           0xE9E00000ULL
#define XRING_GPU_XCTRL_NS_SAFE_LIMIT       0x0800u

#define XRING_GPU_TPC_COMMON_BASE           0x0100u
#define XRING_GPU_TPC_COMMON_REG_COUNT      10u
#define XRING_GPU_TPC_PORT_COUNT            4u
#define XRING_GPU_TPC_PORT0_BASE            0x0130u
#define XRING_GPU_TPC_PORT_STRIDE           0x0020u

#define XRING_GPU_TPC_OFF_CONFIG0           0x00u
#define XRING_GPU_TPC_OFF_CONFIG1           0x04u
#define XRING_GPU_TPC_OFF_CONFIG2           0x08u
#define XRING_GPU_TPC_OFF_CONFIG3           0x0Cu

/* GPU_XCTRL_TPCx_CRG_CONFIG0 bit definitions (gpu_xctrl.h:375-394) */
#define XRING_GPU_TPC_CFG0_TPC_EN                   (1u << 0)
#define XRING_GPU_TPC_CFG0_BW_COUNTER_EN            (1u << 1)
#define XRING_GPU_TPC_CFG0_BWC_STATIC_R_EN          (1u << 2)
#define XRING_GPU_TPC_CFG0_BWC_STATIC_W_EN          (1u << 3)
#define XRING_GPU_TPC_CFG0_BWC_DYN_R_EN             (1u << 4)
#define XRING_GPU_TPC_CFG0_BWC_DYN_W_EN             (1u << 5)
#define XRING_GPU_TPC_CFG0_COUNT_OUTSTANDING_EN     (1u << 6)
#define XRING_GPU_TPC_CFG0_AFBC_ADDR_SCRAMBLE_EN    (1u << 7) /* MUST stay 0 for linear/U-interleaved BOs */
#define XRING_GPU_TPC_CFG0_AR_MAX_SHIFT             8u
#define XRING_GPU_TPC_CFG0_AW_MAX_SHIFT             16u
#define XRING_GPU_TPC_CFG0_ARW_MASK                 0x7Fu

#define XRING_GPU_TPC_DEFAULT_ARW_MAX       0x40u       /* 64 outstanding R/W (GPU_QOS_960..1400) */
#define XRING_GPU_TPC_MIN_ARW_MAX           0x08u
#define XRING_GPU_TPC_MAX_ARW_MAX           0x40u

/* Exact Android MAIN_GPU_ID values (flowctrl_cfg_define.h:452 + flowctrl_header.h:25) */
#define XRING_GPU_TPC_CFG0_BASE_BITS        (XRING_GPU_TPC_CFG0_TPC_EN | \
                                             XRING_GPU_TPC_CFG0_BWC_STATIC_R_EN | \
                                             XRING_GPU_TPC_CFG0_BWC_STATIC_W_EN | \
                                             XRING_GPU_TPC_CFG0_BWC_DYN_R_EN | \
                                             XRING_GPU_TPC_CFG0_BWC_DYN_W_EN | \
                                             XRING_GPU_TPC_CFG0_COUNT_OUTSTANDING_EN)
#define XRING_GPU_TPC_CFG0_DEFAULT          0x0040407Du
#define XRING_GPU_TPC_CFG1_STATIC_UNLIMITED 0x0000FFFFu
#define XRING_GPU_TPC_CFG2_QOS_LO           0x22222210u /* QOS_SEL=0: QoS 0..7  -> {0,1,2,2,2,2,2,2} */
#define XRING_GPU_TPC_CFG2_QOS_SWITCH       0xA2222210u /* QOS_SEL=1: switch bank */
#define XRING_GPU_TPC_CFG2_QOS_HI           0xA2222222u /* QOS_SEL=1: QoS 8..15 -> {2,2,2,2,2,2,2,2} */
#define XRING_GPU_TPC_CFG3_BWC_SAT          0x10001000u

/* Exact Android MAIN_GPU_COMMON_ID dynamic targets (flowctrl_cfg_define.h:418) */
#define XRING_GPU_TPC_COMMON_CFG6_DYN_W_HI  0xFFFFFF03u /* QOS4_W=3, QOS5..7_W=0xFF */
#define XRING_GPU_TPC_COMMON_CFG7_DYN_W_LO  0x01010101u /* QOS0..3_W=1 on DPU FLUX_REQ / DDR DVFS */
#define XRING_GPU_TPC_COMMON_CFG8_DYN_R_HI  0xFFFFFF03u /* QOS4_R=3, QOS5..7_R=0xFF */
#define XRING_GPU_TPC_COMMON_CFG9_DYN_R_LO  0x01010101u /* QOS0..3_R=1 on DPU FLUX_REQ / DDR DVFS */

#define XRING_MALI_TPC_SELFTEST_COUNT       8u

typedef struct XringMaliTpcMmio {
    void     *ctx;
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void     (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void     (*barrier)(void *ctx);
} XringMaliTpcMmio;

typedef struct XringMaliTpcSnapshot {
    uint32_t pre_cfg0;
    uint32_t post_cfg0;
    uint32_t post_cfg1;
    uint32_t post_cfg2;
    uint32_t post_cfg3;
    uint32_t post_dyn6;
    uint32_t post_dyn7;
    uint32_t ports_programmed;
    bool     verified;
} XringMaliTpcSnapshot;

static inline uint32_t xring_mali_tpc_clamp_arw(uint32_t arw_max)
{
    if (arw_max == 0u) {
        return XRING_GPU_TPC_DEFAULT_ARW_MAX;
    }
    if (arw_max < XRING_GPU_TPC_MIN_ARW_MAX) {
        return XRING_GPU_TPC_MIN_ARW_MAX;
    }
    if (arw_max > XRING_GPU_TPC_MAX_ARW_MAX) {
        return XRING_GPU_TPC_MAX_ARW_MAX;
    }
    return arw_max;
}

static inline uint32_t xring_mali_tpc_encode_cfg0(uint32_t ar_max, uint32_t aw_max)
{
    uint32_t ar = xring_mali_tpc_clamp_arw(ar_max) & XRING_GPU_TPC_CFG0_ARW_MASK;
    uint32_t aw = xring_mali_tpc_clamp_arw(aw_max) & XRING_GPU_TPC_CFG0_ARW_MASK;
    /* Bit 7 (AFBC_ADDR_SCRAMBLE_EN) is strictly 0 */
    return XRING_GPU_TPC_CFG0_BASE_BITS |
           (ar << XRING_GPU_TPC_CFG0_AR_MAX_SHIFT) |
           (aw << XRING_GPU_TPC_CFG0_AW_MAX_SHIFT);
}

static inline uint32_t xring_mali_tpc_common_val(uint32_t idx)
{
    switch (idx) {
    case 6u: return XRING_GPU_TPC_COMMON_CFG6_DYN_W_HI;
    case 7u: return XRING_GPU_TPC_COMMON_CFG7_DYN_W_LO;
    case 8u: return XRING_GPU_TPC_COMMON_CFG8_DYN_R_HI;
    case 9u: return XRING_GPU_TPC_COMMON_CFG9_DYN_R_LO;
    default: return 0u;
    }
}

static inline uint32_t xring_mali_tpc_port_base(uint32_t port)
{
    return XRING_GPU_TPC_PORT0_BASE + port * XRING_GPU_TPC_PORT_STRIDE;
}

static inline bool xring_mali_tpc_offset_is_ns_safe(uint32_t off)
{
    return (off & 3u) == 0u && off < XRING_GPU_XCTRL_NS_SAFE_LIMIT;
}

/*
 * Program GPU_XCTRL TPC common dynamic-throttle table + all 4 GPU TPC ports.
 * Writes CONFIG1, CONFIG2 (3-write QOS_SEL sequence), CONFIG3 BEFORE enabling
 * CONFIG0 (TPC_EN=1) so no AXI beat ever sees half-programmed QoS/watermarks.
 */
static inline bool xring_mali_tpc_apply(
    const XringMaliTpcMmio *io,
    uint32_t arw_max_override,
    XringMaliTpcSnapshot *snap_out)
{
    if (!io || !io->rd32 || !io->wr32) {
        return false;
    }
    const uint32_t cfg0 = xring_mali_tpc_encode_cfg0(arw_max_override, arw_max_override);
    const uint32_t pre_cfg0 = io->rd32(io->ctx, XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG0);

    /* 1. Common dynamic-throttle registers (MAIN_GPU_COMMON_ID: 0x0100..0x0124) */
    for (uint32_t i = 0u; i < XRING_GPU_TPC_COMMON_REG_COUNT; ++i) {
        uint32_t off = XRING_GPU_TPC_COMMON_BASE + i * 4u;
        if (!xring_mali_tpc_offset_is_ns_safe(off)) {
            return false;
        }
        io->wr32(io->ctx, off, xring_mali_tpc_common_val(i));
    }

    /* 2. Per-port TPC0..TPC3 (0x0130, 0x0150, 0x0170, 0x0190) */
    for (uint32_t p = 0u; p < XRING_GPU_TPC_PORT_COUNT; ++p) {
        uint32_t base = xring_mali_tpc_port_base(p);
        if (!xring_mali_tpc_offset_is_ns_safe(base + XRING_GPU_TPC_OFF_CONFIG3)) {
            return false;
        }
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG1, XRING_GPU_TPC_CFG1_STATIC_UNLIMITED);
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG2, XRING_GPU_TPC_CFG2_QOS_LO);
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG2, XRING_GPU_TPC_CFG2_QOS_SWITCH);
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG2, XRING_GPU_TPC_CFG2_QOS_HI);
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG3, XRING_GPU_TPC_CFG3_BWC_SAT);
        if (io->barrier) {
            io->barrier(io->ctx);
        }
        io->wr32(io->ctx, base + XRING_GPU_TPC_OFF_CONFIG0, cfg0);
    }
    if (io->barrier) {
        io->barrier(io->ctx);
    }

    /* 3. Readback verification on TPC0 + common CONFIG6/7 */
    uint32_t post_cfg0 = io->rd32(io->ctx, XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG0);
    uint32_t post_cfg1 = io->rd32(io->ctx, XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG1);
    uint32_t post_cfg2 = io->rd32(io->ctx, XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG2);
    uint32_t post_cfg3 = io->rd32(io->ctx, XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG3);
    uint32_t post_dyn6 = io->rd32(io->ctx, XRING_GPU_TPC_COMMON_BASE + 6u * 4u);
    uint32_t post_dyn7 = io->rd32(io->ctx, XRING_GPU_TPC_COMMON_BASE + 7u * 4u);

    bool ok = ((post_cfg0 & XRING_GPU_TPC_CFG0_TPC_EN) != 0u) &&
              ((post_cfg0 & XRING_GPU_TPC_CFG0_AFBC_ADDR_SCRAMBLE_EN) == 0u) &&
              (post_cfg0 == cfg0) &&
              (post_cfg1 == XRING_GPU_TPC_CFG1_STATIC_UNLIMITED) &&
              (post_cfg3 == XRING_GPU_TPC_CFG3_BWC_SAT) &&
              (post_dyn6 == XRING_GPU_TPC_COMMON_CFG6_DYN_W_HI) &&
              (post_dyn7 == XRING_GPU_TPC_COMMON_CFG7_DYN_W_LO);

    if (snap_out) {
        snap_out->pre_cfg0 = pre_cfg0;
        snap_out->post_cfg0 = post_cfg0;
        snap_out->post_cfg1 = post_cfg1;
        snap_out->post_cfg2 = post_cfg2;
        snap_out->post_cfg3 = post_cfg3;
        snap_out->post_dyn6 = post_dyn6;
        snap_out->post_dyn7 = post_dyn7;
        snap_out->ports_programmed = XRING_GPU_TPC_PORT_COUNT;
        snap_out->verified = ok;
    }
    return ok;
}

/* ---------- 8-Check Freestanding In-Kernel Self-Test (Zero MMIO) ---------- */

typedef struct XringMaliTpcMock {
    uint32_t regs[0x200u / 4u];
    uint32_t writes;
    uint32_t qos2_writes;
    uint32_t qos2_hist[12];
} XringMaliTpcMock;

static inline uint32_t xring_mali_tpc_mock_rd(void *ctx, uint32_t off)
{
    XringMaliTpcMock *m = (XringMaliTpcMock *)ctx;
    if (!m || off >= sizeof(m->regs) || (off & 3u) != 0u) return 0u;
    return m->regs[off / 4u];
}

static inline void xring_mali_tpc_mock_wr(void *ctx, uint32_t off, uint32_t val)
{
    XringMaliTpcMock *m = (XringMaliTpcMock *)ctx;
    if (!m || off >= sizeof(m->regs) || (off & 3u) != 0u) return;
    m->regs[off / 4u] = val;
    m->writes++;
    if (off == XRING_GPU_TPC_PORT0_BASE + XRING_GPU_TPC_OFF_CONFIG2 && m->qos2_writes < 12u) {
        m->qos2_hist[m->qos2_writes++] = val;
    }
}

static inline void xring_mali_tpc_mock_bar(void *ctx)
{
    (void)ctx;
}

static inline int xring_mali_tpc_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Default CONFIG0 equals Android GPU_QOS_960..1400 (0x40407D) with bit 7 == 0 */
    uint32_t dcfg0 = xring_mali_tpc_encode_cfg0(0u, 0u);
    if (dcfg0 == XRING_GPU_TPC_CFG0_DEFAULT &&
        (dcfg0 & XRING_GPU_TPC_CFG0_AFBC_ADDR_SCRAMBLE_EN) == 0u &&
        (dcfg0 & XRING_GPU_TPC_CFG0_TPC_EN) != 0u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -1;
    }

    /* 2. AR/AW clamping enforces [8..64] and preserves bit 7 == 0 */
    if (xring_mali_tpc_encode_cfg0(1u, 1u) == 0x0008087Du &&
        xring_mali_tpc_encode_cfg0(0x28u, 0x28u) == 0x0028287Du &&
        xring_mali_tpc_encode_cfg0(255u, 255u) == 0x0040407Du) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -2;
    }

    /* 3. All 4 GPU TPC port bases match gpu_xctrl.h exact offsets and lie strictly < 0x800 */
    if (xring_mali_tpc_port_base(0u) == 0x0130u &&
        xring_mali_tpc_port_base(1u) == 0x0150u &&
        xring_mali_tpc_port_base(2u) == 0x0170u &&
        xring_mali_tpc_port_base(3u) == 0x0190u &&
        xring_mali_tpc_offset_is_ns_safe(0x019Cu) &&
        !xring_mali_tpc_offset_is_ns_safe(0x0800u)) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -3;
    }

    /* 4. MAIN_GPU_COMMON_ID dynamic throttle targets match flowctrl_cfg_define.h:418 */
    if (xring_mali_tpc_common_val(0u) == 0u &&
        xring_mali_tpc_common_val(5u) == 0u &&
        xring_mali_tpc_common_val(6u) == 0xFFFFFF03u &&
        xring_mali_tpc_common_val(7u) == 0x01010101u &&
        xring_mali_tpc_common_val(8u) == 0xFFFFFF03u &&
        xring_mali_tpc_common_val(9u) == 0x01010101u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -4;
    }

    /* 5. All GPU QoS remap nibbles (levels 0..15) strictly <= 2 (below DPU RDMA 4..10 & TBU 13) */
    {
        bool qos_ok = true;
        for (uint32_t nib = 0u; nib < 8u; ++nib) {
            uint32_t lo = (XRING_GPU_TPC_CFG2_QOS_LO >> (nib * 4u)) & 0xFu;
            uint32_t hi = (XRING_GPU_TPC_CFG2_QOS_HI >> (nib * 4u)) & ((nib == 7u) ? 0x7u : 0xFu);
            if (lo > 2u || hi > 2u) qos_ok = false;
        }
        if (qos_ok && (XRING_GPU_TPC_CFG2_QOS_LO & (1u << 31)) == 0u &&
            (XRING_GPU_TPC_CFG2_QOS_SWITCH & (1u << 31)) != 0u &&
            (XRING_GPU_TPC_CFG2_QOS_HI & (1u << 31)) != 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Mock MMIO full apply programs 10 common + 4*6 port writes = 34 writes and verifies */
    XringMaliTpcMock mock;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(mock.regs) / sizeof(mock.regs[0])); ++i) {
        mock.regs[i] = 0u;
    }
    mock.writes = 0u;
    mock.qos2_writes = 0u;
    for (uint32_t i = 0u; i < 12u; ++i) mock.qos2_hist[i] = 0u;
    XringMaliTpcMmio io = { &mock, xring_mali_tpc_mock_rd, xring_mali_tpc_mock_wr, xring_mali_tpc_mock_bar };
    XringMaliTpcSnapshot snap;
    bool applied = xring_mali_tpc_apply(&io, 0u, &snap);
    if (applied && snap.verified && snap.pre_cfg0 == 0u &&
        snap.post_cfg0 == XRING_GPU_TPC_CFG0_DEFAULT &&
        snap.ports_programmed == 4u && mock.writes == 34u) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -6;
    }

    /* 7. Exact 3-write QOS_SEL sequence verified on TPC0 CONFIG2 */
    if (mock.qos2_writes == 3u &&
        mock.qos2_hist[0] == XRING_GPU_TPC_CFG2_QOS_LO &&
        mock.qos2_hist[1] == XRING_GPU_TPC_CFG2_QOS_SWITCH &&
        mock.qos2_hist[2] == XRING_GPU_TPC_CFG2_QOS_HI) {
        pass++;
    } else {
        if (passed_out) *passed_out = pass;
        return -7;
    }

    /* 8. All 4 ports (TPC0..TPC3) hold identical verified config after apply, and NULL io fails safely */
    {
        bool all4 = true;
        for (uint32_t p = 0u; p < XRING_GPU_TPC_PORT_COUNT; ++p) {
            uint32_t b = xring_mali_tpc_port_base(p);
            if (xring_mali_tpc_mock_rd(&mock, b + 0x00u) != XRING_GPU_TPC_CFG0_DEFAULT ||
                xring_mali_tpc_mock_rd(&mock, b + 0x04u) != XRING_GPU_TPC_CFG1_STATIC_UNLIMITED ||
                xring_mali_tpc_mock_rd(&mock, b + 0x08u) != XRING_GPU_TPC_CFG2_QOS_HI ||
                xring_mali_tpc_mock_rd(&mock, b + 0x0Cu) != XRING_GPU_TPC_CFG3_BWC_SAT) {
                all4 = false;
            }
        }
        if (all4 && !xring_mali_tpc_apply(NULL, 0u, &snap)) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -8;
        }
    }

    if (passed_out) *passed_out = pass;
    return (pass == XRING_MALI_TPC_SELFTEST_COUNT) ? 0 : -99;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MALI_TPC_CORE_H */
