/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringTsensCore.h — Freestanding C11 XRING O1 Read-Only 22-Channel Tsensor Core
 *
 * Verified strictly against primary hardware sources and audit report:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/04-power-management-audit.md (§2.2, §5.1 P0-1, §5.2, §5.3)
 *   - references/violin-v-oss/platform/O1/tsensorc.h (L9-39):
 *       TSENSORC_DTS_SENSOR1_MSG..22_MSG = 0x0000..0x0054, TSENSORC_MONITOR_MSG0 = 0x0200
 *       MAX_TEMP_MSG_SHIFT = 0, MIN_TEMP_MSG_SHIFT = 15
 *   - references/violin-v-oss/platform/O1/common/tsens/tsens_id.h (L14-58):
 *       22 channels (0..21) and subsystem channel assignments
 *   - references/violin-v-oss/xring-dts/O1/soc/xring_o1_thermal.dtsi (L13-22, L304-572):
 *       tsensor@0xEB008000 size 0x4000, sensor-num = 22, exact thermal-zone mapping
 *   - xring-modules/drivers/thermal/xr_tsens_v1_0.c (L11-68):
 *       TSENS_VENDOR_OFFSET = 0x2000 (NS read-only window 0xEB00A000..0xEB00A2FF)
 *       TSENS_MSG_FAULTN_BIT = 31 (1 = valid, 0 = fault/powered-off)
 *       TSENS_MSG_SHIFT = 14, TSENS_MSG_BITS = 9 (signed two's-complement degC)
 *
 * HARD SECURITY FENCE:
 *   NS-EL1 MUST ONLY map and read 0xEB00A000..0xEB00A2FF (offsets 0x2000..0x22FC).
 *   Any offset < 0x2000 (controller config space 0xEB008000..0xEB009FFF), unaligned
 *   offset, or offset >= 0x2300 is unconditionally rejected before MMIO access.
 */
#ifndef XRING_TSENS_CORE_H
#define XRING_TSENS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_TSENS_BASE_PHYS          0xEB008000ULL
#define XRING_TSENS_FULL_SIZE          0x00004000u
#define XRING_TSENS_VENDOR_OFFSET      0x00002000u
#define XRING_TSENS_RO_PHYS            0xEB00A000ULL
#define XRING_TSENS_RO_SIZE            0x00000300u
#define XRING_TSENS_RO_END_OFFSET      (XRING_TSENS_VENDOR_OFFSET + XRING_TSENS_RO_SIZE) /* 0x2300 */

#define XRING_TSENS_CH_COUNT           22u
#define XRING_TSENS_MSG_RO_BASE        0x0000u
#define XRING_TSENS_FAULTN_RO_OFFSET   0x0058u
#define XRING_TSENS_MMSG_RO_OFFSET     0x0200u
#define XRING_TSENS_MMSG_FULL_OFFSET   (XRING_TSENS_VENDOR_OFFSET + XRING_TSENS_MMSG_RO_OFFSET) /* 0x2200 */

#define XRING_TSENS_MSG_FAULTN_BIT     31u
#define XRING_TSENS_MSG_FAULTN_MASK    (1u << XRING_TSENS_MSG_FAULTN_BIT)
#define XRING_TSENS_MSG_TEMP_SHIFT     14u
#define XRING_TSENS_MSG_TEMP_BITS      9u
#define XRING_TSENS_MSG_TEMP_MASK      0x1FFu
#define XRING_TSENS_MSG_SIGN_BIT       0x100u

#define XRING_TSENS_MMSG_MAX_SHIFT     0u
#define XRING_TSENS_MMSG_MIN_SHIFT     15u

#define XRING_TSENS_PLAUSIBLE_MIN_C    (-40)
#define XRING_TSENS_PLAUSIBLE_MAX_C    (125)
#define XRING_TSENS_TEMP_INVALID       (-2147483647 - 1) /* INT32_MIN */

/* Exact 22-channel IDs from tsens_id.h / xring_o1_thermal.dtsi */
enum {
    XRING_TSENS_CH_CPU_CRG     = 0u,  /* cpu-crg (CPUL / A520) */
    XRING_TSENS_CH_CPU_8       = 1u,  /* cpu-8   (CPUB / X925) */
    XRING_TSENS_CH_CPU_9       = 2u,  /* cpu-9   (CPUB / X925) */
    XRING_TSENS_CH_CPU_5       = 3u,  /* cpu-5   (CPUM / A725H) */
    XRING_TSENS_CH_CPU_3       = 4u,  /* cpu-3   (CPUMLP / A725L) */
    XRING_TSENS_CH_CPU_CCW_0   = 5u,  /* cpu-ccw-0 (L3) */
    XRING_TSENS_CH_CPU_TOP     = 6u,  /* cpu-top */
    XRING_TSENS_CH_MEDIA2_SS_0 = 7u,  /* media2-ss-0 */
    XRING_TSENS_CH_MEDIA1_SS_0 = 8u,  /* media1-ss-0 */
    XRING_TSENS_CH_MEDIA1_DP_0 = 9u,  /* media1-dp-0 */
    XRING_TSENS_CH_NPU_CRG     = 10u, /* npu-crg */
    XRING_TSENS_CH_CPU_CCW_1   = 11u, /* cpu-ccw-1 (L3) */
    XRING_TSENS_CH_CPU_6       = 12u, /* cpu-6   (CPUM / A725H) */
    XRING_TSENS_CH_NPU_SS_0    = 13u, /* npu-ss-0 */
    XRING_TSENS_CH_NPU_SS_1    = 14u, /* npu-ss-1 */
    XRING_TSENS_CH_NPU_SS_2    = 15u, /* npu-ss-2 */
    XRING_TSENS_CH_GPU_CRG     = 16u, /* gpu-crg */
    XRING_TSENS_CH_PERI_SS     = 17u, /* peri-ss */
    XRING_TSENS_CH_GPU_SS_0    = 18u, /* gpu-ss-0 */
    XRING_TSENS_CH_GPU_SS_1    = 19u, /* gpu-ss-1 */
    XRING_TSENS_CH_GPU_SS_2    = 20u, /* gpu-ss-2 */
    XRING_TSENS_CH_GPU_SS_3    = 21u  /* gpu-ss-3 */
};

/* Exact domain bitmasks matching xring_o1_thermal.dtsi & tsens_id.h */
#define XRING_TSENS_BIT(ch)            (1u << (ch))

#define XRING_TSENS_MASK_CPU0_A520     XRING_TSENS_BIT(XRING_TSENS_CH_CPU_CRG)
#define XRING_TSENS_MASK_CPU1_A725L    XRING_TSENS_BIT(XRING_TSENS_CH_CPU_3)
#define XRING_TSENS_MASK_CPU2_A725H    (XRING_TSENS_BIT(XRING_TSENS_CH_CPU_5) | XRING_TSENS_BIT(XRING_TSENS_CH_CPU_6))
#define XRING_TSENS_MASK_CPU3_X925     (XRING_TSENS_BIT(XRING_TSENS_CH_CPU_8) | XRING_TSENS_BIT(XRING_TSENS_CH_CPU_9))
#define XRING_TSENS_MASK_L3_TOP        (XRING_TSENS_BIT(XRING_TSENS_CH_CPU_CCW_0) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_CPU_TOP) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_CPU_CCW_1))

/* CPU (9 channels): ch 0,1,2,3,4,5,6,11,12 */
#define XRING_TSENS_MASK_CPU           (XRING_TSENS_MASK_CPU0_A520 | XRING_TSENS_MASK_CPU1_A725L | \
                                        XRING_TSENS_MASK_CPU2_A725H | XRING_TSENS_MASK_CPU3_X925 | \
                                        XRING_TSENS_MASK_L3_TOP)
/* GPU (5 channels): ch 16,18,19,20,21 */
#define XRING_TSENS_MASK_GPU           (XRING_TSENS_BIT(XRING_TSENS_CH_GPU_CRG) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_GPU_SS_0) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_GPU_SS_1) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_GPU_SS_2) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_GPU_SS_3))
/* Media (3 channels): ch 7,8,9 */
#define XRING_TSENS_MASK_MEDIA         (XRING_TSENS_BIT(XRING_TSENS_CH_MEDIA2_SS_0) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_MEDIA1_SS_0) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_MEDIA1_DP_0))
/* NPU (4 channels): ch 10,13,14,15 */
#define XRING_TSENS_MASK_NPU           (XRING_TSENS_BIT(XRING_TSENS_CH_NPU_CRG) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_NPU_SS_0) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_NPU_SS_1) | \
                                        XRING_TSENS_BIT(XRING_TSENS_CH_NPU_SS_2))
/* Peri (1 channel): ch 17 */
#define XRING_TSENS_MASK_PERI          XRING_TSENS_BIT(XRING_TSENS_CH_PERI_SS)
#define XRING_TSENS_MASK_ALL           ((1u << XRING_TSENS_CH_COUNT) - 1u)

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert((XRING_TSENS_MASK_CPU | XRING_TSENS_MASK_GPU | XRING_TSENS_MASK_MEDIA |
                XRING_TSENS_MASK_NPU | XRING_TSENS_MASK_PERI) == XRING_TSENS_MASK_ALL,
               "Tsensor domain masks must partition all 22 channels");
_Static_assert((XRING_TSENS_MASK_CPU & XRING_TSENS_MASK_GPU) == 0u &&
               (XRING_TSENS_MASK_CPU & XRING_TSENS_MASK_MEDIA) == 0u &&
               (XRING_TSENS_MASK_CPU & XRING_TSENS_MASK_NPU) == 0u &&
               (XRING_TSENS_MASK_CPU & XRING_TSENS_MASK_PERI) == 0u &&
               (XRING_TSENS_MASK_GPU & XRING_TSENS_MASK_MEDIA) == 0u &&
               (XRING_TSENS_MASK_GPU & XRING_TSENS_MASK_NPU) == 0u &&
               (XRING_TSENS_MASK_GPU & XRING_TSENS_MASK_PERI) == 0u &&
               (XRING_TSENS_MASK_MEDIA & XRING_TSENS_MASK_NPU) == 0u &&
               (XRING_TSENS_MASK_MEDIA & XRING_TSENS_MASK_PERI) == 0u &&
               (XRING_TSENS_MASK_NPU & XRING_TSENS_MASK_PERI) == 0u,
               "Tsensor domain masks must be pairwise disjoint");
#endif

/* Callback reads a 32-bit register at offset ro_off (0x000..0x2FC) relative to 0xEB00A000. */
typedef uint32_t (*xring_tsens_rd32_fn)(void *ctx, uint32_t ro_off);

typedef struct {
    int32_t  ch_temp_c[XRING_TSENS_CH_COUNT];
    uint32_t valid_mask;        /* bit31 == 1 AND within [-40, +125] degC */
    uint32_t fault_mask;        /* bit31 == 0 (fault / powered-off) */
    uint32_t implausible_mask;  /* bit31 == 1 BUT outside [-40, +125] degC */
    uint32_t valid_count;

    int32_t  cpu_max_c;
    int32_t  gpu_max_c;
    int32_t  media_max_c;
    int32_t  npu_max_c;
    int32_t  peri_c;
    int32_t  cpu_cluster_max_c[4]; /* 0=A520, 1=A725L, 2=A725H, 3=X925 */
    int32_t  l3_max_c;

    int32_t  soc_max_c;
    int32_t  soc_min_c;

    /* Global hardware monitor register 0xEB00A200 cross-check */
    int32_t  hw_max_c;
    int32_t  hw_min_c;
    bool     hw_mmsg_plausible;
    bool     mmsg_mismatch;
} xring_tsens_snapshot_t;

static inline bool xring_tsens_full_offset_is_safe(uint32_t full_off)
{
    if (full_off < XRING_TSENS_VENDOR_OFFSET) {
        return false;
    }
    if ((full_off & 3u) != 0u) {
        return false;
    }
    if (full_off > (XRING_TSENS_RO_END_OFFSET - 4u)) {
        return false;
    }
    return true;
}

static inline bool xring_tsens_ro_offset_is_safe(uint32_t ro_off)
{
    if ((ro_off & 3u) != 0u) {
        return false;
    }
    if (ro_off > (XRING_TSENS_RO_SIZE - 4u)) {
        return false;
    }
    return true;
}

static inline bool xring_tsens_phys_addr_is_safe(uint64_t phys_addr)
{
    if (phys_addr < XRING_TSENS_RO_PHYS) {
        return false;
    }
    if ((phys_addr & 3ULL) != 0ULL) {
        return false;
    }
    if (phys_addr > (XRING_TSENS_RO_PHYS + (uint64_t)XRING_TSENS_RO_SIZE - 4ULL)) {
        return false;
    }
    return true;
}

static inline bool xring_tsens_channel_full_offset(uint32_t ch, uint32_t *out_full_off)
{
    if (out_full_off == NULL || ch >= XRING_TSENS_CH_COUNT) {
        return false;
    }
    *out_full_off = XRING_TSENS_VENDOR_OFFSET + (ch << 2);
    return true;
}

/*
 * Fenced MMIO read taking full tsensor block offset (0x2000..0x22FC).
 * Hard-rejects any offset into 0xEB008000..0xEB009FFF, unaligned, or >= 0x2300,
 * and translates safe offsets to 0x000..0x2FC relative to the 0xEB00A000 mapping.
 */
static inline bool xring_tsens_fenced_read32(
    xring_tsens_rd32_fn rd32,
    void *ctx,
    uint32_t full_off,
    uint32_t *out_val)
{
    if (rd32 == NULL || out_val == NULL) {
        return false;
    }
    if (!xring_tsens_full_offset_is_safe(full_off)) {
        *out_val = 0u;
        return false;
    }
    *out_val = rd32(ctx, full_off - XRING_TSENS_VENDOR_OFFSET);
    return true;
}

/* UB-free 9-bit signed two's-complement sign extension (-256..+255 degC). */
static inline int32_t xring_tsens_sign_extend_9bit(uint32_t raw9)
{
    uint32_t v = raw9 & XRING_TSENS_MSG_TEMP_MASK;
    return (v & XRING_TSENS_MSG_SIGN_BIT) ? ((int32_t)v - 512) : (int32_t)v;
}

static inline bool xring_tsens_temp_is_plausible(int32_t temp_c)
{
    return (temp_c >= XRING_TSENS_PLAUSIBLE_MIN_C) &&
           (temp_c <= XRING_TSENS_PLAUSIBLE_MAX_C);
}

/* Raw decoder matching xr_tsens_v1_0.c: checks bit 31 valid, returns full 9-bit signed range (-256..+255). */
static inline bool xring_tsens_decode_channel_raw(uint32_t reg_val, int32_t *out_temp_c)
{
    if (out_temp_c == NULL) {
        return false;
    }
    if ((reg_val & XRING_TSENS_MSG_FAULTN_MASK) == 0u) {
        *out_temp_c = XRING_TSENS_TEMP_INVALID;
        return false;
    }
    *out_temp_c = xring_tsens_sign_extend_9bit(reg_val >> XRING_TSENS_MSG_TEMP_SHIFT);
    return true;
}

/* Plausibility-filtered channel decoder: requires bit 31 == 1 AND temp in [-40, +125] degC. */
static inline bool xring_tsens_decode_channel(uint32_t reg_val, int32_t *out_temp_c)
{
    if (out_temp_c == NULL) {
        return false;
    }
    int32_t t = XRING_TSENS_TEMP_INVALID;
    if (!xring_tsens_decode_channel_raw(reg_val, &t)) {
        *out_temp_c = XRING_TSENS_TEMP_INVALID;
        return false;
    }
    if (!xring_tsens_temp_is_plausible(t)) {
        *out_temp_c = XRING_TSENS_TEMP_INVALID;
        return false;
    }
    *out_temp_c = t;
    return true;
}

/* Decode 0xEB00A200 (TSENS_MMSG_REG_OFFSET): MAX bits [8:0], MIN bits [23:15]. */
static inline bool xring_tsens_decode_mmsg(
    uint32_t reg_val,
    int32_t *out_max_c,
    int32_t *out_min_c)
{
    if (out_max_c == NULL || out_min_c == NULL) {
        return false;
    }
    int32_t tmax = xring_tsens_sign_extend_9bit(reg_val >> XRING_TSENS_MMSG_MAX_SHIFT);
    int32_t tmin = xring_tsens_sign_extend_9bit(reg_val >> XRING_TSENS_MMSG_MIN_SHIFT);
    *out_max_c = tmax;
    *out_min_c = tmin;
    return xring_tsens_temp_is_plausible(tmax) &&
           xring_tsens_temp_is_plausible(tmin) &&
           (tmin <= tmax);
}

static inline int32_t xring_tsens_max_over_mask(
    const int32_t ch_temp_c[XRING_TSENS_CH_COUNT],
    uint32_t valid_mask,
    uint32_t domain_mask)
{
    uint32_t active = valid_mask & domain_mask;
    int32_t best = XRING_TSENS_TEMP_INVALID;
    for (uint32_t ch = 0u; ch < XRING_TSENS_CH_COUNT; ++ch) {
        if ((active & XRING_TSENS_BIT(ch)) != 0u) {
            int32_t t = ch_temp_c[ch];
            if (best == XRING_TSENS_TEMP_INVALID || t > best) {
                best = t;
            }
        }
    }
    return best;
}

static inline void xring_tsens_snapshot_reset(xring_tsens_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < XRING_TSENS_CH_COUNT; ++i) {
        snap->ch_temp_c[i] = XRING_TSENS_TEMP_INVALID;
    }
    snap->valid_mask = 0u;
    snap->fault_mask = 0u;
    snap->implausible_mask = 0u;
    snap->valid_count = 0u;

    snap->cpu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->gpu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->media_max_c = XRING_TSENS_TEMP_INVALID;
    snap->npu_max_c = XRING_TSENS_TEMP_INVALID;
    snap->peri_c = XRING_TSENS_TEMP_INVALID;
    for (uint32_t c = 0u; c < 4u; ++c) {
        snap->cpu_cluster_max_c[c] = XRING_TSENS_TEMP_INVALID;
    }
    snap->l3_max_c = XRING_TSENS_TEMP_INVALID;

    snap->soc_max_c = XRING_TSENS_TEMP_INVALID;
    snap->soc_min_c = XRING_TSENS_TEMP_INVALID;
    snap->hw_max_c = XRING_TSENS_TEMP_INVALID;
    snap->hw_min_c = XRING_TSENS_TEMP_INVALID;
    snap->hw_mmsg_plausible = false;
    snap->mmsg_mismatch = false;
}

/*
 * Sample all 22 channels plus global MAX/MIN register (0xEB00A200) strictly
 * through the fenced NS-EL1 vendor window reader.
 * Returns number of valid plausible channels (0..22).
 */
static inline uint32_t xring_tsens_sample_all(
    xring_tsens_rd32_fn rd32,
    void *ctx,
    xring_tsens_snapshot_t *snap)
{
    if (snap == NULL) {
        return 0u;
    }
    xring_tsens_snapshot_reset(snap);
    if (rd32 == NULL) {
        return 0u;
    }

    for (uint32_t ch = 0u; ch < XRING_TSENS_CH_COUNT; ++ch) {
        uint32_t full_off = 0u;
        uint32_t reg_val = 0u;
        if (!xring_tsens_channel_full_offset(ch, &full_off)) {
            continue;
        }
        if (!xring_tsens_fenced_read32(rd32, ctx, full_off, &reg_val)) {
            snap->fault_mask |= XRING_TSENS_BIT(ch);
            continue;
        }
        int32_t raw_c = XRING_TSENS_TEMP_INVALID;
        if (!xring_tsens_decode_channel_raw(reg_val, &raw_c)) {
            snap->fault_mask |= XRING_TSENS_BIT(ch);
            continue;
        }
        if (!xring_tsens_temp_is_plausible(raw_c)) {
            snap->implausible_mask |= XRING_TSENS_BIT(ch);
            continue;
        }

        snap->ch_temp_c[ch] = raw_c;
        snap->valid_mask |= XRING_TSENS_BIT(ch);
        snap->valid_count++;

        if (snap->soc_max_c == XRING_TSENS_TEMP_INVALID || raw_c > snap->soc_max_c) {
            snap->soc_max_c = raw_c;
        }
        if (snap->soc_min_c == XRING_TSENS_TEMP_INVALID || raw_c < snap->soc_min_c) {
            snap->soc_min_c = raw_c;
        }
    }

    snap->cpu_max_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_CPU);
    snap->gpu_max_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_GPU);
    snap->media_max_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_MEDIA);
    snap->npu_max_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_NPU);
    snap->peri_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_PERI);

    snap->cpu_cluster_max_c[0] = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_CPU0_A520);
    snap->cpu_cluster_max_c[1] = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_CPU1_A725L);
    snap->cpu_cluster_max_c[2] = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_CPU2_A725H);
    snap->cpu_cluster_max_c[3] = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_CPU3_X925);
    snap->l3_max_c = xring_tsens_max_over_mask(snap->ch_temp_c, snap->valid_mask, XRING_TSENS_MASK_L3_TOP);

    uint32_t mmsg_val = 0u;
    if (xring_tsens_fenced_read32(rd32, ctx, XRING_TSENS_MMSG_FULL_OFFSET, &mmsg_val)) {
        snap->hw_mmsg_plausible = xring_tsens_decode_mmsg(mmsg_val, &snap->hw_max_c, &snap->hw_min_c);
        if (snap->valid_count > 0u) {
            if (!snap->hw_mmsg_plausible ||
                snap->hw_max_c != snap->soc_max_c ||
                snap->hw_min_c != snap->soc_min_c) {
                snap->mmsg_mismatch = true;
            }
        }
    }

    return snap->valid_count;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_TSENS_CORE_H */
