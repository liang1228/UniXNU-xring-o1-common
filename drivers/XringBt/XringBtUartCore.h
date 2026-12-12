/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringBtUartCore.h — Clean-Room Pure C11 Freestanding Driver Core for
 * XRING O1 dwuart3@EC118000 (Synopsys DW APB UART) + MT6639 Bluetooth
 * H4 / WMT / ROM Patch V2 Framing & Bring-Up State Machine.
 *
 * Zero libc dependencies: uses <stdbool.h>, <stddef.h>, <stdint.h> only.
 * Compatible with C11 (-ffreestanding -nostdlib, ASan/UBSan) and XNU C++23.
 *
 * Security fences strictly enforced:
 *   - All PERI_CRG (0xEC001000), PERI_IOM (0xEC130000), PERIR_IOC (0xEC139000)
 *     offsets MUST be strictly < 0x0800 (non-secure EL1 window).
 *   - Never touches secure PERI_CRG_PERICTRL2 (0x09C0), SMC 0xC3000C00,
 *     KTZ8866A 0x08, or MLDO5.
 *   - Enables UART3 clocks (CLKGT1_W1S bits 18,20) and deasserts IP_RST_UART3_N
 *     (RST2_W1S bit 21) BEFORE any 0xEC118000 access (eliminates PRJ-009 abort).
 */

#ifndef XRING_BT_UART_CORE_H
#define XRING_BT_UART_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringConnv3ArbiterCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. O81A dwuart3, PERI_CRG, PERI_IOM, PERIR_IOC Hardware Constants
 * ============================================================================ */

#define XR_BT_UART_PA                   0xEC118000ULL
#define XR_BT_UART_SIZE                 0x1000u
#define XR_BT_UART_CLK_HZ               238740000u  /* 0x0E3AE220 */
#define XR_BT_UART_GIC_SPI              144u        /* 0x90 */
#define XR_BT_UART_FIFO_DEPTH           64u
#define XR_BT_UART_DLF_BITS             4u
#define XR_BT_BAUD_INIT                 115200u
#define XR_BT_BAUD_SAFE_4M              4000000u
#define XR_BT_BAUD_OPER_12M             12000000u   /* 0x00B71B00 */

#define XR_BT_PERI_CRG_PA               0xEC001000ULL
#define XR_BT_PERI_IOM_PA               0xEC130000ULL
#define XR_BT_PERIR_IOC_PA              0xEC139000ULL
#define XR_BT_NS_REG_LIMIT              0x0800u     /* Strict non-secure ceiling */

/* PERI_CRG non-secure UART3 clock & reset registers */
#define XR_PERI_CRG_CLKGT1_W1S          0x0010u
#define XR_PERI_CRG_CLKGT1_W1C          0x0014u
#define XR_PERI_CRG_CLKGT1_RO           0x0018u
#define XR_PERI_CRG_CLKST1              0x001Cu
#define XR_PERI_CRG_BIT_PCLK_UART3_ABRG (1u << 18u)
#define XR_PERI_CRG_BIT_CLK_UART3       (1u << 20u)
#define XR_PERI_CRG_UART3_CLK_MASK      (XR_PERI_CRG_BIT_PCLK_UART3_ABRG | XR_PERI_CRG_BIT_CLK_UART3)

#define XR_PERI_CRG_RST2_W1S            0x0120u     /* Active-low _N DEASSERT */
#define XR_PERI_CRG_RST2_W1C            0x0124u     /* Active-low _N ASSERT */
#define XR_PERI_CRG_RST2_RO             0x0128u     /* 1 = out of reset */
#define XR_PERI_CRG_RST2_UART3_N        (1u << 21u) /* IP_RST_UART3_N (NS) */

/* PERI_IOM & PERIR_IOC offsets for PAD_GPIO_128..131 (UART3_4 = func 1, all < 0x800) */
#define XR_PERI_IOM_GPIO128_OFF         0x0108u     /* 264: TXD */
#define XR_PERI_IOM_GPIO129_OFF         0x010Cu     /* 268: RXD */
#define XR_PERI_IOM_GPIO130_OFF         0x0110u     /* 272: CTS */
#define XR_PERI_IOM_GPIO131_OFF         0x0114u     /* 276: RTS */

#define XR_PERIR_IOC_GPIO128_OFF        0x009Cu     /* 156: TXD */
#define XR_PERIR_IOC_GPIO129_OFF        0x00A0u     /* 160: RXD */
#define XR_PERIR_IOC_GPIO130_OFF        0x00A4u     /* 164: CTS */
#define XR_PERIR_IOC_GPIO131_OFF        0x00A8u     /* 168: RTS */

#define XR_UART3_4_MUX_FUNC             1u
#define XR_IOM_MUX_MASK                 0x07u
#define XR_IOC_CFG_PULL_MASK            0x0Cu       /* bits [3:2] */
#define XR_IOC_CFG_NO_PULL              0x00u
#define XR_IOC_CFG_PULL_DOWN            0x04u       /* bit 2 */
#define XR_IOC_CFG_PULL_UP              0x08u       /* bit 3 */
#define XR_IOC_CFG_DS_MASK              0xF0u       /* bits [7:4] */
#define XR_IOC_CFG_DS_DEFAULT           (5u << 4u)

/* Synopsys DesignWare APB UART register offsets (reg-shift = 2) */
#define XR_DW_UART_RBR                  0x00u
#define XR_DW_UART_THR                  0x00u
#define XR_DW_UART_DLL                  0x00u
#define XR_DW_UART_IER                  0x04u
#define XR_DW_UART_DLH                  0x04u
#define XR_DW_UART_IIR                  0x08u
#define XR_DW_UART_FCR                  0x08u
#define XR_DW_UART_LCR                  0x0Cu
#define XR_DW_UART_MCR                  0x10u
#define XR_DW_UART_LSR                  0x14u
#define XR_DW_UART_MSR                  0x18u
#define XR_DW_UART_SCR                  0x1Cu
#define XR_DW_UART_USR                  0x7Cu
#define XR_DW_UART_TFL                  0x80u
#define XR_DW_UART_RFL                  0x84u
#define XR_DW_UART_SRR                  0x88u
#define XR_DW_UART_DLF                  0xC0u
#define XR_DW_UART_CPR                  0xF4u
#define XR_DW_UART_UCV                  0xF8u
#define XR_DW_UART_CTR                  0xFCu

#define XR_DW_UART_UCV_403A             0x3430332Au /* "403*" */
#define XR_DW_UART_CTR_MAGIC            0x44570110u /* Synopsys DW peripheral ID */

#define XR_DW_LCR_8N1                   0x03u
#define XR_DW_LCR_DLAB                  0x80u
#define XR_DW_MCR_DTR                   0x01u
#define XR_DW_MCR_RTS                   0x02u
#define XR_DW_MCR_AFCE                  0x20u
#define XR_DW_FCR_ENABLE_FIFO           0x01u
#define XR_DW_FCR_CLEAR_RCVR            0x02u
#define XR_DW_FCR_CLEAR_XMIT            0x04u
#define XR_DW_FCR_TX_TRIG_QUARTER       0x20u
#define XR_DW_FCR_RX_TRIG_HALF          0x80u
#define XR_DW_FCR_DEFAULT               (XR_DW_FCR_ENABLE_FIFO | XR_DW_FCR_TX_TRIG_QUARTER | XR_DW_FCR_RX_TRIG_HALF)
#define XR_DW_IER_ERBFI                 0x01u
#define XR_DW_IER_ETBEI                 0x02u
#define XR_DW_IER_ELSI                  0x04u

#define XR_DW_LSR_DR                    0x01u
#define XR_DW_LSR_OE                    0x02u
#define XR_DW_LSR_PE                    0x04u
#define XR_DW_LSR_FE                    0x08u
#define XR_DW_LSR_BI                    0x10u
#define XR_DW_LSR_ERR_MASK              0x1Eu
#define XR_DW_LSR_THRE                  0x20u
#define XR_DW_LSR_TEMT                  0x40u
#define XR_DW_USR_BUSY                  0x01u

#define XR_DW_IIR_NO_INT                0x01u
#define XR_DW_IIR_ID_MASK               0x0Fu
#define XR_DW_IIR_THRI                  0x02u
#define XR_DW_IIR_RDI                   0x04u
#define XR_DW_IIR_RLSI                  0x06u
#define XR_DW_IIR_BUSY                  0x07u
#define XR_DW_IIR_RX_TIMEOUT            0x0Cu

/* ============================================================================
 * 2. MT6639 HCI / WMT / RHW / Patch Protocol Constants
 * ============================================================================ */

#define XR_H4_PKT_CMD                   0x01u
#define XR_H4_PKT_ACL                   0x02u
#define XR_H4_PKT_SCO                   0x03u
#define XR_H4_PKT_EVT                   0x04u
#define XR_H4_PKT_ISO                   0x05u
#define XR_H4_PKT_RHW_WR                0x40u
#define XR_H4_PKT_RHW_RD                0x41u

#define XR_MT6639_WMT_HCI_EVT_CODE      0xE4u
#define XR_MT6639_WMT_OP_PATCH          0x01u
#define XR_MT6639_WMT_OP_SLEEP          0x03u
#define XR_MT6639_WMT_OP_UART           0x04u
#define XR_MT6639_WMT_OP_POWER          0x06u
#define XR_MT6639_WMT_OP_REG            0x08u
#define XR_MT6639_WMT_OP_CONNFEM        0x55u

#define XR_MT6639_WMT_FC_NONE           0x00u
#define XR_MT6639_WMT_FC_HW             0x40u
#define XR_MT6639_WMT_FC_SW             0x80u

#define XR_MT6639_PATCH_HDR_BYTES       32u
#define XR_MT6639_PATCH_GLOBAL_BYTES    64u
#define XR_MT6639_PATCH_SECMAP_BYTES    64u
#define XR_MT6639_PATCH_MAX_SECTIONS    32u
#define XR_MT6639_PATCH_TYPE_CONNFEM_TRIG 0x00000003u
#define XR_MT6639_CONNFEM_LP2G_SHARE    0x80u
#define XR_MT6639_CONNFEM_EPA_ELNA      3u
#define XR_MT6639_CONNFEM_MAX_WMT_LEN   251u
#define XR_MT6639_CONNFEM_MAX_PINS      77u         /* 18 + 3*77 = 249 <= 251 */
#define XR_MT6639_CONNFEM_BASE_LEN      26u         /* 14 hdr + 12 tail */

#define XR_BT_H4_MAX_FRAME              1040u
#define XR_BT_SELFTEST_EXPECTED_COUNT   14u

/* Error codes */
#define XR_BT_OK                         0
#define XR_BT_ERR_ARG                   -1
#define XR_BT_ERR_SEC_FENCE             -2
#define XR_BT_ERR_CLK_RST               -3
#define XR_BT_ERR_LCR_BUSY              -4
#define XR_BT_ERR_DEAD_BUS              -5
#define XR_BT_ERR_TX_TIMEOUT            -6
#define XR_BT_ERR_BUF_SMALL             -7
#define XR_BT_ERR_PARSE                 -8
#define XR_BT_ERR_PATCH_BOUNDS          -9

/* ============================================================================
 * 3. Freestanding Memory / Endian / Formatting Helpers (ZERO libc calls)
 * ============================================================================ */

static inline void xr_bt_memzero(void *dst, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    if (!d) {
        return;
    }
    for (size_t i = 0u; i < n; ++i) {
        d[i] = 0u;
    }
}

static inline void xr_bt_memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (!d || !s) {
        return;
    }
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static inline uint16_t xr_bt_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static inline uint32_t xr_bt_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static inline void xr_bt_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static inline bool xr_bt_offset_is_non_secure(uint32_t off)
{
    return off < XR_BT_NS_REG_LIMIT;
}

/* ============================================================================
 * 4. dwuart3 Register Engine Types & Operations
 * ============================================================================ */

typedef struct XrBtUartHwOps {
    void *ctx;
    uint32_t (*crg_read32)(void *ctx, uint32_t off);
    void     (*crg_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*iom_read32)(void *ctx, uint32_t off);
    void     (*iom_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*ioc_read32)(void *ctx, uint32_t off);
    void     (*ioc_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*uart_read32)(void *ctx, uint32_t off);
    void     (*uart_write32)(void *ctx, uint32_t off, uint32_t val);
    void     (*delay_us)(void *ctx, uint32_t us);
} XrBtUartHwOps;

typedef struct XrBtUartDivisor {
    uint32_t quot;
    uint32_t dlf;
    uint32_t actual_baud;
    uint32_t abs_err_ppm;
} XrBtUartDivisor;

typedef struct XrBtUartIrqStats {
    uint32_t rx_bytes;
    uint32_t busy_clears;
    uint32_t spurious_rx_timeouts;
    uint32_t line_errors;
    uint32_t dead_bus_aborts;
} XrBtUartIrqStats;

static inline int xr_bt_uart_calc_divisor(uint32_t clk_hz,
                                          uint32_t target_baud,
                                          uint8_t dlf_bits,
                                          XrBtUartDivisor *out)
{
    if (clk_hz == 0u || target_baud == 0u || dlf_bits > 8u || !out) {
        return XR_BT_ERR_ARG;
    }
    uint64_t base_baud = (uint64_t)target_baud * 16ULL;
    if ((uint64_t)clk_hz < base_baud) {
        return XR_BT_ERR_ARG;
    }

    uint64_t quot = (uint64_t)clk_hz / base_baud;
    uint64_t rem  = (uint64_t)clk_hz % base_baud;
    uint64_t dlf  = ((rem << dlf_bits) + (base_baud / 2ULL)) / base_baud;
    if (dlf >= (1ULL << dlf_bits)) {
        quot += 1ULL;
        dlf = 0ULL;
    }
    if (quot == 0ULL || quot > 0xFFFFULL) {
        return XR_BT_ERR_ARG;
    }

    uint64_t scaled_div = (quot << dlf_bits) + dlf;
    uint64_t actual = ((uint64_t)clk_hz << dlf_bits) / (16ULL * scaled_div);
    uint64_t diff = (actual >= (uint64_t)target_baud)
                        ? (actual - (uint64_t)target_baud)
                        : ((uint64_t)target_baud - actual);

    out->quot = (uint32_t)quot;
    out->dlf = (uint32_t)dlf;
    out->actual_baud = (uint32_t)actual;
    out->abs_err_ppm = (uint32_t)((diff * 1000000ULL) / (uint64_t)target_baud);
    return XR_BT_OK;
}

/*
 * Anti-PRJ-009 bring-up: ungate PCLK_UART3_ABRG + CLK_UART3 and deassert
 * IP_RST_UART3_N via strictly non-secure PERI_CRG offsets (< 0x0800) BEFORE
 * touching any dwuart3@EC118000 register.
 */
static inline int xr_bt_uart_enable_clks_and_reset(const XrBtUartHwOps *ops)
{
    if (!ops || !ops->crg_read32 || !ops->crg_write32 || !ops->uart_read32) {
        return XR_BT_ERR_ARG;
    }
    if (!xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_RO) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_RO)) {
        return XR_BT_ERR_SEC_FENCE;
    }

    ops->crg_write32(ops->ctx, XR_PERI_CRG_CLKGT1_W1S, XR_PERI_CRG_UART3_CLK_MASK);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 10u);
    }
    uint32_t clk_ro = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKGT1_RO);
    if ((clk_ro & XR_PERI_CRG_UART3_CLK_MASK) != XR_PERI_CRG_UART3_CLK_MASK) {
        return XR_BT_ERR_CLK_RST;
    }

    ops->crg_write32(ops->ctx, XR_PERI_CRG_RST2_W1S, XR_PERI_CRG_RST2_UART3_N);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 10u);
    }
    uint32_t rst_ro = ops->crg_read32(ops->ctx, XR_PERI_CRG_RST2_RO);
    if ((rst_ro & XR_PERI_CRG_RST2_UART3_N) == 0u) {
        return XR_BT_ERR_CLK_RST;
    }

    /* Alive probe on dwuart3@EC118000 (safe now that clk & rst are released) */
    uint32_t ctr = ops->uart_read32(ops->ctx, XR_DW_UART_CTR);
    uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR);
    if (ctr == 0xFFFFFFFFu || (lsr & 0xFFu) == 0xFFu) {
        return XR_BT_ERR_DEAD_BUS;
    }
    return XR_BT_OK;
}

static inline int xr_bt_uart_set_pad(const XrBtUartHwOps *ops,
                                     uint32_t iom_off,
                                     uint32_t ioc_off,
                                     uint32_t pull_cfg)
{
    if (!xr_bt_offset_is_non_secure(iom_off) || !xr_bt_offset_is_non_secure(ioc_off)) {
        return XR_BT_ERR_SEC_FENCE;
    }
    uint32_t ioc = ops->ioc_read32(ops->ctx, ioc_off);
    ioc &= ~(XR_IOC_CFG_PULL_MASK | XR_IOC_CFG_DS_MASK);
    ioc |= (pull_cfg & XR_IOC_CFG_PULL_MASK) | XR_IOC_CFG_DS_DEFAULT;
    ops->ioc_write32(ops->ctx, ioc_off, ioc);

    uint32_t iom = ops->iom_read32(ops->ctx, iom_off);
    iom &= ~XR_IOM_MUX_MASK;
    iom |= (XR_UART3_4_MUX_FUNC & XR_IOM_MUX_MASK);
    ops->iom_write32(ops->ctx, iom_off, iom);
    return XR_BT_OK;
}

/*
 * Two-phase UART3_4 pinmux:
 *   enable_rxd=false -> TXD(128), CTS(130, PD), RTS(131) only (pre-reset safe)
 *   enable_rxd=true  -> also enables RXD(129, PU) after chip reset settles
 */
static inline int xr_bt_uart_config_pinmux(const XrBtUartHwOps *ops, bool enable_rxd)
{
    int rc;
    if (!ops || !ops->iom_read32 || !ops->iom_write32 ||
        !ops->ioc_read32 || !ops->ioc_write32) {
        return XR_BT_ERR_ARG;
    }
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO128_OFF, XR_PERIR_IOC_GPIO128_OFF, XR_IOC_CFG_NO_PULL);
    if (rc != XR_BT_OK) return rc;
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO130_OFF, XR_PERIR_IOC_GPIO130_OFF, XR_IOC_CFG_PULL_DOWN);
    if (rc != XR_BT_OK) return rc;
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO131_OFF, XR_PERIR_IOC_GPIO131_OFF, XR_IOC_CFG_NO_PULL);
    if (rc != XR_BT_OK) return rc;
    if (enable_rxd) {
        rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO129_OFF, XR_PERIR_IOC_GPIO129_OFF, XR_IOC_CFG_PULL_UP);
        if (rc != XR_BT_OK) return rc;
    }
    return XR_BT_OK;
}

static inline int xr_bt_uart_write_lcr_retry(const XrBtUartHwOps *ops, uint32_t lcr_val)
{
    for (uint32_t tries = 0u; tries < 16u; ++tries) {
        ops->uart_write32(ops->ctx, XR_DW_UART_LCR, lcr_val & 0xFFu);
        if ((ops->uart_read32(ops->ctx, XR_DW_UART_LCR) & 0xFFu) == (lcr_val & 0xFFu)) {
            return XR_BT_OK;
        }
        /* DW force-idle recovery: clear FIFOs, read USR to clear BUSY */
        ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                          XR_DW_FCR_ENABLE_FIFO | XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);
        (void)ops->uart_read32(ops->ctx, XR_DW_UART_USR);
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 5u);
        }
    }
    return XR_BT_ERR_LCR_BUSY;
}

static inline int xr_bt_uart_set_baud_and_line(const XrBtUartHwOps *ops,
                                               uint32_t clk_hz,
                                               uint32_t baud,
                                               bool hw_fc)
{
    XrBtUartDivisor div;
    int rc;
    if (!ops || !ops->uart_read32 || !ops->uart_write32) {
        return XR_BT_ERR_ARG;
    }
    rc = xr_bt_uart_calc_divisor(clk_hz, baud, XR_BT_UART_DLF_BITS, &div);
    if (rc != XR_BT_OK) {
        return rc;
    }

    /* Mask interrupts during divisor update */
    ops->uart_write32(ops->ctx, XR_DW_UART_IER, 0u);

    /* Wait briefly for USR_BUSY to clear before setting DLAB */
    for (uint32_t i = 0u; i < 16u; ++i) {
        if ((ops->uart_read32(ops->ctx, XR_DW_UART_USR) & XR_DW_USR_BUSY) == 0u) {
            break;
        }
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 5u);
        }
    }

    rc = xr_bt_uart_write_lcr_retry(ops, XR_DW_LCR_8N1 | XR_DW_LCR_DLAB);
    if (rc != XR_BT_OK) {
        return rc;
    }

    ops->uart_write32(ops->ctx, XR_DW_UART_DLL, div.quot & 0xFFu);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLH, (div.quot >> 8u) & 0xFFu);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLF, div.dlf & 0x0Fu);

    rc = xr_bt_uart_write_lcr_retry(ops, XR_DW_LCR_8N1);
    if (rc != XR_BT_OK) {
        return rc;
    }

    ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                      XR_DW_FCR_DEFAULT | XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);

    uint32_t mcr = XR_DW_MCR_RTS | (hw_fc ? XR_DW_MCR_AFCE : 0u);
    ops->uart_write32(ops->ctx, XR_DW_UART_MCR, mcr);
    return XR_BT_OK;
}

static inline int xr_bt_uart_tx_poll(const XrBtUartHwOps *ops,
                                     const uint8_t *data,
                                     size_t len,
                                     uint32_t max_spins_per_byte)
{
    if (!ops || !ops->uart_read32 || !ops->uart_write32 || (!data && len > 0u)) {
        return XR_BT_ERR_ARG;
    }
    for (size_t i = 0u; i < len; ++i) {
        bool ready = false;
        for (uint32_t s = 0u; s < max_spins_per_byte; ++s) {
            uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
            if (lsr == 0xFFu) {
                return XR_BT_ERR_DEAD_BUS;
            }
            if ((lsr & XR_DW_LSR_THRE) != 0u) {
                ready = true;
                break;
            }
            if (ops->delay_us) {
                ops->delay_us(ops->ctx, 1u);
            }
        }
        if (!ready) {
            return XR_BT_ERR_TX_TIMEOUT;
        }
        ops->uart_write32(ops->ctx, XR_DW_UART_THR, (uint32_t)data[i]);
    }
    return XR_BT_OK;
}

/*
 * Bounded DW APB UART IRQ handler with XRING O1 silicon quirks:
 *   - IIR_BUSY (0x07) -> read USR (0x7C)
 *   - IIR_RX_TIMEOUT (0x0C) with LSR_DR==0 -> FCR=0, dummy RBR read, restore FCR
 *   - LSR == 0xFF -> immediate dead-bus abort (never infinite-loops)
 * Returns number of bytes drained into rx_out (>= 0), or negative error.
 */
static inline int xr_bt_uart_handle_irq(const XrBtUartHwOps *ops,
                                        uint8_t *rx_out,
                                        size_t rx_cap,
                                        XrBtUartIrqStats *stats)
{
    if (!ops || !ops->uart_read32 || !ops->uart_write32) {
        return XR_BT_ERR_ARG;
    }

    uint32_t iir = ops->uart_read32(ops->ctx, XR_DW_UART_IIR) & XR_DW_IIR_ID_MASK;
    if (iir == XR_DW_IIR_NO_INT) {
        return 0;
    }
    if (iir == XR_DW_IIR_BUSY) {
        (void)ops->uart_read32(ops->ctx, XR_DW_UART_USR);
        if (stats) stats->busy_clears++;
        return 0;
    }

    uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
    if (lsr == 0xFFu) {
        if (stats) stats->dead_bus_aborts++;
        return XR_BT_ERR_DEAD_BUS;
    }
    if ((lsr & XR_DW_LSR_ERR_MASK) != 0u && stats) {
        stats->line_errors++;
    }

    if (iir == XR_DW_IIR_RX_TIMEOUT && (lsr & XR_DW_LSR_DR) == 0u) {
        ops->uart_write32(ops->ctx, XR_DW_UART_FCR, 0u);
        (void)ops->uart_read32(ops->ctx, XR_DW_UART_RBR);
        ops->uart_write32(ops->ctx, XR_DW_UART_FCR, XR_DW_FCR_DEFAULT);
        if (stats) stats->spurious_rx_timeouts++;
        return 0;
    }

    size_t got = 0u;
    uint32_t budget = XR_BT_UART_FIFO_DEPTH;
    while (budget > 0u && (lsr & XR_DW_LSR_DR) != 0u) {
        uint8_t b = (uint8_t)(ops->uart_read32(ops->ctx, XR_DW_UART_RBR) & 0xFFu);
        if (rx_out && got < rx_cap) {
            rx_out[got++] = b;
        }
        if (stats) stats->rx_bytes++;
        budget--;
        lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu) {
            if (stats) stats->dead_bus_aborts++;
            return XR_BT_ERR_DEAD_BUS;
        }
    }
    return (int)got;
}

/* ============================================================================
 * 5. MT6639 WMT & HCI Command Encoders
 * ============================================================================ */

static inline int xr_mt6639_bt_encode_wmt_getbaud(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[9] = {
        0x01u, 0x6Fu, 0xFCu, 0x05u, 0x01u, 0x04u, 0x01u, 0x00u, 0x02u
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

static inline int xr_mt6639_bt_encode_enable_ctsrts(uint8_t *buf, size_t cap)
{
    /* WMT CR write for MT6639 chip-side CTS/RTS pinmux & UART flow control */
    static const uint8_t kCmd[48] = {
        0x01u, 0x6Fu, 0xFCu, 0x2Cu,
        0x01u, 0x08u, 0x28u, 0x00u,
        0x01u, 0x01u, 0x00u, 0x03u,
        0x10u, 0x00u, 0x09u, 0x80u, 0x02u, 0x00u, 0x00u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
        0x34u, 0x53u, 0x00u, 0x70u, 0x00u, 0x00u, 0x02u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
        0x44u, 0x53u, 0x00u, 0x70u, 0x00u, 0x00u, 0x04u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

static inline int xr_mt6639_bt_encode_wmt_setbaud(uint8_t *buf,
                                                  size_t cap,
                                                  uint32_t baud,
                                                  uint8_t fc_byte,
                                                  bool post_patch_rhw_only)
{
    if (!buf || cap < 14u || baud == 0u || baud > 0x00FFFFFFu) {
        return XR_BT_ERR_BUF_SMALL;
    }
    buf[0]  = 0x01u;
    buf[1]  = 0x6Fu;
    buf[2]  = 0xFCu;
    buf[3]  = 0x0Au;
    buf[4]  = 0x01u;
    buf[5]  = XR_MT6639_WMT_OP_UART;
    buf[6]  = 0x06u;
    buf[7]  = 0x00u;
    buf[8]  = 0x01u;
    buf[9]  = (uint8_t)(baud & 0xFFu);
    buf[10] = (uint8_t)((baud >> 8u) & 0xFFu);
    buf[11] = (uint8_t)((baud >> 16u) & 0xFFu);
    buf[12] = fc_byte;
    buf[13] = post_patch_rhw_only ? 0x01u : 0x03u;
    return 14;
}

static inline int xr_mt6639_bt_encode_wakeup_ping(uint8_t *buf, size_t cap)
{
    if (!buf || cap < 1u) return XR_BT_ERR_BUF_SMALL;
    buf[0] = 0xFFu;
    return 1;
}

static inline int xr_mt6639_bt_encode_wmt_power(uint8_t *buf, size_t cap, bool power_on)
{
    if (!buf || cap < 10u) return XR_BT_ERR_BUF_SMALL;
    buf[0] = 0x01u; buf[1] = 0x6Fu; buf[2] = 0xFCu; buf[3] = 0x06u;
    buf[4] = 0x01u; buf[5] = XR_MT6639_WMT_OP_POWER; buf[6] = 0x02u; buf[7] = 0x00u;
    buf[8] = 0x00u; buf[9] = power_on ? 0x01u : 0x00u;
    return 10;
}

static inline int xr_mt6639_bt_encode_wmt_sleep(uint8_t *buf, size_t cap, bool fw_own)
{
    if (!buf || cap < 10u) return XR_BT_ERR_BUF_SMALL;
    buf[0] = 0x01u; buf[1] = 0x6Fu; buf[2] = 0xFCu; buf[3] = 0x06u;
    buf[4] = 0x01u; buf[5] = XR_MT6639_WMT_OP_SLEEP; buf[6] = 0x02u; buf[7] = 0x00u;
    buf[8] = fw_own ? 0x01u : 0x03u;
    buf[9] = 0x01u;
    return 10;
}

static inline int xr_mt6639_bt_encode_hci_reset(uint8_t *buf, size_t cap)
{
    if (!buf || cap < 4u) return XR_BT_ERR_BUF_SMALL;
    buf[0] = 0x01u; buf[1] = 0x03u; buf[2] = 0x0Cu; buf[3] = 0x00u;
    return 4;
}

static inline int xr_mt6639_bt_encode_wmt_patch_sema(uint8_t *buf, size_t cap)
{
    /* WMT patch download semaphore query (opcode 0x01, sub 0x00) */
    static const uint8_t kCmd[9] = {
        0x01u, 0x6Fu, 0xFCu, 0x05u, 0x01u, 0x01u, 0x01u, 0x00u, 0x00u
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

typedef struct XrMt6639ConnfemPin {
    uint8_t antsel_no;
    uint8_t fem_pin;
    uint8_t polarity;
} XrMt6639ConnfemPin;

typedef struct XrMt6639ConnfemConfig {
    uint32_t fem_id;
    uint32_t bt_fem_id;
    const XrMt6639ConnfemPin *pins;
    uint8_t  pin_count;
    uint8_t  bt_flag;               /* 3=epa_elna, 2=epa, 1=elna, 0=bypass */
    uint8_t  bt_vid;
    uint8_t  bt_pid;
    uint8_t  rxmode;
    uint8_t  fe_ant_cnt;
    uint8_t  fe_main_bt_share_lp2g; /* 0x80 on O81A */
    uint8_t  fe_conn_spdt;
    uint8_t  fe_reserved;
} XrMt6639ConnfemConfig;

/*
 * Clean-room encoder for MT6639 WMT CONNFEM (opcode 0x55) wire format:
 *   [0..3]   : 01 6F FC (cmd_len - 4)
 *   [4..7]   : 01 55 (cmd_len - 8) 00       (WMT 1-byte length cap <= 251)
 *   [8]      : 01                           (sub-op: set ePA/eLNA FEM config)
 *   [9..12]  : fem_id (le32)
 *   [13]     : pin_count (u8)
 *   [14..+3N]: N * {antsel_no, fem_pin, polarity}
 *   [tail 12]: bt_flag, bt_vid, bt_pid, rxmode, fe_ant_cnt,
 *              fe_main_bt_share_lp2g, fe_conn_spdt, fe_reserved, bt_fem_id(le32)
 * Total wire length: 14 + 3*pin_count + 12 = 26 + 3*pin_count bytes.
 * Returns 0 when bt_vid == 0 && bt_pid == 0 (CONNFEM disabled / skip TX).
 */
static inline int xr_mt6639_bt_encode_wmt_connfem(uint8_t *buf,
                                                  size_t cap,
                                                  const XrMt6639ConnfemConfig *cfg)
{
    if (!buf || !cfg) {
        return XR_BT_ERR_ARG;
    }
    if (cfg->bt_vid == 0u && cfg->bt_pid == 0u) {
        return 0;
    }
    if (cfg->pin_count > 0u && !cfg->pins) {
        return XR_BT_ERR_ARG;
    }
    if (cfg->pin_count > XR_MT6639_CONNFEM_MAX_PINS) {
        return XR_BT_ERR_ARG;
    }
    size_t cmd_len = (size_t)XR_MT6639_CONNFEM_BASE_LEN + 3u * (size_t)cfg->pin_count;
    size_t wmt_len = cmd_len - 8u;
    if (wmt_len > XR_MT6639_CONNFEM_MAX_WMT_LEN) {
        return XR_BT_ERR_ARG;
    }
    if (cap < cmd_len) {
        return XR_BT_ERR_BUF_SMALL;
    }

    buf[0]  = XR_H4_PKT_CMD;
    buf[1]  = 0x6Fu;
    buf[2]  = 0xFCu;
    buf[3]  = (uint8_t)(cmd_len - 4u);
    buf[4]  = 0x01u;
    buf[5]  = XR_MT6639_WMT_OP_CONNFEM;
    buf[6]  = (uint8_t)wmt_len;
    buf[7]  = 0x00u;
    buf[8]  = 0x01u;
    xr_bt_put_le32(buf + 9u, cfg->fem_id);
    buf[13] = cfg->pin_count;

    size_t off = 14u;
    for (uint8_t i = 0u; i < cfg->pin_count; ++i) {
        buf[off++] = cfg->pins[i].antsel_no;
        buf[off++] = cfg->pins[i].fem_pin;
        buf[off++] = cfg->pins[i].polarity;
    }

    buf[off++] = cfg->bt_flag;
    buf[off++] = cfg->bt_vid;
    buf[off++] = cfg->bt_pid;
    buf[off++] = cfg->rxmode;
    buf[off++] = cfg->fe_ant_cnt;
    buf[off++] = cfg->fe_main_bt_share_lp2g;
    buf[off++] = cfg->fe_conn_spdt;
    buf[off++] = cfg->fe_reserved;
    xr_bt_put_le32(buf + off, cfg->bt_fem_id);
    off += 4u;

    return (int)off;
}

/* ============================================================================
 * 6. H4 + RHW Byte-Stream Reassembler & WMT / Patch V2 Parsers
 * ============================================================================ */

typedef struct XrBtH4Frame {
    uint8_t  pkt_type;
    uint16_t len;
    uint8_t  data[XR_BT_H4_MAX_FRAME];
} XrBtH4Frame;

typedef struct XrBtH4Parser {
    uint8_t  state; /* 0 = wait type, 1 = wait header, 2 = wait payload */
    uint8_t  pkt_type;
    uint16_t hdr_need;
    uint16_t total_need;
    uint16_t pos;
    uint8_t  buf[XR_BT_H4_MAX_FRAME];
    uint32_t noise_bytes_stripped;
    uint32_t malformed_resets;
    uint32_t frames_completed;
} XrBtH4Parser;

static inline void xr_bt_h4_parser_init(XrBtH4Parser *p)
{
    if (!p) return;
    xr_bt_memzero(p, sizeof(*p));
}

static inline uint16_t xr_bt_h4_header_len(uint8_t pkt_type)
{
    switch (pkt_type) {
    case XR_H4_PKT_CMD:    return 4u; /* type + opcode(2) + plen(1) */
    case XR_H4_PKT_ACL:    return 5u; /* type + handle(2) + dlen(2) */
    case XR_H4_PKT_SCO:    return 4u; /* type + handle(2) + dlen(1) */
    case XR_H4_PKT_EVT:    return 3u; /* type + evt(1)    + plen(1) */
    case XR_H4_PKT_ISO:    return 5u; /* type + handle(2) + dlen(2, 14-bit) */
    case XR_H4_PKT_RHW_WR:
    case XR_H4_PKT_RHW_RD: return 5u; /* type + rsvd(2)   + dlen(2) */
    default:               return 0u;
    }
}

static inline uint16_t xr_bt_h4_payload_len(uint8_t pkt_type, const uint8_t *hdr)
{
    switch (pkt_type) {
    case XR_H4_PKT_CMD:    return hdr[3];
    case XR_H4_PKT_ACL:    return xr_bt_le16(hdr + 3u);
    case XR_H4_PKT_SCO:    return hdr[3];
    case XR_H4_PKT_EVT:    return hdr[2];
    case XR_H4_PKT_ISO:    return (uint16_t)(xr_bt_le16(hdr + 3u) & 0x3FFFu);
    case XR_H4_PKT_RHW_WR:
    case XR_H4_PKT_RHW_RD: return xr_bt_le16(hdr + 3u);
    default:               return 0u;
    }
}

/*
 * Feed one byte into the H4/RHW parser.
 * Returns:
 *   0 = need more bytes
 *   1 = complete frame written to *out_frame
 *  <0 = invalid arguments
 */
static inline int xr_bt_h4_parser_push_byte(XrBtH4Parser *p,
                                            uint8_t byte,
                                            XrBtH4Frame *out_frame)
{
    if (!p || !out_frame) {
        return XR_BT_ERR_ARG;
    }

    if (p->state == 0u) {
        if (byte == 0xFFu || byte == 0x00u) {
            p->noise_bytes_stripped++;
            return 0;
        }
        uint16_t hlen = xr_bt_h4_header_len(byte);
        if (hlen == 0u) {
            p->malformed_resets++;
            return 0;
        }
        p->pkt_type = byte;
        p->hdr_need = hlen;
        p->total_need = hlen;
        p->buf[0] = byte;
        p->pos = 1u;
        p->state = 1u;
        return 0;
    }

    if (p->pos >= XR_BT_H4_MAX_FRAME) {
        p->malformed_resets++;
        p->state = 0u;
        p->pos = 0u;
        return 0;
    }

    p->buf[p->pos++] = byte;

    if (p->state == 1u && p->pos == p->hdr_need) {
        uint16_t plen = xr_bt_h4_payload_len(p->pkt_type, p->buf);
        uint32_t total = (uint32_t)p->hdr_need + (uint32_t)plen;
        if (total > XR_BT_H4_MAX_FRAME) {
            p->malformed_resets++;
            p->state = 0u;
            p->pos = 0u;
            return 0;
        }
        p->total_need = (uint16_t)total;
        p->state = 2u;
    }

    if (p->state == 2u && p->pos == p->total_need) {
        out_frame->pkt_type = p->pkt_type;
        out_frame->len = p->pos;
        xr_bt_memcpy(out_frame->data, p->buf, p->pos);
        p->frames_completed++;
        p->state = 0u;
        p->pos = 0u;
        return 1;
    }
    return 0;
}

typedef struct XrMt6639WmtEvent {
    uint8_t  wmt_opcode;
    uint16_t wmt_len;
    uint8_t  status;
    uint8_t  sub_op;
    uint32_t u32_value;
} XrMt6639WmtEvent;

static inline int xr_mt6639_bt_parse_wmt_event(const uint8_t *frame,
                                               size_t len,
                                               XrMt6639WmtEvent *out)
{
    if (!frame || !out || len < 8u) {
        return XR_BT_ERR_PARSE;
    }
    if (frame[0] != XR_H4_PKT_EVT || frame[1] != XR_MT6639_WMT_HCI_EVT_CODE || frame[3] != 0x02u) {
        return XR_BT_ERR_PARSE;
    }
    uint8_t hci_plen = frame[2];
    if ((size_t)hci_plen + 3u != len) {
        return XR_BT_ERR_PARSE;
    }
    xr_bt_memzero(out, sizeof(*out));
    out->wmt_opcode = frame[4];
    out->wmt_len = xr_bt_le16(frame + 5u);
    if ((size_t)out->wmt_len + 7u > len) {
        return XR_BT_ERR_PARSE;
    }
    out->status = frame[7];
    if (len >= 9u) {
        out->sub_op = frame[8];
    }
    if (out->wmt_opcode == XR_MT6639_WMT_OP_UART && out->sub_op == 0x02u && len >= 13u) {
        out->u32_value = xr_bt_le32(frame + 9u);
    }
    return XR_BT_OK;
}

typedef struct XrMt6639PatchInfo {
    uint32_t section_count;
    uint32_t total_payload_bytes;
    bool     requires_connfem_after_type3;
    uint32_t connfem_inject_after_idx;
} XrMt6639PatchInfo;

static inline int xr_mt6639_bt_parse_patch_header(const uint8_t *img,
                                                  size_t img_len,
                                                  XrMt6639PatchInfo *out)
{
    const size_t min_base = XR_MT6639_PATCH_HDR_BYTES + XR_MT6639_PATCH_GLOBAL_BYTES;
    if (!img || !out || img_len < min_base) {
        return XR_BT_ERR_PATCH_BOUNDS;
    }
    xr_bt_memzero(out, sizeof(*out));

    uint32_t sec_num = xr_bt_le32(img + XR_MT6639_PATCH_HDR_BYTES + 4u);
    if (sec_num == 0u || sec_num > XR_MT6639_PATCH_MAX_SECTIONS) {
        return XR_BT_ERR_PATCH_BOUNDS;
    }
    size_t table_end = min_base + (size_t)sec_num * XR_MT6639_PATCH_SECMAP_BYTES;
    if (table_end > img_len) {
        return XR_BT_ERR_PATCH_BOUNDS;
    }

    uint64_t total_payload = 0ULL;
    for (uint32_t i = 0u; i < sec_num; ++i) {
        const uint8_t *sec = img + min_base + (size_t)i * XR_MT6639_PATCH_SECMAP_BYTES;
        uint32_t bin_type = xr_bt_le32(sec + 0u);
        uint32_t sec_off  = xr_bt_le32(sec + 4u);
        uint32_t sec_sz   = xr_bt_le32(sec + 8u);

        if ((uint64_t)sec_off < (uint64_t)table_end ||
            (uint64_t)sec_off > (uint64_t)img_len ||
            (uint64_t)sec_sz > ((uint64_t)img_len - (uint64_t)sec_off)) {
            return XR_BT_ERR_PATCH_BOUNDS;
        }
        total_payload += (uint64_t)sec_sz;
        if (bin_type == XR_MT6639_PATCH_TYPE_CONNFEM_TRIG && !out->requires_connfem_after_type3) {
            out->requires_connfem_after_type3 = true;
            out->connfem_inject_after_idx = i;
        }
    }

    out->section_count = sec_num;
    out->total_payload_bytes = (uint32_t)total_payload;
    return XR_BT_OK;
}

/* ============================================================================
 * 7. Single-Line `diag.bt` Formatter & 12-Case Freestanding Kernel Selftest
 * ============================================================================ */

static inline void xr_bt_append_str(char *out, size_t cap, size_t *pos, const char *s)
{
    if (!out || cap == 0u || !pos || !s) return;
    for (size_t i = 0u; s[i] != '\0' && (*pos + 1u) < cap; ++i) {
        char c = s[i];
        if (c == '\r' || c == '\n') continue;
        out[(*pos)++] = c;
    }
    out[*pos] = '\0';
}

static inline void xr_bt_append_u64(char *out, size_t cap, size_t *pos, uint64_t v)
{
    char rev[24];
    size_t n = 0u;
    if (!out || cap == 0u || !pos) return;
    if (v == 0ULL) {
        xr_bt_append_str(out, cap, pos, "0");
        return;
    }
    while (v > 0ULL && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10ULL));
        v /= 10ULL;
    }
    while (n > 0u && (*pos + 1u) < cap) {
        out[(*pos)++] = rev[--n];
    }
    out[*pos] = '\0';
}

static inline size_t xr_bt_format_diag_core(char *out,
                                            size_t cap,
                                            uint32_t selftest_ok,
                                            uint32_t knob_enable,
                                            uint32_t wifi_state,
                                            uint32_t ref_mask,
                                            uint32_t gpio114_writes,
                                            uint32_t gpio115_writes,
                                            uint32_t uart_ready,
                                            uint32_t oper_baud,
                                            uint32_t fault_latched)
{
    size_t pos = 0u;
    if (!out || cap == 0u) return 0u;
    out[0] = '\0';
    xr_bt_append_str(out, cap, &pos, "bt st=");
    xr_bt_append_u64(out, cap, &pos, selftest_ok);
    xr_bt_append_str(out, cap, &pos, " en=");
    xr_bt_append_u64(out, cap, &pos, knob_enable);
    xr_bt_append_str(out, cap, &pos, " wf=");
    xr_bt_append_u64(out, cap, &pos, wifi_state);
    xr_bt_append_str(out, cap, &pos, " ref=");
    xr_bt_append_u64(out, cap, &pos, ref_mask);
    xr_bt_append_str(out, cap, &pos, " g114w=");
    xr_bt_append_u64(out, cap, &pos, gpio114_writes);
    xr_bt_append_str(out, cap, &pos, " g115w=");
    xr_bt_append_u64(out, cap, &pos, gpio115_writes);
    xr_bt_append_str(out, cap, &pos, " uart=");
    xr_bt_append_u64(out, cap, &pos, uart_ready);
    xr_bt_append_str(out, cap, &pos, " baud=");
    xr_bt_append_u64(out, cap, &pos, oper_baud);
    xr_bt_append_str(out, cap, &pos, " flt=");
    xr_bt_append_u64(out, cap, &pos, fault_latched);
    return pos;
}

typedef struct XrBtStMock {
    uint32_t p114;
    uint32_t p115;
    uint32_t w114;
    uint32_t w115;
} XrBtStMock;

static inline bool xr_bt_st_gpio_set(void *ctx, uint16_t pin, bool high)
{
    XrBtStMock *m = (XrBtStMock *)ctx;
    if (!m) return false;
    if (pin == XR_PAD_GPIO_BT_RST)      { m->p114 = high ? 1u : 0u; m->w114++; return true; }
    if (pin == XR_PAD_GPIO_EP_PMIC_EN)  { m->p115 = high ? 1u : 0u; m->w115++; return true; }
    return true;
}

static inline bool xr_bt_st_gpio_rd(void *ctx, uint16_t pin, uint32_t *v)
{
    XrBtStMock *m = (XrBtStMock *)ctx;
    if (!m || !v) return false;
    if (pin == XR_PAD_GPIO_BT_RST)      { *v = m->p114; return true; }
    if (pin == XR_PAD_GPIO_EP_PMIC_EN)  { *v = m->p115; return true; }
    *v = 0u;
    return true;
}

/*
 * Deterministic 12-case freestanding self-test using caller-provided scratch
 * buffers so XNU kernel callers stay far below -Wframe-larger-than=2048.
 * Returns 0 with *passed_out == 12 on full pass.
 */
static inline int xr_bt_run_selftest_with_scratch(uint32_t *passed_out,
                                                  XrBtH4Parser *h4,
                                                  XrBtH4Frame *frame)
{
    uint32_t passed = 0u;
    XrConnv3Arbiter arb;
    XrConnv3HwOps cops;
    XrBtStMock cm;
    XrBtUartDivisor div;
    XrMt6639WmtEvent wev;
    uint8_t pkt[64];
    char diag[160];

    if (passed_out) *passed_out = 0u;
    if (!h4 || !frame) return -1;

    /* 1. DW GPIO hiword-masked DR0 encoding */
    {
        uint32_t off = 0u, val = 0u;
        if (xr_connv3_encode_dw_gpio_dr(XR_GPIO4_BIT_BT_RST, true, &off, &val) &&
            off == XR_GPIO_REG_DR0 && val == ((1u << 17u) | (1u << 1u))) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -1; }
    }

    /* 2. Coex C1: Wi-Fi BRINGING_UP blocks BT with ZERO GPIO writes */
    xr_bt_memzero(&cm, sizeof(cm));
    xr_bt_memzero(&cops, sizeof(cops));
    cops.ctx = &cm; cops.gpio_set_output = xr_bt_st_gpio_set; cops.gpio_read_pin = xr_bt_st_gpio_rd;
    xr_connv3_init(&arb, false);
    (void)xr_connv3_wifi_begin_bringup(&arb);
    if (xr_connv3_bt_acquire(&arb, &cops) == XR_CONNV3_ERR_WIFI_BRINGUP_BUSY &&
        cm.w114 == 0u && cm.w115 == 0u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -2; }

    /* 3. Coex C2: Wi-Fi ACTIVE -> BT attach/detach causes ZERO GPIO 114/115 writes */
    cm.p115 = 1u; cm.p114 = 1u;
    (void)xr_connv3_wifi_finish_bringup(&arb, true);
    if (xr_connv3_bt_acquire(&arb, &cops) == XR_CONNV3_OK &&
        arb.ref_count == 2u &&
        xr_connv3_bt_release(&arb, &cops) == XR_CONNV3_OK &&
        arb.ref_count == 1u && cm.w114 == 0u && cm.w115 == 0u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -3; }

    /* 4. Coex C4: Reset denied while Wi-Fi active with ZERO GPIO writes */
    if (xr_connv3_request_bt_reset(&arb, &cops, false) == XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE &&
        xr_connv3_request_bt_reset(&arb, &cops, true) == XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE &&
        cm.w114 == 0u && cm.w115 == 0u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -4; }

    /* 5. Coex C5: QEMU bypass & fault fail-closed */
    xr_connv3_init(&arb, true);
    if (xr_connv3_bt_acquire(&arb, &cops) == XR_CONNV3_ERR_QEMU_BYPASS &&
        cm.w114 == 0u && cm.w115 == 0u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -5; }

    /* 6. NS security fence strictly rejects >= 0x800 (e.g. PERI_CRG_PERICTRL2 0x9C0) */
    if (xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_W1S) &&
        xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_W1S) &&
        !xr_bt_offset_is_non_secure(0x0800u) &&
        !xr_bt_offset_is_non_secure(0x09C0u)) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -6; }

    /* 7. dwuart3 115200 & 12M divisors exact */
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 115200u, 4u, &div) == 0 &&
        div.quot == 129u && div.dlf == 8u &&
        xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 12000000u, 4u, &div) == 0 &&
        div.quot == 1u && div.dlf == 4u && div.actual_baud == 11937000u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -7; }

    /* 8. dwuart3 3M divisor DLF==16 carry fix */
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 3000000u, 4u, &div) == 0 &&
        div.quot == 5u && div.dlf == 0u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -8; }

    /* 9. WMT GETBAUD + CTSRTS + SETBAUD 12M encoders */
    if (xr_mt6639_bt_encode_wmt_getbaud(pkt, sizeof(pkt)) == 9 &&
        xr_mt6639_bt_encode_enable_ctsrts(pkt, sizeof(pkt)) == 48 &&
        xr_mt6639_bt_encode_wmt_setbaud(pkt, sizeof(pkt), 12000000u, XR_MT6639_WMT_FC_HW, false) == 14 &&
        pkt[11] == 0xB7u && pkt[12] == 0x40u && pkt[13] == 0x03u) {
        passed++;
    } else { if (passed_out) *passed_out = passed; return -9; }

    /* 10. H4 stream reassembler + WMT GETBAUD event decoder (with leading 0xFF/0x00 strip) */
    {
        static const uint8_t ev_bytes[] = {
            0xFFu, 0x00u,
            0x04u, 0xE4u, 0x0Au, 0x02u, 0x04u, 0x06u, 0x00u, 0x00u,
            0x02u, 0x00u, 0xC2u, 0x01u, 0x00u
        };
        int done = 0;
        xr_bt_h4_parser_init(h4);
        for (size_t i = 0u; i < sizeof(ev_bytes); ++i) {
            done = xr_bt_h4_parser_push_byte(h4, ev_bytes[i], frame);
        }
        if (done == 1 && h4->noise_bytes_stripped == 2u &&
            xr_mt6639_bt_parse_wmt_event(frame->data, frame->len, &wev) == 0 &&
            wev.u32_value == 115200u) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -10; }
    }

    /* 11. ROM Patch V2 header & CONNFEM type-3 trigger parser */
    {
        uint8_t img[32u + 64u + 64u + 16u];
        XrMt6639PatchInfo pi;
        xr_bt_memzero(img, sizeof(img));
        img[32u + 4u] = 1u;
        img[96u + 0u] = 3u;
        img[96u + 4u] = 160u;
        img[96u + 8u] = 16u;
        if (xr_mt6639_bt_parse_patch_header(img, sizeof(img), &pi) == 0 &&
            pi.requires_connfem_after_type3 && pi.total_payload_bytes == 16u) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -11; }
    }

    /* 12. Single-line diag.bt formatter (strictly no \r or \n) */
    {
        size_t n = xr_bt_format_diag_core(diag, sizeof(diag), 1u, 0u, 2u, 1u, 0u, 0u, 0u, 12000000u, 0u);
        bool clean = (n > 0u && n < sizeof(diag) && diag[n] == '\0');
        for (size_t i = 0u; i < n; ++i) {
            if (diag[i] == '\r' || diag[i] == '\n') clean = false;
        }
        if (clean) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -12; }
    }

    /* 13. PCIe1 0..3.5s pre-publish race fail-closed & 0x00FF0000 QEMU standby safety */
    {
        XrConnv3WifiState st_pre = xr_connv3_classify_pcie1_wifi_state(
            true, false, 0u, 0u, false, false, false, XR_CONNV3_WIFI_OFF);
        XrConnv3WifiState st_qemu = xr_connv3_classify_pcie1_wifi_state(
            true, false, XR_CONNV3_PCIE1_QEMU_STANDBY, 0u, false, false, false, XR_CONNV3_WIFI_OFF);
        XrConnv3WifiState st_rdy = xr_connv3_classify_pcie1_wifi_state(
            true, false, (XR_CONNV3_PCIE1_STAGE_READY << 16u), XR_CONNV3_PCIE1_MT6639_VID_DID,
            false, false, false, XR_CONNV3_WIFI_OFF);
        XrConnv3WifiState st_nopcie = xr_connv3_classify_pcie1_wifi_state(
            false, false, 0u, 0u, false, false, false, XR_CONNV3_WIFI_OFF);
        if (st_pre == XR_CONNV3_WIFI_BRINGING_UP &&
            st_qemu == XR_CONNV3_WIFI_OFF &&
            st_rdy == XR_CONNV3_WIFI_ACTIVE &&
            st_nopcie == XR_CONNV3_WIFI_OFF) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -13; }
    }

    /* 14. Real MT6639 WMT CONNFEM (0x55) wire layout (14 + 3*N + 12) + 251B cap */
    {
        static const XrMt6639ConnfemPin kPins[2] = {
            { 1u, 10u, 1u }, { 2u, 11u, 0u }
        };
        XrMt6639ConnfemConfig cfg;
        xr_bt_memzero(&cfg, sizeof(cfg));
        cfg.fem_id = 0x00330304u;
        cfg.bt_fem_id = 0x00440506u;
        cfg.pins = kPins;
        cfg.pin_count = 2u;
        cfg.bt_flag = XR_MT6639_CONNFEM_EPA_ELNA;
        cfg.bt_vid = 0x04u;
        cfg.bt_pid = 0x03u;
        cfg.fe_main_bt_share_lp2g = XR_MT6639_CONNFEM_LP2G_SHARE;

        XrMt6639ConnfemConfig cfg_over = cfg;
        cfg_over.pin_count = 78u; /* 18 + 3*78 = 252 > 251 -> must reject */

        int n = xr_mt6639_bt_encode_wmt_connfem(pkt, sizeof(pkt), &cfg);
        if (n == 32 &&
            pkt[3] == 28u && pkt[5] == XR_MT6639_WMT_OP_CONNFEM &&
            pkt[6] == 24u && pkt[7] == 0u && pkt[8] == 1u &&
            pkt[9] == 0x04u && pkt[12] == 0x00u && pkt[13] == 2u &&
            pkt[14] == 1u && pkt[15] == 10u && pkt[16] == 1u &&
            pkt[20] == 3u && pkt[21] == 0x04u && pkt[22] == 0x03u &&
            pkt[25] == XR_MT6639_CONNFEM_LP2G_SHARE &&
            pkt[28] == 0x06u && pkt[31] == 0x00u &&
            xr_mt6639_bt_encode_wmt_connfem(pkt, sizeof(pkt), &cfg_over) == XR_BT_ERR_ARG) {
            passed++;
        } else { if (passed_out) *passed_out = passed; return -14; }
    }

    if (passed_out) *passed_out = passed;
    return 0;
}

static inline int xr_bt_run_selftest(uint32_t *passed_out)
{
    XrBtH4Parser h4;
    XrBtH4Frame frame;
    return xr_bt_run_selftest_with_scratch(passed_out, &h4, &frame);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BT_UART_CORE_H */
