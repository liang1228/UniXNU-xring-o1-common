/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringPl320IpcCore.h — Pure C11 Freestanding ARM PL320-Style Mailbox Core
 *                       for XRING O1 PERI_IPC1_NS@0xEC011000 & MBX_MEM Ring Queue.
 *
 * Verified verbatim against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.3, §2.4, §4.5, §5.1)
 *   - references/violin-v-oss/platform/O1/ipc_reg.h
 *   - references/violin-v-oss/platform/O1/ipc_resource.h
 *   - references/violin-v-oss/xring-modules/drivers/ipc/ipc_driver/{xr_ipc_controller.c,xr_mbox.h}
 *   - references/violin-v-oss/xring-modules/include/soc/xring/ipc/xr_ipc.h
 *   - references/violin-v-oss/xring-modules/drivers/audio/common/{fk-audio-mailbox.h,fk-audio-mailbox.c,fk-audio-memlayout.h}
 *   - outputs/device-baseline-20261124/running-fdt.dts (xring_ipc@40020000 / PERI_NS_AP_ADSP_AUDIO@5)
 */
#ifndef XRING_PL320_IPC_CORE_H
#define XRING_PL320_IPC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- PERI_IPC1_NS & LPIS_IPC_NS Physical Geometry ---- */
#define XRING_PERI_IPC1_NS_BASE          0xEC011000ULL
#define XRING_PERI_IPC1_NS_SIZE          0x00001000ULL
#define XRING_LPIS_IPC_NS_BASE           0xE1509000ULL
#define XRING_LPIS_IPC_NS_SIZE           0x00001000ULL

/* PrimeCell Peripheral ID (IPCMPERIPHID0..3 @ +0xFE0..+0xFEC) */
#define XRING_PL320_PERIPHID_EXPECTED    0x00041320u
#define XRING_PL320_PERIPHID_MASK        0x000FFFFFu

/* PERI_NS_AP_ADSP_AUDIO@5 (running-fdt.dts:18769-18783) */
#define XRING_AUDIO_IPC_VC_ID            5u
#define XRING_AUDIO_IPC_TX_MBOX          5u
#define XRING_AUDIO_IPC_RX_MBOX          18u /* 0x12 */
#define XRING_AUDIO_IPC_DST_CHN_ID       23u /* 0x17 IPC_CHN_PERI_NS0_AP_ADSP_0 */
#define XRING_AUDIO_IPC_SRC_CHN_ID       2u  /* 0x02 IPC_CHN_PERI_NS0_ADSP_AP_0 */
#define XRING_AUDIO_IPC_GIC_SPI          611u /* 0x263, level high */
#define XRING_AUDIO_IPC_FAST_ACK         1u
#define XRING_AUDIO_IPC_BYPASS_PROT      1u
#define XRING_AUDIO_IPC_CAPABILITY       15u /* MBOX_MAX_DATA_REG */

/* AO_NS_ADSP_AP_WACKUP (LPIS_IPC_NS@0xE1509000) */
#define XRING_AUDIO_WAKEUP_VC_ID         72u /* 0x48 */
#define XRING_AUDIO_WAKEUP_TX_MBOX       4u
#define XRING_AUDIO_WAKEUP_RX_MBOX       18u
#define XRING_AUDIO_WAKEUP_GIC_SPI       4u

/* PL320 Register Offsets (platform/O1/ipc_reg.h) */
#define XRING_PL320_MAX_MBOX             32u
#define XRING_PL320_MAX_CHN              32u
#define XRING_PL320_RAW_DATA_REGS        7u  /* DR0..DR6 at m*0x40 + 0x24 */
#define XRING_PL320_NEW_DATA_REGS        8u  /* DR7..DR14 at 0xA00 + m*0x20 */
#define XRING_PL320_MAX_DATA_REGS        15u /* 60 bytes */
#define XRING_PL320_MAX_MSG_BYTES        60u
#define XRING_PL320_SRC_WRITE_RETRIES    10u /* IPCMxSOURCE_WRITE_COUNT */

#define XRING_PL320_MODE_MANUAL_ACK      0u /* IPC_MBOX_SEND_MSG */
#define XRING_PL320_MODE_AUTO_ACK        1u /* IPC_MBOX_SEND_RESP */

#define XRING_PL320_SEND_INACTIVE        0x00u
#define XRING_PL320_SEND_MSG2DST         0x01u
#define XRING_PL320_SEND_MSG2SRC         0x02u

#define XRING_PL320_IPCMxSOURCE(m)       ((uint32_t)(m) * 0x40u)
#define XRING_PL320_IPCMxDSET(m)         (((uint32_t)(m) * 0x40u) + 0x004u)
#define XRING_PL320_IPCMxDCLEAR(m)       (((uint32_t)(m) * 0x40u) + 0x008u)
#define XRING_PL320_IPCMxDSTATUS(m)      (((uint32_t)(m) * 0x40u) + 0x00Cu)
#define XRING_PL320_IPCMxMODE(m)         (((uint32_t)(m) * 0x40u) + 0x010u)
#define XRING_PL320_IPCMxMSET(m)         (((uint32_t)(m) * 0x40u) + 0x014u)
#define XRING_PL320_IPCMxMCLEAR(m)       (((uint32_t)(m) * 0x40u) + 0x018u)
#define XRING_PL320_IPCMxMSTATUS(m)      (((uint32_t)(m) * 0x40u) + 0x01Cu)
#define XRING_PL320_IPCMxSEND(m)         (((uint32_t)(m) * 0x40u) + 0x020u)
#define XRING_PL320_IPCMxDR(m, dr)       (((uint32_t)(m) * 0x40u) + ((uint32_t)(dr) * 4u) + 0x024u)
#define XRING_PL320_IPCMMIS(chn)         (((uint32_t)(chn) * 8u) + 0x800u)
#define XRING_PL320_IPCMRIS(chn)         (((uint32_t)(chn) * 8u) + 0x804u)
#define XRING_PL320_IPCM_CFG_STAT        0x0900u
#define XRING_PL320_IPCMxDR_NEW(m, dr)   (((uint32_t)(m) * 0x20u) + ((uint32_t)(dr) * 4u) + 0x0A00u)
#define XRING_PL320_PERIPHID0            0x0FE0u
#define XRING_PL320_PERIPHID1            0x0FE4u
#define XRING_PL320_PERIPHID2            0x0FE8u
#define XRING_PL320_PERIPHID3            0x0FECu

/* ---- Shared-Memory Audio Mailbox Ring Layout (0x49180000 + 0x100000 = 0x49280000) ---- */
#define XRING_MBX_STATIC_SHARE_BASE      0x49180000ULL
#define XRING_MBX_CAL_MEM_SIZE           0x00100000ULL
#define XRING_MBX_MEM_BASE               (XRING_MBX_STATIC_SHARE_BASE + XRING_MBX_CAL_MEM_SIZE) /* 0x49280000 */
#define XRING_MBX_MEM_SIZE               0x00004000u /* 16 KiB (MBH_MAX_SIZE) */
#define XRING_MBX_BLK_SIZE               256u        /* MBX_BLK_SIZE */
#define XRING_MBX_AP_DSP_BLKS            12u         /* AP_DSP_MBX_BLK_NUM */
#define XRING_MBX_DSP_AP_BLKS            28u         /* DSP_AP_MBX_BLK_NUM */

typedef enum {
    XRING_IPC_OK = 0,
    XRING_IPC_ERR_ARG = -1,
    XRING_IPC_ERR_PERIPHID = -2,
    XRING_IPC_ERR_BUSY = -3,
    XRING_IPC_ERR_SOURCE_CLAIM = -4,
    XRING_IPC_ERR_TIMEOUT = -5,
    XRING_IPC_ERR_NO_MSG = -6,
    XRING_IPC_ERR_MBX_BOUNDS = -7,
    XRING_IPC_ERR_MBX_ALIGN = -8,
    XRING_IPC_ERR_MBX_FULL = -9,
    XRING_IPC_ERR_MBX_EMPTY = -10,
    XRING_IPC_ERR_MBX_CORRUPT = -11
} xring_ipc_status_t;

typedef enum {
    XRING_MBX_CH_AP_DSP = 0,
    XRING_MBX_CH_DSP_AP = 1,
    XRING_MBX_CH_MAX = 2
} xring_mbx_ch_t;

typedef struct __attribute__((packed)) {
    uint32_t msg_base;
    uint16_t mbx_blk_num;
    uint16_t mbx_blk_size;
    uint32_t put_msg_cnt;
    uint32_t put_msg_idx;
    uint32_t get_msg_cnt;
    uint32_t get_msg_idx;
    uint32_t ov_flag;
    uint32_t reserved;
} xring_aud_mbx_head_t;

#ifdef __cplusplus
#define XRING_PL320_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define XRING_PL320_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

XRING_PL320_STATIC_ASSERT(sizeof(xring_aud_mbx_head_t) == 32u, "aud_mbx_head must be exactly 32 bytes");

#define XRING_MBX_AP_DSP_OFF             0u
#define XRING_MBX_AP_DSP_SPAN            ((uint32_t)sizeof(xring_aud_mbx_head_t) + (XRING_MBX_AP_DSP_BLKS * XRING_MBX_BLK_SIZE)) /* 3104 B */
#define XRING_MBX_DSP_AP_OFF             XRING_MBX_AP_DSP_SPAN
#define XRING_MBX_DSP_AP_SPAN            ((uint32_t)sizeof(xring_aud_mbx_head_t) + (XRING_MBX_DSP_AP_BLKS * XRING_MBX_BLK_SIZE)) /* 7200 B */
#define XRING_MBX_TOTAL_USED_BYTES       (XRING_MBX_AP_DSP_SPAN + XRING_MBX_DSP_AP_SPAN) /* 10304 B <= 16384 B */

XRING_PL320_STATIC_ASSERT(XRING_MBX_TOTAL_USED_BYTES <= XRING_MBX_MEM_SIZE, "MBX channels must fit in 16 KiB MBX_MEM");

typedef uint32_t (*xring_pl320_rd32_fn)(void *ctx, uint32_t offset);
typedef void (*xring_pl320_wr32_fn)(void *ctx, uint32_t offset, uint32_t value);
typedef void (*xring_pl320_delay_us_fn)(void *ctx, uint32_t us);

typedef struct {
    uint32_t vc_id;
    uint32_t tx_mbox;
    uint32_t rx_mbox;
    uint32_t dst_chn_id;
    uint32_t src_chn_id;
    uint32_t gic_spi;
    uint32_t capability;
    bool fast_ack;
    bool bypass_prot;
} xring_pl320_chan_cfg_t;

typedef struct {
    xring_pl320_rd32_fn rd32;
    xring_pl320_wr32_fn wr32;
    xring_pl320_delay_us_fn delay_us;
    void *ctx;
    xring_pl320_chan_cfg_t cfg;
    uint32_t ack_poll_limit;
    uint32_t busy_poll_limit;
} xring_pl320_client_t;

static inline xring_pl320_chan_cfg_t xring_pl320_audio_default_cfg(void)
{
    xring_pl320_chan_cfg_t c;
    c.vc_id = XRING_AUDIO_IPC_VC_ID;
    c.tx_mbox = XRING_AUDIO_IPC_TX_MBOX;
    c.rx_mbox = XRING_AUDIO_IPC_RX_MBOX;
    c.dst_chn_id = XRING_AUDIO_IPC_DST_CHN_ID;
    c.src_chn_id = XRING_AUDIO_IPC_SRC_CHN_ID;
    c.gic_spi = XRING_AUDIO_IPC_GIC_SPI;
    c.capability = XRING_AUDIO_IPC_CAPABILITY;
    c.fast_ack = true;
    c.bypass_prot = true;
    return c;
}

static inline uint32_t xring_pl320_chn_mask(uint32_t chn_id)
{
    return (chn_id < XRING_PL320_MAX_CHN) ? (1u << chn_id) : 0u;
}

static inline uint32_t xring_pl320_pack_mset(uint32_t dst_chn_id, uint32_t src_chn_id)
{
    return xring_pl320_chn_mask(dst_chn_id) | xring_pl320_chn_mask(src_chn_id);
}

static inline uint32_t xring_pl320_dr_offset(uint32_t mbox_id, uint32_t word_idx)
{
    if (word_idx < XRING_PL320_RAW_DATA_REGS) {
        return XRING_PL320_IPCMxDR(mbox_id, word_idx);
    }
    return XRING_PL320_IPCMxDR_NEW(mbox_id, word_idx - XRING_PL320_RAW_DATA_REGS);
}

static inline bool xring_pl320_cfg_valid(const xring_pl320_chan_cfg_t *cfg)
{
    if (cfg == NULL) {
        return false;
    }
    return (cfg->tx_mbox < XRING_PL320_MAX_MBOX) &&
           (cfg->rx_mbox < XRING_PL320_MAX_MBOX) &&
           (cfg->tx_mbox != cfg->rx_mbox) &&
           (cfg->dst_chn_id < XRING_PL320_MAX_CHN) &&
           (cfg->src_chn_id < XRING_PL320_MAX_CHN) &&
           (cfg->dst_chn_id != cfg->src_chn_id) &&
           (cfg->capability > 0u) &&
           (cfg->capability <= XRING_PL320_MAX_DATA_REGS);
}

/* Strictly read-only PrimeCell Peripheral ID probe (0x00041320). */
static inline xring_ipc_status_t xring_pl320_probe_id(xring_pl320_rd32_fn rd32,
                                                      void *ctx,
                                                      uint32_t *out_periphid)
{
    if (rd32 == NULL) {
        return XRING_IPC_ERR_ARG;
    }
    uint32_t id = (rd32(ctx, XRING_PL320_PERIPHID0) & 0xFFu)
                | ((rd32(ctx, XRING_PL320_PERIPHID1) & 0xFFu) << 8)
                | ((rd32(ctx, XRING_PL320_PERIPHID2) & 0xFFu) << 16)
                | ((rd32(ctx, XRING_PL320_PERIPHID3) & 0xFFu) << 24);
    if (out_periphid != NULL) {
        *out_periphid = id;
    }
    return ((id & XRING_PL320_PERIPHID_MASK) == XRING_PL320_PERIPHID_EXPECTED)
         ? XRING_IPC_OK : XRING_IPC_ERR_PERIPHID;
}

/* Claim tx_mbox via IPCMxSOURCE (xr_ipc_controller.c:453-498). */
static inline xring_ipc_status_t xring_pl320_ensure_channel(const xring_pl320_client_t *cli)
{
    if (cli == NULL || cli->rd32 == NULL || cli->wr32 == NULL || !xring_pl320_cfg_valid(&cli->cfg)) {
        return XRING_IPC_ERR_ARG;
    }
    uint32_t m = cli->cfg.tx_mbox;
    uint32_t src_mask = xring_pl320_chn_mask(cli->cfg.src_chn_id);
    uint32_t busy_limit = (cli->busy_poll_limit != 0u) ? cli->busy_poll_limit : 300u;

    uint32_t cur_src = 0u;
    for (uint32_t i = 0u; i < busy_limit; ++i) {
        cur_src = cli->rd32(cli->ctx, XRING_PL320_IPCMxSOURCE(m));
        if (cur_src == 0u) {
            break;
        }
        if (cli->delay_us != NULL) {
            cli->delay_us(cli->ctx, 1000u);
        }
    }
    if (cur_src != 0u) {
        return XRING_IPC_ERR_BUSY;
    }

    for (uint32_t i = 0u; i < XRING_PL320_SRC_WRITE_RETRIES; ++i) {
        cli->wr32(cli->ctx, XRING_PL320_IPCMxSOURCE(m), src_mask);
        if (cli->rd32(cli->ctx, XRING_PL320_IPCMxSOURCE(m)) == src_mask) {
            return XRING_IPC_OK;
        }
        if (cli->delay_us != NULL) {
            cli->delay_us(cli->ctx, 10u);
        }
    }
    return XRING_IPC_ERR_SOURCE_CLAIM;
}

/* Program MODE/DSET/MSET, load DR0..DR14 (zero-padding tail), ring SEND=MSG2DST, wait ACK, release. */
static inline xring_ipc_status_t xring_pl320_send_sync(const xring_pl320_client_t *cli,
                                                       const uint32_t *words,
                                                       uint32_t word_count,
                                                       uint32_t ack_mode)
{
    if (cli == NULL || cli->rd32 == NULL || cli->wr32 == NULL || !xring_pl320_cfg_valid(&cli->cfg)) {
        return XRING_IPC_ERR_ARG;
    }
    if (words == NULL || word_count == 0u || word_count > cli->cfg.capability) {
        return XRING_IPC_ERR_ARG;
    }
    if (ack_mode != XRING_PL320_MODE_MANUAL_ACK && ack_mode != XRING_PL320_MODE_AUTO_ACK) {
        return XRING_IPC_ERR_ARG;
    }

    xring_ipc_status_t st = xring_pl320_ensure_channel(cli);
    if (st != XRING_IPC_OK) {
        return st;
    }

    uint32_t m = cli->cfg.tx_mbox;
    cli->wr32(cli->ctx, XRING_PL320_IPCMxMODE(m), ack_mode);
    cli->wr32(cli->ctx, XRING_PL320_IPCMxDSET(m), xring_pl320_chn_mask(cli->cfg.dst_chn_id));
    cli->wr32(cli->ctx, XRING_PL320_IPCMxMSET(m), xring_pl320_pack_mset(cli->cfg.dst_chn_id, cli->cfg.src_chn_id));

    for (uint32_t i = 0u; i < word_count; ++i) {
        cli->wr32(cli->ctx, xring_pl320_dr_offset(m, i), words[i]);
    }
    for (uint32_t i = word_count; i < cli->cfg.capability; ++i) {
        cli->wr32(cli->ctx, xring_pl320_dr_offset(m, i), 0u);
    }

    cli->wr32(cli->ctx, XRING_PL320_IPCMxSEND(m), XRING_PL320_SEND_MSG2DST);

    /* Wait for MSG2SRC ack (xr_ipc_controller.c:246-257) */
    uint32_t ack_limit = (cli->ack_poll_limit != 0u) ? cli->ack_poll_limit : 300u;
    bool acked = false;
    for (uint32_t i = 0u; i < ack_limit; ++i) {
        uint32_t send_st = cli->rd32(cli->ctx, XRING_PL320_IPCMxSEND(m));
        if ((send_st & XRING_PL320_SEND_MSG2SRC) != 0u) {
            acked = true;
            break;
        }
        if (cli->delay_us != NULL) {
            cli->delay_us(cli->ctx, 1000u);
        }
    }

    /* Always clear SEND and release SOURCE on completion or timeout cleanup */
    cli->wr32(cli->ctx, XRING_PL320_IPCMxSEND(m), XRING_PL320_SEND_INACTIVE);
    cli->wr32(cli->ctx, XRING_PL320_IPCMxSOURCE(m), 0u);

    return acked ? XRING_IPC_OK : XRING_IPC_ERR_TIMEOUT;
}

/* Poll & receive incoming message on rx_mbox (xr_ipc_controller.c:259-367, 507-520). */
static inline xring_ipc_status_t xring_pl320_poll_recv(const xring_pl320_client_t *cli,
                                                       uint32_t *out_words,
                                                       uint32_t max_words,
                                                       bool *out_is_msg)
{
    if (cli == NULL || cli->rd32 == NULL || cli->wr32 == NULL ||
        out_words == NULL || !xring_pl320_cfg_valid(&cli->cfg) || max_words < cli->cfg.capability) {
        return XRING_IPC_ERR_ARG;
    }

    uint32_t rm = cli->cfg.rx_mbox;
    uint32_t send_st = cli->rd32(cli->ctx, XRING_PL320_IPCMxSEND(rm));
    if (send_st != XRING_PL320_SEND_MSG2DST) {
        return XRING_IPC_ERR_NO_MSG;
    }

    uint32_t mode = cli->rd32(cli->ctx, XRING_PL320_IPCMxMODE(rm));
    if (out_is_msg != NULL) {
        *out_is_msg = (mode == XRING_PL320_MODE_MANUAL_ACK);
    }

    for (uint32_t i = 0u; i < cli->cfg.capability; ++i) {
        out_words[i] = cli->rd32(cli->ctx, xring_pl320_dr_offset(rm, i));
    }

    /* Clear interrupt in DCLEAR and send manual ACK if MODE == MANUAL_ACK */
    cli->wr32(cli->ctx, XRING_PL320_IPCMxDCLEAR(rm), xring_pl320_chn_mask(cli->cfg.src_chn_id));
    if (mode == XRING_PL320_MODE_MANUAL_ACK) {
        cli->wr32(cli->ctx, XRING_PL320_IPCMxSEND(rm), XRING_PL320_SEND_MSG2SRC);
    }
    return XRING_IPC_OK;
}

/* ---- MBX_MEM (0x49280000, 16 KiB) Slot Bounds, Alignment & Queue Helpers ---- */

static inline uint32_t xring_mbx_ch_offset(xring_mbx_ch_t ch)
{
    return (ch == XRING_MBX_CH_AP_DSP) ? XRING_MBX_AP_DSP_OFF : XRING_MBX_DSP_AP_OFF;
}

static inline uint16_t xring_mbx_ch_blk_num(xring_mbx_ch_t ch)
{
    return (ch == XRING_MBX_CH_AP_DSP) ? (uint16_t)XRING_MBX_AP_DSP_BLKS : (uint16_t)XRING_MBX_DSP_AP_BLKS;
}

static inline xring_ipc_status_t xring_mbx_validate_slot(uint64_t mbx_base_pa,
                                                         xring_mbx_ch_t ch,
                                                         uint32_t slot_idx,
                                                         uint32_t msg_len,
                                                         uint32_t *out_slot_pa32)
{
    if (ch >= XRING_MBX_CH_MAX || msg_len == 0u || msg_len > XRING_MBX_BLK_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    /* Must lie strictly inside the verified 16 KiB MBX_MEM window inside 0x49180000..0x49380000 */
    if (mbx_base_pa != XRING_MBX_MEM_BASE) {
        return XRING_IPC_ERR_MBX_BOUNDS;
    }
    if ((mbx_base_pa & 0x3ULL) != 0ULL) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }
    uint32_t max_blks = (uint32_t)xring_mbx_ch_blk_num(ch);
    if (slot_idx >= max_blks) {
        return XRING_IPC_ERR_MBX_BOUNDS;
    }

    uint64_t rel_off = (uint64_t)xring_mbx_ch_offset(ch)
                     + (uint64_t)sizeof(xring_aud_mbx_head_t)
                     + ((uint64_t)slot_idx * (uint64_t)XRING_MBX_BLK_SIZE);
    if (rel_off + (uint64_t)XRING_MBX_BLK_SIZE > (uint64_t)XRING_MBX_MEM_SIZE) {
        return XRING_IPC_ERR_MBX_BOUNDS;
    }
    if ((rel_off & 0x3ULL) != 0ULL) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }
    if (out_slot_pa32 != NULL) {
        *out_slot_pa32 = (uint32_t)(mbx_base_pa + rel_off);
    }
    return XRING_IPC_OK;
}

static inline void xring_mbx_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0u; i < len; ++i) {
        dst[i] = src[i];
    }
}

static inline void xring_mbx_zero_bytes(uint8_t *dst, uint32_t len)
{
    for (uint32_t i = 0u; i < len; ++i) {
        dst[i] = 0u;
    }
}

static inline xring_ipc_status_t xring_mbx_region_init(uint8_t *mbx_mem_va,
                                                       size_t mbx_mem_size,
                                                       uint64_t mbx_base_pa)
{
    if (mbx_mem_va == NULL || mbx_mem_size < XRING_MBX_MEM_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    if (mbx_base_pa != XRING_MBX_MEM_BASE) {
        return XRING_IPC_ERR_MBX_BOUNDS;
    }
    if ((((uintptr_t)mbx_mem_va) & 0x3u) != 0u) {
        return XRING_IPC_ERR_MBX_ALIGN;
    }

    xring_mbx_zero_bytes(mbx_mem_va, XRING_MBX_MEM_SIZE);

    for (uint32_t c = 0u; c < (uint32_t)XRING_MBX_CH_MAX; ++c) {
        xring_mbx_ch_t ch = (xring_mbx_ch_t)c;
        uint32_t ch_off = xring_mbx_ch_offset(ch);
        xring_aud_mbx_head_t head;
        head.msg_base = (uint32_t)(mbx_base_pa + ch_off + (uint32_t)sizeof(xring_aud_mbx_head_t));
        head.mbx_blk_num = xring_mbx_ch_blk_num(ch);
        head.mbx_blk_size = XRING_MBX_BLK_SIZE;
        head.put_msg_cnt = 0u;
        head.put_msg_idx = 0u;
        head.get_msg_cnt = 0u;
        head.get_msg_idx = 0u;
        head.ov_flag = 0u;
        head.reserved = 0u;
        xring_mbx_copy_bytes(mbx_mem_va + ch_off, (const uint8_t *)&head, (uint32_t)sizeof(head));
    }
    return XRING_IPC_OK;
}

static inline xring_ipc_status_t xring_mbx_put(uint8_t *mbx_mem_va,
                                               size_t mbx_mem_size,
                                               xring_mbx_ch_t ch,
                                               const uint8_t *msg,
                                               uint32_t len)
{
    if (mbx_mem_va == NULL || msg == NULL || mbx_mem_size < XRING_MBX_MEM_SIZE ||
        ch >= XRING_MBX_CH_MAX || len == 0u || len > XRING_MBX_BLK_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    uint32_t ch_off = xring_mbx_ch_offset(ch);
    uint16_t expected_blks = xring_mbx_ch_blk_num(ch);
    xring_aud_mbx_head_t head;
    xring_mbx_copy_bytes((uint8_t *)&head, mbx_mem_va + ch_off, (uint32_t)sizeof(head));

    if (head.mbx_blk_num != expected_blks ||
        head.mbx_blk_size != XRING_MBX_BLK_SIZE ||
        head.put_msg_idx >= expected_blks ||
        head.get_msg_idx >= expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }

    uint32_t used = (uint32_t)(head.put_msg_cnt - head.get_msg_cnt);
    if (used > expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }
    if (used == expected_blks) {
        head.ov_flag++;
        xring_mbx_copy_bytes(mbx_mem_va + ch_off, (const uint8_t *)&head, (uint32_t)sizeof(head));
        return XRING_IPC_ERR_MBX_FULL;
    }

    uint32_t slot_off = ch_off + (uint32_t)sizeof(head) + (head.put_msg_idx * XRING_MBX_BLK_SIZE);
    xring_mbx_zero_bytes(mbx_mem_va + slot_off, XRING_MBX_BLK_SIZE);
    xring_mbx_copy_bytes(mbx_mem_va + slot_off, msg, len);

    head.put_msg_cnt++;
    head.put_msg_idx = (head.put_msg_idx + 1u == expected_blks) ? 0u : (head.put_msg_idx + 1u);
    xring_mbx_copy_bytes(mbx_mem_va + ch_off, (const uint8_t *)&head, (uint32_t)sizeof(head));
    return XRING_IPC_OK;
}

static inline xring_ipc_status_t xring_mbx_get(uint8_t *mbx_mem_va,
                                               size_t mbx_mem_size,
                                               xring_mbx_ch_t ch,
                                               uint8_t *out_msg,
                                               uint32_t out_cap)
{
    if (mbx_mem_va == NULL || out_msg == NULL || mbx_mem_size < XRING_MBX_MEM_SIZE ||
        ch >= XRING_MBX_CH_MAX || out_cap < XRING_MBX_BLK_SIZE) {
        return XRING_IPC_ERR_ARG;
    }
    uint32_t ch_off = xring_mbx_ch_offset(ch);
    uint16_t expected_blks = xring_mbx_ch_blk_num(ch);
    xring_aud_mbx_head_t head;
    xring_mbx_copy_bytes((uint8_t *)&head, mbx_mem_va + ch_off, (uint32_t)sizeof(head));

    if (head.mbx_blk_num != expected_blks ||
        head.mbx_blk_size != XRING_MBX_BLK_SIZE ||
        head.put_msg_idx >= expected_blks ||
        head.get_msg_idx >= expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }

    uint32_t used = (uint32_t)(head.put_msg_cnt - head.get_msg_cnt);
    if (used > expected_blks) {
        return XRING_IPC_ERR_MBX_CORRUPT;
    }
    if (used == 0u) {
        return XRING_IPC_ERR_MBX_EMPTY;
    }

    uint32_t slot_off = ch_off + (uint32_t)sizeof(head) + (head.get_msg_idx * XRING_MBX_BLK_SIZE);
    xring_mbx_copy_bytes(out_msg, mbx_mem_va + slot_off, XRING_MBX_BLK_SIZE);

    head.get_msg_cnt++;
    head.get_msg_idx = (head.get_msg_idx + 1u == expected_blks) ? 0u : (head.get_msg_idx + 1u);
    xring_mbx_copy_bytes(mbx_mem_va + ch_off, (const uint8_t *)&head, (uint32_t)sizeof(head));
    return XRING_IPC_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_PL320_IPC_CORE_H */
