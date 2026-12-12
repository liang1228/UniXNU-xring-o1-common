/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringVoteReadbackCore.h — Freestanding C11 XRING O1 Mode-2 Vote Manager Offset Calculator,
 * Read-Only Snapshot Reader, LPIS DDR Frequency Decoder & Hard Write-Channel Whitelist Fence.
 *
 * Verified strictly against primary hardware sources and audit report:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/04-power-management-audit.md (§2.1, §5.1 P0-2, §5.2, §5.3)
 *   - references/violin-v-oss/xring-dts/O1/soc/xring_o1_vote_mng.dtsi (L12-106):
 *       vote_mng_lpctrl@0xE0106000  (core=3): M2 regs 0x124/128/12C, arb_num=4, ch_num=9
 *       vote_mng_xctrlcpu@0xEB010000 (core=1): M2 regs 0x124/128/12C, arb_num=9, ch_num=9
 *       vote_mng_xctrlddr@0xC0003000 (core=2): M2_0 regs 0x124/128/12C (2x9); M2_1 regs 0x2A4/2A8/2AC (1x12)
 *   - xring-modules/drivers/vote_mng/vote_mng_internal.h (L21-68) & vote_mng_hal.c (L21, L114-151):
 *       arb_stride = 0xC0, ch_stride = 0x0C, write = (1u << 16) | (freq & 0xFFFFu)
 *       hw arbitrated result reg = reg_base + arb * 0xC0 - 0x0C
 *       MAX/MIN result = (readl(res) >> ch_num) & 0xFFFFu
 *       DMD result     = (readl(res) >> ch_num) & 0xFFFFFu
 *   - references/violin-v-oss/platform/O1/common/ddr/include/ddr_dvfs_vote.h (L9-23):
 *       CH0=TEMPERATURE, CH1=KERNEL, CH2=XCTRL_CPU, CH5=DPU, ..., CH11=SENSORHUB
 *   - references/violin-v-oss/platform/O1/common/ddr/include/ddr_pub_res_define.h (L13-15) &
 *     xring-modules/drivers/ddr/ddr_devfreq/ddr_current_freq.c (L15-28):
 *       ACPU_LPIS_ACTRL (0xE1508000) + 0x794 (SC_RSV_NS_5) & 0x7FFF = current DDR Mbps
 */
#ifndef XRING_VOTE_READBACK_CORE_H
#define XRING_VOTE_READBACK_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_VOTE_XCTRLCPU_PHYS         0xEB010000ULL
#define XRING_VOTE_XCTRLDDR_PHYS         0xC0003000ULL
#define XRING_VOTE_LPCTRL_PHYS           0xE0106000ULL
#define XRING_VOTE_MMIO_SIZE             0x00001000u

#define XRING_LPIS_ACTRL_PHYS            0xE1508000ULL
#define XRING_LPIS_ACTRL_SIZE            0x00001000u
#define XRING_LPIS_DDR_FREQ_OFFSET       0x00000794u /* 0xE1508794 */
#define XRING_LPIS_DDR_FREQ_MASK         0x00007FFFu

#define XRING_VOTE_M2_ARB_STRIDE         0x000000C0u
#define XRING_VOTE_M2_CH_STRIDE          0x0000000Cu
#define XRING_VOTE_M2_RESULT_BACKOFF     0x0000000Cu
#define XRING_VOTE_M2_WRITE_VALID_BIT    0x00010000u
#define XRING_VOTE_M2_VAL_MASK           0x0000FFFFu
#define XRING_VOTE_M2_DMD_RES_MASK       0x000FFFFFu

#define XRING_VOTE_XCTRLCPU_ACTIVE_ARBS  7u  /* arb 0..6: CPU0..3, L3, NPU, GPU */
#define XRING_VOTE_XCTRLCPU_CH_NUM       9u
#define XRING_VOTE_XCTRLDDR_M2_1_CH_NUM  12u

#define XRING_DDR_MIN_OPP_MBPS           836u
#define XRING_DDR_MAX_OPP_MBPS           9600u

/* xctrlcpu arbiter indices (0..6 active DVFS domains) */
enum {
    XRING_VOTE_ARB_CPU0 = 0u, /* A520  */
    XRING_VOTE_ARB_CPU1 = 1u, /* A725L */
    XRING_VOTE_ARB_CPU2 = 2u, /* A725H */
    XRING_VOTE_ARB_CPU3 = 3u, /* X925  */
    XRING_VOTE_ARB_L3   = 4u, /* L3/DSU */
    XRING_VOTE_ARB_NPU  = 5u, /* NPU */
    XRING_VOTE_ARB_GPU  = 6u  /* Mali G925 */
};

/* xctrlcpu channel indices (0..8) */
enum {
    XRING_XCTRLCPU_CH_DVFS_DMD   = 0u, /* Kernel DVFS governor dmd */
    XRING_XCTRLCPU_CH_VBAT_DROP  = 1u, /* mntn_mpmic_exception vbat_drop (FORBIDDEN) */
    XRING_XCTRLCPU_CH_THERM_MAX  = 2u  /* Thermal / QoS max ceiling */
};

/* xctrlddr m2_arbiter1 channel indices (0..11, from ddr_dvfs_vote.h) */
enum {
    XRING_DDR_CH_TEMPERATURE  = 0u,  /* FORBIDDEN */
    XRING_DDR_CH_KERNEL       = 1u,  /* ONLY allowed kernel DDR vote channel */
    XRING_DDR_CH_XCTRL_CPU    = 2u,
    XRING_DDR_CH_SCHEDGENIUS  = 3u,
    XRING_DDR_CH_PERFFLINGER  = 4u,
    XRING_DDR_CH_DPU          = 5u,  /* FORBIDDEN */
    XRING_DDR_CH_ISP          = 6u,
    XRING_DDR_CH_AUDIO        = 7u,
    XRING_DDR_CH_NPU_CORE     = 8u,
    XRING_DDR_CH_NPU_VDSP     = 9u,
    XRING_DDR_CH_MODEM        = 10u,
    XRING_DDR_CH_SENSORHUB    = 11u
};

typedef enum {
    XRING_VOTE_CTRL_XCTRLCPU      = 0,
    XRING_VOTE_CTRL_XCTRLDDR_M2_0 = 1,
    XRING_VOTE_CTRL_XCTRLDDR_M2_1 = 2,
    XRING_VOTE_CTRL_LPCTRL        = 3
} xring_vote_ctrl_t;

typedef enum {
    XRING_VOTE_M2_MAX = 0,
    XRING_VOTE_M2_MIN = 1,
    XRING_VOTE_M2_DMD = 2
} xring_vote_m2_type_t;

typedef struct {
    uint64_t phys_base;
    uint32_t mmio_size;
    uint32_t core_id;
    uint32_t reg_max;
    uint32_t reg_min;
    uint32_t reg_dmd;
    uint32_t arb_num;
    uint32_t ch_num;
} xring_vote_m2_desc_t;

typedef uint32_t (*xring_vote_rd32_fn)(void *ctx, uint32_t off);
typedef void (*xring_vote_wr32_fn)(void *ctx, uint32_t off, uint32_t val);

typedef struct {
    uint32_t ch_max[XRING_VOTE_XCTRLCPU_CH_NUM];
    uint32_t ch_min[XRING_VOTE_XCTRLCPU_CH_NUM];
    uint32_t ch_dmd[XRING_VOTE_XCTRLCPU_CH_NUM];
    uint32_t arb_max;
    uint32_t arb_min;
    uint32_t arb_dmd;
    uint32_t arb_max_winners;
    uint32_t arb_min_winners;
    uint32_t arb_dmd_winners;
    uint32_t residual_min_mask;     /* non-CH0 channels with nonzero MIN vote */
    uint32_t residual_dmd_mask;     /* non-CH0 channels with nonzero DMD vote */
    uint32_t residual_max_cap_mask; /* non-CH2 channels with nonzero < 0xFFFF MAX cap */
    uint32_t max_residual_floor_mhz;
    bool     has_residual_floor;
} xring_vote_xctrlcpu_arb_snap_t;

typedef struct {
    xring_vote_xctrlcpu_arb_snap_t arb[XRING_VOTE_XCTRLCPU_ACTIVE_ARBS];
    uint32_t residual_arb_mask; /* bit i set if arb[i].has_residual_floor */
} xring_vote_xctrlcpu_snapshot_t;

typedef struct {
    uint32_t ch_max[XRING_VOTE_XCTRLDDR_M2_1_CH_NUM];
    uint32_t ch_min[XRING_VOTE_XCTRLDDR_M2_1_CH_NUM];
    uint32_t ch_dmd[XRING_VOTE_XCTRLDDR_M2_1_CH_NUM];
    uint32_t arb_max;
    uint32_t arb_min;
    uint32_t arb_dmd;
    uint32_t arb_max_winners;
    uint32_t arb_min_winners;
    uint32_t arb_dmd_winners;
    uint32_t cur_ddr_mbps;          /* from LPIS_ACTRL 0xE1508794 & 0x7FFF */
    bool     cur_ddr_valid;
    uint32_t residual_min_mask;     /* non-CH1 channels with nonzero MIN vote */
    uint32_t residual_dmd_mask;     /* non-CH1 channels with nonzero DMD vote */
    uint32_t residual_max_cap_mask; /* non-CH1 channels with nonzero < 0xFFFF MAX cap */
    uint32_t max_residual_floor_mbps;
    bool     has_residual_floor;
} xring_vote_xctrlddr_snapshot_t;

static inline bool xring_vote_get_m2_desc(xring_vote_ctrl_t ctrl, xring_vote_m2_desc_t *out)
{
    if (out == NULL) {
        return false;
    }
    switch (ctrl) {
    case XRING_VOTE_CTRL_XCTRLCPU:
        out->phys_base = XRING_VOTE_XCTRLCPU_PHYS;
        out->mmio_size = XRING_VOTE_MMIO_SIZE;
        out->core_id   = 1u;
        out->reg_max   = 0x124u;
        out->reg_min   = 0x128u;
        out->reg_dmd   = 0x12Cu;
        out->arb_num   = 9u;
        out->ch_num    = 9u;
        return true;
    case XRING_VOTE_CTRL_XCTRLDDR_M2_0:
        out->phys_base = XRING_VOTE_XCTRLDDR_PHYS;
        out->mmio_size = XRING_VOTE_MMIO_SIZE;
        out->core_id   = 2u;
        out->reg_max   = 0x124u;
        out->reg_min   = 0x128u;
        out->reg_dmd   = 0x12Cu;
        out->arb_num   = 2u;
        out->ch_num    = 9u;
        return true;
    case XRING_VOTE_CTRL_XCTRLDDR_M2_1:
        out->phys_base = XRING_VOTE_XCTRLDDR_PHYS;
        out->mmio_size = XRING_VOTE_MMIO_SIZE;
        out->core_id   = 2u;
        out->reg_max   = 0x2A4u;
        out->reg_min   = 0x2A8u;
        out->reg_dmd   = 0x2ACu;
        out->arb_num   = 1u;
        out->ch_num    = 12u;
        return true;
    case XRING_VOTE_CTRL_LPCTRL:
        out->phys_base = XRING_VOTE_LPCTRL_PHYS;
        out->mmio_size = XRING_VOTE_MMIO_SIZE;
        out->core_id   = 3u;
        out->reg_max   = 0x124u;
        out->reg_min   = 0x128u;
        out->reg_dmd   = 0x12Cu;
        out->arb_num   = 4u;
        out->ch_num    = 9u;
        return true;
    default:
        return false;
    }
}

static inline bool xring_vote_m2_type_reg_base(
    const xring_vote_m2_desc_t *desc,
    xring_vote_m2_type_t type,
    uint32_t *out_reg_base)
{
    if (desc == NULL || out_reg_base == NULL) {
        return false;
    }
    switch (type) {
    case XRING_VOTE_M2_MAX: *out_reg_base = desc->reg_max; return true;
    case XRING_VOTE_M2_MIN: *out_reg_base = desc->reg_min; return true;
    case XRING_VOTE_M2_DMD: *out_reg_base = desc->reg_dmd; return true;
    default: return false;
    }
}

/* Compute Mode-2 per-channel register offset: reg_base + arb * 0xC0 + ch * 0x0C. */
static inline bool xring_vote_m2_ch_offset(
    xring_vote_ctrl_t ctrl,
    uint32_t arb,
    uint32_t ch,
    xring_vote_m2_type_t type,
    uint32_t *out_off)
{
    if (out_off == NULL) {
        return false;
    }
    xring_vote_m2_desc_t desc;
    uint32_t reg_base = 0u;
    if (!xring_vote_get_m2_desc(ctrl, &desc)) {
        return false;
    }
    if (!xring_vote_m2_type_reg_base(&desc, type, &reg_base)) {
        return false;
    }
    if (arb >= desc.arb_num || ch >= desc.ch_num) {
        return false;
    }
    uint32_t off = reg_base + arb * XRING_VOTE_M2_ARB_STRIDE + ch * XRING_VOTE_M2_CH_STRIDE;
    if ((off & 3u) != 0u || off + 4u > desc.mmio_size) {
        return false;
    }
    *out_off = off;
    return true;
}

/* Compute Mode-2 hardware-arbitrated result register offset: reg_base + arb * 0xC0 - 0x0C. */
static inline bool xring_vote_m2_result_offset(
    xring_vote_ctrl_t ctrl,
    uint32_t arb,
    xring_vote_m2_type_t type,
    uint32_t *out_off)
{
    if (out_off == NULL) {
        return false;
    }
    xring_vote_m2_desc_t desc;
    uint32_t reg_base = 0u;
    if (!xring_vote_get_m2_desc(ctrl, &desc)) {
        return false;
    }
    if (!xring_vote_m2_type_reg_base(&desc, type, &reg_base)) {
        return false;
    }
    if (arb >= desc.arb_num || reg_base < XRING_VOTE_M2_RESULT_BACKOFF) {
        return false;
    }
    uint32_t off = (reg_base - XRING_VOTE_M2_RESULT_BACKOFF) + arb * XRING_VOTE_M2_ARB_STRIDE;
    if ((off & 3u) != 0u || off + 4u > desc.mmio_size) {
        return false;
    }
    *out_off = off;
    return true;
}

static inline uint32_t xring_vote_m2_decode_ch_word(uint32_t raw_word)
{
    return raw_word & XRING_VOTE_M2_VAL_MASK;
}

static inline uint32_t xring_vote_m2_encode_ch_word(uint32_t freq_val)
{
    return XRING_VOTE_M2_WRITE_VALID_BIT | (freq_val & XRING_VOTE_M2_VAL_MASK);
}

/* Decode hardware-arbitrated Mode-2 result word per vote_mng_internal.h:L49-68. */
static inline bool xring_vote_m2_decode_result(
    xring_vote_ctrl_t ctrl,
    xring_vote_m2_type_t type,
    uint32_t raw_word,
    uint32_t *out_val,
    uint32_t *out_winner_mask)
{
    if (out_val == NULL) {
        return false;
    }
    xring_vote_m2_desc_t desc;
    if (!xring_vote_get_m2_desc(ctrl, &desc)) {
        return false;
    }
    if (desc.ch_num == 0u || desc.ch_num >= 31u) {
        return false;
    }
    uint32_t mask = 0u;
    switch (type) {
    case XRING_VOTE_M2_MAX:
    case XRING_VOTE_M2_MIN:
        mask = XRING_VOTE_M2_VAL_MASK;
        break;
    case XRING_VOTE_M2_DMD:
        mask = XRING_VOTE_M2_DMD_RES_MASK;
        break;
    default:
        return false;
    }
    *out_val = (raw_word >> desc.ch_num) & mask;
    if (out_winner_mask != NULL) {
        *out_winner_mask = raw_word & ((1u << desc.ch_num) - 1u);
    }
    return true;
}

/* Decode LPIS_ACTRL 0xE1508794 (SC_RSV_NS_5) current DDR Mbps. */
static inline uint32_t xring_vote_decode_lpis_ddr_mbps(uint32_t raw_reg)
{
    return raw_reg & XRING_LPIS_DDR_FREQ_MASK;
}

static inline bool xring_vote_lpis_ddr_mbps_is_plausible(uint32_t mbps)
{
    return (mbps >= XRING_DDR_MIN_OPP_MBPS) && (mbps <= XRING_DDR_MAX_OPP_MBPS);
}

static inline bool xring_vote_read_lpis_ddr_mbps(
    xring_vote_rd32_fn lpis_rd32,
    void *ctx,
    uint32_t *out_mbps)
{
    if (lpis_rd32 == NULL || out_mbps == NULL) {
        return false;
    }
    uint32_t raw = lpis_rd32(ctx, XRING_LPIS_DDR_FREQ_OFFSET);
    uint32_t mbps = xring_vote_decode_lpis_ddr_mbps(raw);
    *out_mbps = mbps;
    return xring_vote_lpis_ddr_mbps_is_plausible(mbps);
}

/*
 * Full read-only snapshot of vote_mng_xctrlcpu@0xEB010000 arb 0..6, ch 0..8.
 * Detects bootloader / firmware residual floors on non-CH0 channels and caps on non-CH2 channels.
 */
static inline bool xring_vote_sample_xctrlcpu(
    xring_vote_rd32_fn rd32,
    void *ctx,
    xring_vote_xctrlcpu_snapshot_t *snap)
{
    if (rd32 == NULL || snap == NULL) {
        return false;
    }
    snap->residual_arb_mask = 0u;
    for (uint32_t a = 0u; a < XRING_VOTE_XCTRLCPU_ACTIVE_ARBS; ++a) {
        xring_vote_xctrlcpu_arb_snap_t *as = &snap->arb[a];
        as->arb_max = 0u;
        as->arb_min = 0u;
        as->arb_dmd = 0u;
        as->arb_max_winners = 0u;
        as->arb_min_winners = 0u;
        as->arb_dmd_winners = 0u;
        as->residual_min_mask = 0u;
        as->residual_dmd_mask = 0u;
        as->residual_max_cap_mask = 0u;
        as->max_residual_floor_mhz = 0u;
        as->has_residual_floor = false;

        for (uint32_t ch = 0u; ch < XRING_VOTE_XCTRLCPU_CH_NUM; ++ch) {
            uint32_t off_max = 0u, off_min = 0u, off_dmd = 0u;
            if (!xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLCPU, a, ch, XRING_VOTE_M2_MAX, &off_max) ||
                !xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLCPU, a, ch, XRING_VOTE_M2_MIN, &off_min) ||
                !xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLCPU, a, ch, XRING_VOTE_M2_DMD, &off_dmd)) {
                return false;
            }
            uint32_t vmax = xring_vote_m2_decode_ch_word(rd32(ctx, off_max));
            uint32_t vmin = xring_vote_m2_decode_ch_word(rd32(ctx, off_min));
            uint32_t vdmd = xring_vote_m2_decode_ch_word(rd32(ctx, off_dmd));
            as->ch_max[ch] = vmax;
            as->ch_min[ch] = vmin;
            as->ch_dmd[ch] = vdmd;

            if (ch != XRING_XCTRLCPU_CH_DVFS_DMD) {
                if (vmin > 0u) {
                    as->residual_min_mask |= (1u << ch);
                    if (vmin > as->max_residual_floor_mhz) {
                        as->max_residual_floor_mhz = vmin;
                    }
                    as->has_residual_floor = true;
                }
                if (vdmd > 0u) {
                    as->residual_dmd_mask |= (1u << ch);
                    if (vdmd > as->max_residual_floor_mhz) {
                        as->max_residual_floor_mhz = vdmd;
                    }
                    as->has_residual_floor = true;
                }
            }
            if (ch != XRING_XCTRLCPU_CH_THERM_MAX && vmax > 0u && vmax < XRING_VOTE_M2_VAL_MASK) {
                as->residual_max_cap_mask |= (1u << ch);
            }
        }

        uint32_t res_max_off = 0u, res_min_off = 0u, res_dmd_off = 0u;
        if (!xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLCPU, a, XRING_VOTE_M2_MAX, &res_max_off) ||
            !xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLCPU, a, XRING_VOTE_M2_MIN, &res_min_off) ||
            !xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLCPU, a, XRING_VOTE_M2_DMD, &res_dmd_off)) {
            return false;
        }
        (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLCPU, XRING_VOTE_M2_MAX,
                                          rd32(ctx, res_max_off), &as->arb_max, &as->arb_max_winners);
        (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLCPU, XRING_VOTE_M2_MIN,
                                          rd32(ctx, res_min_off), &as->arb_min, &as->arb_min_winners);
        (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLCPU, XRING_VOTE_M2_DMD,
                                          rd32(ctx, res_dmd_off), &as->arb_dmd, &as->arb_dmd_winners);

        if (as->has_residual_floor) {
            snap->residual_arb_mask |= (1u << a);
        }
    }
    return true;
}

/*
 * Full read-only snapshot of vote_mng_xctrlddr@0xC0003000 m2_arbiter1 (arb 0, ch 0..11),
 * plus optional LPIS_ACTRL 0xE1508794 current DDR Mbps readback.
 */
static inline bool xring_vote_sample_xctrlddr(
    xring_vote_rd32_fn ddr_rd32,
    void *ddr_ctx,
    xring_vote_rd32_fn lpis_rd32,
    void *lpis_ctx,
    xring_vote_xctrlddr_snapshot_t *snap)
{
    if (ddr_rd32 == NULL || snap == NULL) {
        return false;
    }
    snap->arb_max = 0u;
    snap->arb_min = 0u;
    snap->arb_dmd = 0u;
    snap->arb_max_winners = 0u;
    snap->arb_min_winners = 0u;
    snap->arb_dmd_winners = 0u;
    snap->cur_ddr_mbps = 0u;
    snap->cur_ddr_valid = false;
    snap->residual_min_mask = 0u;
    snap->residual_dmd_mask = 0u;
    snap->residual_max_cap_mask = 0u;
    snap->max_residual_floor_mbps = 0u;
    snap->has_residual_floor = false;

    for (uint32_t ch = 0u; ch < XRING_VOTE_XCTRLDDR_M2_1_CH_NUM; ++ch) {
        uint32_t off_max = 0u, off_min = 0u, off_dmd = 0u;
        if (!xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, ch, XRING_VOTE_M2_MAX, &off_max) ||
            !xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, ch, XRING_VOTE_M2_MIN, &off_min) ||
            !xring_vote_m2_ch_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, ch, XRING_VOTE_M2_DMD, &off_dmd)) {
            return false;
        }
        uint32_t vmax = xring_vote_m2_decode_ch_word(ddr_rd32(ddr_ctx, off_max));
        uint32_t vmin = xring_vote_m2_decode_ch_word(ddr_rd32(ddr_ctx, off_min));
        uint32_t vdmd = xring_vote_m2_decode_ch_word(ddr_rd32(ddr_ctx, off_dmd));
        snap->ch_max[ch] = vmax;
        snap->ch_min[ch] = vmin;
        snap->ch_dmd[ch] = vdmd;

        if (ch != XRING_DDR_CH_KERNEL) {
            if (vmin > 0u) {
                snap->residual_min_mask |= (1u << ch);
                if (vmin > snap->max_residual_floor_mbps) {
                    snap->max_residual_floor_mbps = vmin;
                }
                snap->has_residual_floor = true;
            }
            if (vdmd > 0u) {
                snap->residual_dmd_mask |= (1u << ch);
                if (vdmd > snap->max_residual_floor_mbps) {
                    snap->max_residual_floor_mbps = vdmd;
                }
                snap->has_residual_floor = true;
            }
            if (vmax > 0u && vmax < XRING_VOTE_M2_VAL_MASK) {
                snap->residual_max_cap_mask |= (1u << ch);
            }
        }
    }

    uint32_t res_max_off = 0u, res_min_off = 0u, res_dmd_off = 0u;
    if (!xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, XRING_VOTE_M2_MAX, &res_max_off) ||
        !xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, XRING_VOTE_M2_MIN, &res_min_off) ||
        !xring_vote_m2_result_offset(XRING_VOTE_CTRL_XCTRLDDR_M2_1, 0u, XRING_VOTE_M2_DMD, &res_dmd_off)) {
        return false;
    }
    (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLDDR_M2_1, XRING_VOTE_M2_MAX,
                                      ddr_rd32(ddr_ctx, res_max_off), &snap->arb_max, &snap->arb_max_winners);
    (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLDDR_M2_1, XRING_VOTE_M2_MIN,
                                      ddr_rd32(ddr_ctx, res_min_off), &snap->arb_min, &snap->arb_min_winners);
    (void)xring_vote_m2_decode_result(XRING_VOTE_CTRL_XCTRLDDR_M2_1, XRING_VOTE_M2_DMD,
                                      ddr_rd32(ddr_ctx, res_dmd_off), &snap->arb_dmd, &snap->arb_dmd_winners);

    if (lpis_rd32 != NULL) {
        snap->cur_ddr_valid = xring_vote_read_lpis_ddr_mbps(lpis_rd32, lpis_ctx, &snap->cur_ddr_mbps);
    }
    return true;
}

/*
 * HARD WRITE-CHANNEL WHITELIST FENCE (04-power-management-audit.md §5.2):
 *   - vote_mng_xctrlcpu@0xEB010000:
 *       ONLY arb 0..6 AND ((ch == 0 && type == DMD) OR (ch == 2 && type == MAX)).
 *       Hard-rejects CH1 (vbat_drop), CH3..8, wrong vote types, and arb >= 7.
 *   - vote_mng_xctrlddr@0xC0003000 (m2_arbiter1):
 *       ONLY arb == 0 AND ch == 1 (DDR_DVFS_HW_VOTE_KERNEL).
 *       Allows MIN/DMD in [0..9600].
 *       For MAX: NEVER allows clamping below ddr_safe_ceiling_mbps (defaults to 9600 if 0).
 *       Hard-rejects CH0 (TEMPERATURE), CH5 (DPU), CH2..4, CH6..11.
 *   - vote_mng_xctrlddr (m2_arbiter0) and vote_mng_lpctrl:
 *       Read-only; ALL writes unconditionally rejected.
 */
static inline bool xring_vote_write_is_allowed(
    xring_vote_ctrl_t ctrl,
    uint32_t arb,
    uint32_t ch,
    xring_vote_m2_type_t type,
    uint32_t val,
    uint32_t ddr_safe_ceiling_mbps)
{
    if (val > XRING_VOTE_M2_VAL_MASK) {
        return false;
    }

    switch (ctrl) {
    case XRING_VOTE_CTRL_XCTRLCPU:
        if (arb >= XRING_VOTE_XCTRLCPU_ACTIVE_ARBS) {
            return false;
        }
        if (ch == XRING_XCTRLCPU_CH_DVFS_DMD && type == XRING_VOTE_M2_DMD) {
            return true;
        }
        if (ch == XRING_XCTRLCPU_CH_THERM_MAX && type == XRING_VOTE_M2_MAX) {
            return true;
        }
        return false;

    case XRING_VOTE_CTRL_XCTRLDDR_M2_1:
        if (arb != 0u || ch != XRING_DDR_CH_KERNEL) {
            return false;
        }
        if (type == XRING_VOTE_M2_MIN || type == XRING_VOTE_M2_DMD) {
            return val <= XRING_DDR_MAX_OPP_MBPS;
        }
        if (type == XRING_VOTE_M2_MAX) {
            uint32_t ceiling = (ddr_safe_ceiling_mbps == 0u) ? XRING_DDR_MAX_OPP_MBPS : ddr_safe_ceiling_mbps;
            if (ceiling < XRING_DDR_MIN_OPP_MBPS || ceiling > XRING_DDR_MAX_OPP_MBPS) {
                return false;
            }
            return val >= ceiling;
        }
        return false;

    case XRING_VOTE_CTRL_XCTRLDDR_M2_0:
    case XRING_VOTE_CTRL_LPCTRL:
    default:
        return false;
    }
}

/* Fenced Mode-2 write: enforces whitelist fence BEFORE invoking wr32. */
static inline bool xring_vote_fenced_write32(
    xring_vote_wr32_fn wr32,
    void *ctx,
    xring_vote_ctrl_t ctrl,
    uint32_t arb,
    uint32_t ch,
    xring_vote_m2_type_t type,
    uint32_t val,
    uint32_t ddr_safe_ceiling_mbps,
    uint32_t *out_off,
    uint32_t *out_word)
{
    if (wr32 == NULL) {
        return false;
    }
    if (!xring_vote_write_is_allowed(ctrl, arb, ch, type, val, ddr_safe_ceiling_mbps)) {
        return false;
    }
    uint32_t off = 0u;
    if (!xring_vote_m2_ch_offset(ctrl, arb, ch, type, &off)) {
        return false;
    }
    uint32_t word = xring_vote_m2_encode_ch_word(val);
    wr32(ctx, off, word);
    if (out_off != NULL) {
        *out_off = off;
    }
    if (out_word != NULL) {
        *out_word = word;
    }
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_VOTE_READBACK_CORE_H */
