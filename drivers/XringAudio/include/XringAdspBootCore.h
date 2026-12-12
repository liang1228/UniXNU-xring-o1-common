/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAdspBootCore.h — Pure C11 Freestanding XRING O1 ADSP Carveout Validator,
 *                       vote_mng@0xE0106000 ch2 (ASP_ID=16), and LPIS_ACTRL@0xE1508000
 *                       Power-On / Boot / Shutdown State Machine.
 *
 * Verified verbatim against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.1, §2.3, §2.4, §4.2, §4.4, §5.2)
 *   - references/violin-v-oss/platform/O1/asic/memory_layout.h
 *   - references/violin-v-oss/platform/O1/lpis_actrl.h
 *   - references/violin-v-oss/platform/O1/ip_regulator_define.h
 *   - references/violin-v-oss/xring-modules/drivers/audio/adsp/adsp_boot_driver.{h,c}
 *   - references/violin-v-oss/xring-modules/drivers/audio/common/fk-audio-memlayout.{h,c}
 *   - references/violin-v-oss/xring-modules/drivers/vote_mng/{vote_mng.c,vote_mng_hal.c,vote_mng_internal.h}
 *   - references/violin-v-oss/xring-modules/drivers/regulator/xr_ip_regulator_core.c (lines 506-588)
 *   - outputs/device-baseline-20261124/running-fdt.dts (vote_mng@e0106000, reserved-memory)
 *
 * Hard Security Fences:
 *   - RED-3: Never access AUDIF@0xE1310000 / AUDIO_CRG before AUDSYS_POWER_STATE is powered on.
 *   - RED-4: Hard-reject ANY DMA physical address >= 0x100000000 (Bank 1 XNU RAM) or outside
 *            the verified Bank-0 carveout windows; zero 32-bit address truncation.
 *   - Note on vote_mng@0xE0106000 Mode-1 register map (verified from vote_mng.c:167-172 +
 *     vote_mng_hal.c:36-103): en is at +0x00 (bit 1u<<ch), ack is at +0x04 (bit 1u<<ch),
 *     and msg[0..3] for channel ch live at +0x18 + ch*0x10 + i*4 (+0x38..+0x44 for ch2).
 */
#ifndef XRING_ADSP_BOOT_CORE_H
#define XRING_ADSP_BOOT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Bank-0 32-bit Physical Carveout Map (running-fdt.dts + memory_layout.h) ---- */
#define XRING_ADSP_DMA_32BIT_LIMIT       0x100000000ULL /* Hard Bank-1 ceiling (4 GiB) */

#define XRING_ADSP_IMG_SRC_BASE          0x41680000ULL  /* rsv_mem_adsp_image@41680000 (10 MiB) */
#define XRING_ADSP_IMG_SRC_SIZE          0x00A00000ULL
#define XRING_ADSP_IMG_SRC_END           (XRING_ADSP_IMG_SRC_BASE + XRING_ADSP_IMG_SRC_SIZE)

#define XRING_ADSP_RUN_MEM_BASE          0x47D80000ULL  /* XR_ADSP_RUN_MEM_BASE_LOW (20 MiB) */
#define XRING_ADSP_RUN_MEM_SIZE          0x01400000ULL
#define XRING_ADSP_RUN_MEM_END           (XRING_ADSP_RUN_MEM_BASE + XRING_ADSP_RUN_MEM_SIZE)

#define XRING_ADSP_STATIC_SHARE_BASE     0x49180000ULL  /* XR_ADSP_SHARE_MEM_BASE_LOW (2 MiB) */
#define XRING_ADSP_STATIC_SHARE_SIZE     0x00200000ULL
#define XRING_ADSP_STATIC_SHARE_END      (XRING_ADSP_STATIC_SHARE_BASE + XRING_ADSP_STATIC_SHARE_SIZE)

/* Static share sub-partitions (fk-audio-memlayout.{h,c}) */
#define XRING_ADSP_CAL_MEM_BASE          XRING_ADSP_STATIC_SHARE_BASE /* 0x49180000 */
#define XRING_ADSP_CAL_MEM_SIZE          0x00100000ULL                /* 1 MiB */
#define XRING_ADSP_MBX_MEM_BASE          (XRING_ADSP_CAL_MEM_BASE + XRING_ADSP_CAL_MEM_SIZE) /* 0x49280000 */
#define XRING_ADSP_MBX_MEM_SIZE          0x00004000ULL                /* 16 KiB */
#define XRING_ADSP_USB_MEM_BASE          (XRING_ADSP_MBX_MEM_BASE + XRING_ADSP_MBX_MEM_SIZE) /* 0x49284000 */
#define XRING_ADSP_USB_MEM_SIZE          0x00002800ULL                /* 10 KiB */
#define XRING_ADSP_KWS_MEM_BASE          (XRING_ADSP_USB_MEM_BASE + XRING_ADSP_USB_MEM_SIZE) /* 0x49286800 */
#define XRING_ADSP_KWS_MEM_SIZE          0x0004B000ULL                /* 300 KiB */
#define XRING_ADSP_LOG_MEM_BASE          (XRING_ADSP_KWS_MEM_BASE + XRING_ADSP_KWS_MEM_SIZE) /* 0x492D1800 */
#define XRING_ADSP_LOG_MEM_SIZE          0x00020000ULL                /* 128 KiB */
#define XRING_ADSP_MMAP_OFF_BASE         (XRING_ADSP_LOG_MEM_BASE + XRING_ADSP_LOG_MEM_SIZE) /* 0x492F1800 */
#define XRING_ADSP_MMAP_OFF_SIZE         0x00000020ULL                /* 32 B */

/* Dynamic PCM CMA pool (XR_BL2_MEM_BASE_LOW + XR_CMA_MEM_SIZE = 108 MiB) */
#define XRING_ADSP_CMA_PCM_BASE          0x5F800000ULL
#define XRING_ADSP_CMA_PCM_SIZE          0x06C00000ULL
#define XRING_ADSP_CMA_PCM_END           (XRING_ADSP_CMA_PCM_BASE + XRING_ADSP_CMA_PCM_SIZE) /* 0x66400000 */

/* ---- vote_mng@0xE0106000 (m1_arbiter_lpctrl ch2, ASP_ID=16) ---- */
#define XRING_VOTE_MNG_LPCTRL_BASE       0xE0106000ULL
#define XRING_VOTE_MNG_LPCTRL_SIZE       0x00001000ULL
#define XRING_VOTE_MNG_M1_EN_OFF         0x0000u
#define XRING_VOTE_MNG_M1_ACK_OFF        0x0004u
#define XRING_VOTE_MNG_M1_MSG_BASE_OFF   0x0018u
#define XRING_VOTE_MNG_M1_MSG_STRIDE     0x0010u
#define XRING_VOTE_MNG_M1_ARB_NUM        8u
#define XRING_VOTE_MNG_M1_MSG_WORDS      4u
#define XRING_VOTE_MNG_ASP_CH            2u
#define XRING_VOTE_MNG_ASP_ID            16u /* ASP_ID in ip_regulator_define.h */
#define XRING_VOTE_MNG_MEDIA_POWER_OFF   0u
#define XRING_VOTE_MNG_MEDIA_POWER_ON    1u
#define XRING_VOTE_MNG_MSG_PAD           0x000000FFu
#define XRING_VOTE_MNG_DEFAULT_POLLS     30000u

static inline uint32_t xring_vote_mng_m1_msg_off(uint32_t ch, uint32_t word_idx)
{
    return XRING_VOTE_MNG_M1_MSG_BASE_OFF + (ch * XRING_VOTE_MNG_M1_MSG_STRIDE) + (word_idx * 4u);
}

/* ---- LPIS_ACTRL@0xE1508000 (lpis_actrl.h + adsp_boot_driver.h) ---- */
#define XRING_LPIS_ACTRL_BASE            0xE1508000ULL
#define XRING_LPIS_ACTRL_SIZE            0x00001000ULL
#define XRING_LPIS_AUDSYS_PWR_STATE_OFF  0x00A0u /* bits [7:0] */
#define XRING_LPIS_AUDSYS_PWR_STATE_MASK 0x000000FFu
#define XRING_LPIS_AUDSYS_FLOW_DONE_OFF  0x00A4u /* bits [7:0] */
#define XRING_LPIS_AUDSYS_FLOW_DONE_MASK 0x000000FFu
#define XRING_LPIS_ACPU2ADSP_LOCK_OFF    0x00B0u
#define XRING_LPIS_AUDSYS_RESERVED2_OFF  0x00B8u

#define XRING_AUDSYS_STATE_OFF           0x0u
#define XRING_AUDSYS_STATE_POWERON       0x1u /* AUDSYS_POWERON_STATE */
#define XRING_AUDSYS_STATE_PREPARE_PDN   0x2u /* AUDSYS_PREPARE_POWERDOWN */
#define XRING_AUDSYS_STATE_VOTE_SHUTDOWN 0x3u /* AUDSYS_ADSP_VOTE_SHUTDOWN */

/* AUDIF / AUDIO_CRG / WDT constants (only accessible when powered!) */
#define XRING_AUDIF_BASE                 0xE1310000ULL
#define XRING_AUDIO_CRG_CLKGT0_RO_OFF    0x0058u
#define XRING_AUDIO_CRG_AUDIF_CLK_BIT    (1u << 17)
#define XRING_ADSP_WDT_GIC_SPI           348u

#define XRING_ADSP_DEFAULT_PWRON_POLLS   1000u
#define XRING_ADSP_DEFAULT_PWROFF_POLLS  10000u

typedef enum {
    XRING_ADSP_OK = 0,
    XRING_ADSP_ERR_ARG = -1,
    XRING_ADSP_ERR_DMA_ABOVE_4G = -2,
    XRING_ADSP_ERR_CARVEOUT_BOUNDS = -3,
    XRING_ADSP_ERR_OVERFLOW = -4,
    XRING_ADSP_ERR_STATE = -5,
    XRING_ADSP_ERR_VOTE_BUSY = -6,
    XRING_ADSP_ERR_VOTE_REJECTED = -7,
    XRING_ADSP_ERR_TIMEOUT = -8,
    XRING_ADSP_ERR_UNPOWERED_MMIO = -9
} xring_adsp_status_t;

typedef enum {
    XRING_ADSP_REGION_IMG_SRC = 0,
    XRING_ADSP_REGION_RUN_MEM = 1,
    XRING_ADSP_REGION_STATIC_SHARE = 2,
    XRING_ADSP_REGION_CAL_MEM = 3,
    XRING_ADSP_REGION_MBX_MEM = 4,
    XRING_ADSP_REGION_CMA_PCM = 5
} xring_adsp_region_t;

typedef enum {
    XRING_ADSP_FSM_OFF = 0,
    XRING_ADSP_FSM_POWERING_ON = 1,
    XRING_ADSP_FSM_ON = 2,
    XRING_ADSP_FSM_POWERING_OFF = 3,
    XRING_ADSP_FSM_FAULT = 4
} xring_adsp_fsm_state_t;

typedef uint32_t (*xring_adsp_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*xring_adsp_wr32_fn)(void *ctx, uint32_t offset, uint32_t value);
typedef void (*xring_adsp_delay_us_fn)(void *ctx, uint32_t us);

typedef struct {
    xring_adsp_rd32_fn vote_rd32;
    xring_adsp_wr32_fn vote_wr32;
    void *vote_ctx;

    xring_adsp_rd32_fn lpis_rd32;
    xring_adsp_wr32_fn lpis_wr32;
    void *lpis_ctx;

    xring_adsp_delay_us_fn delay_us;
    void *delay_ctx;

    uint32_t vote_ch;            /* Default XRING_VOTE_MNG_ASP_CH (2) */
    uint32_t vote_poll_limit;    /* Default XRING_VOTE_MNG_DEFAULT_POLLS */
    uint32_t pwron_poll_limit;   /* Default XRING_ADSP_DEFAULT_PWRON_POLLS */
    uint32_t pwroff_poll_limit;  /* Default XRING_ADSP_DEFAULT_PWROFF_POLLS */
} xring_adsp_boot_ops_t;

typedef struct {
    xring_adsp_fsm_state_t fsm_state;
    bool vote_held;
    bool power_on;
    bool vad_owned_power;
    uint32_t last_power_state;
    uint32_t last_flow_done;
    uint32_t last_vote_reply[XRING_VOTE_MNG_M1_MSG_WORDS];
} xring_adsp_boot_state_t;

typedef struct {
    uint32_t audsys_power_state;
    uint32_t audsys_flow_done;
    uint32_t acpu2adsp_irq_lock;
    uint32_t audsys_reserved2;
    uint32_t vote_ack_reg;
    bool vote_ch2_idle;
    bool audsys_powered;
} xring_adsp_ro_snapshot_t;

/* ---- Carveout & Bank-0 32-bit DMA Address Fence Validators ---- */

static inline bool xring_adsp_region_bounds(xring_adsp_region_t region,
                                            uint64_t *out_base,
                                            uint64_t *out_end)
{
    if (out_base == NULL || out_end == NULL) {
        return false;
    }
    switch (region) {
    case XRING_ADSP_REGION_IMG_SRC:
        *out_base = XRING_ADSP_IMG_SRC_BASE;
        *out_end = XRING_ADSP_IMG_SRC_END;
        return true;
    case XRING_ADSP_REGION_RUN_MEM:
        *out_base = XRING_ADSP_RUN_MEM_BASE;
        *out_end = XRING_ADSP_RUN_MEM_END;
        return true;
    case XRING_ADSP_REGION_STATIC_SHARE:
        *out_base = XRING_ADSP_STATIC_SHARE_BASE;
        *out_end = XRING_ADSP_STATIC_SHARE_END;
        return true;
    case XRING_ADSP_REGION_CAL_MEM:
        *out_base = XRING_ADSP_CAL_MEM_BASE;
        *out_end = XRING_ADSP_CAL_MEM_BASE + XRING_ADSP_CAL_MEM_SIZE;
        return true;
    case XRING_ADSP_REGION_MBX_MEM:
        *out_base = XRING_ADSP_MBX_MEM_BASE;
        *out_end = XRING_ADSP_MBX_MEM_BASE + XRING_ADSP_MBX_MEM_SIZE;
        return true;
    case XRING_ADSP_REGION_CMA_PCM:
        *out_base = XRING_ADSP_CMA_PCM_BASE;
        *out_end = XRING_ADSP_CMA_PCM_END;
        return true;
    default:
        return false;
    }
}

/*
 * Hard-validates [pa, pa + size) against the 32-bit Bank-0 ceiling (< 0x100000000)
 * AND the exact allowed carveout region. Zero silent truncation.
 */
static inline xring_adsp_status_t xring_adsp_validate_region_dma(xring_adsp_region_t region,
                                                                 uint64_t pa,
                                                                 uint64_t size,
                                                                 uint32_t *out_pa32)
{
    uint64_t base = 0ULL;
    uint64_t end = 0ULL;
    if (size == 0ULL || !xring_adsp_region_bounds(region, &base, &end)) {
        return XRING_ADSP_ERR_ARG;
    }
    if (pa > UINT64_MAX - size) {
        return XRING_ADSP_ERR_OVERFLOW;
    }
    uint64_t range_end = pa + size;
    if (pa >= XRING_ADSP_DMA_32BIT_LIMIT || range_end > XRING_ADSP_DMA_32BIT_LIMIT) {
        return XRING_ADSP_ERR_DMA_ABOVE_4G;
    }
    if (pa < base || range_end > end) {
        return XRING_ADSP_ERR_CARVEOUT_BOUNDS;
    }
    if (out_pa32 != NULL) {
        *out_pa32 = (uint32_t)pa;
    }
    return XRING_ADSP_OK;
}

static inline xring_adsp_status_t xring_adsp_validate_pcm_dma(uint64_t pa,
                                                              uint64_t size,
                                                              uint32_t *out_pa32)
{
    return xring_adsp_validate_region_dma(XRING_ADSP_REGION_CMA_PCM, pa, size, out_pa32);
}

static inline xring_adsp_status_t xring_adsp_validate_img_copy(uint64_t src_pa,
                                                               uint64_t dst_pa,
                                                               uint64_t size)
{
    xring_adsp_status_t st = xring_adsp_validate_region_dma(XRING_ADSP_REGION_IMG_SRC, src_pa, size, NULL);
    if (st != XRING_ADSP_OK) {
        return st;
    }
    return xring_adsp_validate_region_dma(XRING_ADSP_REGION_RUN_MEM, dst_pa, size, NULL);
}

/* ---- Read-Only Probe & RED-3 MMIO Power Gate Guard ---- */

static inline bool xring_adsp_power_state_is_on(uint32_t pwr_state_raw)
{
    uint32_t st = pwr_state_raw & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
    return (st == XRING_AUDSYS_STATE_POWERON) || (st == XRING_AUDSYS_STATE_PREPARE_PDN);
}

/*
 * Strictly read-only hardware state probe: reads LPIS_ACTRL +0xA0/+0xA4/+0xB0/+0xB8
 * and vote_mng +0x04 WITHOUT issuing a single write. Safe for Phase-0B RO bring-up.
 */
static inline xring_adsp_status_t xring_adsp_ro_probe(xring_adsp_rd32_fn lpis_rd32,
                                                      void *lpis_ctx,
                                                      xring_adsp_rd32_fn vote_rd32,
                                                      void *vote_ctx,
                                                      uint32_t vote_ch,
                                                      xring_adsp_ro_snapshot_t *out_snap)
{
    if (lpis_rd32 == NULL || vote_rd32 == NULL || out_snap == NULL || vote_ch >= XRING_VOTE_MNG_M1_ARB_NUM) {
        return XRING_ADSP_ERR_ARG;
    }
    out_snap->audsys_power_state = lpis_rd32(lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
    out_snap->audsys_flow_done   = lpis_rd32(lpis_ctx, XRING_LPIS_AUDSYS_FLOW_DONE_OFF) & XRING_LPIS_AUDSYS_FLOW_DONE_MASK;
    out_snap->acpu2adsp_irq_lock = lpis_rd32(lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF);
    out_snap->audsys_reserved2   = lpis_rd32(lpis_ctx, XRING_LPIS_AUDSYS_RESERVED2_OFF);
    out_snap->vote_ack_reg       = vote_rd32(vote_ctx, XRING_VOTE_MNG_M1_ACK_OFF);
    out_snap->vote_ch2_idle      = ((out_snap->vote_ack_reg & (1u << vote_ch)) != 0u);
    out_snap->audsys_powered     = xring_adsp_power_state_is_on(out_snap->audsys_power_state);
    return XRING_ADSP_OK;
}

/* RED-3 guard: must pass before any AUDIF@0xE1310000 or AUDIO_CRG MMIO access. */
static inline xring_adsp_status_t xring_adsp_check_mmio_powered(xring_adsp_rd32_fn lpis_rd32,
                                                                void *lpis_ctx)
{
    if (lpis_rd32 == NULL) {
        return XRING_ADSP_ERR_ARG;
    }
    uint32_t pwr = lpis_rd32(lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF);
    return xring_adsp_power_state_is_on(pwr) ? XRING_ADSP_OK : XRING_ADSP_ERR_UNPOWERED_MMIO;
}

/* ---- vote_mng Mode-1 Channel 2 Transaction (vote_mng_hal.c:63-112) ---- */

static inline xring_adsp_status_t xring_adsp_vote_mng_send(const xring_adsp_boot_ops_t *ops,
                                                           uint32_t msg[XRING_VOTE_MNG_M1_MSG_WORDS],
                                                           bool sync)
{
    if (ops == NULL || ops->vote_rd32 == NULL || ops->vote_wr32 == NULL || msg == NULL) {
        return XRING_ADSP_ERR_ARG;
    }
    if (ops->vote_ch >= XRING_VOTE_MNG_M1_ARB_NUM) {
        return XRING_ADSP_ERR_ARG;
    }

    uint32_t ch = ops->vote_ch;
    uint32_t bit = 1u << ch;
    uint32_t limit = (ops->vote_poll_limit != 0u) ? ops->vote_poll_limit : XRING_VOTE_MNG_DEFAULT_POLLS;

    /* Step 1: Wait until channel ack bit indicates idle (ack != 0). */
    bool idle = false;
    for (uint32_t i = 0u; i < limit; ++i) {
        if ((ops->vote_rd32(ops->vote_ctx, XRING_VOTE_MNG_M1_ACK_OFF) & bit) != 0u) {
            idle = true;
            break;
        }
        if (ops->delay_us != NULL) {
            ops->delay_us(ops->delay_ctx, 10u);
        }
    }
    if (!idle) {
        return XRING_ADSP_ERR_VOTE_BUSY;
    }

    /* Step 2: Write 4-word message into channel's msg registers before ringing en. */
    for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
        ops->vote_wr32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w), msg[w]);
    }

    /* Step 3: Trigger arbitration by writing BIT(ch) to en (+0x00). */
    ops->vote_wr32(ops->vote_ctx, XRING_VOTE_MNG_M1_EN_OFF, bit);

    if (!sync) {
        return XRING_ADSP_OK;
    }

    /* Step 4 (sync): Poll ack bit until LPCORE completes request. */
    bool acked = false;
    for (uint32_t i = 0u; i < limit; ++i) {
        if ((ops->vote_rd32(ops->vote_ctx, XRING_VOTE_MNG_M1_ACK_OFF) & bit) != 0u) {
            acked = true;
            break;
        }
        if (ops->delay_us != NULL) {
            ops->delay_us(ops->delay_ctx, 10u);
        }
    }
    if (!acked) {
        return XRING_ADSP_ERR_TIMEOUT;
    }

    /* Step 5 (sync): Read back 4-word response (msg[2] == 0 indicates success). */
    for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
        msg[w] = ops->vote_rd32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w));
    }
    return XRING_ADSP_OK;
}

/* ---- ADSP Power-On / Shutdown Ordered FSM (adsp_boot_driver.c:134-313) ---- */

static inline void xring_adsp_boot_state_init(xring_adsp_boot_state_t *st)
{
    if (st == NULL) {
        return;
    }
    st->fsm_state = XRING_ADSP_FSM_OFF;
    st->vote_held = false;
    st->power_on = false;
    st->vad_owned_power = false;
    st->last_power_state = 0u;
    st->last_flow_done = 0u;
    for (uint32_t i = 0u; i < XRING_VOTE_MNG_M1_MSG_WORDS; ++i) {
        st->last_vote_reply[i] = 0u;
    }
}

static inline xring_adsp_status_t xring_adsp_boot_power_on(const xring_adsp_boot_ops_t *ops,
                                                           xring_adsp_boot_state_t *st)
{
    if (ops == NULL || st == NULL ||
        ops->lpis_rd32 == NULL || ops->lpis_wr32 == NULL ||
        ops->vote_rd32 == NULL || ops->vote_wr32 == NULL) {
        return XRING_ADSP_ERR_ARG;
    }
    if (st->power_on || st->fsm_state == XRING_ADSP_FSM_ON) {
        return XRING_ADSP_ERR_STATE;
    }

    st->fsm_state = XRING_ADSP_FSM_POWERING_ON;
    st->vad_owned_power = false;

    /* 1. Acquire ACPU->ADSP interrupt lock before inspecting power state. */
    ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x1u);

    uint32_t pwr = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
    st->last_power_state = pwr;

    /* 2. Fast-path: already powered on or preparing powerdown (no new vote needed). */
    if (xring_adsp_power_state_is_on(pwr)) {
        st->power_on = true;
        st->fsm_state = XRING_ADSP_FSM_ON;
        return XRING_ADSP_OK;
    }

    /* 3. Shutdown-in-progress handshake: wait for AUDSYS_POWERONOFF_FLOW_DONE. */
    if (pwr == XRING_AUDSYS_STATE_VOTE_SHUTDOWN) {
        uint32_t pwroff_polls = (ops->pwroff_poll_limit != 0u) ? ops->pwroff_poll_limit : XRING_ADSP_DEFAULT_PWROFF_POLLS;
        bool settled = false;
        for (uint32_t i = 0u; i <= pwroff_polls; ++i) {
            uint32_t done = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_FLOW_DONE_OFF) & XRING_LPIS_AUDSYS_FLOW_DONE_MASK;
            pwr = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
            st->last_flow_done = done;
            st->last_power_state = pwr;

            if (pwr != XRING_AUDSYS_STATE_VOTE_SHUTDOWN && done == 1u) {
                /* VAD already voted ADSP back on. */
                st->power_on = true;
                st->vad_owned_power = true;
                st->fsm_state = XRING_ADSP_FSM_ON;
                return XRING_ADSP_OK;
            }
            if (pwr == XRING_AUDSYS_STATE_VOTE_SHUTDOWN && done == 0u) {
                settled = true;
                break;
            }
            if (i < pwroff_polls && ops->delay_us != NULL) {
                ops->delay_us(ops->delay_ctx, 1000u);
            }
        }
        if (!settled) {
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            return XRING_ADSP_ERR_TIMEOUT;
        }
    }

    /* 4. Vote ASP_ID=16 power-on synchronously via vote_mng@0xE0106000 ch2. */
    if (!st->vote_held) {
        uint32_t msg[XRING_VOTE_MNG_M1_MSG_WORDS] = {
            XRING_VOTE_MNG_ASP_ID,
            XRING_VOTE_MNG_MEDIA_POWER_ON,
            XRING_VOTE_MNG_MSG_PAD,
            XRING_VOTE_MNG_MSG_PAD
        };
        xring_adsp_status_t vst = xring_adsp_vote_mng_send(ops, msg, true);
        for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
            st->last_vote_reply[w] = msg[w];
        }
        if (vst != XRING_ADSP_OK) {
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            return vst;
        }
        if (msg[2] != 0u) {
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            return XRING_ADSP_ERR_VOTE_REJECTED;
        }
        st->vote_held = true;
    }

    /* 5. Poll LPIS_ACTRL AUDSYS_POWER_STATE until POWERON (1) or PREPARE_PDN (2). */
    uint32_t pwron_polls = (ops->pwron_poll_limit != 0u) ? ops->pwron_poll_limit : XRING_ADSP_DEFAULT_PWRON_POLLS;
    bool ready = false;
    for (uint32_t i = 0u; i <= pwron_polls; ++i) {
        pwr = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
        st->last_power_state = pwr;
        if (xring_adsp_power_state_is_on(pwr)) {
            ready = true;
            break;
        }
        if (i < pwron_polls && ops->delay_us != NULL) {
            ops->delay_us(ops->delay_ctx, 1000u);
        }
    }
    if (!ready) {
        st->fsm_state = XRING_ADSP_FSM_FAULT;
        return XRING_ADSP_ERR_TIMEOUT;
    }

    st->power_on = true;
    st->fsm_state = XRING_ADSP_FSM_ON;
    return XRING_ADSP_OK;
}

static inline xring_adsp_status_t xring_adsp_boot_power_off(const xring_adsp_boot_ops_t *ops,
                                                            xring_adsp_boot_state_t *st)
{
    if (ops == NULL || st == NULL ||
        ops->lpis_wr32 == NULL || ops->vote_rd32 == NULL || ops->vote_wr32 == NULL) {
        return XRING_ADSP_ERR_ARG;
    }
    if (!st->power_on) {
        return XRING_ADSP_ERR_STATE;
    }

    st->fsm_state = XRING_ADSP_FSM_POWERING_OFF;

    /* 1. Release ACPU->ADSP interrupt lock first (adsp_boot_driver.c:306). */
    ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);

    /* 2. If this driver holds a vote, send async MEDIA_POWER_OFF via vote_mng ch2. */
    if (st->vote_held) {
        uint32_t msg[XRING_VOTE_MNG_M1_MSG_WORDS] = {
            XRING_VOTE_MNG_ASP_ID,
            XRING_VOTE_MNG_MEDIA_POWER_OFF,
            XRING_VOTE_MNG_MSG_PAD,
            XRING_VOTE_MNG_MSG_PAD
        };
        xring_adsp_status_t vst = xring_adsp_vote_mng_send(ops, msg, false);
        if (vst != XRING_ADSP_OK) {
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            return vst;
        }
        st->vote_held = false;
    }

    st->power_on = false;
    st->vad_owned_power = false;
    st->fsm_state = XRING_ADSP_FSM_OFF;
    return XRING_ADSP_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_ADSP_BOOT_CORE_H */
