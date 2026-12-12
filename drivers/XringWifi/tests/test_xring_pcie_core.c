// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "XringPcieCore.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MockPcieHw {
    uint32_t peri_iom_113;
    uint32_t peri_iom_115;
    uint32_t hss2_iom_222;
    uint32_t hss2_iom_223;
    uint32_t gpio[3];

    uint32_t peri_clkdiv23;
    uint32_t peri_clkgt0;
    uint32_t hss2_clkdiv1;
    uint32_t hss2_clkdiv2;
    uint32_t hss2_clkgt0;
    uint32_t hss2_rst0;
    uint32_t pll_locked;
    uint64_t ffa_vco_seen;
    int      ffa_fail;

    uint32_t pctrl_mem_sd;
    uint32_t phy_misc_cfg;
    uint32_t phy_rx0_cfg;
    uint32_t phy_rx1_cfg;
    uint32_t phy_sys_top;
    uint32_t phy_ext_ld_done;
    uint32_t fw_written;
    uint32_t fw_first_word;
    uint32_t fw_last_word;

    uint32_t ctrl_core;
    uint32_t ctrl_pm0;
    uint32_t ctrl_perst_ovrd;
    uint32_t ctrl_l12_doze;
    uint32_t ltssm_polls;
    int      fail_link;

    uint32_t smmu_tcu_cg_ok;
    uint32_t smmu_tcu_pd_ok;
    uint32_t smmu_tbu1_cg_ok;
    uint32_t smmu_tbu1_pd_ok;

    uint32_t dbi_regs[0x1000 / 4];
    uint32_t atu_regs[0x800 / 4];
    uint32_t ep_cfg[0x100 / 4];
    uint32_t ep_bar0_mask_lo;
    uint32_t ep_bar0_mask_hi;
    uint32_t ep_bar2_mask;
    int      ep_bar0_sizing_lo;
    int      ep_bar0_sizing_hi;
    int      ep_bar2_sizing;
    uint32_t ep_crs_left;
    uint32_t ep_bar0_mem[4];
} MockPcieHw;

static uint32_t mock_rd32(void *ctx, XringPcieBlock blk, uint32_t off)
{
    MockPcieHw *hw = (MockPcieHw *)ctx;
    switch (blk) {
    case XR_PCIE_BLK_PERI_IOM:
        if (off == XR_IOM_GPIO_113_OFF) return hw->peri_iom_113;
        if (off == XR_IOM_GPIO_115_OFF) return hw->peri_iom_115;
        return 0u;
    case XR_PCIE_BLK_HSS2_IOM:
        if (off == XR_IOM_GPIO_222_OFF) return hw->hss2_iom_222;
        if (off == XR_IOM_GPIO_223_OFF) return hw->hss2_iom_223;
        return 0u;
    case XR_PCIE_BLK_PERI_CRG:
        if (off == XR_PERI_CRG_PERISTAT2) return XR_PERI_CRG_DIV_DONE_AUX;
        return 0u;
    case XR_PCIE_BLK_HSS2_CRG:
        if (off == XR_HSS2_CRG_CLKST0) return XR_HSS2_CRG_DIV_DONE_FW;
        if (off == XR_HSS2_CRG_RST0_RO) return hw->hss2_rst0;
        if (off == XR_HSS2_CRG_PCIE_PLL_LOCK) return hw->pll_locked;
        return 0u;
    case XR_PCIE_BLK_HSS2_TOP:
        if (off == XR_HSS2_TOP_TCU_QCH_CG_STATE) return hw->smmu_tcu_cg_ok ? XR_SMMU_QACCEPTN_CG_ST : 0u;
        if (off == XR_HSS2_TOP_TCU_QCH_PD_STATE) return hw->smmu_tcu_pd_ok ? XR_SMMU_QACCEPTN_PD : 0u;
        if (off == XR_HSS2_TOP_TBU1_QCH_CG_STATE) return hw->smmu_tbu1_cg_ok ? XR_SMMU_QACCEPTN_CG_ST : 0u;
        if (off == XR_HSS2_TOP_TBU1_QCH_PD_STATE) return hw->smmu_tbu1_pd_ok ? XR_SMMU_QACCEPTN_PD : 0u;
        return 0u;
    case XR_PCIE_BLK_PCTRL:
        if (off == XR_PCTRL_MEM_LPSTATUS1) return hw->pctrl_mem_sd;
        return 0u;
    case XR_PCIE_BLK_PHY:
        if (off == XR_PCIE_PHY_MISC_CFG) return hw->phy_misc_cfg;
        if (off == XR_PCIE_PHY_PIPE_RX0_CFG) return hw->phy_rx0_cfg;
        if (off == XR_PCIE_PHY_PIPE_RX1_CFG) return hw->phy_rx1_cfg;
        if (off == XR_PCIE_PHY_SYS_TOP_CFG) return hw->phy_sys_top;
        if (off == XR_PCIE_PHY_MISC_RPT) {
            return (hw->hss2_rst0 & XR_HSS2_RST0_PCIE1_POWER_UP_N) ? XR_PCIE_PHY_SRAM_INIT_DONE : 0u;
        }
        return 0u;
    case XR_PCIE_BLK_CTRL:
        if (off == XR_PCIE_CTRL_SII_CORE_CTRL) return hw->ctrl_core;
        if (off == XR_PCIE_CTRL_SII_PM_0) return hw->ctrl_pm0;
        if (off == XR_PCIE_CTRL_PERST_N_OVERRIDE) return hw->ctrl_perst_ovrd;
        if (off == XR_PCIE_CTRL_PHY_STATUS) return hw->phy_ext_ld_done ? XR_PCIE_CTRL_PHY_MAC_PHYSTATUS : 0u;
        if (off == XR_PCIE_CTRL_SII_DEBUG_INFO_0) {
            if (hw->fail_link) return 0u;
            return ((hw->ctrl_core & XR_PCIE_CTRL_APP_LTSSM_EN) && ++hw->ltssm_polls >= 3u)
                   ? XR_PCIE_CTRL_RDLH_LINK_UP : 0u;
        }
        if (off == XR_PCIE_CTRL_SII_LINK_STATU) {
            if (hw->fail_link) return 0u;
            return ((hw->ctrl_core & XR_PCIE_CTRL_APP_LTSSM_EN) && hw->ltssm_polls >= 3u)
                   ? XR_PCIE_CTRL_SMLH_LINK_UP : 0u;
        }
        if (off == XR_PCIE_CTRL_SMLH_LTSSM_STATE) {
            return (!hw->fail_link && hw->ltssm_polls >= 3u) ? 0x11u : 0x01u;
        }
        return 0u;
    case XR_PCIE_BLK_DBI:
        assert(off < sizeof(hw->dbi_regs));
        return hw->dbi_regs[off / 4u];
    case XR_PCIE_BLK_ATU:
        assert(off < sizeof(hw->atu_regs));
        return hw->atu_regs[off / 4u];
    case XR_PCIE_BLK_CFG:
        assert(off < sizeof(hw->ep_cfg));
        if (off == XR_PCI_VENDOR_ID && hw->ep_crs_left > 0u) {
            --hw->ep_crs_left;
            return XR_PCIE_CRS_VID_DID;
        }
        if (off == XR_PCI_BAR0 && hw->ep_bar0_sizing_lo) return hw->ep_bar0_mask_lo;
        if (off == XR_PCI_BAR0 + 4u && hw->ep_bar0_sizing_hi) return hw->ep_bar0_mask_hi;
        if (off == XR_PCI_BAR0 + 8u && hw->ep_bar2_sizing) return hw->ep_bar2_mask;
        return hw->ep_cfg[off / 4u];
    case XR_PCIE_BLK_PREF:
    case XR_PCIE_BLK_MEM32:
        if (off < 16u) return hw->ep_bar0_mem[off / 4u];
        return 0u;
    default:
        return 0u;
    }
}

static void mock_wr32(void *ctx, XringPcieBlock blk, uint32_t off, uint32_t val)
{
    MockPcieHw *hw = (MockPcieHw *)ctx;
    switch (blk) {
    case XR_PCIE_BLK_PERI_IOM:
        if (off == XR_IOM_GPIO_113_OFF) hw->peri_iom_113 = val;
        if (off == XR_IOM_GPIO_115_OFF) hw->peri_iom_115 = val;
        break;
    case XR_PCIE_BLK_HSS2_IOM:
        if (off == XR_IOM_GPIO_222_OFF) hw->hss2_iom_222 = val;
        if (off == XR_IOM_GPIO_223_OFF) hw->hss2_iom_223 = val;
        break;
    case XR_PCIE_BLK_PERI_CRG:
        if (off == XR_PERI_CRG_CLKDIV23) hw->peri_clkdiv23 = val;
        if (off == XR_PERI_CRG_CLKGT0_W1S) hw->peri_clkgt0 |= val;
        break;
    case XR_PCIE_BLK_HSS2_CRG:
        if (off == XR_HSS2_CRG_CLKDIV1) hw->hss2_clkdiv1 = val;
        if (off == XR_HSS2_CRG_CLKDIV2) hw->hss2_clkdiv2 = val;
        if (off == XR_HSS2_CRG_CLKGT0_W1S) hw->hss2_clkgt0 |= val;
        if (off == XR_HSS2_CRG_RST0_W1S) hw->hss2_rst0 |= val;
        if (off == XR_HSS2_CRG_RST0_W1C) hw->hss2_rst0 &= ~val;
        break;
    case XR_PCIE_BLK_HSS2_TOP:
        if (off == XR_HSS2_TOP_TCU_QCH_CG_CTRL && val == XR_SMMU_QREQN_CG_SET) hw->smmu_tcu_cg_ok = 1u;
        if (off == XR_HSS2_TOP_TCU_QCH_PD_CTRL && val == XR_SMMU_QREQN_PD) hw->smmu_tcu_pd_ok = 1u;
        if (off == XR_HSS2_TOP_TBU1_QCH_CG_CTRL && val == XR_SMMU_QREQN_CG_SET) hw->smmu_tbu1_cg_ok = 1u;
        if (off == XR_HSS2_TOP_TBU1_QCH_PD_CTRL && val == XR_SMMU_QREQN_PD) hw->smmu_tbu1_pd_ok = 1u;
        break;
    case XR_PCIE_BLK_PCTRL:
        if (off == XR_PCTRL_MEM_LGROUP1 && (val & (1u << 16u))) hw->pctrl_mem_sd = val & 1u;
        break;
    case XR_PCIE_BLK_PHY:
        if (off == XR_PCIE_PHY_MISC_CFG) hw->phy_misc_cfg = val;
        if (off == XR_PCIE_PHY_PIPE_RX0_CFG) hw->phy_rx0_cfg = val;
        if (off == XR_PCIE_PHY_PIPE_RX1_CFG) hw->phy_rx1_cfg = val;
        if (off == XR_PCIE_PHY_SYS_TOP_CFG) hw->phy_sys_top = val;
        if (off == XR_PCIE_PHY_MISC_CFG2) hw->phy_ext_ld_done = val;
        break;
    case XR_PCIE_BLK_PHY_APB0:
        assert(off >= (0x8000u << 2u));
        if (hw->fw_written == 0u) hw->fw_first_word = val;
        hw->fw_last_word = val;
        ++hw->fw_written;
        break;
    case XR_PCIE_BLK_CTRL:
        if (off == XR_PCIE_CTRL_SII_CORE_CTRL) hw->ctrl_core = val;
        if (off == XR_PCIE_CTRL_SII_PM_0) hw->ctrl_pm0 = val;
        if (off == XR_PCIE_CTRL_PERST_N_OVERRIDE) hw->ctrl_perst_ovrd = val;
        if (off == XR_PCIE_CTRL_MASK_L12_DOZE) hw->ctrl_l12_doze = val;
        break;
    case XR_PCIE_BLK_DBI:
        assert(off < sizeof(hw->dbi_regs));
        hw->dbi_regs[off / 4u] = val;
        break;
    case XR_PCIE_BLK_ATU:
        assert(off < sizeof(hw->atu_regs));
        hw->atu_regs[off / 4u] = val;
        break;
    case XR_PCIE_BLK_CFG:
        assert(off < sizeof(hw->ep_cfg));
        if (off == XR_PCI_BAR0) {
            if (val == 0xFFFFFFFFu) hw->ep_bar0_sizing_lo = 1;
            else { hw->ep_bar0_sizing_lo = 0; hw->ep_cfg[off / 4u] = val; }
        } else if (off == XR_PCI_BAR0 + 4u) {
            if (val == 0xFFFFFFFFu) hw->ep_bar0_sizing_hi = 1;
            else { hw->ep_bar0_sizing_hi = 0; hw->ep_cfg[off / 4u] = val; }
        } else if (off == XR_PCI_BAR0 + 8u) {
            if (val == 0xFFFFFFFFu) hw->ep_bar2_sizing = 1;
            else { hw->ep_bar2_sizing = 0; hw->ep_cfg[off / 4u] = val; }
        } else {
            hw->ep_cfg[off / 4u] = val;
        }
        break;
    default:
        break;
    }
}

static void mock_delay_us(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static bool mock_gpio_set(void *ctx, XringPcieGpioId pin, bool high)
{
    MockPcieHw *hw = (MockPcieHw *)ctx;
    hw->gpio[pin] = high ? 1u : 0u;
    return true;
}

static bool mock_gpio_get(void *ctx, XringPcieGpioId pin, uint32_t *out_val)
{
    MockPcieHw *hw = (MockPcieHw *)ctx;
    *out_val = hw->gpio[pin];
    return true;
}

static int mock_ffa_pll(void *ctx, uint64_t vco_rate)
{
    MockPcieHw *hw = (MockPcieHw *)ctx;
    hw->ffa_vco_seen = vco_rate;
    if (hw->ffa_fail) return -1;
    hw->pll_locked = 1u;
    return 0;
}

static void init_mock_hw(MockPcieHw *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->pctrl_mem_sd = 1u;
    hw->phy_sys_top = XR_PCIE_PHY_SW_PULL_DOWN | 0x0000E000u;
    hw->ctrl_pm0 = XR_PCIE_CTRL_APP_XFER_PENDING;
    hw->ctrl_l12_doze = 1u;

    /* Populate RC PCIe Cap at 0x70 with Gen3 x1 link status */
    hw->dbi_regs[XR_PCI_CAPABILITY_LIST / 4u] = 0x70u;
    hw->dbi_regs[0x70u / 4u] = XR_PCI_CAP_ID_EXP;
    hw->dbi_regs[(0x70u + XR_PCI_EXP_LNKCTL) / 4u] = ((uint32_t)((1u << 4u) | 3u)) << 16u; /* x1 Gen3 */

    /* Populate simulated MT6639 endpoint: VID=0x14C3 DID=0x6639, BAR0=2MiB 64-bit pref, BAR2=64KiB mem32 */
    hw->ep_crs_left = 2u;
    hw->ep_cfg[XR_PCI_VENDOR_ID / 4u] = 0x663914C3u;
    hw->ep_cfg[XR_PCI_CLASS_REVISION / 4u] = 0x02800001u; /* Network controller */
    hw->ep_cfg[XR_PCI_SUBSYS_VENDOR_ID / 4u] = 0x663914C3u;
    hw->ep_cfg[XR_PCI_CAPABILITY_LIST / 4u] = 0x80u;
    hw->ep_cfg[0x80u / 4u] = XR_PCI_CAP_ID_EXP;
    hw->ep_cfg[(0x80u + XR_PCI_EXP_LNKCTL) / 4u] = ((uint32_t)((1u << 4u) | 3u)) << 16u;
    hw->ep_cfg[XR_PCI_BAR0 / 4u] = 0x0000000Cu; /* 64-bit prefetchable */
    hw->ep_bar0_mask_lo = 0xFFE0000Cu; /* 2 MiB */
    hw->ep_bar0_mask_hi = 0xFFFFFFFFu;
    hw->ep_cfg[(XR_PCI_BAR0 + 8u) / 4u] = 0x00000000u; /* 32-bit non-pref */
    hw->ep_bar2_mask = 0xFFFF0000u; /* 64 KiB */
    hw->ep_bar0_mem[0] = 0xDEADBEEFu;
    hw->ep_bar0_mem[1] = 0x12345678u;
    hw->ep_bar0_mem[2] = 0x66390001u;
    hw->ep_bar0_mem[3] = 0xCAFEBABEu;
}

static void test_full_bringup_pass(void)
{
    MockPcieHw hw;
    init_mock_hw(&hw);
    XringPcieOps ops = {&hw, mock_rd32, mock_wr32, mock_delay_us, mock_gpio_set, mock_gpio_get, mock_ffa_pll};
    uint32_t fake_fw[8] = {0x11111111u, 0x22222222u, 3u, 4u, 5u, 6u, 7u, 0x88888888u};

    XringPcieState st;
    XringPcieStatus rc = xring_pcie1_bring_up(&ops, fake_fw, 8u, 3u, false, &st);
    assert(rc == XR_PCIE_OK);
    assert(st.stage == 7u);
    assert(hw.hss2_iom_222 == 1u);
    assert(hw.gpio[XR_PCIE_GPIO_EP_PMIC_EN] == 1u);
    assert(hw.gpio[XR_PCIE_GPIO_WF_RST] == 1u);
    assert(hw.gpio[XR_PCIE_GPIO_PERST_N] == 1u);
    assert(hw.ffa_vco_seen == XR_PCIEPLL_VCO_RATE_2D4G);
    assert(hw.fw_written == 8u && hw.fw_first_word == 0x11111111u && hw.fw_last_word == 0x88888888u);
    assert(hw.phy_ext_ld_done == 1u);
    assert((hw.phy_sys_top & XR_PCIE_PHY_SW_PULL_DOWN) == 0u);
    assert((hw.phy_sys_top & 0x0000E000u) == 0u);
    assert(st.rc_vid_did == XR_PCIE1_XIAOMI_VID_DID);
    assert(st.smmu_bypassed == true);
    assert(st.link_speed == 3u && st.link_width == 1u);
    assert(st.ep_vid_did == 0x663914C3u);
    assert(st.ep_class_rev == 0x02800001u);
    assert(st.bars[0].present && st.bars[0].is_64bit && st.bars[0].prefetchable);
    assert(st.bars[0].size == 0x200000ULL && st.bars[0].assigned_pa == XR_PCIE1_PREF_MEM_PA);
    assert(st.bars[2].present && !st.bars[2].is_64bit && !st.bars[2].prefetchable);
    assert(st.bars[2].size == 0x10000ULL && st.bars[2].assigned_pa == XR_PCIE1_MEM32_PA);
    assert(st.bar0_sample[0] == 0xDEADBEEFu && st.bar0_sample[3] == 0xCAFEBABEu);
    assert((hw.ep_cfg[XR_PCI_COMMAND / 4u] & 0x6u) == 0x6u);
}

static void test_error_paths(void)
{
    MockPcieHw hw;
    XringPcieOps ops = {&hw, mock_rd32, mock_wr32, mock_delay_us, mock_gpio_set, mock_gpio_get, mock_ffa_pll};
    uint32_t fake_fw[4] = {1u, 2u, 3u, 4u};
    XringPcieState st;

    /* FF-A PLL failure */
    init_mock_hw(&hw);
    hw.ffa_fail = 1;
    assert(xring_pcie1_bring_up(&ops, fake_fw, 4u, 3u, false, &st) == XR_PCIE_ERR_PLL_FFA);
    assert(st.stage == 3u);

    /* Link timeout + force_clkreq flag check */
    init_mock_hw(&hw);
    hw.fail_link = 1;
    assert(xring_pcie1_bring_up(&ops, fake_fw, 4u, 3u, true, &st) == XR_PCIE_ERR_LINK_TIMEOUT);
    assert(st.stage == 5u);
    assert((hw.phy_sys_top & XR_PCIE_PHY_SW_MUX_CLKREQ) != 0u);
}

static void test_inbound_iatu_dma_and_emi(void)
{
    MockPcieHw hw;
    init_mock_hw(&hw);
    XringPcieOps ops = {&hw, mock_rd32, mock_wr32, mock_delay_us, mock_gpio_set, mock_gpio_get, mock_ffa_pll};

    const uint64_t dma_pa = 0x1FA000000ULL;
    const uint64_t emi_pa = 0x1FB000000ULL;
    assert(xr_pcie_program_inbound_iatu(&ops, 0u, XR_IATU_TYPE_MEM, 0x80000000ULL, 0x00200000ULL, dma_pa) == XR_PCIE_OK);
    assert(xr_pcie_program_inbound_iatu(&ops, 1u, XR_IATU_TYPE_MEM, 0x81000000ULL, 0x00C00000ULL, emi_pa) == XR_PCIE_OK);

    /* Region 0 inbound sits at 0x100; Region 1 inbound sits at 0x300 (non-overlapping) */
    const uint32_t r0 = 0x100u / 4u;
    assert(hw.atu_regs[r0 + XR_IATU_LOWER_BASE / 4u] == 0x80000000u);
    assert(hw.atu_regs[r0 + XR_IATU_UPPER_BASE / 4u] == 0u);
    assert(hw.atu_regs[r0 + XR_IATU_LIMIT / 4u] == 0x801FFFFFu);
    assert(hw.atu_regs[r0 + XR_IATU_LOWER_TARGET / 4u] == 0xFA000000u);
    assert(hw.atu_regs[r0 + XR_IATU_UPPER_TARGET / 4u] == 1u);
    assert(hw.atu_regs[r0 + XR_IATU_REGION_CTRL1 / 4u] == XR_IATU_TYPE_MEM);
    assert(hw.atu_regs[r0 + XR_IATU_REGION_CTRL2 / 4u] == XR_IATU_ENABLE);

    const uint32_t r1 = 0x300u / 4u;
    assert(hw.atu_regs[r1 + XR_IATU_LOWER_BASE / 4u] == 0x81000000u);
    assert(hw.atu_regs[r1 + XR_IATU_UPPER_BASE / 4u] == 0u);
    assert(hw.atu_regs[r1 + XR_IATU_LIMIT / 4u] == 0x81BFFFFFu);
    assert(hw.atu_regs[r1 + XR_IATU_LOWER_TARGET / 4u] == 0xFB000000u);
    assert(hw.atu_regs[r1 + XR_IATU_UPPER_TARGET / 4u] == 1u);
    assert(hw.atu_regs[r1 + XR_IATU_REGION_CTRL1 / 4u] == XR_IATU_TYPE_MEM);
    assert(hw.atu_regs[r1 + XR_IATU_REGION_CTRL2 / 4u] == XR_IATU_ENABLE);
}

int main(void)
{
    test_full_bringup_pass();
    test_error_paths();
    test_inbound_iatu_dma_and_emi();
    printf("PASS: test_xring_pcie_core (all assertions passed)\n");
    return 0;
}
