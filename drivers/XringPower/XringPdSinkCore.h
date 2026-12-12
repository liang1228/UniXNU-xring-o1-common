/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringPdSinkCore.h — Pure C11 Freestanding USB-PD 3.0 Sink State Machine for SC660X TCPC
 *
 * Hardware quirks verified verbatim from MiCode violin-v-oss tcpc_sc660x.c & std_tcpci_v10.h:
 *   1. TX_BYTE_CNT (0x51) MUST add +4 for CRC:
 *        packet.cnt = data_cnt + 2 + 4;
 *        writeBlock(0x62, 0x51, &packet, packet.cnt - 3); // 1 + 2 + data_cnt bytes
 *        writeReg8(0x62, 0x50, (retry << 4) | type);      // 0x20 = SOP, retry=2
 *   2. RX_BYTE_CNT (0x30):
 *        readBlock(0x62, 0x30, hdr4, 4); // [0]=cnt, [1]=frame_type, [2..3]=msg_hdr LE16
 *        if (cnt > 3) readBlock(0x62, 0x34, payload, cnt - 3);
 *   3. PC USB-C Coexistence Redline:
 *        NEVER SW-reset SC660X, NEVER enable DRP toggle, NEVER send Hard Reset on TX_FAILED.
 *        When booted already-attached on VBUS without unsolicited Source_Capabilities, sends
 *        at most ONE polite Get_Source_Cap (SOP) after 600 ms; if TX_FAILED (PC host without PD),
 *        cleanly settles in XRING_PD_ST_NON_PD_PASSIVE at 5V without disturbing DWC3/COM4.
 */
#ifndef XRING_PD_SINK_CORE_H
#define XRING_PD_SINK_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* TCPCI ALERT (0x10) bit definitions */
#define XRING_TCPCI_ALERT_CC_STATUS        (1u << 0)
#define XRING_TCPCI_ALERT_POWER_STATUS     (1u << 1)
#define XRING_TCPCI_ALERT_RX_STATUS        (1u << 2)
#define XRING_TCPCI_ALERT_RX_HARD_RST      (1u << 3)
#define XRING_TCPCI_ALERT_TX_FAILED        (1u << 4)
#define XRING_TCPCI_ALERT_TX_DISCARDED     (1u << 5)
#define XRING_TCPCI_ALERT_TX_SUCCESS       (1u << 6)
#define XRING_TCPCI_ALERT_FAULT            (1u << 9)
#define XRING_TCPCI_ALERT_RX_OVERFLOW      (1u << 10)
#define XRING_TCPCI_ALERT_VBUS_DISCONNECT  (1u << 11)

/* TCPCI RX_DETECT (0x2F): bit0=SOP, bit5=HardReset */
#define XRING_TCPCI_RX_DETECT_SOP_HRST     0x21u

/* TCPCI MSG_HDR_INFO (0x2E): bit3=drole(0:UFP,1:DFP), bits[2:1]=rev(01b:PD20), bit0=prole(0:SNK) */
#define XRING_TCPCI_MSG_HDR_SNK_UFP_PD20   0x02u
#define XRING_TCPCI_MSG_HDR_SNK_DFP_PD20   0x0Au

/* TCPCI TRANSMIT (0x50): SOP (type=0) with 2 retries (PD 3.0) */
#define XRING_TCPCI_TRANSMIT_SOP_RETRY2    0x20u

/* PPS / HV safety timings & limits */
#define XRING_PD_PPS_KEEPALIVE_MS          4000u
#define XRING_PD_PPS_MAX_VBUS_MV           20200u
#define XRING_PD_HV_ISOLATION_THRESH_MV    12500u

/* USB-PD 3.0 Message Header fields */
#define XRING_PD_REV_20                    1u
#define XRING_PD_REV_30                    2u

/* USB-PD Control Message Types (num_objs == 0) */
#define XRING_PD_CTRL_GOODCRC              0x01u
#define XRING_PD_CTRL_GOTOMIN              0x02u
#define XRING_PD_CTRL_ACCEPT               0x03u
#define XRING_PD_CTRL_REJECT               0x04u
#define XRING_PD_CTRL_PING                 0x05u
#define XRING_PD_CTRL_PS_RDY               0x06u
#define XRING_PD_CTRL_GET_SOURCE_CAP       0x07u
#define XRING_PD_CTRL_GET_SINK_CAP         0x08u
#define XRING_PD_CTRL_DR_SWAP              0x09u
#define XRING_PD_CTRL_PR_SWAP              0x0Au
#define XRING_PD_CTRL_VCONN_SWAP           0x0Bu
#define XRING_PD_CTRL_WAIT                 0x0Cu
#define XRING_PD_CTRL_SOFT_RESET           0x0Du
#define XRING_PD_CTRL_NOT_SUPPORTED        0x10u

/* USB-PD Data Message Types (num_objs > 0) */
#define XRING_PD_DATA_SOURCE_CAP           0x01u
#define XRING_PD_DATA_REQUEST              0x02u
#define XRING_PD_DATA_BIST                 0x03u
#define XRING_PD_DATA_SINK_CAP             0x04u
#define XRING_PD_DATA_VENDOR_DEF           0x0Fu

#define XRING_PD_MAX_PDOS                  7u
#define XRING_PD_FRAME_SOP                 0u

/* Timings (ms) */
#define XRING_PD_BOOT_PROBE_DELAY_MS       600u
#define XRING_PD_RESP_TIMEOUT_MS           1200u
#define XRING_PD_PS_RDY_TIMEOUT_MS         2500u
#define XRING_PD_STAGE1_MAX_VBUS_MV        9500u

typedef enum {
    XRING_PD_PDO_FIXED = 0,
    XRING_PD_PDO_BATTERY = 1,
    XRING_PD_PDO_VARIABLE = 2,
    XRING_PD_PDO_APDO_PPS = 3,
    XRING_PD_PDO_OTHER = 4,
} xring_pd_pdo_kind_t;

typedef struct {
    xring_pd_pdo_kind_t kind;
    uint8_t             pos;      /* 1..7 */
    uint32_t            raw;
    uint32_t            min_mv;
    uint32_t            max_mv;   /* equals min_mv for Fixed PDO */
    uint32_t            max_ma;
    bool                pps_power_limited;
} xring_pd_pdo_t;

typedef enum {
    XRING_PD_ST_DETACHED = 0,
    XRING_PD_ST_WAIT_SRC_CAP = 1,
    XRING_PD_ST_SENT_GET_SRC_CAP = 2,
    XRING_PD_ST_SENT_REQUEST = 3,
    XRING_PD_ST_WAIT_PS_RDY = 4,
    XRING_PD_ST_CONTRACT_ACTIVE = 5,
    XRING_PD_ST_NON_PD_PASSIVE = 6,
} xring_pd_state_t;

typedef struct {
    bool     has_tx;
    uint8_t  tx_len;       /* bytes to write at TCPCI 0x51 (3..31) */
    uint8_t  tx_buf[32];   /* [0]=cnt(+4 CRC), [1..2]=hdr LE16, [3..]=objs LE32 */
    uint8_t  transmit_reg; /* value for TCPCI 0x50 (e.g. 0x20) */
} xring_pd_tx_frame_t;

typedef struct {
    xring_pd_state_t state;
    uint8_t          spec_rev;        /* XRING_PD_REV_20 or XRING_PD_REV_30 */
    uint8_t          tx_msg_id;       /* 0..7 rolling */
    uint8_t          last_rx_msg_id;  /* 0..7 or 0xFF none */
    bool             probed_get_cap;
    bool             ovp_ready_14v;   /* MUST be true before requesting > 5.5V */
    bool             data_role_dfp;   /* true after accepted DR_Swap to DFP (for VDM) */
    bool             dr_swap_pending;
    bool             dr_swap_rejected;
    uint32_t         state_enter_ms;
    uint32_t         max_allowed_mv;  /* Stage 1: 9500 mV; Stage 2/3: 20200 mV */

    uint8_t          num_pdos;
    uint8_t          num_pps_apdos;
    xring_pd_pdo_t   pdos[XRING_PD_MAX_PDOS];

    /* Pending request & active contract */
    bool             req_is_pps;
    uint8_t          req_pos;
    uint32_t         req_mv;
    uint32_t         req_ma;
    bool             contract_active;
    bool             contract_is_pps;
    uint8_t          contract_pos;
    uint32_t         contract_mv;
    uint32_t         contract_ma;
    uint32_t         last_pps_req_ms;

    /* Last received VDM packet (for Stage 3 MiPPS 0x2717 auth) */
    bool             last_vdm_valid;
    uint8_t          last_vdm_cnt;
    uint32_t         last_vdm_vdos[XRING_PD_MAX_PDOS];
    uint32_t         vdm_rx_seq;

    /* Counters for diagnostics */
    uint32_t         rx_count;
    uint32_t         tx_count;
    uint32_t         tx_fail_count;
    uint32_t         hard_reset_count;
    uint32_t         src_cap_count;
} xring_pd_sink_ctx_t;

/* =========================================================================
 * 1. PD Header & Wire-Format Helpers (SC660X +4 CRC Quirk)
 * ========================================================================= */
static inline uint16_t
xring_pd_make_header_ex(uint8_t msg_type, uint8_t msg_id, uint8_t num_objs,
                        uint8_t spec_rev, bool data_role_dfp)
{
    /* Sink (power_role=0, bit8=0), data_role (bit5: 0=UFP, 1=DFP), extended=0 (bit15=0) */
    return (uint16_t)(((uint16_t)(num_objs & 0x07u) << 12) |
                      ((uint16_t)(msg_id & 0x07u) << 9) |
                      ((uint16_t)(spec_rev & 0x03u) << 6) |
                      ((uint16_t)(data_role_dfp ? 1u : 0u) << 5) |
                      ((uint16_t)(msg_type & 0x1Fu)));
}

static inline uint16_t
xring_pd_make_header(uint8_t msg_type, uint8_t msg_id, uint8_t num_objs, uint8_t spec_rev)
{
    return xring_pd_make_header_ex(msg_type, msg_id, num_objs, spec_rev, false);
}

static inline uint8_t  xring_pd_hdr_type(uint16_t hdr)     { return (uint8_t)(hdr & 0x1Fu); }
static inline uint8_t  xring_pd_hdr_rev(uint16_t hdr)      { return (uint8_t)((hdr >> 6) & 0x03u); }
static inline uint8_t  xring_pd_hdr_msg_id(uint16_t hdr)   { return (uint8_t)((hdr >> 9) & 0x07u); }
static inline uint8_t  xring_pd_hdr_num_objs(uint16_t hdr) { return (uint8_t)((hdr >> 12) & 0x07u); }
static inline bool     xring_pd_hdr_extended(uint16_t hdr) { return ((hdr >> 15) & 1u) != 0u; }

/* Encode an SOP PD packet for SC660X REG 0x51 (adds +4 CRC to packet.cnt per tcpc_sc660x.c:992). */
static inline bool
xring_pd_encode_sc660x_tx(uint16_t hdr, const uint32_t *objs, uint8_t num_objs,
                          xring_pd_tx_frame_t *out)
{
    if (out == NULL || num_objs > XRING_PD_MAX_PDOS) {
        return false;
    }
    if (num_objs > 0u && objs == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    uint8_t data_cnt = (uint8_t)(num_objs * 4u);
    out->tx_buf[0] = (uint8_t)(data_cnt + 2u + 4u); /* SC660X quirk: MUST include +4 CRC */
    out->tx_buf[1] = (uint8_t)(hdr & 0xFFu);
    out->tx_buf[2] = (uint8_t)((hdr >> 8) & 0xFFu);
    for (uint8_t i = 0u; i < num_objs; ++i) {
        uint32_t v = objs[i];
        out->tx_buf[3u + i * 4u + 0u] = (uint8_t)(v & 0xFFu);
        out->tx_buf[3u + i * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        out->tx_buf[3u + i * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
        out->tx_buf[3u + i * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
    }
    out->tx_len = (uint8_t)(3u + data_cnt); /* packet.cnt - 3 */
    out->transmit_reg = XRING_TCPCI_TRANSMIT_SOP_RETRY2;
    out->has_tx = true;
    return true;
}

static inline uint32_t
xring_pd_make_fixed_rdo(uint8_t obj_pos, uint32_t op_ma, uint32_t max_ma)
{
    uint32_t op_10ma = (op_ma / 10u) & 0x3FFu;
    uint32_t max_10ma = (max_ma / 10u) & 0x3FFu;
    /* USB Comm Capable (bit26) + No USB Suspend (bit24) */
    return (((uint32_t)(obj_pos & 0x07u)) << 28) |
           (1u << 26) |
           (1u << 24) |
           (op_10ma << 10) |
           max_10ma;
}

/* USB-PD 3.0 PPS Request Data Object (Table 6-26): 20 mV voltage units, 50 mA current units. */
static inline uint32_t
xring_pd_make_pps_rdo(uint8_t obj_pos, uint32_t out_mv, uint32_t op_ma)
{
    uint32_t v_20mv = (out_mv / 20u) & 0x7FFu;
    uint32_t i_50ma = (op_ma / 50u) & 0x7Fu;
    /* USB Comm Capable (bit26) + No USB Suspend (bit24) */
    return (((uint32_t)(obj_pos & 0x07u)) << 28) |
           (1u << 26) |
           (1u << 24) |
           (v_20mv << 9) |
           i_50ma;
}

/* =========================================================================
 * 2. PDO / PPS APDO Parser & Stage 1 Selector
 * ========================================================================= */
static inline void
xring_pd_parse_source_caps(const uint32_t *objs, uint8_t num_objs,
                           xring_pd_pdo_t *out_pdos, uint8_t *out_count, uint8_t *out_pps_count)
{
    uint8_t n = (num_objs > XRING_PD_MAX_PDOS) ? XRING_PD_MAX_PDOS : num_objs;
    uint8_t pps = 0u;
    for (uint8_t i = 0u; i < n; ++i) {
        uint32_t raw = objs[i];
        xring_pd_pdo_t p;
        memset(&p, 0, sizeof(p));
        p.pos = (uint8_t)(i + 1u);
        p.raw = raw;
        uint32_t pdo_type = (raw >> 30) & 0x03u;
        if (pdo_type == 0u) {
            p.kind = XRING_PD_PDO_FIXED;
            p.min_mv = ((raw >> 10) & 0x3FFu) * 50u;
            p.max_mv = p.min_mv;
            p.max_ma = (raw & 0x3FFu) * 10u;
        } else if (pdo_type == 3u && (((raw >> 28) & 0x03u) == 0u)) {
            /* Standard Programmable Power Supply (PPS) APDO */
            p.kind = XRING_PD_PDO_APDO_PPS;
            p.min_mv = ((raw >> 8) & 0xFFu) * 100u;
            p.max_mv = ((raw >> 17) & 0xFFu) * 100u;
            p.max_ma = (raw & 0x7Fu) * 50u;
            p.pps_power_limited = ((raw >> 27) & 1u) != 0u;
            pps++;
        } else if (pdo_type == 1u) {
            p.kind = XRING_PD_PDO_BATTERY;
            p.min_mv = ((raw >> 10) & 0x3FFu) * 50u;
            p.max_mv = ((raw >> 20) & 0x3FFu) * 50u;
        } else if (pdo_type == 2u) {
            p.kind = XRING_PD_PDO_VARIABLE;
            p.min_mv = ((raw >> 10) & 0x3FFu) * 50u;
            p.max_mv = ((raw >> 20) & 0x3FFu) * 50u;
            p.max_ma = (raw & 0x3FFu) * 10u;
        } else {
            p.kind = XRING_PD_PDO_OTHER;
        }
        out_pdos[i] = p;
    }
    if (out_count != NULL) *out_count = n;
    if (out_pps_count != NULL) *out_pps_count = pps;
}

/*
 * Select best Fixed PDO for Stage 1 Buck charging:
 *   - Enforces voltage <= max_allowed_mv (9500 mV in Stage 1; if !ovp_ready_14v, <= 5500 mV!).
 *   - Maximizes deliverable power (voltage * min(max_ma, 3000)), preferring 9V Fixed when available.
 */
static inline bool
xring_pd_select_fixed_pdo(const xring_pd_pdo_t *pdos, uint8_t num_pdos,
                          uint32_t max_allowed_mv, bool ovp_ready_14v,
                          uint8_t *out_pos, uint32_t *out_mv, uint32_t *out_ma)
{
    uint32_t ceiling_mv = ovp_ready_14v ? max_allowed_mv : 5500u;
    if (ceiling_mv > XRING_PD_STAGE1_MAX_VBUS_MV) {
        ceiling_mv = XRING_PD_STAGE1_MAX_VBUS_MV;
    }
    int best_idx = -1;
    uint64_t best_mw = 0ULL;
    for (uint8_t i = 0u; i < num_pdos; ++i) {
        const xring_pd_pdo_t *p = &pdos[i];
        if (p->kind != XRING_PD_PDO_FIXED) continue;
        if (p->max_mv < 4500u || p->max_mv > ceiling_mv) continue;
        uint32_t eff_ma = (p->max_ma > 3000u) ? 3000u : p->max_ma;
        if (eff_ma < 500u) eff_ma = 500u;
        uint64_t mw = (uint64_t)p->max_mv * (uint64_t)eff_ma;
        if (best_idx < 0 || mw > best_mw ||
            (mw == best_mw && p->max_mv > pdos[best_idx].max_mv)) {
            best_idx = (int)i;
            best_mw = mw;
        }
    }
    if (best_idx < 0) {
        return false;
    }
    const xring_pd_pdo_t *sel = &pdos[best_idx];
    uint32_t req_ma = (sel->max_ma > 3000u) ? 3000u : sel->max_ma;
    if (req_ma < 500u) req_ma = 500u;
    if (out_pos) *out_pos = sel->pos;
    if (out_mv)  *out_mv  = sel->max_mv;
    if (out_ma)  *out_ma  = req_ma;
    return true;
}

/*
 * Select best PPS APDO for Stage 2/3 Dual-SC8585 Charge Pump charging:
 *   - 4:1 eligible if allow_div4 && max_mv >= 18000 && min_mv <= 12000
 *   - 2:1 eligible if max_mv >= 9000 && min_mv <= 6000
 *   - Maximizes deliverable power; prefers 4:1 when allowed and higher power than 2:1.
 */
static inline bool
xring_pd_select_pps_apdo(const xring_pd_pdo_t *pdos, uint8_t num_pdos,
                         bool allow_div4,
                         uint8_t *out_pos, uint8_t *out_ratio,
                         uint32_t *out_min_mv, uint32_t *out_max_mv, uint32_t *out_max_ma)
{
    int best_idx = -1;
    uint8_t best_ratio = 0u;
    uint64_t best_mw = 0ULL;

    for (uint8_t i = 0u; i < num_pdos; ++i) {
        const xring_pd_pdo_t *p = &pdos[i];
        if (p->kind != XRING_PD_PDO_APDO_PPS || p->max_ma < 1500u) continue;

        if (allow_div4 && p->max_mv >= 18000u && p->min_mv <= 12000u) {
            uint32_t cap_v = (p->max_mv > 20000u) ? 20000u : p->max_mv;
            uint64_t mw = (uint64_t)cap_v * (uint64_t)p->max_ma;
            if (best_idx < 0 || mw > best_mw || (mw == best_mw && best_ratio < 4u)) {
                best_idx = (int)i;
                best_ratio = 4u;
                best_mw = mw;
            }
        } else if (p->max_mv >= 9000u && p->min_mv <= 6000u) {
            uint32_t cap_v = (p->max_mv > 11000u) ? 11000u : p->max_mv;
            uint64_t mw = (uint64_t)cap_v * (uint64_t)p->max_ma;
            if (best_idx < 0 || mw > best_mw) {
                best_idx = (int)i;
                best_ratio = 2u;
                best_mw = mw;
            }
        }
    }
    if (best_idx < 0) return false;
    const xring_pd_pdo_t *sel = &pdos[best_idx];
    if (out_pos)    *out_pos    = sel->pos;
    if (out_ratio)  *out_ratio  = best_ratio;
    if (out_min_mv) *out_min_mv = sel->min_mv;
    if (out_max_mv) *out_max_mv = (best_ratio == 4u && sel->max_mv > 20000u) ? 20000u :
                                  (best_ratio == 2u && sel->max_mv > 11000u) ? 11000u : sel->max_mv;
    if (out_max_ma) *out_max_ma = sel->max_ma;
    return true;
}

/* =========================================================================
 * 3. USB-PD Sink State Machine
 * ========================================================================= */
static inline void
xring_pd_sink_init(xring_pd_sink_ctx_t *ctx, uint32_t max_allowed_mv)
{
    if (ctx == NULL) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->state = XRING_PD_ST_DETACHED;
    ctx->spec_rev = XRING_PD_REV_30;
    ctx->last_rx_msg_id = 0xFFu;
    ctx->max_allowed_mv = (max_allowed_mv > XRING_PD_PPS_MAX_VBUS_MV)
                              ? XRING_PD_PPS_MAX_VBUS_MV
                              : max_allowed_mv;
}

static inline void
xring_pd_sink_on_detach(xring_pd_sink_ctx_t *ctx, uint32_t now_ms)
{
    if (ctx == NULL) return;
    ctx->state = XRING_PD_ST_DETACHED;
    ctx->tx_msg_id = 0u;
    ctx->last_rx_msg_id = 0xFFu;
    ctx->probed_get_cap = false;
    ctx->data_role_dfp = false;
    ctx->dr_swap_pending = false;
    ctx->dr_swap_rejected = false;
    ctx->num_pdos = 0u;
    ctx->num_pps_apdos = 0u;
    ctx->req_is_pps = false;
    ctx->req_pos = 0u;
    ctx->req_mv = 0u;
    ctx->req_ma = 0u;
    ctx->contract_active = false;
    ctx->contract_is_pps = false;
    ctx->contract_pos = 0u;
    ctx->contract_mv = 0u;
    ctx->contract_ma = 0u;
    ctx->last_pps_req_ms = 0u;
    ctx->last_vdm_valid = false;
    ctx->last_vdm_cnt = 0u;
    ctx->state_enter_ms = now_ms;
}

static inline void
xring_pd_sink_on_attach(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, bool ovp_ready_14v)
{
    if (ctx == NULL) return;
    xring_pd_sink_on_detach(ctx, now_ms);
    ctx->ovp_ready_14v = ovp_ready_14v;
    ctx->state = XRING_PD_ST_WAIT_SRC_CAP;
    ctx->state_enter_ms = now_ms;
}

static inline void
xring_pd_sink_emit_ctrl(xring_pd_sink_ctx_t *ctx, uint8_t ctrl_type, xring_pd_tx_frame_t *tx)
{
    uint16_t hdr = xring_pd_make_header_ex(ctrl_type, ctx->tx_msg_id, 0u, ctx->spec_rev, ctx->data_role_dfp);
    if (xring_pd_encode_sc660x_tx(hdr, NULL, 0u, tx)) {
        ctx->tx_msg_id = (uint8_t)((ctx->tx_msg_id + 1u) & 0x07u);
        ctx->tx_count++;
    }
}

static inline void
xring_pd_sink_emit_data(xring_pd_sink_ctx_t *ctx, uint8_t data_type,
                        const uint32_t *objs, uint8_t num_objs, xring_pd_tx_frame_t *tx)
{
    uint16_t hdr = xring_pd_make_header_ex(data_type, ctx->tx_msg_id, num_objs, ctx->spec_rev, ctx->data_role_dfp);
    if (xring_pd_encode_sc660x_tx(hdr, objs, num_objs, tx)) {
        ctx->tx_msg_id = (uint8_t)((ctx->tx_msg_id + 1u) & 0x07u);
        ctx->tx_count++;
    }
}

/* Build a PPS Request with mandatory 4:1 HV physical isolation interlock. */
static inline bool
xring_pd_sink_build_pps_request(xring_pd_sink_ctx_t *ctx,
                                uint8_t apdo_pos,
                                uint32_t req_mv,
                                uint32_t req_ma,
                                bool hv_vbusp_isolated,
                                uint32_t now_ms,
                                xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || apdo_pos < 1u || apdo_pos > ctx->num_pdos) return false;
    const xring_pd_pdo_t *p = &ctx->pdos[apdo_pos - 1u];
    if (p->kind != XRING_PD_PDO_APDO_PPS) return false;
    if (req_mv > XRING_PD_PPS_MAX_VBUS_MV) return false;
    if (req_mv > 5500u && !ctx->ovp_ready_14v) return false;
    /* HARD INTERLOCK: NEVER request > 12.5V without verified vbusp-gpio HIGH! */
    if (req_mv > XRING_PD_HV_ISOLATION_THRESH_MV && !hv_vbusp_isolated) return false;

    uint32_t clamped_v = req_mv;
    if (clamped_v < p->min_mv) clamped_v = p->min_mv;
    if (clamped_v > p->max_mv) clamped_v = p->max_mv;
    clamped_v = (clamped_v / 20u) * 20u;

    uint32_t clamped_i = req_ma;
    if (clamped_i < 1000u) clamped_i = 1000u;
    if (clamped_i > p->max_ma) clamped_i = p->max_ma;
    clamped_i = (clamped_i / 50u) * 50u;

    uint32_t rdo = xring_pd_make_pps_rdo(apdo_pos, clamped_v, clamped_i);
    ctx->req_is_pps = true;
    ctx->req_pos = apdo_pos;
    ctx->req_mv = clamped_v;
    ctx->req_ma = clamped_i;
    ctx->last_pps_req_ms = now_ms;
    ctx->state = XRING_PD_ST_SENT_REQUEST;
    ctx->state_enter_ms = now_ms;
    xring_pd_sink_emit_data(ctx, XRING_PD_DATA_REQUEST, &rdo, 1u, tx);
    return tx->has_tx;
}

static inline bool
xring_pd_sink_needs_pps_keepalive(const xring_pd_sink_ctx_t *ctx, uint32_t now_ms)
{
    if (ctx == NULL || !ctx->contract_active || !ctx->contract_is_pps) return false;
    if (ctx->state != XRING_PD_ST_CONTRACT_ACTIVE) return false;
    return (now_ms - ctx->last_pps_req_ms) >= XRING_PD_PPS_KEEPALIVE_MS;
}

/* Build DR_Swap (UFP->DFP) for Stage 3 MiPPS VDM discovery (ONLY on confirmed PD chargers!). */
static inline bool
xring_pd_sink_build_dr_swap(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || !ctx->contract_active || ctx->num_pdos < 2u ||
        ctx->data_role_dfp || ctx->dr_swap_pending || ctx->dr_swap_rejected) {
        return false;
    }
    ctx->dr_swap_pending = true;
    ctx->state_enter_ms = now_ms;
    xring_pd_sink_emit_ctrl(ctx, XRING_PD_CTRL_DR_SWAP, tx);
    return tx->has_tx;
}

static inline bool
xring_pd_sink_build_vdm(xring_pd_sink_ctx_t *ctx, const uint32_t *vdos, uint8_t cnt, xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || vdos == NULL || cnt == 0u || cnt > XRING_PD_MAX_PDOS) return false;
    if (!ctx->contract_active) return false;
    xring_pd_sink_emit_data(ctx, XRING_PD_DATA_VENDOR_DEF, vdos, cnt, tx);
    return tx->has_tx;
}

static inline bool
xring_pd_sink_build_get_source_cap(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || !ctx->contract_active) return false;
    ctx->state = XRING_PD_ST_SENT_GET_SRC_CAP;
    ctx->state_enter_ms = now_ms;
    xring_pd_sink_emit_ctrl(ctx, XRING_PD_CTRL_GET_SOURCE_CAP, tx);
    return tx->has_tx;
}

/* Build an explicit 5V Fixed PD Request and advance state -> SENT_REQUEST so Accept+PS_RDY
 * clear contract_is_pps and update contract_mv=5000 (fixes stale 18.48V contract bug FC-1). */
static inline bool
xring_pd_sink_build_safe_5v_request_at(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || !ctx->contract_active) {
        return false;
    }
    if (!ctx->contract_is_pps && ctx->contract_mv <= 5500u) {
        return false;
    }
    uint8_t pos = 1u;
    uint32_t mv = 5000u, ma = 1500u;
    if (ctx->num_pdos > 0u) {
        (void)xring_pd_select_fixed_pdo(ctx->pdos, ctx->num_pdos, 5500u, false, &pos, &mv, &ma);
    }
    uint32_t rdo = xring_pd_make_fixed_rdo(pos, ma, ma);
    ctx->req_is_pps = false;
    ctx->req_pos = pos;
    ctx->req_mv = mv;
    ctx->req_ma = ma;
    ctx->state = XRING_PD_ST_SENT_REQUEST;
    ctx->state_enter_ms = now_ms;
    xring_pd_sink_emit_data(ctx, XRING_PD_DATA_REQUEST, &rdo, 1u, tx);
    return tx->has_tx;
}

static inline bool
xring_pd_sink_build_safe_5v_request(xring_pd_sink_ctx_t *ctx, xring_pd_tx_frame_t *tx)
{
    uint32_t ts = (ctx != NULL) ? ctx->state_enter_ms : 0u;
    return xring_pd_sink_build_safe_5v_request_at(ctx, ts, tx);
}

/* Auto-renegotiate 9V/3A Fixed PDO for Buck after CP exit (Android rev_req_vadp=9000). */
static inline bool
xring_pd_sink_build_fixed_buck_request(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, xring_pd_tx_frame_t *tx)
{
    if (ctx == NULL || tx == NULL || !ctx->contract_active || !ctx->ovp_ready_14v) {
        return false;
    }
    if (ctx->state != XRING_PD_ST_CONTRACT_ACTIVE || ctx->contract_is_pps || ctx->contract_mv > 5500u) {
        return false;
    }
    if (ctx->num_pdos == 0u) {
        return false;
    }
    uint8_t pos = 0u;
    uint32_t mv = 0u, ma = 0u;
    if (!xring_pd_select_fixed_pdo(ctx->pdos, ctx->num_pdos, XRING_PD_STAGE1_MAX_VBUS_MV,
                                   true, &pos, &mv, &ma) || mv < 8500u) {
        return false;
    }
    uint32_t rdo = xring_pd_make_fixed_rdo(pos, ma, ma);
    ctx->req_is_pps = false;
    ctx->req_pos = pos;
    ctx->req_mv = mv;
    ctx->req_ma = ma;
    ctx->state = XRING_PD_ST_SENT_REQUEST;
    ctx->state_enter_ms = now_ms;
    xring_pd_sink_emit_data(ctx, XRING_PD_DATA_REQUEST, &rdo, 1u, tx);
    return tx->has_tx;
}

static inline void
xring_pd_sink_on_hard_reset(xring_pd_sink_ctx_t *ctx, uint32_t now_ms)
{
    if (ctx == NULL) return;
    ctx->hard_reset_count++;
    ctx->tx_msg_id = 0u;
    ctx->last_rx_msg_id = 0xFFu;
    ctx->data_role_dfp = false;
    ctx->dr_swap_pending = false;
    ctx->dr_swap_rejected = false;
    ctx->contract_active = false;
    ctx->contract_is_pps = false;
    ctx->contract_mv = 0u;
    ctx->contract_ma = 0u;
    ctx->state = XRING_PD_ST_WAIT_SRC_CAP;
    ctx->state_enter_ms = now_ms;
}

static inline void
xring_pd_sink_on_tx_result(xring_pd_sink_ctx_t *ctx, uint16_t alert, uint32_t now_ms)
{
    if (ctx == NULL) return;
    if ((alert & (XRING_TCPCI_ALERT_TX_FAILED | XRING_TCPCI_ALERT_TX_DISCARDED)) != 0u) {
        ctx->tx_fail_count++;
        if (ctx->dr_swap_pending) {
            ctx->dr_swap_pending = false;
            ctx->dr_swap_rejected = true;
        }
        if (ctx->state == XRING_PD_ST_SENT_GET_SRC_CAP) {
            /* Polite probe received no GoodCRC (e.g. PC USB-C without PD) -> stay passive 5V! */
            ctx->state = ctx->contract_active ? XRING_PD_ST_CONTRACT_ACTIVE : XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        } else if (ctx->state == XRING_PD_ST_SENT_REQUEST) {
            ctx->state = ctx->contract_active ? XRING_PD_ST_CONTRACT_ACTIVE : XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        }
    }
}

/* Process one received SOP PD frame and optionally produce an immediate TX reply. */
static inline void
xring_pd_sink_on_rx(xring_pd_sink_ctx_t *ctx,
                    uint8_t frame_type,
                    uint16_t hdr,
                    const uint32_t *objs,
                    uint8_t num_objs,
                    uint32_t now_ms,
                    xring_pd_tx_frame_t *tx_out)
{
    if (tx_out != NULL) {
        memset(tx_out, 0, sizeof(*tx_out));
    }
    if (ctx == NULL || frame_type != XRING_PD_FRAME_SOP) {
        return;
    }

    uint8_t mtype = xring_pd_hdr_type(hdr);
    uint8_t mid = xring_pd_hdr_msg_id(hdr);
    uint8_t nobj = xring_pd_hdr_num_objs(hdr);
    uint8_t srev = xring_pd_hdr_rev(hdr);
    bool ext = xring_pd_hdr_extended(hdr);

    /* Deduplicate retransmitted message IDs except Soft_Reset */
    if (!(!ext && nobj == 0u && mtype == XRING_PD_CTRL_SOFT_RESET)) {
        if (ctx->last_rx_msg_id == mid) {
            return;
        }
    }
    ctx->last_rx_msg_id = mid;
    ctx->rx_count++;

    if (srev == XRING_PD_REV_20 || srev == XRING_PD_REV_30) {
        ctx->spec_rev = (srev < XRING_PD_REV_30) ? XRING_PD_REV_20 : XRING_PD_REV_30;
    }

    if (ext) {
        if (tx_out != NULL) {
            xring_pd_sink_emit_ctrl(ctx, (ctx->spec_rev >= XRING_PD_REV_30) ? XRING_PD_CTRL_NOT_SUPPORTED : XRING_PD_CTRL_REJECT, tx_out);
        }
        return;
    }

    if (nobj == 0u) {
        /* Control message */
        switch (mtype) {
            case XRING_PD_CTRL_ACCEPT:
                if (ctx->dr_swap_pending) {
                    ctx->dr_swap_pending = false;
                    ctx->data_role_dfp = true;
                } else if (ctx->state == XRING_PD_ST_SENT_REQUEST) {
                    ctx->state = XRING_PD_ST_WAIT_PS_RDY;
                    ctx->state_enter_ms = now_ms;
                }
                break;
            case XRING_PD_CTRL_PS_RDY:
                if (ctx->state == XRING_PD_ST_WAIT_PS_RDY || ctx->state == XRING_PD_ST_SENT_REQUEST) {
                    ctx->contract_active = true;
                    ctx->contract_is_pps = ctx->req_is_pps;
                    ctx->contract_pos = ctx->req_pos;
                    ctx->contract_mv = ctx->req_mv;
                    ctx->contract_ma = ctx->req_ma;
                    if (ctx->contract_is_pps) {
                        ctx->last_pps_req_ms = now_ms;
                    }
                    ctx->state = XRING_PD_ST_CONTRACT_ACTIVE;
                    ctx->state_enter_ms = now_ms;
                }
                break;
            case XRING_PD_CTRL_REJECT:
            case XRING_PD_CTRL_WAIT:
            case XRING_PD_CTRL_NOT_SUPPORTED:
                if (ctx->dr_swap_pending) {
                    ctx->dr_swap_pending = false;
                    ctx->dr_swap_rejected = true;
                } else if (ctx->state == XRING_PD_ST_SENT_REQUEST) {
                    /* If 9V rejected and we have no contract yet, fall back to 5V PDO #1 */
                    if (!ctx->contract_active && ctx->req_mv > 5500u && ctx->num_pdos > 0u && tx_out != NULL) {
                        uint8_t pos = 1u;
                        uint32_t mv = 5000u, ma = 1500u;
                        if (xring_pd_select_fixed_pdo(ctx->pdos, ctx->num_pdos, 5500u, false, &pos, &mv, &ma)) {
                            uint32_t rdo = xring_pd_make_fixed_rdo(pos, ma, ma);
                            ctx->req_is_pps = false;
                            ctx->req_pos = pos;
                            ctx->req_mv = mv;
                            ctx->req_ma = ma;
                            xring_pd_sink_emit_data(ctx, XRING_PD_DATA_REQUEST, &rdo, 1u, tx_out);
                            ctx->state_enter_ms = now_ms;
                            break;
                        }
                    }
                    ctx->state = ctx->contract_active ? XRING_PD_ST_CONTRACT_ACTIVE : XRING_PD_ST_NON_PD_PASSIVE;
                    ctx->state_enter_ms = now_ms;
                }
                break;
            case XRING_PD_CTRL_GET_SINK_CAP:
                if (tx_out != NULL) {
                    /* Fixed 5V / 3A Sink Cap: USB Comm (bit26) | 5V (100<<10) | 3000mA (300) */
                    uint32_t snk_pdo = (1u << 26) | (100u << 10) | 300u;
                    xring_pd_sink_emit_data(ctx, XRING_PD_DATA_SINK_CAP, &snk_pdo, 1u, tx_out);
                }
                break;
            case XRING_PD_CTRL_SOFT_RESET:
                ctx->tx_msg_id = 0u;
                ctx->last_rx_msg_id = 0xFFu;
                ctx->state = XRING_PD_ST_WAIT_SRC_CAP;
                ctx->state_enter_ms = now_ms;
                if (tx_out != NULL) {
                    xring_pd_sink_emit_ctrl(ctx, XRING_PD_CTRL_ACCEPT, tx_out);
                }
                break;
            case XRING_PD_CTRL_DR_SWAP:
            case XRING_PD_CTRL_PR_SWAP:
            case XRING_PD_CTRL_VCONN_SWAP:
                if (tx_out != NULL) {
                    xring_pd_sink_emit_ctrl(ctx, XRING_PD_CTRL_REJECT, tx_out);
                }
                break;
            case XRING_PD_CTRL_PING:
            case XRING_PD_CTRL_GOODCRC:
                break;
            default:
                if (tx_out != NULL) {
                    xring_pd_sink_emit_ctrl(ctx, (ctx->spec_rev >= XRING_PD_REV_30) ? XRING_PD_CTRL_NOT_SUPPORTED : XRING_PD_CTRL_REJECT, tx_out);
                }
                break;
        }
        return;
    }

    /* Data message */
    if (mtype == XRING_PD_DATA_SOURCE_CAP) {
        uint8_t avail = (num_objs < nobj) ? num_objs : nobj;
        xring_pd_parse_source_caps(objs, avail, ctx->pdos, &ctx->num_pdos, &ctx->num_pps_apdos);
        ctx->src_cap_count++;

        uint8_t sel_pos = 0u;
        uint32_t sel_mv = 0u, sel_ma = 0u;
        if (tx_out != NULL &&
            xring_pd_select_fixed_pdo(ctx->pdos, ctx->num_pdos, ctx->max_allowed_mv,
                                      ctx->ovp_ready_14v, &sel_pos, &sel_mv, &sel_ma)) {
            uint32_t rdo = xring_pd_make_fixed_rdo(sel_pos, sel_ma, sel_ma);
            ctx->req_is_pps = false;
            ctx->req_pos = sel_pos;
            ctx->req_mv = sel_mv;
            ctx->req_ma = sel_ma;
            xring_pd_sink_emit_data(ctx, XRING_PD_DATA_REQUEST, &rdo, 1u, tx_out);
            ctx->state = XRING_PD_ST_SENT_REQUEST;
            ctx->state_enter_ms = now_ms;
        }
    } else if (mtype == XRING_PD_DATA_VENDOR_DEF) {
        uint8_t avail = (num_objs < nobj) ? num_objs : nobj;
        if (avail > XRING_PD_MAX_PDOS) avail = XRING_PD_MAX_PDOS;
        for (uint8_t i = 0u; i < avail; ++i) {
            ctx->last_vdm_vdos[i] = objs[i];
        }
        ctx->last_vdm_cnt = avail;
        ctx->last_vdm_valid = (avail > 0u);
        ctx->vdm_rx_seq++;
    }
}

/* Periodic timer step: handles polite 1-shot Get_Source_Cap probe & response timeouts. */
static inline void
xring_pd_sink_tick(xring_pd_sink_ctx_t *ctx, uint32_t now_ms, xring_pd_tx_frame_t *tx_out)
{
    if (tx_out != NULL) {
        memset(tx_out, 0, sizeof(*tx_out));
    }
    if (ctx == NULL) return;
    uint32_t elapsed = now_ms - ctx->state_enter_ms;

    if (ctx->state == XRING_PD_ST_WAIT_SRC_CAP) {
        if (!ctx->probed_get_cap && elapsed >= XRING_PD_BOOT_PROBE_DELAY_MS && tx_out != NULL) {
            ctx->probed_get_cap = true;
            xring_pd_sink_emit_ctrl(ctx, XRING_PD_CTRL_GET_SOURCE_CAP, tx_out);
            ctx->state = XRING_PD_ST_SENT_GET_SRC_CAP;
            ctx->state_enter_ms = now_ms;
        } else if (ctx->probed_get_cap && elapsed >= XRING_PD_RESP_TIMEOUT_MS) {
            ctx->state = XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        }
    } else if (ctx->state == XRING_PD_ST_SENT_GET_SRC_CAP) {
        if (elapsed >= XRING_PD_RESP_TIMEOUT_MS) {
            ctx->state = XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        }
    } else if (ctx->state == XRING_PD_ST_SENT_REQUEST) {
        if (elapsed >= XRING_PD_RESP_TIMEOUT_MS) {
            ctx->state = ctx->contract_active ? XRING_PD_ST_CONTRACT_ACTIVE : XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        }
    } else if (ctx->state == XRING_PD_ST_WAIT_PS_RDY) {
        if (elapsed >= XRING_PD_PS_RDY_TIMEOUT_MS) {
            ctx->state = ctx->contract_active ? XRING_PD_ST_CONTRACT_ACTIVE : XRING_PD_ST_NON_PD_PASSIVE;
            ctx->state_enter_ms = now_ms;
        }
    }
}

static inline bool
xring_pd_sink_needs_fast_poll(const xring_pd_sink_ctx_t *ctx)
{
    if (ctx == NULL) return false;
    return (ctx->state == XRING_PD_ST_WAIT_SRC_CAP ||
            ctx->state == XRING_PD_ST_SENT_GET_SRC_CAP ||
            ctx->state == XRING_PD_ST_SENT_REQUEST ||
            ctx->state == XRING_PD_ST_WAIT_PS_RDY);
}

/* =========================================================================
 * 4. Built-in Freestanding Selftest (10 Checks, Zero Hardware I/O)
 * ========================================================================= */
static inline int
xring_pd_sink_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_pd_sink_ctx_t ctx;
    xring_pd_tx_frame_t tx;

    /* Real Xiaomi 120W charger pre-auth Source_Capabilities fixture:
     *   PDO1: Fixed 5V/3A (0x0801912C)
     *   PDO2: Fixed 9V/3A (0x0002D12C)
     *   PDO3: Fixed 15V/3A (0x0004B12C)
     *   PDO4: Fixed 20V/3.25A (0x00064145)
     *   PDO5: PPS 3.6..11V / 3A (0xC0DC243C)
     */
    const uint32_t xm_caps[5] = {
        (100u << 10) | 300u,                              /* 5V / 3A */
        (180u << 10) | 300u,                              /* 9V / 3A */
        (300u << 10) | 300u,                              /* 15V / 3A */
        (400u << 10) | 325u,                              /* 20V / 3.25A */
        (3u << 30) | (110u << 17) | (36u << 8) | 60u,     /* PPS 3.6-11V / 3A */
    };

    /* 1. SC660X +4 CRC TX encoding check (1-object Request => cnt=10, len=7) */
    uint32_t test_rdo = xring_pd_make_fixed_rdo(2u, 3000u, 3000u);
    uint16_t test_hdr = xring_pd_make_header(XRING_PD_DATA_REQUEST, 0u, 1u, XRING_PD_REV_30);
    if (!xring_pd_encode_sc660x_tx(test_hdr, &test_rdo, 1u, &tx) ||
        tx.tx_buf[0] != 10u || tx.tx_len != 7u || tx.transmit_reg != 0x20u) {
        return -1;
    }
    passed++;

    /* 2. Full Stage 1 9V Fixed negotiation (Source_Cap -> Request #2 9V -> Accept -> PS_RDY) */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 1000u, true);
    uint16_t cap_hdr = (uint16_t)((5u << 12) | (0u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_DATA_SOURCE_CAP);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, cap_hdr, xm_caps, 5u, 1050u, &tx);
    if (!tx.has_tx || ctx.state != XRING_PD_ST_SENT_REQUEST ||
        ctx.req_pos != 2u || ctx.req_mv != 9000u || ctx.req_ma != 3000u ||
        ctx.num_pdos != 5u || ctx.num_pps_apdos != 1u || tx.tx_buf[0] != 10u) {
        return -2;
    }
    passed++;

    /* 3. Accept -> WAIT_PS_RDY -> PS_RDY -> CONTRACT_ACTIVE (9V/3A) */
    uint16_t acc_hdr = (uint16_t)((1u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_ACCEPT);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc_hdr, NULL, 0u, 1070u, &tx);
    if (ctx.state != XRING_PD_ST_WAIT_PS_RDY || ctx.contract_active) {
        return -3;
    }
    uint16_t rdy_hdr = (uint16_t)((2u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_PS_RDY);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy_hdr, NULL, 0u, 1200u, &tx);
    if (ctx.state != XRING_PD_ST_CONTRACT_ACTIVE || !ctx.contract_active ||
        ctx.contract_mv != 9000u || ctx.contract_ma != 3000u) {
        return -3;
    }
    passed++;

    /* 4. Safety interlock: if ovp_ready_14v==false, MUST NOT request > 5.5V (selects PDO #1 5V) */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 2000u, false);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, cap_hdr, xm_caps, 5u, 2050u, &tx);
    if (!tx.has_tx || ctx.req_pos != 1u || ctx.req_mv != 5000u) {
        return -4;
    }
    passed++;

    /* 5. PC USB-C passive coexistence: polite 1-shot Get_Source_Cap at +600ms, TX_FAILED -> NON_PD_PASSIVE */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 3000u, true);
    xring_pd_sink_tick(&ctx, 3400u, &tx);
    if (tx.has_tx || ctx.state != XRING_PD_ST_WAIT_SRC_CAP) {
        return -5;
    }
    xring_pd_sink_tick(&ctx, 3600u, &tx);
    if (!tx.has_tx || tx.tx_buf[0] != 6u || tx.tx_len != 3u || ctx.state != XRING_PD_ST_SENT_GET_SRC_CAP) {
        return -5;
    }
    xring_pd_sink_on_tx_result(&ctx, XRING_TCPCI_ALERT_TX_FAILED, 3610u);
    if (ctx.state != XRING_PD_ST_NON_PD_PASSIVE || ctx.contract_active) {
        return -5;
    }
    /* No second probe sent after settling passive */
    xring_pd_sink_tick(&ctx, 5000u, &tx);
    if (tx.has_tx) {
        return -5;
    }
    passed++;

    /* 6. Unsolicited DR_Swap -> Reject; Get_Sink_Cap -> Sink_Cap (1 obj) */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 4000u, true);
    uint16_t dr_hdr = (uint16_t)((1u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_DR_SWAP);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, dr_hdr, NULL, 0u, 4010u, &tx);
    if (!tx.has_tx || xring_pd_hdr_type((uint16_t)(tx.tx_buf[1] | (tx.tx_buf[2] << 8))) != XRING_PD_CTRL_REJECT) {
        return -6;
    }
    uint16_t gsc_hdr = (uint16_t)((2u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_GET_SINK_CAP);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, gsc_hdr, NULL, 0u, 4020u, &tx);
    if (!tx.has_tx || xring_pd_hdr_type((uint16_t)(tx.tx_buf[1] | (tx.tx_buf[2] << 8))) != XRING_PD_DATA_SINK_CAP) {
        return -6;
    }
    passed++;

    /* 7. Duplicate msg_id deduplication */
    uint32_t prev_rx = ctx.rx_count;
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, gsc_hdr, NULL, 0u, 4025u, &tx);
    if (tx.has_tx || ctx.rx_count != prev_rx) {
        return -7;
    }
    passed++;

    /* 8. Reject of 9V automatically falls back to 5V PDO #1 */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 5000u, true);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, cap_hdr, xm_caps, 5u, 5010u, &tx);
    uint16_t rej_hdr = (uint16_t)((1u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_REJECT);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rej_hdr, NULL, 0u, 5020u, &tx);
    if (!tx.has_tx || ctx.req_pos != 1u || ctx.req_mv != 5000u) {
        return -8;
    }
    passed++;

    /* 9. Clean reboot 5V teardown request */
    xring_pd_sink_init(&ctx, XRING_PD_STAGE1_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 6000u, true);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, cap_hdr, xm_caps, 5u, 6010u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc_hdr, NULL, 0u, 6020u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy_hdr, NULL, 0u, 6050u, &tx);
    if (!xring_pd_sink_build_safe_5v_request(&ctx, &tx) || !tx.has_tx || ctx.req_mv != 5000u) {
        return -9;
    }
    passed++;

    /* 10. Detach cleanly resets contract & allows fresh re-attach */
    xring_pd_sink_on_detach(&ctx, 7000u);
    if (ctx.state != XRING_PD_ST_DETACHED || ctx.contract_active || ctx.num_pdos != 0u) {
        return -10;
    }
    passed++;

    if (out_passed != NULL) {
        *out_passed = passed;
    }
    return 0;
}

static inline int
xring_pd_sink_v2_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;
    xring_pd_sink_ctx_t ctx;
    xring_pd_tx_frame_t tx;
    const uint32_t caps[5] = {
        (100u << 10) | 300u,
        (180u << 10) | 300u,
        (300u << 10) | 300u,
        (400u << 10) | 325u,
        (3u << 30) | (200u << 17) | (36u << 8) | 120u,
    };
    const uint16_t cap_hdr = (uint16_t)((5u << 12) | (0u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_DATA_SOURCE_CAP);
    const uint16_t acc1 = (uint16_t)((1u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_ACCEPT);
    const uint16_t rdy2 = (uint16_t)((2u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_PS_RDY);
    const uint16_t acc3 = (uint16_t)((3u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_ACCEPT);
    const uint16_t rdy4 = (uint16_t)((4u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_PS_RDY);
    const uint16_t acc5 = (uint16_t)((5u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_ACCEPT);
    const uint16_t rdy6 = (uint16_t)((6u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_PS_RDY);
    const uint16_t acc7 = (uint16_t)((7u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_ACCEPT);
    const uint16_t rdy0 = (uint16_t)((0u << 9) | (1u << 8) | (XRING_PD_REV_30 << 6) | XRING_PD_CTRL_PS_RDY);

    /* 1. Safe 5V exit clears PPS contract & updates contract_mv=5000 via SENT_REQUEST->Accept->PS_RDY */
    xring_pd_sink_init(&ctx, XRING_PD_PPS_MAX_VBUS_MV);
    xring_pd_sink_on_attach(&ctx, 100u, true);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, cap_hdr, caps, 5u, 110u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc1, NULL, 0u, 120u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy2, NULL, 0u, 130u, &tx);
    if (!xring_pd_sink_build_pps_request(&ctx, 5u, 18480u, 6000u, true, 200u, &tx)) return -1;
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc3, NULL, 0u, 210u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy4, NULL, 0u, 220u, &tx);
    if (!ctx.contract_is_pps || ctx.contract_mv != 18480u) return -1;
    if (!xring_pd_sink_build_safe_5v_request_at(&ctx, 300u, &tx) || ctx.state != XRING_PD_ST_SENT_REQUEST) return -1;
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc5, NULL, 0u, 310u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy6, NULL, 0u, 320u, &tx);
    if (ctx.contract_is_pps || ctx.contract_mv != 5000u || ctx.state != XRING_PD_ST_CONTRACT_ACTIVE) return -1;
    passed++;

    /* 2. Fixed 9V/3A Buck renegotiation after 5V settle */
    if (!xring_pd_sink_build_fixed_buck_request(&ctx, 400u, &tx) || ctx.req_mv != 9000u || ctx.req_ma != 3000u) return -2;
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, acc7, NULL, 0u, 410u, &tx);
    xring_pd_sink_on_rx(&ctx, XRING_PD_FRAME_SOP, rdy0, NULL, 0u, 420u, &tx);
    if (ctx.contract_is_pps || ctx.contract_mv != 9000u || ctx.contract_ma != 3000u) return -2;
    passed++;

    /* 3. OVP gate blocks 9V renegotiation when ovp_ready_14v==false */
    ctx.contract_mv = 5000u;
    ctx.ovp_ready_14v = false;
    if (xring_pd_sink_build_fixed_buck_request(&ctx, 500u, &tx)) return -3;
    passed++;

    /* 4. 5V-only charger cleanly returns false for 9V renegotiation */
    ctx.ovp_ready_14v = true;
    ctx.num_pdos = 1u;
    if (xring_pd_sink_build_fixed_buck_request(&ctx, 600u, &tx)) return -4;
    passed++;

    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_PD_SINK_CORE_H */
