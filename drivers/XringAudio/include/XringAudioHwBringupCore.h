/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAudioHwBringupCore.h — Pure C11 Freestanding Real Hardware Audio Bring-Up
 *                             Core for Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 *
 * Clean-room implementation grounded verbatim in full-read audit of:
 *   - references/violin-v-oss (adsp_boot_driver.c, fk-audio-ipc.c, fk-audio-mailbox.c,
 *     xr_ipc_controller.c, xr_ipc_core.c, fk-acore.{h,c}, fk-acore-define.h,
 *     fk-acore-state.c, fk-acore-api.c, cs35l43.{h,c}, cs35l43-tables.c,
 *     xr-spmi-controller.c, pmic_regulator_op.h, top_reg.h)
 *   - outputs/device-baseline-20261124/running-fdt.dts
 *   - work/ro-phase0-core/audio/{XringAdspBootCore,XringPl320IpcCore,XringFkAcoreProto,XringCs35l43RegCore}.h
 *
 * Fixes all 12 root-cause hardware/protocol defects from plan-e/audio-v2:
 *   #1  10 MiB ADSP image validation & WC copy (0x41680000 -> 0x47D80000)
 *   #2  MBX_MEM (0x49280000) init before ADSP power-on
 *   #3  PL320 TX strictly XRING_PL320_MODE_MANUAL_ACK (0), never AUTO_ACK (1)
 *   #4  PL320 DR0..DR14 populated with first min(len, 60) bytes of xring_aud_msg
 *   #5  Full rx_mbox=18 polling, DCLEAR + MSG2SRC ACK, MBX_CH_DSP_AP drain,
 *       automatic ADSP_GET_RTC_TIME (0x0A) -> ADSP_SEND_RTC_TIME (0x0B) reply
 *   #6  Consistent 48 kHz / 4-ch / 32-bit FAST_PLAY format, pre-fill BEFORE START,
 *       steady-state lock-free smem_head->w_off (no per-period WRITE TX IPC)
 *   #7  RED-2 allowlisted single-register mldo8 (SPMI Ch1 USID 0x0F, 0x0A1C bit 0)
 *   #8  NS pinmux + gpio_len_enable (109/110/122) + PA_RESET (155) sequencing
 *   #9  Complete CS35L43 PLL (REFCLK_INPUT 0x2C04 6-step + FS_MON_0 0x2D10) +
 *       DSP-bypass (DACPCM1_INPUT=0x08) + RED-5 + safe 0..6 dB gain ramp
 *   #10 Yielding sleep-poll budgets (500 ms ADSP boot, 300 ms IPC)
 *   #11 Real STARTUP -> START -> pup_patch / mute -> pdn_patch -> STOP -> SHUTDOWN
 *   #12 Byte-safe __packed adsp_pcm_smem_head access (len at unaligned offset +9)
 */
#ifndef XRING_AUDIO_HW_BRINGUP_CORE_H
#define XRING_AUDIO_HW_BRINGUP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringAdspBootCore.h"
#include "XringCoreAudioClockCore.h"
#include "XringCs35l43RegCore.h"
#include "XringFkAcoreProto.h"
#include "XringPl320IpcCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* Status & Bring-Up Pipeline Stages                                         */
/* ========================================================================= */

typedef enum {
    XRING_AUD_STAGE_IDLE        = 0u,
    XRING_AUD_STAGE_MLDO8       = 1u,
    XRING_AUD_STAGE_PINMUX_GPIO = 2u,
    XRING_AUD_STAGE_ADSP_IMG    = 3u,
    XRING_AUD_STAGE_MBX_INIT    = 4u,
    XRING_AUD_STAGE_ADSP_POWER  = 5u,
    XRING_AUD_STAGE_CS35_INIT   = 6u,
    XRING_AUD_STAGE_READY       = 7u,
    XRING_AUD_STAGE_STREAMING   = 8u,
    XRING_AUD_STAGE_FAULT       = 9u
} xring_audio_hw_stage_t;

typedef enum {
    XRING_AUD_OK                 =  0,
    XRING_AUD_ERR_ARG            = -1,
    XRING_AUD_ERR_FENCE          = -2,
    XRING_AUD_ERR_IMG_MAGIC      = -3,
    XRING_AUD_ERR_MLDO8          = -4,
    XRING_AUD_ERR_SPMI_TIMEOUT   = -5,
    XRING_AUD_ERR_ADSP_VOTE      = -6,
    XRING_AUD_ERR_ADSP_BOOT      = -7,
    XRING_AUD_ERR_IPC_TX         = -8,
    XRING_AUD_ERR_IPC_RX_TIMEOUT = -9,
    XRING_AUD_ERR_IPC_ADSP_FAIL  = -10,
    XRING_AUD_ERR_CRG_GATED      = -11,
    XRING_AUD_ERR_CS35_PROBE     = -12,
    XRING_AUD_ERR_CS35_PLL       = -13,
    XRING_AUD_ERR_DMA_BOUNDS     = -14,
    XRING_AUD_ERR_STATE          = -15,
    XRING_AUD_ERR_CS35_FAULT     = -16
} xring_audio_hw_err_t;

/* Sticky first-failure latch (inspired by UniXNU-sheng#162): first root cause wins */
typedef struct {
    uint32_t valid;
    uint32_t stage;
    uint32_t substage;
    int32_t  err;
    uint32_t amp_idx;
    uint32_t reg;
    uint32_t val;
    int32_t  aux_rc;
} xring_audio_first_fault_t;

static inline void
xring_audio_first_fault_reset(xring_audio_first_fault_t *f)
{
    if (f == NULL) {
        return;
    }
    f->valid = 0u;
    f->stage = XRING_AUD_STAGE_IDLE;
    f->substage = 0u;
    f->err = XRING_AUD_OK;
    f->amp_idx = 0xFFFFFFFFu;
    f->reg = 0u;
    f->val = 0u;
    f->aux_rc = 0;
}

static inline bool
xring_audio_first_fault_record(xring_audio_first_fault_t *f,
                               uint32_t stage,
                               uint32_t substage,
                               int32_t err,
                               uint32_t amp_idx,
                               uint32_t reg,
                               uint32_t val,
                               int32_t aux_rc)
{
    if (f == NULL || f->valid != 0u) {
        return false;
    }
    f->valid = 1u;
    f->stage = stage;
    f->substage = substage;
    f->err = err;
    f->amp_idx = amp_idx;
    f->reg = reg;
    f->val = val;
    f->aux_rc = aux_rc;
    return true;
}

/* ========================================================================= */
/* 1. ADSP Image Constants & Validation (Bug #1, RED-4)                      */
/* ========================================================================= */

#define XRING_ADSP_IMG_PHYS            0x41680000ULL
#define XRING_ADSP_IMG_SIZE            0x00A00000u /* 10 MiB */
#define XRING_ADSP_RUN_PHYS            0x47D80000ULL
#define XRING_ADSP_RUN_SIZE            0x01400000u /* 20 MiB */
#define XRING_ADSP_IMG_MAGIC           0x6E695258u /* "XRin" LE */
#define XRING_ADSP_COPY_CHUNK_BYTES    0x00010000u /* 64 KiB chunk */

static inline xring_audio_hw_err_t
xring_audio_hw_validate_adsp_image(uint32_t word0,
                                   uint64_t src_phys,
                                   uint64_t dst_phys,
                                   uint32_t len)
{
    if (word0 != XRING_ADSP_IMG_MAGIC) {
        return XRING_AUD_ERR_IMG_MAGIC;
    }
    if (src_phys >= XRING_FK_DMA_32BIT_LIMIT || dst_phys >= XRING_FK_DMA_32BIT_LIMIT) {
        return XRING_AUD_ERR_FENCE;
    }
    if (src_phys != XRING_ADSP_IMG_PHYS || dst_phys != XRING_ADSP_RUN_PHYS) {
        return XRING_AUD_ERR_FENCE;
    }
    if (len == 0u || len > XRING_ADSP_IMG_SIZE || (len & 3u) != 0u) {
        return XRING_AUD_ERR_FENCE;
    }
    return XRING_AUD_OK;
}

static inline void
xring_audio_hw_copy_u32_volatile(volatile uint32_t *dst,
                                 const volatile uint32_t *src,
                                 size_t byte_len)
{
    if (dst == NULL || src == NULL) {
        return;
    }
    size_t words = byte_len >> 2;
    for (size_t i = 0u; i < words; ++i) {
        dst[i] = src[i];
    }
}

/* 64-bit aligned volatile WC copy: halves bus transactions for 10 MiB ADSP image */
static inline void
xring_audio_hw_copy_u64_volatile(volatile uint64_t *dst,
                                 const volatile uint64_t *src,
                                 size_t byte_len)
{
    if (dst == NULL || src == NULL) {
        return;
    }
    size_t qwords = byte_len >> 3;
    for (size_t i = 0u; i < qwords; ++i) {
        dst[i] = src[i];
    }
}

/* ========================================================================= */
/* 1b. ADSP Power-On/Off via vote_mng@0xE0106000 ch2 & LPIS_ACTRL@0xE1508000 */
/* ========================================================================= */

#define XRING_AUD_VOTE_FAST_POLLS      20u   /* 20 x 10 us = 200 us fast-path before yielding */
#define XRING_AUD_VOTE_DEFAULT_MS      1000u /* Android vote_mng_hal.c:103 SYNC ACK budget */
#define XRING_AUD_ADSP_PWRON_MS        1000u /* Android adsp_boot_driver.h:28 (1000 ms) */
#define XRING_AUD_ADSP_PWROFF_MS       2000u /* Bounded shutdown settle before power-on */

typedef enum {
    XRING_AUD_ADSP_SUB_NONE            = 0u,
    XRING_AUD_ADSP_SUB_ARG             = 1u,
    XRING_AUD_ADSP_SUB_IPC1_ID         = 2u,
    XRING_AUD_ADSP_SUB_ALREADY_ON      = 3u,
    XRING_AUD_ADSP_SUB_WAIT_PWROFF     = 4u,
    XRING_AUD_ADSP_SUB_VOTE_IDLE       = 5u,
    XRING_AUD_ADSP_SUB_VOTE_ACK        = 6u,
    XRING_AUD_ADSP_SUB_VOTE_REJECTED   = 7u,
    XRING_AUD_ADSP_SUB_LPIS_PWRON      = 8u,
    XRING_AUD_ADSP_SUB_DONE            = 9u
} xring_audio_adsp_substage_t;

typedef struct {
    uint32_t substage;
    int32_t  adsp_rc;
    uint32_t vote_ch;
    uint32_t vote_ack_before;
    uint32_t vote_ack_after;
    uint32_t vote_reply[XRING_VOTE_MNG_M1_MSG_WORDS];
    uint32_t lpis_pwr_before;
    uint32_t lpis_flow_before;
    uint32_t lpis_pwr_after;
    uint32_t lpis_flow_after;
    uint32_t vote_wait_ms;
    uint32_t boot_wait_ms;
} xring_audio_adsp_diag_t;

/*
 * Validated ops constructor for XringAdspBootCore.h:
 * Structurally enforces BOTH lpis_wr32 != NULL and vote_ch == XRING_VOTE_MNG_ASP_CH (2),
 * preventing the Wave 2.2 live-silicon err=-6 defect where memset(0) left lpis_wr32=NULL
 * and vote_ch=0.
 */
static inline xring_audio_hw_err_t
xring_audio_make_adsp_boot_ops(xring_adsp_boot_ops_t *out_ops,
                               xring_adsp_rd32_fn vote_rd32,
                               xring_adsp_wr32_fn vote_wr32,
                               void *vote_ctx,
                               xring_adsp_rd32_fn lpis_rd32,
                               xring_adsp_wr32_fn lpis_wr32,
                               void *lpis_ctx,
                               xring_adsp_delay_us_fn delay_us,
                               void *delay_ctx,
                               uint32_t vote_poll_limit,
                               uint32_t pwron_poll_limit)
{
    if (out_ops == NULL || vote_rd32 == NULL || vote_wr32 == NULL ||
        lpis_rd32 == NULL || lpis_wr32 == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    out_ops->vote_rd32 = vote_rd32;
    out_ops->vote_wr32 = vote_wr32;
    out_ops->vote_ctx = vote_ctx;
    out_ops->lpis_rd32 = lpis_rd32;
    out_ops->lpis_wr32 = lpis_wr32;
    out_ops->lpis_ctx = lpis_ctx;
    out_ops->delay_us = delay_us;
    out_ops->delay_ctx = delay_ctx;
    out_ops->vote_ch = XRING_VOTE_MNG_ASP_CH; /* Hard-pinned to m1_arbiter_lpctrl ch2 */
    out_ops->vote_poll_limit = (vote_poll_limit != 0u) ? vote_poll_limit : XRING_VOTE_MNG_DEFAULT_POLLS;
    out_ops->pwron_poll_limit = (pwron_poll_limit != 0u) ? pwron_poll_limit : XRING_ADSP_DEFAULT_PWRON_POLLS;
    out_ops->pwroff_poll_limit = XRING_ADSP_DEFAULT_PWROFF_POLLS;
    return XRING_AUD_OK;
}

static inline void
xring_audio_adsp_diag_reset(xring_audio_adsp_diag_t *d)
{
    if (d == NULL) {
        return;
    }
    d->substage = XRING_AUD_ADSP_SUB_NONE;
    d->adsp_rc = XRING_ADSP_OK;
    d->vote_ch = XRING_VOTE_MNG_ASP_CH;
    d->vote_ack_before = 0u;
    d->vote_ack_after = 0u;
    for (uint32_t i = 0u; i < XRING_VOTE_MNG_M1_MSG_WORDS; ++i) {
        d->vote_reply[i] = 0u;
    }
    d->lpis_pwr_before = 0u;
    d->lpis_flow_before = 0u;
    d->lpis_pwr_after = 0u;
    d->lpis_flow_after = 0u;
    d->vote_wait_ms = 0u;
    d->boot_wait_ms = 0u;
}

static inline bool
xring_audio_vote_mng_wait_ack_bit(const xring_adsp_boot_ops_t *ops,
                                  uint32_t bit,
                                  void (*delay_ms)(void *ctx, uint32_t ms),
                                  void *delay_ms_ctx,
                                  uint32_t max_wait_ms,
                                  uint32_t *out_ack_reg,
                                  uint32_t *out_waited_ms)
{
    uint32_t ack = 0u;
    /* Fast path: 20 x 10 us = 200 us before falling back to 1 ms yielding sleep */
    for (uint32_t i = 0u; i < XRING_AUD_VOTE_FAST_POLLS; ++i) {
        ack = ops->vote_rd32(ops->vote_ctx, XRING_VOTE_MNG_M1_ACK_OFF);
        if ((ack & bit) != 0u) {
            if (out_ack_reg != NULL) *out_ack_reg = ack;
            if (out_waited_ms != NULL) *out_waited_ms = 0u;
            return true;
        }
        if (ops->delay_us != NULL) {
            ops->delay_us(ops->delay_ctx, 10u);
        }
    }
    uint32_t budget = (max_wait_ms != 0u) ? max_wait_ms : XRING_AUD_VOTE_DEFAULT_MS;
    for (uint32_t ms = 1u; ms <= budget; ++ms) {
        if (delay_ms != NULL) {
            delay_ms(delay_ms_ctx, 1u);
        } else if (ops->delay_us != NULL) {
            ops->delay_us(ops->delay_ctx, 1000u);
        }
        ack = ops->vote_rd32(ops->vote_ctx, XRING_VOTE_MNG_M1_ACK_OFF);
        if ((ack & bit) != 0u) {
            if (out_ack_reg != NULL) *out_ack_reg = ack;
            if (out_waited_ms != NULL) *out_waited_ms = ms;
            return true;
        }
    }
    if (out_ack_reg != NULL) *out_ack_reg = ack;
    if (out_waited_ms != NULL) *out_waited_ms = budget;
    return false;
}

/*
 * Clean yielding ADSP power-off matching adsp_boot_driver.c:306-310 + xr_ip_regulator_core.c:574-577:
 *   1. Clear LPIS_ACTRL +0xB0 (ACPU2ADSP_LOCK = 0).
 *   2. Wait yielding for vote_mng ch2 ack idle, write {ASP_ID=16, OFF=0, 0xFF, 0xFF} to +0x38..+0x44,
 *      ring en = BIT(2) ASYNC (never blocks waiting for power-off ack).
 */
static inline xring_audio_hw_err_t
xring_audio_adsp_power_off(const xring_adsp_boot_ops_t *ops,
                           xring_adsp_boot_state_t *st,
                           void (*delay_ms)(void *ctx, uint32_t ms),
                           void *delay_ms_ctx,
                           uint32_t idle_timeout_ms)
{
    if (ops == NULL || st == NULL ||
        ops->lpis_wr32 == NULL || ops->vote_rd32 == NULL || ops->vote_wr32 == NULL ||
        ops->vote_ch != XRING_VOTE_MNG_ASP_CH) {
        return XRING_AUD_ERR_ARG;
    }

    ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);

    if (st->vote_held) {
        uint32_t ch = ops->vote_ch;
        uint32_t bit = 1u << ch;
        uint32_t ack = 0u;
        uint32_t waited = 0u;
        uint32_t budget = (idle_timeout_ms != 0u) ? idle_timeout_ms : 200u;
        if (!xring_audio_vote_mng_wait_ack_bit(ops, bit, delay_ms, delay_ms_ctx, budget, &ack, &waited)) {
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            return XRING_AUD_ERR_ADSP_VOTE;
        }
        uint32_t msg[XRING_VOTE_MNG_M1_MSG_WORDS] = {
            XRING_VOTE_MNG_ASP_ID,
            XRING_VOTE_MNG_MEDIA_POWER_OFF,
            XRING_VOTE_MNG_MSG_PAD,
            XRING_VOTE_MNG_MSG_PAD
        };
        for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
            ops->vote_wr32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w), msg[w]);
        }
        ops->vote_wr32(ops->vote_ctx, XRING_VOTE_MNG_M1_EN_OFF, bit);
        st->vote_held = false;
    }

    st->power_on = false;
    st->vad_owned_power = false;
    st->fsm_state = XRING_ADSP_FSM_OFF;
    return XRING_AUD_OK;
}

/*
 * Full yielding ADSP power-on sequence matching adsp_boot_driver.c:208-247 +
 * xr_ip_regulator_core.c:506-551 + vote_mng_hal.c:64-112 + running-fdt.dts (asp: id=16, m1 ch2):
 *   - Enforces lpis_wr32 != NULL and vote_ch == 2.
 *   - Uses fast-path 20x10us then 1ms yielding sleep up to vote_timeout_ms (default 1000 ms)
 *     for vote_mng SYNC ACK and pwron_timeout_ms (default 1000 ms) for LPIS_ACTRL +0xA0 == 1|2.
 *   - Records granular substage + raw register telemetry in *diag.
 *   - Automatically rolls back LPIS lock + async OFF vote if LPIS boot times out.
 */
static inline xring_audio_hw_err_t
xring_audio_adsp_power_on(const xring_adsp_boot_ops_t *ops,
                          xring_adsp_boot_state_t *st,
                          void (*delay_ms)(void *ctx, uint32_t ms),
                          void *delay_ms_ctx,
                          uint32_t vote_timeout_ms,
                          uint32_t pwron_timeout_ms,
                          xring_audio_adsp_diag_t *diag)
{
    xring_audio_adsp_diag_t local_diag;
    xring_audio_adsp_diag_t *d = (diag != NULL) ? diag : &local_diag;
    xring_audio_adsp_diag_reset(d);

    if (ops == NULL || st == NULL ||
        ops->lpis_rd32 == NULL || ops->lpis_wr32 == NULL ||
        ops->vote_rd32 == NULL || ops->vote_wr32 == NULL ||
        ops->vote_ch != XRING_VOTE_MNG_ASP_CH) {
        d->substage = XRING_AUD_ADSP_SUB_ARG;
        d->adsp_rc = XRING_ADSP_ERR_ARG;
        if (ops != NULL) {
            d->vote_ch = ops->vote_ch;
        }
        return XRING_AUD_ERR_ADSP_VOTE;
    }

    d->vote_ch = ops->vote_ch;
    xring_adsp_boot_state_init(st);
    st->fsm_state = XRING_ADSP_FSM_POWERING_ON;

    /* 1. Acquire ACPU->ADSP interrupt lock before inspecting LPIS power state (adsp_boot_driver.c:213) */
    ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x1u);

    uint32_t pwr = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
    uint32_t flow = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_FLOW_DONE_OFF) & XRING_LPIS_AUDSYS_FLOW_DONE_MASK;
    d->lpis_pwr_before = pwr;
    d->lpis_flow_before = flow;
    d->lpis_pwr_after = pwr;
    d->lpis_flow_after = flow;
    st->last_power_state = pwr;
    st->last_flow_done = flow;

    /* 2. Fast-path: already powered on (1) or preparing powerdown (2) */
    if (xring_adsp_power_state_is_on(pwr)) {
        st->power_on = true;
        st->fsm_state = XRING_ADSP_FSM_ON;
        d->substage = XRING_AUD_ADSP_SUB_ALREADY_ON;
        d->adsp_rc = XRING_ADSP_OK;
        return XRING_AUD_OK;
    }

    /* 3. If ADSP is mid-shutdown (3), yield-wait until flow_done settles */
    if (pwr == XRING_AUDSYS_STATE_VOTE_SHUTDOWN) {
        d->substage = XRING_AUD_ADSP_SUB_WAIT_PWROFF;
        uint32_t pwroff_budget = (ops->pwroff_poll_limit != 0u && ops->pwroff_poll_limit <= XRING_AUD_ADSP_PWROFF_MS)
                               ? ops->pwroff_poll_limit : XRING_AUD_ADSP_PWROFF_MS;
        bool settled = false;
        for (uint32_t ms = 0u; ms <= pwroff_budget; ++ms) {
            flow = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_FLOW_DONE_OFF) & XRING_LPIS_AUDSYS_FLOW_DONE_MASK;
            pwr  = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
            st->last_flow_done = flow;
            st->last_power_state = pwr;
            d->lpis_flow_after = flow;
            d->lpis_pwr_after = pwr;
            if (pwr != XRING_AUDSYS_STATE_VOTE_SHUTDOWN && flow == 1u) {
                st->power_on = true;
                st->vad_owned_power = true;
                st->fsm_state = XRING_ADSP_FSM_ON;
                d->substage = XRING_AUD_ADSP_SUB_DONE;
                d->adsp_rc = XRING_ADSP_OK;
                return XRING_AUD_OK;
            }
            if (pwr == XRING_AUDSYS_STATE_VOTE_SHUTDOWN && flow == 0u) {
                settled = true;
                break;
            }
            if (ms < pwroff_budget) {
                if (delay_ms != NULL) {
                    delay_ms(delay_ms_ctx, 1u);
                } else if (ops->delay_us != NULL) {
                    ops->delay_us(ops->delay_ctx, 1000u);
                }
            }
        }
        if (!settled) {
            ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);
            st->fsm_state = XRING_ADSP_FSM_FAULT;
            d->adsp_rc = XRING_ADSP_ERR_TIMEOUT;
            return XRING_AUD_ERR_ADSP_BOOT;
        }
    }

    /* 4. Synchronous vote_mng@0xE0106000 Mode-1 ch2 vote: {ASP_ID=16, ON=1, 0xFF, 0xFF} */
    uint32_t ch = ops->vote_ch;
    uint32_t bit = 1u << ch;
    uint32_t vbudget = (vote_timeout_ms != 0u) ? vote_timeout_ms : XRING_AUD_VOTE_DEFAULT_MS;
    uint32_t idle_ms = 0u;
    d->substage = XRING_AUD_ADSP_SUB_VOTE_IDLE;
    if (!xring_audio_vote_mng_wait_ack_bit(ops, bit, delay_ms, delay_ms_ctx, vbudget,
                                           &d->vote_ack_before, &idle_ms)) {
        ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);
        st->fsm_state = XRING_ADSP_FSM_FAULT;
        d->adsp_rc = XRING_ADSP_ERR_VOTE_BUSY;
        d->vote_wait_ms = idle_ms;
        return XRING_AUD_ERR_ADSP_VOTE;
    }

    uint32_t msg[XRING_VOTE_MNG_M1_MSG_WORDS] = {
        XRING_VOTE_MNG_ASP_ID,
        XRING_VOTE_MNG_MEDIA_POWER_ON,
        XRING_VOTE_MNG_MSG_PAD,
        XRING_VOTE_MNG_MSG_PAD
    };
    for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
        ops->vote_wr32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w), msg[w]);
    }
    ops->vote_wr32(ops->vote_ctx, XRING_VOTE_MNG_M1_EN_OFF, bit);

    d->substage = XRING_AUD_ADSP_SUB_VOTE_ACK;
    if (!xring_audio_vote_mng_wait_ack_bit(ops, bit, delay_ms, delay_ms_ctx, vbudget,
                                           &d->vote_ack_after, &d->vote_wait_ms)) {
        for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
            d->vote_reply[w] = ops->vote_rd32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w));
            st->last_vote_reply[w] = d->vote_reply[w];
        }
        ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);
        st->fsm_state = XRING_ADSP_FSM_FAULT;
        d->adsp_rc = XRING_ADSP_ERR_TIMEOUT;
        return XRING_AUD_ERR_ADSP_VOTE;
    }

    for (uint32_t w = 0u; w < XRING_VOTE_MNG_M1_MSG_WORDS; ++w) {
        d->vote_reply[w] = ops->vote_rd32(ops->vote_ctx, xring_vote_mng_m1_msg_off(ch, w));
        st->last_vote_reply[w] = d->vote_reply[w];
    }
    if (d->vote_reply[2] != 0u) {
        ops->lpis_wr32(ops->lpis_ctx, XRING_LPIS_ACPU2ADSP_LOCK_OFF, 0x0u);
        st->fsm_state = XRING_ADSP_FSM_FAULT;
        d->substage = XRING_AUD_ADSP_SUB_VOTE_REJECTED;
        d->adsp_rc = XRING_ADSP_ERR_VOTE_REJECTED;
        return XRING_AUD_ERR_ADSP_VOTE;
    }
    st->vote_held = true;

    /* 5. Poll LPIS_ACTRL +0xA0 until POWERON (1) or PREPARE_PDN (2) (adsp_boot_driver.c:180-198) */
    d->substage = XRING_AUD_ADSP_SUB_LPIS_PWRON;
    uint32_t pbudget = (pwron_timeout_ms != 0u) ? pwron_timeout_ms : XRING_AUD_ADSP_PWRON_MS;
    bool booted = false;
    for (uint32_t ms = 0u; ms <= pbudget; ++ms) {
        pwr  = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_PWR_STATE_OFF) & XRING_LPIS_AUDSYS_PWR_STATE_MASK;
        flow = ops->lpis_rd32(ops->lpis_ctx, XRING_LPIS_AUDSYS_FLOW_DONE_OFF) & XRING_LPIS_AUDSYS_FLOW_DONE_MASK;
        st->last_power_state = pwr;
        st->last_flow_done = flow;
        d->lpis_pwr_after = pwr;
        d->lpis_flow_after = flow;
        d->boot_wait_ms = ms;
        if (xring_adsp_power_state_is_on(pwr)) {
            booted = true;
            break;
        }
        if (ms < pbudget) {
            if (delay_ms != NULL) {
                delay_ms(delay_ms_ctx, 1u);
            } else if (ops->delay_us != NULL) {
                ops->delay_us(ops->delay_ctx, 1000u);
            }
        }
    }

    if (!booted) {
        /* Roll back cleanly so LPCORE does not keep a leaked asp power vote */
        (void)xring_audio_adsp_power_off(ops, st, delay_ms, delay_ms_ctx, 50u);
        st->fsm_state = XRING_ADSP_FSM_FAULT;
        d->adsp_rc = XRING_ADSP_ERR_TIMEOUT;
        return XRING_AUD_ERR_ADSP_BOOT;
    }

    st->power_on = true;
    st->fsm_state = XRING_ADSP_FSM_ON;
    d->substage = XRING_AUD_ADSP_SUB_DONE;
    d->adsp_rc = XRING_ADSP_OK;
    return XRING_AUD_OK;
}

/* ========================================================================= */
/* 2. RED-2 Allowlisted mldo8 (0x0A1C) SPMI Ch1 Enable FSM (Bug #7)          */
/* ========================================================================= */

#define XRING_AUD_SPMI_PHYS            0xE0001000ULL
#define XRING_AUD_SPMI_SIZE            0x00002000ULL
#define XRING_AUD_SPMI_CH1_DATA0       0x01A0u /* BURST1_DATA0 (RDATA0 & WDATA0) */
#define XRING_AUD_SPMI_CH1_CMD         0x01B0u /* BURST1_ENTRY (CMD & STATUS) */

#define XRING_AUD_SPMI_CMD_EN          (1u << 31)
#define XRING_AUD_SPMI_TRANS_FAIL      (1u << 30)
#define XRING_AUD_SPMI_TRANS_DONE      (1u << 29)
#define XRING_AUD_SPMI_SLAVEID_SHIFT   24u
#define XRING_AUD_SPMI_SLAVEADDR_SHIFT 8u
#define XRING_AUD_SPMI_OPC_EXT_WRITEL  0x30u /* MIPI SPMI Extended Register Write Long */
#define XRING_AUD_SPMI_OPC_EXT_READL   0x38u /* MIPI SPMI Extended Register Read Long */

#define XRING_AUD_MLDO8_USID           0x0Fu
#define XRING_AUD_MLDO8_REG_ADDR       0x0A1Cu /* top_reg.h, XR_REGL_UNSEC, < 0x2000 */
#define XRING_AUD_MLDO8_SW_EN_BIT      0x01u   /* SW_MLDO8_PWR_EN */
#define XRING_AUD_MLDO8_VR_EN_BIT      0x80u   /* VR_MLDO8_EN */
#define XRING_AUD_MLDO8_SETTLE_US      250u    /* >= 240 us PMIC LDO settle */

typedef uint32_t (*xring_aud_reg_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*xring_aud_reg_wr32_fn)(void *ctx, uint32_t offset, uint32_t value);
typedef void (*xring_aud_delay_us_fn)(void *ctx, uint32_t us);
typedef void (*xring_aud_delay_ms_fn)(void *ctx, uint32_t ms);

/* Hard RED-2 single-register allowlist for audio PMIC writes */
static inline xring_audio_hw_err_t
xring_audio_mldo8_write_fence(uint8_t usid,
                              uint16_t addr,
                              uint8_t cur_val,
                              uint8_t new_val)
{
    if (usid != XRING_AUD_MLDO8_USID) {
        return XRING_AUD_ERR_FENCE;
    }
    if (addr != XRING_AUD_MLDO8_REG_ADDR || addr >= XRING_SPMI_NS_LIMIT) {
        return XRING_AUD_ERR_FENCE;
    }
    if ((new_val & (uint8_t)~XRING_AUD_MLDO8_SW_EN_BIT) !=
        (cur_val & (uint8_t)~XRING_AUD_MLDO8_SW_EN_BIT)) {
        return XRING_AUD_ERR_FENCE;
    }
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_audio_spmi_ch1_wait_idle(xring_aud_reg_rd32_fn rd32,
                               xring_aud_delay_us_fn delay_us,
                               void *ctx)
{
    for (uint32_t i = 0u; i < 200u; ++i) {
        uint32_t st = rd32(ctx, XRING_AUD_SPMI_CH1_CMD);
        if ((st & XRING_AUD_SPMI_CMD_EN) == 0u) {
            return XRING_AUD_OK;
        }
        if (delay_us != NULL) {
            delay_us(ctx, 5u);
        }
    }
    return XRING_AUD_ERR_SPMI_TIMEOUT;
}

/* Exact double-read TRANS_DONE handshake matching xr-spmi-controller.c:89-106 */
static inline xring_audio_hw_err_t
xring_audio_spmi_ch1_wait_done(xring_aud_reg_rd32_fn rd32,
                               xring_aud_delay_us_fn delay_us,
                               void *ctx)
{
    for (uint32_t i = 0u; i < 200u; ++i) {
        uint32_t st = rd32(ctx, XRING_AUD_SPMI_CH1_CMD);
        bool fail = (st & XRING_AUD_SPMI_TRANS_FAIL) != 0u;
        bool done = (st & XRING_AUD_SPMI_TRANS_DONE) != 0u;
        if (!fail && !done) {
            if (delay_us != NULL) {
                delay_us(ctx, 5u);
            }
            continue;
        }
        if (!fail && done) {
            uint32_t st2 = rd32(ctx, XRING_AUD_SPMI_CH1_CMD);
            bool fail2 = (st2 & XRING_AUD_SPMI_TRANS_FAIL) != 0u;
            bool done2 = (st2 & XRING_AUD_SPMI_TRANS_DONE) != 0u;
            if (!fail2 && !done2) {
                return XRING_AUD_OK;
            }
            if (fail2 && !done2) {
                return XRING_AUD_ERR_MLDO8;
            }
            continue;
        }
        if (fail && !done) {
            (void)rd32(ctx, XRING_AUD_SPMI_CH1_CMD);
        }
        return XRING_AUD_ERR_MLDO8;
    }
    return XRING_AUD_ERR_SPMI_TIMEOUT;
}

static inline xring_audio_hw_err_t
xring_audio_spmi_ch1_read_mldo8(xring_aud_reg_rd32_fn rd32,
                                xring_aud_reg_wr32_fn wr32,
                                xring_aud_delay_us_fn delay_us,
                                void *ctx,
                                uint8_t *out_val)
{
    if (rd32 == NULL || wr32 == NULL || out_val == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    xring_audio_hw_err_t st = xring_audio_spmi_ch1_wait_idle(rd32, delay_us, ctx);
    if (st != XRING_AUD_OK) {
        return st;
    }
    uint32_t cmd = XRING_AUD_SPMI_CMD_EN
                 | ((uint32_t)XRING_AUD_MLDO8_USID << XRING_AUD_SPMI_SLAVEID_SHIFT)
                 | ((uint32_t)XRING_AUD_MLDO8_REG_ADDR << XRING_AUD_SPMI_SLAVEADDR_SHIFT)
                 | (uint32_t)XRING_AUD_SPMI_OPC_EXT_READL;
    wr32(ctx, XRING_AUD_SPMI_CH1_CMD, cmd);
    st = xring_audio_spmi_ch1_wait_done(rd32, delay_us, ctx);
    if (st != XRING_AUD_OK) {
        return st;
    }
    *out_val = (uint8_t)(rd32(ctx, XRING_AUD_SPMI_CH1_DATA0) & 0xFFu);
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_audio_spmi_ch1_enable_mldo8(xring_aud_reg_rd32_fn rd32,
                                  xring_aud_reg_wr32_fn wr32,
                                  xring_aud_delay_us_fn delay_us,
                                  void *ctx,
                                  uint8_t *out_after)
{
    if (rd32 == NULL || wr32 == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    uint8_t cur = 0u;
    xring_audio_hw_err_t st = XRING_AUD_ERR_MLDO8;
    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        st = xring_audio_spmi_ch1_read_mldo8(rd32, wr32, delay_us, ctx, &cur);
        if (st != XRING_AUD_OK) {
            continue;
        }
        if ((cur & (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) ==
            (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) {
            if (out_after != NULL) {
                *out_after = cur;
            }
            return XRING_AUD_OK;
        }

        uint8_t next = (uint8_t)(cur | XRING_AUD_MLDO8_SW_EN_BIT);
        st = xring_audio_mldo8_write_fence(XRING_AUD_MLDO8_USID, XRING_AUD_MLDO8_REG_ADDR, cur, next);
        if (st != XRING_AUD_OK) {
            return st;
        }
        st = xring_audio_spmi_ch1_wait_idle(rd32, delay_us, ctx);
        if (st != XRING_AUD_OK) {
            continue;
        }

        wr32(ctx, XRING_AUD_SPMI_CH1_DATA0, (uint32_t)next);
        uint32_t wcmd = XRING_AUD_SPMI_CMD_EN
                      | ((uint32_t)XRING_AUD_MLDO8_USID << XRING_AUD_SPMI_SLAVEID_SHIFT)
                      | ((uint32_t)XRING_AUD_MLDO8_REG_ADDR << XRING_AUD_SPMI_SLAVEADDR_SHIFT)
                      | (uint32_t)XRING_AUD_SPMI_OPC_EXT_WRITEL;
        wr32(ctx, XRING_AUD_SPMI_CH1_CMD, wcmd);
        st = xring_audio_spmi_ch1_wait_done(rd32, delay_us, ctx);
        if (st != XRING_AUD_OK) {
            continue;
        }
        if (delay_us != NULL) {
            delay_us(ctx, XRING_AUD_MLDO8_SETTLE_US);
        }

        uint8_t after = 0u;
        st = xring_audio_spmi_ch1_read_mldo8(rd32, wr32, delay_us, ctx, &after);
        if (st == XRING_AUD_OK &&
            (after & (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) ==
            (XRING_AUD_MLDO8_VR_EN_BIT | XRING_AUD_MLDO8_SW_EN_BIT)) {
            if (out_after != NULL) {
                *out_after = after;
            }
            return XRING_AUD_OK;
        }
        st = XRING_AUD_ERR_MLDO8;
    }
    return st;
}

/* ========================================================================= */
/* 3. PL320 + MBX_MEM Full-Duplex Audio IPC (Bugs #2, #3, #4, #5)            */
/* ========================================================================= */

#define XRING_MBX_TOTAL_BYTES          XRING_MBX_MEM_SIZE
#define XRING_IPC_AP_ADSP_TX_MBOX      XRING_AUDIO_IPC_TX_MBOX
#define XRING_IPC_AP_ADSP_RX_MBOX      XRING_AUDIO_IPC_RX_MBOX
#define XRING_IPC_RPROC_AP             XRING_AUDIO_IPC_SRC_CHN_ID
#define XRING_IPC_RPROC_ADSP           XRING_AUDIO_IPC_DST_CHN_ID
#define XRING_PL320_OK                 XRING_IPC_OK

#define XRING_PL320_MBOX_BASE(m)       ((uint32_t)(m) * 0x40u)
#define XRING_PL320_OFF_SOURCE         0x000u
#define XRING_PL320_OFF_DSET           0x004u
#define XRING_PL320_OFF_DCLEAR         0x008u
#define XRING_PL320_OFF_DSTATUS        0x00Cu
#define XRING_PL320_OFF_MODE           0x010u
#define XRING_PL320_OFF_MSET           0x014u
#define XRING_PL320_OFF_SEND           0x020u
#define XRING_PL320_OFF_DR0            0x024u

/*
 * v1.4 Device-GRE Safe Strictly-Aligned Volatile MBX_MEM (0x49280000) Helpers:
 *   XNU ARM64 maps non-DRAM kIOMapWriteCombineCache regions as Device-GRE, which
 *   triggers ESR=0x96000061 (EL1 Alignment Data Abort) on ANY unaligned access
 *   (including compiler-fused `sturh [x0, #0xd]` on __packed xring_aud_mbx_head_t
 *   or unaligned NEON stp q0, q0). All reads/writes below use naturally 4-byte-
 *   aligned `volatile uint32_t *` ONLY and preserve SPSC producer/consumer index
 *   isolation (AP never overwrites ADSP's get_msg_cnt/get_msg_idx or vice versa).
 */
static inline void
xring_audio_mbx_barrier_st(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb oshst" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static inline void
xring_audio_mbx_barrier_sy(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static inline xring_ipc_status_t
xring_audio_mbx_init_volatile(volatile uint8_t *mbx_mem_va)
{
    if (mbx_mem_va == NULL) {
        return XRING_IPC_ERR_ARG;
    }
    if ((((uintptr_t)mbx_mem_va) & 0x3u) != 0u) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }
    volatile uint32_t *w = (volatile uint32_t *)(volatile void *)mbx_mem_va;
    const uint32_t total_words = XRING_MBX_MEM_SIZE / 4u;
    for (uint32_t i = 0u; i < total_words; ++i) {
        w[i] = 0u;
    }
    for (uint32_t c = 0u; c < (uint32_t)XRING_MBX_CH_MAX; ++c) {
        xring_mbx_ch_t ch = (xring_mbx_ch_t)c;
        uint32_t ch_off = xring_mbx_ch_offset(ch);
        uint32_t hw = ch_off >> 2;
        uint32_t msg_base = (uint32_t)(XRING_MBX_MEM_BASE + ch_off + (uint32_t)sizeof(xring_aud_mbx_head_t));
        uint32_t meta = ((uint32_t)xring_mbx_ch_blk_num(ch)) | ((uint32_t)XRING_MBX_BLK_SIZE << 16);
        w[hw + 0u] = msg_base;
        w[hw + 1u] = meta;
        w[hw + 2u] = 0u;
        w[hw + 3u] = 0u;
        w[hw + 4u] = 0u;
        w[hw + 5u] = 0u;
        w[hw + 6u] = 0u;
        w[hw + 7u] = 0u;
    }
    xring_audio_mbx_barrier_sy();
    return XRING_IPC_OK;
}

static inline xring_ipc_status_t
xring_audio_mbx_put_volatile(volatile uint8_t *mbx_mem_va,
                             xring_mbx_ch_t ch,
                             const uint8_t *msg,
                             uint32_t len)
{
    if (mbx_mem_va == NULL || msg == NULL ||
        ch >= XRING_MBX_CH_MAX || len == 0u || len > XRING_MBX_BLK_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    if ((((uintptr_t)mbx_mem_va) & 0x3u) != 0u) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }

    volatile uint32_t *w = (volatile uint32_t *)(volatile void *)mbx_mem_va;
    uint32_t ch_off = xring_mbx_ch_offset(ch);
    uint32_t hw = ch_off >> 2;
    uint16_t expected_blks = xring_mbx_ch_blk_num(ch);

    uint32_t meta = w[hw + 1u];
    uint16_t blk_num = (uint16_t)(meta & 0xFFFFu);
    uint16_t blk_size = (uint16_t)((meta >> 16) & 0xFFFFu);
    uint32_t put_cnt = w[hw + 2u];
    uint32_t put_idx = w[hw + 3u];
    uint32_t get_cnt = w[hw + 4u];
    uint32_t get_idx = w[hw + 5u];

    if (blk_num != expected_blks ||
        blk_size != XRING_MBX_BLK_SIZE ||
        put_idx >= (uint32_t)expected_blks ||
        get_idx >= (uint32_t)expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }

    uint32_t used = (uint32_t)(put_cnt - get_cnt);
    if (used > (uint32_t)expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }
    if (used == (uint32_t)expected_blks) {
        w[hw + 6u] = w[hw + 6u] + 1u;
        xring_audio_mbx_barrier_st();
        return XRING_IPC_ERR_MBX_FULL;
    }

    /* Stage 256-byte slot in aligned stack words so payload writes are 64 aligned volatile u32 stores */
    uint32_t slot_words[XRING_MBX_BLK_SIZE / 4u];
    for (uint32_t i = 0u; i < (XRING_MBX_BLK_SIZE / 4u); ++i) {
        slot_words[i] = 0u;
    }
    for (uint32_t i = 0u; i < len; ++i) {
        slot_words[i >> 2] |= ((uint32_t)msg[i]) << ((i & 3u) * 8u);
    }

    uint32_t slot_off = ch_off + (uint32_t)sizeof(xring_aud_mbx_head_t) + (put_idx * XRING_MBX_BLK_SIZE);
    uint32_t sw = slot_off >> 2;
    for (uint32_t i = 0u; i < (XRING_MBX_BLK_SIZE / 4u); ++i) {
        w[sw + i] = slot_words[i];
    }

    /* Publish ONLY producer fields (put_msg_idx @ +0x0C, put_msg_cnt @ +0x08); never clobber get_* */
    xring_audio_mbx_barrier_st();
    uint32_t next_idx = (put_idx + 1u == (uint32_t)expected_blks) ? 0u : (put_idx + 1u);
    w[hw + 3u] = next_idx;
    xring_audio_mbx_barrier_st();
    w[hw + 2u] = put_cnt + 1u;
    xring_audio_mbx_barrier_sy();
    return XRING_IPC_OK;
}

static inline xring_ipc_status_t
xring_audio_mbx_get_volatile(volatile uint8_t *mbx_mem_va,
                             xring_mbx_ch_t ch,
                             uint8_t *out_msg,
                             uint32_t out_cap)
{
    if (mbx_mem_va == NULL || out_msg == NULL ||
        ch >= XRING_MBX_CH_MAX || out_cap < XRING_MBX_BLK_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    if ((((uintptr_t)mbx_mem_va) & 0x3u) != 0u) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }

    volatile uint32_t *w = (volatile uint32_t *)(volatile void *)mbx_mem_va;
    uint32_t ch_off = xring_mbx_ch_offset(ch);
    uint32_t hw = ch_off >> 2;
    uint16_t expected_blks = xring_mbx_ch_blk_num(ch);

    uint32_t meta = w[hw + 1u];
    uint16_t blk_num = (uint16_t)(meta & 0xFFFFu);
    uint16_t blk_size = (uint16_t)((meta >> 16) & 0xFFFFu);
    uint32_t put_cnt = w[hw + 2u];
    uint32_t put_idx = w[hw + 3u];
    uint32_t get_cnt = w[hw + 4u];
    uint32_t get_idx = w[hw + 5u];

    if (blk_num != expected_blks ||
        blk_size != XRING_MBX_BLK_SIZE ||
        put_idx >= (uint32_t)expected_blks ||
        get_idx >= (uint32_t)expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }

    uint32_t used = (uint32_t)(put_cnt - get_cnt);
    if (used > (uint32_t)expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }
    if (used == 0u) {
        return XRING_IPC_ERR_MBX_EMPTY;
    }

    xring_audio_mbx_barrier_sy();
    uint32_t slot_off = ch_off + (uint32_t)sizeof(xring_aud_mbx_head_t) + (get_idx * XRING_MBX_BLK_SIZE);
    uint32_t sw = slot_off >> 2;
    for (uint32_t i = 0u; i < (XRING_MBX_BLK_SIZE / 4u); ++i) {
        uint32_t v = w[sw + i];
        out_msg[i * 4u + 0u] = (uint8_t)(v & 0xFFu);
        out_msg[i * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        out_msg[i * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
        out_msg[i * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
    }

    /* Publish ONLY consumer fields (get_msg_idx @ +0x14, get_msg_cnt @ +0x10); never clobber put_* */
    xring_audio_mbx_barrier_sy();
    uint32_t next_idx = (get_idx + 1u == (uint32_t)expected_blks) ? 0u : (get_idx + 1u);
    w[hw + 5u] = next_idx;
    xring_audio_mbx_barrier_st();
    w[hw + 4u] = get_cnt + 1u;
    xring_audio_mbx_barrier_sy();
    return XRING_IPC_OK;
}

static inline xring_ipc_status_t
xring_mbx_init_shared_mem(volatile uint8_t *mbx_mem_va)
{
    return xring_audio_mbx_init_volatile(mbx_mem_va);
}

static inline xring_ipc_status_t
xring_mbx_enqueue(volatile uint8_t *mbx_mem_va,
                  xring_mbx_ch_t ch,
                  const uint8_t *msg,
                  uint32_t len)
{
    return xring_audio_mbx_put_volatile(mbx_mem_va, ch, msg, len);
}

static inline xring_ipc_status_t
xring_mbx_dequeue(volatile uint8_t *mbx_mem_va,
                  xring_mbx_ch_t ch,
                  uint8_t *out_msg,
                  uint32_t out_cap,
                  uint32_t *out_len)
{
    uint8_t blk[XRING_MBX_BLK_SIZE];
    xring_ipc_status_t st = xring_audio_mbx_get_volatile(mbx_mem_va, ch, blk, sizeof(blk));
    if (st != XRING_IPC_OK) {
        return st;
    }
    uint32_t wire_len = (uint32_t)xring_fk_get_le16(blk + 4u);
    if (wire_len < sizeof(xring_fk_msg_header_t) || wire_len > XRING_MBX_BLK_SIZE) {
        wire_len = XRING_MBX_BLK_SIZE;
    }
    uint32_t copy_len = (wire_len < out_cap) ? wire_len : out_cap;
    for (uint32_t i = 0u; i < copy_len; ++i) {
        out_msg[i] = blk[i];
    }
    if (out_len != NULL) {
        *out_len = copy_len;
    }
    return XRING_IPC_OK;
}

typedef struct {
    uint32_t rx_msgs_total;
    uint32_t rtc_replies_sent;
    uint32_t write_acks_seen;
    uint32_t last_adsp_result;
    uint32_t last_fail_sub; /* 1=build, 2=startup_tx, 3=startup_rx, 4=start_tx, 5=start_rx */
} xring_audio_ipc_rx_stats_t;

/* Pack first min(msg_len, 60) bytes of xring_aud_msg into 1..15 LE32 DR words (Bug #4) */
static inline void
xring_audio_ipc_pack_dr_words(const uint8_t *msg,
                              size_t msg_len,
                              uint32_t out_dr[XRING_PL320_MAX_DATA_REGS],
                              uint32_t *out_word_cnt)
{
    for (uint32_t i = 0u; i < XRING_PL320_MAX_DATA_REGS; ++i) {
        out_dr[i] = 0u;
    }
    if (msg == NULL || msg_len == 0u) {
        if (out_word_cnt != NULL) {
            *out_word_cnt = 0u;
        }
        return;
    }
    size_t capped = (msg_len > XRING_PL320_MAX_MSG_BYTES) ? XRING_PL320_MAX_MSG_BYTES : msg_len;
    uint32_t words = (uint32_t)((capped + 3u) >> 2);
    if (words == 0u) {
        words = 1u;
    }
    for (size_t i = 0u; i < capped; ++i) {
        out_dr[i >> 2] |= ((uint32_t)msg[i]) << ((i & 3u) * 8u);
    }
    if (out_word_cnt != NULL) {
        *out_word_cnt = words;
    }
}

static inline xring_audio_hw_err_t
xring_audio_ipc_send_msg_timed(volatile uint8_t *mbx_mem_va,
                               xring_aud_reg_rd32_fn ipc_rd32,
                               xring_aud_reg_wr32_fn ipc_wr32,
                               xring_aud_delay_us_fn delay_us,
                               void *ctx,
                               const uint8_t *msg,
                               size_t msg_len,
                               uint32_t poll_limit)
{
    if (mbx_mem_va == NULL || ipc_rd32 == NULL || ipc_wr32 == NULL ||
        msg == NULL || msg_len < sizeof(xring_fk_msg_header_t) || msg_len > XRING_MBX_BLK_SIZE) {
        return XRING_AUD_ERR_ARG;
    }
    if (xring_mbx_enqueue(mbx_mem_va, XRING_MBX_CH_AP_DSP, msg, (uint32_t)msg_len) != XRING_IPC_OK) {
        return XRING_AUD_ERR_IPC_TX;
    }

    uint32_t dr[XRING_PL320_MAX_DATA_REGS];
    uint32_t wcnt = 0u;
    xring_audio_ipc_pack_dr_words(msg, msg_len, dr, &wcnt);

    xring_pl320_client_t cli;
    cli.cfg = xring_pl320_audio_default_cfg();
    cli.rd32 = ipc_rd32;
    cli.wr32 = ipc_wr32;
    cli.delay_us = delay_us;
    cli.ctx = ctx;
    cli.busy_poll_limit = (poll_limit != 0u) ? poll_limit : 200u;
    cli.ack_poll_limit = (poll_limit != 0u) ? poll_limit : 300u;

    /* Bug #3 FIX: MUST use XRING_PL320_MODE_MANUAL_ACK (0), NEVER AUTO_ACK (1)! */
    xring_ipc_status_t st = xring_pl320_send_sync(&cli, dr, wcnt, XRING_PL320_MODE_MANUAL_ACK);
    return (st == XRING_IPC_OK) ? XRING_AUD_OK : XRING_AUD_ERR_IPC_TX;
}

static inline xring_audio_hw_err_t
xring_audio_ipc_send_msg(volatile uint8_t *mbx_mem_va,
                         xring_aud_reg_rd32_fn ipc_rd32,
                         xring_aud_reg_wr32_fn ipc_wr32,
                         void *ctx,
                         const uint8_t *msg,
                         size_t msg_len,
                         uint32_t poll_limit)
{
    return xring_audio_ipc_send_msg_timed(
        mbx_mem_va, ipc_rd32, ipc_wr32, NULL, ctx, msg, msg_len, poll_limit);
}

/* Build 14-byte ADSP_SEND_RTC_TIME reply matching fk-acore.c:629-654 (Bug #5) */
static inline xring_audio_hw_err_t
xring_audio_ipc_build_rtc_reply(const xring_fk_msg_header_t *req_hdr,
                                uint8_t year_since_1900,
                                uint8_t month_0_11,
                                uint8_t day_1_31,
                                uint8_t hour,
                                uint8_t minute,
                                uint8_t second,
                                uint8_t out_buf[14],
                                size_t *out_len)
{
    if (req_hdr == NULL || out_buf == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    xring_fk_status_t st = xring_fk_pack_header(
        out_buf, 14u,
        req_hdr->scene_id, req_hdr->ins_id,
        XRING_FK_CMD_SEND_RTC_TIME, 0u,
        14u, 0u, XRING_FK_SRC_AP_AUDIO_MSG);
    if (st != XRING_FK_OK) {
        return XRING_AUD_ERR_ARG;
    }
    out_buf[8]  = year_since_1900;
    out_buf[9]  = month_0_11;
    out_buf[10] = day_1_31;
    out_buf[11] = hour;
    out_buf[12] = minute;
    out_buf[13] = second;
    if (out_len != NULL) {
        *out_len = 14u;
    }
    return XRING_AUD_OK;
}

/* Poll rx_mbox=18 (ACKing PL320) and dequeue one message from MBX_CH_DSP_AP (Bug #5) */
static inline bool
xring_audio_ipc_poll_rx_one(volatile uint8_t *mbx_mem_va,
                            xring_aud_reg_rd32_fn ipc_rd32,
                            xring_aud_reg_wr32_fn ipc_wr32,
                            void *ctx,
                            uint8_t *out_msg,
                            size_t out_cap,
                            size_t *out_len)
{
    if (mbx_mem_va == NULL || ipc_rd32 == NULL || ipc_wr32 == NULL ||
        out_msg == NULL || out_cap < sizeof(xring_fk_msg_header_t)) {
        return false;
    }

    xring_pl320_client_t cli;
    cli.cfg = xring_pl320_audio_default_cfg();
    cli.rd32 = ipc_rd32;
    cli.wr32 = ipc_wr32;
    cli.delay_us = NULL;
    cli.ctx = ctx;
    cli.busy_poll_limit = 100u;
    cli.ack_poll_limit = 100u;

    uint32_t dr[XRING_PL320_MAX_DATA_REGS];
    for (uint32_t i = 0u; i < XRING_PL320_MAX_DATA_REGS; ++i) {
        dr[i] = 0u;
    }
    bool is_msg = false;
    bool got_pl320 = (xring_pl320_poll_recv(&cli, dr, XRING_PL320_MAX_DATA_REGS, &is_msg) == XRING_IPC_OK);

    uint32_t dq_len = 0u;
    if (xring_mbx_dequeue(mbx_mem_va, XRING_MBX_CH_DSP_AP, out_msg, (uint32_t)out_cap, &dq_len) == XRING_IPC_OK) {
        if (out_len != NULL) {
            *out_len = (size_t)dq_len;
        }
        return true;
    }

    /* Fallback: if ADSP sent header-only payload directly in DR0..DR14 */
    if (got_pl320 && is_msg) {
        uint8_t raw[XRING_PL320_MAX_MSG_BYTES];
        for (uint32_t i = 0u; i < XRING_PL320_MAX_MSG_BYTES; ++i) {
            raw[i] = (uint8_t)((dr[i >> 2] >> ((i & 3u) * 8u)) & 0xFFu);
        }
        uint16_t wlen = xring_fk_get_le16(raw + 4u);
        if (wlen >= sizeof(xring_fk_msg_header_t) && wlen <= XRING_PL320_MAX_MSG_BYTES && wlen <= out_cap) {
            for (uint16_t i = 0u; i < wlen; ++i) {
                out_msg[i] = raw[i];
            }
            if (out_len != NULL) {
                *out_len = (size_t)wlen;
            }
            return true;
        }
    }
    return false;
}

/* Non-blocking RX drain for steady-state playback ticks (handles RTC & WRITE ACKs) */
static inline uint32_t
xring_audio_ipc_drain_rx(volatile uint8_t *mbx_mem_va,
                         xring_aud_reg_rd32_fn ipc_rd32,
                         xring_aud_reg_wr32_fn ipc_wr32,
                         void *ctx,
                         uint32_t max_msgs,
                         xring_audio_ipc_rx_stats_t *stats)
{
    uint32_t drained = 0u;
    uint8_t rx_buf[XRING_MBX_BLK_SIZE];
    for (uint32_t i = 0u; i < max_msgs; ++i) {
        size_t rx_len = 0u;
        if (!xring_audio_ipc_poll_rx_one(mbx_mem_va, ipc_rd32, ipc_wr32, ctx,
                                         rx_buf, sizeof(rx_buf), &rx_len)) {
            break;
        }
        drained++;
        if (stats != NULL) {
            stats->rx_msgs_total++;
        }
        xring_fk_msg_header_t hdr;
        if (xring_fk_unpack_header(rx_buf, rx_len, &hdr) != XRING_FK_OK) {
            continue;
        }
        if (hdr.cmd_id == XRING_FK_CMD_GET_RTC_TIME) {
            uint8_t rtc_msg[14];
            size_t rtc_len = 0u;
            if (xring_audio_ipc_build_rtc_reply(&hdr, 126u, 11u, 9u, 0u, 0u, 0u, rtc_msg, &rtc_len) == XRING_AUD_OK) {
                if (xring_audio_ipc_send_msg(mbx_mem_va, ipc_rd32, ipc_wr32, ctx, rtc_msg, rtc_len, 100u) == XRING_AUD_OK &&
                    stats != NULL) {
                    stats->rtc_replies_sent++;
                }
            }
        } else if (hdr.cmd_id == XRING_FK_CMD_AUD_CTRL && hdr.func_id == XRING_FK_CTRL_WRITE) {
            if (stats != NULL) {
                stats->write_acks_seen++;
            }
        }
    }
    return drained;
}

/* Yielding wait for a specific ADSP command reply while transparently answering GET_RTC_TIME */
static inline xring_audio_hw_err_t
xring_audio_ipc_wait_reply(volatile uint8_t *mbx_mem_va,
                           xring_aud_reg_rd32_fn ipc_rd32,
                           xring_aud_reg_wr32_fn ipc_wr32,
                           xring_aud_delay_ms_fn delay_ms,
                           void *ctx,
                           uint8_t expect_scene,
                           uint8_t expect_ins,
                           uint8_t expect_cmd,
                           uint8_t expect_func,
                           uint32_t max_wait_ms,
                           xring_audio_ipc_rx_stats_t *stats)
{
    uint8_t rx_buf[XRING_MBX_BLK_SIZE];
    for (uint32_t ms = 0u; ms < max_wait_ms; ++ms) {
        for (uint32_t burst = 0u; burst < 8u; ++burst) {
            size_t rx_len = 0u;
            if (!xring_audio_ipc_poll_rx_one(mbx_mem_va, ipc_rd32, ipc_wr32, ctx,
                                             rx_buf, sizeof(rx_buf), &rx_len)) {
                break;
            }
            if (stats != NULL) {
                stats->rx_msgs_total++;
            }
            xring_fk_msg_header_t hdr;
            if (xring_fk_unpack_header(rx_buf, rx_len, &hdr) != XRING_FK_OK) {
                continue;
            }
            if (hdr.cmd_id == XRING_FK_CMD_GET_RTC_TIME) {
                uint8_t rtc_msg[14];
                size_t rtc_len = 0u;
                if (xring_audio_ipc_build_rtc_reply(&hdr, 126u, 11u, 9u, 0u, 0u, 0u, rtc_msg, &rtc_len) == XRING_AUD_OK) {
                    if (xring_audio_ipc_send_msg(mbx_mem_va, ipc_rd32, ipc_wr32, ctx, rtc_msg, rtc_len, 100u) == XRING_AUD_OK &&
                        stats != NULL) {
                        stats->rtc_replies_sent++;
                    }
                }
                continue;
            }
            if (hdr.cmd_id == XRING_FK_CMD_AUD_CTRL && hdr.func_id == XRING_FK_CTRL_WRITE) {
                if (stats != NULL) {
                    stats->write_acks_seen++;
                }
                continue;
            }
            bool match_func = (expect_cmd != XRING_FK_CMD_AUD_CTRL) || (hdr.func_id == expect_func);
            if (hdr.scene_id == expect_scene && hdr.ins_id == expect_ins &&
                hdr.cmd_id == expect_cmd && match_func) {
                if (stats != NULL) {
                    stats->last_adsp_result = hdr.result;
                }
                return (hdr.result == XRING_FK_RSP_MSG_OK) ? XRING_AUD_OK : XRING_AUD_ERR_IPC_ADSP_FAIL;
            }
        }
        if (delay_ms != NULL) {
            delay_ms(ctx, 1u);
        }
    }
    return XRING_AUD_ERR_IPC_RX_TIMEOUT;
}

/* ========================================================================= */
/* 4. Byte-Safe __packed adsp_pcm_smem_head & O81A 4ch Streamer (Bugs #6,#12)*/
/* ========================================================================= */

/*
 * Exact fk-acore-define.h:379-384 __packed layout (13 bytes in 32-byte header):
 *   +0..+3  : uint32_t r_off (updated by ADSP)
 *   +4..+7  : uint32_t w_off (updated by AP)
 *   +8      : uint8_t  flag
 *   +9..+12 : uint32_t len   (UNALIGNED! Byte-wise I/O prevents ARM64 alignment fault!)
 */
static inline void
xring_audio_smem_put_le32_volatile(volatile uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t
xring_audio_smem_get_le32_volatile(const volatile uint8_t *src)
{
    return (uint32_t)src[0]
         | ((uint32_t)src[1] << 8)
         | ((uint32_t)src[2] << 16)
         | ((uint32_t)src[3] << 24);
}

static inline void
xring_audio_smem_head_init(volatile uint8_t *head, uint32_t blk_bytes)
{
    if (head == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < XRING_FK_SMEM_HEAD_SIZE; ++i) {
        head[i] = 0u;
    }
    xring_audio_smem_put_le32_volatile(head + 9u, blk_bytes);
}

static inline void
xring_audio_smem_head_write_woff(volatile uint8_t *head, uint32_t w_off, uint32_t blk_bytes)
{
    if (head == NULL) {
        return;
    }
    xring_audio_smem_put_le32_volatile(head + 9u, blk_bytes);
    xring_audio_smem_put_le32_volatile(head + 4u, w_off);
}

static inline uint32_t
xring_audio_smem_head_read_roff(const volatile uint8_t *head)
{
    return (head != NULL) ? xring_audio_smem_get_le32_volatile(head + 0u) : 0u;
}

static inline uint32_t
xring_audio_smem_head_read_woff(const volatile uint8_t *head)
{
    return (head != NULL) ? xring_audio_smem_get_le32_volatile(head + 4u) : 0u;
}

static inline uint32_t
xring_audio_smem_head_read_len(const volatile uint8_t *head)
{
    return (head != NULL) ? xring_audio_smem_get_le32_volatile(head + 9u) : 0u;
}

/* Build 129-byte STARTUP_INFO_VER_02 for O81A TDM7 48kHz / 4-ch / 32-bit (Bug #6) */
static inline xring_audio_hw_err_t
xring_audio_build_o81a_tdm7_startup(uint64_t cma_base_phys,
                                    uint32_t period_frames,
                                    uint16_t period_count,
                                    uint8_t *out_wire,
                                    size_t wire_cap,
                                    size_t *out_len)
{
    if (out_wire == NULL || period_frames == 0u || period_count == 0u) {
        return XRING_AUD_ERR_ARG;
    }
    uint64_t smem_data_phys = cma_base_phys + (uint64_t)XRING_FK_SMEM_HEAD_SIZE;
    uint64_t total_pcm = (uint64_t)period_frames * 16ULL * (uint64_t)period_count;
    uint32_t paddr32 = 0u;
    if (xring_fk_validate_cma_range(smem_data_phys, total_pcm, true, &paddr32) != XRING_FK_OK) {
        return XRING_AUD_ERR_DMA_BOUNDS;
    }

    static const uint8_t kChMap[8] = { 0u, 1u, 2u, 3u, 0u, 0u, 0u, 0u };
    uint32_t map0 = xring_fk_pack_ch_map8(kChMap, 4u);
    xring_fk_dev_port_info_t port;
    if (xring_fk_fill_tdm7_rx_port(&port, 48000u, 4u, 32u, map0, 0u) != XRING_FK_OK) {
        return XRING_AUD_ERR_ARG;
    }

    xring_fk_startup_params_t prm;
    prm.scene_id = XRING_FK_SCENE_FAST_PLAY;
    prm.ins_id = 0u;
    prm.msg_source = XRING_FK_SRC_AP_AUDIO_MSG;
    prm.stream_codec_type = 0u;
    prm.sample_rate = 48000u;
    prm.channels = 4u;
    prm.bit_width = 32u;
    prm.smem_paddr = smem_data_phys;
    prm.period_frames = period_frames;
    prm.period_count = period_count;
    prm.ch_map_info0 = map0;
    prm.ch_map_info1 = 0u;

    uint16_t wlen = 0u;
    xring_fk_status_t st = xring_fk_build_scene_startup(out_wire, wire_cap, &prm, &port, &wlen);
    if (st != XRING_FK_OK) {
        return (st == XRING_FK_ERR_CMA_BOUNDS) ? XRING_AUD_ERR_DMA_BOUNDS : XRING_AUD_ERR_ARG;
    }
    if (out_len != NULL) {
        *out_len = (size_t)wlen;
    }
    return XRING_AUD_OK;
}

#if !defined(KERNEL)
static inline int32_t
xring_audio_f32_to_s32_sample(float x)
{
    /* NaN check without libc isnan() */
    if (!(x == x)) {
        return 0;
    }
    if (x >= 1.0f) {
        return 2147483520; /* Largest exact float-representable positive int32 */
    }
    if (x <= -1.0f) {
        return -2147483520;
    }
    return (int32_t)(x * 2147483520.0f);
}

/*
 * O81A 6-Speaker TDM7 Spatial Upmixer (Stereo Float32 [L, R] -> 4-ch S32_LE):
 *   slot 0 (TRL)      <- Right
 *   slot 1 (BRL)      <- Right
 *   slot 2 (TLH, TLL) <- Left
 *   slot 3 (BLL, BLH) <- Left
 */
static inline void
xring_audio_upmix_f32_stereo_to_o81a_tdm4_s32(const float *src_lr,
                                              int32_t *dst_4ch,
                                              uint32_t frames)
{
    if (src_lr == NULL || dst_4ch == NULL) {
        return;
    }
    for (uint32_t f = 0u; f < frames; ++f) {
        int32_t sl = xring_audio_f32_to_s32_sample(src_lr[f * 2u + 0u]);
        int32_t sr = xring_audio_f32_to_s32_sample(src_lr[f * 2u + 1u]);
        dst_4ch[f * 4u + 0u] = sr;
        dst_4ch[f * 4u + 1u] = sr;
        dst_4ch[f * 4u + 2u] = sl;
        dst_4ch[f * 4u + 3u] = sl;
    }
}
#endif /* !defined(KERNEL) */

/*
 * Pure-integer XNU-safe O81A 6-Speaker TDM7 Spatial Upmixer (S16_LE [L, R] -> 4-ch S32_LE):
 *   Uses unsigned shift to avoid signed-left-shift UB under -fsanitize=undefined.
 *   slot 0 (TRL)      <- Right << 16
 *   slot 1 (BRL)      <- Right << 16
 *   slot 2 (TLH, TLL) <- Left  << 16
 *   slot 3 (BLL, BLH) <- Left  << 16
 */
static inline int32_t
xring_audio_s16_to_s32(int16_t s)
{
    return (int32_t)(((uint32_t)(uint16_t)s) << 16);
}

static inline void
xring_audio_upmix_s16_stereo_to_o81a_tdm4_s32(const int16_t *src_lr,
                                              int32_t *dst_4ch,
                                              uint32_t frames)
{
    if (src_lr == NULL || dst_4ch == NULL) {
        return;
    }
    for (uint32_t f = 0u; f < frames; ++f) {
        int32_t sl = xring_audio_s16_to_s32(src_lr[f * 2u + 0u]);
        int32_t sr = xring_audio_s16_to_s32(src_lr[f * 2u + 1u]);
        dst_4ch[f * 4u + 0u] = sr;
        dst_4ch[f * 4u + 1u] = sr;
        dst_4ch[f * 4u + 2u] = sl;
        dst_4ch[f * 4u + 3u] = sl;
    }
}

typedef struct {
    uint64_t cma_base_phys;
    uint32_t period_frames;
    uint16_t period_count;
    uint32_t blk_bytes;
    uint32_t w_off;
    uint32_t r_off_seen;
    uint32_t drops;
    bool     streaming;
} xring_audio_stream_state_t;

static inline void
xring_audio_stream_init(xring_audio_stream_state_t *s,
                        uint64_t cma_base_phys,
                        uint32_t period_frames,
                        uint16_t period_count)
{
    if (s == NULL) {
        return;
    }
    s->cma_base_phys = cma_base_phys;
    s->period_frames = period_frames;
    s->period_count = period_count;
    s->blk_bytes = period_frames * 16u; /* 4ch * 32-bit */
    s->w_off = 0u;
    s->r_off_seen = 0u;
    s->drops = 0u;
    s->streaming = false;
}

static inline xring_audio_hw_err_t
xring_audio_stream_start_seq_timed(xring_audio_stream_state_t *s,
                                   volatile uint8_t *cma_va,
                                   volatile uint8_t *mbx_mem_va,
                                   xring_aud_reg_rd32_fn ipc_rd32,
                                   xring_aud_reg_wr32_fn ipc_wr32,
                                   xring_aud_delay_us_fn ipc_delay_us,
                                   xring_aud_delay_ms_fn delay_ms,
                                   void *ctx,
                                   uint32_t wait_ms,
                                   xring_audio_ipc_rx_stats_t *stats)
{
    if (s == NULL || cma_va == NULL || mbx_mem_va == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    if (stats != NULL) {
        stats->last_fail_sub = 0u;
    }

    /* 1. Zero smem_head + PCM prefill slots (strictly aligned volatile stores for Device-GRE) */
    xring_audio_smem_head_init(cma_va, s->blk_bytes);
    uint32_t prefill_blks = (s->period_count >= 2u) ? 2u : 1u;
    uint32_t prefill_bytes = prefill_blks * s->blk_bytes;
    volatile uint8_t *pcm_base = cma_va + XRING_FK_SMEM_HEAD_SIZE;
    if ((((uintptr_t)pcm_base | (uintptr_t)prefill_bytes) & 0x3u) == 0u) {
        volatile uint32_t *pcm_w = (volatile uint32_t *)(volatile void *)pcm_base;
        uint32_t wcnt = prefill_bytes >> 2;
        for (uint32_t i = 0u; i < wcnt; ++i) {
            pcm_w[i] = 0u;
        }
    } else {
        for (uint32_t i = 0u; i < prefill_bytes; ++i) {
            pcm_base[i] = 0u;
        }
    }
    xring_audio_mbx_barrier_st();

    /* 2. Send ADSP_AUD_SCENE_STARTUP and wait for reply */
    uint8_t msg[129];
    size_t msg_len = 0u;
    xring_audio_hw_err_t err = xring_audio_build_o81a_tdm7_startup(
        s->cma_base_phys, s->period_frames, s->period_count, msg, sizeof(msg), &msg_len);
    if (err != XRING_AUD_OK) {
        if (stats != NULL) stats->last_fail_sub = 1u;
        return err;
    }
    err = xring_audio_ipc_send_msg_timed(mbx_mem_va, ipc_rd32, ipc_wr32, ipc_delay_us, ctx, msg, msg_len, 300u);
    if (err != XRING_AUD_OK) {
        if (stats != NULL) stats->last_fail_sub = 2u;
        return err;
    }
    err = xring_audio_ipc_wait_reply(
        mbx_mem_va, ipc_rd32, ipc_wr32, delay_ms, ctx,
        XRING_FK_SCENE_FAST_PLAY, 0u, XRING_FK_CMD_SCENE_STARTUP, 0u, wait_ms, stats);
    if (err != XRING_AUD_OK) {
        if (stats != NULL) stats->last_fail_sub = 3u;
        return err;
    }

    /* 3. Publish pre-filled silent blocks in smem_head BEFORE START (fk-acore.c:1812-1824) */
    s->w_off = prefill_blks;
    s->r_off_seen = 0u;
    xring_audio_smem_head_write_woff(cma_va, s->w_off, s->blk_bytes);
    xring_audio_mbx_barrier_st();

    /* 4. Send ADSP_AUD_CTRL_START and wait for reply */
    uint16_t ctrl_len = 0u;
    if (xring_fk_build_start(msg, sizeof(msg), XRING_FK_SCENE_FAST_PLAY, 0u, &ctrl_len) != XRING_FK_OK) {
        if (stats != NULL) stats->last_fail_sub = 1u;
        return XRING_AUD_ERR_ARG;
    }
    err = xring_audio_ipc_send_msg_timed(mbx_mem_va, ipc_rd32, ipc_wr32, ipc_delay_us, ctx, msg, ctrl_len, 300u);
    if (err != XRING_AUD_OK) {
        if (stats != NULL) stats->last_fail_sub = 4u;
        return err;
    }
    err = xring_audio_ipc_wait_reply(
        mbx_mem_va, ipc_rd32, ipc_wr32, delay_ms, ctx,
        XRING_FK_SCENE_FAST_PLAY, 0u, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_START, wait_ms, stats);
    if (err != XRING_AUD_OK) {
        if (stats != NULL) stats->last_fail_sub = 5u;
        return err;
    }

    s->streaming = true;
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_audio_stream_start_seq(xring_audio_stream_state_t *s,
                             volatile uint8_t *cma_va,
                             volatile uint8_t *mbx_mem_va,
                             xring_aud_reg_rd32_fn ipc_rd32,
                             xring_aud_reg_wr32_fn ipc_wr32,
                             xring_aud_delay_ms_fn delay_ms,
                             void *ctx,
                             uint32_t wait_ms,
                             xring_audio_ipc_rx_stats_t *stats)
{
    return xring_audio_stream_start_seq_timed(
        s, cma_va, mbx_mem_va, ipc_rd32, ipc_wr32, NULL, delay_ms, ctx, wait_ms, stats);
}

#if !defined(KERNEL)
static inline xring_audio_hw_err_t
xring_audio_stream_pump_f32(xring_audio_stream_state_t *s,
                            volatile uint8_t *cma_va,
                            const float *stereo_f32,
                            uint32_t frames)
{
    if (s == NULL || cma_va == NULL || !s->streaming || s->period_count == 0u) {
        return XRING_AUD_ERR_STATE;
    }
    if (frames > s->period_frames) {
        frames = s->period_frames;
    }
    s->r_off_seen = xring_audio_smem_head_read_roff(cma_va);
    uint32_t in_flight = (uint32_t)(s->w_off - s->r_off_seen);
    if (in_flight >= (uint32_t)s->period_count) {
        s->drops++;
        return XRING_AUD_OK; /* Back-pressure: do not overwrite unread ADSP slot */
    }

    uint32_t slot_idx = s->w_off % (uint32_t)s->period_count;
    volatile uint8_t *slot_bytes = cma_va + XRING_FK_SMEM_HEAD_SIZE + (slot_idx * s->blk_bytes);
    volatile int32_t *slot_s32 = (volatile int32_t *)(void *)slot_bytes;

    if (stereo_f32 != NULL) {
        for (uint32_t f = 0u; f < frames; ++f) {
            int32_t sl = xring_audio_f32_to_s32_sample(stereo_f32[f * 2u + 0u]);
            int32_t sr = xring_audio_f32_to_s32_sample(stereo_f32[f * 2u + 1u]);
            slot_s32[f * 4u + 0u] = sr;
            slot_s32[f * 4u + 1u] = sr;
            slot_s32[f * 4u + 2u] = sl;
            slot_s32[f * 4u + 3u] = sl;
        }
        for (uint32_t f = frames; f < s->period_frames; ++f) {
            slot_s32[f * 4u + 0u] = 0;
            slot_s32[f * 4u + 1u] = 0;
            slot_s32[f * 4u + 2u] = 0;
            slot_s32[f * 4u + 3u] = 0;
        }
    } else {
        for (uint32_t i = 0u; i < s->period_frames * 4u; ++i) {
            slot_s32[i] = 0;
        }
    }

    s->w_off++;
    xring_audio_smem_head_write_woff(cma_va, s->w_off, s->blk_bytes);
    return XRING_AUD_OK;
}
#endif /* !defined(KERNEL) */

/* Pure-integer kernel-safe period pump matching ViolinAudioService S16_LE ring */
static inline xring_audio_hw_err_t
xring_audio_stream_pump_s16(xring_audio_stream_state_t *s,
                            volatile uint8_t *cma_va,
                            const int16_t *stereo_s16,
                            uint32_t frames)
{
    if (s == NULL || cma_va == NULL || !s->streaming || s->period_count == 0u) {
        return XRING_AUD_ERR_STATE;
    }
    if (frames > s->period_frames) {
        frames = s->period_frames;
    }
    s->r_off_seen = xring_audio_smem_head_read_roff(cma_va);
    uint32_t in_flight = (uint32_t)(s->w_off - s->r_off_seen);
    if (in_flight >= (uint32_t)s->period_count) {
        s->drops++;
        return XRING_AUD_OK; /* Back-pressure: preserve unread ADSP slot */
    }

    uint32_t slot_idx = s->w_off % (uint32_t)s->period_count;
    volatile uint8_t *slot_bytes = cma_va + XRING_FK_SMEM_HEAD_SIZE + (slot_idx * s->blk_bytes);
    volatile int32_t *slot_s32 = (volatile int32_t *)(void *)slot_bytes;

    if (stereo_s16 != NULL) {
        for (uint32_t f = 0u; f < frames; ++f) {
            int32_t sl = xring_audio_s16_to_s32(stereo_s16[f * 2u + 0u]);
            int32_t sr = xring_audio_s16_to_s32(stereo_s16[f * 2u + 1u]);
            slot_s32[f * 4u + 0u] = sr;
            slot_s32[f * 4u + 1u] = sr;
            slot_s32[f * 4u + 2u] = sl;
            slot_s32[f * 4u + 3u] = sl;
        }
        for (uint32_t f = frames; f < s->period_frames; ++f) {
            slot_s32[f * 4u + 0u] = 0;
            slot_s32[f * 4u + 1u] = 0;
            slot_s32[f * 4u + 2u] = 0;
            slot_s32[f * 4u + 3u] = 0;
        }
    } else {
        for (uint32_t i = 0u; i < s->period_frames * 4u; ++i) {
            slot_s32[i] = 0;
        }
    }

    s->w_off++;
    xring_audio_smem_head_write_woff(cma_va, s->w_off, s->blk_bytes);
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_audio_stream_stop_seq_timed(xring_audio_stream_state_t *s,
                                  volatile uint8_t *mbx_mem_va,
                                  xring_aud_reg_rd32_fn ipc_rd32,
                                  xring_aud_reg_wr32_fn ipc_wr32,
                                  xring_aud_delay_us_fn ipc_delay_us,
                                  xring_aud_delay_ms_fn delay_ms,
                                  void *ctx,
                                  uint32_t wait_ms,
                                  xring_audio_ipc_rx_stats_t *stats)
{
    if (s == NULL || mbx_mem_va == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    s->streaming = false;

    uint8_t msg[32];
    uint16_t ctrl_len = 0u;
    if (xring_fk_build_stop(msg, sizeof(msg), XRING_FK_SCENE_FAST_PLAY, 0u, &ctrl_len) != XRING_FK_OK) {
        return XRING_AUD_ERR_ARG;
    }
    xring_audio_hw_err_t e1 = xring_audio_ipc_send_msg_timed(
        mbx_mem_va, ipc_rd32, ipc_wr32, ipc_delay_us, ctx, msg, ctrl_len, 300u);
    if (e1 == XRING_AUD_OK) {
        (void)xring_audio_ipc_wait_reply(
            mbx_mem_va, ipc_rd32, ipc_wr32, delay_ms, ctx,
            XRING_FK_SCENE_FAST_PLAY, 0u, XRING_FK_CMD_AUD_CTRL, XRING_FK_CTRL_STOP, wait_ms, stats);
    }

    if (xring_fk_build_release(msg, sizeof(msg), XRING_FK_SCENE_FAST_PLAY, 0u, &ctrl_len) != XRING_FK_OK) {
        return XRING_AUD_ERR_ARG;
    }
    xring_audio_hw_err_t e2 = xring_audio_ipc_send_msg_timed(
        mbx_mem_va, ipc_rd32, ipc_wr32, ipc_delay_us, ctx, msg, ctrl_len, 300u);
    if (e2 == XRING_AUD_OK) {
        (void)xring_audio_ipc_wait_reply(
            mbx_mem_va, ipc_rd32, ipc_wr32, delay_ms, ctx,
            XRING_FK_SCENE_FAST_PLAY, 0u, XRING_FK_CMD_SCENE_SHUTDOWN, 0u, wait_ms, stats);
    }
    return (e1 != XRING_AUD_OK) ? e1 : e2;
}

static inline xring_audio_hw_err_t
xring_audio_stream_stop_seq(xring_audio_stream_state_t *s,
                            volatile uint8_t *mbx_mem_va,
                            xring_aud_reg_rd32_fn ipc_rd32,
                            xring_aud_reg_wr32_fn ipc_wr32,
                            xring_aud_delay_ms_fn delay_ms,
                            void *ctx,
                            uint32_t wait_ms,
                            xring_audio_ipc_rx_stats_t *stats)
{
    return xring_audio_stream_stop_seq_timed(
        s, mbx_mem_va, ipc_rd32, ipc_wr32, NULL, delay_ms, ctx, wait_ms, stats);
}

/* ========================================================================= */
/* 5. Complete CS35L43 PLL + FS_MON_0 + RED-5 + Mute Fence + Health (v1.2)   */
/* ========================================================================= */

#define XRING_AUD_CS35_FULL_MAX_STEPS  48u
#define XRING_CS35_ASP_DATA_CONTROL1   0x00004830u /* TX word length (paired w/ 0x4840 RX) */
#define XRING_CS35_PLL_OPEN_LOOP_MASK  0x00000800u
#define XRING_CS35_PLL_FREQ_MASK       0x000007E0u
#define XRING_CS35_PLL_FREQ_SHIFT      5u
#define XRING_CS35_PLL_REFCLK_EN_MASK  0x00000010u
#define XRING_CS35_PLL_REFCLK_SEL_MASK 0x00000007u
#define XRING_CS35_AMP_GAIN_ZC_MASK    0x00000400u
#define XRING_CS35_IRQ1_EINT_3         0x00010018u
#define XRING_CS35_IRQ1_STS_2          0x00010094u
#define XRING_CS35_EINT3_CRITICAL      0x000000C1u /* DSP NMI (0x01) | MPU (0x40) | Arbiter (0x80) */
#define XRING_CS35_HEALTH_FAULT_EINT1  0x00000001u
#define XRING_CS35_HEALTH_FAULT_PLL    0x00000002u
#define XRING_CS35_HEALTH_FAULT_EINT3  0x00000004u
#define XRING_CS35_O81A_SAFE_PLAY_DB   6u /* Soft ramp target <= 18 dB */

/*
 * CS35L43 Silicon DEVID constants (Wave 2.3 live O81A silicon confirmed dev0 = 0x00035A42;
 * Cirrus CS35L42/CS35L43 share the 0x35A42 silicon die ID; cs35l43.c:3687,3772 logs raw regid).
 * Keep XringCs35l43RegCore.h immutable (read-only Phase-0 baseline) and validate here.
 */
#define XRING_CS35_DEVID_L43_20BIT     0x00035A42u /* Confirmed live O81A CS35L43 silicon */
#define XRING_CS35_DEVID_L43_24BIT     0x0035A420u /* Shifted nibble variant */

static inline bool
xring_audio_cs35_devid_is_valid(uint32_t raw_devid)
{
    if (raw_devid == 0x00000000u || raw_devid == 0xFFFFFFFFu) {
        return false;
    }
    uint32_t masked = raw_devid & XRING_CS35_DEVID_MASK;
    return (masked == XRING_CS35_DEVID_L43_20BIT) ||
           (masked == XRING_CS35_DEVID_L43_24BIT) ||
           (masked == XRING_CS35_DEVID_20BIT) ||
           (masked == XRING_CS35_DEVID_24BIT);
}

/* Exact lookup against cs35l43-tables.c:452-527 and cs35l43.c:2938-2956 */
static inline xring_audio_hw_err_t
xring_cs35_lookup_pll_bclk(uint32_t bclk_hz,
                           uint8_t *out_freq_code,
                           uint32_t *out_fs_mon0)
{
    if (out_freq_code == NULL || out_fs_mon0 == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    uint8_t code = 0xFFu;
    uint32_t fs1 = 18u;
    uint32_t fs2 = 33u;

    switch (bclk_hz) {
    case 1536000u:  code = 0x1Bu; fs1 = 71u; fs2 = 115u; break;
    case 2822400u:  code = 0x1Fu; fs1 = 39u; fs2 = 65u;  break;
    case 3072000u:  code = 0x21u; fs1 = 36u; fs2 = 60u;  break;
    case 5644800u:  code = 0x26u; fs1 = 20u; fs2 = 35u;  break;
    case 6144000u:  code = 0x28u; fs1 = 18u; fs2 = 33u;  break; /* O81A 4ch 48k 32b TDM7 */
    case 11289600u: code = 0x31u; fs1 = 18u; fs2 = 33u;  break;
    case 12288000u: code = 0x33u; fs1 = 18u; fs2 = 33u;  break; /* O81A 8ch 48k 32b TDM7 */
    case 24576000u: code = 0x3Bu; fs1 = 18u; fs2 = 33u;  break;
    default:
        return XRING_AUD_ERR_CS35_PLL;
    }

    *out_freq_code = code;
    *out_fs_mon0 = (fs1 & 0x0FFFu) | ((fs2 & 0x0FFFu) << 12);
    return XRING_AUD_OK;
}

static inline xring_audio_hw_err_t
xring_cs35_o81a_full_hw_init_program(xring_cs35_step_t *out,
                                     uint32_t max_steps,
                                     const xring_cs35_init_cfg_t *cfg,
                                     uint32_t bclk_hz,
                                     uint32_t *out_count)
{
    if (out == NULL || cfg == NULL || out_count == NULL || max_steps < 34u) {
        return XRING_AUD_ERR_ARG;
    }
    xring_cs35_status_t vst = xring_cs35_validate_o81a_cfg(cfg);
    if (vst == XRING_CS35_ERR_BOARD_POLICY) {
        return XRING_AUD_ERR_FENCE;
    }
    if (vst != XRING_CS35_OK) {
        return XRING_AUD_ERR_ARG;
    }

    uint8_t pll_code = 0u;
    uint32_t fs_mon0 = 0u;
    xring_audio_hw_err_t pst = xring_cs35_lookup_pll_bclk(bclk_hz, &pll_code, &fs_mon0);
    if (pst != XRING_AUD_OK) {
        return pst;
    }

    uint32_t n = 0u;
    /* 1. Read DEVID & REVID */
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_DEVID, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_READ, XRING_CS35_REVID, 0u, 0u);
    /* 1b. Unconditional 4-step silent pre-init fence (UniXNU-sheng#162 ShengCs35l43.c:36-39) */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES, 0x00000001u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_GLOBAL_ENABLES, 0u, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_ENABLES1, 0x0003000Fu, 0u);
    /* 2. Vendor errata patch (cs35l43.c:3485-3488) */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_TST_DAC_MSM_CONFIG, 0u, 0x11330000u);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_BST_RSVD_1, 0u, 0x50000802u);
    /* 3. Mask all IRQs in polling bring-up mode */
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_1, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_2, 0u, 0xFFFFFFFFu);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE, XRING_CS35_IRQ1_MASK_3, 0u, 0xFFFFFFFFu);
    /* 4. DC input watchdog ON, threshold 1 */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ALIVE_DCIN_WD, 0x7Fu, (1u << 1) | 1u);
    /* 5. RED-5 board safety: BST_IPK=4000 mA (0x40), SDOUT_HIZ=3, GPIO2=2 (Open-Drain), VPBR */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BST_IPK_CTL, 0x7Fu, XRING_CS35_O81A_BST_IPK_REG);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL3, XRING_CS35_ASP_SDOUT_HIZ_MASK, cfg->asp_sdout_hiz);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GPIO_PAD_CONTROL, XRING_CS35_GP2_CTRL_MASK,
                    ((uint32_t)cfg->gpio2_src_sel) << XRING_CS35_GP2_CTRL_SHIFT);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_VPBR_CONFIG, 0x00FFFF1Fu,
                    (5u << 12) | (3u << 8) | 8u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES2, 0x1000u, 0x1000u);
    /* 6. Bug #9 FIX: exact 6-step cs35l43_pll_config() + FS_MON_0 (cs35l43.c:1910-1929,2966) */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_OPEN_LOOP_MASK, XRING_CS35_PLL_OPEN_LOOP_MASK);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_FREQ_MASK,
                    ((uint32_t)pll_code) << XRING_CS35_PLL_FREQ_SHIFT);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_EN_MASK, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_SEL_MASK, 0u); /* BCLK */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_OPEN_LOOP_MASK, 0u);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_REFCLK_INPUT, XRING_CS35_PLL_REFCLK_EN_MASK, XRING_CS35_PLL_REFCLK_EN_MASK);
    xring_cs35_push(out, &n, XRING_CS35_OP_WRITE,  XRING_CS35_FS_MON_0, 0u, fs_mon0);
    /* 7. Serial port: TDM/DSP_A slave, 32-bit slot width, TX+RX word_bits, 48 kHz */
    uint32_t asp_fmt = (bclk_hz == 3072000u) ? 2u : 0u; /* I2S for 2ch, DSP_A for 4ch/8ch TDM */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_CONTROL2,
                    0xFFFF0000u | 0x700u | 0x40u | 0x10u | 0x4u | 0x1u,
                    ((uint32_t)cfg->slot_bits << 24) | ((uint32_t)cfg->slot_bits << 16) | (asp_fmt << 8));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_DATA_CONTROL5, 0x3Fu, cfg->word_bits);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_DATA_CONTROL1, 0x3Fu, cfg->word_bits);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_GLOBAL_SAMPLE_RATE, 0x1Fu, 0x03u); /* 48 kHz */
    /* 8. Stay strictly muted (DACPCM1_INPUT = ZERO) until TDM7 BCLK + PLL_LOCK verified! */
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_ASP_FRAME_CONTROL5, 0x3F3Fu,
                    ((uint32_t)cfg->asprx1_slot) | ((uint32_t)cfg->asprx2_slot << 8));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN,
                    XRING_CS35_AMP_GAIN_ZC_MASK | 0x3E0u,
                    XRING_CS35_AMP_GAIN_ZC_MASK | (((uint32_t)cfg->gain_db) << 5));
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_CTRL, 0x7u, 4u); /* 4 ms soft ramp */

    *out_count = n;
    return XRING_AUD_OK;
}

/* Post-PLL-lock unmute: route ASPRX1 -> DACPCM1 and apply RED-5 bounded safe gain */
static inline xring_audio_hw_err_t
xring_cs35_o81a_unmute_program(xring_cs35_step_t *out,
                               uint8_t target_gain_db,
                               uint32_t *out_count)
{
    if (out == NULL || out_count == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    if (target_gain_db > XRING_CS35_O81A_MAX_GAIN_DB) {
        return XRING_AUD_ERR_FENCE;
    }
    uint32_t n = 0u;
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ASPRX1);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN,
                    XRING_CS35_AMP_GAIN_ZC_MASK | 0x3E0u,
                    XRING_CS35_AMP_GAIN_ZC_MASK | (((uint32_t)target_gain_db) << 5));
    *out_count = n;
    return XRING_AUD_OK;
}

/* Pass-1 group mute (before Pass-2 per-amp pdn_patch + 2ms sleep) to prevent staggered stop pops */
static inline uint32_t
xring_cs35_o81a_mute_only_program(xring_cs35_step_t *out)
{
    if (out == NULL) {
        return 0u;
    }
    uint32_t n = 0u;
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN,
                    XRING_CS35_AMP_GAIN_ZC_MASK | 0x3E0u, XRING_CS35_AMP_GAIN_ZC_MASK);
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_BLOCK_ENABLES, 0x00000001u, 0u);
    return n;
}

static inline xring_audio_hw_err_t
xring_cs35_safe_gain_step_program(xring_cs35_step_t *out,
                                  uint8_t target_gain_db,
                                  uint32_t *out_count)
{
    if (out == NULL || out_count == NULL) {
        return XRING_AUD_ERR_ARG;
    }
    if (target_gain_db > XRING_CS35_O81A_MAX_GAIN_DB) {
        return XRING_AUD_ERR_FENCE;
    }
    uint32_t n = 0u;
    xring_cs35_push(out, &n, XRING_CS35_OP_UPDATE, XRING_CS35_AMP_GAIN,
                    XRING_CS35_AMP_GAIN_ZC_MASK | 0x3E0u,
                    XRING_CS35_AMP_GAIN_ZC_MASK | (((uint32_t)target_gain_db) << 5));
    *out_count = n;
    return XRING_AUD_OK;
}

static inline bool
xring_cs35_check_pll_locked(uint32_t irq1_sts2, uint32_t irq1_eint2)
{
    if ((irq1_eint2 & XRING_CS35_EINT2_PLL_UNLOCK) != 0u &&
        (irq1_sts2 & XRING_CS35_EINT2_PLL_LOCK) == 0u) {
        return false;
    }
    return ((irq1_sts2 & XRING_CS35_EINT2_PLL_LOCK) != 0u) ||
           ((irq1_eint2 & XRING_CS35_EINT2_PLL_LOCK) != 0u);
}

/* Periodic CS35L43 hardware fault check (AMP_SHORT/BST_SHORT/TEMP/OVP/PLL_UNLOCK/IRQ3) */
static inline bool
xring_cs35_check_health_regs(uint32_t eint1,
                             uint32_t eint2,
                             uint32_t sts2,
                             uint32_t eint3,
                             uint32_t *out_fault_bits)
{
    uint32_t faults = 0u;
    if ((eint1 & XRING_CS35_EINT1_ERRORS) != 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_EINT1;
    }
    if ((eint2 & XRING_CS35_EINT2_PLL_UNLOCK) != 0u &&
        (sts2 & XRING_CS35_EINT2_PLL_LOCK) == 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_PLL;
    }
    if ((eint3 & XRING_CS35_EINT3_CRITICAL) != 0u) {
        faults |= XRING_CS35_HEALTH_FAULT_EINT3;
    }
    if (out_fault_bits != NULL) {
        *out_fault_bits = faults;
    }
    return (faults == 0u);
}

/* ========================================================================= */
/* 5b. Microphone Capture Timeline Alignment & O81A TDM9_TX Capture Core     */
/* ========================================================================= */

/* Separate Bank-0 CMA region for future O81A TDM9_TX NORMAL_RECORD capture (64 KiB after playback) */
#define XRING_FK_CAPTURE_CMA_BASE      (XRING_FK_CMA_BASE + 0x00010000ULL)

/* Freestanding pure-integer (hi:lo)/d (0 libgcc __udivti3 references) */
static inline uint64_t
xring_audio_div_u128_by_u64(uint64_t hi, uint64_t lo, uint64_t denom)
{
    if (denom == 0ULL) {
        return 0ULL;
    }
    if (hi >= denom) {
        /* Saturate cleanly on overflow */
        return UINT64_MAX;
    }
    uint64_t rem = hi;
    uint64_t quot = 0ULL;
    for (uint32_t bit = 0u; bit < 64u; ++bit) {
        uint64_t carry = (rem >> 63);
        rem = (rem << 1) | (lo >> 63);
        lo <<= 1;
        quot <<= 1;
        if (carry != 0ULL || rem >= denom) {
            rem -= denom;
            quot |= 1ULL;
        }
    }
    return quot;
}

/* Convert host tick delta to 48 kHz frames using Q32.32 ticks_per_frame */
static inline uint64_t
xring_audio_frames_from_host_delta(uint64_t delta_ticks, uint64_t ticks_per_frame_q32)
{
    if (delta_ticks == 0ULL || ticks_per_frame_q32 == 0ULL) {
        return 0ULL;
    }
    if ((ticks_per_frame_q32 & 0xFFFFFFFFULL) == 0ULL) {
        uint64_t tpf = ticks_per_frame_q32 >> 32;
        return (tpf != 0ULL) ? (delta_ticks / tpf) : 0ULL;
    }
    /* (delta_ticks << 32) / ticks_per_frame_q32 without __udivti3 */
    uint64_t hi = delta_ticks >> 32;
    uint64_t lo = delta_ticks << 32;
    return xring_audio_div_u128_by_u64(hi, lo, ticks_per_frame_q32);
}

/*
 * Align StartInput write cursor to CoreAudio's active mSampleTime timeline (sheng#162 fix):
 * When Output is already running, mInputTime.mSampleTime continues along out_anchor_host,
 * so resetting in_written=0 caused permanent in_misses and silence.
 */
static inline uint64_t
xring_audio_mic_start_frame(bool out_running,
                            uint64_t now_host,
                            uint64_t out_anchor_host,
                            uint64_t ticks_per_frame_q32)
{
    if (!out_running || now_host <= out_anchor_host) {
        return 0ULL;
    }
    return xring_audio_frames_from_host_delta(now_host - out_anchor_host, ticks_per_frame_q32);
}

typedef struct {
    uint64_t cma_base_phys;
    uint32_t period_frames;
    uint16_t period_count;
    uint32_t blk_bytes;     /* 4ch * 16-bit = period_frames * 8 B */
    uint32_t r_off;
    uint32_t w_off_seen;
    uint32_t overruns;
    uint32_t hw_ready;
    bool     capturing;
} xring_audio_capture_state_t;

static inline void
xring_audio_capture_init(xring_audio_capture_state_t *c,
                         uint64_t cma_base_phys,
                         uint32_t period_frames,
                         uint16_t period_count)
{
    if (c == NULL) {
        return;
    }
    c->cma_base_phys = cma_base_phys;
    c->period_frames = period_frames;
    c->period_count = period_count;
    c->blk_bytes = period_frames * 8u; /* O81A TDM9_TX: 4ch * 16-bit */
    c->r_off = 0u;
    c->w_off_seen = 0u;
    c->overruns = 0u;
    c->hw_ready = 0u;
    c->capturing = false;
}

static inline xring_audio_hw_err_t
xring_audio_build_o81a_tdm9_capture_startup(uint64_t cma_base_phys,
                                            uint32_t period_frames,
                                            uint16_t period_count,
                                            uint8_t *out_wire,
                                            size_t wire_cap,
                                            size_t *out_len)
{
    if (out_wire == NULL || period_frames == 0u || period_count == 0u) {
        return XRING_AUD_ERR_ARG;
    }
    uint64_t smem_data_phys = cma_base_phys + (uint64_t)XRING_FK_SMEM_HEAD_SIZE;
    uint64_t total_pcm = (uint64_t)period_frames * 8ULL * (uint64_t)period_count;
    uint32_t paddr32 = 0u;
    if (xring_fk_validate_cma_range(smem_data_phys, total_pcm, true, &paddr32) != XRING_FK_OK) {
        return XRING_AUD_ERR_DMA_BOUNDS;
    }
    uint16_t wlen = 0u;
    xring_fk_status_t st = xring_fk_build_tdm9_mic_startup(
        out_wire, wire_cap, 0u, smem_data_phys, period_frames, period_count, &wlen);
    if (st != XRING_FK_OK) {
        return (st == XRING_FK_ERR_CMA_BOUNDS) ? XRING_AUD_ERR_DMA_BOUNDS : XRING_AUD_ERR_ARG;
    }
    if (out_len != NULL) {
        *out_len = (size_t)wlen;
    }
    return XRING_AUD_OK;
}

/* Pull one 4ch S16_LE TDM9 capture period from ADSP CMA -> mono S16_LE with strict bounds check */
static inline xring_audio_hw_err_t
xring_audio_capture_pull_mono_s16(xring_audio_capture_state_t *c,
                                  volatile uint8_t *cma_va,
                                  uint32_t cma_bytes,
                                  int16_t *dst_mono,
                                  uint32_t max_frames,
                                  uint32_t *out_frames,
                                  uint32_t *out_peak,
                                  uint32_t *out_nonzero)
{
    if (out_frames != NULL) *out_frames = 0u;
    if (out_peak != NULL) *out_peak = 0u;
    if (out_nonzero != NULL) *out_nonzero = 0u;
    if (c == NULL || cma_va == NULL || dst_mono == NULL || !c->capturing || c->period_count == 0u) {
        return XRING_AUD_ERR_STATE;
    }
    uint64_t need_bytes = (uint64_t)XRING_FK_SMEM_HEAD_SIZE + (uint64_t)c->blk_bytes * (uint64_t)c->period_count;
    if (c->blk_bytes == 0u || need_bytes > (uint64_t)cma_bytes) {
        return XRING_AUD_ERR_DMA_BOUNDS;
    }

    uint32_t w_off = xring_audio_smem_head_read_woff(cma_va);
    c->w_off_seen = w_off;
    uint32_t avail = (uint32_t)(w_off - c->r_off);
    if (avail == 0u) {
        return XRING_AUD_OK;
    }
    if (avail > (uint32_t)c->period_count) {
        /* ADSP lapped reader: jump cleanly to latest readable block */
        c->overruns += (avail - (uint32_t)c->period_count);
        c->r_off = w_off - (uint32_t)c->period_count;
    }

    uint32_t slot_idx = c->r_off % (uint32_t)c->period_count;
    const volatile uint8_t *slot_bytes = cma_va + XRING_FK_SMEM_HEAD_SIZE + (slot_idx * c->blk_bytes);
    const volatile int16_t *src4 = (const volatile int16_t *)(const void *)slot_bytes;
    uint32_t nframes = (max_frames < c->period_frames) ? max_frames : c->period_frames;
    uint32_t peak = 0u;
    uint32_t nz = 0u;
    for (uint32_t f = 0u; f < nframes; ++f) {
        /* Primary O81A front-mic pair ch0 + ch1 average (4ch S16 TDM9 frame) */
        int32_t s0 = (int32_t)src4[f * 4u + 0u];
        int32_t s1 = (int32_t)src4[f * 4u + 1u];
        int32_t mono = (s0 + s1) >> 1;
        if (mono > 32767) mono = 32767;
        if (mono < -32768) mono = -32768;
        dst_mono[f] = (int16_t)mono;
        uint32_t mag = (mono < 0) ? (uint32_t)(-mono) : (uint32_t)mono;
        if (mag > peak) peak = mag;
        if (mag != 0u) nz++;
    }

    c->r_off++;
    xring_audio_smem_put_le32_volatile(cma_va + 0u, c->r_off);
    if (out_frames != NULL) *out_frames = nframes;
    if (out_peak != NULL) *out_peak = peak;
    if (out_nonzero != NULL) *out_nonzero = nz;
    return XRING_AUD_OK;
}

/* ========================================================================= */
/* 5c. Pure-Integer IEEE-754 Reciprocal & 24A446 9-Slot Clock Patch Core     */
/* ========================================================================= */

/* Verified byte-exact against iPadOS 27.0.1 (24A446) dyld_shared_cache_arm64e */
#define XRING_F64_BITS_INV_24MHZ       0x3E665E9F80F29212ULL /* 1.0 / 24000000.0 */
#define XRING_F64_BITS_INV_38_4MHZ     0x3E5BF647612F3696ULL /* 1.0 / 38400000.0 */

#define XRING_24A446_CA_FREQ_VA        0x229A6F3D8ULL /* CoreAudio        24e6   */
#define XRING_24A446_CA_INV_VA         0x229A6F580ULL /* CoreAudio        1/24e6 */
#define XRING_24A446_AT_FREQ_VA        0x1B20055D0ULL /* AudioToolbox     24e6   */
#define XRING_24A446_AT_INV_VA         0x1B2005718ULL /* AudioToolbox     1/24e6 */
#define XRING_24A446_ATC_FREQ_VA       0x19F044F70ULL /* AudioToolboxCore 24e6   */
#define XRING_24A446_ATC_INV_VA        0x19F045370ULL /* AudioToolboxCore 1/24e6 */
#define XRING_24A446_AVF_FREQ_VA       0x1BFF79A30ULL /* AVFAudio         24e6   */
#define XRING_24A446_AVF_INV_VA        0x1BFF79A28ULL /* AVFAudio         1/24e6 */
#define XRING_24A446_DSP_INV_VA        0x205CD75C8ULL /* libAudioDSP      1/24e6 */

#define XRING_24A446_CLOCK_SLOT_COUNT  9u

typedef struct {
    const char *tag;
    int64_t     delta_from_ca;
    bool        is_reciprocal;
} xring_audio_clock_slot_desc_t;

static inline const xring_audio_clock_slot_desc_t *
xring_audio_24a446_clock_slot_table(void)
{
    static const xring_audio_clock_slot_desc_t kSlots[XRING_24A446_CLOCK_SLOT_COUNT] = {
        { "CA_F",  (int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_CA_FREQ_VA), false },
        { "CA_I",  (int64_t)(XRING_24A446_CA_INV_VA   - XRING_24A446_CA_FREQ_VA), true  },
        { "AT_F", -(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_AT_FREQ_VA), false },
        { "AT_I", -(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_AT_INV_VA),  true  },
        { "ATC_F",-(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_ATC_FREQ_VA),false },
        { "ATC_I",-(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_ATC_INV_VA), true  },
        { "AVF_F",-(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_AVF_FREQ_VA),false },
        { "AVF_I",-(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_AVF_INV_VA), true  },
        { "DSP_I",-(int64_t)(XRING_24A446_CA_FREQ_VA  - XRING_24A446_DSP_INV_VA), true  },
    };
    return kSlots;
}

/*
 * Pure-integer IEEE-754 binary64 reciprocal encoder: computes exact round-to-nearest-even
 * bit pattern of `1.0 / (double)val` for all integers 1 <= val <= 2^53 with ZERO FP/SIMD
 * instructions and ZERO __udivti3 calls (safe under -mgeneral-regs-only -ffreestanding).
 */
static inline xring_clk_status_t
xring_audio_inv_u64_to_f64_bits(uint64_t val, uint64_t *out_bits)
{
    if (out_bits == NULL || val == 0ULL || val > (1ULL << 53)) {
        return XRING_CLK_ERR_ARG;
    }
    uint32_t k = 63u - (uint32_t)__builtin_clzll(val);
    if (val == (1ULL << k)) {
        uint64_t exp = (uint64_t)(1023u - k);
        *out_bits = exp << 52;
        return XRING_CLK_OK;
    }

    /* 2^k < val < 2^(k+1) <= 2^53 => rem < val < 2^53 => (rem << 1) < 2^54 (no u64 overflow) */
    uint64_t exp = (uint64_t)(1022u - k);
    uint64_t rem = 1ULL << k;
    uint64_t q = 0ULL;
    for (uint32_t bit = 0u; bit < 53u; ++bit) {
        rem <<= 1;
        q <<= 1;
        if (rem >= val) {
            rem -= val;
            q |= 1ULL;
        }
    }

    /* IEEE-754 round-to-nearest-even */
    uint64_t twice_rem = rem << 1;
    if (twice_rem > val || (twice_rem == val && (q & 1ULL) != 0ULL)) {
        q += 1ULL;
        if (q == (1ULL << 53)) {
            q >>= 1;
            exp += 1ULL;
        }
    }
    *out_bits = (exp << 52) | (q & ((1ULL << 52) - 1ULL));
    return XRING_CLK_OK;
}

static inline xring_clk_status_t
xring_audio_derive_24a446_clock_slot_va(uint64_t slid_ca_va,
                                        uint32_t slot_idx,
                                        uint64_t *out_va,
                                        bool *out_is_reciprocal)
{
    if (out_va == NULL || slot_idx >= XRING_24A446_CLOCK_SLOT_COUNT) {
        return XRING_CLK_ERR_ARG;
    }
    if ((slid_ca_va & 0x7ULL) != 0ULL ||
        slid_ca_va < XRING_DYLD_SHARED_VA_MIN ||
        slid_ca_va >= XRING_DYLD_SHARED_VA_MAX) {
        return XRING_CLK_ERR_VA_FENCE;
    }
    const xring_audio_clock_slot_desc_t *tbl = xring_audio_24a446_clock_slot_table();
    int64_t delta = tbl[slot_idx].delta_from_ca;
    uint64_t va = 0ULL;
    if (delta >= 0) {
        uint64_t udelta = (uint64_t)delta;
        if (slid_ca_va > UINT64_MAX - udelta) {
            return XRING_CLK_ERR_VA_FENCE;
        }
        va = slid_ca_va + udelta;
    } else {
        uint64_t udelta = (uint64_t)(-delta);
        if (slid_ca_va < udelta) {
            return XRING_CLK_ERR_VA_FENCE;
        }
        va = slid_ca_va - udelta;
    }
    if ((va & 0x7ULL) != 0ULL || va < XRING_DYLD_SHARED_VA_MIN || va >= XRING_DYLD_SHARED_VA_MAX) {
        return XRING_CLK_ERR_VA_FENCE;
    }
    *out_va = va;
    if (out_is_reciprocal != NULL) {
        *out_is_reciprocal = tbl[slot_idx].is_reciprocal;
    }
    return XRING_CLK_OK;
}

static inline xring_clk_status_t
xring_audio_validate_clock_slot(uint64_t target_va,
                                uint64_t seen_bits,
                                uint64_t target_hz,
                                bool is_reciprocal,
                                uint64_t *out_new_bits)
{
    if (out_new_bits == NULL || target_hz == 0ULL) {
        return XRING_CLK_ERR_ARG;
    }
    if ((target_va & 0x7ULL) != 0ULL ||
        target_va < XRING_DYLD_SHARED_VA_MIN ||
        target_va >= XRING_DYLD_SHARED_VA_MAX) {
        return XRING_CLK_ERR_VA_FENCE;
    }
    uint64_t new_bits = 0ULL;
    xring_clk_status_t st = is_reciprocal
                          ? xring_audio_inv_u64_to_f64_bits(target_hz, &new_bits)
                          : xring_clk_u64_to_f64_bits(target_hz, &new_bits);
    if (st != XRING_CLK_OK) {
        return st;
    }
    const uint64_t expected_24m = is_reciprocal ? XRING_F64_BITS_INV_24MHZ : XRING_F64_BITS_24MHZ;
    if (seen_bits != expected_24m && seen_bits != new_bits) {
        return XRING_CLK_ERR_VALUE_MISMATCH;
    }
    *out_new_bits = new_bits;
    return XRING_CLK_OK;
}

/* ========================================================================= */
/* 6. Deterministic Zero-MMIO In-Kernel EL1 Selftest (8/8, QEMU-Safe)        */
/* ========================================================================= */

#define XRING_AUD_HW_SELFTEST_TOTAL    8u

/* Zero-MMIO self-test stub callbacks for ADSP boot ops regression guard */
static inline uint32_t xring_audio_st_dummy_rd32(void *ctx, uint32_t off)
{
    (void)ctx;
    (void)off;
    return 0u;
}
static inline void xring_audio_st_dummy_wr32(void *ctx, uint32_t off, uint32_t val)
{
    (void)ctx;
    (void)off;
    (void)val;
}

static inline int
xring_audio_hw_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;

    /* 1. ADSP image magic, RED-4 bounds, and vote_mng ch2 + lpis_wr32 ops constructor guard */
    {
        xring_adsp_boot_ops_t aops;
        bool ops_ok =
            (xring_audio_make_adsp_boot_ops(&aops, xring_audio_st_dummy_rd32, xring_audio_st_dummy_wr32, NULL,
                                            xring_audio_st_dummy_rd32, NULL, NULL, NULL, NULL, 0u, 0u) == XRING_AUD_ERR_ARG) &&
            (xring_audio_make_adsp_boot_ops(&aops, xring_audio_st_dummy_rd32, xring_audio_st_dummy_wr32, NULL,
                                            xring_audio_st_dummy_rd32, xring_audio_st_dummy_wr32, NULL, NULL, NULL, 0u, 0u) == XRING_AUD_OK) &&
            (aops.lpis_wr32 != NULL) &&
            (aops.vote_ch == XRING_VOTE_MNG_ASP_CH) &&
            (xring_vote_mng_m1_msg_off(aops.vote_ch, 0u) == 0x38u);
        if (ops_ok &&
            xring_audio_hw_validate_adsp_image(XRING_ADSP_IMG_MAGIC,
                                               XRING_ADSP_IMG_PHYS,
                                               XRING_ADSP_RUN_PHYS,
                                               XRING_ADSP_IMG_SIZE) == XRING_AUD_OK &&
            xring_audio_hw_validate_adsp_image(0u, XRING_ADSP_IMG_PHYS,
                                               XRING_ADSP_RUN_PHYS,
                                               XRING_ADSP_IMG_SIZE) == XRING_AUD_ERR_IMG_MAGIC &&
            xring_audio_hw_validate_adsp_image(XRING_ADSP_IMG_MAGIC, 0x100000000ULL,
                                               XRING_ADSP_RUN_PHYS,
                                               XRING_ADSP_IMG_SIZE) == XRING_AUD_ERR_FENCE) {
            passed++;
        }
    }

    /* 2. RED-2 mldo8 single-register allowlist */
    if (xring_audio_mldo8_write_fence(0x0Fu, 0x0A1Cu, 0x20u, 0x21u) == XRING_AUD_OK &&
        xring_audio_mldo8_write_fence(0x0Eu, 0x0A1Cu, 0x00u, 0x01u) == XRING_AUD_ERR_FENCE &&
        xring_audio_mldo8_write_fence(0x0Fu, 0x2000u, 0x00u, 0x01u) == XRING_AUD_ERR_FENCE &&
        xring_audio_mldo8_write_fence(0x0Fu, 0x0A1Cu, 0x00u, 0x03u) == XRING_AUD_ERR_FENCE) {
        passed++;
    }

    /* 3. Packed unaligned adsp_pcm_smem_head (len at byte +9) + pure-int 1/38.4MHz clock slot fence */
    {
        uint8_t head[XRING_FK_SMEM_HEAD_SIZE];
        xring_audio_smem_head_init(head, 7680u);
        xring_audio_smem_head_write_woff(head, 3u, 7680u);
        uint32_t raw9 = (uint32_t)head[9] | ((uint32_t)head[10] << 8) |
                        ((uint32_t)head[11] << 16) | ((uint32_t)head[12] << 24);
        uint64_t inv24 = 0ULL, inv38 = 0ULL, out_b = 0ULL;
        bool clk_ok = (xring_audio_inv_u64_to_f64_bits(XRING_APPLE_HOST_CLOCK_HZ, &inv24) == XRING_CLK_OK) &&
                      (inv24 == XRING_F64_BITS_INV_24MHZ) &&
                      (xring_audio_inv_u64_to_f64_bits(XRING_O1_CNTFRQ_HZ, &inv38) == XRING_CLK_OK) &&
                      (inv38 == XRING_F64_BITS_INV_38_4MHZ) &&
                      (xring_audio_validate_clock_slot(XRING_24A446_AT_INV_VA, XRING_F64_BITS_INV_24MHZ,
                                                       XRING_O1_CNTFRQ_HZ, true, &out_b) == XRING_CLK_OK) &&
                      (out_b == XRING_F64_BITS_INV_38_4MHZ) &&
                      (xring_audio_validate_clock_slot(XRING_24A446_AT_INV_VA, 0x12345678ULL,
                                                       XRING_O1_CNTFRQ_HZ, true, &out_b) == XRING_CLK_ERR_VALUE_MISMATCH);
        if (xring_audio_smem_head_read_roff(head) == 0u &&
            xring_audio_smem_head_read_woff(head) == 3u &&
            xring_audio_smem_head_read_len(head) == 7680u &&
            raw9 == 7680u && clk_ok) {
            passed++;
        }
    }

    /* 4. O81A TDM7 playback + TDM9 capture STARTUP_INFO_VER_02 & mic timeline sync */
    {
        uint8_t wire[129];
        uint8_t cap_wire[129];
        size_t wlen = 0u, clen = 0u;
        uint64_t mid_start = xring_audio_mic_start_frame(true, 38400000ULL + 800000ULL, 38400000ULL,
                                                         (800ULL << 32));
        if (xring_audio_build_o81a_tdm7_startup(0x5F800000ULL, 480u, 8u, wire, sizeof(wire), &wlen) == XRING_AUD_OK &&
            wlen == 129u &&
            wire[0] == XRING_FK_SCENE_FAST_PLAY &&
            wire[2] == XRING_FK_CMD_SCENE_STARTUP &&
            wire[14] == 32u && /* strm_info.bit_width == 32 */
            xring_audio_build_o81a_tdm7_startup(0x40000000ULL, 480u, 8u, wire, sizeof(wire), &wlen) == XRING_AUD_ERR_DMA_BOUNDS &&
            xring_audio_build_o81a_tdm9_capture_startup(XRING_FK_CAPTURE_CMA_BASE, 480u, 8u, cap_wire, sizeof(cap_wire), &clen) == XRING_AUD_OK &&
            clen == 129u &&
            cap_wire[0] == XRING_FK_SCENE_NORMAL_RECORD &&
            mid_start == 1000ULL &&
            xring_audio_mic_start_frame(false, 38400000ULL + 800000ULL, 38400000ULL, (800ULL << 32)) == 0ULL) {
            passed++;
        }
    }

    /* 5. PL320 DR word packing + 14-byte RTC reply + MBX align fence + 9-slot VA derivation */
    {
        xring_fk_msg_header_t req;
        req.scene_id = XRING_FK_SCENE_FAST_PLAY;
        req.ins_id = 0u;
        req.cmd_id = XRING_FK_CMD_GET_RTC_TIME;
        req.func_id = 0u;
        req.len = 8u;
        req.result = 0u;
        req.msg_source = 0u;
        uint8_t rtc[14];
        size_t rlen = 0u;
        uint32_t dr[XRING_PL320_MAX_DATA_REGS];
        uint32_t wc = 0u;
        volatile uint8_t *unaligned_va = (volatile uint8_t *)(uintptr_t)0x49280001u;
        uint64_t dsp_va = 0ULL;
        bool is_rec = false;
        bool v14_ok =
            (xring_audio_mbx_init_volatile(unaligned_va) == XRING_IPC_ERR_MBX_ALIGN) &&
            (xring_audio_mbx_put_volatile(unaligned_va, XRING_MBX_CH_AP_DSP, rtc, 8u) == XRING_IPC_ERR_MBX_ALIGN) &&
            (xring_audio_derive_24a446_clock_slot_va(XRING_24A446_CA_FREQ_VA, 8u, &dsp_va, &is_rec) == XRING_CLK_OK) &&
            (dsp_va == XRING_24A446_DSP_INV_VA) && is_rec;
        if (v14_ok &&
            xring_audio_ipc_build_rtc_reply(&req, 126u, 11u, 9u, 12u, 30u, 45u, rtc, &rlen) == XRING_AUD_OK &&
            rlen == 14u && rtc[2] == XRING_FK_CMD_SEND_RTC_TIME && rtc[8] == 126u) {
            xring_audio_ipc_pack_dr_words(rtc, rlen, dr, &wc);
            if (wc == 4u && (dr[0] & 0xFFu) == XRING_FK_SCENE_FAST_PLAY) {
                passed++;
            }
        }
    }

    /* 6. Pure-integer O81A S16 -> TDM4 S32 spatial upmix [R, R, L, L] */
    {
        int16_t src[4] = { 1000, -2000, -32768, 32767 };
        int32_t dst[8];
        xring_audio_upmix_s16_stereo_to_o81a_tdm4_s32(src, dst, 2u);
        if (dst[0] == xring_audio_s16_to_s32(-2000) &&
            dst[1] == dst[0] &&
            dst[2] == xring_audio_s16_to_s32(1000) &&
            dst[3] == dst[2] &&
            dst[4] == xring_audio_s16_to_s32(32767) &&
            dst[6] == xring_audio_s16_to_s32(-32768)) {
            passed++;
        }
    }

    /* 7. CS35L43 silent pre-init fence, PLL (6.144 MHz -> 0x28 / 0x00021012), deferred unmute & RED-5 */
    {
        uint8_t pcode = 0u;
        uint32_t fs0 = 0u;
        xring_cs35_init_cfg_t cfg = xring_o81a_amp_default_cfg(0u);
        cfg.word_bits = 32u;
        cfg.slot_bits = 32u;
        cfg.gain_db = 0u;
        xring_cs35_init_cfg_t bad = cfg;
        bad.gpio2_src_sel = XRING_CS35_GP2_PUSH_PULL_LO;
        xring_cs35_step_t steps[XRING_AUD_CS35_FULL_MAX_STEPS];
        xring_cs35_step_t unmute[4];
        xring_cs35_step_t mute_only[4];
        uint32_t n = 0u, un = 0u;
        if (xring_audio_cs35_devid_is_valid(XRING_CS35_DEVID_L43_20BIT) &&
            xring_audio_cs35_devid_is_valid(XRING_CS35_DEVID_20BIT) &&
            !xring_audio_cs35_devid_is_valid(0u) &&
            !xring_audio_cs35_devid_is_valid(0xFFFFFFFFu) &&
            !xring_audio_cs35_devid_is_valid(0x00035A41u) &&
            xring_cs35_lookup_pll_bclk(6144000u, &pcode, &fs0) == XRING_AUD_OK &&
            pcode == 0x28u && fs0 == 0x00021012u &&
            xring_cs35_o81a_full_hw_init_program(steps, XRING_AUD_CS35_FULL_MAX_STEPS, &cfg, 6144000u, &n) == XRING_AUD_OK &&
            n >= 30u &&
            steps[2].reg == XRING_CS35_BLOCK_ENABLES && steps[2].value == 0u &&
            steps[3].reg == XRING_CS35_GLOBAL_ENABLES && steps[3].value == 0u &&
            xring_cs35_o81a_full_hw_init_program(steps, XRING_AUD_CS35_FULL_MAX_STEPS, &bad, 6144000u, &n) == XRING_AUD_ERR_FENCE &&
            xring_cs35_o81a_unmute_program(unmute, XRING_CS35_O81A_SAFE_PLAY_DB, &un) == XRING_AUD_OK &&
            un == 2u && unmute[0].reg == XRING_CS35_DACPCM1_INPUT && unmute[0].value == XRING_CS35_INPUT_SRC_ASPRX1 &&
            xring_cs35_o81a_mute_only_program(mute_only) == 3u) {
            passed++;
        }
    }

    /* 8. CS35L43 safe gain <= 18 dB, PLL lock, health fault check & sticky first-fault latch */
    {
        xring_cs35_step_t gstep[2];
        uint32_t gn = 0u;
        uint32_t fbits = 0u;
        xring_audio_first_fault_t ff;
        xring_audio_first_fault_reset(&ff);
        bool r1 = xring_audio_first_fault_record(&ff, XRING_AUD_STAGE_CS35_INIT, 1u, XRING_AUD_ERR_CS35_FAULT,
                                                 2u, XRING_CS35_IRQ1_EINT_1, 0x00400000u, -16);
        bool r2 = xring_audio_first_fault_record(&ff, XRING_AUD_STAGE_FAULT, 9u, XRING_AUD_ERR_STATE,
                                                 5u, 0u, 0u, -15);
        if (xring_cs35_safe_gain_step_program(gstep, XRING_CS35_O81A_SAFE_PLAY_DB, &gn) == XRING_AUD_OK &&
            gn == 1u &&
            xring_cs35_safe_gain_step_program(gstep, 19u, &gn) == XRING_AUD_ERR_FENCE &&
            xring_cs35_check_pll_locked(XRING_CS35_EINT2_PLL_LOCK, 0u) &&
            !xring_cs35_check_pll_locked(0u, XRING_CS35_EINT2_PLL_UNLOCK) &&
            xring_cs35_check_health_regs(0u, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits) && fbits == 0u &&
            !xring_cs35_check_health_regs(0x00400000u, 0u, XRING_CS35_EINT2_PLL_LOCK, 0u, &fbits) &&
            (fbits & XRING_CS35_HEALTH_FAULT_EINT1) != 0u &&
            r1 && !r2 && ff.valid == 1u && ff.amp_idx == 2u && ff.err == XRING_AUD_ERR_CS35_FAULT) {
            passed++;
        }
    }

    if (out_passed != NULL) {
        *out_passed = passed;
    }
    return (passed == XRING_AUD_HW_SELFTEST_TOTAL) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_AUDIO_HW_BRINGUP_CORE_H */
