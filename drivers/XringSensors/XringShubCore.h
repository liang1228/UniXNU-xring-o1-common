/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringShubCore.h — Pure C11 Freestanding Stage 2 SensorHub (SHUB) Transport & Protocol Core
 *
 * Grounded verbatim in:
 *   - references/violin-v-oss/platform/O1/{ipc_reg.h,ipc_protocol.h,ipc_protocol_sh.h,
 *     ipc_resource.h,ipc_tags_sh_ap.h,ipc_cmds_sh_ap.h,sensorhub_ddr_layout.h,
 *     sensorhub_dfx.h,sensorhub_dts.h}
 *   - references/violin-v-oss/xring-modules/drivers/ipc/{xr_ipc_controller.c,xr_ipc_prot.c}
 *   - outputs/sensors-stage2-shub/scratch/oss_src/xring-modules/drivers/sensorhub/
 *     {boot/shub_boot_drv.c,boot_prepare/shub_boot_core.c,boot_prepare/shub_dts.c,
 *      sensor/shub_sensor.c,ipc/shub_ipc_drv.c,framework/app_router/app_data_transfer}
 *   - outputs/device-baseline-20261124/running-fdt.dts (O81A / Xiaomi Pad 7S Pro live FDT)
 *
 * Guarantees:
 *   - Pure integer C11 freestanding: ZERO libc, ZERO FP/SIMD (-mgeneral-regs-only -mstrict-align),
 *     < 2048 B stack frames, strict alignment-safe byte LE encoding.
 *   - Strict NS-EL1 hardware fences: NEVER touches TZPC SPI10@0xE080C000, secure SHUB DDR
 *     0x43E80000, LPIS_CRG/ACTRL >= 0x800, or PMIC >= 0x2000.
 *   - NO double [02 04 05] axis remap on SHUB-processed samples (SHUB firmware already applies
 *     amg_dts->orientation[3] from 0x45300000).
 */
#ifndef XRING_SHUB_CORE_H
#define XRING_SHUB_CORE_H

#include "XringSensorCore.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Alignment-Safe Little-Endian Helpers (Strict -mstrict-align Safe)
 * ========================================================================= */

static inline uint16_t xring_shub_rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static inline uint32_t xring_shub_rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static inline uint64_t xring_shub_rd_u64_le(const uint8_t *p)
{
    return (uint64_t)xring_shub_rd_u32_le(p) |
           ((uint64_t)xring_shub_rd_u32_le(p + 4U) << 32U);
}

static inline void xring_shub_wr_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
}

static inline void xring_shub_wr_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static inline void xring_shub_wr_u64_le(uint8_t *p, uint64_t v)
{
    xring_shub_wr_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    xring_shub_wr_u32_le(p + 4U, (uint32_t)((v >> 32U) & 0xFFFFFFFFULL));
}

static inline void xring_shub_zero_bytes(uint8_t *dst, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        dst[i] = 0U;
    }
}

static inline void xring_shub_copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        dst[i] = src[i];
    }
}

/* =========================================================================
 * 2. PL320 Hardware Channel Config & 60-Byte TX/RX Engine (xr_ipc_controller.c)
 * ========================================================================= */

#define XRING_PL320_MODE_MANUAL_ACK     0U
#define XRING_PL320_MODE_AUTO_ACK       1U

#define XRING_PL320_SEND_INACTIVE       0U
#define XRING_PL320_SEND_MSG2DST        1U
#define XRING_PL320_SEND_MSG2SRC        2U

#define XRING_PL320_SOURCE_RETRIES      10U
#define XRING_IPC_LONG_SPLIT_MAX        8U
#define XRING_IPC_LONG_MAX_PAYLOAD      (XRING_IPC_MAX_PAYLOAD_BYTES * XRING_IPC_LONG_SPLIT_MAX) /* 416 B */

typedef struct {
    uint8_t vc_id;
    uint8_t tx_mbox;
    uint8_t dst_chn_id;
    uint8_t rx_mbox;
    uint8_t src_chn_id;
    uint8_t fast_ack;
    uint8_t com_mbox;
    uint8_t reserved;
} xring_pl320_vc_cfg_t;

/* Exact O81A FDT VC descriptors (running-fdt.dts:18754-18946) */
static inline xring_pl320_vc_cfg_t xring_shub_vc_cfg_data(void)
{
    xring_pl320_vc_cfg_t cfg = {
        XRING_SHUB_IPC_VC_DATA, 0U, 7U, 7U, 0U, 1U, 1U, 0U
    };
    return cfg;
}

static inline xring_pl320_vc_cfg_t xring_shub_vc_cfg_default(void)
{
    xring_pl320_vc_cfg_t cfg = {
        XRING_SHUB_IPC_VC_DEFAULT, 0U, 7U, 9U, 2U, 0U, 1U, 0U
    };
    return cfg;
}

static inline xring_pl320_vc_cfg_t xring_shub_vc_cfg_lpctrl(void)
{
    xring_pl320_vc_cfg_t cfg = {
        XRING_SHUB_IPC_VC_LPCTRL, 4U, 18U, 12U, 1U, 0U, 0U, 0U
    };
    return cfg;
}

typedef struct {
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void     (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void     (*delay_us)(void *ctx, uint32_t us);
    void    *ctx;
} xring_pl320_io_t;

static inline uint32_t xring_pl320_word_reg_offset(uint8_t mbox, uint8_t word_idx)
{
    if (mbox >= XRING_PL320_MBOX_COUNT || word_idx >= XRING_PL320_TOTAL_WORDS) {
        return UINT32_MAX;
    }
    if (word_idx < XRING_PL320_DR_RAW_WORDS) {
        return xring_pl320_mbox_reg_offset(mbox, XRING_PL320_REG_DR0 + ((uint32_t)word_idx * 4U));
    }
    return xring_pl320_dr_new_offset(mbox, (uint8_t)(word_idx - XRING_PL320_DR_RAW_WORDS));
}

static inline int xring_pl320_write_frame_words(const xring_pl320_io_t *io, uint8_t mbox,
                                                const uint8_t *frame, size_t frame_len)
{
    if (io == NULL || io->wr32 == NULL || mbox >= XRING_PL320_MBOX_COUNT ||
        frame_len > XRING_IPC_MAX_PKT_BYTES || (frame_len > 0U && frame == NULL)) {
        return -1;
    }
    for (uint8_t w = 0U; w < XRING_PL320_TOTAL_WORDS; ++w) {
        uint32_t off = xring_pl320_word_reg_offset(mbox, w);
        if (off == UINT32_MAX) {
            return -2;
        }
        uint32_t word = 0U;
        size_t base = (size_t)w * 4U;
        for (size_t b = 0U; b < 4U; ++b) {
            if (base + b < frame_len) {
                word |= ((uint32_t)frame[base + b]) << (b * 8U);
            }
        }
        io->wr32(io->ctx, off, word);
    }
    return 0;
}

static inline int xring_pl320_read_frame_words(const xring_pl320_io_t *io, uint8_t mbox,
                                               uint8_t out[XRING_IPC_MAX_PKT_BYTES])
{
    if (io == NULL || io->rd32 == NULL || out == NULL || mbox >= XRING_PL320_MBOX_COUNT) {
        return -1;
    }
    for (uint8_t w = 0U; w < XRING_PL320_TOTAL_WORDS; ++w) {
        uint32_t off = xring_pl320_word_reg_offset(mbox, w);
        if (off == UINT32_MAX) {
            return -2;
        }
        uint32_t word = io->rd32(io->ctx, off);
        xring_shub_wr_u32_le(out + ((size_t)w * 4U), word);
    }
    return 0;
}

/* Synchronous PL320 60-byte TX matching xr_ipc_controller.c (caller MUST hold com_mbox lock!) */
static inline int xring_pl320_tx_frame(const xring_pl320_io_t *io,
                                       const xring_pl320_vc_cfg_t *vc,
                                       const uint8_t *frame, size_t frame_len,
                                       uint32_t busy_timeout_us, uint32_t ack_timeout_us)
{
    if (io == NULL || io->rd32 == NULL || io->wr32 == NULL || vc == NULL ||
        frame == NULL || frame_len < XRING_IPC_PKT_HDR_BYTES ||
        frame_len > XRING_IPC_MAX_PKT_BYTES) {
        return -1;
    }
    if (vc->tx_mbox >= XRING_PL320_MBOX_COUNT || vc->src_chn_id >= 32U || vc->dst_chn_id >= 32U) {
        return -2;
    }
    uint32_t src_off  = xring_pl320_mbox_reg_offset(vc->tx_mbox, XRING_PL320_REG_SOURCE);
    uint32_t dset_off = xring_pl320_mbox_reg_offset(vc->tx_mbox, XRING_PL320_REG_DSET);
    uint32_t mode_off = xring_pl320_mbox_reg_offset(vc->tx_mbox, XRING_PL320_REG_MODE);
    uint32_t mset_off = xring_pl320_mbox_reg_offset(vc->tx_mbox, XRING_PL320_REG_MSET);
    uint32_t send_off = xring_pl320_mbox_reg_offset(vc->tx_mbox, XRING_PL320_REG_SEND);
    uint32_t src_mask = 1U << vc->src_chn_id;
    uint32_t dst_mask = 1U << vc->dst_chn_id;

    /* 1. Wait for TX mailbox SOURCE == 0 */
    uint32_t waited = 0U;
    while (io->rd32(io->ctx, src_off) != 0U) {
        if (waited >= busy_timeout_us) {
            return -3; /* EBUSY */
        }
        if (io->delay_us != NULL) {
            io->delay_us(io->ctx, 50U);
        }
        waited += 50U;
    }

    /* 2. Claim mailbox by writing SOURCE and verifying ownership (xr_mdev_ensure_channel) */
    bool claimed = false;
    for (uint32_t r = 0U; r < XRING_PL320_SOURCE_RETRIES; ++r) {
        io->wr32(io->ctx, src_off, src_mask);
        if (io->rd32(io->ctx, src_off) == src_mask) {
            claimed = true;
            break;
        }
        if (io->delay_us != NULL) {
            io->delay_us(io->ctx, 10U);
        }
    }
    if (!claimed) {
        return -4; /* EAGAIN: ownership arbitration lost */
    }

    /* 3. Program MODE (manual ack), DSET, MSET, and 15 payload words (DR0..6 + DR_NEW0..7) */
    io->wr32(io->ctx, mode_off, XRING_PL320_MODE_MANUAL_ACK);
    io->wr32(io->ctx, dset_off, dst_mask);
    io->wr32(io->ctx, mset_off, dst_mask | src_mask);

    if (xring_pl320_write_frame_words(io, vc->tx_mbox, frame, frame_len) != 0) {
        io->wr32(io->ctx, src_off, 0U);
        return -5;
    }

    /* 4. Trigger destination interrupt (SEND = 1) */
    io->wr32(io->ctx, send_off, XRING_PL320_SEND_MSG2DST);

    /* 5. Poll for remote ACK (SEND & 2 == IPC_MBOX_SEND_MSG2SRC) */
    bool acked = false;
    uint32_t ack_waited = 0U;
    for (;;) {
        uint32_t send_st = io->rd32(io->ctx, send_off);
        if ((send_st & XRING_PL320_SEND_MSG2SRC) != 0U) {
            acked = true;
            break;
        }
        if (ack_waited >= ack_timeout_us) {
            break;
        }
        if (io->delay_us != NULL) {
            io->delay_us(io->ctx, 50U);
        }
        ack_waited += 50U;
    }

    /* 6. Always clear ACK and release mailbox SOURCE (xr_mdev_clr_ack + xr_mdev_release) */
    io->wr32(io->ctx, send_off, XRING_PL320_SEND_INACTIVE);
    io->wr32(io->ctx, src_off, 0U);

    return acked ? 0 : -6; /* -6 = ACK timeout */
}

/* Non-blocking PL320 RX poll + manual ACK matching xr_ipc_controller.c (returns 1=pkt, 0=idle, <0=err) */
static inline int xring_pl320_rx_poll(const xring_pl320_io_t *io,
                                      const xring_pl320_vc_cfg_t *vc,
                                      uint8_t out_frame[XRING_IPC_MAX_PKT_BYTES])
{
    if (io == NULL || io->rd32 == NULL || io->wr32 == NULL || vc == NULL || out_frame == NULL) {
        return -1;
    }
    if (vc->rx_mbox >= XRING_PL320_MBOX_COUNT || vc->src_chn_id >= 32U) {
        return -2;
    }
    uint32_t send_off = xring_pl320_mbox_reg_offset(vc->rx_mbox, XRING_PL320_REG_SEND);
    uint32_t dclr_off = xring_pl320_mbox_reg_offset(vc->rx_mbox, XRING_PL320_REG_DCLEAR);
    uint32_t mode_off = xring_pl320_mbox_reg_offset(vc->rx_mbox, XRING_PL320_REG_MODE);

    if (io->rd32(io->ctx, send_off) != XRING_PL320_SEND_MSG2DST) {
        return 0; /* Idle */
    }

    if (xring_pl320_read_frame_words(io, vc->rx_mbox, out_frame) != 0) {
        return -3;
    }

    /* Clear AP destination bit in DSTATUS, then ACK back to SHUB if MANUAL_ACK (xr_mdev_ack) */
    io->wr32(io->ctx, dclr_off, 1U << vc->src_chn_id);
    if (io->rd32(io->ctx, mode_off) == XRING_PL320_MODE_MANUAL_ACK) {
        io->wr32(io->ctx, send_off, XRING_PL320_SEND_MSG2SRC);
    }
    return 1;
}

/* =========================================================================
 * 3. Multi-Packet IPC Layer (SHORT <=52B, LONG <=416B, SHM in SH2AP 256KiB)
 * ========================================================================= */

typedef struct {
    uint8_t  seqid;
    uint8_t  expected_subid;
    uint8_t  in_long;
    uint8_t  reserved;
    uint16_t long_total_len;
    uint16_t tag;
    uint8_t  cmd;
    uint8_t  pad[3];
    uint8_t  buf[XRING_IPC_LONG_MAX_PAYLOAD];
} xring_ipc_rx_reasm_t;

static inline void xring_ipc_rx_reasm_init(xring_ipc_rx_reasm_t *r)
{
    if (r == NULL) return;
    r->seqid          = 0U;
    r->expected_subid = 0U;
    r->in_long        = 0U;
    r->reserved       = 0U;
    r->long_total_len = 0U;
    r->tag            = 0U;
    r->cmd            = 0U;
}

typedef struct {
    xring_ipc_pkt_hdr_t header;
    uint8_t             pkt_type;       /* SHORT / LONG / SHM */
    uint8_t             reserved[3];
    const uint8_t      *payload;        /* Valid for SHORT/LONG (points into reasm->buf) */
    uint32_t            payload_len;
    uint32_t            shm_offset;     /* Valid for SHM */
    uint32_t            shm_len;        /* Valid for SHM */
} xring_ipc_rx_msg_t;

/* Feeds one 60-byte PL320 RX frame into the reassembler.
 * Returns: 1 = complete message in *msg_out, 0 = need more LONG chunks, <0 = malformed/drop. */
static inline int xring_ipc_rx_feed_frame(xring_ipc_rx_reasm_t *r,
                                          const uint8_t frame[XRING_IPC_MAX_PKT_BYTES],
                                          xring_ipc_rx_msg_t *msg_out)
{
    if (r == NULL || frame == NULL || msg_out == NULL) {
        return -1;
    }
    uint8_t seqid   = frame[0];
    uint8_t control = frame[1];
    uint16_t tag    = xring_shub_rd_u16_le(frame + 2U);
    uint8_t cmd     = frame[4];
    uint8_t rsvd    = frame[5];
    uint16_t dlen   = xring_shub_rd_u16_le(frame + 6U);

    uint8_t subid = (uint8_t)(control & 0x0FU);
    bool    end   = ((control >> 4U) & 0x01U) != 0U;
    uint8_t ptype = (uint8_t)((control >> 6U) & 0x03U);

    msg_out->header.seqid    = seqid;
    msg_out->header.control  = control;
    msg_out->header.tag      = tag;
    msg_out->header.cmd      = cmd;
    msg_out->header.rsvd     = rsvd;
    msg_out->header.data_len = dlen;
    msg_out->pkt_type        = ptype;
    msg_out->payload         = NULL;
    msg_out->payload_len     = 0U;
    msg_out->shm_offset      = 0U;
    msg_out->shm_len         = 0U;

    if (ptype == XRING_IPC_PKT_TYPE_SHORT) {
        r->in_long        = 0U;
        r->expected_subid = 0U;
        if (subid != 0U || !end || dlen > XRING_IPC_MAX_PAYLOAD_BYTES) {
            return -2;
        }
        xring_shub_copy_bytes(r->buf, frame + XRING_IPC_PKT_HDR_BYTES, dlen);
        r->seqid             = (uint8_t)(seqid + 1U);
        msg_out->payload     = r->buf;
        msg_out->payload_len = dlen;
        return 1;
    }

    if (ptype == XRING_IPC_PKT_TYPE_SHM) {
        r->in_long        = 0U;
        r->expected_subid = 0U;
        if (subid != 0U || !end) {
            return -3;
        }
        uint32_t off = xring_shub_rd_u32_le(frame + XRING_IPC_PKT_HDR_BYTES);
        uint32_t sln = xring_shub_rd_u32_le(frame + XRING_IPC_PKT_HDR_BYTES + 4U);
        if (sln < XRING_SHUB_SHM_HDR_BYTES ||
            off > XRING_SHUB_SHM_SH2AP_SIZE ||
            sln > XRING_SHUB_SHM_SH2AP_SIZE - off) {
            return -4;
        }
        r->seqid            = (uint8_t)(seqid + 1U);
        msg_out->shm_offset = off;
        msg_out->shm_len    = sln;
        return 1;
    }

    if (ptype == XRING_IPC_PKT_TYPE_LONG) {
        if (subid >= XRING_IPC_LONG_SPLIT_MAX ||
            dlen <= XRING_IPC_MAX_PAYLOAD_BYTES ||
            dlen > XRING_IPC_LONG_MAX_PAYLOAD) {
            r->in_long = 0U;
            r->expected_subid = 0U;
            return -5;
        }
        if (subid == 0U) {
            if (end) {
                return -6; /* LONG cannot end on subid 0 */
            }
            r->in_long        = 1U;
            r->seqid          = seqid;
            r->expected_subid = 0U;
            r->long_total_len = dlen;
            r->tag            = tag;
            r->cmd            = cmd;
        } else if (!r->in_long || subid != r->expected_subid || seqid != r->seqid ||
                   dlen != r->long_total_len) {
            r->in_long        = 0U;
            r->expected_subid = 0U;
            return -7; /* Out-of-order / dropped LONG fragment */
        }
        uint32_t chunk_off = (uint32_t)subid * XRING_IPC_MAX_PAYLOAD_BYTES;
        if (dlen <= chunk_off) {
            r->in_long = 0U;
            r->expected_subid = 0U;
            return -8;
        }
        uint32_t remain = (uint32_t)dlen - chunk_off;
        uint32_t chunk_len = (remain > XRING_IPC_MAX_PAYLOAD_BYTES)
                                 ? XRING_IPC_MAX_PAYLOAD_BYTES
                                 : remain;
        xring_shub_copy_bytes(r->buf + chunk_off, frame + XRING_IPC_PKT_HDR_BYTES, chunk_len);
        r->expected_subid = (uint8_t)(subid + 1U);

        if (end) {
            if (dlen > (uint32_t)(subid + 1U) * XRING_IPC_MAX_PAYLOAD_BYTES) {
                r->in_long = 0U;
                r->expected_subid = 0U;
                return -9;
            }
            r->in_long           = 0U;
            r->expected_subid    = 0U;
            r->seqid             = (uint8_t)(seqid + 1U);
            msg_out->payload     = r->buf;
            msg_out->payload_len = dlen;
            return 1;
        }
        return 0; /* Waiting for remaining LONG chunks */
    }

    r->in_long        = 0U;
    r->expected_subid = 0U;
    return -10;
}

/* Sends SHORT (<=52B) or LONG (53..416B) packet over PL320, advancing *seqid_io. */
static inline int xring_ipc_tx_send_msg(const xring_pl320_io_t *io,
                                        const xring_pl320_vc_cfg_t *vc,
                                        uint8_t *seqid_io,
                                        uint16_t tag, uint8_t cmd,
                                        const uint8_t *payload, size_t payload_len,
                                        uint32_t busy_timeout_us, uint32_t ack_timeout_us)
{
    if (io == NULL || vc == NULL || seqid_io == NULL ||
        (payload_len > 0U && payload == NULL) ||
        payload_len > XRING_IPC_LONG_MAX_PAYLOAD) {
        return -1;
    }

    uint8_t seq = *seqid_io;
    uint8_t wire[XRING_IPC_MAX_PKT_BYTES];

    if (payload_len <= XRING_IPC_MAX_PAYLOAD_BYTES) {
        /* Binary-verified (xr_ipc_prot.c:647,852 + A17 xr_ipc.ko xr_ipc_send 0x494c):
         * ap_ipc_send_sync ALWAYS uses resp=0 (IPC_SEND_NO_RESP -> 0x10 SHORT). */
        xring_ipc_pkt_hdr_t hdr = {
            seq,
            xring_ipc_make_control(0U, true, false, XRING_IPC_PKT_TYPE_SHORT),
            tag,
            cmd,
            0U,
            (uint16_t)payload_len
        };
        size_t wlen = 0U;
        int rc = xring_ipc_encode_pkt(wire, sizeof(wire), &hdr, payload, payload_len, &wlen);
        if (rc != 0) return rc;
        rc = xring_pl320_tx_frame(io, vc, wire, wlen, busy_timeout_us, ack_timeout_us);
        *seqid_io = (uint8_t)(seq + 1U);
        return rc;
    }

    /* LONG packet split into 52-byte chunks (xr_ipc_prot.c:745-798, resp=0 IPC_SEND_NO_RESP) */
    uint8_t chunks = (uint8_t)((payload_len + XRING_IPC_MAX_PAYLOAD_BYTES - 1U) /
                               XRING_IPC_MAX_PAYLOAD_BYTES);
    size_t sent = 0U;
    for (uint8_t sub = 0U; sub < chunks; ++sub) {
        bool is_last = (sub + 1U == chunks);
        size_t clen = payload_len - sent;
        if (clen > XRING_IPC_MAX_PAYLOAD_BYTES) {
            clen = XRING_IPC_MAX_PAYLOAD_BYTES;
        }
        wire[0] = seq;
        wire[1] = xring_ipc_make_control(sub, is_last, false, XRING_IPC_PKT_TYPE_LONG);
        xring_shub_wr_u16_le(wire + 2U, tag);
        wire[4] = cmd;
        wire[5] = 0U;
        xring_shub_wr_u16_le(wire + 6U, (uint16_t)payload_len); /* Total length in every chunk! */
        xring_shub_copy_bytes(wire + XRING_IPC_PKT_HDR_BYTES, payload + sent, clen);
        int rc = xring_pl320_tx_frame(io, vc, wire, XRING_IPC_PKT_HDR_BYTES + clen,
                                      busy_timeout_us, ack_timeout_us);
        if (rc != 0) {
            *seqid_io = (uint8_t)(seq + 1U);
            return rc;
        }
        sent += clen;
    }
    *seqid_io = (uint8_t)(seq + 1U);
    return 0;
}

/* =========================================================================
 * 4. Layer 5 App Router ADT Framing (shub_protocol.h / shub_adt.c / shub_ipc_port.c)
 * ========================================================================= */

#define XRING_ADT_MAGIC                 5U
#define XRING_ADT_ALIGN                 4U
#define XRING_ADT_HDR_BYTES             4U

#define XRING_ADT_TYPE_INVALID          0U
#define XRING_ADT_TYPE_EMPTY            1U
#define XRING_ADT_TYPE_NORMAL           2U
#define XRING_ADT_TYPE_REQUEST          3U
#define XRING_ADT_TYPE_RSP              4U
#define XRING_ADT_TYPE_DISCARD          5U
#define XRING_ADT_TYPE_DISCONNECT       6U
#define XRING_ADT_TYPE_CONNECT          7U

#define XRING_ADT_CLIENT_SENSOR_HAL     0x01U /* bit 0: primary Sensor HAL client */
#define XRING_ADT_CLIENT_CAMERA         0x02U /* bit 1: camera client (CAMERA_INDEX=1) */

typedef struct {
    uint8_t        type;      /* XRING_ADT_TYPE_* (0..7) */
    uint8_t        wakeup;    /* 0 or 1 */
    uint8_t        magic;     /* MUST == 5 */
    uint8_t        bit_flag;  /* Multiplex client bitmask (e.g. 0x01) */
    uint16_t       data_len;
    const uint8_t *data;
} xring_adt_pkt_view_t;

/* Encodes one struct adt_packet into out[] (enforces 4-byte LPIS_ALIGN like shub_adt.c:343). */
static inline int xring_adt_encode_packet(uint8_t *out, size_t out_cap,
                                          uint8_t type, bool wakeup, uint8_t bit_flag,
                                          const uint8_t *data, uint16_t data_len,
                                          size_t *out_len)
{
    if (out == NULL || out_len == NULL || type > XRING_ADT_TYPE_CONNECT) {
        return -1;
    }
    if ((data_len & (XRING_ADT_ALIGN - 1U)) != 0U) {
        return -2; /* shub_adt.c:343 rejects unaligned msg_len */
    }
    if (data_len > 0U && data == NULL) {
        return -3;
    }
    size_t total = XRING_ADT_HDR_BYTES + (size_t)data_len;
    if (out_cap < total) {
        return -4;
    }
    out[0] = (uint8_t)((type & 0x0FU) |
                       ((wakeup ? 1U : 0U) << 4U) |
                       ((XRING_ADT_MAGIC & 0x07U) << 5U));
    out[1] = bit_flag;
    xring_shub_wr_u16_le(out + 2U, data_len);
    if (data_len > 0U) {
        xring_shub_copy_bytes(out + XRING_ADT_HDR_BYTES, data, data_len);
    }
    *out_len = total;
    return 0;
}

typedef void (*xring_adt_pkt_cb_t)(const xring_adt_pkt_view_t *pkt, void *ctx);

/* Parses IPC_VC_AO_NS_SH_AP_DATA_TRANS (0x40) / TAG_SH_SENSOR_FRAMEWORK (5) payload:
 *   1. Strips leading ipc_cmd alignment pad (0..3 bytes, per shub_ipc_port.c:51)
 *   2. Walks concatenated struct adt_packet stream verifying magic==5 and bounds.
 * Returns number of decoded packets (>= 0), or <0 on invalid pad/args. */
static inline int xring_adt_parse_ipc_stream(const uint8_t *ipc_data, size_t ipc_len,
                                             uint8_t ipc_cmd_pad,
                                             xring_adt_pkt_cb_t cb, void *ctx)
{
    if (ipc_data == NULL || ipc_cmd_pad > 3U || (size_t)ipc_cmd_pad > ipc_len) {
        return -1;
    }
    const uint8_t *p = ipc_data + ipc_cmd_pad;
    size_t rem = ipc_len - ipc_cmd_pad;
    size_t off = 0U;
    int count = 0;

    while (off + XRING_ADT_HDR_BYTES <= rem) {
        uint8_t b0    = p[off];
        uint8_t type  = (uint8_t)(b0 & 0x0FU);
        uint8_t wake  = (uint8_t)((b0 >> 4U) & 0x01U);
        uint8_t magic = (uint8_t)((b0 >> 5U) & 0x07U);
        if (magic != XRING_ADT_MAGIC) {
            break;
        }
        if (type == XRING_ADT_TYPE_DISCARD) {
            break;
        }
        uint8_t bit_flag = p[off + 1U];
        uint16_t dlen    = xring_shub_rd_u16_le(p + off + 2U);
        size_t pkt_bytes = XRING_ADT_HDR_BYTES + (size_t)dlen;
        if (pkt_bytes > rem - off) {
            break;
        }
        xring_adt_pkt_view_t view = {
            type, wake, magic, bit_flag, dlen,
            (dlen > 0U) ? (p + off + XRING_ADT_HDR_BYTES) : NULL
        };
        if (cb != NULL) {
            cb(&view, ctx);
        }
        off += pkt_bytes;
        count++;
    }
    return count;
}

/* =========================================================================
 * 5. SHUB Boot Handshake & Double-Read Ready Status (shub_boot_core.c / shub_boot_drv.c)
 * ========================================================================= */

typedef struct {
    uint16_t boot_state;      /* data & 0xFFFF -> 0xCB12 = BOARD_APP_INIT_END */
    uint8_t  recovery_state;  /* (data >> 24) & 0xFF -> 0x01 = FLAG_SH_ALL_READY */
    uint8_t  valid;
} xring_shub_boot_msg_t;

/* Decodes VC 0x42 / TAG_SH_PM_AP_SR (1) / CMD_SH_BOOT_STATE (1) 4-byte LE payload */
static inline int xring_shub_decode_boot_state_pkt(const xring_ipc_rx_msg_t *msg,
                                                   xring_shub_boot_msg_t *out)
{
    if (msg == NULL || out == NULL) {
        return -1;
    }
    out->boot_state     = 0U;
    out->recovery_state = 0U;
    out->valid          = 0U;
    if (msg->header.tag != XRING_SH_TAG_PM_AP_SR ||
        msg->header.cmd != XRING_SH_CMD_BOOT_STATE ||
        msg->payload == NULL || msg->payload_len < 4U) {
        return -2;
    }
    uint32_t raw = xring_shub_rd_u32_le(msg->payload);
    out->boot_state     = (uint16_t)(raw & XRING_SH_BOOT_MSG_MASK);
    out->recovery_state = (uint8_t)((raw >> XRING_SH_RECOVERY_SHIFT) & 0xFFU);
    out->valid          = 1U;
    return 0;
}

/* Exact shub_boot_core.c:54-57 double-read 3 us apart on LPIS_ACTRL + 0x0080 bit 29 */
static inline bool xring_shub_check_sys_status_ready(const xring_pl320_io_t *actrl_io,
                                                     uint32_t *raw_val_out)
{
    if (actrl_io == NULL || actrl_io->rd32 == NULL) {
        return false;
    }
    uint32_t v1 = actrl_io->rd32(actrl_io->ctx, XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS);
    if (actrl_io->delay_us != NULL) {
        actrl_io->delay_us(actrl_io->ctx, 3U);
    }
    uint32_t v2 = actrl_io->rd32(actrl_io->ctx, XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS);
    if (raw_val_out != NULL) {
        *raw_val_out = v2;
    }
    return (((v1 & XRING_SH_SYS_STATUS_READY_MASK) &
             (v2 & XRING_SH_SYS_STATUS_READY_MASK)) != 0U);
}

/* =========================================================================
 * 6. O81A Android 17 (6.18.21) SHUB_NS_DDR DTS Staging Builder (0x45300000)
 *    Binary-verified against shub_boot_prepare.ko + shub_sensor.ko + android17-fdt.dts
 * ========================================================================= */

#define XRING_SH_BSP_DTS_SIZE_V66       4176U /* 0x1050 (OSS 6.6 reference) */
#define XRING_SH_BSP_DTS_SIZE_A17       4184U /* 0x1058 (live Android 17 shub_get_app_dts) */
#define XRING_SH_BSP_OFF_SIZE           0U
#define XRING_SH_BSP_OFF_I3C            4U    /* 72 B */
#define XRING_SH_BSP_OFF_CONN           76U   /* 8 B */
#define XRING_SH_BSP_OFF_WDT            84U   /* 1 B + 3 pad */
#define XRING_SH_BSP_OFF_TIMESYNC       88U   /* 24 B (0x58..0x6F) */
#define XRING_SH_BSP_OFF_UART           112U  /* 104 B */
#define XRING_SH_BSP_OFF_AOC            216U  /* 3960 B */
#define XRING_SH_BSP_OFF_PLAT_INFO      4176U /* 0x1050: sh_device_type/time/series (0 on O81A) */

#define XRING_SH_APP_DTS_HDR_A17        112U  /* 0x70: +0x00 app_dts_start, +0x04 app_dts_size, +0x08..+0x6B excluded_types[25] */
#define XRING_SH_APP_OFF_EXCLUDED_A17   8U    /* sensorhub_dts.h:268 + A17 shub_sensor.ko:0x112c (add x19, x0, #0x8) */
#define XRING_SH_EXCLUDED_TYPE_MAX      25U

/* Validates sh_app_dts header (+0x00 app_dts_start, +0x04 app_dts_size) on warm-DDR handoff:
 * both fields are 0 in stock A17 shub_sensor.ko (catches old wave2.9m cold-boot +0x00 corruption). */
static inline bool xring_shub_app_dts_header_is_valid(const uint8_t *app_dts, size_t len)
{
    if (app_dts == NULL || len < 16U) {
        return false;
    }
    uint32_t app_start = xring_shub_rd_u32_le(app_dts + 0U);
    uint32_t app_size  = xring_shub_rd_u32_le(app_dts + 4U);
    return (app_start == 0U && app_size == 0U);
}

#define XRING_SH_DTS_CAT_HDR_SIZE       8U    /* { u8 index, u8 count, u8 pad[6] } */
#define XRING_SH_DTS_COMMON_A17_SIZE    32U   /* 0x20: +0x17 preset, +0x18 index */
#define XRING_SH_DTS_AMG_A17_SIZE       48U   /* 0x30: +0x20 i3c, +0x2A orient[3], +0x2D irq */
#define XRING_SH_DTS_MAG_A17_SIZE       40U   /* 0x28: +0x20 orient[3] */
#define XRING_SH_DTS_ALS_A17_SIZE       40U   /* 0x28: +0x20 irq, +0x21 als_flip */
#define XRING_SH_DTS_HALL_A17_SIZE      40U   /* 0x28: +0x20 gpio_n, +0x21 gpio_s */

#define XRING_SH_SENSOR_IDX_AMG         0U
#define XRING_SH_SENSOR_IDX_MAG         1U
#define XRING_SH_SENSOR_IDX_ALS         2U
#define XRING_SH_SENSOR_IDX_FLICKER     3U
#define XRING_SH_SENSOR_IDX_HALL        7U
#define XRING_SH_SENSOR_IDX_END_A17     14U   /* 0x0E: add_parse_end_info in A17 shub_sensor.ko */

#define XRING_SH_BUS_I2C                0U
#define XRING_SH_BUS_I3C                1U
#define XRING_SH_BUS_SPI                2U

#define XRING_SH_DTS_WINDOW_BYTES       0x10000U /* 64 KiB at 0x45300000 */
#define XRING_SH_DTS_O81A_A17_TOTAL     4672U    /* 4184 + 112 + 136 + 56 + 48 + 48 + 48 + 40 */

static inline void xring_shub_dts_write_cat_hdr(uint8_t *dst, uint8_t index, uint8_t count)
{
    xring_shub_zero_bytes(dst, XRING_SH_DTS_CAT_HDR_SIZE);
    dst[0] = index;
    dst[1] = count;
}

static inline void xring_shub_dts_write_common_a17(uint8_t *dst,
                                                   size_t rec_size,
                                                   uint16_t bus_speed_khz,
                                                   uint16_t chip_id_addr,
                                                   uint8_t chip_id_val,
                                                   uint8_t bus_type,
                                                   uint8_t bus_num,
                                                   uint8_t slave_address,
                                                   const char *driver_id,
                                                   uint8_t preset,
                                                   uint8_t index)
{
    xring_shub_zero_bytes(dst, rec_size);
    xring_shub_wr_u16_le(dst + 0U, bus_speed_khz);
    xring_shub_wr_u16_le(dst + 2U, chip_id_addr);
    dst[4] = chip_id_val;
    dst[5] = bus_type;
    dst[6] = bus_num;
    dst[7] = slave_address;
    if (driver_id != NULL) {
        for (size_t i = 0U; i < 14U && driver_id[i] != '\0'; ++i) {
            dst[8U + i] = (uint8_t)driver_id[i];
        }
    }
    dst[0x17U] = preset;
    dst[0x18U] = index;
}

/* Stages complete O81A Android 17 sh_bsp_dts (0x1058) + sh_app_dts (0x70) + all 5 available
 * O81A sensor categories (flicker, amg, mag, als, hall) + 0x0E end sentinel into dst[0..cap-1].
 * bsp_dts_size==0 defaults to XRING_SH_BSP_DTS_SIZE_A17 (4184). Returns bytes written (4672) or 0. */
static inline size_t xring_shub_build_o81a_dts(uint8_t *dst, size_t cap,
                                               uint32_t bsp_dts_size,
                                               uint64_t kernel_syscount_ns,
                                               uint64_t shub_timestamp_ns,
                                               uint64_t utc_time_ns,
                                               uint8_t wdt_switch)
{
    if (bsp_dts_size == 0U) {
        bsp_dts_size = XRING_SH_BSP_DTS_SIZE_A17;
    }
    /* Tail: app_hdr(112) + flicker(8+4*32) + amg(8+48) + mag(8+40) + als(8+40) + hall(8+40) + end(8+32) = 488 B */
    const size_t sensor_tail = XRING_SH_APP_DTS_HDR_A17 +
                               (XRING_SH_DTS_CAT_HDR_SIZE + 4U * XRING_SH_DTS_COMMON_A17_SIZE) +
                               (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_AMG_A17_SIZE) +
                               (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_MAG_A17_SIZE) +
                               (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_ALS_A17_SIZE) +
                               (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_HALL_A17_SIZE) +
                               (XRING_SH_DTS_CAT_HDR_SIZE + XRING_SH_DTS_COMMON_A17_SIZE);
    if (dst == NULL || bsp_dts_size < 216U ||
        (size_t)bsp_dts_size + sensor_tail > cap ||
        (size_t)bsp_dts_size + sensor_tail > XRING_SH_DTS_WINDOW_BYTES) {
        return 0U;
    }

    size_t total = (size_t)bsp_dts_size + sensor_tail;
    xring_shub_zero_bytes(dst, total);

    /* 1. sh_bsp_dts header + i3c3 (master_id=3, i3c_slave=0, i2c_slave=1) + conn (wcn=1) + timesync */
    xring_shub_wr_u32_le(dst + XRING_SH_BSP_OFF_SIZE, bsp_dts_size);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_I3C + 0U, 1U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_I3C + 8U, 3U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_I3C + 10U, 0U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_I3C + 12U, 1U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_CONN + 0U, 1U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_CONN + 2U, 1U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_CONN + 4U, 0U);
    xring_shub_wr_u16_le(dst + XRING_SH_BSP_OFF_CONN + 6U, 0U);
    dst[XRING_SH_BSP_OFF_WDT] = (wdt_switch != 0U) ? 1U : 0U;
    xring_shub_wr_u64_le(dst + XRING_SH_BSP_OFF_TIMESYNC + 0U, kernel_syscount_ns);
    xring_shub_wr_u64_le(dst + XRING_SH_BSP_OFF_TIMESYNC + 8U, shub_timestamp_ns);
    xring_shub_wr_u64_le(dst + XRING_SH_BSP_OFF_TIMESYNC + 16U, utc_time_ns);

    /* 2. sh_app_dts at +bsp_dts_size: +0x00/+0x04 remain 0; 21 excluded_types at +0x08 (shub_sensor.ko:0x112c) */
    static const uint32_t kO81aExcluded[21] = {
        0x01FA2653U, 0x01FA2656U, 0x01FA265AU, 0x01FA2665U, 0x01FA2666U,
        0x01FA267EU, 0x01FA2695U, 0x01FA2696U, 0x01FA2697U, 0x01FA269BU,
        0x01FA26A4U, 0x01FA26ACU, 0x01FA26ADU, 0x01FA26B2U, 0x01FA2654U,
        0x01FA2693U, 0x01FA26B0U, 0x01FA2673U, 0x02FAF082U, 0x0000006FU,
        0x00000086U
    };
    uint8_t *app = dst + bsp_dts_size;
    for (size_t i = 0U; i < 21U; ++i) {
        xring_shub_wr_u32_le(app + XRING_SH_APP_OFF_EXCLUDED_A17 + (i * 4U), kO81aExcluded[i]);
    }

    /* 3. Sensor descriptors in exact A17 shub_sensor.ko functionMap order */
    uint8_t *cur = app + XRING_SH_APP_DTS_HDR_A17;

    /* 3a. flicker (index=3, count=4, 32 B each): tsl2522 on I2C bus 0x11, 400 kHz */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_FLICKER, 4U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    static const uint8_t kFlickerAddrs[4] = { 0x39U, 0x29U, 0x49U, 0x59U };
    for (size_t i = 0U; i < 4U; ++i) {
        xring_shub_dts_write_common_a17(cur, XRING_SH_DTS_COMMON_A17_SIZE,
                                        400U, 0x0092U, 0x5CU,
                                        XRING_SH_BUS_I2C, 0x11U, kFlickerAddrs[i],
                                        "tsl2522", 0U, XRING_SH_SENSOR_IDX_FLICKER);
        cur += XRING_SH_DTS_COMMON_A17_SIZE;
    }

    /* 3b. amg (index=0, count=1, 48 B): bmi3xy on SPI10 (0x0A), 8000 kHz, [02 04 05], irq 13 */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_AMG, 1U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    xring_shub_dts_write_common_a17(cur, XRING_SH_DTS_AMG_A17_SIZE,
                                    8000U, 0x0000U, 0x41U,
                                    XRING_SH_BUS_SPI, 0x0AU, 0x00U,
                                    "bmi3xy", 0U, XRING_SH_SENSOR_IDX_AMG);
    cur[0x2AU] = 0x02U;
    cur[0x2BU] = 0x04U;
    cur[0x2CU] = 0x05U;
    cur[0x2DU] = 0x0DU; /* irq_num = 13 */
    cur += XRING_SH_DTS_AMG_A17_SIZE;

    /* 3c. mag (index=1, count=1, 40 B): qmc6308 on I2C bus 0x12, 0x2C, 400 kHz, [01 03 05] */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_MAG, 1U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    xring_shub_dts_write_common_a17(cur, XRING_SH_DTS_MAG_A17_SIZE,
                                    400U, 0x0000U, 0x80U,
                                    XRING_SH_BUS_I2C, 0x12U, 0x2CU,
                                    "qmc6308", 0U, XRING_SH_SENSOR_IDX_MAG);
    cur[0x20U] = 0x01U;
    cur[0x21U] = 0x03U;
    cur[0x22U] = 0x05U;
    cur += XRING_SH_DTS_MAG_A17_SIZE;

    /* 3d. als (index=2, count=1, 40 B): stk3bcx on I2C bus 0x12, 0x48, 400 kHz */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_ALS, 1U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    xring_shub_dts_write_common_a17(cur, XRING_SH_DTS_ALS_A17_SIZE,
                                    400U, 0x003EU, 0x93U,
                                    XRING_SH_BUS_I2C, 0x12U, 0x48U,
                                    "stk3bcx", 0U, XRING_SH_SENSOR_IDX_ALS);
    cur += XRING_SH_DTS_ALS_A17_SIZE;

    /* 3e. hall (index=7, count=1, 40 B): gpio_n=4, gpio_s=10 */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_HALL, 1U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    xring_shub_dts_write_common_a17(cur, XRING_SH_DTS_HALL_A17_SIZE,
                                    0U, 0U, 0U, 0U, 0U, 0U,
                                    "hall", 0U, XRING_SH_SENSOR_IDX_HALL);
    cur[0x20U] = 0x04U; /* gpio_n */
    cur[0x21U] = 0x0AU; /* gpio_s */
    cur += XRING_SH_DTS_HALL_A17_SIZE;

    /* 3f. A17 end sentinel (add_parse_end_info: 8 B hdr[0]=0x0E + 32 B rec[0x18]=0x0E) */
    xring_shub_dts_write_cat_hdr(cur, XRING_SH_SENSOR_IDX_END_A17, 0U);
    cur += XRING_SH_DTS_CAT_HDR_SIZE;
    xring_shub_zero_bytes(cur, XRING_SH_DTS_COMMON_A17_SIZE);
    cur[0x18U] = XRING_SH_SENSOR_IDX_END_A17;
    cur += XRING_SH_DTS_COMMON_A17_SIZE;

    return (size_t)(cur - dst);
}

/* =========================================================================
 * 6B. Hard-Allowlisted NS PMIC Sensor Rail SPMI Ch1 Enabler (LLDO3/MLDO4/HLDO6)
 *     Exact XR_REGL_UNSEC (< 0x2000) registers & double-read TRANS_DONE handshake
 *     proven on live O81A silicon (pmic_regulator_op.h + top_reg.h).
 * ========================================================================= */

static inline bool xring_shub_pmic_sensor_write_allowed(uint8_t usid, uint16_t addr)
{
    if (usid != XRING_PMIC_MAIN_USID || addr >= XRING_PMIC_NS_LIMIT) {
        return false;
    }
    return (addr == XRING_PMIC_LLDO3_PWR_REG || addr == XRING_PMIC_LLDO3_VSET_REG ||
            addr == XRING_PMIC_MLDO4_PWR_REG || addr == XRING_PMIC_MLDO4_VSET_REG ||
            addr == XRING_PMIC_HLDO6_PWR_REG || addr == XRING_PMIC_HLDO6_VSET_REG);
}

static inline int xring_shub_spmi_ch1_wait_idle(const xring_pl320_io_t *spmi_io)
{
    if (spmi_io == NULL || spmi_io->rd32 == NULL) return -1;
    for (uint32_t i = 0U; i < 200U; ++i) {
        if ((spmi_io->rd32(spmi_io->ctx, XRING_SPMI_CH1_CMD) & XRING_SPMI_CMD_EN) == 0U) {
            return 0;
        }
        if (spmi_io->delay_us != NULL) {
            spmi_io->delay_us(spmi_io->ctx, 5U);
        }
    }
    return -2;
}

static inline int xring_shub_spmi_ch1_wait_done(const xring_pl320_io_t *spmi_io)
{
    if (spmi_io == NULL || spmi_io->rd32 == NULL) return -1;
    for (uint32_t i = 0U; i < 200U; ++i) {
        uint32_t st = spmi_io->rd32(spmi_io->ctx, XRING_SPMI_CH1_CMD);
        bool fail = (st & XRING_SPMI_TRANS_FAIL) != 0U;
        bool done = (st & XRING_SPMI_TRANS_DONE) != 0U;
        if (!fail && !done) {
            if (spmi_io->delay_us != NULL) {
                spmi_io->delay_us(spmi_io->ctx, 5U);
            }
            continue;
        }
        if (!fail && done) {
            uint32_t st2 = spmi_io->rd32(spmi_io->ctx, XRING_SPMI_CH1_CMD);
            bool fail2 = (st2 & XRING_SPMI_TRANS_FAIL) != 0U;
            bool done2 = (st2 & XRING_SPMI_TRANS_DONE) != 0U;
            if (!fail2 && !done2) return 0;
            if (fail2 && !done2) return -3;
            continue;
        }
        if (fail && !done) {
            (void)spmi_io->rd32(spmi_io->ctx, XRING_SPMI_CH1_CMD);
        }
        return -3;
    }
    return -2;
}

static inline int xring_shub_spmi_ch1_read8(const xring_pl320_io_t *spmi_io,
                                            uint16_t addr, uint8_t *out_val)
{
    if (spmi_io == NULL || spmi_io->rd32 == NULL || spmi_io->wr32 == NULL ||
        out_val == NULL || !xring_sensor_pmic_is_ns_safe(addr)) {
        return -1;
    }
    int rc = xring_shub_spmi_ch1_wait_idle(spmi_io);
    if (rc != 0) return rc;
    uint32_t cmd = XRING_SPMI_CMD_EN |
                   ((uint32_t)XRING_PMIC_MAIN_USID << XRING_SPMI_SLAVEID_SHIFT) |
                   ((uint32_t)addr << XRING_SPMI_SLAVEADDR_SHIFT) |
                   (uint32_t)XRING_SPMI_OPC_EXT_READL;
    spmi_io->wr32(spmi_io->ctx, XRING_SPMI_CH1_CMD, cmd);
    rc = xring_shub_spmi_ch1_wait_done(spmi_io);
    if (rc != 0) return rc;
    *out_val = (uint8_t)(spmi_io->rd32(spmi_io->ctx, XRING_SPMI_CH1_DATA0) & 0xFFU);
    return 0;
}

static inline int xring_shub_spmi_ch1_write8_fenced(const xring_pl320_io_t *spmi_io,
                                                    uint16_t addr, uint8_t val)
{
    if (spmi_io == NULL || spmi_io->rd32 == NULL || spmi_io->wr32 == NULL ||
        !xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, addr)) {
        return -10;
    }
    int rc = xring_shub_spmi_ch1_wait_idle(spmi_io);
    if (rc != 0) return rc;
    spmi_io->wr32(spmi_io->ctx, XRING_SPMI_CH1_DATA0, (uint32_t)val);
    uint32_t cmd = XRING_SPMI_CMD_EN |
                   ((uint32_t)XRING_PMIC_MAIN_USID << XRING_SPMI_SLAVEID_SHIFT) |
                   ((uint32_t)addr << XRING_SPMI_SLAVEADDR_SHIFT) |
                   (uint32_t)XRING_SPMI_OPC_EXT_WRITEL;
    spmi_io->wr32(spmi_io->ctx, XRING_SPMI_CH1_CMD, cmd);
    return xring_shub_spmi_ch1_wait_done(spmi_io);
}

/* Enables one allowlisted sensor LDO rail (VSET RMW + PWR SW_EN bit 0 + 250 us settle + VR_EN bit 7 verify). */
static inline int xring_shub_spmi_ch1_enable_sensor_rail(const xring_pl320_io_t *spmi_io,
                                                         uint16_t pwr_reg,
                                                         uint16_t vset_reg,
                                                         uint8_t vset_mask,
                                                         uint8_t vset_code,
                                                         uint8_t *out_pwr_after)
{
    if (spmi_io == NULL ||
        !xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, pwr_reg) ||
        !xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, vset_reg)) {
        return -10;
    }
    for (uint32_t attempt = 0U; attempt < 4U; ++attempt) {
        uint8_t cur_pwr = 0U;
        if (xring_shub_spmi_ch1_read8(spmi_io, pwr_reg, &cur_pwr) != 0) {
            continue;
        }
        uint8_t cur_vset = 0U;
        if (xring_shub_spmi_ch1_read8(spmi_io, vset_reg, &cur_vset) != 0) {
            continue;
        }
        uint8_t want_vset = (uint8_t)((cur_vset & (uint8_t)(~vset_mask)) | (vset_code & vset_mask));
        if (cur_vset != want_vset) {
            if (xring_shub_spmi_ch1_write8_fenced(spmi_io, vset_reg, want_vset) != 0) {
                continue;
            }
        }
        if ((cur_pwr & (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) !=
            (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) {
            uint8_t next_pwr = (uint8_t)(cur_pwr | XRING_PMIC_PWR_SW_EN_BIT);
            if (xring_shub_spmi_ch1_write8_fenced(spmi_io, pwr_reg, next_pwr) != 0) {
                continue;
            }
            if (spmi_io->delay_us != NULL) {
                spmi_io->delay_us(spmi_io->ctx, 250U);
            }
        }
        uint8_t after = 0U;
        if (xring_shub_spmi_ch1_read8(spmi_io, pwr_reg, &after) == 0 &&
            (after & (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) ==
            (XRING_PMIC_PWR_VR_EN_BIT | XRING_PMIC_PWR_SW_EN_BIT)) {
            if (out_pwr_after != NULL) *out_pwr_after = after;
            return 0;
        }
    }
    return -4;
}

/* =========================================================================
 * 7. Pure-Integer IEEE-754 float32 Decoder & Android-to-Apple Coord Converter
 *    (ZERO FP/SIMD instructions; safe under -mgeneral-regs-only!)
 * ========================================================================= */

/* Converts IEEE-754 binary32 bit pattern into round(value * scale_num / scale_den),
 * clamped to [-max_abs, +max_abs]. Returns false on NaN/Inf. */
static inline bool xring_shub_f32_bits_to_scaled_i32(uint32_t bits,
                                                     uint32_t scale_num,
                                                     uint32_t scale_den,
                                                     int32_t max_abs,
                                                     int32_t *out)
{
    if (out == NULL || scale_den == 0U || max_abs <= 0) {
        return false;
    }
    uint32_t sign = (bits >> 31U) & 1U;
    uint32_t exp  = (bits >> 23U) & 0xFFU;
    uint32_t frac = bits & 0x007FFFFFU;

    if (exp == 0xFFU) {
        return false; /* NaN or Inf */
    }
    if (exp == 0U && frac == 0U) {
        *out = 0;
        return true;
    }

    int32_t shift;
    uint64_t mant;
    if (exp == 0U) {
        /* Subnormal: frac * 2^-149 */
        mant  = (uint64_t)frac;
        shift = -149;
    } else {
        /* Normal: (2^23 + frac) * 2^(exp - 127 - 23) */
        mant  = (1ULL << 23U) | (uint64_t)frac;
        shift = (int32_t)exp - 150;
    }

    /* Compute mag = round(mant * 2^shift * scale_num / scale_den) using pure 64-bit integer math.
     * Keep product bounded to avoid 64-bit overflow: scale_num <= 1,000,000 -> mant * scale_num <= 2^44. */
    uint64_t num = mant * (uint64_t)scale_num;
    uint64_t den = (uint64_t)scale_den;
    uint64_t mag = 0ULL;

    if (shift >= 0) {
        if (shift > 30) {
            mag = (uint64_t)max_abs;
        } else {
            uint64_t q = num / den;
            uint64_t r = num % den;
            if (q >= ((uint64_t)max_abs >> (uint32_t)shift) + 2ULL) {
                mag = (uint64_t)max_abs;
            } else {
                uint64_t q_sh = q << (uint32_t)shift;
                uint64_t r_sh = (r << (uint32_t)shift) + (den >> 1U);
                mag = q_sh + (r_sh / den);
            }
        }
    } else {
        uint32_t rshift = (uint32_t)(-shift);
        if (rshift >= 63U) {
            mag = 0ULL;
        } else {
            /* Divide num by (den * 2^rshift) without overflowing den<<rshift:
             * shift down in two stages if rshift > 24. */
            uint32_t pre = (rshift > 24U) ? (rshift - 24U) : 0U;
            uint32_t post = rshift - pre;
            uint64_t num_s = num >> pre;
            uint64_t denom = den << post;
            mag = (num_s + (denom >> 1U)) / denom;
        }
    }

    if (mag > (uint64_t)max_abs) {
        mag = (uint64_t)max_abs;
    }
    *out = sign ? -(int32_t)mag : (int32_t)mag;
    return true;
}

/* Converts Android m/s^2 float32 bits -> milli-g (1 g = 9.80665 m/s^2 -> * 100000000 / 980665) */
static inline bool xring_shub_mps2_f32_to_mg(uint32_t f32_bits, int32_t *mg_out)
{
    return xring_shub_f32_bits_to_scaled_i32(f32_bits, 100000000U, 980665U, 32000, mg_out);
}

/* Converts Android rad/s float32 bits -> 0.1 deg/s (1 rad/s = 572.9578 ddeg/s -> * 57296 / 100) */
static inline bool xring_shub_rads_f32_to_ddps(uint32_t f32_bits, int32_t *ddps_out)
{
    return xring_shub_f32_bits_to_scaled_i32(f32_bits, 57296U, 100U, 32000, ddps_out);
}

/* O81A (Xiaomi Pad 7S Pro / violin, 3200x2136 native landscape panel) default planar rotation:
 *   Verified simultaneously against live Android sensorservice.txt (L171 & L557) and iPadOS 27.0.1:
 *   - On landscape stand (Camera TOP, tilted 30 deg back):
 *       Android bmi3xy_acc = (+8.42, +0.04, +4.85) m/s^2 = (+859, +4, +495) mg, device_orient = 1
 *       ==> Android +X = +S_y (UP), +Z = +S_z (OUT), +Y = -S_x (LEFT)
 *   - On iPadOS 27.0.1 violin panel:
 *       UIDeviceOrientationPortrait (1, 0x65)      = 3200x2136 Landscape Upright  (app = (0, -1000, 0))
 *       UIDeviceOrientationPortraitUD (2, 0x66)    = 3200x2136 Landscape 180 deg  (app = (0, +1000, 0))
 *       UIDeviceOrientationLandscapeLeft (3, 0x67) = 2136x3200 Portrait 90 CCW    (app = (-1000, 0, 0))
 *       UIDeviceOrientationLandscapeRight(4, 0x68) = 2136x3200 Portrait 90 CW     (app = (+1000, 0, 0))
 *   - planar_rot = 3U is a proper SO(3) rotation (det = +1) where ACCEL, GYRO, and DEVICE_ORIENT
 *     agree 4/4 on upright poses + FaceUp/FaceDown:
 *       app_accel = (+and_y, -and_x, -and_z), app_gyro = (-and_gy, +and_gx, +and_gz).
 *   - Still 100% overridable via `imu-orient=<0..7>` boot-arg. */
#define XRING_O81A_DEFAULT_PLANAR_ROT 3U

/* Android device-frame (SHUB-processed, [02 04 05] ALREADY APPLIED!) -> Apple CoreMotion HID frame:
 *   - Negates all 3 axes (Android proper acceleration +g vs Apple gravity reaction -g)
 *   - Supports all 8 planar dihedral modes via `imu-orient=<0..7>` boot-arg:
 *       0..3 = 0/90/180/270 deg Z rotation of (-x, -y, -z) (3 = O81A/violin default)
 *       4..7 = 0/90/180/270 deg Z rotation of (-y, -x, -z) (reflected basis)
 *   - NEVER re-applies O81A [02 04 05] sensor mounting matrix! */
static inline void xring_shub_android_to_apple_accel_mg(int32_t and_x_mg, int32_t and_y_mg, int32_t and_z_mg,
                                                        uint8_t planar_rot,
                                                        int32_t *app_x_mg, int32_t *app_y_mg, int32_t *app_z_mg)
{
    int32_t nx = ((planar_rot & 4U) != 0U) ? -and_y_mg : -and_x_mg;
    int32_t ny = ((planar_rot & 4U) != 0U) ? -and_x_mg : -and_y_mg;
    int32_t nz = -and_z_mg;
    int32_t ox = nx, oy = ny;
    switch (planar_rot & 3U) {
        case 1U: /* 90 deg CW */
            ox = ny;
            oy = -nx;
            break;
        case 2U: /* 180 deg */
            ox = -nx;
            oy = -ny;
            break;
        case 3U: /* 270 deg CW */
            ox = -ny;
            oy = nx;
            break;
        case 0U:
        default:
            break;
    }
    if (app_x_mg != NULL) *app_x_mg = ox;
    if (app_y_mg != NULL) *app_y_mg = oy;
    if (app_z_mg != NULL) *app_z_mg = nz;
}

/* Android device-frame gyro (ddeg/s) -> Apple CoreMotion gyro (ddeg/s) with matching planar_rot (0..7) */
static inline void xring_shub_android_to_apple_gyro_ddps(int32_t and_x, int32_t and_y, int32_t and_z,
                                                         uint8_t planar_rot,
                                                         int32_t *app_x, int32_t *app_y, int32_t *app_z)
{
    int32_t bx = ((planar_rot & 4U) != 0U) ? and_y : and_x;
    int32_t by = ((planar_rot & 4U) != 0U) ? and_x : and_y;
    int32_t ox = bx, oy = by;
    switch (planar_rot & 3U) {
        case 1U:
            ox = by;
            oy = -bx;
            break;
        case 2U:
            ox = -bx;
            oy = -by;
            break;
        case 3U:
            ox = -by;
            oy = bx;
            break;
        case 0U:
        default:
            break;
    }
    if (app_x != NULL) *app_x = ox;
    if (app_y != NULL) *app_y = oy;
    if (app_z != NULL) *app_z = and_z;
}

/* =========================================================================
 * 8. Stage 2 SHUB Lifecycle States & Layer 5 Inner Sensor HAL Protocol Codec
 *    Binary-verified verbatim against outputs/sensors-stage2-shub/PROTOCOL.md
 *    (xr_sensor_client.so + xr_sensor_hal.so + live logcat/sensorservice on violin)
 * ========================================================================= */

typedef enum {
    XRING_SHUB_STATE_OFF             = 0U,
    XRING_SHUB_STATE_NS_PROBED       = 1U,
    XRING_SHUB_STATE_DTS_STAGED      = 2U,
    XRING_SHUB_STATE_WAIT_BOOT_END   = 3U,
    XRING_SHUB_STATE_ADT_CONNECTING  = 4U, /* Discovery: getSensorInfo(1, 27, 4) */
    XRING_SHUB_STATE_SUBSCRIBING     = 5U, /* ENABLE bmi3xy_acc + device_orient + gyro */
    XRING_SHUB_STATE_STREAMING       = 6U, /* Live 50Hz accel + 15Hz orient -> CoreMotion HID */
    XRING_SHUB_STATE_FAULT_RECOVERY  = 7U,
    XRING_SHUB_STATE_STAGE1_FALLBACK = 8U
} xring_shub_state_t;

/* Layer 5 Inner Sensor Protocol Constants (PROTOCOL.md §3-§5) */
#define XRING_XRS_ID_INFO_QUERY             0x00000051U /* 81: getSensorInfo RPC */
#define XRING_XRS_ID_ACCEL_DEFAULT          89U         /* 0x59: bmi3xy_acc calibrated */
#define XRING_XRS_ID_ACCEL_UNCAL_DEFAULT    5U          /* 0x05: bmi3xy_acc uncalibrated */
#define XRING_XRS_ID_DEVICE_ORIENT_DEFAULT  101U        /* 0x65: device_orient */
#define XRING_XRS_ID_GRAVITY_DEFAULT        113U        /* 0x71: gravity */
#define XRING_XRS_ID_LIGHT_DEFAULT          1U          /* 0x01: stk3bcx ALS */

#define XRING_XRS_CMD_SENSOR_REQUEST        0x01U
#define XRING_XRS_CMD_GET_SENSOR_INFO       0x02U

#define XRING_XRS_ACT_ENABLE                1U
#define XRING_XRS_ACT_DISABLE               2U
#define XRING_XRS_ACT_CONFIG                3U
#define XRING_XRS_ACT_FLUSH                 4U
#define XRING_XRS_ACT_CUSTOM                5U

#define XRING_XRS_EVT_DATA_NON_WAKEUP       0x01U
#define XRING_XRS_EVT_SENSOR_INFO_RSP       0x04U
#define XRING_XRS_EVT_FLUSH_COMPLETE        0x06U
#define XRING_XRS_EVT_DIRECT_CHANNEL        0x0AU
#define XRING_XRS_EVT_DATA_WAKEUP           0x0BU
#define XRING_XRS_EVT_RESET_RESAMPLER       0x10U

#define XRING_ANDROID_SENSOR_TYPE_ACCEL         1U
#define XRING_ANDROID_SENSOR_TYPE_GYRO          4U
#define XRING_ANDROID_SENSOR_TYPE_LIGHT         5U
#define XRING_ANDROID_SENSOR_TYPE_GRAVITY       9U
#define XRING_ANDROID_SENSOR_TYPE_DEVICE_ORIENT 27U
#define XRING_ANDROID_SENSOR_TYPE_ACCEL_UNCAL   35U

#define XRING_XRS_TX_HDR_BYTES              8U
#define XRING_XRS_GET_INFO_INNER_BYTES      12U  /* 8 B hdr + 4 B android_type */
#define XRING_XRS_REQ_MSG_BYTES             20U  /* action/wkup/cfg_len + 2*i64 */
#define XRING_XRS_REQ_INNER_BYTES           28U  /* 8 B hdr + 20 B req_msg */
#define XRING_XRS_RSP_BYTES                 12U  /* inside XR_ADT_RSP (0xA4) */
#define XRING_XRS_EVT_HDR_BYTES             8U   /* inside XR_ADT_NORMAL (0xA2/0xB2) */
#define XRING_XRS_SENSOR_INFO_WIRE_BYTES    200U /* 0xC8 per discovered sensor */
#define XRING_XRS_IMU_SAMPLE_BYTES          40U  /* 0x28: ts + 3*f32 + rsvd + bias */
#define XRING_XRS_DEV_ORIENT_SAMPLE_BYTES   16U  /* 0x10: ts + i8 orient + pad[7] */

#define XRING_XRS_PERIOD_50HZ_NS            20000000LL
#define XRING_XRS_PERIOD_15HZ_NS            66667000LL
#define XRING_XRS_PERIOD_5HZ_NS             200000000LL
#define XRING_XRS_MAX_LATENCY_CAP_NS        600000000000LL

typedef struct {
    uint32_t sensor_id;
    uint8_t  req_action;
    int32_t  status;
} xring_xrs_rsp_t;

typedef struct {
    uint8_t        event_type;
    uint16_t       data_len;
    uint32_t       sensor_id;
    const uint8_t *data;
} xring_xrs_event_view_t;

typedef struct {
    int64_t  timestamp_ns;
    int32_t  x;          /* accel/gravity: Android mg; gyro: Android ddeg/s */
    int32_t  y;
    int32_t  z;
    uint32_t bias_valid;
} xring_xrs_imu_decoded_t;

typedef struct {
    int64_t timestamp_ns;
    int8_t  orientation; /* 0=ROT_0, 1=ROT_90, 2=ROT_180, 3=ROT_270, -1=unknown */
} xring_xrs_dev_orient_decoded_t;

/* Builds 16-byte XR_ADT_REQUEST (0xA3) carrying getSensorInfo(android_sensor_type).
 * Matches PROTOCOL.md §5 Step 1 byte-for-byte. */
static inline int xring_xrs_encode_get_info_adt(uint8_t *out, size_t out_cap,
                                                uint32_t android_sensor_type,
                                                size_t *out_len)
{
    uint8_t inner[XRING_XRS_GET_INFO_INNER_BYTES];
    xring_shub_wr_u32_le(inner + 0U, XRING_XRS_ID_INFO_QUERY);
    inner[4] = XRING_XRS_CMD_GET_SENSOR_INFO;
    inner[5] = 0U;
    xring_shub_wr_u16_le(inner + 6U, 4U);
    xring_shub_wr_u32_le(inner + 8U, android_sensor_type);
    return xring_adt_encode_packet(out, out_cap,
                                   XRING_ADT_TYPE_REQUEST, false,
                                   XRING_ADT_CLIENT_SENSOR_HAL,
                                   inner, (uint16_t)sizeof(inner), out_len);
}

/* Builds 32-byte XR_ADT_REQUEST (0xA3) carrying ENABLE/DISABLE/CONFIG/FLUSH for sensor_id.
 * Matches PROTOCOL.md §5 Steps 2, 3, and 5 byte-for-byte. */
static inline int xring_xrs_encode_request_adt(uint8_t *out, size_t out_cap,
                                               uint32_t sensor_id,
                                               uint8_t action,
                                               uint8_t wakeup_type,
                                               int64_t sampling_ns,
                                               int64_t max_latency_ns,
                                               size_t *out_len)
{
    if (action < XRING_XRS_ACT_ENABLE || action > XRING_XRS_ACT_CUSTOM) {
        return -1;
    }
    bool with_cfg = (action == XRING_XRS_ACT_ENABLE || action == XRING_XRS_ACT_CONFIG);
    uint16_t cfg_len = with_cfg ? 16U : 0U;
    int64_t s_ns = with_cfg ? sampling_ns : 0LL;
    int64_t l_ns = with_cfg ? max_latency_ns : 0LL;
    if (s_ns < 0LL) s_ns = 0LL;
    if (l_ns < 0LL) l_ns = 0LL;
    if (l_ns > XRING_XRS_MAX_LATENCY_CAP_NS) l_ns = XRING_XRS_MAX_LATENCY_CAP_NS;

    uint8_t inner[XRING_XRS_REQ_INNER_BYTES];
    xring_shub_wr_u32_le(inner + 0U, sensor_id);
    inner[4] = XRING_XRS_CMD_SENSOR_REQUEST;
    inner[5] = 0U;
    xring_shub_wr_u16_le(inner + 6U, XRING_XRS_REQ_MSG_BYTES);
    inner[8]  = action;
    inner[9]  = (wakeup_type != 0U) ? 1U : 0U;
    xring_shub_wr_u16_le(inner + 10U, cfg_len);
    xring_shub_wr_u64_le(inner + 12U, (uint64_t)s_ns);
    xring_shub_wr_u64_le(inner + 20U, (uint64_t)l_ns);

    return xring_adt_encode_packet(out, out_cap,
                                   XRING_ADT_TYPE_REQUEST, false,
                                   XRING_ADT_CLIENT_SENSOR_HAL,
                                   inner, (uint16_t)sizeof(inner), out_len);
}

/* Decodes 12-byte xrs_rsp_pkt inside XR_ADT_RSP (0xA4). */
static inline int xring_xrs_decode_rsp(const uint8_t *data, size_t len, xring_xrs_rsp_t *out)
{
    if (data == NULL || out == NULL || len < XRING_XRS_RSP_BYTES) {
        return -1;
    }
    out->sensor_id  = xring_shub_rd_u32_le(data + 0U);
    out->req_action = data[4];
    out->status     = (int32_t)xring_shub_rd_u32_le(data + 8U);
    return 0;
}

/* Decodes 8-byte xrs_event_pkt_hdr inside XR_ADT_NORMAL (0xA2 / 0xB2). */
static inline int xring_xrs_decode_event_hdr(const uint8_t *data, size_t len,
                                             xring_xrs_event_view_t *out)
{
    if (data == NULL || out == NULL || len < XRING_XRS_EVT_HDR_BYTES) {
        return -1;
    }
    uint16_t dlen = xring_shub_rd_u16_le(data + 2U);
    if ((size_t)dlen > len - XRING_XRS_EVT_HDR_BYTES) {
        return -2;
    }
    out->event_type = data[0];
    out->data_len   = dlen;
    out->sensor_id  = xring_shub_rd_u32_le(data + 4U);
    out->data       = (dlen > 0U) ? (data + XRING_XRS_EVT_HDR_BYTES) : NULL;
    return 0;
}

/* Scans N * 200-byte xrs_sensor_info_wire records for matching Android sensor type (+0x8C),
 * returning its live xr_sensor_id (+0x00) and flags (+0xC0). Prefers non-wakeup entries when multiple match. */
static inline bool xring_xrs_find_sensor_info_in_list(const uint8_t *data, size_t len,
                                                      int32_t want_android_type,
                                                      uint32_t *out_xr_id,
                                                      uint32_t *out_flags)
{
    if (data == NULL || out_xr_id == NULL || len < XRING_XRS_SENSOR_INFO_WIRE_BYTES) {
        return false;
    }
    size_t count = len / XRING_XRS_SENSOR_INFO_WIRE_BYTES;
    bool found = false;
    uint32_t best_id = 0U;
    uint32_t best_flags = 0U;
    for (size_t i = 0U; i < count; ++i) {
        const uint8_t *rec = data + (i * XRING_XRS_SENSOR_INFO_WIRE_BYTES);
        uint32_t xr_id = xring_shub_rd_u32_le(rec + 0x00U);
        int32_t  atype = (int32_t)xring_shub_rd_u32_le(rec + 0x8CU);
        uint32_t flags = xring_shub_rd_u32_le(rec + 0xC0U);
        if (atype == want_android_type && xr_id != 0U) {
            if (!found || (flags & 0x01U) == 0U) {
                best_id    = xr_id;
                best_flags = flags;
                found      = true;
                if ((flags & 0x01U) == 0U) {
                    break; /* Found preferred non-wakeup sensor */
                }
            }
        }
    }
    if (found) {
        *out_xr_id = best_id;
        if (out_flags != NULL) {
            *out_flags = best_flags;
        }
    }
    return found;
}

static inline bool xring_xrs_find_sensor_id_in_info_list(const uint8_t *data, size_t len,
                                                         int32_t want_android_type,
                                                         uint32_t *out_xr_id)
{
    return xring_xrs_find_sensor_info_in_list(data, len, want_android_type, out_xr_id, NULL);
}

/* Decodes one 40-byte xrs_imu_sample using pure-integer IEEE-754 decoding (0 FP/SIMD). */
static inline int xring_xrs_decode_imu_sample(const uint8_t *rec40, size_t len,
                                              bool is_gyro,
                                              xring_xrs_imu_decoded_t *out)
{
    if (rec40 == NULL || out == NULL || len < XRING_XRS_IMU_SAMPLE_BYTES) {
        return -1;
    }
    uint32_t bx = xring_shub_rd_u32_le(rec40 + 0x08U);
    uint32_t by = xring_shub_rd_u32_le(rec40 + 0x0CU);
    uint32_t bz = xring_shub_rd_u32_le(rec40 + 0x10U);
    int32_t vx = 0, vy = 0, vz = 0;
    bool ok = is_gyro
                  ? (xring_shub_rads_f32_to_ddps(bx, &vx) &&
                     xring_shub_rads_f32_to_ddps(by, &vy) &&
                     xring_shub_rads_f32_to_ddps(bz, &vz))
                  : (xring_shub_mps2_f32_to_mg(bx, &vx) &&
                     xring_shub_mps2_f32_to_mg(by, &vy) &&
                     xring_shub_mps2_f32_to_mg(bz, &vz));
    if (!ok) {
        return -2; /* NaN / Inf rejected */
    }
    out->timestamp_ns = (int64_t)xring_shub_rd_u64_le(rec40 + 0x00U);
    out->x            = vx;
    out->y            = vy;
    out->z            = vz;
    out->bias_valid   = xring_shub_rd_u32_le(rec40 + 0x18U);
    return 0;
}

/* Decodes one 16-byte xrs_device_orient_sample (id=101). */
static inline int xring_xrs_decode_device_orient_sample(const uint8_t *rec16, size_t len,
                                                        xring_xrs_dev_orient_decoded_t *out)
{
    if (rec16 == NULL || out == NULL || len < XRING_XRS_DEV_ORIENT_SAMPLE_BYTES) {
        return -1;
    }
    int8_t ori = (int8_t)rec16[0x08U];
    if (ori < -1 || ori > 3) {
        return -2;
    }
    out->timestamp_ns = (int64_t)xring_shub_rd_u64_le(rec16 + 0x00U);
    out->orientation  = ori;
    return 0;
}

/* Maps Android SensorHub device_orient (0..3) + imu_orient (0..7) -> Apple xring_sensor_orientation_t (1..4). */
static inline xring_sensor_orientation_t xring_xrs_device_orient_to_cm(int8_t and_orient, uint8_t imu_orient)
{
    if (and_orient < 0 || and_orient > 3) {
        return XRING_ORIENT_UNKNOWN;
    }
    /* Cycle in 90-degree order: Portrait(1) -> LandscapeLeft(3) -> PortraitUD(2) -> LandscapeRight(4) */
    static const xring_sensor_orientation_t kCycle[4] = {
        XRING_ORIENT_PORTRAIT,
        XRING_ORIENT_LANDSCAPE_LEFT,
        XRING_ORIENT_PORTRAIT_UPSIDE_DOWN,
        XRING_ORIENT_LANDSCAPE_RIGHT
    };
    uint32_t idx = (uint32_t)and_orient;
    if ((imu_orient & 4U) != 0U) {
        /* Reflected / landscape-natural basis */
        idx = (4U - idx) & 3U;
    }
    idx = (idx + (uint32_t)(imu_orient & 3U)) & 3U;
    return kCycle[idx];
}

/* =========================================================================
 * 8b. NuttX Plaintext Log Ring Tail Extractor (0x45000000, size 0xFFFF0)
 *     Verified against shub_log_daemon (0x41e0..0x421c, 0x4b04..0x4cb8):
 *     wr_ptr @ 0x450FFFF0, rd_ptr @ 0x450FFFF4.
 * ========================================================================= */

typedef struct {
    size_t off1;
    size_t len1;
    size_t off2;
    size_t len2;
} xring_shub_log_spans_t;

/* Computes up to 2 circular byte spans ending at wr_ptr (for targeted PoC cache invalidation).
 * Returns false if wr_ptr > ring_size or ring_size == 0. */
static inline bool xring_shub_log_tail_spans(size_t ring_size, uint32_t wr_ptr,
                                             size_t max_tail, bool wrapped,
                                             xring_shub_log_spans_t *out)
{
    if (out == NULL || ring_size == 0U || (size_t)wr_ptr > ring_size) {
        return false;
    }
    out->off1 = 0U;
    out->len1 = 0U;
    out->off2 = 0U;
    out->len2 = 0U;

    size_t want = max_tail;
    if (want > ring_size) {
        want = ring_size;
    }
    if (want == 0U) {
        return true;
    }
    size_t wp = (size_t)wr_ptr;
    if (wp >= want) {
        out->off1 = wp - want;
        out->len1 = want;
        return true;
    }
    if (wrapped) {
        size_t pre = want - wp;
        out->off1 = ring_size - pre;
        out->len1 = pre;
        out->off2 = 0U;
        out->len2 = wp;
        return true;
    }
    out->off1 = 0U;
    out->len1 = wp;
    return true;
}

static inline void xring_shub_log_append_sanitized(const uint8_t *src, size_t len,
                                                   char *out, size_t out_cap,
                                                   size_t *pos_io, bool *started_io)
{
    for (size_t i = 0U; i < len && (*pos_io + 1U) < out_cap; ++i) {
        uint8_t c = src[i];
        if (!(*started_io) && c == 0U) {
            continue; /* Skip leading NULs on unwritten DDR */
        }
        *started_io = true;
        if (c == (uint8_t)'\r') {
            continue;
        }
        char ch;
        if (c == (uint8_t)'\n') {
            if (*pos_io > 0U && out[*pos_io - 1U] == '|') {
                continue; /* Collapse consecutive line breaks */
            }
            ch = '|';
        } else if (c == (uint8_t)'\t') {
            ch = ' ';
        } else if (c >= 0x20U && c <= 0x7EU) {
            ch = (char)c;
        } else {
            ch = '.';
        }
        out[(*pos_io)++] = ch;
    }
}

/* Extracts up to max_tail bytes ending at wr_ptr from the circular SHUB_NS_DDR_LOG ring,
 * sanitizing CR/LF/NUL/non-ASCII into printable single-line ASCII for COM4 diagnostics.
 * Returns chars written (excluding NUL). */
static inline size_t xring_shub_extract_log_tail(const uint8_t *ring, size_t ring_size,
                                                 uint32_t wr_ptr, size_t max_tail,
                                                 char *out, size_t out_cap)
{
    if (out == NULL || out_cap == 0U) {
        return 0U;
    }
    out[0] = '\0';
    if (ring == NULL || ring_size == 0U || (size_t)wr_ptr > ring_size) {
        return 0U;
    }
    bool wrapped = (ring[ring_size - 1U] != 0U);
    if (wr_ptr == 0U && !wrapped) {
        return 0U;
    }
    size_t want = max_tail;
    if (want >= out_cap) {
        want = out_cap - 1U;
    }
    xring_shub_log_spans_t sp;
    if (!xring_shub_log_tail_spans(ring_size, wr_ptr, want, wrapped, &sp)) {
        return 0U;
    }
    size_t pos = 0U;
    bool started = false;
    if (sp.len1 > 0U) {
        xring_shub_log_append_sanitized(ring + sp.off1, sp.len1, out, out_cap, &pos, &started);
    }
    if (sp.len2 > 0U) {
        xring_shub_log_append_sanitized(ring + sp.off2, sp.len2, out, out_cap, &pos, &started);
    }
    out[pos] = '\0';
    return pos;
}

/* =========================================================================
 * 9. Deterministic Pure-C Stage 2 SHUB Core Selftest (Zero Hardware Touches)
 * ========================================================================= */

typedef struct {
    uint32_t regs[1024]; /* 4 KiB mock PL320 / LPIS_ACTRL window */
    uint8_t  auto_ack_tx_mbox;
    uint8_t  delay_calls;
} xring_shub_selftest_mock_t;

static inline uint32_t xring_shub_st_rd32(void *ctx, uint32_t off)
{
    xring_shub_selftest_mock_t *m = (xring_shub_selftest_mock_t *)ctx;
    if (m == NULL || (off & 3U) != 0U || (off >> 2U) >= 1024U) return 0U;
    return m->regs[off >> 2U];
}

static inline void xring_shub_st_wr32(void *ctx, uint32_t off, uint32_t val)
{
    xring_shub_selftest_mock_t *m = (xring_shub_selftest_mock_t *)ctx;
    if (m == NULL || (off & 3U) != 0U || (off >> 2U) >= 1024U) return;
    m->regs[off >> 2U] = val;
    /* Auto-ACK TX mbox when SEND=1 is written */
    uint32_t tx_send = xring_pl320_mbox_reg_offset(m->auto_ack_tx_mbox, XRING_PL320_REG_SEND);
    if (off == tx_send && val == XRING_PL320_SEND_MSG2DST) {
        m->regs[off >> 2U] = XRING_PL320_SEND_MSG2SRC;
    }
}

static inline void xring_shub_st_delay(void *ctx, uint32_t us)
{
    (void)us;
    xring_shub_selftest_mock_t *m = (xring_shub_selftest_mock_t *)ctx;
    if (m != NULL && m->delay_calls < 255U) {
        m->delay_calls++;
    }
}

typedef struct {
    uint32_t count;
    uint8_t  last_type;
    uint8_t  last_flag;
    uint16_t last_len;
    uint8_t  first_byte;
} xring_shub_st_adt_ctx_t;

static inline void xring_shub_st_adt_cb(const xring_adt_pkt_view_t *pkt, void *ctx)
{
    xring_shub_st_adt_ctx_t *c = (xring_shub_st_adt_ctx_t *)ctx;
    if (pkt == NULL || c == NULL) return;
    c->count++;
    c->last_type = pkt->type;
    c->last_flag = pkt->bit_flag;
    c->last_len  = pkt->data_len;
    c->first_byte = (pkt->data != NULL && pkt->data_len > 0U) ? pkt->data[0] : 0U;
}

/* Keep stack usage tiny (< 512 B): test helpers receive caller scratch or use small buffers. */
static inline int xring_shub_core_selftest_with_scratch(xring_shub_selftest_mock_t *mock,
                                                        xring_ipc_rx_reasm_t *reasm)
{
    if (mock == NULL || reasm == NULL) return -1;
    xring_shub_zero_bytes((uint8_t *)mock, sizeof(*mock));
    xring_ipc_rx_reasm_init(reasm);

    /* 1. Verify PL320 word register map: DR0..6 at m*0x40+0x24, DR_NEW0..7 at m*0x20+0x0A00 */
    if (xring_pl320_word_reg_offset(0U, 0U) != 0x0024U ||
        xring_pl320_word_reg_offset(0U, 6U) != 0x003CU ||
        xring_pl320_word_reg_offset(0U, 7U) != 0x0A00U ||
        xring_pl320_word_reg_offset(0U, 14U) != 0x0A1CU ||
        xring_pl320_word_reg_offset(7U, 7U) != 0x0AE0U ||
        xring_pl320_word_reg_offset(7U, 14U) != 0x0AFCU ||
        xring_pl320_word_reg_offset(9U, 7U) != 0x0B20U ||
        xring_pl320_word_reg_offset(23U, 14U) != 0x0CFCU ||
        xring_pl320_word_reg_offset(24U, 0U) != UINT32_MAX) {
        return -10;
    }

    /* 2. PL320 60B TX -> RX loopback over DR0..6 + DR_NEW0..7 */
    xring_pl320_io_t io = { xring_shub_st_rd32, xring_shub_st_wr32, xring_shub_st_delay, mock };
    xring_pl320_vc_cfg_t vc42 = xring_shub_vc_cfg_default();
    mock->auto_ack_tx_mbox = vc42.tx_mbox;
    uint8_t seq = 3U;
    uint8_t boot_pl[4];
    xring_shub_wr_u32_le(boot_pl, (XRING_SH_FLAG_ALL_READY << XRING_SH_RECOVERY_SHIFT) | XRING_SH_BOOT_APP_INIT_END);
    if (xring_ipc_tx_send_msg(&io, &vc42, &seq, XRING_SH_TAG_PM_AP_SR, XRING_SH_CMD_BOOT_STATE,
                              boot_pl, sizeof(boot_pl), 1000U, 1000U) != 0) {
        return -11;
    }
    /* Copy TX mbox 0 DR/DR_NEW words into RX mbox 9 and trigger SEND=1.
     * Also verify Fix #1: TX control byte MUST be 0x10 (resp=0 IPC_SEND_NO_RESP, NOT 0x30). */
    uint8_t rx_frame[XRING_IPC_MAX_PKT_BYTES];
    if (xring_pl320_read_frame_words(&io, vc42.tx_mbox, rx_frame) != 0 ||
        rx_frame[1] != 0x10U ||
        xring_pl320_write_frame_words(&io, vc42.rx_mbox, rx_frame, sizeof(rx_frame)) != 0) {
        return -12;
    }
    io.wr32(io.ctx, xring_pl320_mbox_reg_offset(vc42.rx_mbox, XRING_PL320_REG_MODE), XRING_PL320_MODE_MANUAL_ACK);
    io.wr32(io.ctx, xring_pl320_mbox_reg_offset(vc42.rx_mbox, XRING_PL320_REG_SEND), XRING_PL320_SEND_MSG2DST);
    uint8_t polled[XRING_IPC_MAX_PKT_BYTES];
    if (xring_pl320_rx_poll(&io, &vc42, polled) != 1) {
        return -13;
    }
    if (io.rd32(io.ctx, xring_pl320_mbox_reg_offset(vc42.rx_mbox, XRING_PL320_REG_SEND)) != XRING_PL320_SEND_MSG2SRC) {
        return -14;
    }
    xring_ipc_rx_msg_t rx_msg;
    xring_shub_boot_msg_t bmsg;
    if (xring_ipc_rx_feed_frame(reasm, polled, &rx_msg) != 1 ||
        xring_shub_decode_boot_state_pkt(&rx_msg, &bmsg) != 0 ||
        bmsg.boot_state != XRING_SH_BOOT_APP_INIT_END ||
        bmsg.recovery_state != XRING_SH_FLAG_ALL_READY) {
        return -15;
    }

    /* 3. LPIS_ACTRL + 0x0080 bit 29 double-read check */
    mock->regs[XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS >> 2U] = XRING_SH_SYS_STATUS_READY_MASK;
    uint32_t raw_stat = 0U;
    if (!xring_shub_check_sys_status_ready(&io, &raw_stat) || raw_stat != XRING_SH_SYS_STATUS_READY_MASK) {
        return -16;
    }

    /* 4. Layer-5 adt_packet encode + cmd-pad strip + parse */
    uint8_t adt_stream[32];
    const uint8_t adt_pl[4] = { 0x5AU, 0x11U, 0x22U, 0x33U };
    size_t adt_len = 0U;
    adt_stream[0] = 0xEEU; /* 2 bytes of IPC alignment pad */
    adt_stream[1] = 0xEEU;
    if (xring_adt_encode_packet(adt_stream + 2U, sizeof(adt_stream) - 2U,
                                XRING_ADT_TYPE_NORMAL, false, XRING_ADT_CLIENT_SENSOR_HAL,
                                adt_pl, 4U, &adt_len) != 0 || adt_len != 8U) {
        return -17;
    }
    xring_shub_st_adt_ctx_t actx = { 0U, 0U, 0U, 0U, 0U };
    if (xring_adt_parse_ipc_stream(adt_stream, 2U + adt_len, 2U, xring_shub_st_adt_cb, &actx) != 1 ||
        actx.count != 1U || actx.last_type != XRING_ADT_TYPE_NORMAL ||
        actx.last_flag != XRING_ADT_CLIENT_SENSOR_HAL || actx.last_len != 4U ||
        actx.first_byte != 0x5AU) {
        return -18;
    }

    /* 5. Pure-integer float32 m/s^2 -> mg & Android->Apple transform (NO double [02 04 05]!) */
    int32_t mg_1g = 0, mg_neg1g = 0, ddps_1rad = 0;
    /* +9.80665f = 0x411CE80A, -9.80665f = 0xC11CE80A, +1.0f = 0x3F800000 */
    if (!xring_shub_mps2_f32_to_mg(0x411CE80AU, &mg_1g) || mg_1g < 999 || mg_1g > 1001 ||
        !xring_shub_mps2_f32_to_mg(0xC11CE80AU, &mg_neg1g) || mg_neg1g > -999 || mg_neg1g < -1001 ||
        !xring_shub_rads_f32_to_ddps(0x3F800000U, &ddps_1rad) || ddps_1rad < 572 || ddps_1rad > 574) {
        return -19;
    }
    int32_t ax = 0, ay = 0, az = 0;
    /* Android FaceUp = (0, 0, +1000 mg) -> Apple FaceUp = (0, 0, -1000 mg) */
    xring_shub_android_to_apple_accel_mg(0, 0, 1000, 0U, &ax, &ay, &az);
    if (ax != 0 || ay != 0 || az != -1000) {
        return -20;
    }

    /* 6. PROTOCOL.md §5 exact Layer 5 HAL hex vectors (getSensorInfo, ENABLE, RSP, live IMU + DeviceOrient) */
    uint8_t hal_buf[40];
    size_t hal_len = 0U;
    static const uint8_t kExpectGetInfo1[16] = {
        0xA3U, 0x01U, 0x0CU, 0x00U,
        0x51U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x04U, 0x00U,
        0x01U, 0x00U, 0x00U, 0x00U
    };
    if (xring_xrs_encode_get_info_adt(hal_buf, sizeof(hal_buf), XRING_ANDROID_SENSOR_TYPE_ACCEL, &hal_len) != 0 ||
        hal_len != 16U) {
        return -21;
    }
    for (size_t i = 0U; i < 16U; ++i) {
        if (hal_buf[i] != kExpectGetInfo1[i]) return -22;
    }
    static const uint8_t kExpectEn89[32] = {
        0xA3U, 0x01U, 0x1CU, 0x00U,
        0x59U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x14U, 0x00U,
        0x01U, 0x00U, 0x10U, 0x00U, 0x00U, 0x2DU, 0x31U, 0x01U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    if (xring_xrs_encode_request_adt(hal_buf, sizeof(hal_buf), XRING_XRS_ID_ACCEL_DEFAULT,
                                     XRING_XRS_ACT_ENABLE, 0U, XRING_XRS_PERIOD_50HZ_NS, 0LL,
                                     &hal_len) != 0 || hal_len != 32U) {
        return -23;
    }
    for (size_t i = 0U; i < 32U; ++i) {
        if (hal_buf[i] != kExpectEn89[i]) return -24;
    }
    /* Decode PROTOCOL.md §5 Step 4 live (8.42, 0.04, 4.85) m/s^2 40B sample -> (859, 4, 495) mg */
    static const uint8_t kLiveSample40[40] = {
        0x1CU, 0x28U, 0x11U, 0x9BU, 0x02U, 0x00U, 0x00U, 0x00U,
        0x52U, 0xB8U, 0x06U, 0x41U, /* +8.42f */
        0x0AU, 0xD7U, 0x23U, 0x3DU, /* +0.04f */
        0x33U, 0x33U, 0x9BU, 0x40U, /* +4.85f */
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0
    };
    xring_xrs_imu_decoded_t dec_imu;
    if (xring_xrs_decode_imu_sample(kLiveSample40, sizeof(kLiveSample40), false, &dec_imu) != 0 ||
        dec_imu.timestamp_ns != 11191527452LL ||
        dec_imu.x < 858 || dec_imu.x > 860 ||
        dec_imu.y < 3   || dec_imu.y > 5 ||
        dec_imu.z < 494 || dec_imu.z > 496) {
        return -25;
    }
    /* PMIC allowlist fence check (LLDO3/MLDO4/HLDO6 allowed; MLDO5 0x246B hard-rejected) */
    if (!xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, XRING_PMIC_LLDO3_PWR_REG) ||
        !xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, XRING_PMIC_MLDO4_VSET_REG) ||
        !xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, XRING_PMIC_HLDO6_PWR_REG) ||
        xring_shub_pmic_sensor_write_allowed(XRING_PMIC_MAIN_USID, XRING_PMIC_MLDO5_FORBIDDEN_REG) ||
        xring_shub_pmic_sensor_write_allowed(0x00U, XRING_PMIC_LLDO3_PWR_REG)) {
        return -26;
    }
    /* Fix #3 + NuttX circular log-tail sanitizer quick self-check */
    static const uint8_t kValidAppHdr[16] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0x53U, 0x26U, 0xFAU, 0x01U, 0x56U, 0x26U, 0xFAU, 0x01U
    };
    static const uint8_t kBadAppHdr[16] = {
        0x53U, 0x26U, 0xFAU, 0x01U, 0x56U, 0x26U, 0xFAU, 0x01U, 0, 0, 0, 0, 0, 0, 0, 0
    };
    if (!xring_shub_app_dts_header_is_valid(kValidAppHdr, sizeof(kValidAppHdr)) ||
        xring_shub_app_dts_header_is_valid(kBadAppHdr, sizeof(kBadAppHdr))) {
        return -27;
    }
    static const uint8_t kMiniRing[12] = { 'E', 'N', 'D', '\r', '\n', 'X', 'A', 'B', 'C', '\n', 'O', 'K' };
    char mini_out[16];
    size_t mn = xring_shub_extract_log_tail(kMiniRing, sizeof(kMiniRing), 5U, 8U, mini_out, sizeof(mini_out));
    if (mn == 0U || mini_out[0] != '|' || mini_out[1] != 'O' || mini_out[2] != 'K') {
        return -28;
    }

    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_SHUB_CORE_H */
