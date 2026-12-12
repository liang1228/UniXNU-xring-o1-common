// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * test_xring_usbhost_core.c — Host ASan/UBSan TDD Suite for XringUsbHostCore.h
 *
 * Explicitly verifies:
 *   - SC660X TCPCI v1.0 CC/DRP decode (Sink Rp, Source Rd normal/flip, Ra/Ra, Rd/Rd)
 *   - Hard 8-condition VBUS-collision safety interlocks (NO boost on external VBUS,
 *     Rp attached, FastCharge active, vbusp HV isolated, OCP/OVP fault, usb.host=0,
 *     or missing Rd; ordered GPIO enable/cut & fault lockout)
 *   - PTN3222 Host vs Device 5-register tuning tables & mode classification
 *   - HL7603 & FSA4480/HL5281 read-only probe decoders
 *   - DWC_usb31 v2.00a Device <-> Host switch (O81A Gen1/REFCLKPER/TCA quirks,
 *     ZERO GUSB2PHYCFG0.PHYSOFTRST pulses!) and clean revert
 *   - xHCI v1.20 capability decode, non-coherent 64-bit DMA ring/TRB/Link wrap,
 *     Event Ring CCS/ERDP EHB handling, and PORTSC RW1C preservation
 *   - Built-in 12/12 in-kernel selftest & zero-heap diag.usbhost formatter
 */
#include "XringUsbHostCore.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t dwc3_regs[0x10000 / 4];
    uint32_t sctrl_regs[0x1000 / 4];
    uint32_t tca_regs[0x100 / 4];
    uint32_t combophy_regs[0x1000 / 4];
    uint8_t  i2c6_tcpc[256];
    uint8_t  i2c6_hl7603[256];
    uint8_t  i2c12_ptn[256];
    uint8_t  i2c13_fsa[256];
    uint8_t  gpio_val[8][32];
    uint32_t gpio_write_log[64];
    uint32_t gpio_write_cnt;
    uint32_t physoftrst_writes;
    uint32_t dma_sync_dev_cnt;
    uint32_t dma_sync_cpu_cnt;
    uint32_t db_ring_cnt;
    uint32_t last_db_slot;
    uint32_t last_db_val;
    uint32_t delay_total_us;
    uint32_t hcrst_polls_left;
    uint32_t halt_polls_left;
    uint32_t devhlt_polls_left;
    bool     tcpc_present;
    bool     ptn_present;
    bool     hl7603_present;
    bool     fsa_present;
    uint8_t  tcpc_last_cmd;
    uint32_t tcpc_write_cnt;
    uint32_t ptn_write_cnt;
    uint8_t  vbus_fault_on_enable;
} MockUsbHostHw;

static uint32_t mock_mmio_rd(void *ctx, XringUsbHostBlock blk, uint32_t off)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (blk == XR_USBH_BLK_DWC3 && (off + 4u) <= sizeof(hw->dwc3_regs)) {
        if (off == XR_USBH_DWC3_DSTS && hw->devhlt_polls_left > 0u) {
            hw->devhlt_polls_left--;
            if (hw->devhlt_polls_left == 0u) {
                hw->dwc3_regs[off / 4u] |= XR_USBH_DWC3_DSTS_DEVCTRLHLT;
            }
        }
        uint32_t caplen = hw->dwc3_regs[XR_XHCI_CAP_CAPLENGTH / 4u] & 0xFFu;
        if (caplen >= 0x20u) {
            if (off == (caplen + XR_XHCI_OP_USBCMD) && hw->hcrst_polls_left > 0u) {
                hw->hcrst_polls_left--;
                if (hw->hcrst_polls_left == 0u) {
                    hw->dwc3_regs[off / 4u] &= ~XR_XHCI_USBCMD_HCRST;
                    hw->dwc3_regs[(caplen + XR_XHCI_OP_USBSTS) / 4u] &= ~XR_XHCI_USBSTS_CNR;
                }
            }
            if (off == (caplen + XR_XHCI_OP_USBSTS) && hw->halt_polls_left > 0u) {
                hw->halt_polls_left--;
                if (hw->halt_polls_left == 0u) {
                    hw->dwc3_regs[off / 4u] |= XR_XHCI_USBSTS_HCH;
                }
            }
        }
        return hw->dwc3_regs[off / 4u];
    }
    if (blk == XR_USBH_BLK_USB_SCTRL && (off + 4u) <= sizeof(hw->sctrl_regs)) {
        return hw->sctrl_regs[off / 4u];
    }
    if (blk == XR_USBH_BLK_COMBOPHY_TCA && (off + 4u) <= sizeof(hw->tca_regs)) {
        return hw->tca_regs[off / 4u];
    }
    if (blk == XR_USBH_BLK_COMBOPHY_APB && (off + 4u) <= sizeof(hw->combophy_regs)) {
        return hw->combophy_regs[off / 4u];
    }
    return 0u;
}

static void mock_mmio_wr(void *ctx, XringUsbHostBlock blk, uint32_t off, uint32_t val)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (blk == XR_USBH_BLK_DWC3 && (off + 4u) <= sizeof(hw->dwc3_regs)) {
        if (off == XR_USBH_DWC3_GUSB2PHYCFG0 && (val & XR_USBH_DWC3_GUSB2PHYCFG_PHYSOFTRST) != 0u) {
            hw->physoftrst_writes++;
        }
        uint32_t caplen = hw->dwc3_regs[XR_XHCI_CAP_CAPLENGTH / 4u] & 0xFFu;
        uint32_t dboff = hw->dwc3_regs[XR_XHCI_CAP_DBOFF / 4u] & ~0x3u;
        if (dboff != 0u && off >= dboff && off < (dboff + 0x400u)) {
            hw->db_ring_cnt++;
            hw->last_db_slot = (off - dboff) / 4u;
            hw->last_db_val = val;
        }
        if (caplen >= 0x20u) {
            if (off == (caplen + XR_XHCI_OP_USBCMD)) {
                if ((val & XR_XHCI_USBCMD_HCRST) != 0u) {
                    hw->hcrst_polls_left = 2u;
                    hw->dwc3_regs[(caplen + XR_XHCI_OP_USBSTS) / 4u] |= XR_XHCI_USBSTS_CNR;
                }
                if ((val & XR_XHCI_USBCMD_RUN_STOP) == 0u) {
                    hw->halt_polls_left = 2u;
                } else {
                    hw->dwc3_regs[(caplen + XR_XHCI_OP_USBSTS) / 4u] &= ~XR_XHCI_USBSTS_HCH;
                }
            }
            /* Emulate RW1C behavior on PORTSC registers */
            uint32_t port_base = caplen + 0x400u;
            if (off >= port_base && off < (port_base + 0x80u) && ((off - port_base) % 0x10u) == 0u) {
                uint32_t cur = hw->dwc3_regs[off / 4u];
                uint32_t cleared = cur & ~(val & XR_XHCI_PORTSC_RW1C_MASK);
                uint32_t next = (cleared & ~XR_XHCI_PORTSC_WRITABLE_MASK) |
                                (val & XR_XHCI_PORTSC_WRITABLE_MASK);
                if ((val & XR_XHCI_PORTSC_PR) != 0u) {
                    /* Port reset completes immediately in mock: sets PED + PRC, clears PR */
                    next &= ~XR_XHCI_PORTSC_PR;
                    next |= XR_XHCI_PORTSC_PED | XR_XHCI_PORTSC_PRC;
                }
                hw->dwc3_regs[off / 4u] = next;
                return;
            }
        }
        if (off == XR_USBH_DWC3_DCTL && (val & XR_USBH_DWC3_DCTL_RUN_STOP) == 0u) {
            hw->devhlt_polls_left = 2u;
        }
        hw->dwc3_regs[off / 4u] = val;
    } else if (blk == XR_USBH_BLK_USB_SCTRL && (off + 4u) <= sizeof(hw->sctrl_regs)) {
        hw->sctrl_regs[off / 4u] = val;
    } else if (blk == XR_USBH_BLK_COMBOPHY_TCA && (off + 4u) <= sizeof(hw->tca_regs)) {
        hw->tca_regs[off / 4u] = val;
    } else if (blk == XR_USBH_BLK_COMBOPHY_APB && (off + 4u) <= sizeof(hw->combophy_regs)) {
        hw->combophy_regs[off / 4u] = val;
    }
}

static bool mock_i2c_rd(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t *out)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (bus == XR_USBH_I2C6 && addr7 == XR_SC660X_TCPC_ADDR7) {
        if (!hw->tcpc_present) return false;
        *out = hw->i2c6_tcpc[reg];
        return true;
    }
    if (bus == XR_USBH_I2C6 && addr7 == XR_HL7603_BOOST_ADDR7) {
        if (!hw->hl7603_present) return false;
        *out = hw->i2c6_hl7603[reg];
        return true;
    }
    if (bus == XR_USBH_I2C12 && addr7 == XR_PTN3222_ADDR7) {
        if (!hw->ptn_present) return false;
        *out = hw->i2c12_ptn[reg];
        return true;
    }
    if (bus == XR_USBH_I2C13 && addr7 == XR_FSA4480_ADDR7) {
        if (!hw->fsa_present) return false;
        *out = hw->i2c13_fsa[reg];
        return true;
    }
    return false;
}

static bool mock_i2c_wr(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t val)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (bus == XR_USBH_I2C6 && addr7 == XR_SC660X_TCPC_ADDR7) {
        if (!hw->tcpc_present) return false;
        hw->i2c6_tcpc[reg] = val;
        hw->tcpc_write_cnt++;
        if (reg == XR_TCPC_REG_COMMAND) {
            hw->tcpc_last_cmd = val;
            if (val == XR_TCPC_CMD_DISABLE_SRC_VBUS) {
                hw->i2c6_tcpc[XR_TCPC_REG_POWER_STATUS] &= ~(XR_TCPC_PWR_SOURCING_VBUS | XR_TCPC_PWR_VBUS_PRESENT);
            } else if (val == XR_TCPC_CMD_SRC_VBUS_DEFAULT) {
                hw->i2c6_tcpc[XR_TCPC_REG_POWER_STATUS] |= (XR_TCPC_PWR_SOURCING_VBUS | XR_TCPC_PWR_VBUS_PRESENT);
            }
        }
        return true;
    }
    if (bus == XR_USBH_I2C12 && addr7 == XR_PTN3222_ADDR7) {
        if (!hw->ptn_present) return false;
        hw->i2c12_ptn[reg] = val;
        hw->ptn_write_cnt++;
        return true;
    }
    return false;
}

static bool mock_gpio_rd(void *ctx, uint8_t bank, uint8_t bit, bool *out_high)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (bank >= 8u || bit >= 32u) return false;
    *out_high = hw->gpio_val[bank][bit] != 0u;
    return true;
}

static bool mock_gpio_wr(void *ctx, uint8_t bank, uint8_t bit, bool high)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    if (bank >= 8u || bit >= 32u) return false;
    hw->gpio_val[bank][bit] = high ? 1u : 0u;
    if (hw->gpio_write_cnt < 64u) {
        hw->gpio_write_log[hw->gpio_write_cnt++] =
            ((uint32_t)bank << 16) | ((uint32_t)bit << 8) | (high ? 1u : 0u);
    }
    /* Emulate PTN3222 hardware reset (PAD_GPIO_154 = bank 5 bit 9 LOW -> POR 0x00 on tuning regs) */
    if (bank == XR_USBH_GPIO_PTN_RST_BANK && bit == XR_USBH_GPIO_PTN_RST_BIT && !high) {
        hw->i2c12_ptn[XR_PTN_REG_EUSB2_RX_CONTROL]  = 0x00u;
        hw->i2c12_ptn[XR_PTN_REG_EUSB2_TX_CONTROL]  = 0x00u;
        hw->i2c12_ptn[XR_PTN_REG_USB2_RX_CONTROL]   = 0x00u;
        hw->i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL1]  = 0x00u;
        hw->i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL2]  = 0x00u;
        hw->i2c12_ptn[XR_PTN_REG_USB2_SQUELCH_TUNE] = 0x00u;
    }
    /* Emulate OTG boost rail coming up when both otg_boost_en and otg_en are high */
    if (hw->gpio_val[XR_USBH_GPIO_OTG_BOOST_EN_BANK][XR_USBH_GPIO_OTG_BOOST_EN_BIT] &&
        hw->gpio_val[XR_USBH_GPIO_OTG_EN_BANK][XR_USBH_GPIO_OTG_EN_BIT]) {
        if (hw->vbus_fault_on_enable != 0u) {
            hw->i2c6_tcpc[XR_TCPC_REG_FAULT_STATUS] |= hw->vbus_fault_on_enable;
        } else {
            hw->i2c6_tcpc[XR_TCPC_REG_POWER_STATUS] |= XR_TCPC_PWR_VBUS_PRESENT | XR_TCPC_PWR_SOURCING_VBUS;
        }
    } else if (!hw->gpio_val[XR_USBH_GPIO_OTG_EN_BANK][XR_USBH_GPIO_OTG_EN_BIT]) {
        hw->i2c6_tcpc[XR_TCPC_REG_POWER_STATUS] &= ~XR_TCPC_PWR_SOURCING_VBUS;
    }
    return true;
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    hw->delay_total_us += us;
}

static void mock_dma_sync_dev(void *ctx, void *va, size_t len)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    (void)va;
    (void)len;
    hw->dma_sync_dev_cnt++;
}

static void mock_dma_sync_cpu(void *ctx, void *va, size_t len)
{
    MockUsbHostHw *hw = (MockUsbHostHw *)ctx;
    (void)va;
    (void)len;
    hw->dma_sync_cpu_cnt++;
}

static void init_mock_o81a_hw(MockUsbHostHw *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->tcpc_present = true;
    hw->ptn_present = true;
    hw->hl7603_present = true;
    hw->fsa_present = true;

    /* Live Stage-7I DWC_usb31 v2.00a readbacks + DWC_usb31_header.h HCSPARAMS2=0x140000F1 (2 scratchpads) */
    hw->dwc3_regs[XR_XHCI_CAP_CAPLENGTH / 4u] = 0x01200030u; /* HCIVERSION=0x0120, CAPLENGTH=0x30 */
    hw->dwc3_regs[XR_XHCI_CAP_HCSPARAMS1 / 4u] = (2u << 24) | (1u << 8) | 32u; /* 2 ports, 1 intr, 32 slots */
    hw->dwc3_regs[XR_XHCI_CAP_HCSPARAMS2 / 4u] = XR_XHCI_O81A_HCSPARAMS2_RESET; /* 0x140000F1: 2 scratchpads */
    hw->dwc3_regs[XR_XHCI_CAP_HCSPARAMS3 / 4u] = (0x00A0u << 16) | 0x0Au;
    hw->dwc3_regs[XR_XHCI_CAP_HCCPARAMS1 / 4u] = (0x0118u << 16) | (1u << 2) | (1u << 0); /* XECP=0x460, CSZ=1(64B), AC64=1 */
    hw->dwc3_regs[XR_XHCI_CAP_DBOFF / 4u] = 0x00002000u;
    hw->dwc3_regs[XR_XHCI_CAP_RTSOFF / 4u] = 0x00001000u;
    hw->dwc3_regs[XR_XHCI_CAP_HCCPARAMS2 / 4u] = 0x00000005u;
    hw->dwc3_regs[(0x30u + XR_XHCI_OP_PAGESIZE) / 4u] = 0x00000001u; /* 4 KiB page size */
    hw->dwc3_regs[XR_USBH_DWC3_GSNPSID / 4u] = 0x33313130u;
    hw->dwc3_regs[XR_USBH_DWC3_VER_NUMBER / 4u] = 0x3230302Au;
    hw->dwc3_regs[XR_USBH_DWC3_GCTL / 4u] = (2u << 12); /* Device mode initially */
    hw->dwc3_regs[XR_USBH_DWC3_DCTL / 4u] = XR_USBH_DWC3_DCTL_RUN_STOP;
    hw->dwc3_regs[XR_USBH_DWC3_GBMUCTL / 4u] = XR_USBH_DWC3_GBMUCTL_ACTIVE_ID_EN;
    /* USB2 Port 1 (+0x430) & USB3 Port 2 (+0x440): powered, disconnected */
    hw->dwc3_regs[0x430u / 4u] = XR_XHCI_PORTSC_PP;
    hw->dwc3_regs[0x440u / 4u] = XR_XHCI_PORTSC_PP;

    /* SC660X TCPC @ 0x62 */
    hw->i2c6_tcpc[XR_TCPC_REG_VID_LO] = 0x1Cu;
    hw->i2c6_tcpc[XR_TCPC_REG_VID_HI] = 0x31u;
    hw->i2c6_tcpc[XR_TCPC_REG_PID_LO] = 0x00u;
    hw->i2c6_tcpc[XR_TCPC_REG_PID_HI] = 0x66u;
    hw->i2c6_tcpc[XR_TCPC_REG_ROLE_CTRL] = XR_TCPC_ROLE_SNK_RD_RD; /* 0x0A */

    /* HL7603 @ 0x77 */
    hw->i2c6_hl7603[0x00] = 0x03u;
    hw->i2c6_hl7603[0x01] = 0x5Au;

    /* PTN3222 @ 0x4F in Device mode initially */
    hw->i2c12_ptn[XR_PTN_REG_REVISION_ID] = 0xA2u;
    hw->i2c12_ptn[XR_PTN_REG_CHIP_ID_0] = 0x22u;
    hw->i2c12_ptn[XR_PTN_REG_CHIP_ID_1] = 0x32u;
    hw->i2c12_ptn[XR_PTN_REG_CHIP_ID_2] = 0x11u;
    hw->i2c12_ptn[XR_PTN_REG_EUSB2_RX_CONTROL] = 0x33u;
    hw->i2c12_ptn[XR_PTN_REG_USB2_RX_CONTROL]  = 0x52u;
    hw->i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL1] = 0x22u;
    hw->i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL2] = 0x65u;
    hw->i2c12_ptn[XR_PTN_REG_USB2_SQUELCH_TUNE] = 0x03u;

    /* FSA4480/HL5281 @ 0x42 */
    hw->i2c13_fsa[XR_FSA4480_REG_DEVICE_ID] = 0x09u;
    hw->i2c13_fsa[XR_FSA4480_REG_SWITCH_SELECT] = 0x18u;
    hw->i2c13_fsa[XR_FSA4480_REG_SWITCH_ENABLE] = 0x98u;
    hw->i2c13_fsa[XR_FSA4480_REG_SWITCH_STATUS0] = 0x05u;
}

static XringUsbHostOps make_mock_ops(MockUsbHostHw *hw)
{
    XringUsbHostOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = hw;
    ops.mmio_read32 = mock_mmio_rd;
    ops.mmio_write32 = mock_mmio_wr;
    ops.i2c_read8 = mock_i2c_rd;
    ops.i2c_write8 = mock_i2c_wr;
    ops.gpio_read_bank_bit = mock_gpio_rd;
    ops.gpio_set_bank_bit_output = mock_gpio_wr;
    ops.delay_us = mock_delay_us;
    ops.dma_sync_for_device = mock_dma_sync_dev;
    ops.dma_sync_for_cpu = mock_dma_sync_cpu;
    return ops;
}

static void test_tcpc_cc_decode(void)
{
    XringTcpcDecoded d;
    /* 1. Sink attached to 3.0A charger on CC1 (CONNECT_RESULT=1, CC1=3, CC2=0) */
    xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x0Au,
                              (1u << 4) | 0x03u, XR_TCPC_PWR_VBUS_PRESENT, 0x00u, &d);
    assert(d.id_valid);
    assert(d.attach_role == XR_USBH_ATTACH_SOURCE_RP);
    assert(d.polarity == XR_USBH_POL_CC1_NORMAL);
    assert(d.cc_has_rp && !d.cc_has_rd);
    assert(d.rp_current_ma == 3000u);
    assert(d.vbus_present);

    /* 2. Source sees Sink Rd on CC2 (flipped), Ra on CC1 (powered cable) -> CC2_FLIP */
    xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x15u,
                              (0u << 4) | (2u << 2) | 1u, 0x00u, 0x00u, &d);
    assert(d.attach_role == XR_USBH_ATTACH_SINK_RD);
    assert(d.polarity == XR_USBH_POL_CC2_FLIP);
    assert(d.cc_has_rd && !d.cc_has_rp);
    assert(d.powered_cable);

    /* 3. Debug accessory (Rd + Rd) MUST NOT be classified as valid Sink for 5V boost! */
    xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x15u,
                              (0u << 4) | (2u << 2) | 2u, 0x00u, 0x00u, &d);
    assert(d.attach_role == XR_USBH_ATTACH_DEBUG_ACC);
    assert(!d.cc_has_rd);

    /* 4. Audio accessory (Ra + Ra) */
    xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x15u,
                              (0u << 4) | (1u << 2) | 1u, 0x00u, 0x00u, &d);
    assert(d.attach_role == XR_USBH_ATTACH_AUDIO_ACC);
    assert(!d.cc_has_rd);
}

static void test_vbus_collision_interlocks(void)
{
    XringVbusInterlockInput base;
    memset(&base, 0, sizeof(base));
    base.host_mode_requested = true;
    base.tcpc_probed_ok = true;
    base.cc_has_rd = true;
    base.cc_has_rp = false;
    base.vbus_external_present = false;
    base.sc6601a_vbus_mv = 120u;
    base.fastcharge_active = false;
    base.vbusp_isolated = false;
    base.fault_latched = false;
    base.vbus_boost_active = false;

    XringVbusInterlockDecision dec;

    /* Clean all-8-pass case -> ALLOW */
    xring_usbhost_eval_vbus_interlock(&base, &dec);
    assert(dec.allow_boost);
    assert(!dec.cut_required);
    assert(dec.deny_mask == 0u);
    assert(dec.target_role == XR_USBH_ROLE_HOST_SOURCE);

    /* Case 1: usb.host == 0 -> DENY_DISABLED */
    XringVbusInterlockInput c = base;
    c.host_mode_requested = false;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_DISABLED) != 0u);

    /* Case 2: External charger VBUS present -> HARD DENY (no back-drive!) */
    c = base;
    c.vbus_external_present = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_EXT_VBUS) != 0u);

    /* Case 2b: SC6601A ADC boundary: 2499 mV allowed vs 2500 mV HARD DENY */
    c = base;
    c.sc6601a_vbus_mv = 2499u;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(dec.allow_boost && dec.deny_mask == 0u);
    c.sc6601a_vbus_mv = 2500u;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_EXT_VBUS) != 0u);

    /* Case 2c: TCPC probe failed -> fail-closed HARD DENY */
    c = base;
    c.tcpc_probed_ok = false;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_NO_TCPC) != 0u);

    /* Case 3: Rp attached (PC host / charger on cable) -> HARD DENY */
    c = base;
    c.cc_has_rp = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_RP_ATTACHED) != 0u);

    /* Case 4: No Rd sink attached -> DENY_NO_RD_SINK (stay in DRP wait, no blind 5V!) */
    c = base;
    c.cc_has_rd = false;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_NO_RD_SINK) != 0u);
    assert(dec.target_role == XR_USBH_ROLE_HOST_DRP_WAIT);

    /* Case 5: FastCharge active -> HARD DENY */
    c = base;
    c.fastcharge_active = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_FASTCHARGE_ACTIVE) != 0u);

    /* Case 6: vbusp-gpio 4:1 HV isolated -> HARD DENY */
    c = base;
    c.vbusp_isolated = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_HV_ISOLATED) != 0u);

    /* Case 7: OCP/OVP fault latched -> HARD DENY + FAULT_LOCKOUT */
    c = base;
    c.fault_latched = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert((dec.deny_mask & XR_USBH_DENY_FAULT_LATCHED) != 0u);
    assert(dec.target_role == XR_USBH_ROLE_FAULT_LOCKOUT);

    /* Case 8: While ALREADY sourcing 5V, our own VBUS is present (expected!) -> ALLOW stays true */
    c = base;
    c.vbus_boost_active = true;
    c.vbus_external_present = true; /* self-sourced VBUS visible on TCPC */
    c.sc6601a_vbus_mv = 5050u;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(dec.allow_boost);
    assert(!dec.cut_required);

    /* Case 9: While sourcing 5V, peripheral detaches (cc_has_rd -> false) -> IMMEDIATE CUT! */
    c.cc_has_rd = false;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost);
    assert(dec.cut_required);

    /* Case 10: While sourcing 5V, sudden FastCharge activation or Rp collision -> IMMEDIATE CUT! */
    c = base;
    c.vbus_boost_active = true;
    c.fastcharge_active = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost && dec.cut_required && (dec.deny_mask & XR_USBH_DENY_FASTCHARGE_ACTIVE) != 0u);
    c.fastcharge_active = false;
    c.cc_has_rp = true;
    xring_usbhost_eval_vbus_interlock(&c, &dec);
    assert(!dec.allow_boost && dec.cut_required && (dec.deny_mask & XR_USBH_DENY_RP_ATTACHED) != 0u);
}

static void test_vbus_gpio_ordering_and_fault_cut(void)
{
    MockUsbHostHw hw;
    init_mock_o81a_hw(&hw);
    XringUsbHostOps ops = make_mock_ops(&hw);
    XringUsbHostState st;
    memset(&st, 0, sizeof(st));

    /* Set CC1 = Rd (Sink peripheral attached), no VBUS */
    hw.i2c6_tcpc[XR_TCPC_REG_ROLE_CTRL] = XR_TCPC_ROLE_SRC_RP_1P5A;
    hw.i2c6_tcpc[XR_TCPC_REG_CC_STATUS] = 0x02u; /* CONNECT_RESULT=0, CC1=Rd */
    hw.i2c6_tcpc[XR_TCPC_REG_POWER_STATUS] = 0x00u;

    XringVbusInterlockInput in;
    memset(&in, 0, sizeof(in));
    in.host_mode_requested = true;
    in.tcpc_probed_ok = true;
    in.cc_has_rd = true;

    /* Enable 5V OTG boost -> must assert otg_boost_en (6,27) BEFORE otg_en (7,14) */
    XringUsbHostStatus rc = xring_usbhost_vbus_step(&ops, &in, &st);
    assert(rc == XR_USBH_OK);
    assert(st.vbus_boost_active);
    assert(hw.gpio_write_cnt == 2u);
    assert(hw.gpio_write_log[0] == (((uint32_t)6u << 16) | (27u << 8) | 1u));
    assert(hw.gpio_write_log[1] == (((uint32_t)7u << 16) | (14u << 8) | 1u));

    /* Now simulate detach -> MUST cut otg_en (7,14)=0 BEFORE otg_boost_en (6,27)=0 + TCPC 0x66 */
    hw.gpio_write_cnt = 0u;
    in.cc_has_rd = false;
    in.vbus_boost_active = true;
    rc = xring_usbhost_vbus_step(&ops, &in, &st);
    assert(rc == XR_USBH_OK);
    assert(!st.vbus_boost_active);
    assert(hw.gpio_write_cnt == 2u);
    assert(hw.gpio_write_log[0] == (((uint32_t)7u << 16) | (14u << 8) | 0u));
    assert(hw.gpio_write_log[1] == (((uint32_t)6u << 16) | (27u << 8) | 0u));
    assert(hw.tcpc_last_cmd == XR_TCPC_CMD_DISABLE_SRC_VBUS);

    /* Simulate OCP fault during boost enable -> MUST immediately cut and latch fault! */
    hw.gpio_write_cnt = 0u;
    hw.vbus_fault_on_enable = XR_TCPC_FAULT_VBUS_OCP;
    in.cc_has_rd = true;
    in.vbus_boost_active = false;
    rc = xring_usbhost_vbus_step(&ops, &in, &st);
    assert(rc == XR_USBH_ERR_VBUS_FAULT);
    assert(!st.vbus_boost_active);
    assert(st.vbus_fault_latched);
    assert(hw.gpio_val[6][27] == 0u && hw.gpio_val[7][14] == 0u);

    /* Safe DRP entry: blocked when FastCharge/VBUS/Rp active, allowed when cable detached & clean */
    XringUsbHostState drp_st;
    memset(&drp_st, 0, sizeof(drp_st));
    XringVbusInterlockInput drp_in;
    memset(&drp_in, 0, sizeof(drp_in));
    drp_in.host_mode_requested = true;
    drp_in.tcpc_probed_ok = true;
    drp_in.vbus_external_present = true; /* charger attached -> MUST refuse DRP! */
    uint32_t prev_writes = hw.tcpc_write_cnt;
    assert(xring_usbhost_tcpc_enter_drp(&ops, &drp_in, &drp_st) == XR_USBH_ERR_INTERLOCK);
    assert(hw.tcpc_write_cnt == prev_writes);

    drp_in.vbus_external_present = false;
    assert(xring_usbhost_tcpc_enter_drp(&ops, &drp_in, &drp_st) == XR_USBH_OK);
    assert(hw.i2c6_tcpc[XR_TCPC_REG_ROLE_CTRL] == XR_TCPC_ROLE_DRP_1P5A_RD);
    assert(hw.tcpc_last_cmd == XR_TCPC_CMD_LOOK4CONNECTION);
    assert(drp_st.role == XR_USBH_ROLE_HOST_DRP_WAIT);
}

static void test_ptn3222_and_mode_switch(void)
{
    MockUsbHostHw hw;
    init_mock_o81a_hw(&hw);
    XringUsbHostOps ops = make_mock_ops(&hw);
    XringUsbHostState st;
    memset(&st, 0, sizeof(st));

    /* Initially PTN3222 matches Device-mode table */
    assert(xring_usbhost_ptn3222_probe(&ops, &st) == XR_USBH_OK);
    assert(st.ptn_chip_id == XR_PTN3222_EXPECTED_CHIP_ID);
    assert(st.ptn_mode == XR_USBH_PTN_MODE_DEVICE);

    /* Switch DWC3 + PTN3222 to Host mode (flipped CC2) */
    XringUsbHostStatus rc = xring_usbhost_switch_to_host(&ops, XR_USBH_POL_CC2_FLIP, &st);
    assert(rc == XR_USBH_OK);
    assert(hw.physoftrst_writes == 0u); /* CRITICAL: NEVER pulse GUSB2PHYCFG0.PHYSOFTRST! */
    assert(((hw.dwc3_regs[XR_USBH_DWC3_GCTL / 4u] >> 12) & 3u) == XR_USBH_DWC3_PRTCAP_HOST);
    assert((hw.dwc3_regs[XR_USBH_DWC3_GCTL / 4u] & XR_USBH_DWC3_GCTL_DSBLCLKGTNG) != 0u);
    assert(((hw.dwc3_regs[XR_USBH_DWC3_GUCTL / 4u] >> 22) & 0x3FFu) == XR_USBH_O81A_REFCLKPER_19M2);
    assert((hw.dwc3_regs[XR_USBH_DWC3_GBMUCTL / 4u] & XR_USBH_DWC3_GBMUCTL_ACTIVE_ID_EN) == 0u);
    assert((hw.sctrl_regs[XR_USBS_FORCE_GEN1_SPEED / 4u] & 1u) == 1u);
    assert((hw.tca_regs[XR_USBH_TCA_TCPC / 4u] & (XR_USBH_TCA_USB_MODE | XR_USBH_TCA_VALID | XR_USBH_TCA_FLIP))
           == (XR_USBH_TCA_USB_MODE | XR_USBH_TCA_VALID | XR_USBH_TCA_FLIP));
    /* PTN3222 Host table verified & Device-only 0x04 cleared to POR 0x00 by GPIO_154 reset pulse! */
    assert(hw.i2c12_ptn[XR_PTN_REG_EUSB2_RX_CONTROL] == 0x00u);
    assert(hw.i2c12_ptn[XR_PTN_REG_EUSB2_TX_CONTROL] == 0x11u);
    assert(hw.i2c12_ptn[XR_PTN_REG_USB2_RX_CONTROL]  == 0x43u);
    assert(hw.i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL2] == 0x66u);
    assert(st.ptn_mode == XR_USBH_PTN_MODE_HOST);
    assert(hw.gpio_write_cnt >= 2u);
    assert(hw.gpio_write_log[0] == (((uint32_t)5u << 16) | (9u << 8) | 0u));
    assert(hw.gpio_write_log[1] == (((uint32_t)5u << 16) | (9u << 8) | 1u));

    /* Clean revert back to Device mode: Host-only 0x05 cleared to POR 0x00 by GPIO_154 reset pulse! */
    hw.gpio_write_cnt = 0u;
    rc = xring_usbhost_revert_to_device(&ops, &st);
    assert(rc == XR_USBH_OK);
    assert(((hw.dwc3_regs[XR_USBH_DWC3_GCTL / 4u] >> 12) & 3u) == XR_USBH_DWC3_PRTCAP_DEVICE);
    assert((hw.sctrl_regs[XR_USBS_FORCE_GEN1_SPEED / 4u] & 1u) == 0u);
    assert(hw.i2c6_tcpc[XR_TCPC_REG_ROLE_CTRL] == XR_TCPC_ROLE_SNK_RD_RD);
    assert(hw.i2c12_ptn[XR_PTN_REG_EUSB2_TX_CONTROL] == 0x00u);
    assert(hw.i2c12_ptn[XR_PTN_REG_EUSB2_RX_CONTROL] == 0x33u);
    assert(hw.i2c12_ptn[XR_PTN_REG_USB2_RX_CONTROL]  == 0x52u);
    assert(hw.i2c12_ptn[XR_PTN_REG_USB2_TX_CONTROL2] == 0x65u);
    assert(st.ptn_mode == XR_USBH_PTN_MODE_DEVICE);
}

static void test_xhci_engine_rings_and_portsc(void)
{
    MockUsbHostHw hw;
    init_mock_o81a_hw(&hw);
    XringUsbHostOps ops = make_mock_ops(&hw);

    /* Decode capabilities (O81A HCSPARAMS2=0x140000F1 -> max_scratchpads=2) */
    XringXhciCaps caps;
    assert(xring_usbhost_xhci_decode_caps(&ops, &caps) == XR_USBH_OK);
    assert(caps.caplength == 0x30u);
    assert(caps.hciversion == 0x0120u);
    assert(caps.max_slots == 32u);
    assert(caps.max_intrs == 1u);
    assert(caps.max_ports == 2u);
    assert(caps.max_scratchpads == 2u);
    assert(caps.ac64 && caps.csz_64b);
    assert(caps.dboff == 0x2000u && caps.rtsoff == 0x1000u);

    /* Allocate 64B-aligned mock DMA buffers + 2 x 4KiB scratchpad pages */
    uint64_t dcbaa[64] __attribute__((aligned(64)));
    uint64_t scratch_arr[8] __attribute__((aligned(64)));
    uint8_t  scratch_pages[2 * 4096] __attribute__((aligned(64)));
    XringXhciTrb cmd_ring[4] __attribute__((aligned(64))); /* small ring (3 cmds + 1 Link TRB) to exercise wrap! */
    XringXhciTrb evt_ring[4] __attribute__((aligned(64)));
    XringXhciErstEntry erst[1] __attribute__((aligned(64)));

    XringXhciDmaConfig dma;
    memset(&dma, 0, sizeof(dma));
    dma.dcbaa_va = dcbaa;
    dma.dcbaa_pa = 0x110000000ULL;
    dma.dcbaa_entries = 64u;
    dma.scratchpad_array_va = scratch_arr;
    dma.scratchpad_array_pa = 0x110001000ULL;
    dma.scratchpad_array_entries = 8u;
    dma.scratchpad_bufs_va = scratch_pages;
    dma.scratchpad_bufs_pa = 0x110002000ULL;
    dma.scratchpad_count = 2u;
    dma.scratchpad_page_size = 4096u;
    dma.cmd_ring_va = cmd_ring;
    dma.cmd_ring_pa = 0x110004000ULL;
    dma.cmd_ring_trbs = 4u;
    dma.evt_ring_va = evt_ring;
    dma.evt_ring_pa = 0x110005000ULL;
    dma.evt_ring_trbs = 4u;
    dma.erst_va = erst;
    dma.erst_pa = 0x110006000ULL;

    /* Reject unaligned 64B DCBAA, insufficient scratchpads (< 2), or non-4KiB-aligned scratchpad PA */
    XringXhciDmaConfig bad_dma = dma;
    bad_dma.dcbaa_pa = 0x110000020ULL;
    XringXhciState xhci;
    memset(&xhci, 0, sizeof(xhci));
    assert(xring_usbhost_xhci_init(&ops, &bad_dma, &xhci) == XR_USBH_ERR_DMA_ALIGN);

    bad_dma = dma;
    bad_dma.scratchpad_count = 1u;
    assert(xring_usbhost_xhci_init(&ops, &bad_dma, &xhci) == XR_USBH_ERR_DMA_ALIGN);

    bad_dma = dma;
    bad_dma.scratchpad_bufs_pa = 0x110002040ULL; /* 64B aligned, NOT 4KiB page-aligned! */
    assert(xring_usbhost_xhci_init(&ops, &bad_dma, &xhci) == XR_USBH_ERR_DMA_ALIGN);

    /* Build GET_DESCRIPTOR Setup Stage TRB */
    XringXhciTrb setup_trb;
    xring_usbhost_xhci_build_setup_trb(&setup_trb, 0x0012000001000680ULL, 3u, 1u);
    assert(setup_trb.param == 0x0012000001000680ULL);
    assert(setup_trb.status == 8u);
    assert((setup_trb.control & XR_XHCI_TRB_TYPE_MASK) == (XR_XHCI_TRB_SETUP_STAGE << 10));
    assert((setup_trb.control & (XR_XHCI_TRB_IDT | XR_XHCI_TRB_CYCLE)) == (XR_XHCI_TRB_IDT | XR_XHCI_TRB_CYCLE));

    assert(xring_usbhost_xhci_init(&ops, &dma, &xhci) == XR_USBH_OK);
    assert(xhci.running);
    assert(hw.dma_sync_dev_cnt >= 1u);
    assert(dcbaa[0] == 0x110001000ULL);
    assert(scratch_arr[0] == 0x110002000ULL);
    assert(scratch_arr[1] == 0x110003000ULL);
    assert((cmd_ring[3].control & XR_XHCI_TRB_TYPE_MASK) == (XR_XHCI_TRB_LINK << 10));
    assert((cmd_ring[3].control & XR_XHCI_TRB_LINK_TC) != 0u);

    /* Enqueue 4 commands to force Link TRB wrap + PCS toggle (1 -> 0) */
    for (uint32_t i = 0; i < 4u; i++) {
        assert(xring_usbhost_xhci_cmd_noop(&ops, &xhci) == XR_USBH_OK);
    }
    assert(xhci.cmd_pcs == 0u);
    assert(xhci.cmd_enqueue_idx == 1u);
    assert(hw.db_ring_cnt == 4u && hw.last_db_slot == 0u && hw.last_db_val == 0u);

    /* Inject 2 events: Command Completion + Port Status Change on Port 1 */
    evt_ring[0].param = 0x110004000ULL;
    evt_ring[0].status = ((uint32_t)XR_XHCI_CC_SUCCESS << 24);
    evt_ring[0].control = ((uint32_t)XR_XHCI_TRB_EVT_CMD_COMP << 10) | (1u << 24) | 1u; /* slot 1, cycle=1 */
    evt_ring[1].param = ((uint64_t)1u << 24); /* Port 1 */
    evt_ring[1].status = ((uint32_t)XR_XHCI_CC_SUCCESS << 24);
    evt_ring[1].control = ((uint32_t)XR_XHCI_TRB_EVT_PORT_CHG << 10) | 1u;

    XringXhciEvent ev;
    assert(xring_usbhost_xhci_event_poll(&ops, &xhci, &ev) == XR_USBH_OK);
    assert(ev.type == XR_XHCI_TRB_EVT_CMD_COMP && ev.cc == XR_XHCI_CC_SUCCESS && ev.slot_id == 1u);
    assert(xring_usbhost_xhci_event_poll(&ops, &xhci, &ev) == XR_USBH_OK);
    assert(ev.type == XR_XHCI_TRB_EVT_PORT_CHG && ev.port_id == 1u);
    assert(xring_usbhost_xhci_event_poll(&ops, &xhci, &ev) == XR_USBH_ERR_EMPTY);

    /* Wrap Event Ring (slots 2, 3 with cycle=1 -> wraps idx to 0 & toggles evt_ccs 1 -> 0) */
    evt_ring[2].control = ((uint32_t)XR_XHCI_TRB_EVT_CMD_COMP << 10) | 1u;
    evt_ring[3].control = ((uint32_t)XR_XHCI_TRB_EVT_CMD_COMP << 10) | 1u;
    assert(xring_usbhost_xhci_event_poll(&ops, &xhci, &ev) == XR_USBH_OK);
    assert(xring_usbhost_xhci_event_poll(&ops, &xhci, &ev) == XR_USBH_OK);
    assert(xhci.evt_dequeue_idx == 0u && xhci.evt_ccs == 0u);
    assert(hw.dma_sync_cpu_cnt >= 5u);

    /* PORTSC RW1C preservation: simulate device connect with CSC=1, OCC=1; port_reset MUST NOT wipe CSC/OCC! */
    hw.dwc3_regs[0x430u / 4u] = XR_XHCI_PORTSC_CCS | XR_XHCI_PORTSC_PP |
                                (XR_XHCI_SPEED_HS << 10) | XR_XHCI_PORTSC_CSC | XR_XHCI_PORTSC_OCC;
    XringXhciPortStatus ps;
    assert(xring_usbhost_xhci_port_reset(&ops, &xhci, 1u, &ps) == XR_USBH_OK);
    assert(ps.ccs && ps.ped && ps.speed == XR_XHCI_SPEED_HS);
    /* CSC and OCC must STILL be preserved (1) until explicitly acked! */
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_CSC) != 0u);
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_OCC) != 0u);
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_PRC) != 0u);

    /* Explicit ack clears only requested RW1C bits */
    assert(xring_usbhost_xhci_port_ack_changes(&ops, &xhci, 1u, XR_XHCI_PORTSC_CSC | XR_XHCI_PORTSC_PRC) == XR_USBH_OK);
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_CSC) == 0u);
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_PRC) == 0u);
    assert((hw.dwc3_regs[0x430u / 4u] & XR_XHCI_PORTSC_OCC) != 0u);
}

static void test_dw_gpio_hiword_encoding(void)
{
    uint32_t off = 0u, val = 0u;
    /* PAD_GPIO_229 = dw_gpio7 bit 14 -> DR0 (+0x08), high=0x40004000, low=0x40000000 */
    assert(xring_usbhost_encode_dw_gpio_dr(XR_USBH_GPIO_OTG_EN_BIT, true, &off, &val));
    assert(off == XR_DW_GPIO_DR0_OFF && val == 0x40004000u);
    assert(xring_usbhost_encode_dw_gpio_dr(XR_USBH_GPIO_OTG_EN_BIT, false, &off, &val));
    assert(off == XR_DW_GPIO_DR0_OFF && val == 0x40000000u);

    /* PAD_GPIO_210 = dw_gpio6 bit 27 -> DR1 (+0x0C), sub=11 -> high=0x08000800, low=0x08000000 */
    assert(xring_usbhost_encode_dw_gpio_dr(XR_USBH_GPIO_OTG_BOOST_EN_BIT, true, &off, &val));
    assert(off == XR_DW_GPIO_DR1_OFF && val == 0x08000800u);
    assert(xring_usbhost_encode_dw_gpio_dr(XR_USBH_GPIO_OTG_BOOST_EN_BIT, false, &off, &val));
    assert(off == XR_DW_GPIO_DR1_OFF && val == 0x08000000u);

    /* Out-of-range bit rejected */
    assert(!xring_usbhost_encode_dw_gpio_dr(32u, true, &off, &val));
}

static void test_dwc3_clock_reset_access_gate(void)
{
    /* Clocked, un-idled, out-of-reset, bring-up stage >= 6 -> accessible */
    assert(xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x00207E00u, 0x0u));
    assert(xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 6u));
    assert(xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 9u));

    /* Pre-bringup (early boot before xring_dwc3_bring_up) -> MUST DENY! */
    assert(!xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 0u));
    assert(!xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 5u));

    /* Missing SCTRL_APB clock, HSS1 reset held, LPIS bus idle, or CTRL_RST_N=0 -> MUST DENY! */
    assert(!xring_usbhost_is_usb_sctrl_clocked(0x0u, 0x00207E00u, 0x0u));
    assert(!xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x00003C00u, 0x0u));
    assert(!xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x00207E00u, 0x00000100u));
    assert(!xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x00207E00u, 0x00000004u));
    assert(!xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x0u, 9u));
}

static void test_builtin_selftest_and_diag_formatter(void)
{
    uint32_t passed = 0u;
    int rc = xring_usbhost_core_selftest(&passed);
    assert(rc == 0);
    assert(passed == XR_USBH_SELFTEST_EXPECTED);

    XringUsbHostDiagSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.host_knob = 0u;
    snap.role = XR_USBH_ROLE_DEVICE_SAFE;
    snap.i2c6_fc_owned = true;
    snap.deny_mask = XR_USBH_DENY_DISABLED | XR_USBH_DENY_NO_TCPC | XR_USBH_DENY_FASTCHARGE_ACTIVE;
    snap.ptn_ok = true;
    snap.ptn_chip_id = XR_PTN3222_EXPECTED_CHIP_ID;
    snap.ptn_mode = XR_USBH_PTN_MODE_DEVICE;
    snap.fsa_ok = true;
    snap.fsa_dev_id = 0x09u;
    snap.xhci_ok = true;
    snap.xhci_caps.caplength = 0x30u;
    snap.xhci_caps.hciversion = 0x0120u;
    snap.xhci_caps.max_slots = 32u;
    snap.xhci_caps.max_ports = 2u;
    snap.selftest_passed = passed;

    char buf[512];
    size_t n = xring_usbhost_format_diag_snapshot(&snap, buf, sizeof(buf));
    assert(n > 40u && n < sizeof(buf));
    assert(strstr(buf, "usb.host=0") != NULL);
    assert(strstr(buf, "tcpc=fc_owned") != NULL);
    assert(strstr(buf, "hl7603=fc_owned") != NULL);
    assert(strstr(buf, "xhci=1.20") != NULL);
    assert(strstr(buf, "ptn=113222(dev)") != NULL);
    assert(strstr(buf, "st=15/15") != NULL);
    assert(strchr(buf, '\n') == NULL);

    /* Truncation safety on tiny buffer */
    char tiny[16];
    size_t tn = xring_usbhost_format_diag_snapshot(&snap, tiny, sizeof(tiny));
    assert(tn < sizeof(tiny));
    assert(tiny[tn] == '\0');
}

int main(void)
{
    test_tcpc_cc_decode();
    test_vbus_collision_interlocks();
    test_vbus_gpio_ordering_and_fault_cut();
    test_ptn3222_and_mode_switch();
    test_xhci_engine_rings_and_portsc();
    test_dw_gpio_hiword_encoding();
    test_dwc3_clock_reset_access_gate();
    test_builtin_selftest_and_diag_formatter();
    printf("PASS: test_xring_usbhost_core (all host + 15/15 selftest assertions passed)\n");
    return 0;
}
