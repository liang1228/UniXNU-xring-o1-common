// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Host ASan/UBSan unit tests for XringDwc3Core.h (XRING O1 USB2-HS Device Mode).
 */
#include "XringDwc3Core.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint16_t mock_firmware[] = {0x081du, 0xffffu};

typedef struct {
    uint32_t hss1_clkgt0_ro;
    uint32_t hss1_clkgt2_ro;
    uint32_t hss1_rst0_ro;
    bool     hss1_clk_stick_zero;
    bool     hss1_rst_stick_zero;

    uint32_t lpis_pdom_req;
    uint32_t lpis_pdom_idle;
    int      lpis_idle_clear_after;
    int      lpis_idle_polls;

    uint32_t usbs_version;
    uint32_t usbs_vbus_sel;
    uint32_t usbs_intr_mask;
    uint32_t usbs_ctrl_rst_ro;
    bool     usbs_ctrl_rst_stick_zero;
    uint32_t usbs_pll_cpbias;
    uint32_t usbs_eusb_en;
    uint32_t usbs_iddq;
    uint32_t usbs_eusb_rst_ro;
    uint32_t usbs_utmi_clk_force;
    uint32_t usbs_debug_status;
    uint32_t usbs_pclk_ready;
    uint32_t usbs_phy_test;
    uint32_t combophy_boot;
    uint32_t combophy_fw_words;
    uint32_t combophy_tca_timeout;
    bool     combophy_released;
    bool     combophy_power_off;
    bool     combophy_sram_stuck;
    uint32_t usbs_access_count;

    uint32_t dwc3_gctl;
    uint32_t dwc3_guctl1;
    uint32_t dwc3_gsnpsid;
    uint32_t dwc3_ghwparams0;
    uint32_t dwc3_ghwparams3;
    uint32_t dwc3_gbmuctl;
    uint32_t dwc3_ver_number;
    uint32_t dwc3_ver_type;
    uint32_t dwc3_gusb2phycfg0;
    uint32_t dwc3_gusb3pipectl0;
    uint32_t dwc3_gevntadrlo0;
    uint32_t dwc3_gevntadrhi0;
    uint32_t dwc3_gevntsizo0;
    uint32_t dwc3_gevntcount0;
    uint32_t dwc3_dcfg;
    uint32_t dwc3_dctl;
    uint32_t dwc3_devten;
    uint32_t dwc3_dsts;
    int      dwc3_csftrst_clear_after;
    int      dwc3_csftrst_polls;
    int      dwc3_halt_after;
    int      dwc3_halt_polls;
    uint32_t dwc3_access_count;

    uint8_t  ptn_regs[32];
    bool     ptn_i2c_fail;
    uint8_t  ptn_write_log_reg[16];
    uint8_t  ptn_write_log_val[16];
    uint32_t ptn_write_count;

    bool     gpio_fail;
    uint32_t gpio_last_pin;
    bool     gpio_last_high;
    uint32_t gpio_call_count;

    uint64_t total_delay_us;
} MockUsbHw;

static void mock_hw_init_live_defaults(MockUsbHw *hw)
{
    memset(hw, 0, sizeof(*hw));
    /* Matches Stage-7I live EDK2 handoff state */
    hw->hss1_clkgt0_ro = 0x02C3003Eu;
    hw->hss1_clkgt2_ro = 0x00000003u;
    hw->hss1_rst0_ro   = 0x00340081u;

    hw->lpis_pdom_req  = 0x00000000u;
    hw->lpis_pdom_idle = 0x00000000u;

    hw->usbs_version    = 0xFFFF0001u;
    hw->usbs_vbus_sel   = 0x00000001u;
    hw->usbs_pll_cpbias = 0x0000007Fu;
    hw->usbs_iddq       = 0x00000001u;
    hw->usbs_phy_test   = 0x00000002u;
    hw->usbs_eusb_rst_ro = 0x00000001u;

    /* Matches Stage-7I live DWC_usb31 v2.00a values */
    hw->dwc3_gctl        = 0x00112004u;
    hw->dwc3_guctl1      = 0x00000000u;
    hw->dwc3_gsnpsid     = 0x33313130u;
    hw->dwc3_ghwparams0  = 0x4020804Au;
    hw->dwc3_ghwparams3  = 0x904200B6u; /* 22 EPs (bits 17:12 = 0x16 = 22 -> wait check exact bits!) */
    hw->dwc3_gbmuctl     = 0x00000002u;
    hw->dwc3_ver_number  = XR_DWC3_EXPECTED_VER_NUMBER;
    hw->dwc3_ver_type    = XR_DWC3_EXPECTED_VER_TYPE;
    hw->dwc3_gusb2phycfg0 = 0x02102540u; /* SUSPHY(6)=1, ENBLSLPM(8)=1 */
    hw->dwc3_gusb3pipectl0 = 0x01020002u; /* SUSPHY(17)=1 */
    hw->usbs_pclk_ready = 1u;
    hw->combophy_boot = XR_USBS_COMBOPHY_BOOT_MODE_MASK;
    hw->dwc3_dcfg        = 0x00080805u;
    hw->dwc3_dctl        = 0x00F00000u;
    hw->dwc3_dsts        = 0x00420004u; /* DEVCTRLHLT(22)=1 */
    hw->dwc3_csftrst_clear_after = 2;
    hw->dwc3_halt_after = 2;

    /* Matches Stage-7I live PTN3222 @ 0x4F */
    hw->ptn_regs[XR_PTN_REG_REVISION_ID] = 0xA2u;
    hw->ptn_regs[XR_PTN_REG_CHIP_ID_0]   = 0x22u;
    hw->ptn_regs[XR_PTN_REG_CHIP_ID_1]   = 0x32u;
    hw->ptn_regs[XR_PTN_REG_CHIP_ID_2]   = 0x11u;
}

static uint32_t mock_mmio_rd(void *ctx, XringUsbBlock blk, uint32_t off)
{
    MockUsbHw *hw = (MockUsbHw *)ctx;
    switch (blk) {
    case XR_USB_BLK_HSS1_CRG:
        if (off == XR_HSS1_CLKGT0_RO) return hw->hss1_clkgt0_ro;
        if (off == XR_HSS1_CLKGT2_RO) return hw->hss1_clkgt2_ro;
        if (off == XR_HSS1_RST0_RO)   return hw->hss1_rst0_ro;
        return 0u;
    case XR_USB_BLK_LPIS_ACTRL:
        if (off == XR_LPIS_HSS1_BUS_PDOM_REQ) return hw->lpis_pdom_req;
        if (off == XR_LPIS_HSS1_BUS_PDOM_IDLE) {
            if (hw->lpis_pdom_idle != 0u && hw->lpis_idle_clear_after > 0) {
                hw->lpis_idle_polls++;
                if (hw->lpis_idle_polls >= hw->lpis_idle_clear_after) {
                    hw->lpis_pdom_idle = 0u;
                }
            }
            return hw->lpis_pdom_idle;
        }
        return 0u;
    case XR_USB_BLK_USB_SCTRL:
        hw->usbs_access_count++;
        switch (off) {
        case XR_USBS_VERSION:           return hw->usbs_version;
        case XR_USBS_DEBUG_STATUS:      return hw->usbs_debug_status;
        case XR_USBS_PIPE_MX_PCLK_READY:return hw->usbs_pclk_ready;
        case XR_USBS_VBUS_VALID_CC_SEL: return hw->usbs_vbus_sel;
        case XR_USBS_INTR_MASK:         return hw->usbs_intr_mask;
        case XR_USBS_CTRL_RST_N_RO:     return hw->usbs_ctrl_rst_ro;
        case XR_USBS_PHY_PLL_CPBIAS:    return hw->usbs_pll_cpbias;
        case XR_USBS_EUSB_SOFT_ENABLE:  return hw->usbs_eusb_en;
        case XR_USBS_TEST_IDDQ:         return hw->usbs_iddq;
        case XR_USBS_EUSB_RST_RO:       return hw->usbs_eusb_rst_ro;
        case XR_USBS_UTMI_CLK_FORCE_EN: return hw->usbs_utmi_clk_force;
        case XR_USBS_PHY_TEST_MODE:     return hw->usbs_phy_test;
        case XR_USBS_COMBOPHY_POWER_EN:
            return hw->combophy_power_off ? 0u : XR_USBS_COMBOPHY_POWER_MASK;
        case XR_USBS_COMBOPHY_SRAM_INIT:
            return hw->combophy_released && !hw->combophy_sram_stuck;
        case XR_USBS_COMBOPHY_SRAM_BOOT: return hw->combophy_boot;
        default:                        return 0u;
        }
    case XR_USB_BLK_DWC3:
        hw->dwc3_access_count++;
        switch (off) {
        case XR_DWC3_GCTL:             return hw->dwc3_gctl;
        case XR_DWC3_GUCTL1:           return hw->dwc3_guctl1;
        case XR_DWC3_GSNPSID:          return hw->dwc3_gsnpsid;
        case XR_DWC3_GHWPARAMS0:       return hw->dwc3_ghwparams0;
        case XR_DWC3_GHWPARAMS3:       return hw->dwc3_ghwparams3;
        case XR_DWC3_GBMUCTL:          return hw->dwc3_gbmuctl;
        case XR_DWC3_USB31_VER_NUMBER: return hw->dwc3_ver_number;
        case XR_DWC3_USB31_VER_TYPE:   return hw->dwc3_ver_type;
        case XR_DWC3_GUSB2PHYCFG0:     return hw->dwc3_gusb2phycfg0;
        case XR_DWC3_GUSB3PIPECTL0:    return hw->dwc3_gusb3pipectl0;
        case XR_DWC3_GEVNTADRLO0:      return hw->dwc3_gevntadrlo0;
        case XR_DWC3_GEVNTADRHI0:      return hw->dwc3_gevntadrhi0;
        case XR_DWC3_GEVNTSIZ0:        return hw->dwc3_gevntsizo0;
        case XR_DWC3_GEVNTCOUNT0:      return hw->dwc3_gevntcount0;
        case XR_DWC3_DCFG:             return hw->dwc3_dcfg;
        case XR_DWC3_DCTL:
            /* Model real XRING O1 silicon: CSFTRST only self-clears when PHY clocks are un-suspended & Device mode set */
            if ((hw->dwc3_dctl & XR_DWC3_DCTL_CSFTRST) != 0u && hw->dwc3_csftrst_clear_after > 0 &&
                (hw->dwc3_gusb2phycfg0 & XR_DWC3_GUSB2PHYCFG_SUSPHY) == 0u &&
                (hw->dwc3_gusb3pipectl0 & XR_DWC3_GUSB3PIPECTL_SUSPHY) == 0u &&
                (hw->dwc3_gctl & XR_DWC3_GCTL_DSBLCLKGTNG) != 0u &&
                (hw->dwc3_gctl & XR_DWC3_GCTL_CORESOFTRESET) == 0u &&
                ((hw->dwc3_gctl & XR_DWC3_GCTL_PRTCAPDIR_MASK) >> XR_DWC3_GCTL_PRTCAPDIR_SHIFT) == XR_DWC3_GCTL_PRTCAP_DEVICE) {
                hw->dwc3_csftrst_polls++;
                if (hw->dwc3_csftrst_polls >= hw->dwc3_csftrst_clear_after) {
                    hw->dwc3_dctl &= ~XR_DWC3_DCTL_CSFTRST;
                }
            }
            return hw->dwc3_dctl;
        case XR_DWC3_DEVTEN:           return hw->dwc3_devten;
        case XR_DWC3_DSTS:
            if ((hw->dwc3_dctl & XR_DWC3_DCTL_RUN_STOP) == 0u &&
                (hw->dwc3_dsts & XR_DWC3_DSTS_DEVCTRLHLT) == 0u &&
                hw->dwc3_halt_after > 0) {
                hw->dwc3_halt_polls++;
                if (hw->dwc3_halt_polls >= hw->dwc3_halt_after) {
                    hw->dwc3_dsts |= XR_DWC3_DSTS_DEVCTRLHLT;
                }
            }
            return hw->dwc3_dsts;
        default:                       return 0u;
        }
    case XR_USB_BLK_COMBOPHY_TCA:
        assert((hw->hss1_rst0_ro & XR_HSS1_RST0_USB_MASK) == XR_HSS1_RST0_USB_MASK);
        assert(hw->combophy_released && off == XR_USB_TCA_TIMEOUT_REG);
        return hw->combophy_tca_timeout;
    case XR_USB_BLK_COMBOPHY_APB:
    case XR_USB_BLK_COUNT:
        break;
    }
    return 0u;
}

static void mock_mmio_wr(void *ctx, XringUsbBlock blk, uint32_t off, uint32_t val)
{
    MockUsbHw *hw = (MockUsbHw *)ctx;
    switch (blk) {
    case XR_USB_BLK_HSS1_CRG:
        if (off == XR_HSS1_CLKGT0_W1S && !hw->hss1_clk_stick_zero) hw->hss1_clkgt0_ro |= val;
        if (off == XR_HSS1_CLKGT2_W1S) hw->hss1_clkgt2_ro |= val;
        if (off == XR_HSS1_RST0_W1S && !hw->hss1_rst_stick_zero) hw->hss1_rst0_ro |= val;
        break;
    case XR_USB_BLK_LPIS_ACTRL:
        if (off == XR_LPIS_HSS1_BUS_PDOM_REQ) {
            uint32_t mask = val >> 16;
            hw->lpis_pdom_req = (hw->lpis_pdom_req & ~mask) | (val & mask);
        }
        break;
    case XR_USB_BLK_USB_SCTRL:
        hw->usbs_access_count++;
        switch (off) {
        case XR_USBS_VBUS_VALID_CC_SEL: hw->usbs_vbus_sel = val; break;
        case XR_USBS_INTR_MASK:         hw->usbs_intr_mask = val; break;
        case XR_USBS_CTRL_RST_N_W1S:
            assert(hw->combophy_boot == XR_USBS_COMBOPHY_SRAM_DONE_BIT);
            if (!hw->usbs_ctrl_rst_stick_zero) hw->usbs_ctrl_rst_ro |= val;
            break;
        case XR_USBS_CTRL_RST_N_W1C:    hw->usbs_ctrl_rst_ro &= ~val; break;
        case XR_USBS_PHY_PLL_CPBIAS:    hw->usbs_pll_cpbias = val; break;
        case XR_USBS_EUSB_SOFT_ENABLE:  hw->usbs_eusb_en = val; break;
        case XR_USBS_TEST_IDDQ:         hw->usbs_iddq = val; break;
        case XR_USBS_EUSB_RST_W1S:      hw->usbs_eusb_rst_ro |= val; break;
        case XR_USBS_EUSB_RST_W1C:      hw->usbs_eusb_rst_ro &= ~val; break;
        case XR_USBS_UTMI_CLK_FORCE_EN: hw->usbs_utmi_clk_force = val; break;
        case XR_USBS_PHY_TEST_MODE:     hw->usbs_phy_test = val; break;
        case XR_USBS_COMBOPHY_RESET_W1C: hw->combophy_released = (val == 1u); break;
        case XR_USBS_COMBOPHY_SRAM_BOOT:
            if (val & XR_USBS_COMBOPHY_SRAM_DONE_BIT) {
                assert(hw->combophy_fw_words == sizeof(mock_firmware) / sizeof(mock_firmware[0]));
            }
            hw->combophy_boot = val;
            break;
        default: break;
        }
        break;
    case XR_USB_BLK_DWC3:
        hw->dwc3_access_count++;
        switch (off) {
        case XR_DWC3_GCTL:          hw->dwc3_gctl = val; break;
        case XR_DWC3_GUCTL1:        hw->dwc3_guctl1 = val; break;
        case XR_DWC3_GBMUCTL:       hw->dwc3_gbmuctl = val; break;
        case XR_DWC3_GUSB2PHYCFG0:  hw->dwc3_gusb2phycfg0 = val; break;
        case XR_DWC3_GUSB3PIPECTL0: hw->dwc3_gusb3pipectl0 = val; break;
        case XR_DWC3_GEVNTADRLO0:   hw->dwc3_gevntadrlo0 = val; break;
        case XR_DWC3_GEVNTADRHI0:   hw->dwc3_gevntadrhi0 = val; break;
        case XR_DWC3_GEVNTSIZ0:     hw->dwc3_gevntsizo0 = val; break;
        case XR_DWC3_GEVNTCOUNT0:   hw->dwc3_gevntcount0 = val; break;
        case XR_DWC3_DCFG:          hw->dwc3_dcfg = val; break;
        case XR_DWC3_DCTL:
            hw->dwc3_dctl = val;
            if ((val & XR_DWC3_DCTL_RUN_STOP) != 0u) {
                hw->dwc3_dsts &= ~XR_DWC3_DSTS_DEVCTRLHLT;
            }
            break;
        case XR_DWC3_DEVTEN:        hw->dwc3_devten = val; break;
        default: break;
        }
        break;
    case XR_USB_BLK_COMBOPHY_TCA:
        assert(off == XR_USB_TCA_TIMEOUT_REG);
        hw->combophy_tca_timeout = val;
        break;
    case XR_USB_BLK_COMBOPHY_APB:
        assert(hw->combophy_released && !hw->combophy_sram_stuck);
        assert(hw->combophy_fw_words < sizeof(mock_firmware) / sizeof(mock_firmware[0]));
        assert(off == XR_USB_COMBOPHY_FW_OFFSET + 4u * hw->combophy_fw_words);
        assert(val == mock_firmware[hw->combophy_fw_words]);
        ++hw->combophy_fw_words;
        break;
    case XR_USB_BLK_COUNT:
        break;
    }
}

static void mock_delay_us(void *ctx, uint32_t us)
{
    ((MockUsbHw *)ctx)->total_delay_us += us;
}

static bool mock_gpio_set(void *ctx, uint32_t gpio, bool high)
{
    MockUsbHw *hw = (MockUsbHw *)ctx;
    hw->gpio_call_count++;
    hw->gpio_last_pin = gpio;
    hw->gpio_last_high = high;
    return !hw->gpio_fail;
}

static bool mock_i2c_rd(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *out_val)
{
    MockUsbHw *hw = (MockUsbHw *)ctx;
    if (hw->ptn_i2c_fail || addr7 != XR_USB_PTN3222_ADDR7 || reg >= sizeof(hw->ptn_regs)) {
        return false;
    }
    *out_val = hw->ptn_regs[reg];
    return true;
}

static bool mock_i2c_wr(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val)
{
    MockUsbHw *hw = (MockUsbHw *)ctx;
    if (hw->ptn_i2c_fail || addr7 != XR_USB_PTN3222_ADDR7 || reg >= sizeof(hw->ptn_regs)) {
        return false;
    }
    hw->ptn_regs[reg] = val;
    if (hw->ptn_write_count < 16u) {
        hw->ptn_write_log_reg[hw->ptn_write_count] = reg;
        hw->ptn_write_log_val[hw->ptn_write_count] = val;
        hw->ptn_write_count++;
    }
    return true;
}

static XringDwc3Ops make_ops(MockUsbHw *hw)
{
    XringDwc3Ops ops;
    ops.ctx = hw;
    ops.mmio_read32 = mock_mmio_rd;
    ops.mmio_write32 = mock_mmio_wr;
    ops.delay_us = mock_delay_us;
    ops.gpio_set_output = mock_gpio_set;
    ops.i2c_read8 = mock_i2c_rd;
    ops.i2c_write8 = mock_i2c_wr;
    return ops;
}

static void test_helpers_and_validation(void)
{
    /* Live Stage-7I violin GHWPARAMS3 = 0x904200B6 -> bits[17:12]=0x20 (32 EPs), bits[22:18]=0x10 (16 IN EPs) */
    assert(xring_dwc3_decode_num_eps(0x904200B6u) == 32u);
    assert(xring_dwc3_decode_num_in_eps(0x904200B6u) == 16u);

    assert(xring_dwc3_validate_event_buffer(0x110000000ULL, 4096u));
    assert(xring_dwc3_validate_event_buffer(0x110000040ULL, 64u));
    assert(!xring_dwc3_validate_event_buffer(0ULL, 4096u));
    assert(!xring_dwc3_validate_event_buffer(0x110000020ULL, 4096u)); /* not 64B aligned */
    assert(!xring_dwc3_validate_event_buffer(0x110000000ULL, 0u));
    assert(!xring_dwc3_validate_event_buffer(0x110000000ULL, 6u));    /* not multiple of 4 */
    assert(!xring_dwc3_validate_event_buffer(0x110000000ULL, 65536u)); /* > 65532 */
}

static void test_golden_bringup_and_quiesce(void)
{
    MockUsbHw hw;
    mock_hw_init_live_defaults(&hw);
    XringDwc3Ops ops = make_ops(&hw);
    XringDwc3Config cfg = {
        .evnt_buf_pa = 0x123456780ULL,
        .evnt_buf_size = 4096u,
        .combophy_firmware = mock_firmware,
        .combophy_words = sizeof(mock_firmware) / sizeof(mock_firmware[0]),
        .configure_ptn3222 = true,
        .enable_acpu_irq = false,
        .assert_run_stop = true,
    };
    XringDwc3State st;
    memset(&st, 0, sizeof(st));

    XringDwc3Status rc = xring_dwc3_bring_up(&ops, &cfg, &st);
    assert(rc == XR_DWC3_OK);
    assert(st.stage == 9u);
    assert(st.last_error == XR_DWC3_OK);
    assert(st.sctrl_version == 0xFFFF0001u);
    assert(st.dwc3_ver_number == XR_DWC3_EXPECTED_VER_NUMBER);
    assert(st.dwc3_ver_type == XR_DWC3_EXPECTED_VER_TYPE);
    assert(st.ptn_rev_id == 0xA2u);
    assert(st.ptn_chip_id == XR_PTN3222_EXPECTED_CHIP_ID);

    /* Verify HSS1_CRG clocks & resets */
    assert((hw.hss1_clkgt0_ro & XR_HSS1_CLKGT0_USB_MASK) == XR_HSS1_CLKGT0_USB_MASK);
    assert((hw.hss1_clkgt2_ro & XR_HSS1_CLKGT2_USB_MASK) == XR_HSS1_CLKGT2_USB_MASK);
    assert((hw.hss1_rst0_ro & XR_HSS1_RST0_USB_MASK) == XR_HSS1_RST0_USB_MASK);

    /* Verify GPIO_154 released HIGH & exact 5 PTN3222 writes in order */
    assert(hw.gpio_call_count == 1u);
    assert(hw.gpio_last_pin == XR_USB_PTN3222_RESET_GPIO);
    assert(hw.gpio_last_high == true);
    assert(hw.ptn_write_count == XR_PTN3222_DEVICE_TUNE_COUNT);
    for (uint32_t i = 0; i < XR_PTN3222_DEVICE_TUNE_COUNT; i++) {
        assert(hw.ptn_write_log_reg[i] == kXringPtn3222DeviceTune[i].reg);
        assert(hw.ptn_write_log_val[i] == kXringPtn3222DeviceTune[i].val);
    }

    /* Verify ComboPHY SRAM boot, eUSB enable, VBUS and controller reset. */
    assert((hw.usbs_iddq & 1u) == 0u);
    assert((hw.usbs_phy_test & XR_USBS_PHY_TEST_PWRDN_BIT) == 0u);
    assert((hw.usbs_pll_cpbias & XR_USBS_PLL_CPBIAS_MASK) == 0u);
    assert((hw.usbs_eusb_rst_ro & 1u) == 0u);
    assert((hw.usbs_eusb_en & 1u) == 1u);
    assert((hw.usbs_utmi_clk_force & 1u) == 1u);
    assert(hw.combophy_tca_timeout == XR_USB_TCA_TIMEOUT_MASK);
    assert(hw.combophy_boot == XR_USBS_COMBOPHY_SRAM_DONE_BIT);
    assert((hw.usbs_vbus_sel & XR_USBS_VBUS_SEL_BIT) == 0u);
    assert((hw.usbs_vbus_sel & XR_USBS_VBUS_CC_BIT) != 0u);
    assert((hw.usbs_ctrl_rst_ro & 1u) == 1u);
    /* ACPU masked (polled) and ADSP masked */
    assert((hw.usbs_intr_mask & XR_USBS_INTR_ACPU_MASK_BIT) != 0u);
    assert((hw.usbs_intr_mask & XR_USBS_INTR_ADSP_MASK_BIT) != 0u);

    /* Verify DWC3 quirks, Device Mode, High-Speed, Event Buffer 0, RUN_STOP */
    assert((hw.dwc3_gbmuctl & XR_DWC3_GBMUCTL_ACTIVE_ID_EN) == 0u);
    assert((hw.dwc3_gctl & XR_DWC3_GCTL_DSBLCLKGTNG) != 0u);
    assert(((hw.dwc3_gctl & XR_DWC3_GCTL_PRTCAPDIR_MASK) >> XR_DWC3_GCTL_PRTCAPDIR_SHIFT) == XR_DWC3_GCTL_PRTCAP_DEVICE);
    assert((hw.dwc3_guctl1 & (XR_DWC3_GUCTL1_HW_LPM_HLE_DIS | XR_DWC3_GUCTL1_HW_LPM_CAP_DIS)) ==
           (XR_DWC3_GUCTL1_HW_LPM_HLE_DIS | XR_DWC3_GUCTL1_HW_LPM_CAP_DIS));
    assert((hw.dwc3_gusb2phycfg0 & (XR_DWC3_GUSB2PHYCFG_SUSPHY | XR_DWC3_GUSB2PHYCFG_ENBLSLPM | XR_DWC3_GUSB2PHYCFG_PHYSOFTRST)) == 0u);
    assert((hw.dwc3_gusb3pipectl0 & (XR_DWC3_GUSB3PIPECTL_SUSPHY | XR_DWC3_GUSB3PIPECTL_PHYSOFTRST)) == 0u);
    assert(hw.dwc3_gevntadrlo0 == 0x23456780u);
    assert(hw.dwc3_gevntadrhi0 == 0x00000001u);
    assert(hw.dwc3_gevntsizo0 == (4096u | XR_DWC3_GEVNTSIZ_INTMASK)); /* polled mode masks IRQ */
    assert((hw.dwc3_dcfg & XR_DWC3_DCFG_DEVSPD_MASK) == XR_DWC3_DCFG_DEVSPD_HS);
    assert((hw.dwc3_dctl & XR_DWC3_DCTL_RUN_STOP) != 0u);
    assert((hw.dwc3_dsts & XR_DWC3_DSTS_DEVCTRLHLT) == 0u);

    /* Verify clean quiesce() halts controller & masks event interrupts */
    rc = xring_dwc3_quiesce(&ops, &st);
    assert(rc == XR_DWC3_OK);
    assert((hw.dwc3_dctl & XR_DWC3_DCTL_RUN_STOP) == 0u);
    assert((hw.dwc3_dsts & XR_DWC3_DSTS_DEVCTRLHLT) != 0u);
    assert((hw.dwc3_gevntsizo0 & XR_DWC3_GEVNTSIZ_INTMASK) != 0u);
}

static void test_lpis_idle_exit_and_timeout(void)
{
    MockUsbHw hw;
    mock_hw_init_live_defaults(&hw);
    hw.lpis_pdom_idle = XR_LPIS_USB_IDLE_STATUS_MASK;
    hw.lpis_pdom_req = XR_LPIS_USB_IDLEREQ_BIT;
    hw.lpis_idle_clear_after = 3;

    XringDwc3Ops ops = make_ops(&hw);
    XringDwc3Config cfg = {
        .evnt_buf_pa = 0x110000000ULL,
        .evnt_buf_size = 4096u,
        .combophy_firmware = mock_firmware,
        .combophy_words = sizeof(mock_firmware) / sizeof(mock_firmware[0]),
        .configure_ptn3222 = false,
        .enable_acpu_irq = true,
        .assert_run_stop = false,
    };
    XringDwc3State st;
    memset(&st, 0, sizeof(st));

    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_OK);
    assert((hw.lpis_pdom_req & XR_LPIS_USB_IDLEREQ_BIT) == 0u);
    assert(hw.lpis_idle_polls == 3);
    assert((hw.usbs_intr_mask & XR_USBS_INTR_ACPU_MASK_BIT) == 0u);
    assert((hw.usbs_intr_mask & XR_USBS_INTR_ADSP_MASK_BIT) != 0u);
    assert(hw.dwc3_gevntsizo0 == 4096u); /* IRQ unmasked when enable_acpu_irq=true */
    assert((hw.dwc3_dctl & XR_DWC3_DCTL_RUN_STOP) == 0u);

    /* Timeout case: must abort BEFORE touching USB_SCTRL or DWC3! */
    mock_hw_init_live_defaults(&hw);
    hw.lpis_pdom_idle = XR_LPIS_USB_IDLE_STATUS_MASK;
    hw.lpis_idle_clear_after = 0; /* never clears */
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_BUS_IDLE_TIMEOUT);
    assert(hw.usbs_access_count == 0u);
    assert(hw.dwc3_access_count == 0u);
}

static void test_gate_failures_never_touch_downstream(void)
{
    MockUsbHw hw;
    XringDwc3Ops ops = make_ops(&hw);
    XringDwc3Config cfg = {
        .evnt_buf_pa = 0x110000000ULL,
        .evnt_buf_size = 4096u,
        .combophy_firmware = mock_firmware,
        .combophy_words = sizeof(mock_firmware) / sizeof(mock_firmware[0]),
        .configure_ptn3222 = true,
        .enable_acpu_irq = false,
        .assert_run_stop = false,
    };
    XringDwc3State st;

    /* 1. Clock gate stuck 0 -> abort before USB_SCTRL/DWC3 */
    mock_hw_init_live_defaults(&hw);
    hw.hss1_clk_stick_zero = true;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_CLK_GATE);
    assert(hw.usbs_access_count == 0u);
    assert(hw.dwc3_access_count == 0u);

    /* 2. Reset gate stuck 0 -> abort before USB_SCTRL/DWC3 */
    mock_hw_init_live_defaults(&hw);
    hw.hss1_rst_stick_zero = true;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_RST_GATE);
    assert(hw.usbs_access_count == 0u);
    assert(hw.dwc3_access_count == 0u);

    /* 3. PTN3222 wrong chip ID -> abort cleanly */
    mock_hw_init_live_defaults(&hw);
    hw.ptn_regs[XR_PTN_REG_CHIP_ID_0] = 0xFFu;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_PTN_ID);
    assert(hw.dwc3_access_count == 0u);

    /* 4. USB_SCTRL controller reset fails -> abort before DWC3 */
    mock_hw_init_live_defaults(&hw);
    hw.usbs_ctrl_rst_stick_zero = true;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_CTRL_RST);
    assert(hw.dwc3_access_count == 0u);

    /* 5. DWC3 bad version -> abort before soft reset */
    mock_hw_init_live_defaults(&hw);
    hw.dwc3_ver_number = 0xDEADBEEFu;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_DWC3_ID);

    /* 6. DWC3 CSFTRST timeout */
    mock_hw_init_live_defaults(&hw);
    hw.dwc3_csftrst_clear_after = 0; /* never clears */
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_CSFTRST_TIMEOUT);

    /* 7. Misaligned Event Buffer rejected upfront */
    mock_hw_init_live_defaults(&hw);
    cfg.evnt_buf_pa = 0x110000010ULL;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_EVNTBUF_INVALID);
    assert(hw.usbs_access_count == 0u);
    assert(hw.dwc3_access_count == 0u);
}

static void test_remaining_error_branches(void)
{
    MockUsbHw hw;
    XringDwc3Ops ops = make_ops(&hw);
    XringDwc3Config cfg = {
        .evnt_buf_pa = 0x110000000ULL,
        .evnt_buf_size = 4096u,
        .combophy_firmware = mock_firmware,
        .combophy_words = sizeof(mock_firmware) / sizeof(mock_firmware[0]),
        .configure_ptn3222 = true,
        .enable_acpu_irq = false,
        .assert_run_stop = true,
    };
    XringDwc3State st;

    /* 1. NULL ops / missing callbacks */
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(NULL, &cfg, &st) == XR_DWC3_ERR_INVALID_ARG);
    assert(xring_dwc3_quiesce(NULL, &st) == XR_DWC3_ERR_INVALID_ARG);
    XringDwc3Ops no_i2c = ops;
    no_i2c.i2c_read8 = NULL;
    assert(xring_dwc3_bring_up(&no_i2c, &cfg, &st) == XR_DWC3_ERR_INVALID_ARG);

    /* 2. GPIO failure aborts at stage 3 before SCTRL/DWC3 */
    mock_hw_init_live_defaults(&hw);
    hw.gpio_fail = true;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_PTN_GPIO);
    assert(st.stage == 3u && hw.usbs_access_count == 0u && hw.dwc3_access_count == 0u);

    /* 3. PTN3222 I2C NACK aborts cleanly */
    mock_hw_init_live_defaults(&hw);
    hw.ptn_i2c_fail = true;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_PTN_I2C);
    assert(hw.usbs_access_count == 0u && hw.dwc3_access_count == 0u);

    /* 4. Dead USB_SCTRL (0xFFFFFFFF) aborts before DWC3 */
    mock_hw_init_live_defaults(&hw);
    hw.usbs_version = 0xFFFFFFFFu;
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_SCTRL_DEAD);
    assert(hw.dwc3_access_count == 0u);

    mock_hw_init_live_defaults(&hw);
    hw.combophy_power_off = true;
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_COMBOPHY_POWER);
    assert(hw.dwc3_access_count == 0u && hw.combophy_fw_words == 0u);

    mock_hw_init_live_defaults(&hw);
    hw.combophy_sram_stuck = true;
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_ERR_COMBOPHY_SRAM);
    assert(hw.dwc3_access_count == 0u && hw.combophy_fw_words == 0u);

    /* 5. quiesce() halt timeout returns XR_DWC3_ERR_HALT_TIMEOUT */
    mock_hw_init_live_defaults(&hw);
    hw.dwc3_halt_after = 0; /* never sets DEVCTRLHLT */
    memset(&st, 0, sizeof(st));
    assert(xring_dwc3_bring_up(&ops, &cfg, &st) == XR_DWC3_OK);
    assert(xring_dwc3_quiesce(&ops, &st) == XR_DWC3_ERR_HALT_TIMEOUT);
    assert(st.last_error == XR_DWC3_ERR_HALT_TIMEOUT);
}

int main(void)
{
    test_helpers_and_validation();
    test_golden_bringup_and_quiesce();
    test_lpis_idle_exit_and_timeout();
    test_gate_failures_never_touch_downstream();
    test_remaining_error_branches();
    printf("test_xring_dwc3_core: ALL 5 SUITES PASSED\n");
    return 0;
}
