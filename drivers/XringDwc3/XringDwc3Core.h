// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringDwc3Core.h — Pure C11 XRING O1 USB2-HS Device Mode Bring-Up & Quiesce State Machine
 *
 * Implements the 6-gate hardware initialization sequence verified on live XRING O1 silicon
 * (Stage-7I TOTAL_TRAPS=0) and references/violin-v-oss (xr-usb-o1.c, xr-usb-hsphy.c,
 * xr-usb-repeater.c, DWC_usb31_header.h). All MMIO, I2C, GPIO, and delay operations are
 * injected via XringDwc3Ops for deterministic host ASan/UBSan testing.
 */
#ifndef XRING_DWC3_CORE_H
#define XRING_DWC3_CORE_H

#include "XringDwc3Regs.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t xring_dwc3_decode_num_eps(uint32_t ghwparams3)
{
    return (ghwparams3 >> 12u) & 0x3Fu;
}

static inline uint32_t xring_dwc3_decode_num_in_eps(uint32_t ghwparams3)
{
    return (ghwparams3 >> 18u) & 0x1Fu;
}

static inline bool xring_dwc3_validate_event_buffer(uint64_t pa, uint32_t size)
{
    if (pa == 0ULL) {
        return false;
    }
    if ((pa & ((uint64_t)XR_DWC3_EVNTBUF_ALIGN - 1ULL)) != 0ULL) {
        return false;
    }
    if (size < 4u || size > XR_DWC3_EVNTBUF_MAX_BYTES || (size & 3u) != 0u) {
        return false;
    }
    return true;
}

static inline XringDwc3Status xring_dwc3_fail(XringDwc3State *state, XringDwc3Status err)
{
    if (state != NULL) {
        state->last_error = err;
    }
    return err;
}

static inline bool xring_dwc3_wait_phy(const XringDwc3Ops *ops, uint32_t reg,
                                      uint32_t mask, uint32_t interval, uint32_t polls)
{
    for (uint32_t i = 0; ; ++i) {
        if ((ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, reg) & mask) == mask) {
            return true;
        }
        if (i == polls) {
            return false;
        }
        ops->delay_us(ops->ctx, interval);
    }
}

/* O1 ASIC sequence in xr-usb-combophy.c:combophy_enable_setting and release_updatefw. */
static inline XringDwc3Status xring_dwc3_start_combophy(const XringDwc3Ops *ops,
                                                      const XringDwc3Config *cfg)
{
    if (!xring_dwc3_wait_phy(ops, XR_USBS_COMBOPHY_POWER_EN, XR_USBS_COMBOPHY_POWER_MASK, 50u, 60u)) {
        return XR_DWC3_ERR_COMBOPHY_POWER;
    }
    uint32_t reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_POWER_STABLE);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_POWER_STABLE,
                     reg | XR_USBS_COMBOPHY_STABLE_MASK);
    ops->delay_us(ops->ctx, 50u);
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_POWER_PRESENT);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_POWER_PRESENT, reg | 1u);
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_APB0_MODE);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_APB0_MODE,
                     (reg & ~XR_USBS_COMBOPHY_APB0_MODE_MASK) | 1u);
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_SRAM_BOOT);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_SRAM_BOOT,
                     reg & ~XR_USBS_COMBOPHY_BOOT_MODE_MASK);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_RESET_W1C, 1u);
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_COMBOPHY_TCA, XR_USB_TCA_TIMEOUT_REG);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_COMBOPHY_TCA, XR_USB_TCA_TIMEOUT_REG,
                     reg | XR_USB_TCA_TIMEOUT_MASK);

    if (!xring_dwc3_wait_phy(ops, XR_USBS_COMBOPHY_SRAM_INIT, XR_USBS_COMBOPHY_SRAM_DONE_BIT, 20u, 150u)) {
        return XR_DWC3_ERR_COMBOPHY_SRAM;
    }
    for (uint32_t i = 0; i < cfg->combophy_words; ++i) {
        ops->mmio_write32(ops->ctx, XR_USB_BLK_COMBOPHY_APB, XR_USB_COMBOPHY_FW_OFFSET + 4u * i,
                         cfg->combophy_firmware[i]);
    }
    /* The platform MMIO writes complete before publishing SRAM load done. */
    ops->delay_us(ops->ctx, 1u);
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_SRAM_BOOT);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_COMBOPHY_SRAM_BOOT,
                     reg | XR_USBS_COMBOPHY_SRAM_DONE_BIT);
    return XR_DWC3_OK;
}

static inline XringDwc3Status xring_dwc3_bring_up(
    const XringDwc3Ops *ops,
    const XringDwc3Config *cfg,
    XringDwc3State *state)
{
    if (ops == NULL || cfg == NULL || state == NULL ||
        ops->mmio_read32 == NULL || ops->mmio_write32 == NULL || ops->delay_us == NULL ||
        cfg->combophy_firmware == NULL || cfg->combophy_words == 0u ||
        cfg->combophy_words > (XR_USB_COMBOPHY_APB_SIZE - XR_USB_COMBOPHY_FW_OFFSET) / 4u) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_INVALID_ARG);
    }
    if (!xring_dwc3_validate_event_buffer(cfg->evnt_buf_pa, cfg->evnt_buf_size)) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_EVNTBUF_INVALID);
    }
    if (cfg->configure_ptn3222 &&
        (ops->gpio_set_output == NULL || ops->i2c_read8 == NULL || ops->i2c_write8 == NULL)) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_INVALID_ARG);
    }

    state->stage = 0u;
    state->last_error = XR_DWC3_OK;

    /* Gate 1: HSS1_CRG clocks (10 clocks in CLKGT0_W1S + 2 in CLKGT2_W1S) */
    ops->mmio_write32(ops->ctx, XR_USB_BLK_HSS1_CRG, XR_HSS1_CLKGT0_W1S, XR_HSS1_CLKGT0_USB_MASK);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_HSS1_CRG, XR_HSS1_CLKGT2_W1S, XR_HSS1_CLKGT2_USB_MASK);
    ops->delay_us(ops->ctx, 100u);

    uint32_t clkgt0 = ops->mmio_read32(ops->ctx, XR_USB_BLK_HSS1_CRG, XR_HSS1_CLKGT0_RO);
    if ((clkgt0 & XR_HSS1_CLKGT0_SCTRL_APB_BIT) == 0u) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_CLK_GATE);
    }
    state->stage = 1u;

    /* Gate 2: LPIS_ACTRL HSS1 USB bus power-domain idle exit (xr-usb-o1.c:228-257) */
    uint32_t idle = ops->mmio_read32(ops->ctx, XR_USB_BLK_LPIS_ACTRL, XR_LPIS_HSS1_BUS_PDOM_IDLE);
    if ((idle & XR_LPIS_USB_IDLE_STATUS_MASK) != 0u) {
        ops->mmio_write32(ops->ctx, XR_USB_BLK_LPIS_ACTRL, XR_LPIS_HSS1_BUS_PDOM_REQ, XR_LPIS_USB_IDLEREQ_BMBW);
        bool exited = false;
        for (uint32_t i = 0u; i < 1000u; i++) {
            idle = ops->mmio_read32(ops->ctx, XR_USB_BLK_LPIS_ACTRL, XR_LPIS_HSS1_BUS_PDOM_IDLE);
            if ((idle & XR_LPIS_USB_IDLE_STATUS_MASK) == 0u) {
                exited = true;
                break;
            }
            ops->delay_us(ops->ctx, 10u);
        }
        if (!exited) {
            return xring_dwc3_fail(state, XR_DWC3_ERR_BUS_IDLE_TIMEOUT);
        }
    }
    state->stage = 2u;

    /* Gate 3: release HSS1_CRG USB resets, including ComboPHY APBs. */
    ops->mmio_write32(ops->ctx, XR_USB_BLK_HSS1_CRG, XR_HSS1_RST0_W1S, XR_HSS1_RST0_USB_MASK);
    ops->delay_us(ops->ctx, 200u);

    uint32_t rst0 = ops->mmio_read32(ops->ctx, XR_USB_BLK_HSS1_CRG, XR_HSS1_RST0_RO);
    if ((rst0 & XR_HSS1_RST0_USB_MASK) != XR_HSS1_RST0_USB_MASK) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_RST_GATE);
    }
    state->stage = 3u;

    /* Gate 4: PTN3222 eUSB2 Repeater @ 0x4F on I2C12 (GPIO_154 HIGH + ID check + 5-reg tuning) */
    if (cfg->configure_ptn3222) {
        if (!ops->gpio_set_output(ops->ctx, XR_USB_PTN3222_RESET_GPIO, true)) {
            return xring_dwc3_fail(state, XR_DWC3_ERR_PTN_GPIO);
        }
        ops->delay_us(ops->ctx, 5000u);

        uint8_t rev = 0u, cid0 = 0u, cid1 = 0u, cid2 = 0u;
        if (!ops->i2c_read8(ops->ctx, XR_USB_PTN3222_ADDR7, XR_PTN_REG_REVISION_ID, &rev) ||
            !ops->i2c_read8(ops->ctx, XR_USB_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_0, &cid0) ||
            !ops->i2c_read8(ops->ctx, XR_USB_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_1, &cid1) ||
            !ops->i2c_read8(ops->ctx, XR_USB_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_2, &cid2)) {
            return xring_dwc3_fail(state, XR_DWC3_ERR_PTN_I2C);
        }
        uint32_t chip_id = ((uint32_t)cid2 << 16u) | ((uint32_t)cid1 << 8u) | (uint32_t)cid0;
        state->ptn_rev_id = rev;
        state->ptn_chip_id = chip_id;
        if (chip_id != XR_PTN3222_EXPECTED_CHIP_ID) {
            return xring_dwc3_fail(state, XR_DWC3_ERR_PTN_ID);
        }
        for (uint32_t i = 0u; i < XR_PTN3222_DEVICE_TUNE_COUNT; i++) {
            if (!ops->i2c_write8(ops->ctx, XR_USB_PTN3222_ADDR7,
                                 kXringPtn3222DeviceTune[i].reg,
                                 kXringPtn3222DeviceTune[i].val)) {
                return xring_dwc3_fail(state, XR_DWC3_ERR_PTN_I2C);
            }
        }
    }
    state->stage = 4u;

    /* Gate 5: start eUSB and ComboPHY, then release the controller. */
    uint32_t ver = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_VERSION);
    state->sctrl_version = ver;
    if (ver == 0u || ver == 0xFFFFFFFFu) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_SCTRL_DEAD);
    }

    /* Clear IDDQ & PHY_TEST_POWERDOWN */
    uint32_t reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_TEST_IDDQ);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_TEST_IDDQ, reg & ~1u);

    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_PHY_TEST_MODE);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_PHY_TEST_MODE, reg & ~XR_USBS_PHY_TEST_PWRDN_BIT);

    /* xr-usb-hsphy.c hsphy_enable_setting */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_PHY_PLL_CPBIAS);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_PHY_PLL_CPBIAS, reg & ~XR_USBS_PLL_CPBIAS_MASK);

    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_EUSB_RST_W1C, 1u);

    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_EUSB_SOFT_ENABLE);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_EUSB_SOFT_ENABLE, reg | 1u);

    /* Keep UTMI clock forced on during eUSB2 PHY & DWC3 bring-up so synchronous resets complete */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_UTMI_CLK_FORCE_EN);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_UTMI_CLK_FORCE_EN, reg | 1u);
    ops->delay_us(ops->ctx, 200u);

    XringDwc3Status phy_status = xring_dwc3_start_combophy(ops, cfg);
    if (phy_status != XR_DWC3_OK) {
        return xring_dwc3_fail(state, phy_status);
    }

    /* Force software VBUS valid: SEL=0, CC=1 */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_VBUS_VALID_CC_SEL);
    reg = (reg & ~XR_USBS_VBUS_SEL_BIT) | XR_USBS_VBUS_CC_BIT;
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_VBUS_VALID_CC_SEL, reg);

    /* Interrupt mask routing: always mask ADSP; unmask ACPU only when requested */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_INTR_MASK);
    reg |= XR_USBS_INTR_ADSP_MASK_BIT;
    if (cfg->enable_acpu_irq) {
        reg &= ~XR_USBS_INTR_ACPU_MASK_BIT;
    } else {
        reg |= XR_USBS_INTR_ACPU_MASK_BIT;
    }
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_INTR_MASK, reg);

    /* Release DWC3 controller reset & verify */
    ops->mmio_write32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_CTRL_RST_N_W1S, 1u);
    ops->delay_us(ops->ctx, 5000u);

    uint32_t ctrl_rst = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_CTRL_RST_N_RO);
    if ((ctrl_rst & 1u) == 0u) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_CTRL_RST);
    }
    state->sctrl_debug = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_DEBUG_STATUS);
    state->sctrl_pclk_ready = ops->mmio_read32(ops->ctx, XR_USB_BLK_USB_SCTRL, XR_USBS_PIPE_MX_PCLK_READY);
    state->stage = 5u;

    /* Gate 6: DWC_usb31 v2.00a (0xE1AC0000) identification */
    uint32_t ver_num = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_USB31_VER_NUMBER);
    uint32_t ver_type = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_USB31_VER_TYPE);
    state->dwc3_ver_number = ver_num;
    state->dwc3_ver_type = ver_type;
    if (ver_num != XR_DWC3_EXPECTED_VER_NUMBER || ver_type != XR_DWC3_EXPECTED_VER_TYPE) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_DWC3_ID);
    }
    state->dwc3_gsnpsid = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GSNPSID);
    state->dwc3_hwparams0 = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GHWPARAMS0);
    state->dwc3_hwparams3 = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GHWPARAMS3);
    state->dwc3_num_eps = xring_dwc3_decode_num_eps(state->dwc3_hwparams3);
    state->stage = 6u;

    /*
     * Mandatory BEFORE DCTL.CSFTRST on Synopsys DWC_usb31 (verified live on XRING O1):
     *   1. Un-suspend USB2 & USB3 PHY clocks (GUSB2PHYCFG0.SUSPHY=0, GUSB3PIPECTL0.SUSPHY=0),
     *      disable clock gating (GCTL.DSBLCLKGTNG=1), and select Device mode (PRTCAPDIR=2).
     *   2. Run Synopsys GCTL.CORESOFTRESET + PHYSOFTRST pulse so PHY/core clocks synchronize.
     *   3. Re-apply XRING O1 quirks + clear SUSPHY before pulsing DCTL.CSFTRST; otherwise
     *      DCTL.CSFTRST hangs waiting for gated utmi_clk / pipe_clk edges!
     */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GCTL);
    reg |= XR_DWC3_GCTL_DSBLCLKGTNG | XR_DWC3_GCTL_CORESOFTRESET;
    reg = (reg & ~XR_DWC3_GCTL_PRTCAPDIR_MASK) | (XR_DWC3_GCTL_PRTCAP_DEVICE << XR_DWC3_GCTL_PRTCAPDIR_SHIFT);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GCTL, reg);

    uint32_t u2cfg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0);
    u2cfg &= ~(XR_DWC3_GUSB2PHYCFG_SUSPHY | XR_DWC3_GUSB2PHYCFG_ENBLSLPM);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0, u2cfg | XR_DWC3_GUSB2PHYCFG_PHYSOFTRST);

    uint32_t u3ctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0);
    u3ctl &= ~XR_DWC3_GUSB3PIPECTL_SUSPHY;
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0, u3ctl | XR_DWC3_GUSB3PIPECTL_PHYSOFTRST);
    ops->delay_us(ops->ctx, 2000u);

    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0, u2cfg & ~XR_DWC3_GUSB2PHYCFG_PHYSOFTRST);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0, u3ctl & ~XR_DWC3_GUSB3PIPECTL_PHYSOFTRST);
    ops->delay_us(ops->ctx, 2000u);

    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GCTL);
    reg &= ~XR_DWC3_GCTL_CORESOFTRESET;
    reg |= XR_DWC3_GCTL_DSBLCLKGTNG;
    reg = (reg & ~XR_DWC3_GCTL_PRTCAPDIR_MASK) | (XR_DWC3_GCTL_PRTCAP_DEVICE << XR_DWC3_GCTL_PRTCAPDIR_SHIFT);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GCTL, reg);
    ops->delay_us(ops->ctx, 1000u);

    /* Mandatory XRING O1 DWC3 quirks (xr-usb-hsphy.c:287-308) */
    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GBMUCTL);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GBMUCTL, reg & ~XR_DWC3_GBMUCTL_ACTIVE_ID_EN);

    reg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUCTL1);
    reg |= (XR_DWC3_GUCTL1_HW_LPM_HLE_DIS | XR_DWC3_GUCTL1_HW_LPM_CAP_DIS);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUCTL1, reg);

    u2cfg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0);
    u2cfg &= ~(XR_DWC3_GUSB2PHYCFG_SUSPHY | XR_DWC3_GUSB2PHYCFG_ENBLSLPM);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0, u2cfg);

    u3ctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0);
    u3ctl &= ~XR_DWC3_GUSB3PIPECTL_SUSPHY;
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0, u3ctl);

    state->dwc3_gctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GCTL);
    state->dwc3_gusb2phycfg0 = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB2PHYCFG0);
    state->dwc3_gusb3pipectl0 = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GUSB3PIPECTL0);

    /* DWC3 Device Soft Reset (DCTL.CSFTRST) now that clocks & Device mode are active */
    uint32_t dctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL);
    dctl = (dctl & ~XR_DWC3_DCTL_RUN_STOP) | XR_DWC3_DCTL_CSFTRST;
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL, dctl);

    bool reset_done = false;
    for (uint32_t i = 0u; i < 1000u; i++) {
        dctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL);
        if ((dctl & XR_DWC3_DCTL_CSFTRST) == 0u) {
            reset_done = true;
            break;
        }
        ops->delay_us(ops->ctx, 50u);
    }
    state->dwc3_dctl = dctl;
    if (!reset_done) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_CSFTRST_TIMEOUT);
    }
    state->stage = 7u;

    /* Configure Event Buffer 0 (non-coherent 64B-aligned DMA buffer) */
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTADRLO0, (uint32_t)(cfg->evnt_buf_pa & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTADRHI0, (uint32_t)(cfg->evnt_buf_pa >> 32u));
    uint32_t evnt_siz = cfg->evnt_buf_size & XR_DWC3_GEVNTSIZ_SIZE_MASK;
    if (!cfg->enable_acpu_irq) {
        evnt_siz |= XR_DWC3_GEVNTSIZ_INTMASK;
    }
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTSIZ0, evnt_siz);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTCOUNT0, 0u);

    /* Configure Device Speed = USB2 High-Speed (0), Device Address = 0 */
    uint32_t dcfg = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCFG);
    dcfg &= ~(XR_DWC3_DCFG_DEVSPD_MASK | XR_DWC3_DCFG_DEVADDR_MASK);
    dcfg |= XR_DWC3_DCFG_DEVSPD_HS;
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCFG, dcfg);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DEVTEN, XR_DWC3_DEVTEN_BASIC_MASK);
    state->stage = 8u;

    if (cfg->assert_run_stop) {
        dctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL);
        ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL, dctl | XR_DWC3_DCTL_RUN_STOP);
    }
    state->dwc3_dsts = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DSTS);
    state->stage = 9u;
    return XR_DWC3_OK;
}

static inline XringDwc3Status xring_dwc3_quiesce(
    const XringDwc3Ops *ops,
    XringDwc3State *state)
{
    if (ops == NULL || ops->mmio_read32 == NULL || ops->mmio_write32 == NULL || ops->delay_us == NULL) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_INVALID_ARG);
    }

    /* Mask Event Buffer 0 interrupts & disable device events */
    uint32_t evnt_siz = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTSIZ0);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_GEVNTSIZ0, evnt_siz | XR_DWC3_GEVNTSIZ_INTMASK);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DEVTEN, 0u);

    /* Clear RUN_STOP and wait for DSTS.DEVCTRLHLT == 1 */
    uint32_t dctl = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL);
    ops->mmio_write32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DCTL, dctl & ~XR_DWC3_DCTL_RUN_STOP);

    bool halted = false;
    for (uint32_t i = 0u; i < 1000u; i++) {
        uint32_t dsts = ops->mmio_read32(ops->ctx, XR_USB_BLK_DWC3, XR_DWC3_DSTS);
        if (state != NULL) {
            state->dwc3_dsts = dsts;
        }
        if ((dsts & XR_DWC3_DSTS_DEVCTRLHLT) != 0u) {
            halted = true;
            break;
        }
        ops->delay_us(ops->ctx, 50u);
    }
    if (!halted) {
        return xring_dwc3_fail(state, XR_DWC3_ERR_HALT_TIMEOUT);
    }
    return XR_DWC3_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_DWC3_CORE_H */
