/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room freestanding C11 Dual-CDC ACM engine for XRING O1 DWC_usb31 v2.00a.
 *
 * Design guarantees:
 *   - 100% non-coherent physical DMA safe (WriteCombine + explicit dma_clean_inv
 *     callbacks using `dc civac` + `dsb sy`; ZERO `dc ivac`, ZERO SMMU/QSCRATCH).
 *   - Keeps existing 32 KiB Port 0 (COM4 Console + GSC1/GSC2 Mirror) DMA arena
 *     layout intact and isolates Port 1 (hotd high-speed data pipe) in a separate
 *     128 KiB physically contiguous WC DMA arena with 32 KiB Bulk OUT/IN TRBs.
 *   - Maps endpoints directly onto XRING O1 factory non-overlapping GTXFIFOSIZ1..4:
 *       IAD #0 (IF0+IF1, COM4): EP1 IN 0x81 (pep 3, FIFO 1), EP2 OUT 0x02 (pep 4),
 *                               EP2 IN 0x82 (pep 5, FIFO 2)
 *       IAD #1 (IF2+IF3, hotd): EP3 IN 0x83 (pep 7, FIFO 3), EP4 OUT 0x04 (pep 8),
 *                               EP4 IN 0x84 (pep 9, FIFO 4)
 *   - Hardware NAK backpressure on Port 1 Bulk OUT (only arms 32 KiB TRB when
 *     RX ring has >= 32 KiB free).
 *   - Zero external library calls (nm -u == empty under -ffreestanding -mgeneral-regs-only).
 */
#ifndef XRING_DUAL_CDC_CORE_H
#define XRING_DUAL_CDC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- USB Identity & Composite Descriptors ---- */
#define XR_DCDC_VID             0x1209u
#define XR_DCDC_PID_SINGLE      0x564Cu
#define XR_DCDC_PID_DUAL        0x564Du
#define XR_DCDC_BCD_SINGLE      0x0100u
#define XR_DCDC_BCD_DUAL        0x0200u
#define XR_DCDC_CFG_LEN_SINGLE  75u
#define XR_DCDC_CFG_LEN_DUAL    141u

/* ---- DWC_usb31 v2.00a Registers (offsets from 0xE1AC0000) ---- */
#define XR_DCDC_GSNPSID         0xC120u
#define XR_DCDC_GCTL            0xC110u
#define XR_DCDC_GHWPARAMS1      0xC144u
#define XR_DCDC_GHWPARAMS3      0xC14Cu
#define XR_DCDC_GUSB2PHYCFG0    0xC200u
#define XR_DCDC_GUSB3PIPECTL0   0xC2C0u
#define XR_DCDC_GTXFIFOSIZ0     0xC300u
#define XR_DCDC_GTXFIFOSIZ1     0xC304u
#define XR_DCDC_GTXFIFOSIZ2     0xC308u
#define XR_DCDC_GTXFIFOSIZ3     0xC30Cu
#define XR_DCDC_GTXFIFOSIZ4     0xC310u
#define XR_DCDC_GEVNTADRLO0     0xC400u
#define XR_DCDC_GEVNTADRHI0     0xC404u
#define XR_DCDC_GEVNTSIZ0       0xC408u
#define XR_DCDC_GEVNTCOUNT0     0xC40Cu
#define XR_DCDC_DCFG            0xC700u
#define XR_DCDC_DCTL            0xC704u
#define XR_DCDC_DEVTEN          0xC708u
#define XR_DCDC_DSTS            0xC70Cu
#define XR_DCDC_DALEPENA        0xC720u
#define XR_DCDC_DEPCMD_BASE     0xC800u

#define XR_DCDC_DEPCMDPAR2(ep)  (XR_DCDC_DEPCMD_BASE + ((ep) * 0x10u) + 0x00u)
#define XR_DCDC_DEPCMDPAR1(ep)  (XR_DCDC_DEPCMD_BASE + ((ep) * 0x10u) + 0x04u)
#define XR_DCDC_DEPCMDPAR0(ep)  (XR_DCDC_DEPCMD_BASE + ((ep) * 0x10u) + 0x08u)
#define XR_DCDC_DEPCMD(ep)      (XR_DCDC_DEPCMD_BASE + ((ep) * 0x10u) + 0x0Cu)

#define XR_DCDC_DCTL_RUN_STOP   (1u << 31u)
#define XR_DCDC_DCTL_CSFTRST    (1u << 30u)
#define XR_DCDC_DSTS_DEVCTRLHLT (1u << 22u)
#define XR_DCDC_DSTS_SPEED_MASK 0x7u
#define XR_DCDC_DSTS_HIGHSPEED  0x0u
#define XR_DCDC_DSTS_FULLSPEED1 0x1u
#define XR_DCDC_DSTS_FULLSPEED2 0x3u
#define XR_DCDC_DCFG_DEVADDR_SHIFT 3u
#define XR_DCDC_DCFG_DEVADDR_MASK  (0x7Fu << 3u)
#define XR_DCDC_DCFG_SPEED_MASK    0x7u
#define XR_DCDC_DCFG_HIGHSPEED     0x0u
#define XR_DCDC_GUSB2PHYCFG_SUSPHY (1u << 6u)

#define XR_DCDC_DEVTEN_DISCONN      (1u << 0u)
#define XR_DCDC_DEVTEN_USBRST       (1u << 1u)
#define XR_DCDC_DEVTEN_CONNECTDONE  (1u << 2u)
#define XR_DCDC_DEVTEN_EVNTOVF      (1u << 7u)
#define XR_DCDC_DEVTEN_ERRTICERR    (1u << 9u)

#define XR_DCDC_DEVT_DISCONN        0u
#define XR_DCDC_DEVT_USBRST         1u
#define XR_DCDC_DEVT_CONNECTDONE    2u
#define XR_DCDC_DEVT_EVNTOVERFLOW   7u
#define XR_DCDC_DEVT_ERRTICERR      9u

#define XR_DCDC_DEPEVT_XFERCOMPLETE 1u
#define XR_DCDC_DEPEVT_XFERNOTREADY 3u
#define XR_DCDC_DEPEVT_STATUS_CTRL_DATA   1u
#define XR_DCDC_DEPEVT_STATUS_CTRL_STATUS 2u
#define XR_DCDC_DEPEVT_STATUS_BUSERR      (1u << 0u)

#define XR_DCDC_DEPCMD_SETEPCONFIG       0x1u
#define XR_DCDC_DEPCMD_SETTRANSFRESOURCE 0x2u
#define XR_DCDC_DEPCMD_SETSTALL          0x4u
#define XR_DCDC_DEPCMD_CLEARSTALL        0x5u
#define XR_DCDC_DEPCMD_STARTTRANSFER     0x6u
#define XR_DCDC_DEPCMD_ENDTRANSFER       0x8u
#define XR_DCDC_DEPCMD_DEPSTARTCFG       0x9u
#define XR_DCDC_DEPCMD_CMDACT            (1u << 10u)
#define XR_DCDC_DEPCMD_HIPRI_FORCERM     (1u << 11u)
#define XR_DCDC_DEPCMD_PARAM(x)          (((uint32_t)(x) & 0xFFFFu) << 16u)
#define XR_DCDC_DEPCMD_GET_RSC_IDX(r)    (((uint32_t)(r) >> 16u) & 0x7Fu)

#define XR_DCDC_EPTYPE_CTRL  0u
#define XR_DCDC_EPTYPE_BULK  2u
#define XR_DCDC_EPTYPE_INTR  3u

/* Physical endpoint indices (pep = (ep_num << 1) | dir_in) */
#define XR_DCDC_PEP_EP0_OUT  0u
#define XR_DCDC_PEP_EP0_IN   1u
#define XR_DCDC_PEP_P0_INTR  3u  /* EP1 IN  0x81, TxFIFO 1 */
#define XR_DCDC_PEP_P0_OUT   4u  /* EP2 OUT 0x02 */
#define XR_DCDC_PEP_P0_IN    5u  /* EP2 IN  0x82, TxFIFO 2 */
#define XR_DCDC_PEP_P1_INTR  7u  /* EP3 IN  0x83, TxFIFO 3 */
#define XR_DCDC_PEP_P1_OUT   8u  /* EP4 OUT 0x04 */
#define XR_DCDC_PEP_P1_IN    9u  /* EP4 IN  0x84, TxFIFO 4 */
#define XR_DCDC_PEP_COUNT    10u

#define XR_DCDC_DALEPENA_EP0    0x003u
#define XR_DCDC_DALEPENA_SINGLE ((1u << 0u) | (1u << 1u) | (1u << 3u) | (1u << 4u) | (1u << 5u))
#define XR_DCDC_DALEPENA_DUAL   (XR_DCDC_DALEPENA_SINGLE | (1u << 7u) | (1u << 8u) | (1u << 9u))

/* ---- TRB Control Bits ---- */
#define XR_DCDC_TRB_HWO         (1u << 0u)
#define XR_DCDC_TRB_LST         (1u << 1u)
#define XR_DCDC_TRB_ISP_IMI     (1u << 10u)
#define XR_DCDC_TRB_IOC         (1u << 11u)
#define XR_DCDC_TRBCTL_NORMAL        (1u << 4u)
#define XR_DCDC_TRBCTL_CTRL_SETUP    (2u << 4u)
#define XR_DCDC_TRBCTL_CTRL_STATUS2  (3u << 4u)
#define XR_DCDC_TRBCTL_CTRL_STATUS3  (4u << 4u)
#define XR_DCDC_TRBCTL_CTRL_DATA     (5u << 4u)
#define XR_DCDC_TRB_SIZE_MASK        0x00FFFFFFu
#define XR_DCDC_TRB_STS(sz)          (((sz) >> 28u) & 0xFu)
#define XR_DCDC_TRBSTS_SETUP_PENDING 2u

/* ---- Port 0 DMA Layout (identical 32 KiB layout to XringDwc3CdcCore.h) ---- */
#define XR_DCDC_P0_DMA_BYTES    32768u
#define XR_DCDC_P0_OFF_EVNT     0x0000u
#define XR_DCDC_P0_EVNT_BYTES   4096u
#define XR_DCDC_P0_OFF_EP0_TRB  0x1000u
#define XR_DCDC_P0_OFF_EP1_TRB  0x1040u
#define XR_DCDC_P0_OFF_EP4_TRB  0x1080u
#define XR_DCDC_P0_OFF_EP5_TRB  0x10C0u
#define XR_DCDC_P0_OFF_EP0_BUF  0x1100u
#define XR_DCDC_P0_EP0_BUF_MAX  512u
#define XR_DCDC_P0_OFF_EP4_BUF  0x2000u
#define XR_DCDC_P0_EP4_BUF_MAX  4096u
#define XR_DCDC_P0_OFF_EP5_BUF  0x3000u
#define XR_DCDC_P0_EP5_BUF_MAX  16384u

/* ---- Port 1 Dedicated Non-Coherent WC DMA Layout (128 KiB, 64B-aligned) ---- */
#define XR_DCDC_P1_DMA_BYTES    131072u
#define XR_DCDC_DATA_EP_BYTES   32768u
#define XR_DCDC_OFF_EP7_TRB     0x0000u
#define XR_DCDC_OFF_EP8_TRB     0x0040u
#define XR_DCDC_OFF_EP9_TRB     0x0080u
#define XR_DCDC_OFF_EP8_BUF     0x1000u
#define XR_DCDC_OFF_EP9_BUF     0x9000u

/* ---- Lock-Free Cross-CPU SPSC Data Ring (256 KiB per direction) ---- */
#define XR_HOTD_SPSC_BYTES      262144u
#define XR_HOTD_SPSC_MASK       (XR_HOTD_SPSC_BYTES - 1u)

typedef struct {
    uint32_t bpl;
    uint32_t bph;
    uint32_t size;
    uint32_t ctrl;
} XringDualCdcTrb;

typedef struct {
    void *ctx;
    uint32_t (*dwc3_rd32)(void *ctx, uint32_t off);
    void (*dwc3_wr32)(void *ctx, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    /* Non-coherent DMA clean+invalidate callback (dc civac + dsb sy, NEVER dc ivac). */
    void (*dma_clean_inv)(void *ctx, const void *va, size_t len);
    void (*on_p0_rx)(void *ctx, const uint8_t *data, uint32_t len);
    void (*on_p0_state)(void *ctx, bool configured, bool dtr, uint32_t speed);
    void (*on_p1_rx)(void *ctx, const uint8_t *data, uint32_t len);
    void (*on_p1_wake)(void *ctx);
} XringDualCdcOps;

typedef size_t (*XringDualCdcTxPopFn)(void *ctx, uint8_t *dst, size_t max_len);

enum XringDualCdcCtrlState {
    XR_DCDC_CTRL_SETUP = 0,
    XR_DCDC_CTRL_IN_WAIT,
    XR_DCDC_CTRL_IN_ACTIVE,
    XR_DCDC_CTRL_OUT_WAIT,
    XR_DCDC_CTRL_OUT_ACTIVE,
    XR_DCDC_CTRL_STATUS_IN_WAIT,
    XR_DCDC_CTRL_STATUS_IN_ACTIVE,
    XR_DCDC_CTRL_STATUS_OUT_WAIT,
    XR_DCDC_CTRL_STATUS_OUT_ACTIVE
};

typedef struct {
    XringDualCdcOps ops;
    uint8_t *p0_dma_va;
    uint64_t p0_dma_pa;
    uint8_t *p1_dma_va;
    uint64_t p1_dma_pa;

    uint32_t evnt_off;
    uint32_t mps;
    uint32_t connect_speed;
    uint32_t rsc_idx[XR_DCDC_PEP_COUNT];
    uint8_t  ep_active[XR_DCDC_PEP_COUNT];

    uint8_t  ctrl_state;
    uint8_t  ctrl_three_stage;
    uint8_t  ctrl_line_port;
    uint16_t ep0_in_len;
    uint16_t ep0_out_len;

    bool     initialized;
    bool     running;
    bool     full_speed;
    bool     configured;
    bool     p0_dtr;
    bool     p0_rts;
    bool     p1_dtr;
    bool     p1_rts;

    /* Port 0 compatibility mirror fields (1:1 with XringDwc3Cdc) */
    bool     p0_out_busy;
    bool     p0_out_paused;
    bool     p0_in_busy;
    uint32_t p0_in_pending_len;
    uint32_t p0_tx_bytes;
    uint32_t p0_rx_bytes;
    uint32_t p0_tx_packets;
    uint32_t p0_tx_short_completions;
    uint32_t p0_tx_evt_errors;

    /* Port 1 high-speed data pipe state */
    bool     p1_out_busy;
    bool     p1_in_busy;
    bool     p1_zlp_pending;
    uint32_t p1_in_len;
    uint32_t p1_generation;
    uint64_t p1_rx_bytes;
    uint64_t p1_tx_bytes;
    uint64_t p1_tx_chunks;
    uint64_t p1_tx_zlp;
    uint64_t p1_rx_errors;
    uint64_t p1_tx_errors;

    /* Shared counters & line coding */
    uint32_t resets;
    uint32_t connect_dones;
    uint32_t setups;
    uint32_t cmd_errors;
    uint32_t clear_stalls;
    uint8_t  p0_line_coding[7];
    uint8_t  p1_line_coding[7];
    char     serial[40];
} XringDualCdc;

typedef struct {
    uint8_t  buf[XR_HOTD_SPSC_BYTES];
    uint32_t head;
    uint32_t tail;
} XringHotdSpsc;

/* ---- Freestanding zero-import byte helpers (never lower to bl memset/memcpy) ---- */
static inline void xr_dcdc_memzero(void *dst, size_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

static inline void xr_dcdc_memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) {
        d[i] = s[i];
    }
}

static inline size_t xr_dcdc_align64(size_t n)
{
    size_t r = (n + 63u) & ~(size_t)63u;
    return (r == 0u) ? 64u : r;
}

static inline uint16_t xr_dcdc_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

/* ---- Descriptor Builders ---- */
static inline void xr_dcdc_build_device_desc(uint8_t out[18], bool dual_mode)
{
    const uint16_t pid = dual_mode ? XR_DCDC_PID_DUAL : XR_DCDC_PID_SINGLE;
    const uint16_t bcd = dual_mode ? XR_DCDC_BCD_DUAL : XR_DCDC_BCD_SINGLE;
    out[0] = 18u;   /* bLength */
    out[1] = 1u;    /* DEVICE */
    out[2] = 0x00u; out[3] = 0x02u; /* USB 2.00 */
    out[4] = 0xEFu; /* Misc */
    out[5] = 0x02u; /* Common */
    out[6] = 0x01u; /* IAD */
    out[7] = 64u;   /* bMaxPacketSize0 */
    out[8] = (uint8_t)(XR_DCDC_VID & 0xFFu);
    out[9] = (uint8_t)(XR_DCDC_VID >> 8u);
    out[10] = (uint8_t)(pid & 0xFFu);
    out[11] = (uint8_t)(pid >> 8u);
    out[12] = (uint8_t)(bcd & 0xFFu);
    out[13] = (uint8_t)(bcd >> 8u);
    out[14] = 1u;   /* iManufacturer */
    out[15] = 2u;   /* iProduct */
    out[16] = 3u;   /* iSerialNumber */
    out[17] = 1u;   /* bNumConfigurations */
}

static inline void xr_dcdc_build_qualifier_desc(uint8_t out[10])
{
    out[0] = 10u; out[1] = 6u;
    out[2] = 0x00u; out[3] = 0x02u;
    out[4] = 0xEFu; out[5] = 0x02u; out[6] = 0x01u;
    out[7] = 64u; out[8] = 1u; out[9] = 0u;
}

static inline size_t xr_dcdc_append_cdc_iad(uint8_t *out, uint8_t if_comm, uint8_t if_data,
                                            uint8_t ep_intr, uint8_t ep_out, uint8_t ep_in,
                                            uint8_t iad_str, uint16_t mps)
{
    const uint8_t mlo = (uint8_t)(mps & 0xFFu);
    const uint8_t mhi = (uint8_t)(mps >> 8u);
    size_t p = 0u;
    /* IAD (8 B) */
    out[p++] = 8u; out[p++] = 0x0Bu; out[p++] = if_comm; out[p++] = 2u;
    out[p++] = 0x02u; out[p++] = 0x02u; out[p++] = 0x01u; out[p++] = iad_str;
    /* Comm Interface (9 B) */
    out[p++] = 9u; out[p++] = 4u; out[p++] = if_comm; out[p++] = 0u;
    out[p++] = 1u; out[p++] = 0x02u; out[p++] = 0x02u; out[p++] = 0x01u; out[p++] = iad_str;
    /* Header Functional (5 B) */
    out[p++] = 5u; out[p++] = 0x24u; out[p++] = 0x00u; out[p++] = 0x10u; out[p++] = 0x01u;
    /* Call Management Functional (5 B) */
    out[p++] = 5u; out[p++] = 0x24u; out[p++] = 0x01u; out[p++] = 0x00u; out[p++] = if_data;
    /* ACM Functional (4 B) */
    out[p++] = 4u; out[p++] = 0x24u; out[p++] = 0x02u; out[p++] = 0x02u;
    /* Union Functional (5 B) */
    out[p++] = 5u; out[p++] = 0x24u; out[p++] = 0x06u; out[p++] = if_comm; out[p++] = if_data;
    /* Interrupt IN Endpoint (7 B) */
    out[p++] = 7u; out[p++] = 5u; out[p++] = ep_intr; out[p++] = 0x03u;
    out[p++] = 16u; out[p++] = 0u; out[p++] = 10u;
    /* Data Interface (9 B) */
    out[p++] = 9u; out[p++] = 4u; out[p++] = if_data; out[p++] = 0u;
    out[p++] = 2u; out[p++] = 0x0Au; out[p++] = 0x00u; out[p++] = 0x00u; out[p++] = 0u;
    /* Bulk OUT Endpoint (7 B) */
    out[p++] = 7u; out[p++] = 5u; out[p++] = ep_out; out[p++] = 0x02u;
    out[p++] = mlo; out[p++] = mhi; out[p++] = 0u;
    /* Bulk IN Endpoint (7 B) */
    out[p++] = 7u; out[p++] = 5u; out[p++] = ep_in; out[p++] = 0x02u;
    out[p++] = mlo; out[p++] = mhi; out[p++] = 0u;
    return p; /* 66 bytes */
}

static inline size_t xr_dcdc_build_config_desc(uint8_t *out, size_t cap,
                                               bool dual_mode, bool full_speed,
                                               bool other_speed)
{
    const size_t total = dual_mode ? XR_DCDC_CFG_LEN_DUAL : XR_DCDC_CFG_LEN_SINGLE;
    if (out == NULL || cap < total) {
        return 0u;
    }
    const uint16_t mps = full_speed ? 64u : 512u;
    out[0] = 9u;
    out[1] = other_speed ? 7u : 2u;
    out[2] = (uint8_t)(total & 0xFFu);
    out[3] = (uint8_t)(total >> 8u);
    out[4] = dual_mode ? 4u : 2u;
    out[5] = 1u;
    out[6] = 0u;
    out[7] = 0x80u;
    out[8] = 50u;
    size_t pos = 9u;
    pos += xr_dcdc_append_cdc_iad(out + pos, 0u, 1u, 0x81u, 0x02u, 0x82u, 4u, mps);
    if (dual_mode) {
        pos += xr_dcdc_append_cdc_iad(out + pos, 2u, 3u, 0x83u, 0x04u, 0x84u, 5u, mps);
    }
    return pos;
}

static inline size_t xr_dcdc_build_string_desc(uint8_t *out, size_t cap, const char *ascii)
{
    if (out == NULL || cap < 4u || ascii == NULL) {
        return 0u;
    }
    size_t chars = 0u;
    while (ascii[chars] != '\0' && (2u + 2u * (chars + 1u)) <= cap && chars < 60u) {
        chars++;
    }
    out[0] = (uint8_t)(2u + 2u * chars);
    out[1] = 3u;
    for (size_t i = 0u; i < chars; i++) {
        out[2u + 2u * i] = (uint8_t)ascii[i];
        out[3u + 2u * i] = 0u;
    }
    return 2u + 2u * chars;
}

/* ---- Hardware Safety Validators ---- */
static inline bool xr_dcdc_validate_dma_pool(const void *va, uint64_t pa, size_t bytes, size_t min_bytes)
{
    if (va == NULL || bytes < min_bytes) {
        return false;
    }
    if ((((uintptr_t)va) & 63u) != 0u || (pa & 63u) != 0u) {
        return false;
    }
    if (pa > (UINT64_MAX - (uint64_t)bytes)) {
        return false;
    }
    return true;
}

static inline bool xr_dcdc_validate_txfifo_map(uint32_t gtx1, uint32_t gtx2,
                                               uint32_t gtx3, uint32_t gtx4)
{
    uint32_t regs[4];
    regs[0] = gtx1;
    regs[1] = gtx2;
    regs[2] = gtx3;
    regs[3] = gtx4;
    uint32_t start[4];
    uint32_t end[4];
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t dep = regs[i] & 0x7FFFu;
        uint32_t addr = (regs[i] >> 16u) & 0xFFFFu;
        if (dep < 16u) {
            return false;
        }
        start[i] = addr;
        end[i] = addr + dep;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        for (uint32_t j = i + 1u; j < 4u; j++) {
            if (start[i] < end[j] && start[j] < end[i]) {
                return false;
            }
        }
    }
    return true;
}

/* ---- Lock-Free Cross-CPU SPSC Ring ---- */
static inline void xr_hotd_spsc_init(XringHotdSpsc *r)
{
    if (r == NULL) {
        return;
    }
    __atomic_store_n(&r->head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&r->tail, 0u, __ATOMIC_RELEASE);
}

static inline uint32_t xr_hotd_spsc_used(const XringHotdSpsc *r)
{
    if (r == NULL) {
        return 0u;
    }
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    return (uint32_t)(h - t);
}

static inline uint32_t xr_hotd_spsc_free(const XringHotdSpsc *r)
{
    uint32_t u = xr_hotd_spsc_used(r);
    return (u >= XR_HOTD_SPSC_BYTES) ? 0u : (XR_HOTD_SPSC_BYTES - u);
}

static inline size_t xr_hotd_spsc_push(XringHotdSpsc *r, const uint8_t *src, size_t count)
{
    if (r == NULL || src == NULL || count == 0u) {
        return 0u;
    }
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    uint32_t avail = XR_HOTD_SPSC_BYTES - (uint32_t)(h - t);
    uint32_t n = (count < (size_t)avail) ? (uint32_t)count : avail;
    if (n == 0u) {
        return 0u;
    }
    uint32_t pos = h & XR_HOTD_SPSC_MASK;
    uint32_t first = XR_HOTD_SPSC_BYTES - pos;
    if (first > n) {
        first = n;
    }
    xr_dcdc_memcpy(r->buf + pos, src, first);
    if (n > first) {
        xr_dcdc_memcpy(r->buf, src + first, n - first);
    }
    __atomic_store_n(&r->head, h + n, __ATOMIC_RELEASE);
    return (size_t)n;
}

static inline size_t xr_hotd_spsc_pop(XringHotdSpsc *r, uint8_t *dst, size_t count)
{
    if (r == NULL || dst == NULL || count == 0u) {
        return 0u;
    }
    uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    uint32_t avail = (uint32_t)(h - t);
    uint32_t n = (count < (size_t)avail) ? (uint32_t)count : avail;
    if (n == 0u) {
        return 0u;
    }
    uint32_t pos = t & XR_HOTD_SPSC_MASK;
    uint32_t first = XR_HOTD_SPSC_BYTES - pos;
    if (first > n) {
        first = n;
    }
    xr_dcdc_memcpy(dst, r->buf + pos, first);
    if (n > first) {
        xr_dcdc_memcpy(dst + first, r->buf, n - first);
    }
    __atomic_store_n(&r->tail, t + n, __ATOMIC_RELEASE);
    return (size_t)n;
}

static inline void xr_hotd_spsc_flush_consumer(XringHotdSpsc *r)
{
    if (r == NULL) {
        return;
    }
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    __atomic_store_n(&r->tail, h, __ATOMIC_RELEASE);
}

static inline bool xr_hotd_read_should_skip_wait(uint32_t seq_now, uint32_t seq_before,
                                                 size_t rx_pending, int open_count)
{
    return (seq_now != seq_before) || (rx_pending > 0u) || (open_count == 0);
}

static inline bool xr_hotd_write_should_skip_wait(uint32_t seq_now, uint32_t seq_before,
                                                  size_t tx_free, int data_ready, int open_count)
{
    return (seq_now != seq_before) || (tx_free > 0u) || (data_ready == 0) || (open_count == 0);
}

/* ---- Internal DWC3 Engine Helpers ---- */
static inline uint32_t xr_dcdc_rd32(XringDualCdc *c, uint32_t off)
{
    return c->ops.dwc3_rd32(c->ops.ctx, off);
}

static inline void xr_dcdc_wr32(XringDualCdc *c, uint32_t off, uint32_t val)
{
    c->ops.dwc3_wr32(c->ops.ctx, off, val);
}

static inline void xr_dcdc_flush(XringDualCdc *c, const void *va, size_t len)
{
    if (c->ops.dma_clean_inv != NULL && va != NULL && len > 0u) {
        c->ops.dma_clean_inv(c->ops.ctx, va, len);
    }
}

static inline bool xr_dcdc_depcmd(XringDualCdc *c, uint32_t ep, uint32_t cmd,
                                  uint32_t p0, uint32_t p1, uint32_t p2, uint32_t *out_reg)
{
    uint32_t phy = xr_dcdc_rd32(c, XR_DCDC_GUSB2PHYCFG0);
    bool cleared_sus = false;
    if ((phy & XR_DCDC_GUSB2PHYCFG_SUSPHY) != 0u) {
        xr_dcdc_wr32(c, XR_DCDC_GUSB2PHYCFG0, phy & ~XR_DCDC_GUSB2PHYCFG_SUSPHY);
        cleared_sus = true;
    }
    xr_dcdc_wr32(c, XR_DCDC_DEPCMDPAR0(ep), p0);
    xr_dcdc_wr32(c, XR_DCDC_DEPCMDPAR1(ep), p1);
    xr_dcdc_wr32(c, XR_DCDC_DEPCMDPAR2(ep), p2);
    xr_dcdc_wr32(c, XR_DCDC_DEPCMD(ep), cmd | XR_DCDC_DEPCMD_CMDACT);
    bool ok = false;
    uint32_t reg = 0u;
    for (uint32_t i = 0u; i < 10000u; i++) {
        reg = xr_dcdc_rd32(c, XR_DCDC_DEPCMD(ep));
        if ((reg & XR_DCDC_DEPCMD_CMDACT) == 0u) {
            ok = (((reg >> 12u) & 0xFu) == 0u);
            break;
        }
        if (c->ops.delay_us != NULL) {
            c->ops.delay_us(c->ops.ctx, 1u);
        }
    }
    if (cleared_sus) {
        xr_dcdc_wr32(c, XR_DCDC_GUSB2PHYCFG0, phy);
    }
    if (!ok) {
        c->cmd_errors++;
    } else if ((cmd & 0xFu) == XR_DCDC_DEPCMD_STARTTRANSFER && ep < XR_DCDC_PEP_COUNT) {
        c->rsc_idx[ep] = XR_DCDC_DEPCMD_GET_RSC_IDX(reg);
    }
    if (out_reg != NULL) {
        *out_reg = reg;
    }
    return ok;
}

static inline bool xr_dcdc_configure_ep(XringDualCdc *c, uint32_t ep, uint32_t eptype,
                                        uint32_t mps, bool modify)
{
    uint32_t p0 = ((eptype & 3u) << 1u) | ((mps & 0x7FFu) << 3u);
    /* Only enable XFERNOTREADY (bit 10) on EP0 control endpoints; matches XringDwc3CdcCore.h
     * and prevents 8 kHz/EP GEVNTBUF0 event flooding on Bulk/Intr endpoints. */
    uint32_t p1 = (1u << 8u) | ((ep < 2u) ? (1u << 10u) : 0u) | ((ep & 0x1Fu) << 25u);
    if ((ep & 1u) != 0u) {
        p0 |= (((ep >> 1u) & 0x1Fu) << 17u); /* FIFO_NUMBER = pep >> 1 (maps onto GTXFIFOSIZ1..4!) */
    }
    if (eptype == XR_DCDC_EPTYPE_INTR) {
        p1 |= (9u << 16u);
    }
    if (modify) {
        p0 |= (2u << 30u); /* CONFIG_ACTION_MODIFY */
    }
    if (!xr_dcdc_depcmd(c, ep, XR_DCDC_DEPCMD_SETEPCONFIG, p0, p1, 0u, NULL)) {
        return false;
    }
    if (!modify) {
        if (!xr_dcdc_depcmd(c, ep, XR_DCDC_DEPCMD_SETTRANSFRESOURCE, 1u, 0u, 0u, NULL)) {
            return false;
        }
    }
    return true;
}

static inline void xr_dcdc_end_xfer(XringDualCdc *c, uint32_t ep)
{
    if (ep >= XR_DCDC_PEP_COUNT || !c->ep_active[ep]) {
        return;
    }
    (void)xr_dcdc_depcmd(c, ep,
                         XR_DCDC_DEPCMD_ENDTRANSFER | XR_DCDC_DEPCMD_HIPRI_FORCERM |
                         XR_DCDC_DEPCMD_PARAM(c->rsc_idx[ep]),
                         0u, 0u, 0u, NULL);
    if (c->ops.delay_us != NULL) {
        c->ops.delay_us(c->ops.ctx, 1000u);
    }
    c->ep_active[ep] = 0u;
}

static inline bool xr_dcdc_submit_trb(XringDualCdc *c, uint32_t ep,
                                      uint8_t *trb_va, uint64_t trb_pa,
                                      uint8_t *buf_va, uint64_t buf_pa,
                                      uint32_t len, uint32_t trbctl, size_t flush_len)
{
    if (ep >= XR_DCDC_PEP_COUNT || c->ep_active[ep]) {
        return false;
    }
    XringDualCdcTrb *t = (XringDualCdcTrb *)(void *)trb_va;
    t->bpl = (uint32_t)(buf_pa & 0xFFFFFFFFULL);
    t->bph = (uint32_t)(buf_pa >> 32u);
    t->size = (len & XR_DCDC_TRB_SIZE_MASK);
    t->ctrl = trbctl | XR_DCDC_TRB_HWO | XR_DCDC_TRB_LST | XR_DCDC_TRB_ISP_IMI | XR_DCDC_TRB_IOC;
    if (buf_va != NULL && flush_len > 0u) {
        xr_dcdc_flush(c, buf_va, xr_dcdc_align64(flush_len));
    }
    xr_dcdc_flush(c, trb_va, 64u);
    if (!xr_dcdc_depcmd(c, ep, XR_DCDC_DEPCMD_STARTTRANSFER,
                        (uint32_t)(trb_pa >> 32u), (uint32_t)(trb_pa & 0xFFFFFFFFULL),
                        0u, NULL)) {
        return false;
    }
    c->ep_active[ep] = 1u;
    return true;
}

static inline bool xr_dcdc_arm_ep0_setup(XringDualCdc *c)
{
    c->ctrl_state = XR_DCDC_CTRL_SETUP;
    return xr_dcdc_submit_trb(c, XR_DCDC_PEP_EP0_OUT,
                              c->p0_dma_va + XR_DCDC_P0_OFF_EP0_TRB,
                              c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_TRB,
                              c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF,
                              c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_BUF,
                              8u, XR_DCDC_TRBCTL_CTRL_SETUP, 64u);
}

static inline bool xr_dcdc_stall_ep0(XringDualCdc *c)
{
    (void)xr_dcdc_depcmd(c, XR_DCDC_PEP_EP0_OUT, XR_DCDC_DEPCMD_SETSTALL, 0u, 0u, 0u, NULL);
    return xr_dcdc_arm_ep0_setup(c);
}

static inline bool xring_dual_cdc_p0_arm_bulk_out(XringDualCdc *c)
{
    if (c == NULL || !c->configured || c->p0_out_busy || c->p0_out_paused) {
        return false;
    }
    if (!xr_dcdc_submit_trb(c, XR_DCDC_PEP_P0_OUT,
                            c->p0_dma_va + XR_DCDC_P0_OFF_EP4_TRB,
                            c->p0_dma_pa + XR_DCDC_P0_OFF_EP4_TRB,
                            c->p0_dma_va + XR_DCDC_P0_OFF_EP4_BUF,
                            c->p0_dma_pa + XR_DCDC_P0_OFF_EP4_BUF,
                            XR_DCDC_P0_EP4_BUF_MAX, XR_DCDC_TRBCTL_NORMAL,
                            XR_DCDC_P0_EP4_BUF_MAX)) {
        return false;
    }
    c->p0_out_busy = true;
    return true;
}

static inline uint32_t xring_dual_cdc_p0_try_tx(XringDualCdc *c, const uint8_t *data, uint32_t len)
{
    if (c == NULL || !c->configured || !c->p0_dtr || c->p0_in_busy || data == NULL || len == 0u) {
        return 0u;
    }
    uint32_t chunk = (len > XR_DCDC_P0_EP5_BUF_MAX) ? XR_DCDC_P0_EP5_BUF_MAX : len;
    uint8_t *buf = c->p0_dma_va + XR_DCDC_P0_OFF_EP5_BUF;
    xr_dcdc_memcpy(buf, data, chunk);
    if (!xr_dcdc_submit_trb(c, XR_DCDC_PEP_P0_IN,
                            c->p0_dma_va + XR_DCDC_P0_OFF_EP5_TRB,
                            c->p0_dma_pa + XR_DCDC_P0_OFF_EP5_TRB,
                            buf, c->p0_dma_pa + XR_DCDC_P0_OFF_EP5_BUF,
                            chunk, XR_DCDC_TRBCTL_NORMAL, chunk)) {
        return 0u;
    }
    c->p0_in_busy = true;
    c->p0_in_pending_len = chunk;
    return chunk;
}

static inline bool xring_dual_cdc_p1_ready(const XringDualCdc *c)
{
    return (c != NULL) && c->initialized && c->running && c->configured && c->p1_dtr;
}

/* Arm Port 1 Bulk OUT (only if >=32 KiB RX space free -> HW NAK flow control!) and Bulk IN */
static inline bool xring_dual_cdc_p1_pump(XringDualCdc *c, size_t rx_ring_free,
                                          XringDualCdcTxPopFn tx_pop, void *tx_ctx)
{
    if (c == NULL || !c->configured) {
        return false;
    }
    bool started = false;
    /* Hardware NAK backpressure: arm EP8 OUT ONLY when >= 32 KiB RX space is available */
    if (!c->p1_out_busy && rx_ring_free >= XR_DCDC_DATA_EP_BYTES) {
        if (xr_dcdc_submit_trb(c, XR_DCDC_PEP_P1_OUT,
                               c->p1_dma_va + XR_DCDC_OFF_EP8_TRB,
                               c->p1_dma_pa + XR_DCDC_OFF_EP8_TRB,
                               c->p1_dma_va + XR_DCDC_OFF_EP8_BUF,
                               c->p1_dma_pa + XR_DCDC_OFF_EP8_BUF,
                               XR_DCDC_DATA_EP_BYTES, XR_DCDC_TRBCTL_NORMAL,
                               XR_DCDC_DATA_EP_BYTES)) {
            c->p1_out_busy = true;
            started = true;
        }
    }
    /* High-speed Bulk IN (32 KiB TRB + exact-MPS ZLP) */
    if (c->p1_dtr && !c->p1_in_busy) {
        uint8_t *buf = c->p1_dma_va + XR_DCDC_OFF_EP9_BUF;
        size_t n = 0u;
        if (tx_pop != NULL) {
            n = tx_pop(tx_ctx, buf, XR_DCDC_DATA_EP_BYTES);
        }
        if (n > 0u || c->p1_zlp_pending) {
            bool is_zlp = (n == 0u);
            if (xr_dcdc_submit_trb(c, XR_DCDC_PEP_P1_IN,
                                   c->p1_dma_va + XR_DCDC_OFF_EP9_TRB,
                                   c->p1_dma_pa + XR_DCDC_OFF_EP9_TRB,
                                   buf, c->p1_dma_pa + XR_DCDC_OFF_EP9_BUF,
                                   (uint32_t)n, XR_DCDC_TRBCTL_NORMAL,
                                   is_zlp ? 0u : n)) {
                c->p1_in_busy = true;
                c->p1_in_len = (uint32_t)n;
                /* Unconditionally clear p1_zlp_pending: either this IS the ZLP,
                 * or a new data chunk is being sent (whose own completion will
                 * re-evaluate whether a trailing ZLP is required). */
                c->p1_zlp_pending = false;
                if (is_zlp) {
                    c->p1_tx_zlp++;
                } else {
                    c->p1_tx_chunks++;
                }
                started = true;
            }
        }
    }
    return started;
}

static inline void xr_dcdc_end_all_nonctrl(XringDualCdc *c)
{
    static const uint32_t eps[6] = {
        XR_DCDC_PEP_P0_INTR, XR_DCDC_PEP_P0_OUT, XR_DCDC_PEP_P0_IN,
        XR_DCDC_PEP_P1_INTR, XR_DCDC_PEP_P1_OUT, XR_DCDC_PEP_P1_IN
    };
    for (uint32_t i = 0u; i < 6u; i++) {
        xr_dcdc_end_xfer(c, eps[i]);
    }
    c->p0_out_busy = false;
    c->p0_in_busy = false;
    c->p1_out_busy = false;
    c->p1_in_busy = false;
    c->p1_zlp_pending = false;
}

static inline bool xr_dcdc_handle_setup(XringDualCdc *c)
{
    uint8_t *buf = c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF;
    xr_dcdc_flush(c, buf, 64u);
    uint8_t bm = buf[0];
    uint8_t breq = buf[1];
    uint16_t wval = xr_dcdc_le16(buf + 2u);
    uint16_t widx = xr_dcdc_le16(buf + 4u);
    uint16_t wlen = xr_dcdc_le16(buf + 6u);

    c->setups++;
    c->ctrl_three_stage = (wlen != 0u) ? 1u : 0u;
    c->ep0_in_len = 0u;
    c->ep0_out_len = 0u;

    uint8_t reply[256];
    size_t rlen = 0u;
    bool ok = false;

    if (bm == 0x80u && breq == 6u) {
        uint8_t dtype = (uint8_t)(wval >> 8u);
        uint8_t didx = (uint8_t)(wval & 0xFFu);
        if (dtype == 1u && didx == 0u) {
            xr_dcdc_build_device_desc(reply, true);
            rlen = 18u;
            ok = true;
        } else if (dtype == 2u && didx == 0u) {
            rlen = xr_dcdc_build_config_desc(reply, sizeof(reply), true, c->full_speed, false);
            ok = (rlen > 0u);
        } else if (dtype == 6u && didx == 0u) {
            xr_dcdc_build_qualifier_desc(reply);
            rlen = 10u;
            ok = true;
        } else if (dtype == 7u && didx == 0u) {
            rlen = xr_dcdc_build_config_desc(reply, sizeof(reply), true, !c->full_speed, true);
            ok = (rlen > 0u);
        } else if (dtype == 3u) {
            if (didx == 0u) {
                reply[0] = 4u; reply[1] = 3u; reply[2] = 0x09u; reply[3] = 0x04u;
                rlen = 4u; ok = true;
            } else if (didx == 1u) {
                rlen = xr_dcdc_build_string_desc(reply, sizeof(reply), "UniXNU-Violin");
                ok = (rlen > 0u);
            } else if (didx == 2u) {
                rlen = xr_dcdc_build_string_desc(reply, sizeof(reply), "Violin Dual-CDC (Console + hotd)");
                ok = (rlen > 0u);
            } else if (didx == 3u) {
                rlen = xr_dcdc_build_string_desc(reply, sizeof(reply),
                                                 c->serial[0] ? c->serial : "<device-serial>");
                ok = (rlen > 0u);
            } else if (didx == 4u) {
                rlen = xr_dcdc_build_string_desc(reply, sizeof(reply), "Violin Console + Mirror");
                ok = (rlen > 0u);
            } else if (didx == 5u) {
                rlen = xr_dcdc_build_string_desc(reply, sizeof(reply), "Violin High-Speed hotd");
                ok = (rlen > 0u);
            }
        }
    } else if ((bm == 0x80u || bm == 0x81u || bm == 0x82u) && breq == 0u && wval == 0u && wlen == 2u) {
        reply[0] = 0u; reply[1] = 0u; rlen = 2u; ok = true;
    } else if (bm == 0x00u && breq == 5u && wval <= 127u && widx == 0u && wlen == 0u) {
        uint32_t dcfg = xr_dcdc_rd32(c, XR_DCDC_DCFG) & ~XR_DCDC_DCFG_DEVADDR_MASK;
        xr_dcdc_wr32(c, XR_DCDC_DCFG, dcfg | ((uint32_t)wval << XR_DCDC_DCFG_DEVADDR_SHIFT));
        ok = true;
    } else if (bm == 0x00u && breq == 9u && widx == 0u && wlen == 0u && wval <= 1u) {
        if (c->configured) {
            xr_dcdc_end_all_nonctrl(c);
        }
        c->configured = (wval == 1u);
        c->p0_dtr = false;
        c->p1_dtr = false;
        c->p1_generation++;
        if (c->configured) {
            /* Match proven XringDwc3CdcCore.h SET_CONFIGURATION sequence:
             * DEPSTARTCFG(param=2) + ACTION_INIT + SETTRANSFRESOURCE(1) on all 6
             * non-control endpoints so SeqNum/data-toggle/resources cleanly reset. */
            uint32_t mps = (c->mps != 0u) ? c->mps : 512u;
            (void)xr_dcdc_depcmd(c, 0u, XR_DCDC_DEPCMD_DEPSTARTCFG | XR_DCDC_DEPCMD_PARAM(2u),
                                 0u, 0u, 0u, NULL);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_INTR, XR_DCDC_EPTYPE_INTR, 16u, false);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_OUT,  XR_DCDC_EPTYPE_BULK, mps, false);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_IN,   XR_DCDC_EPTYPE_BULK, mps, false);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_INTR, XR_DCDC_EPTYPE_INTR, 16u, false);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_OUT,  XR_DCDC_EPTYPE_BULK, mps, false);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_IN,   XR_DCDC_EPTYPE_BULK, mps, false);
            xr_dcdc_wr32(c, XR_DCDC_DALEPENA, XR_DCDC_DALEPENA_DUAL);
            (void)xring_dual_cdc_p0_arm_bulk_out(c);
        } else {
            xr_dcdc_wr32(c, XR_DCDC_DALEPENA, XR_DCDC_DALEPENA_EP0);
        }
        if (c->ops.on_p0_state != NULL) {
            c->ops.on_p0_state(c->ops.ctx, c->configured, c->p0_dtr, c->connect_speed);
        }
        if (c->ops.on_p1_wake != NULL) {
            c->ops.on_p1_wake(c->ops.ctx);
        }
        ok = true;
    } else if (bm == 0x80u && breq == 8u && wval == 0u && widx == 0u && wlen == 1u) {
        reply[0] = c->configured ? 1u : 0u; rlen = 1u; ok = true;
    } else if (bm == 0x81u && breq == 10u && wval == 0u && widx < 4u && wlen == 1u) {
        reply[0] = 0u; rlen = 1u; ok = true;
    } else if (bm == 0x01u && breq == 11u && wval == 0u && widx < 4u && wlen == 0u) {
        ok = true;
    } else if (bm == 0x21u && breq == 0x22u && (widx == 0u || widx == 2u) && wlen == 0u) {
        bool ndtr = (wval & 1u) != 0u;
        bool nrts = (wval & 2u) != 0u;
        if (widx == 0u) {
            c->p0_dtr = ndtr;
            c->p0_rts = nrts;
            if (c->ops.on_p0_state != NULL) {
                c->ops.on_p0_state(c->ops.ctx, c->configured, c->p0_dtr, c->connect_speed);
            }
        } else {
            bool changed = (c->p1_dtr != ndtr);
            c->p1_dtr = ndtr;
            c->p1_rts = nrts;
            if (changed) {
                c->p1_generation++;
                c->p1_zlp_pending = false;
                if (c->ops.on_p1_wake != NULL) {
                    c->ops.on_p1_wake(c->ops.ctx);
                }
            }
        }
        ok = true;
    } else if (bm == 0xA1u && breq == 0x21u && (widx == 0u || widx == 2u) && wval == 0u && wlen == 7u) {
        xr_dcdc_memcpy(reply, (widx == 2u) ? c->p1_line_coding : c->p0_line_coding, 7u);
        rlen = 7u;
        ok = true;
    } else if (bm == 0x21u && breq == 0x20u && (widx == 0u || widx == 2u) && wval == 0u && wlen == 7u) {
        c->ctrl_line_port = (widx == 2u) ? 1u : 0u;
        c->ep0_out_len = 7u;
        c->ctrl_state = XR_DCDC_CTRL_OUT_WAIT;
        return true;
    } else if (bm == 0x02u && breq == 0x01u && wval == 0u && wlen == 0u) {
        /* CLEAR_FEATURE(ENDPOINT_HALT) for Port 0 or Port 1 endpoints */
        uint32_t pep = (((uint32_t)widx & 0xFu) << 1u) | (((uint32_t)widx >> 7u) & 1u);
        if (pep == XR_DCDC_PEP_P0_INTR || pep == XR_DCDC_PEP_P0_OUT || pep == XR_DCDC_PEP_P0_IN ||
            pep == XR_DCDC_PEP_P1_INTR || pep == XR_DCDC_PEP_P1_OUT || pep == XR_DCDC_PEP_P1_IN) {
            xr_dcdc_end_xfer(c, pep);
            ok = xr_dcdc_depcmd(c, pep, XR_DCDC_DEPCMD_CLEARSTALL, 0u, 0u, 0u, NULL);
            if (ok) {
                c->clear_stalls++;
                if (pep == XR_DCDC_PEP_P0_OUT) {
                    c->p0_out_busy = false;
                    (void)xring_dual_cdc_p0_arm_bulk_out(c);
                } else if (pep == XR_DCDC_PEP_P0_IN) {
                    c->p0_in_busy = false;
                    c->p0_in_pending_len = 0u;
                } else if (pep == XR_DCDC_PEP_P1_OUT) {
                    c->p1_out_busy = false;
                } else if (pep == XR_DCDC_PEP_P1_IN) {
                    c->p1_in_busy = false;
                    c->p1_in_len = 0u;
                    c->p1_zlp_pending = false;
                }
            }
        }
    }

    if (!ok) {
        return xr_dcdc_stall_ep0(c);
    }
    if (wlen > 0u) {
        if ((bm & 0x80u) == 0u) {
            return xr_dcdc_stall_ep0(c);
        }
        size_t send_len = (rlen < (size_t)wlen) ? rlen : (size_t)wlen;
        if (send_len > XR_DCDC_P0_EP0_BUF_MAX) {
            return xr_dcdc_stall_ep0(c);
        }
        xr_dcdc_memcpy(buf, reply, send_len);
        c->ep0_in_len = (uint16_t)send_len;
        c->ctrl_state = XR_DCDC_CTRL_IN_WAIT;
    } else {
        c->ctrl_state = XR_DCDC_CTRL_STATUS_IN_WAIT;
    }
    return true;
}

static inline void xr_dcdc_handle_ctrl_not_ready(XringDualCdc *c, uint32_t ep, uint32_t status)
{
    uint32_t st_ctl = c->ctrl_three_stage ? XR_DCDC_TRBCTL_CTRL_STATUS3 : XR_DCDC_TRBCTL_CTRL_STATUS2;
    if (c->ctrl_state == XR_DCDC_CTRL_IN_WAIT && ep == 1u && status == XR_DCDC_DEPEVT_STATUS_CTRL_DATA) {
        c->ctrl_state = XR_DCDC_CTRL_IN_ACTIVE;
        (void)xr_dcdc_submit_trb(c, XR_DCDC_PEP_EP0_IN,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP1_TRB,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP1_TRB,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_BUF,
                                 c->ep0_in_len, XR_DCDC_TRBCTL_CTRL_DATA, c->ep0_in_len);
    } else if (c->ctrl_state == XR_DCDC_CTRL_OUT_WAIT && ep == 0u && status == XR_DCDC_DEPEVT_STATUS_CTRL_DATA) {
        c->ctrl_state = XR_DCDC_CTRL_OUT_ACTIVE;
        (void)xr_dcdc_submit_trb(c, XR_DCDC_PEP_EP0_OUT,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_TRB,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_TRB,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_BUF,
                                 64u, XR_DCDC_TRBCTL_CTRL_DATA, 64u);
    } else if (c->ctrl_state == XR_DCDC_CTRL_STATUS_IN_WAIT && ep == 1u && status == XR_DCDC_DEPEVT_STATUS_CTRL_STATUS) {
        c->ctrl_state = XR_DCDC_CTRL_STATUS_IN_ACTIVE;
        (void)xr_dcdc_submit_trb(c, XR_DCDC_PEP_EP0_IN,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP1_TRB,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP1_TRB,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_BUF,
                                 0u, st_ctl, 0u);
    } else if (c->ctrl_state == XR_DCDC_CTRL_STATUS_OUT_WAIT && ep == 0u && status == XR_DCDC_DEPEVT_STATUS_CTRL_STATUS) {
        c->ctrl_state = XR_DCDC_CTRL_STATUS_OUT_ACTIVE;
        (void)xr_dcdc_submit_trb(c, XR_DCDC_PEP_EP0_OUT,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_TRB,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_TRB,
                                 c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF,
                                 c->p0_dma_pa + XR_DCDC_P0_OFF_EP0_BUF,
                                 0u, st_ctl, 0u);
    }
}

static inline void xr_dcdc_handle_event(XringDualCdc *c, uint32_t ev)
{
    if ((ev & 1u) != 0u) {
        if (((ev >> 1u) & 0x7Fu) != 0u) {
            return;
        }
        uint32_t devt = (ev >> 8u) & 0xFu;
        if (devt == XR_DCDC_DEVT_USBRST || devt == XR_DCDC_DEVT_DISCONN) {
            c->resets++;
            c->configured = false;
            c->p0_dtr = false;
            c->p1_dtr = false;
            c->p1_generation++;
            xr_dcdc_end_all_nonctrl(c);
            xr_dcdc_end_xfer(c, XR_DCDC_PEP_EP0_OUT);
            xr_dcdc_end_xfer(c, XR_DCDC_PEP_EP0_IN);
            xr_dcdc_wr32(c, XR_DCDC_DALEPENA, XR_DCDC_DALEPENA_EP0);
            xr_dcdc_wr32(c, XR_DCDC_DCFG, xr_dcdc_rd32(c, XR_DCDC_DCFG) & ~XR_DCDC_DCFG_DEVADDR_MASK);
            c->ctrl_state = XR_DCDC_CTRL_SETUP;
            if (c->ops.on_p0_state != NULL) {
                c->ops.on_p0_state(c->ops.ctx, false, false, c->connect_speed);
            }
            if (c->ops.on_p1_wake != NULL) {
                c->ops.on_p1_wake(c->ops.ctx);
            }
        } else if (devt == XR_DCDC_DEVT_CONNECTDONE) {
            c->connect_dones++;
            uint32_t spd = xr_dcdc_rd32(c, XR_DCDC_DSTS) & XR_DCDC_DSTS_SPEED_MASK;
            c->connect_speed = spd;
            c->full_speed = (spd != XR_DCDC_DSTS_HIGHSPEED);
            c->mps = c->full_speed ? 64u : 512u;
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_EP0_OUT, XR_DCDC_EPTYPE_CTRL, 64u, true);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_EP0_IN,  XR_DCDC_EPTYPE_CTRL, 64u, true);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_OUT,  XR_DCDC_EPTYPE_BULK, c->mps, true);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_IN,   XR_DCDC_EPTYPE_BULK, c->mps, true);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_OUT,  XR_DCDC_EPTYPE_BULK, c->mps, true);
            (void)xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_IN,   XR_DCDC_EPTYPE_BULK, c->mps, true);
            (void)xr_dcdc_arm_ep0_setup(c);
        }
        return;
    }

    uint32_t ep = (ev >> 1u) & 0x1Fu;
    uint32_t etype = (ev >> 6u) & 0xFu;
    uint32_t status = (ev >> 12u) & 0xFu;
    if (ep >= XR_DCDC_PEP_COUNT) {
        return;
    }

    if (etype == XR_DCDC_DEPEVT_XFERNOTREADY) {
        if (ep < 2u && !c->ep_active[ep]) {
            xr_dcdc_handle_ctrl_not_ready(c, ep, status);
        }
        return;
    }
    if (etype != XR_DCDC_DEPEVT_XFERCOMPLETE || !c->ep_active[ep]) {
        return;
    }
    c->ep_active[ep] = 0u;

    uint8_t *trb_va = NULL;
    if (ep == XR_DCDC_PEP_EP0_OUT) trb_va = c->p0_dma_va + XR_DCDC_P0_OFF_EP0_TRB;
    else if (ep == XR_DCDC_PEP_EP0_IN) trb_va = c->p0_dma_va + XR_DCDC_P0_OFF_EP1_TRB;
    else if (ep == XR_DCDC_PEP_P0_OUT) trb_va = c->p0_dma_va + XR_DCDC_P0_OFF_EP4_TRB;
    else if (ep == XR_DCDC_PEP_P0_IN)  trb_va = c->p0_dma_va + XR_DCDC_P0_OFF_EP5_TRB;
    else if (ep == XR_DCDC_PEP_P1_OUT) trb_va = c->p1_dma_va + XR_DCDC_OFF_EP8_TRB;
    else if (ep == XR_DCDC_PEP_P1_IN)  trb_va = c->p1_dma_va + XR_DCDC_OFF_EP9_TRB;
    else return;

    xr_dcdc_flush(c, trb_va, 64u);
    uint32_t sz_word = ((const XringDualCdcTrb *)(const void *)trb_va)->size;
    uint32_t residual = sz_word & XR_DCDC_TRB_SIZE_MASK;
    uint32_t trbsts = XR_DCDC_TRB_STS(sz_word);

    if (ep < 2u) {
        if (trbsts == XR_DCDC_TRBSTS_SETUP_PENDING) {
            (void)xr_dcdc_arm_ep0_setup(c);
            return;
        }
        if (c->ctrl_state == XR_DCDC_CTRL_SETUP && ep == 0u) {
            (void)xr_dcdc_handle_setup(c);
        } else if (c->ctrl_state == XR_DCDC_CTRL_IN_ACTIVE && ep == 1u) {
            c->ctrl_state = XR_DCDC_CTRL_STATUS_OUT_WAIT;
        } else if (c->ctrl_state == XR_DCDC_CTRL_OUT_ACTIVE && ep == 0u) {
            uint8_t *buf = c->p0_dma_va + XR_DCDC_P0_OFF_EP0_BUF;
            xr_dcdc_flush(c, buf, 64u);
            xr_dcdc_memcpy(c->ctrl_line_port ? c->p1_line_coding : c->p0_line_coding, buf, 7u);
            c->ctrl_state = XR_DCDC_CTRL_STATUS_IN_WAIT;
        } else {
            (void)xr_dcdc_arm_ep0_setup(c);
        }
        return;
    }

    if (ep == XR_DCDC_PEP_P0_OUT) {
        c->p0_out_busy = false;
        if ((status & XR_DCDC_DEPEVT_STATUS_BUSERR) == 0u && residual <= XR_DCDC_P0_EP4_BUF_MAX) {
            uint32_t got = XR_DCDC_P0_EP4_BUF_MAX - residual;
            if (got > 0u) {
                uint8_t *buf = c->p0_dma_va + XR_DCDC_P0_OFF_EP4_BUF;
                xr_dcdc_flush(c, buf, xr_dcdc_align64(got));
                c->p0_rx_bytes += got;
                if (c->ops.on_p0_rx != NULL) {
                    c->ops.on_p0_rx(c->ops.ctx, buf, got);
                }
            }
        }
        if (c->configured && !c->p0_out_paused) {
            (void)xring_dual_cdc_p0_arm_bulk_out(c);
        }
    } else if (ep == XR_DCDC_PEP_P0_IN) {
        c->p0_in_busy = false;
        if ((status & XR_DCDC_DEPEVT_STATUS_BUSERR) != 0u || trbsts != 0u) {
            c->p0_tx_evt_errors++;
        } else if (residual <= c->p0_in_pending_len) {
            uint32_t sent = c->p0_in_pending_len - residual;
            c->p0_tx_bytes += sent;
            c->p0_tx_packets++;
            if (residual > 0u) {
                c->p0_tx_short_completions++;
            }
        }
        c->p0_in_pending_len = 0u;
    } else if (ep == XR_DCDC_PEP_P1_OUT) {
        c->p1_out_busy = false;
        if ((status & XR_DCDC_DEPEVT_STATUS_BUSERR) != 0u || trbsts != 0u ||
            residual > XR_DCDC_DATA_EP_BYTES) {
            c->p1_rx_errors++;
        } else {
            uint32_t got = XR_DCDC_DATA_EP_BYTES - residual;
            if (got > 0u) {
                uint8_t *buf = c->p1_dma_va + XR_DCDC_OFF_EP8_BUF;
                size_t fl = xr_dcdc_align64(got);
                if (fl > XR_DCDC_DATA_EP_BYTES) fl = XR_DCDC_DATA_EP_BYTES;
                xr_dcdc_flush(c, buf, fl);
                c->p1_rx_bytes += (uint64_t)got;
                if (c->ops.on_p1_rx != NULL) {
                    c->ops.on_p1_rx(c->ops.ctx, buf, got);
                }
                if (c->ops.on_p1_wake != NULL) {
                    c->ops.on_p1_wake(c->ops.ctx);
                }
            }
        }
    } else if (ep == XR_DCDC_PEP_P1_IN) {
        c->p1_in_busy = false;
        if ((status & XR_DCDC_DEPEVT_STATUS_BUSERR) != 0u || trbsts != 0u ||
            residual > c->p1_in_len) {
            c->p1_tx_errors++;
        } else {
            uint32_t sent = c->p1_in_len - residual;
            c->p1_tx_bytes += (uint64_t)sent;
            if (c->p1_in_len > 0u && residual == 0u && c->mps > 0u &&
                (c->p1_in_len % c->mps) == 0u) {
                c->p1_zlp_pending = true;
            }
        }
        c->p1_in_len = 0u;
        if (c->ops.on_p1_wake != NULL) {
            c->ops.on_p1_wake(c->ops.ctx);
        }
    }
}

/* ---- Public Dual-CDC Lifecycle API ---- */
static inline bool xring_dual_cdc_init(XringDualCdc *c, const XringDualCdcOps *ops,
                                       uint8_t *p0_dma_va, uint64_t p0_dma_pa,
                                       uint8_t *p1_dma_va, uint64_t p1_dma_pa,
                                       const char *serial)
{
    if (c == NULL || ops == NULL || ops->dwc3_rd32 == NULL || ops->dwc3_wr32 == NULL) {
        return false;
    }
    if (!xr_dcdc_validate_dma_pool(p0_dma_va, p0_dma_pa, XR_DCDC_P0_DMA_BYTES, XR_DCDC_P0_DMA_BYTES) ||
        !xr_dcdc_validate_dma_pool(p1_dma_va, p1_dma_pa, XR_DCDC_P1_DMA_BYTES, XR_DCDC_P1_DMA_BYTES)) {
        return false;
    }

    xr_dcdc_memzero(c, sizeof(*c));
    xr_dcdc_memcpy(&c->ops, ops, sizeof(*ops));
    c->p0_dma_va = p0_dma_va;
    c->p0_dma_pa = p0_dma_pa;
    c->p1_dma_va = p1_dma_va;
    c->p1_dma_pa = p1_dma_pa;
    c->mps = 512u;
    /* Default 115200 8N1 line coding on both ports */
    c->p0_line_coding[0] = 0x00u; c->p0_line_coding[1] = 0xC2u; c->p0_line_coding[2] = 0x01u;
    c->p0_line_coding[6] = 8u;
    xr_dcdc_memcpy(c->p1_line_coding, c->p0_line_coding, 7u);
    if (serial != NULL) {
        for (size_t i = 0u; i + 1u < sizeof(c->serial) && serial[i] != '\0'; i++) {
            c->serial[i] = serial[i];
        }
    }

    /* Validate controller endpoints & XRING O1 non-overlapping GTXFIFOSIZ1..4 */
    uint32_t hwp3 = xr_dcdc_rd32(c, XR_DCDC_GHWPARAMS3);
    uint32_t total_eps = (hwp3 >> 12u) & 0x3Fu;
    uint32_t in_eps = (hwp3 >> 18u) & 0x1Fu;
    if (total_eps < XR_DCDC_PEP_COUNT || in_eps < 5u) {
        return false;
    }
    if (!xr_dcdc_validate_txfifo_map(xr_dcdc_rd32(c, XR_DCDC_GTXFIFOSIZ1),
                                     xr_dcdc_rd32(c, XR_DCDC_GTXFIFOSIZ2),
                                     xr_dcdc_rd32(c, XR_DCDC_GTXFIFOSIZ3),
                                     xr_dcdc_rd32(c, XR_DCDC_GTXFIFOSIZ4))) {
        return false;
    }

    /* Halt device controller cleanly before reconfiguring endpoints */
    xr_dcdc_wr32(c, XR_DCDC_DCTL, xr_dcdc_rd32(c, XR_DCDC_DCTL) & ~XR_DCDC_DCTL_RUN_STOP);
    for (uint32_t i = 0u; i < 10000u; i++) {
        if ((xr_dcdc_rd32(c, XR_DCDC_DSTS) & XR_DCDC_DSTS_DEVCTRLHLT) != 0u) {
            break;
        }
        if (c->ops.delay_us != NULL) c->ops.delay_us(c->ops.ctx, 1u);
    }

    xr_dcdc_wr32(c, XR_DCDC_DEVTEN, 0u);
    xr_dcdc_wr32(c, XR_DCDC_DALEPENA, 0u);
    xr_dcdc_wr32(c, XR_DCDC_GEVNTSIZ0, (1u << 31u));
    uint32_t stale = xr_dcdc_rd32(c, XR_DCDC_GEVNTCOUNT0) & 0xFFFFu;
    if (stale > 0u) {
        xr_dcdc_wr32(c, XR_DCDC_GEVNTCOUNT0, stale);
    }

    xr_dcdc_memzero(p0_dma_va, XR_DCDC_P0_EVNT_BYTES);
    xr_dcdc_flush(c, p0_dma_va, XR_DCDC_P0_EVNT_BYTES);
    xr_dcdc_memzero(p1_dma_va, 256u);
    xr_dcdc_flush(c, p1_dma_va, 256u);

    xr_dcdc_wr32(c, XR_DCDC_DCFG,
                 (xr_dcdc_rd32(c, XR_DCDC_DCFG) & ~(XR_DCDC_DCFG_SPEED_MASK | XR_DCDC_DCFG_DEVADDR_MASK)) |
                 XR_DCDC_DCFG_HIGHSPEED);
    xr_dcdc_wr32(c, XR_DCDC_GEVNTADRLO0, (uint32_t)(p0_dma_pa & 0xFFFFFFFFULL));
    xr_dcdc_wr32(c, XR_DCDC_GEVNTADRHI0, (uint32_t)(p0_dma_pa >> 32u));
    xr_dcdc_wr32(c, XR_DCDC_GEVNTSIZ0, XR_DCDC_P0_EVNT_BYTES | (1u << 31u));
    xr_dcdc_wr32(c, XR_DCDC_GEVNTCOUNT0, 0u);
    xr_dcdc_wr32(c, XR_DCDC_DEVTEN,
                 XR_DCDC_DEVTEN_DISCONN | XR_DCDC_DEVTEN_USBRST |
                 XR_DCDC_DEVTEN_CONNECTDONE | XR_DCDC_DEVTEN_EVNTOVF |
                 XR_DCDC_DEVTEN_ERRTICERR);

    if (!xr_dcdc_depcmd(c, 0u, XR_DCDC_DEPCMD_DEPSTARTCFG, 0u, 0u, 0u, NULL)) {
        return false;
    }
    if (!xr_dcdc_configure_ep(c, XR_DCDC_PEP_EP0_OUT, XR_DCDC_EPTYPE_CTRL, 64u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_EP0_IN,  XR_DCDC_EPTYPE_CTRL, 64u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_INTR, XR_DCDC_EPTYPE_INTR, 16u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_OUT,  XR_DCDC_EPTYPE_BULK, 512u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P0_IN,   XR_DCDC_EPTYPE_BULK, 512u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_INTR, XR_DCDC_EPTYPE_INTR, 16u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_OUT,  XR_DCDC_EPTYPE_BULK, 512u, false) ||
        !xr_dcdc_configure_ep(c, XR_DCDC_PEP_P1_IN,   XR_DCDC_EPTYPE_BULK, 512u, false)) {
        return false;
    }

    xr_dcdc_wr32(c, XR_DCDC_DALEPENA, XR_DCDC_DALEPENA_EP0);
    /* Arm EP0 SETUP TRB before RUN_STOP and clear KEEP_CONNECT (BIT19), matching XringDwc3CdcCore.h */
    if (!xr_dcdc_arm_ep0_setup(c)) {
        return false;
    }
    xr_dcdc_wr32(c, XR_DCDC_DCTL,
                 (xr_dcdc_rd32(c, XR_DCDC_DCTL) & ~(1u << 19u)) | XR_DCDC_DCTL_RUN_STOP);
    c->initialized = true;
    c->running = true;
    return true;
}

static inline void xring_dual_cdc_stop(XringDualCdc *c)
{
    if (c == NULL || !c->initialized) {
        return;
    }
    c->configured = false;
    c->p0_dtr = false;
    c->p1_dtr = false;
    xr_dcdc_end_all_nonctrl(c);
    xr_dcdc_end_xfer(c, XR_DCDC_PEP_EP0_OUT);
    xr_dcdc_end_xfer(c, XR_DCDC_PEP_EP0_IN);
    xr_dcdc_wr32(c, XR_DCDC_DEVTEN, 0u);
    xr_dcdc_wr32(c, XR_DCDC_DALEPENA, 0u);
    xr_dcdc_wr32(c, XR_DCDC_DCTL, xr_dcdc_rd32(c, XR_DCDC_DCTL) & ~XR_DCDC_DCTL_RUN_STOP);
    for (uint32_t i = 0u; i < 10000u; i++) {
        if ((xr_dcdc_rd32(c, XR_DCDC_DSTS) & XR_DCDC_DSTS_DEVCTRLHLT) != 0u) {
            break;
        }
        if (c->ops.delay_us != NULL) c->ops.delay_us(c->ops.ctx, 1u);
    }
    c->running = false;
    c->initialized = false;
}

static inline uint32_t xring_dual_cdc_poll(XringDualCdc *c, uint32_t max_events)
{
    if (c == NULL || !c->running) {
        return 0u;
    }
    uint32_t bytes = xr_dcdc_rd32(c, XR_DCDC_GEVNTCOUNT0) & 0xFFFFu;
    if (bytes > XR_DCDC_P0_EVNT_BYTES) {
        bytes = XR_DCDC_P0_EVNT_BYTES;
    }
    uint32_t handled = 0u;
    while (bytes >= 4u && handled < max_events) {
        const uint8_t *p = c->p0_dma_va + XR_DCDC_P0_OFF_EVNT + c->evnt_off;
        xr_dcdc_flush(c, p, 4u);
        uint32_t ev = (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
                      ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
        c->evnt_off = (c->evnt_off + 4u) % XR_DCDC_P0_EVNT_BYTES;
        xr_dcdc_handle_event(c, ev);
        xr_dcdc_wr32(c, XR_DCDC_GEVNTCOUNT0, 4u);
        bytes -= 4u;
        handled++;
    }
    return handled;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_DUAL_CDC_CORE_H */
