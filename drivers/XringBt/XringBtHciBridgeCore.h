#ifndef XRING_BT_HCI_BRIDGE_CORE_V21_H
#define XRING_BT_HCI_BRIDGE_CORE_V21_H

/*
 * XringBtHciBridgeCore.h (bt@2.1 / Slice 2A) — Pure Freestanding C11/C++
 * Bidirectional H4 HCI Packet Engine, Ring Buffers, Broadcom-Compat VSC Shim,
 * and 24A446 bluetoothd com.apple.uart.sk.bluetooth Sockopt/Termios Core.
 *
 * Verified against:
 *   - Real 24A446 /usr/sbin/bluetoothd disassembly (sha256=cfd94854...):
 *       0x10026fcb8..0x100270290:
 *         setsockopt(fd, SYSPROTO_CONTROL, 0x800C5414, {1024, 63, 63}, 12)
 *         getsockopt(fd, SYSPROTO_CONTROL, 0x40105412, uuid[16], &16)
 *         os_channel_create(uuid, 0) + kqueue(EVFILT_READ/WRITE)
 *         getsockopt(TIOCGETA 0x40487413, termios, 72)
 *         setsockopt(TIOCSETA 0x80487414, termios, 72)
 *   - MediaTek MT6639 btmtk_main.c:
 *       Leading 0xFF/0x00 sleeper noise stripping at H4 boundaries
 *       Dynamic patch DL event: 04 0E 04 01 01 FE <bin_index>
 *   - Unpatched stock 24A446 bluetoothd Slice 2A VSC bridge:
 *       Rewrites HCI_Read_Local_Version (0x1001) mfr 0x0046 (MTK) -> 0x000F (BCM)
 *       Intercepts Broadcom OGF=0x3F (0xFCxx) VSCs and synthesizes clean
 *       Command Complete (04 0E 04 01 <op_lo> <op_hi> 00) so stock bluetoothd
 *       initializes cleanly without requiring a binary patch to bluetoothd.
 *
 * Constraints:
 *   - Pure freestanding C11/C++: 0 libc, 0 heap allocation, 0 XNU headers.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringBtUartCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Fixed-Capacity H4 Frame Ring Buffer (Zero Heap Allocation, Wrap-Safe)
 * ============================================================================ */

#define XR_BT_BRIDGE_RING_SLOTS         32u /* power-of-2; 32 * 2064 B ~= 66 KiB BSS */
#define XR_BT_BRIDGE_RING_MASK          (XR_BT_BRIDGE_RING_SLOTS - 1u)

#define XR_HCI_OGF_VENDOR               0x3Fu
#define XR_HCI_OP_BCM_WRITE_BD_ADDR     0xFC01u
#define XR_HCI_OP_MTK_DYNAMIC_DL_EVT    0xFE01u
/* 24A446 bluetoothd optional standard HCI compatibility opcodes (#173) */
#define XR_HCI_OP_RD_DEF_ERR_DATA_RPT   0x0C5Au
#define XR_HCI_OP_WR_DEF_ERR_DATA_RPT   0x0C5Bu
#define XR_HCI_OP_READ_LOCAL_SUPP_CMDS  0x1002u
#define XR_HCI_OP_LE_WR_SUGG_DEF_DLEN   0x2024u
#define XR_HCI_OP_LE_SET_DEF_PHY        0x2031u
#define XR_HCI_OP_LE_RD_PER_ADV_SZ      0x204Au
#define XR_HCI_OP_LE_SET_HOST_FEATURE   0x2074u
#define XR_HCI_OP_LE_SET_DEF_SUBRATE    0x207Du

/* Darwin 64-bit struct termios size (verified 0x10026fe30 / 0x10027019c = 0x48 = 72 B) */
#define XR_DARWIN_TERMIOS_SIZE          72u
#define XR_DARWIN_TERMIOS_ISPEED_OFF    56u
#define XR_DARWIN_TERMIOS_OSPEED_OFF    64u

/* Mode levels for bt.enable (0..2) */
#define XR_BT_ENABLE_OFF                0u
#define XR_BT_ENABLE_SLICE1_HW          1u
#define XR_BT_ENABLE_SLICE2A_SKYWALK    2u

/* Generic POSIX-compatible errno return codes for freestanding sockopt handlers */
#define XR_BT_SOCK_OK                   0
#define XR_BT_SOCK_EINVAL               22
#define XR_BT_SOCK_ENOENT               2
#define XR_BT_SOCK_ENOPROTOOPT          42

typedef struct XrBtRingSlot {
    uint16_t len;
    uint8_t  data[XR_BT_H4_MAX_FRAME];
} XrBtRingSlot;

typedef struct XrBtFrameRing {
    uint32_t head;  /* next slot to pop */
    uint32_t tail;  /* next slot to push */
    uint32_t count; /* number of occupied slots [0..XR_BT_BRIDGE_RING_SLOTS] */
    uint32_t pushed_total;
    uint32_t popped_total;
    uint32_t dropped_full;
    uint32_t dropped_oversize;
    XrBtRingSlot slots[XR_BT_BRIDGE_RING_SLOTS];
} XrBtFrameRing;

static inline void xr_bt_frame_ring_init(XrBtFrameRing *r)
{
    if (!r) return;
    xr_bt_memzero(r, sizeof(*r));
}

static inline uint32_t xr_bt_frame_ring_count(const XrBtFrameRing *r)
{
    return r ? r->count : 0u;
}

static inline bool xr_bt_frame_ring_push(XrBtFrameRing *r,
                                         const uint8_t *data,
                                         uint16_t len)
{
    if (!r || !data || len == 0u) {
        return false;
    }
    if (len > XR_BT_H4_MAX_FRAME) {
        r->dropped_oversize++;
        return false;
    }
    if (r->count >= XR_BT_BRIDGE_RING_SLOTS) {
        r->dropped_full++;
        return false;
    }
    XrBtRingSlot *slot = &r->slots[r->tail & XR_BT_BRIDGE_RING_MASK];
    slot->len = len;
    xr_bt_memcpy(slot->data, data, len);
    r->tail = (r->tail + 1u) & XR_BT_BRIDGE_RING_MASK;
    r->count++;
    r->pushed_total++;
    return true;
}

/*
 * Pop next frame into `out[0..cap-1]`.
 * If the queued frame is larger than `cap`, leaves it dropped cleanly (so head
 * never deadlocks) and returns 0 while incrementing `dropped_oversize`.
 */
static inline uint16_t xr_bt_frame_ring_pop(XrBtFrameRing *r,
                                            uint8_t *out,
                                            uint32_t cap)
{
    if (!r || !out || cap == 0u || r->count == 0u) {
        return 0u;
    }
    XrBtRingSlot *slot = &r->slots[r->head & XR_BT_BRIDGE_RING_MASK];
    uint16_t len = slot->len;
    r->head = (r->head + 1u) & XR_BT_BRIDGE_RING_MASK;
    r->count--;
    if ((uint32_t)len > cap) {
        r->dropped_oversize++;
        return 0u;
    }
    xr_bt_memcpy(out, slot->data, len);
    r->popped_total++;
    return len;
}

/* ============================================================================
 * 2. Bidirectional H4 HCI Bridge + Slice 2A Broadcom-Compat VSC Filter
 * ============================================================================ */

typedef struct XrBtHciBridge {
    bool     vsc_compat_en;          /* true = Slice 2A Broadcom compat for stock 24A446 bluetoothd */
    bool     override_bd_addr_valid;
    uint8_t  override_bd_addr[6];

    XrBtH4Parser  tx_parser;         /* parses Skywalk TX slots -> discrete H4 frames */
    XrBtH4Parser  rx_parser;         /* parses dwuart3 RX stream -> discrete H4 frames */
    XrBtFrameRing tx_ring;           /* Host -> MT6639 dwuart3 */
    XrBtFrameRing rx_ring;           /* MT6639 dwuart3 / VSC synth -> Skywalk RX */

    /* Telemetry counters */
    uint32_t tx_frames_to_chip;
    uint32_t rx_frames_to_host;
    uint32_t vsc_synthesized;
    uint32_t std_synthesized;
    uint32_t supp_cmds_patched;
    uint32_t local_ver_rewritten;
    uint32_t bd_addr_rewritten;
    uint32_t dyn_dl_events;
    uint8_t  last_dyn_dl_idx;
} XrBtHciBridge;

static inline void xr_bt_bridge_init(XrBtHciBridge *b, bool vsc_compat_en)
{
    if (!b) return;
    xr_bt_memzero(b, sizeof(*b));
    b->vsc_compat_en = vsc_compat_en;
}

static inline void xr_bt_bridge_reset_queues(XrBtHciBridge *b)
{
    if (!b) return;
    xr_bt_h4_parser_init(&b->tx_parser);
    xr_bt_h4_parser_init(&b->rx_parser);
    xr_bt_frame_ring_init(&b->tx_ring);
    xr_bt_frame_ring_init(&b->rx_ring);
}

static inline bool xr_bt_is_vendor_hci_cmd(const uint8_t *frame, uint16_t len, uint16_t *op_out)
{
    if (!frame || len < 4u || frame[0] != XR_H4_PKT_CMD) {
        return false;
    }
    uint16_t op = xr_bt_get_le16(frame + 1u);
    uint8_t ogf = (uint8_t)(op >> 10u);
    if (op_out) *op_out = op;
    return ogf == XR_HCI_OGF_VENDOR;
}

static inline bool xr_bt_is_compat_std_hci_cmd(uint16_t op)
{
    return op == XR_HCI_OP_RD_DEF_ERR_DATA_RPT ||
           op == XR_HCI_OP_WR_DEF_ERR_DATA_RPT ||
           op == XR_HCI_OP_LE_RD_PER_ADV_SZ    ||
           op == XR_HCI_OP_LE_SET_HOST_FEATURE ||
           op == XR_HCI_OP_LE_SET_DEF_SUBRATE  ||
           op == XR_HCI_OP_LE_SET_DEF_PHY      ||
           op == XR_HCI_OP_LE_WR_SUGG_DEF_DLEN;
}

/*
 * Feed raw H4 bytes arriving from a Skywalk TX slot (from bluetoothd).
 * Supports single frame, multi-frame coalesced slots, or split frames across slots.
 * Returns number of RX frames synthesized directly (e.g. 16B VSC Command Complete
 * or optional 24A446 standard HCI fallback CC) so caller knows to kick Skywalk RX
 * immediately even before talking to UART!
 */
static inline uint32_t xr_bt_bridge_tx_feed_bytes(XrBtHciBridge *b,
                                                  const uint8_t *bytes,
                                                  size_t len,
                                                  XrBtH4Frame *scratch_frame)
{
    if (!b || !bytes || len == 0u || !scratch_frame) {
        return 0u;
    }
    uint32_t rx_synth = 0u;
    for (size_t i = 0u; i < len; ++i) {
        if (xr_bt_h4_parser_feed(&b->tx_parser, bytes[i], scratch_frame) == 1) {
            uint16_t op = 0u;
            bool is_cmd = (scratch_frame->len >= 4u && scratch_frame->data[0] == XR_H4_PKT_CMD);
            if (is_cmd) {
                op = xr_bt_get_le16(scratch_frame->data + 1u);
            }
            if (b->vsc_compat_en &&
                xr_bt_is_vendor_hci_cmd(scratch_frame->data, scratch_frame->len, &op)) {
                /* Capture BCM_Write_BD_ADDR (0xFC01) 6-byte address if present */
                if (op == XR_HCI_OP_BCM_WRITE_BD_ADDR && scratch_frame->len >= 10u) {
                    xr_bt_memcpy(b->override_bd_addr, scratch_frame->data + 4u, 6u);
                    b->override_bd_addr_valid = true;
                }
                /*
                 * bt@2.5: Synthesize 16-byte VSC Command Complete (status=0x00,
                 * echoed sub-op byte cmd[4] if present, 8 zero trailing bytes)
                 * satisfying 24A446 bcm_vsc.c ByteStream_NumReadBytesAvail >= 1..8!
                 */
                uint8_t cc[16];
                xr_bt_memzero(cc, sizeof(cc));
                cc[0] = XR_H4_PKT_EVT;
                cc[1] = 0x0Eu;
                cc[2] = 0x0Du; /* 16 - 3 */
                cc[3] = 0x01u;
                cc[4] = (uint8_t)(op & 0xFFu);
                cc[5] = (uint8_t)((op >> 8u) & 0xFFu);
                cc[6] = 0x00u; /* status = Success */
                cc[7] = (scratch_frame->len > 4u) ? scratch_frame->data[4] : 0x00u;
                if (xr_bt_frame_ring_push(&b->rx_ring, cc, (uint16_t)sizeof(cc))) {
                    b->vsc_synthesized++;
                    b->rx_frames_to_host++;
                    rx_synth++;
                }
            } else if (b->vsc_compat_en && is_cmd && xr_bt_is_compat_std_hci_cmd(op)) {
                /* Optional standard HCI init commands (#173): 8 B for 0x0C5A/0x204A, 7 B otherwise */
                uint8_t cc[8];
                xr_bt_memzero(cc, sizeof(cc));
                uint16_t cc_len = (op == XR_HCI_OP_RD_DEF_ERR_DATA_RPT ||
                                   op == XR_HCI_OP_LE_RD_PER_ADV_SZ) ? 8u : 7u;
                cc[0] = XR_H4_PKT_EVT;
                cc[1] = 0x0Eu;
                cc[2] = (uint8_t)(cc_len - 3u);
                cc[3] = 0x01u;
                cc[4] = (uint8_t)(op & 0xFFu);
                cc[5] = (uint8_t)((op >> 8u) & 0xFFu);
                cc[6] = 0x00u; /* status = Success */
                cc[7] = 0x00u; /* erroneous_data_reporting=0 / per_adv_list_size=0 */
                if (xr_bt_frame_ring_push(&b->rx_ring, cc, cc_len)) {
                    b->std_synthesized++;
                    b->rx_frames_to_host++;
                    rx_synth++;
                }
            } else {
                if (xr_bt_frame_ring_push(&b->tx_ring, scratch_frame->data, scratch_frame->len)) {
                    b->tx_frames_to_chip++;
                }
            }
        }
    }
    return rx_synth;
}

/*
 * Feed raw UART bytes received from MT6639 dwuart3.
 * Strips leading 0xFF/0x00 sleeper noise, flags MT6639 dynamic DL events,
 * applies Slice 2A Local_Version / BD_ADDR rewrites, and pushes complete H4
 * frames into rx_ring. Returns number of complete RX frames enqueued for Skywalk.
 */
static inline uint32_t xr_bt_bridge_rx_feed_uart_bytes(XrBtHciBridge *b,
                                                       const uint8_t *bytes,
                                                       size_t len,
                                                       XrBtH4Frame *scratch_frame)
{
    if (!b || !bytes || len == 0u || !scratch_frame) {
        return 0u;
    }
    uint32_t enqueued = 0u;
    for (size_t i = 0u; i < len; ++i) {
        if (xr_bt_h4_parser_feed(&b->rx_parser, bytes[i], scratch_frame) == 1) {
            /* Detect MT6639 dynamic patch download request: 04 0E 04 01 01 FE <idx> */
            if (scratch_frame->pkt_type == XR_H4_PKT_EVT &&
                scratch_frame->len == 7u &&
                scratch_frame->data[1] == 0x0Eu &&
                xr_bt_get_le16(scratch_frame->data + 4u) == XR_HCI_OP_MTK_DYNAMIC_DL_EVT) {
                b->dyn_dl_events++;
                b->last_dyn_dl_idx = scratch_frame->data[6];
                continue; /* swallow MTK internal event so bluetoothd is never confused */
            }

            if (b->vsc_compat_en && scratch_frame->pkt_type == XR_H4_PKT_EVT) {
                if (xr_bt_rewrite_local_version_mfr(scratch_frame->data,
                                                    scratch_frame->len,
                                                    XR_HCI_MFR_BROADCOM)) {
                    b->local_ver_rewritten++;
                } else if (scratch_frame->len >= 26u &&
                           scratch_frame->data[1] == 0x0Eu &&
                           xr_bt_get_le16(scratch_frame->data + 4u) == XR_HCI_OP_READ_LOCAL_SUPP_CMDS &&
                           scratch_frame->data[6] == 0x00u) {
                    /* Set octet[18] bits 2..3 (0x0C) so 24A446 gate passes 0x0C5A/0x0C5B */
                    scratch_frame->data[7u + 18u] |= 0x0Cu;
                    b->supp_cmds_patched++;
                } else if (b->override_bd_addr_valid &&
                           scratch_frame->len >= 13u &&
                           scratch_frame->data[1] == 0x0Eu &&
                           xr_bt_get_le16(scratch_frame->data + 4u) == XR_HCI_OP_READ_BD_ADDR &&
                           scratch_frame->data[6] == 0x00u) {
                    xr_bt_memcpy(scratch_frame->data + 7u, b->override_bd_addr, 6u);
                    b->bd_addr_rewritten++;
                }
            }

            if (xr_bt_frame_ring_push(&b->rx_ring, scratch_frame->data, scratch_frame->len)) {
                b->rx_frames_to_host++;
                enqueued++;
            }
        }
    }
    return enqueued;
}

static inline uint16_t xr_bt_bridge_tx_pop(XrBtHciBridge *b, uint8_t *out, uint32_t cap)
{
    if (!b) return 0u;
    return xr_bt_frame_ring_pop(&b->tx_ring, out, cap);
}

static inline uint16_t xr_bt_bridge_rx_pop(XrBtHciBridge *b, uint8_t *out, uint32_t cap)
{
    if (!b) return 0u;
    return xr_bt_frame_ring_pop(&b->rx_ring, out, cap);
}

/* ============================================================================
 * 3. Darwin 24A446 com.apple.uart.sk.bluetooth Sockopt / Termios State Machine
 * ============================================================================ */

typedef struct XrBtUartSkState {
    uint8_t  nexus_uuid[16];
    bool     nexus_uuid_valid;
    XrBtUartSkRingCfg ring_cfg;
    bool     ring_cfg_set;
    uint8_t  termios_raw[XR_DARWIN_TERMIOS_SIZE];
    uint32_t requested_speed;
    uint32_t setopt_ring_calls;
    uint32_t getopt_uuid_calls;
    uint32_t tiocgeta_calls;
    uint32_t tiocseta_calls;
    uint32_t iossiospeed_calls;
    uint32_t unknown_opt_calls;
} XrBtUartSkState;

static inline void xr_bt_put_le64(uint8_t *p, uint64_t v)
{
    xr_bt_put_le32(p + 0u, (uint32_t)(v & 0xFFFFFFFFu));
    xr_bt_put_le32(p + 4u, (uint32_t)(v >> 32u));
}

static inline void xr_bt_uart_sk_state_init(XrBtUartSkState *st, uint32_t initial_baud)
{
    if (!st) return;
    xr_bt_memzero(st, sizeof(*st));
    st->ring_cfg.slot_size = 1024u;
    st->ring_cfg.rx_slots  = 63u;
    st->ring_cfg.tx_slots  = 63u;
    st->requested_speed    = (initial_baud != 0u) ? initial_baud : XR_BT_BAUD_4M;
    /* Initialize 72-byte Darwin raw 8N1 termios (c_cflag CS8|CREAD|CLOCAL|CRTSCTS, ispeed/ospeed) */
    xr_bt_put_le64(st->termios_raw + 16u, 0x00038B00ULL); /* CS8|CREAD|CLOCAL|CCTS_OFLOW|CRTS_IFLOW */
    xr_bt_put_le64(st->termios_raw + XR_DARWIN_TERMIOS_ISPEED_OFF, (uint64_t)st->requested_speed);
    xr_bt_put_le64(st->termios_raw + XR_DARWIN_TERMIOS_OSPEED_OFF, (uint64_t)st->requested_speed);
}

static inline void xr_bt_uart_sk_set_uuid(XrBtUartSkState *st, const uint8_t uuid[16])
{
    if (!st || !uuid) return;
    bool nonzero = false;
    for (size_t i = 0u; i < 16u; ++i) {
        st->nexus_uuid[i] = uuid[i];
        if (uuid[i] != 0u) nonzero = true;
    }
    st->nexus_uuid_valid = nonzero;
}

static inline int xr_bt_uart_sk_handle_setopt(XrBtUartSkState *st,
                                              uint32_t opt,
                                              const void *data,
                                              size_t len)
{
    if (!st) return XR_BT_SOCK_EINVAL;

    if (opt == XR_DARWIN_UARTSK_OPT_SET_RING || (opt & 0xFFFFu) == 0x5414u) {
        XrBtUartSkRingCfg cfg;
        if (!data || !xr_bt_parse_uart_sk_ring_opt(XR_DARWIN_UARTSK_OPT_SET_RING,
                                                   (const uint8_t *)data, len, &cfg)) {
            return XR_BT_SOCK_EINVAL;
        }
        st->ring_cfg = cfg;
        st->ring_cfg_set = true;
        st->setopt_ring_calls++;
        return XR_BT_SOCK_OK;
    }

    if (opt == XR_DARWIN_UARTSK_OPT_TIOCSETA ||
        opt == XR_DARWIN_UARTSK_OPT_TIOCSETAW ||
        opt == XR_DARWIN_UARTSK_OPT_TIOCSETAF) {
        if (!data || len != XR_DARWIN_TERMIOS_SIZE) {
            return XR_BT_SOCK_EINVAL;
        }
        xr_bt_memcpy(st->termios_raw, data, XR_DARWIN_TERMIOS_SIZE);
        uint32_t ospeed = xr_bt_get_le32(st->termios_raw + XR_DARWIN_TERMIOS_OSPEED_OFF);
        if (ospeed != 0u) {
            st->requested_speed = ospeed;
        }
        st->tiocseta_calls++;
        return XR_BT_SOCK_OK;
    }

    if (opt == XR_DARWIN_UARTSK_OPT_IOSSIOSPD) {
        if (!data || len != 4u) {
            return XR_BT_SOCK_EINVAL;
        }
        uint32_t spd = xr_bt_get_le32((const uint8_t *)data);
        if (spd == 0u) {
            return XR_BT_SOCK_EINVAL;
        }
        st->requested_speed = spd;
        xr_bt_put_le64(st->termios_raw + XR_DARWIN_TERMIOS_ISPEED_OFF, (uint64_t)spd);
        xr_bt_put_le64(st->termios_raw + XR_DARWIN_TERMIOS_OSPEED_OFF, (uint64_t)spd);
        st->iossiospeed_calls++;
        return XR_BT_SOCK_OK;
    }

    /* Accept benign line-control termios ioctls (TIOCEXCL/TIOCMSET/etc.) without failing bluetoothd */
    st->unknown_opt_calls++;
    return XR_BT_SOCK_OK;
}

static inline int xr_bt_uart_sk_handle_getopt(XrBtUartSkState *st,
                                              uint32_t opt,
                                              void *data,
                                              size_t *len_io)
{
    if (!st || !len_io) return XR_BT_SOCK_EINVAL;

    if (opt == XR_DARWIN_UARTSK_OPT_GET_UUID || (opt & 0xFFFFu) == 0x5412u) {
        if (!st->nexus_uuid_valid) {
            return XR_BT_SOCK_ENOENT;
        }
        if (!data) {
            *len_io = 16u;
            return XR_BT_SOCK_OK;
        }
        if (*len_io < 16u) {
            return XR_BT_SOCK_EINVAL;
        }
        xr_bt_memcpy(data, st->nexus_uuid, 16u);
        *len_io = 16u;
        st->getopt_uuid_calls++;
        return XR_BT_SOCK_OK;
    }

    if (opt == XR_DARWIN_UARTSK_OPT_TIOCGETA) {
        if (!data) {
            *len_io = XR_DARWIN_TERMIOS_SIZE;
            return XR_BT_SOCK_OK;
        }
        if (*len_io < XR_DARWIN_TERMIOS_SIZE) {
            return XR_BT_SOCK_EINVAL;
        }
        xr_bt_memcpy(data, st->termios_raw, XR_DARWIN_TERMIOS_SIZE);
        *len_io = XR_DARWIN_TERMIOS_SIZE;
        st->tiocgeta_calls++;
        return XR_BT_SOCK_OK;
    }

    st->unknown_opt_calls++;
    return XR_BT_SOCK_ENOPROTOOPT;
}

/* ============================================================================
 * 3b. bt@2.7 Boot-Default Policy & BLE RX / Wi-Fi 7 Coex Pump Pacing Helpers
 * ============================================================================ */

static inline uint32_t xr_bt_resolve_boot_enable(bool is_qemu,
                                                 bool has_disable,
                                                 uint32_t disable_val,
                                                 bool has_boot_enable,
                                                 uint32_t boot_enable_val)
{
    if (is_qemu) {
        return 0u;
    }
    if (has_disable && disable_val != 0u) {
        return 0u;
    }
    if (has_boot_enable) {
        return (boot_enable_val > 2u) ? 2u : boot_enable_val;
    }
    return 2u; /* wave3.0 daily-driver silicon default: Slice 2A Skywalk + auto-attach */
}

static inline uint32_t xr_bt_pump_calc_sleep_ms(bool tx_did_work,
                                                bool rx_did_work,
                                                uint32_t idle_ticks)
{
    if (tx_did_work) {
        return 1u;
    }
    if (rx_did_work) {
        return 2u;
    }
    return (idle_ticks < 20u) ? 2u : 10u;
}

/* ============================================================================
 * 3c. bt@2.7a IODeviceTree Property-Type Hygiene Guard (IOMobileFramebuffer+0x6128)
 *
 * Binary-verified in 24A446 IOMobileFramebuffer:__iomfb_populate_all_display_infos_block_invoke:
 *   Walks all children of IODeviceTree:/arm-io and calls CFDataGetLength + CFDataGetBytes
 *   WITHOUT CFGetTypeID check on "device_type" (+0x60e0..+0x6128) and "compatible" (+0x6204..+0x6258).
 *   Setting "device_type" as OSString (__NSCFString) crashes backboardd, MobileGestaltHelper,
 *   and PerfPowerServices with -[__NSCFString getBytes:range:] SIGABRT.
 *   All IODeviceTree C-string properties ("device_type", "name", "compatible", "transport")
 *   MUST be encoded as NUL-terminated OSData (matching Apple ADT & ViolinGopProbe.cpp).
 * ============================================================================ */

#define XR_BT_DT_PROP_OSDATA     1u
#define XR_BT_DT_PROP_OSSTRING   2u
#define XR_BT_DT_PROP_OSBOOLEAN  3u

static inline bool xr_bt_cstr_eq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0');
}

static inline bool xr_bt_dt_cstr_data_is_valid(const uint8_t *bytes, size_t len, const char *expected)
{
    if (!bytes || !expected || len < 2u) {
        return false;
    }
    size_t elen = 0u;
    while (expected[elen] != '\0') {
        elen++;
    }
    if (len != elen + 1u) {
        return false;
    }
    for (size_t i = 0u; i < elen; ++i) {
        if (bytes[i] != (uint8_t)expected[i]) {
            return false;
        }
    }
    return (bytes[elen] == 0u); /* NUL-terminated OSData required by IODeviceTree / CFDataGetBytes */
}

static inline bool xr_bt_dt_prop_type_is_iomfb_safe(const char *key, uint32_t prop_type)
{
    if (!key) return false;
    if (xr_bt_cstr_eq(key, "device_type") ||
        xr_bt_cstr_eq(key, "compatible") ||
        xr_bt_cstr_eq(key, "name") ||
        xr_bt_cstr_eq(key, "transport") ||
        xr_bt_cstr_eq(key, "local-mac-address") ||
        xr_bt_cstr_eq(key, "bluetooth-mac") ||
        xr_bt_cstr_eq(key, "transport-encoding") ||
        xr_bt_cstr_eq(key, "transport-speed")) {
        return (prop_type == XR_BT_DT_PROP_OSDATA);
    }
    if (xr_bt_cstr_eq(key, "BSD Name")) {
        return (prop_type == XR_BT_DT_PROP_OSSTRING);
    }
    if (xr_bt_cstr_eq(key, "IOBuiltin")) {
        return (prop_type == XR_BT_DT_PROP_OSBOOLEAN);
    }
    return true;
}

/* ============================================================================
 * 4. Built-In Freestanding Slice 2A Selftest Suite (17 Checks -> 49/49 Total)
 * ============================================================================ */

#define XR_BT_V21_BRIDGE_SELFTEST_TOTAL 17u
#define XR_BT_V21_SELFTEST_TOTAL        (XR_BT_V2_SELFTEST_TOTAL + XR_BT_V21_BRIDGE_SELFTEST_TOTAL) /* 49 */

static inline int xr_bt_v21_run_bridge_selftest(uint32_t *passed_out,
                                                XrBtHciBridge *br_buf,
                                                XrBtH4Frame *fr_buf)
{
    uint32_t pass = 0u;
    if (!br_buf || !fr_buf) {
        if (passed_out) *passed_out = 0u;
        return XR_BT_ERR_ARG;
    }

    /* 19. Frame ring wrap-around across 80 push/pop cycles (> 2x capacity) */
    {
        xr_bt_bridge_init(br_buf, true);
        bool wrap_ok = true;
        uint8_t msg[8], out[16];
        for (uint32_t i = 0u; i < 80u; ++i) {
            msg[0] = XR_H4_PKT_EVT; msg[1] = 0x0Eu; msg[2] = 0x04u;
            msg[3] = (uint8_t)i; msg[4] = 0x03u; msg[5] = 0x0Cu; msg[6] = 0x00u;
            if (!xr_bt_frame_ring_push(&br_buf->rx_ring, msg, 7u)) { wrap_ok = false; break; }
            uint16_t got = xr_bt_frame_ring_pop(&br_buf->rx_ring, out, sizeof(out));
            if (got != 7u || out[3] != (uint8_t)i) { wrap_ok = false; break; }
        }
        if (wrap_ok && br_buf->rx_ring.count == 0u &&
            br_buf->rx_ring.pushed_total == 80u && br_buf->rx_ring.popped_total == 80u) {
            pass++;
        }
    }

    /* 20. Frame ring full backpressure drops cleanly without corrupting queued slots */
    {
        xr_bt_bridge_init(br_buf, true);
        uint8_t msg[4] = { 0x01u, 0x03u, 0x0Cu, 0x00u };
        uint32_t pushed = 0u;
        for (uint32_t i = 0u; i < XR_BT_BRIDGE_RING_SLOTS + 5u; ++i) {
            if (xr_bt_frame_ring_push(&br_buf->tx_ring, msg, 4u)) pushed++;
        }
        if (pushed == XR_BT_BRIDGE_RING_SLOTS &&
            br_buf->tx_ring.count == XR_BT_BRIDGE_RING_SLOTS &&
            br_buf->tx_ring.dropped_full == 5u) {
            pass++;
        }
    }

    /* 21. TX multi-frame slot coalescing: CMD + ACL + SCO packed in single Skywalk TX slot */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kCoalesced[] = {
            /* HCI_Reset (4 B) */
            0x01u, 0x03u, 0x0Cu, 0x00u,
            /* ACL handle=0x0001, len=3 (8 B) */
            0x02u, 0x01u, 0x00u, 0x03u, 0x00u, 0xAAu, 0xBBu, 0xCCu,
            /* SCO handle=0x0002, len=2 (6 B) */
            0x03u, 0x02u, 0x00u, 0x02u, 0x11u, 0x22u
        };
        uint32_t synth = xr_bt_bridge_tx_feed_bytes(br_buf, kCoalesced, sizeof(kCoalesced), fr_buf);
        uint8_t o1[16], o2[16], o3[16];
        uint16_t l1 = xr_bt_bridge_tx_pop(br_buf, o1, sizeof(o1));
        uint16_t l2 = xr_bt_bridge_tx_pop(br_buf, o2, sizeof(o2));
        uint16_t l3 = xr_bt_bridge_tx_pop(br_buf, o3, sizeof(o3));
        if (synth == 0u && l1 == 4u && o1[0] == 0x01u &&
            l2 == 8u && o2[0] == 0x02u && o2[7] == 0xCCu &&
            l3 == 6u && o3[0] == 0x03u && o3[5] == 0x22u) {
            pass++;
        }
    }

    /* 22. TX split across 2 Skywalk slots reassembles cleanly */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kPart1[3] = { 0x02u, 0x42u, 0x00u };
        static const uint8_t kPart2[5] = { 0x03u, 0x00u, 0xDEu, 0xADu, 0xBEu };
        (void)xr_bt_bridge_tx_feed_bytes(br_buf, kPart1, sizeof(kPart1), fr_buf);
        bool none_yet = (xr_bt_frame_ring_count(&br_buf->tx_ring) == 0u);
        (void)xr_bt_bridge_tx_feed_bytes(br_buf, kPart2, sizeof(kPart2), fr_buf);
        uint8_t out[16];
        uint16_t got = xr_bt_bridge_tx_pop(br_buf, out, sizeof(out));
        if (none_yet && got == 8u && out[5] == 0xDEu && out[7] == 0xBEu) {
            pass++;
        }
    }

    /* 23. bt@2.5 Broadcom VSC intercept (0xFC18) synthesizes 16 B Command Complete with echoed sub-op */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kBcmVsc[6] = { 0x01u, 0x18u, 0xFCu, 0x02u, 0x01u, 0x02u };
        uint32_t synth = xr_bt_bridge_tx_feed_bytes(br_buf, kBcmVsc, sizeof(kBcmVsc), fr_buf);
        uint8_t rx[24];
        uint16_t got = xr_bt_bridge_rx_pop(br_buf, rx, sizeof(rx));
        bool tail_zero = true;
        for (uint32_t z = 8u; z < 16u; ++z) {
            if (rx[z] != 0u) tail_zero = false;
        }
        if (synth == 1u && xr_bt_frame_ring_count(&br_buf->tx_ring) == 0u &&
            got == 16u && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[2] == 0x0Du &&
            rx[4] == 0x18u && rx[5] == 0xFCu && rx[6] == 0x00u && rx[7] == 0x01u &&
            tail_zero && br_buf->vsc_synthesized == 1u) {
            pass++;
        }
    }

    /* 24. Broadcom 0xFC01 Write_BD_ADDR captures BD_ADDR and rewrites subsequent 0x1009 RX reply */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kWrBd[10] = {
            0x01u, 0x01u, 0xFCu, 0x06u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0x02u
        };
        uint32_t synth = xr_bt_bridge_tx_feed_bytes(br_buf, kWrBd, sizeof(kWrBd), fr_buf);
        uint8_t dummy[16];
        (void)xr_bt_bridge_rx_pop(br_buf, dummy, sizeof(dummy)); /* pop CC for 0xFC01 */
        static const uint8_t kChipBdEvt[13] = {
            0x04u, 0x0Eu, 0x0Au, 0x01u, 0x09u, 0x10u, 0x00u,
            0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u
        };
        uint32_t enq = xr_bt_bridge_rx_feed_uart_bytes(br_buf, kChipBdEvt, sizeof(kChipBdEvt), fr_buf);
        uint8_t rx[16];
        uint16_t got = xr_bt_bridge_rx_pop(br_buf, rx, sizeof(rx));
        if (synth == 1u && enq == 1u && got == 13u &&
            rx[7] == 0xAAu && rx[12] == 0x02u && br_buf->bd_addr_rewritten == 1u) {
            pass++;
        }
    }

    /* 25. UART RX rewrites 0x1001 Read_Local_Version manufacturer 0x0046 -> 0x000F (byte-by-byte + noise) */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kVerStream[18] = {
            0xFFu, 0x00u, 0xFFu, /* MT6639 sleeper bytes */
            0x04u, 0x0Eu, 0x0Cu, 0x01u, 0x01u, 0x10u, 0x00u,
            0x0Cu, 0x39u, 0x66u, 0x0Cu, 0x46u, 0x00u, 0x01u, 0x00u
        };
        uint32_t total_enq = 0u;
        for (size_t i = 0u; i < sizeof(kVerStream); ++i) {
            total_enq += xr_bt_bridge_rx_feed_uart_bytes(br_buf, &kVerStream[i], 1u, fr_buf);
        }
        uint8_t rx[32];
        uint16_t got = xr_bt_bridge_rx_pop(br_buf, rx, sizeof(rx));
        if (total_enq == 1u && got == 15u &&
            xr_bt_get_le16(rx + 11u) == XR_HCI_MFR_BROADCOM &&
            br_buf->local_ver_rewritten == 1u && br_buf->rx_parser.noise_bytes_stripped == 3u) {
            pass++;
        }
    }

    /* 26. MT6639 dynamic DL event (04 0E 04 01 01 FE 80) swallowed cleanly without reaching bluetoothd */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kDynDl[7] = { 0x04u, 0x0Eu, 0x04u, 0x01u, 0x01u, 0xFEu, 0x80u };
        uint32_t enq = xr_bt_bridge_rx_feed_uart_bytes(br_buf, kDynDl, sizeof(kDynDl), fr_buf);
        if (enq == 0u && xr_bt_frame_ring_count(&br_buf->rx_ring) == 0u &&
            br_buf->dyn_dl_events == 1u && br_buf->last_dyn_dl_idx == 0x80u) {
            pass++;
        }
    }

    /* 27. Oversized/malformed UART RX frame rejected cleanly, followed by valid HCI event recovery */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint8_t kCorruptThenGood[] = {
            0x99u,                                     /* invalid H4 packet type */
            0x02u, 0x01u, 0x00u, 0xFFu, 0x7Fu,         /* oversized ACL (32767 > 2060) */
            0x04u, 0x0Eu, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u /* valid HCI_Reset CC */
        };
        uint32_t enq = xr_bt_bridge_rx_feed_uart_bytes(br_buf, kCorruptThenGood,
                                                       sizeof(kCorruptThenGood), fr_buf);
        uint8_t rx[16];
        uint16_t got = xr_bt_bridge_rx_pop(br_buf, rx, sizeof(rx));
        if (enq == 1u && got == 7u && rx[4] == 0x03u && rx[5] == 0x0Cu &&
            br_buf->rx_parser.malformed_resets == 2u) {
            pass++;
        }
    }

    /* 28. Raw passthrough mode (vsc_compat_en=false) forwards 0xFCxx & preserves MTK 0x0046 */
    {
        xr_bt_bridge_init(br_buf, false);
        static const uint8_t kVsc[5] = { 0x01u, 0x6Fu, 0xFCu, 0x01u, 0x00u };
        uint32_t synth = xr_bt_bridge_tx_feed_bytes(br_buf, kVsc, sizeof(kVsc), fr_buf);
        static const uint8_t kVer[15] = {
            0x04u, 0x0Eu, 0x0Cu, 0x01u, 0x01u, 0x10u, 0x00u,
            0x0Cu, 0x39u, 0x66u, 0x0Cu, 0x46u, 0x00u, 0x01u, 0x00u
        };
        (void)xr_bt_bridge_rx_feed_uart_bytes(br_buf, kVer, sizeof(kVer), fr_buf);
        uint8_t tx_out[16], rx_out[16];
        uint16_t tl = xr_bt_bridge_tx_pop(br_buf, tx_out, sizeof(tx_out));
        uint16_t rl = xr_bt_bridge_rx_pop(br_buf, rx_out, sizeof(rx_out));
        if (synth == 0u && tl == 5u && rl == 15u &&
            xr_bt_get_le16(rx_out + 11u) == XR_HCI_MFR_MEDIATEK) {
            pass++;
        }
    }

    /* 29. Darwin 24A446 UART.SK setsockopt(0x800C5414) + getsockopt(0x40105412 UUID) contract */
    {
        XrBtUartSkState sk;
        xr_bt_uart_sk_state_init(&sk, XR_BT_BAUD_4M);
        uint8_t uuid_out[16];
        size_t ulen = sizeof(uuid_out);
        /* Before nexus UUID set -> ENOENT */
        int r_no_uuid = xr_bt_uart_sk_handle_getopt(&sk, XR_DARWIN_UARTSK_OPT_GET_UUID, uuid_out, &ulen);
        static const uint8_t kUuid[16] = {
            0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x65u, 0x76u, 0x87u,
            0x98u, 0xA9u, 0xBAu, 0xCBu, 0xDCu, 0xEDu, 0xFEu, 0x0Fu
        };
        xr_bt_uart_sk_set_uuid(&sk, kUuid);
        uint8_t ring12[12];
        xr_bt_put_le32(ring12 + 0u, 1024u);
        xr_bt_put_le32(ring12 + 4u, 63u);
        xr_bt_put_le32(ring12 + 8u, 63u);
        int r_ring = xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_SET_RING, ring12, 12u);
        ulen = sizeof(uuid_out);
        int r_uuid = xr_bt_uart_sk_handle_getopt(&sk, XR_DARWIN_UARTSK_OPT_GET_UUID, uuid_out, &ulen);
        if (r_no_uuid == XR_BT_SOCK_ENOENT && r_ring == XR_BT_SOCK_OK &&
            r_uuid == XR_BT_SOCK_OK && ulen == 16u && xr_bt_memeq(uuid_out, kUuid, 16u) &&
            sk.ring_cfg.slot_size == 1024u && sk.ring_cfg.rx_slots == 63u &&
            sk.setopt_ring_calls == 1u && sk.getopt_uuid_calls == 1u) {
            pass++;
        }
    }

    /* 30. Darwin 24A446 TIOCGETA / TIOCSETA (72 B) + IOSSIOSPEED (4 B) round-trip */
    {
        XrBtUartSkState sk;
        xr_bt_uart_sk_state_init(&sk, XR_BT_BAUD_4M);
        uint8_t tio[XR_DARWIN_TERMIOS_SIZE];
        size_t tlen = sizeof(tio);
        int r_get = xr_bt_uart_sk_handle_getopt(&sk, XR_DARWIN_UARTSK_OPT_TIOCGETA, tio, &tlen);
        xr_bt_put_le64(tio + XR_DARWIN_TERMIOS_OSPEED_OFF, (uint64_t)XR_BT_BAUD_12M);
        int r_set = xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_TIOCSETA, tio, sizeof(tio));
        uint8_t spd4[4];
        xr_bt_put_le32(spd4, 3200000u);
        int r_spd = xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_IOSSIOSPD, spd4, 4u);
        int r_bad = xr_bt_uart_sk_handle_setopt(&sk, XR_DARWIN_UARTSK_OPT_TIOCSETA, tio, 16u);
        if (r_get == XR_BT_SOCK_OK && tlen == 72u && r_set == XR_BT_SOCK_OK &&
            r_spd == XR_BT_SOCK_OK && r_bad == XR_BT_SOCK_EINVAL &&
            sk.requested_speed == 3200000u && sk.tiocgeta_calls == 1u &&
            sk.tiocseta_calls == 1u && sk.iossiospeed_calls == 1u) {
            pass++;
        }
    }

    /* 31. bt@2.5 Standard optional HCI fallback (0x0C5A/0x204A -> 8 B, 0x0C5B/0x2074/0x207D/0x2031/0x2024 -> 7 B) */
    {
        xr_bt_bridge_init(br_buf, true);
        static const uint16_t kOps[7] = {
            XR_HCI_OP_RD_DEF_ERR_DATA_RPT,
            XR_HCI_OP_LE_RD_PER_ADV_SZ,
            XR_HCI_OP_WR_DEF_ERR_DATA_RPT,
            XR_HCI_OP_LE_SET_HOST_FEATURE,
            XR_HCI_OP_LE_SET_DEF_SUBRATE,
            XR_HCI_OP_LE_SET_DEF_PHY,
            XR_HCI_OP_LE_WR_SUGG_DEF_DLEN
        };
        bool all_ok = true;
        for (uint32_t i = 0u; i < 7u; ++i) {
            uint8_t cmd[4] = {
                XR_H4_PKT_CMD,
                (uint8_t)(kOps[i] & 0xFFu),
                (uint8_t)((kOps[i] >> 8u) & 0xFFu),
                0x00u
            };
            uint32_t s = xr_bt_bridge_tx_feed_bytes(br_buf, cmd, sizeof(cmd), fr_buf);
            uint8_t rx[16];
            uint16_t rl = xr_bt_bridge_rx_pop(br_buf, rx, sizeof(rx));
            uint16_t exp_len = (i < 2u) ? 8u : 7u;
            if (s != 1u || rl != exp_len || rx[0] != 0x04u || rx[1] != 0x0Eu ||
                rx[2] != (uint8_t)(exp_len - 3u) || rx[6] != 0x00u ||
                xr_bt_get_le16(rx + 4u) != kOps[i] ||
                (exp_len == 8u && rx[7] != 0x00u)) {
                all_ok = false;
            }
        }
        if (all_ok && xr_bt_frame_ring_count(&br_buf->tx_ring) == 0u &&
            br_buf->std_synthesized == 7u && br_buf->vsc_synthesized == 0u) {
            pass++;
        }
    }

    /* 32. bt@2.5 0x1002 Read_Local_Supported_Commands RX patches octet[18] |= 0x0C (untouched in passthrough) */
    {
        xr_bt_bridge_init(br_buf, true);
        uint8_t supp[71];
        xr_bt_memzero(supp, sizeof(supp));
        supp[0] = XR_H4_PKT_EVT;
        supp[1] = 0x0Eu;
        supp[2] = 68u;
        supp[3] = 0x01u;
        supp[4] = 0x02u;
        supp[5] = 0x10u;
        supp[6] = 0x00u;
        supp[7u + 18u] = 0x01u;
        uint32_t e1 = xr_bt_bridge_rx_feed_uart_bytes(br_buf, supp, sizeof(supp), fr_buf);
        uint8_t rx1[80];
        uint16_t l1 = xr_bt_bridge_rx_pop(br_buf, rx1, sizeof(rx1));
        bool patched_ok = (e1 == 1u && l1 == 71u && rx1[7u + 18u] == 0x0Du &&
                           br_buf->supp_cmds_patched == 1u);

        xr_bt_bridge_init(br_buf, false);
        supp[7u + 18u] = 0x01u;
        uint32_t e2 = xr_bt_bridge_rx_feed_uart_bytes(br_buf, supp, sizeof(supp), fr_buf);
        uint8_t rx2[80];
        uint16_t l2 = xr_bt_bridge_rx_pop(br_buf, rx2, sizeof(rx2));
        bool raw_ok = (e2 == 1u && l2 == 71u && rx2[7u + 18u] == 0x01u &&
                       br_buf->supp_cmds_patched == 0u);
        if (patched_ok && raw_ok) {
            pass++;
        }
    }

    /* 33. bt@2.7 Boot-default resolver (silicon=2, QEMU=0, bt-disable=1->0) + Wi-Fi 7 cold-boot barrier */
    {
        bool boot_ok =
            (xr_bt_resolve_boot_enable(false, false, 0u, false, 0u) == 2u) &&
            (xr_bt_resolve_boot_enable(true,  false, 0u, false, 0u) == 0u) &&
            (xr_bt_resolve_boot_enable(true,  false, 0u, true,  2u) == 0u) &&
            (xr_bt_resolve_boot_enable(false, true,  1u, false, 0u) == 0u) &&
            (xr_bt_resolve_boot_enable(false, true,  1u, true,  2u) == 0u) &&
            (xr_bt_resolve_boot_enable(false, true,  0u, false, 0u) == 2u) &&
            (xr_bt_resolve_boot_enable(false, false, 0u, true,  0u) == 0u) &&
            (xr_bt_resolve_boot_enable(false, false, 0u, true,  1u) == 1u) &&
            (xr_bt_resolve_boot_enable(false, false, 0u, true,  9u) == 2u);

        bool barrier_ok =
            !xr_connv3_wifi_boot_ready(true,  0u, 0u, 0u, 0u) &&
            !xr_connv3_wifi_boot_ready(true,  4u, 0u, 0u, 0u) &&
            !xr_connv3_wifi_boot_ready(true,  7u, 0u, 0u, 0u) &&
            !xr_connv3_wifi_boot_ready(true,  7u, XR_CONNV3_MT6639_VID_DID, 0u, 1000u) &&
            !xr_connv3_wifi_boot_ready(true,  7u, XR_CONNV3_MT6639_VID_DID, XR_CONNV3_WIFI_FW_READY_BIT, 4999u) &&
             xr_connv3_wifi_boot_ready(true,  7u, XR_CONNV3_MT6639_VID_DID, XR_CONNV3_WIFI_STA_READY_BIT, 0u) &&
             xr_connv3_wifi_boot_ready(true,  7u, XR_CONNV3_MT6639_VID_DID, 0u, XR_CONNV3_WIFI_FALLBACK_MS) &&
            !xr_connv3_wifi_boot_ready(true,  XR_CONNV3_PCIE_STAGE_QEMU, XR_CONNV3_MT6639_VID_DID, XR_CONNV3_WIFI_STA_READY_BIT, 9999u) &&
             xr_connv3_wifi_boot_ready(false, 0u, 0u, 0u, 0u);

        if (boot_ok && barrier_ok) {
            pass++;
        }
    }

    /* 34. bt@2.7 BLE RX / Wi-Fi 7 coex pump sleep pacing (TX=1ms, RX=2ms, short-idle=2ms, deep-idle=10ms) */
    {
        if (xr_bt_pump_calc_sleep_ms(true,  false, 0u)  == 1u &&
            xr_bt_pump_calc_sleep_ms(true,  true,  50u) == 1u &&
            xr_bt_pump_calc_sleep_ms(false, true,  0u)  == 2u &&
            xr_bt_pump_calc_sleep_ms(false, true,  50u) == 2u &&
            xr_bt_pump_calc_sleep_ms(false, false, 0u)  == 2u &&
            xr_bt_pump_calc_sleep_ms(false, false, 19u) == 2u &&
            xr_bt_pump_calc_sleep_ms(false, false, 20u) == 10u &&
            xr_bt_pump_calc_sleep_ms(false, false, 99u) == 10u) {
            pass++;
        }
    }

    /* 35. bt@2.7a IODeviceTree OSData hygiene guard (prevents IOMobileFramebuffer+0x6128 SIGABRT) */
    {
        static const uint8_t kBtDt[10]   = { 'b','l','u','e','t','o','o','t','h', 0u };
        static const uint8_t kBtNoNul[9] = { 'b','l','u','e','t','o','o','t','h' };
        static const uint8_t kUartDt[5]  = { 'u','a','r','t', 0u };
        bool dt_ok =
            xr_bt_dt_cstr_data_is_valid(kBtDt, sizeof(kBtDt), "bluetooth") &&
            !xr_bt_dt_cstr_data_is_valid(kBtNoNul, sizeof(kBtNoNul), "bluetooth") &&
            xr_bt_dt_cstr_data_is_valid(kUartDt, sizeof(kUartDt), "uart") &&
            xr_bt_dt_prop_type_is_iomfb_safe("device_type", XR_BT_DT_PROP_OSDATA) &&
            !xr_bt_dt_prop_type_is_iomfb_safe("device_type", XR_BT_DT_PROP_OSSTRING) &&
            xr_bt_dt_prop_type_is_iomfb_safe("compatible", XR_BT_DT_PROP_OSDATA) &&
            !xr_bt_dt_prop_type_is_iomfb_safe("compatible", XR_BT_DT_PROP_OSSTRING) &&
            xr_bt_dt_prop_type_is_iomfb_safe("name", XR_BT_DT_PROP_OSDATA) &&
            !xr_bt_dt_prop_type_is_iomfb_safe("name", XR_BT_DT_PROP_OSSTRING) &&
            xr_bt_dt_prop_type_is_iomfb_safe("transport", XR_BT_DT_PROP_OSDATA) &&
            xr_bt_dt_prop_type_is_iomfb_safe("local-mac-address", XR_BT_DT_PROP_OSDATA) &&
            xr_bt_dt_prop_type_is_iomfb_safe("transport-encoding", XR_BT_DT_PROP_OSDATA) &&
            xr_bt_dt_prop_type_is_iomfb_safe("transport-speed", XR_BT_DT_PROP_OSDATA) &&
            xr_bt_dt_prop_type_is_iomfb_safe("BSD Name", XR_BT_DT_PROP_OSSTRING) &&
            xr_bt_dt_prop_type_is_iomfb_safe("IOBuiltin", XR_BT_DT_PROP_OSBOOLEAN);
        if (dt_ok) {
            pass++;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == XR_BT_V21_BRIDGE_SELFTEST_TOTAL) ? XR_BT_OK : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BT_HCI_BRIDGE_CORE_V21_H */
