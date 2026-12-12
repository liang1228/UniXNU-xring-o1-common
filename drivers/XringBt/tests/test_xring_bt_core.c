/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_xring_bt_core.c — Host ASan/UBSan + Clang + Freestanding C11 TDD suite
 * for XringConnv3ArbiterCore.h and XringBtUartCore.h.
 *
 * Verified under:
 *   1. gcc   -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   2. clang -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined
 *   3. gcc   -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -nostdlib -c (nm -u == empty)
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdio.h>
#endif

#include "XringConnv3ArbiterCore.h"
#include "XringBtUartCore.h"

/* ============================================================================
 * Mock connv3 Hardware Platform (records every GPIO / clk32k transition)
 * ============================================================================ */

struct MockConnv3Hw {
    uint32_t pin_level[256];
    uint32_t pin_writes[256];
    uint32_t pin_input_pd_writes[256];
    uint32_t clk32k_on;
    uint32_t clk32k_writes;
    uint32_t delay_total_us;
    bool     fail_next_gpio;
    bool     fail_next_clk32k;
    bool     has_live_wifi_query;
    XrConnv3WifiState live_wifi_state;
};

static bool mock_gpio_set_output(void *ctx, uint16_t pad_gpio, bool high)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (!hw || pad_gpio >= 256u) {
        return false;
    }
    if (hw->fail_next_gpio) {
        hw->fail_next_gpio = false;
        return false;
    }
    hw->pin_level[pad_gpio] = high ? 1u : 0u;
    hw->pin_writes[pad_gpio]++;
    return true;
}

static bool mock_gpio_set_input_pd(void *ctx, uint16_t pad_gpio)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (!hw || pad_gpio >= 256u) {
        return false;
    }
    if (hw->fail_next_gpio) {
        hw->fail_next_gpio = false;
        return false;
    }
    hw->pin_level[pad_gpio] = 0u;
    hw->pin_input_pd_writes[pad_gpio]++;
    hw->pin_writes[pad_gpio]++;
    return true;
}

static bool mock_gpio_read_pin(void *ctx, uint16_t pad_gpio, uint32_t *out_val)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (!hw || !out_val || pad_gpio >= 256u) {
        return false;
    }
    *out_val = hw->pin_level[pad_gpio];
    return true;
}

static int mock_clk32k_set(void *ctx, bool enable)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (!hw) {
        return -1;
    }
    if (hw->fail_next_clk32k) {
        hw->fail_next_clk32k = false;
        return -1;
    }
    hw->clk32k_on = enable ? 1u : 0u;
    hw->clk32k_writes++;
    return 0;
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (hw) {
        hw->delay_total_us += us;
    }
}

static bool mock_query_wifi_state(void *ctx, XrConnv3WifiState *out_state)
{
    struct MockConnv3Hw *hw = (struct MockConnv3Hw *)ctx;
    if (!hw || !out_state || !hw->has_live_wifi_query) {
        return false;
    }
    *out_state = hw->live_wifi_state;
    return true;
}

static void init_mock_connv3_ops(struct MockConnv3Hw *hw, XrConnv3HwOps *ops)
{
    xr_bt_memzero(hw, sizeof(*hw));
    xr_bt_memzero(ops, sizeof(*ops));
    ops->ctx = hw;
    ops->gpio_set_output = mock_gpio_set_output;
    ops->gpio_set_input_pd = mock_gpio_set_input_pd;
    ops->gpio_read_pin = mock_gpio_read_pin;
    ops->clk32k_set = mock_clk32k_set;
    ops->delay_us = mock_delay_us;
    ops->query_wifi_state = mock_query_wifi_state;
}

/* ============================================================================
 * Mock dwuart3 / PERI_CRG / PERI_IOM / PERIR_IOC MMIO Bank
 * ============================================================================ */

struct MockUartHw {
    uint32_t crg_clkgt1;
    uint32_t crg_rst2;
    uint32_t iom[512];
    uint32_t ioc[512];
    uint32_t sec_trap_count;

    uint32_t uart_lcr;
    uint32_t uart_mcr;
    uint32_t uart_ier;
    uint32_t uart_fcr;
    uint32_t uart_dll;
    uint32_t uart_dlh;
    uint32_t uart_dlf;
    uint32_t uart_lsr;
    uint32_t uart_usr;
    uint32_t uart_iir;
    uint32_t uart_ucv;
    uint32_t uart_ctr;

    uint32_t busy_countdown;
    uint32_t usr_reads;
    uint32_t rbr_reads;
    uint32_t fcr_zero_writes;

    uint8_t  rx_fifo[128];
    uint32_t rx_head;
    uint32_t rx_tail;

    uint8_t  tx_log[256];
    uint32_t tx_len;
};

static uint32_t mock_crg_rd32(void *ctx, uint32_t off)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT) {
        u->sec_trap_count++;
        return 0xFFFFFFFFu;
    }
    if (off == XR_PERI_CRG_CLKGT1_RO) return u->crg_clkgt1;
    if (off == XR_PERI_CRG_RST2_RO)   return u->crg_rst2;
    return 0u;
}

static void mock_crg_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT) {
        u->sec_trap_count++;
        return;
    }
    if (off == XR_PERI_CRG_CLKGT1_W1S) u->crg_clkgt1 |= val;
    else if (off == XR_PERI_CRG_CLKGT1_W1C) u->crg_clkgt1 &= ~val;
    else if (off == XR_PERI_CRG_RST2_W1S) u->crg_rst2 |= val;
    else if (off == XR_PERI_CRG_RST2_W1C) u->crg_rst2 &= ~val;
}

static uint32_t mock_iom_rd32(void *ctx, uint32_t off)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT || (off & 3u) != 0u) {
        u->sec_trap_count++;
        return 0xFFFFFFFFu;
    }
    return u->iom[off >> 2u];
}

static void mock_iom_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT || (off & 3u) != 0u) {
        u->sec_trap_count++;
        return;
    }
    u->iom[off >> 2u] = val;
}

static uint32_t mock_ioc_rd32(void *ctx, uint32_t off)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT || (off & 3u) != 0u) {
        u->sec_trap_count++;
        return 0xFFFFFFFFu;
    }
    return u->ioc[off >> 2u];
}

static void mock_ioc_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if (off >= XR_BT_NS_REG_LIMIT || (off & 3u) != 0u) {
        u->sec_trap_count++;
        return;
    }
    u->ioc[off >> 2u] = val;
}

static uint32_t mock_uart_rd32(void *ctx, uint32_t off)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    /* Simulate PRJ-009 abort if clocks or reset are not released first! */
    if ((u->crg_clkgt1 & XR_PERI_CRG_UART3_CLK_MASK) != XR_PERI_CRG_UART3_CLK_MASK ||
        (u->crg_rst2 & XR_PERI_CRG_RST2_UART3_N) == 0u) {
        u->sec_trap_count++;
        return 0xFFFFFFFFu;
    }
    switch (off) {
    case XR_DW_UART_RBR:
        if ((u->uart_lcr & XR_DW_LCR_DLAB) != 0u) {
            return u->uart_dll;
        }
        u->rbr_reads++;
        if (u->rx_head != u->rx_tail) {
            uint8_t b = u->rx_fifo[u->rx_head];
            u->rx_head = (u->rx_head + 1u) % 128u;
            if (u->rx_head == u->rx_tail) {
                u->uart_lsr &= ~XR_DW_LSR_DR;
            }
            return (uint32_t)b;
        }
        return 0u;
    case XR_DW_UART_IER:
        return ((u->uart_lcr & XR_DW_LCR_DLAB) != 0u) ? u->uart_dlh : u->uart_ier;
    case XR_DW_UART_IIR:
        return u->uart_iir;
    case XR_DW_UART_LCR:
        return u->uart_lcr;
    case XR_DW_UART_MCR:
        return u->uart_mcr;
    case XR_DW_UART_LSR:
        return u->uart_lsr;
    case XR_DW_UART_USR:
        u->usr_reads++;
        if (u->busy_countdown > 0u) {
            u->busy_countdown--;
            return XR_DW_USR_BUSY;
        }
        if ((u->uart_iir & XR_DW_IIR_ID_MASK) == XR_DW_IIR_BUSY) {
            u->uart_iir = XR_DW_IIR_NO_INT;
        }
        return u->uart_usr;
    case XR_DW_UART_DLF:
        return u->uart_dlf;
    case XR_DW_UART_UCV:
        return u->uart_ucv;
    case XR_DW_UART_CTR:
        return u->uart_ctr;
    default:
        return 0u;
    }
}

static void mock_uart_wr32(void *ctx, uint32_t off, uint32_t val)
{
    struct MockUartHw *u = (struct MockUartHw *)ctx;
    if ((u->crg_clkgt1 & XR_PERI_CRG_UART3_CLK_MASK) != XR_PERI_CRG_UART3_CLK_MASK ||
        (u->crg_rst2 & XR_PERI_CRG_RST2_UART3_N) == 0u) {
        u->sec_trap_count++;
        return;
    }
    switch (off) {
    case XR_DW_UART_THR:
        if ((u->uart_lcr & XR_DW_LCR_DLAB) != 0u) {
            u->uart_dll = val & 0xFFu;
        } else if (u->tx_len < sizeof(u->tx_log)) {
            u->tx_log[u->tx_len++] = (uint8_t)(val & 0xFFu);
        }
        break;
    case XR_DW_UART_IER:
        if ((u->uart_lcr & XR_DW_LCR_DLAB) != 0u) {
            u->uart_dlh = val & 0xFFu;
        } else {
            u->uart_ier = val & 0xFFu;
        }
        break;
    case XR_DW_UART_FCR:
        u->uart_fcr = val & 0xFFu;
        if (val == 0u) {
            u->fcr_zero_writes++;
            if ((u->uart_iir & XR_DW_IIR_ID_MASK) == XR_DW_IIR_RX_TIMEOUT) {
                u->uart_iir = XR_DW_IIR_NO_INT;
            }
        }
        break;
    case XR_DW_UART_LCR:
        if (u->busy_countdown > 0u) {
            /* Ignore LCR writes while DW UART is busy (real DW quirk) */
            u->busy_countdown--;
            return;
        }
        u->uart_lcr = val & 0xFFu;
        break;
    case XR_DW_UART_MCR:
        u->uart_mcr = val & 0xFFu;
        break;
    case XR_DW_UART_DLF:
        u->uart_dlf = val & 0xFu;
        break;
    default:
        break;
    }
}

static void mock_uart_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static void init_mock_uart(struct MockUartHw *u, XrBtUartHwOps *ops)
{
    xr_bt_memzero(u, sizeof(*u));
    xr_bt_memzero(ops, sizeof(*ops));
    u->uart_lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT;
    u->uart_iir = XR_DW_IIR_NO_INT;
    u->uart_ucv = XR_DW_UART_UCV_403A;
    u->uart_ctr = XR_DW_UART_CTR_MAGIC;

    ops->ctx = u;
    ops->crg_read32 = mock_crg_rd32;
    ops->crg_write32 = mock_crg_wr32;
    ops->iom_read32 = mock_iom_rd32;
    ops->iom_write32 = mock_iom_wr32;
    ops->ioc_read32 = mock_ioc_rd32;
    ops->ioc_write32 = mock_ioc_wr32;
    ops->uart_read32 = mock_uart_rd32;
    ops->uart_write32 = mock_uart_wr32;
    ops->delay_us = mock_uart_delay_us;
}

static void mock_uart_push_rx(struct MockUartHw *u, const uint8_t *data, size_t len)
{
    for (size_t i = 0u; i < len; ++i) {
        u->rx_fifo[u->rx_tail] = data[i];
        u->rx_tail = (u->rx_tail + 1u) % 128u;
    }
    if (len > 0u) {
        u->uart_lsr |= XR_DW_LSR_DR;
    }
}

/* ============================================================================
 * Suite 1: connv3 Co-Existence Arbiter Invariants (HARD RED LINE)
 * ============================================================================ */

static int test_connv3_coex_invariants(void)
{
    struct MockConnv3Hw hw;
    XrConnv3HwOps ops;
    XrConnv3Arbiter arb;
    uint32_t reg_off = 0u, reg_val = 0u;

    /* 1. Verify DW GPIO hiword-masked DR0/DR1 encoding */
    if (!xr_connv3_encode_dw_gpio_dr(XR_GPIO4_BIT_BT_RST, true, &reg_off, &reg_val) ||
        reg_off != XR_GPIO_REG_DR0 || reg_val != ((1u << 17u) | (1u << 1u))) {
        return -101;
    }
    if (!xr_connv3_encode_dw_gpio_dr(XR_GPIO4_BIT_EP_PMIC_EN, false, &reg_off, &reg_val) ||
        reg_off != XR_GPIO_REG_DR0 || reg_val != (1u << 18u)) {
        return -102;
    }
    if (!xr_connv3_encode_dw_gpio_dr(18u, true, &reg_off, &reg_val) ||
        reg_off != XR_GPIO_REG_DR1 || reg_val != ((1u << 18u) | (1u << 2u))) {
        return -103;
    }

    /* 2. HARD RED LINE C1: Wi-Fi BRINGING_UP -> BT attach/reset denied, ZERO GPIO writes */
    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, false);
    if (xr_connv3_wifi_begin_bringup(&arb) != XR_CONNV3_OK) {
        return -104;
    }
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_WIFI_BRINGUP_BUSY) {
        return -105;
    }
    if (xr_connv3_request_bt_reset(&arb, &ops, false) != XR_CONNV3_ERR_WIFI_BRINGUP_BUSY) {
        return -106;
    }
    if (hw.pin_writes[113] != 0u || hw.pin_writes[114] != 0u ||
        hw.pin_writes[115] != 0u || hw.clk32k_writes != 0u ||
        arb.denied_while_wifi_bringup < 2u) {
        return -107;
    }

    /* 3. HARD RED LINE C2: Wi-Fi ACTIVE -> BT attach + detach + reset cause ZERO GPIO 113/114/115 glitches */
    hw.pin_level[115] = 1u; /* PMIC_EN already high from XringPcie.cpp */
    hw.pin_level[114] = 1u; /* BT_RST observed high */
    hw.pin_level[113] = 1u; /* WF_RST already high */
    hw.clk32k_on = 1u;
    if (xr_connv3_wifi_finish_bringup(&arb, true) != XR_CONNV3_OK ||
        arb.ref_mask != XR_CONNV3_CLIENT_WIFI || arb.ref_count != 1u) {
        return -108;
    }
    for (uint32_t cycle = 0u; cycle < 5u; ++cycle) {
        if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_OK) {
            return -109;
        }
        /* Idempotent second acquire */
        if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_OK) {
            return -110;
        }
        if (arb.ref_mask != (XR_CONNV3_CLIENT_WIFI | XR_CONNV3_CLIENT_BT) || arb.ref_count != 2u) {
            return -111;
        }
        /* Both subsys & whole-chip reset MUST be denied while Wi-Fi is active */
        if (xr_connv3_request_bt_reset(&arb, &ops, false) != XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE ||
            xr_connv3_request_bt_reset(&arb, &ops, true) != XR_CONNV3_ERR_RESET_DENIED_WIFI_ACTIVE) {
            return -112;
        }
        if (xr_connv3_bt_release(&arb, &ops) != XR_CONNV3_OK) {
            return -113;
        }
        if (arb.ref_mask != XR_CONNV3_CLIENT_WIFI || arb.ref_count != 1u) {
            return -114;
        }
    }
    if (hw.pin_writes[113] != 0u || hw.pin_writes[114] != 0u ||
        hw.pin_writes[115] != 0u || hw.clk32k_writes != 0u ||
        arb.gpio113_writes != 0u || arb.gpio114_writes != 0u ||
        arb.gpio115_writes != 0u || arb.clk32k_writes != 0u ||
        hw.pin_level[115] != 1u || hw.pin_level[113] != 1u) {
        return -115;
    }

    /* 4. Wi-Fi active with PMIC_EN unexpectedly low -> fail-closed without writing */
    hw.pin_level[115] = 0u;
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_PMIC_NOT_HIGH ||
        hw.pin_writes[114] != 0u || hw.pin_writes[115] != 0u) {
        return -116;
    }

    /* 5. HARD RED LINE C3: BT acquires first (Wi-Fi OFF -> 0->1 power-up),
     *    then Wi-Fi joins (1->2), then BT releases (2->1 -> ZERO drop of GPIO 114/115),
     *    then Wi-Fi releases (1->0 -> safe power-down). */
    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, false);
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_OK) {
        return -117;
    }
    if (hw.pin_level[115] != 1u || hw.pin_level[114] != 1u || hw.clk32k_on != 1u ||
        hw.pin_writes[115] != 1u || hw.pin_writes[114] != 1u || hw.clk32k_writes != 1u ||
        hw.delay_total_us < (XR_CONNV3_PMIC_EN_SETTLE_US + XR_CONNV3_BT_RST_SETTLE_US)) {
        return -118;
    }
    xr_connv3_sync_external_wifi(&arb, XR_CONNV3_WIFI_ACTIVE);
    if (arb.ref_count != 2u) {
        return -119;
    }
    if (xr_connv3_bt_release(&arb, &ops) != XR_CONNV3_OK) {
        return -120;
    }
    /* GPIO 114/115 and clk32k MUST stay untouched when BT leaves while Wi-Fi holds ref */
    if (hw.pin_level[115] != 1u || hw.pin_level[114] != 1u || hw.clk32k_on != 1u ||
        hw.pin_writes[115] != 1u || hw.pin_writes[114] != 1u || hw.clk32k_writes != 1u) {
        return -121;
    }
    /* Now Wi-Fi releases -> last ref (1->0) drops rails cleanly */
    if (xr_connv3_wifi_release(&arb, &ops) != XR_CONNV3_OK ||
        arb.ref_count != 0u || hw.pin_level[115] != 0u || hw.pin_level[114] != 0u || hw.clk32k_on != 0u) {
        return -122;
    }

    /* 6. HARD RED LINE C5: QEMU bypass & Fault latch cause ZERO hardware writes */
    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, true /* is_qemu */);
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_QEMU_BYPASS ||
        hw.pin_writes[114] != 0u || hw.pin_writes[115] != 0u || hw.clk32k_writes != 0u) {
        return -123;
    }

    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, false);
    hw.pin_level[115] = 1u;
    hw.pin_level[114] = 1u;
    xr_connv3_sync_external_wifi(&arb, XR_CONNV3_WIFI_ACTIVE);
    xr_connv3_trip_fault(&arb, -42);
    if (!arb.fault_latched || xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_FAULT_LATCHED ||
        hw.pin_writes[114] != 0u || hw.pin_writes[115] != 0u || hw.pin_level[115] != 1u) {
        return -124;
    }

    /* 7. Live query_wifi_state preemption + standalone clk32k failure rollback */
    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, false);
    hw.has_live_wifi_query = true;
    hw.live_wifi_state = XR_CONNV3_WIFI_BRINGING_UP;
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_WIFI_BRINGUP_BUSY ||
        hw.pin_writes[114] != 0u || hw.pin_writes[115] != 0u) {
        return -125;
    }
    hw.live_wifi_state = XR_CONNV3_WIFI_ACTIVE;
    hw.pin_level[115] = 1u;
    hw.pin_level[114] = 1u;
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_OK ||
        hw.pin_writes[114] != 0u || hw.pin_writes[115] != 0u) {
        return -126;
    }

    init_mock_connv3_ops(&hw, &ops);
    xr_connv3_init(&arb, false);
    hw.fail_next_clk32k = true;
    if (xr_connv3_bt_acquire(&arb, &ops) != XR_CONNV3_ERR_HW_OP_FAILED ||
        !arb.fault_latched || arb.ref_count != 0u ||
        hw.pin_level[114] != 0u || hw.pin_level[115] != 0u) {
        return -127;
    }

    /* 8. PCIe1 0..3.5s+ pre-publish coex race + 0x00FF0000 QEMU standby classification */
    if (xr_connv3_classify_pcie1_wifi_state(true, false, 0u, 0u, false, false, false, XR_CONNV3_WIFI_OFF)
            != XR_CONNV3_WIFI_BRINGING_UP) {
        return -128;
    }
    if (xr_connv3_classify_pcie1_wifi_state(false, false, 0u, 0u, false, false, false, XR_CONNV3_WIFI_OFF)
            != XR_CONNV3_WIFI_OFF) {
        return -129;
    }
    if (xr_connv3_classify_pcie1_wifi_state(true, false, XR_CONNV3_PCIE1_QEMU_STANDBY, 0u, true, true, true, XR_CONNV3_WIFI_ACTIVE)
            != XR_CONNV3_WIFI_OFF) {
        return -130;
    }
    if (xr_connv3_classify_pcie1_wifi_state(true, true, (7u << 16u), XR_CONNV3_PCIE1_MT6639_VID_DID, true, true, true, XR_CONNV3_WIFI_ACTIVE)
            != XR_CONNV3_WIFI_OFF) {
        return -131;
    }
    if (xr_connv3_classify_pcie1_wifi_state(true, false, (7u << 16u), XR_CONNV3_PCIE1_MT6639_VID_DID, false, false, false, XR_CONNV3_WIFI_OFF)
            != XR_CONNV3_WIFI_ACTIVE) {
        return -132;
    }
    if (xr_connv3_classify_pcie1_wifi_state(true, false, (3u << 16u) | 0xFFFDu, 0u, false, false, false, XR_CONNV3_WIFI_OFF)
            != XR_CONNV3_WIFI_BRINGING_UP) {
        return -133;
    }
    if (xr_connv3_classify_pcie1_wifi_state(true, false, 0x0000FFFFu, 0u, false, false, false, XR_CONNV3_WIFI_BRINGING_UP)
            != XR_CONNV3_WIFI_OFF) {
        return -134;
    }
    if (xr_connv3_classify_pcie1_wifi_state(false, false, 0u, 0u, true, true, true, XR_CONNV3_WIFI_OFF)
            != XR_CONNV3_WIFI_ACTIVE) {
        return -135;
    }
    return 0;
}

/* ============================================================================
 * Suite 2: dwuart3@EC118000 NS CRG, Pinmux, Divisors, Quirks & IRQ Engine
 * ============================================================================ */

static int test_dwuart3_engine(void)
{
    struct MockUartHw u;
    XrBtUartHwOps ops;
    XrBtUartDivisor div;
    XrBtUartIrqStats istats;
    uint8_t rx_buf[64];

    /* 1. Strict NS security fence (< 0x800): reject PERI_CRG_PERICTRL2 = 0x09C0 */
    if (!xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_IOM_GPIO131_OFF) ||
        xr_bt_offset_is_non_secure(0x0800u) ||
        xr_bt_offset_is_non_secure(0x09C0u)) {
        return -201;
    }

    /* 2. Exact divisor math across 115200, 921600, 3M (DLF carry!), 4M, 12M */
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 115200u, 4u, &div) != 0 ||
        div.quot != 129u || div.dlf != 8u || div.abs_err_ppm >= 500u) {
        return -202;
    }
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 921600u, 4u, &div) != 0 ||
        div.quot != 16u || div.dlf != 3u || div.abs_err_ppm >= 500u) {
        return -203;
    }
    /* 3,000,000 baud @ 238.74 MHz: raw dlf rounds to 16 -> MUST carry into quot=5, dlf=0 */
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 3000000u, 4u, &div) != 0 ||
        div.quot != 5u || div.dlf != 0u || div.abs_err_ppm >= 10000u) {
        return -204;
    }
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 4000000u, 4u, &div) != 0 ||
        div.quot != 3u || div.dlf != 12u || div.abs_err_ppm >= 10000u) {
        return -205;
    }
    if (xr_bt_uart_calc_divisor(XR_BT_UART_CLK_HZ, 12000000u, 4u, &div) != 0 ||
        div.quot != 1u || div.dlf != 4u || div.actual_baud != 11937000u || div.abs_err_ppm >= 10000u) {
        return -206;
    }

    /* 3. Enable clocks + reset BEFORE touching UART MMIO (anti-PRJ-009) */
    init_mock_uart(&u, &ops);
    if (xr_bt_uart_enable_clks_and_reset(&ops) != 0 || u.sec_trap_count != 0u ||
        (u.crg_clkgt1 & XR_PERI_CRG_UART3_CLK_MASK) != XR_PERI_CRG_UART3_CLK_MASK ||
        (u.crg_rst2 & XR_PERI_CRG_RST2_UART3_N) == 0u) {
        return -207;
    }

    /* 4. Two-phase pinmux (pre-reset: TXD/CTS/RTS only; post-reset: add RXD pull-up) */
    if (xr_bt_uart_config_pinmux(&ops, false) != 0 || u.sec_trap_count != 0u) {
        return -208;
    }
    if ((u.iom[XR_PERI_IOM_GPIO128_OFF >> 2u] & 7u) != XR_UART3_4_MUX_FUNC ||
        (u.iom[XR_PERI_IOM_GPIO130_OFF >> 2u] & 7u) != XR_UART3_4_MUX_FUNC ||
        (u.iom[XR_PERI_IOM_GPIO131_OFF >> 2u] & 7u) != XR_UART3_4_MUX_FUNC ||
        (u.iom[XR_PERI_IOM_GPIO129_OFF >> 2u] & 7u) != 0u) { /* RXD NOT muxed yet */
        return -209;
    }
    if (xr_bt_uart_config_pinmux(&ops, true) != 0 || u.sec_trap_count != 0u) {
        return -210;
    }
    if ((u.iom[XR_PERI_IOM_GPIO129_OFF >> 2u] & 7u) != XR_UART3_4_MUX_FUNC ||
        (u.ioc[XR_PERIR_IOC_GPIO129_OFF >> 2u] & XR_IOC_CFG_PULL_MASK) != XR_IOC_CFG_PULL_UP ||
        (u.ioc[XR_PERIR_IOC_GPIO130_OFF >> 2u] & XR_IOC_CFG_PULL_MASK) != XR_IOC_CFG_PULL_DOWN) {
        return -211;
    }

    /* 5. Baud programming + DW LCR busy-retry + AFCE/RTS flow control */
    u.busy_countdown = 2u;
    if (xr_bt_uart_set_baud_and_line(&ops, XR_BT_UART_CLK_HZ, 12000000u, true) != 0) {
        return -212;
    }
    if (u.uart_dll != 1u || u.uart_dlh != 0u || u.uart_dlf != 4u ||
        u.uart_lcr != XR_DW_LCR_8N1 ||
        (u.uart_mcr & (XR_DW_MCR_RTS | XR_DW_MCR_AFCE)) != (XR_DW_MCR_RTS | XR_DW_MCR_AFCE)) {
        return -213;
    }

    /* 6. IRQ quirks: IIR_BUSY clears via USR read; spurious RX_TIMEOUT clears via FCR=0 + dummy RBR */
    xr_bt_memzero(&istats, sizeof(istats));
    u.uart_iir = XR_DW_IIR_BUSY;
    if (xr_bt_uart_handle_irq(&ops, rx_buf, sizeof(rx_buf), &istats) != 0 ||
        istats.busy_clears != 1u || u.usr_reads == 0u) {
        return -214;
    }
    u.uart_iir = XR_DW_IIR_RX_TIMEOUT;
    u.uart_lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT; /* LSR_DR == 0 => spurious */
    if (xr_bt_uart_handle_irq(&ops, rx_buf, sizeof(rx_buf), &istats) != 0 ||
        istats.spurious_rx_timeouts != 1u || u.fcr_zero_writes != 1u || u.rbr_reads != 1u) {
        return -215;
    }

    /* 7. Normal RX drain & LSR == 0xFF dead-bus guard */
    {
        static const uint8_t sample[] = { 0x04u, 0x0Eu, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u };
        mock_uart_push_rx(&u, sample, sizeof(sample));
        u.uart_iir = XR_DW_IIR_RDI;
        int got = xr_bt_uart_handle_irq(&ops, rx_buf, sizeof(rx_buf), &istats);
        if (got != (int)sizeof(sample) || rx_buf[0] != 0x04u || rx_buf[5] != 0x0Cu) {
            return -216;
        }
    }
    u.uart_iir = XR_DW_IIR_RDI;
    u.uart_lsr = 0xFFu;
    if (xr_bt_uart_handle_irq(&ops, rx_buf, sizeof(rx_buf), &istats) != XR_BT_ERR_DEAD_BUS ||
        istats.dead_bus_aborts != 1u) {
        return -217;
    }

    /* 8. Polled TX: normal transmit, timeout when THRE==0, and dead-bus LSR==0xFF */
    {
        static const uint8_t tx_sample[] = { 0x01u, 0x03u, 0x0Cu, 0x00u };
        u.uart_lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT;
        u.tx_len = 0u;
        if (xr_bt_uart_tx_poll(&ops, tx_sample, sizeof(tx_sample), 16u) != XR_BT_OK ||
            u.tx_len != 4u || u.tx_log[0] != 0x01u || u.tx_log[2] != 0x0Cu) {
            return -218;
        }
        u.uart_lsr = 0u; /* THRE clear */
        if (xr_bt_uart_tx_poll(&ops, tx_sample, 1u, 8u) != XR_BT_ERR_TX_TIMEOUT) {
            return -219;
        }
        u.uart_lsr = 0xFFu;
        if (xr_bt_uart_tx_poll(&ops, tx_sample, 1u, 8u) != XR_BT_ERR_DEAD_BUS) {
            return -220;
        }
    }
    return 0;
}

/* ============================================================================
 * Suite 3: MT6639 WMT Encoders, H4/RHW Reassembler, Patch V2 & Bring-Up SM
 * ============================================================================ */

static int test_mt6639_wmt_h4_and_patch(void)
{
    uint8_t buf[64];
    int n;

    /* 1. WMT GETBAUD exact wire bytes */
    n = xr_mt6639_bt_encode_wmt_getbaud(buf, sizeof(buf));
    if (n != 9 || buf[0] != 0x01u || buf[1] != 0x6Fu || buf[2] != 0xFCu ||
        buf[3] != 0x05u || buf[5] != 0x04u || buf[8] != 0x02u) {
        return -301;
    }

    /* 2. Chip CTS/RTS CR enable exact 48B wire frame */
    n = xr_mt6639_bt_encode_enable_ctsrts(buf, sizeof(buf));
    if (n != 48 || buf[0] != 0x01u || buf[3] != 0x2Cu || buf[5] != 0x08u ||
        buf[12] != 0x10u || buf[15] != 0x80u || buf[24] != 0x34u || buf[36] != 0x44u) {
        return -302;
    }

    /* 3. WMT SETBAUD 12 Mbps HW FC pre-DL (flags=0x03) and post-DL (flags=0x01) */
    n = xr_mt6639_bt_encode_wmt_setbaud(buf, sizeof(buf), 12000000u, XR_MT6639_WMT_FC_HW, false);
    if (n != 14 || buf[0] != 0x01u || buf[3] != 0x0Au || buf[8] != 0x01u ||
        buf[9] != 0x00u || buf[10] != 0x1Bu || buf[11] != 0xB7u ||
        buf[12] != 0x40u || buf[13] != 0x03u) {
        return -303;
    }
    n = xr_mt6639_bt_encode_wmt_setbaud(buf, sizeof(buf), 12000000u, XR_MT6639_WMT_FC_HW, true);
    if (n != 14 || buf[13] != 0x01u) {
        return -304;
    }

    /* 4. WMT Power On/Off and FW-own Sleep/Driver-own Wakeup */
    n = xr_mt6639_bt_encode_wmt_power(buf, sizeof(buf), true);
    if (n != 10 || buf[5] != 0x06u || buf[9] != 0x01u) {
        return -305;
    }
    n = xr_mt6639_bt_encode_wmt_sleep(buf, sizeof(buf), true);
    if (n != 10 || buf[5] != 0x03u || buf[8] != 0x01u || buf[9] != 0x01u) {
        return -306;
    }

    /* 5. H4 + RHW stream reassembler: strips leading 0xFF/0x00 noise, parses fragmented EVT + RHW */
    {
        XrBtH4Parser p;
        XrBtH4Frame frame;
        XrMt6639WmtEvent ev;
        static const uint8_t stream[] = {
            0xFFu, 0xFFu, 0x00u,                                     /* leading wake/noise */
            0x04u, 0xE4u, 0x0Au, 0x02u, 0x04u, 0x06u, 0x00u, 0x00u,
            0x02u, 0x00u, 0xC2u, 0x01u, 0x00u,                       /* WMT GETBAUD = 115200 */
            0x00u, 0xFFu,                                            /* inter-frame noise */
            0x41u, 0x00u, 0x00u, 0x08u, 0x00u,                       /* RHW read response (8B payload) */
            0xCCu, 0x21u, 0x21u, 0x02u, 0x78u, 0x56u, 0x34u, 0x12u
        };
        xr_bt_h4_parser_init(&p);
        uint32_t frames = 0u;
        bool got_getbaud = false;
        bool got_rhw = false;
        for (size_t i = 0u; i < sizeof(stream); ++i) {
            int r = xr_bt_h4_parser_push_byte(&p, stream[i], &frame);
            if (r < 0) {
                return -307;
            }
            if (r == 1) {
                frames++;
                if (frame.pkt_type == XR_H4_PKT_EVT) {
                    if (xr_mt6639_bt_parse_wmt_event(frame.data, frame.len, &ev) == 0 &&
                        ev.wmt_opcode == XR_MT6639_WMT_OP_UART &&
                        ev.status == 0u && ev.u32_value == 115200u) {
                        got_getbaud = true;
                    }
                } else if (frame.pkt_type == XR_H4_PKT_RHW_RD && frame.len == 13u) {
                    got_rhw = true;
                }
            }
        }
        if (frames != 2u || !got_getbaud || !got_rhw || p.noise_bytes_stripped != 5u) {
            return -308;
        }
    }

    /* 6. ROM Patch V2 binary parser: valid 2-section (0x00000003 triggers CONNFEM) + OOB rejection */
    {
        uint8_t img[32u + 64u + 2u * 64u + 32u];
        XrMt6639PatchInfo pinfo;
        xr_bt_memzero(img, sizeof(img));
        /* Global descr at offset 32: section_num = 2 at +4 */
        img[32u + 4u] = 2u;
        /* Section 0 at offset 96: bin_type = 0x3 at +0, sec_offset = 224 at +4, sec_size = 16 at +8 */
        img[96u + 0u] = 0x03u;
        img[96u + 4u] = 224u;
        img[96u + 8u] = 16u;
        /* Section 1 at offset 160: bin_type = 0x0 at +0, sec_offset = 240 at +4, sec_size = 16 at +8 */
        img[160u + 0u] = 0x00u;
        img[160u + 4u] = 240u;
        img[160u + 8u] = 16u;
        if (xr_mt6639_bt_parse_patch_header(img, sizeof(img), &pinfo) != 0 ||
            pinfo.section_count != 2u || !pinfo.requires_connfem_after_type3 ||
            pinfo.connfem_inject_after_idx != 0u || pinfo.total_payload_bytes != 32u) {
            return -309;
        }
        /* Overflow / OOB section offset MUST be rejected */
        img[160u + 8u] = 0xFFu;
        if (xr_mt6639_bt_parse_patch_header(img, sizeof(img), &pinfo) == 0) {
            return -310;
        }
        /* 32-bit wraparound sec_off + sec_sz MUST be rejected */
        img[160u + 4u] = 0xF0u; img[160u + 5u] = 0xFFu; img[160u + 6u] = 0xFFu; img[160u + 7u] = 0xFFu;
        img[160u + 8u] = 0x20u;
        if (xr_mt6639_bt_parse_patch_header(img, sizeof(img), &pinfo) == 0) {
            return -311;
        }
    }

    /* 7. Real MT6639 CONNFEM (0x55) wire format & Patch Sema encoders + H4 error recovery */
    n = xr_mt6639_bt_encode_wmt_patch_sema(buf, sizeof(buf));
    if (n != 9 || buf[5] != XR_MT6639_WMT_OP_PATCH) {
        return -312;
    }
    {
        static const XrMt6639ConnfemPin kPins[2] = {
            { 0x05u, 0x0Au, 0x01u },
            { 0x06u, 0x0Bu, 0x00u }
        };
        XrMt6639ConnfemConfig cfg;
        xr_bt_memzero(&cfg, sizeof(cfg));
        /* bt_vid==0 && bt_pid==0 -> returns 0 (disabled / skip TX) */
        if (xr_mt6639_bt_encode_wmt_connfem(buf, sizeof(buf), &cfg) != 0) {
            return -313;
        }
        /* Valid 2-pin MT6639 WMT 0x55 frame: 14 + 3*2 + 12 = 32 bytes */
        cfg.fem_id = 0x00330304u;
        cfg.bt_fem_id = 0x11223344u;
        cfg.pins = kPins;
        cfg.pin_count = 2u;
        cfg.bt_flag = XR_MT6639_CONNFEM_EPA_ELNA;
        cfg.bt_vid = 0x04u;
        cfg.bt_pid = 0x03u;
        cfg.rxmode = 0x01u;
        cfg.fe_ant_cnt = 0x02u;
        cfg.fe_main_bt_share_lp2g = XR_MT6639_CONNFEM_LP2G_SHARE;
        cfg.fe_conn_spdt = 0x07u;
        cfg.fe_reserved = 0x09u;

        static const uint8_t kExpectConnfem[32] = {
            0x01u, 0x6Fu, 0xFCu, 28u,   0x01u, 0x55u, 24u,   0x00u,
            0x01u, 0x04u, 0x03u, 0x33u, 0x00u, 0x02u,
            0x05u, 0x0Au, 0x01u, 0x06u, 0x0Bu, 0x00u,
            0x03u, 0x04u, 0x03u, 0x01u, 0x02u, 0x80u, 0x07u, 0x09u,
            0x44u, 0x33u, 0x22u, 0x11u
        };
        n = xr_mt6639_bt_encode_wmt_connfem(buf, sizeof(buf), &cfg);
        if (n != 32) {
            return -313;
        }
        for (size_t i = 0u; i < sizeof(kExpectConnfem); ++i) {
            if (buf[i] != kExpectConnfem[i]) {
                return -313;
            }
        }
        /* Buffer too small rejected */
        if (xr_mt6639_bt_encode_wmt_connfem(buf, 31u, &cfg) != XR_BT_ERR_BUF_SMALL) {
            return -316;
        }
        /* NULL pins with pin_count > 0 rejected */
        cfg.pins = NULL;
        if (xr_mt6639_bt_encode_wmt_connfem(buf, sizeof(buf), &cfg) != XR_BT_ERR_ARG) {
            return -317;
        }
        /* Max pin_count == 77 (wmt_len = 249 <= 251, cmd_len = 257) succeeds; 78 (wmt_len = 252 > 251) rejected */
        XrMt6639ConnfemPin max_pins[78];
        uint8_t big_buf[264];
        xr_bt_memzero(max_pins, sizeof(max_pins));
        cfg.pins = max_pins;
        cfg.pin_count = 77u;
        n = xr_mt6639_bt_encode_wmt_connfem(big_buf, sizeof(big_buf), &cfg);
        if (n != 257 || big_buf[3] != 253u || big_buf[6] != 249u || big_buf[7] != 0u) {
            return -318;
        }
        cfg.pin_count = 78u;
        if (xr_mt6639_bt_encode_wmt_connfem(big_buf, sizeof(big_buf), &cfg) != XR_BT_ERR_ARG) {
            return -319;
        }
    }
    {
        XrBtH4Parser p;
        XrBtH4Frame frame;
        XrMt6639WmtEvent ev;
        /* Unknown byte 0x99 -> oversized ACL (len 2000) -> valid ISO(2B) -> valid WMT Power retry (status=2) */
        static const uint8_t edge_stream[] = {
            0x99u,
            0x02u, 0x01u, 0x00u, 0xD0u, 0x07u,                       /* ACL len=2000 > MAX -> reset */
            0x05u, 0x02u, 0x00u, 0x02u, 0xC0u, 0xAAu, 0xBBu,         /* ISO len=(0xC002 & 0x3FFF)=2 */
            0x04u, 0xE4u, 0x05u, 0x02u, 0x06u, 0x01u, 0x00u, 0x02u   /* WMT Power status=2 (retry) */
        };
        xr_bt_h4_parser_init(&p);
        bool got_iso = false;
        bool got_pwr_retry = false;
        for (size_t i = 0u; i < sizeof(edge_stream); ++i) {
            int r = xr_bt_h4_parser_push_byte(&p, edge_stream[i], &frame);
            if (r < 0) return -314;
            if (r == 1) {
                if (frame.pkt_type == XR_H4_PKT_ISO && frame.len == 7u &&
                    frame.data[5] == 0xAAu && frame.data[6] == 0xBBu) {
                    got_iso = true;
                } else if (frame.pkt_type == XR_H4_PKT_EVT &&
                           xr_mt6639_bt_parse_wmt_event(frame.data, frame.len, &ev) == 0 &&
                           ev.wmt_opcode == XR_MT6639_WMT_OP_POWER && ev.status == 2u) {
                    got_pwr_retry = true;
                }
            }
        }
        if (!got_iso || !got_pwr_retry || p.malformed_resets != 2u) {
            return -315;
        }
    }
    return 0;
}

static int test_selftest_and_diag(void)
{
    uint32_t passed = 0u;
    char diag[256];
    size_t n;

    if (xr_bt_run_selftest(&passed) != 0 || passed != XR_BT_SELFTEST_EXPECTED_COUNT) {
        return -401;
    }

    n = xr_bt_format_diag_core(diag, sizeof(diag), 1u, 0u, 2u, 1u, 0u, 0u, 0u, 12000000u, 0u);
    if (n == 0u || n >= sizeof(diag) || diag[n] != '\0') {
        return -402;
    }
    for (size_t i = 0u; i < n; ++i) {
        if (diag[i] == '\r' || diag[i] == '\n') {
            return -403;
        }
    }
    return 0;
}

int xring_bt_host_tdd_entry(void)
{
    if (test_connv3_coex_invariants() != 0) return 11;
    if (test_dwuart3_engine() != 0)         return 12;
    if (test_mt6639_wmt_h4_and_patch() != 0) return 13;
    if (test_selftest_and_diag() != 0)      return 14;
    return 0;
}

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
int main(void)
{
    uint32_t passed = 0u;
    int st_rc = xr_bt_run_selftest(&passed);
    int all_rc = xring_bt_host_tdd_entry();
    printf("[TDD][driver-bt] selftest=%u/%u (rc=%d) full_suite_rc=%d\n",
           passed, (unsigned)XR_BT_SELFTEST_EXPECTED_COUNT, st_rc, all_rc);
    return (st_rc == 0 && passed == XR_BT_SELFTEST_EXPECTED_COUNT && all_rc == 0) ? 0 : 1;
}
#endif
