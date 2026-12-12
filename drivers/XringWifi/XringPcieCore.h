// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringPcieCore.h — Pure C11 XRING O1 PCIe1 (Wi-Fi MT6639) RC + Synopsys C20 PHY
 * + HSS2 SMMU Bypass + Outbound iATU + Endpoint Enumeration Core.
 *
 * Verified verbatim against Android 17 (6.18.21) violin-v-oss sources & live FDT:
 *   - xring-modules/drivers/pci/pcie-xring.c, pcie-xring.h, pcie-xring-aspm.c
 *   - xring-modules/drivers/clk/platform/clk-o1.c, xr-clk-pll.c, xr-clk-common.c
 *   - xring-modules/drivers/pinctrl/pinctrl-o1.c
 *   - platform/O1/{hss2_crg.h, hss2_top.h, pcie_ctrl.h, pcie_phy.h, pctrl.h, peri_crg.h}
 *   - Live running-fdt.dts (pcie@ce400000, pcie_smmu@CF200000, wifi)
 */
#ifndef XRING_PCIE_CORE_H
#define XRING_PCIE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Physical MMIO Base Addresses & Sizes (running-fdt.dts pcie@ce400000)
 * ========================================================================= */
#define XR_PCIE1_DBI_PA              0xCE400000ULL
#define XR_PCIE1_DBI_SIZE            0x00020000ULL
#define XR_PCIE1_ATU_PA              0xCE460000ULL
#define XR_PCIE1_ATU_SIZE            0x00020000ULL
#define XR_PCIE1_CTRL_PA             0xCEC00000ULL
#define XR_PCIE1_CTRL_SIZE           0x00020000ULL
#define XR_PCIE1_PHY_PA              0xCED00000ULL
#define XR_PCIE1_PHY_SIZE            0x00001000ULL
#define XR_PCIE1_PHY_APB0_PA         0xCEE00000ULL
#define XR_PCIE1_PHY_APB0_SIZE       0x00040000ULL
#define XR_PCIE1_CFG_PA              0xD7A00000ULL
#define XR_PCIE1_CFG_SIZE            0x00020000ULL
#define XR_PCIE1_PREF_MEM_PA         0xDA000000ULL
#define XR_PCIE1_PREF_MEM_SIZE       0x02000000ULL
#define XR_PCIE1_MEM32_PA            0xDC000000ULL
#define XR_PCIE1_MEM32_SIZE          0x02000000ULL

#define XR_HSS2_CRG_PA               0xCF401000ULL
#define XR_HSS2_CRG_SIZE             0x00001000ULL
#define XR_HSS2_TOP_PA               0xCF402000ULL
#define XR_HSS2_TOP_SIZE             0x00008000ULL
#define XR_PCTRL_PA                  0xEC002000ULL
#define XR_PCTRL_SIZE                0x00002000ULL
#define XR_PERI_CRG_PA               0xEC001000ULL
#define XR_PERI_CRG_SIZE             0x00001000ULL
#define XR_PERI_IOM_PA               0xEC130000ULL
#define XR_PERI_IOM_SIZE             0x00001000ULL
#define XR_HSS2_IOM_PA               0xCF001000ULL
#define XR_HSS2_IOM_SIZE             0x00001000ULL
#define XR_GPIO_BANK4_PA             0xEC128080ULL /* GPIO_113..144: bit0=WF_RST, bit2=EP_PMIC_EN */
#define XR_GPIO_BANK7_PA             0xEC128200ULL /* GPIO_215..234: bit8=PERST_N (GPIO_223) */

/* Non-secure IOM mux register offsets (pinctrl-o1.c) */
#define XR_IOM_GPIO_113_OFF          204u /* PERI_IOM + 204 -> func=0 (GPIO) */
#define XR_IOM_GPIO_115_OFF          212u /* PERI_IOM + 212 -> func=0 (GPIO) */
#define XR_IOM_GPIO_222_OFF          12u  /* HSS2_IOM + 12  -> func=1 (PCIE1 CLK_REQ_N) */
#define XR_IOM_GPIO_223_OFF          16u  /* HSS2_IOM + 16  -> func=0 (GPIO PERST_N) */

/* FF-A v1.0 PCIe PLL enable constants (clk_resource.h / xr-clk-pll.c) */
#define XR_FFA_FID_CLK_PLL           0xC3002802ULL
#define XR_SAFE_PLL_PCIE_PLL         0ULL
#define XR_FFA_CLK_OPS_WRITE         1ULL
#define XR_FFA_PLL_ENABLE            1ULL
#define XR_PCIEPLL_VCO_RATE_2D4G     1ULL
#define XR_PCIEPLL_VCO_RATE_4D8G     2ULL

/* =========================================================================
 * Register Offsets & Bitmasks
 * ========================================================================= */
/* PERI_CRG */
#define XR_PERI_CRG_CLKGT0_W1S       0x0000u
#define XR_PERI_CRG_CLKGT0_PCIE_AUX  (1u << 3u)
#define XR_PERI_CRG_CLKDIV23         0x021Cu
#define XR_PERI_CRG_PERISTAT2        0x0308u
#define XR_PERI_CRG_DIV_DONE_AUX     (1u << 10u)

/* HSS2_CRG */
#define XR_HSS2_CRG_CLKDIV1          0x0020u
#define XR_HSS2_CRG_CLKDIV2          0x0030u
#define XR_HSS2_CRG_CLKST0           0x0070u
#define XR_HSS2_CRG_DIV_DONE_FW      (1u << 2u)
#define XR_HSS2_CRG_CLKGT0_W1S       0x0080u
#define XR_HSS2_CRG_CLKGT0_RO        0x0088u
#define XR_HSS2_CRG_RST0_W1S         0x00A0u
#define XR_HSS2_CRG_RST0_W1C         0x00A4u
#define XR_HSS2_CRG_RST0_RO          0x00A8u
#define XR_HSS2_CRG_PCIE_PLL_LOCK    0x0330u

#define XR_HSS2_CLKGT0_PCIE1_MASK ( \
    (1u << 1u)  | /* PCLK_PCIE1_APB */      \
    (1u << 3u)  | /* PCLK_HSS2_TCU_SLV */   \
    (1u << 5u)  | /* ACLK_PCIE1_AXI_SLV */  \
    (1u << 6u)  | /* CLK_HSS2_BUS_DATA */   \
    (1u << 7u)  | /* ACLK_HSS2_TCU */       \
    (1u << 9u)  | /* ACLK_HSS2_TBU1 */      \
    (1u << 11u) | /* ACLK_PCIE1_AXI_MST */  \
    (1u << 17u) | /* CLK_PCIE1_AUX */       \
    (1u << 21u) | /* CLK_PCIE_PLL_LOGIC */  \
    (1u << 23u) | /* CLK_PCIE1_TPC */       \
    (1u << 24u) | /* CLK_TCU_TPC */         \
    (1u << 29u)   /* SW_CLK_PCIE1_FW */     \
)

#define XR_HSS2_RST0_PCIE_COMMON ( \
    (1u << 0u)  | /* IP_RST_PLL_LOGIC_N */     \
    (1u << 1u)  | /* IP_RST_SSMOD_N */         \
    (1u << 14u) | /* IP_ARST_HSS2_TCU_N */     \
    (1u << 15u) | /* IP_RST_HSS2_BUS_DATA_N */ \
    (1u << 25u)   /* IP_RST_TCU_TPC_N */       \
)

#define XR_HSS2_RST0_PCIE1_CORE ( \
    (1u << 8u)  | /* IP_PRST_PCIE1_DBI_N */ \
    (1u << 9u)  | /* IP_RST_PCIE1_AUX_N */  \
    (1u << 11u) | /* IP_PRST_PCIE1_N */     \
    (1u << 13u) | /* IP_ARST_HSS2_TBU1_N */ \
    (1u << 24u)   /* IP_RST_PCIE1_TPC_N */  \
)

#define XR_HSS2_RST0_PCIE1_POWER_UP_N (1u << 7u)

/* HSS2_TOP SMMU Q-channel bypass */
#define XR_HSS2_TOP_DOZE_MASK            0x0010u
#define XR_HSS2_TOP_TCU_QCH_CG_CTRL      0x5008u
#define XR_HSS2_TOP_TCU_QCH_CG_STATE     0x500Cu
#define XR_HSS2_TOP_TCU_QCH_PD_CTRL      0x5010u
#define XR_HSS2_TOP_TCU_QCH_PD_STATE     0x5014u
#define XR_HSS2_TOP_TBU1_QCH_CG_CTRL     0x780Cu
#define XR_HSS2_TOP_TBU1_QCH_CG_STATE    0x7810u
#define XR_HSS2_TOP_TBU1_QCH_PD_CTRL     0x7814u
#define XR_HSS2_TOP_TBU1_QCH_PD_STATE    0x7818u
#define XR_SMMU_QREQN_CG_SET             0x00010100u
#define XR_SMMU_QACCEPTN_CG_ST           (1u << 7u)
#define XR_SMMU_QREQN_PD                 (1u << 0u)
#define XR_SMMU_QACCEPTN_PD              (1u << 2u)

/* PCTRL */
#define XR_PCTRL_MEM_LGROUP1             0x0088u
#define XR_PCTRL_MEM_LPSTATUS1           0x008Cu

/* PCIE_PHY */
#define XR_PCIE_PHY_MISC_CFG             0x0000u
#define XR_PCIE_PHY_PIPE_RX0_CFG         0x0004u
#define XR_PCIE_PHY_PIPE_RX1_CFG         0x0008u
#define XR_PCIE_PHY_MISC_RPT             0x0018u
#define XR_PCIE_PHY_MISC_CFG1            0x001Cu
#define XR_PCIE_PHY_MISC_CFG2            0x0020u
#define XR_PCIE_PHY_MISC_RPT1            0x0028u
#define XR_PCIE_PHY_SYS_TOP_CFG          0x0090u

#define XR_PCIE_PHY_SRAM_INIT_DONE       (1u << 20u)
#define XR_PCIE_PHY_PG_MODE_EN           (1u << 10u)
#define XR_PCIE_PHY_CMN_REFCLK_MODE      (1u << 5u)
#define XR_PCIE_PHY_SW_PULL_DOWN         (1u << 4u)
#define XR_PCIE_PHY_SW_MUX_CLKREQ        (1u << 2u)

/* PCIE_CTRL */
#define XR_PCIE_CTRL_SII_CORE_CTRL       0x0018u
#define XR_PCIE_CTRL_SII_PM_0            0x001Cu
#define XR_PCIE_CTRL_SII_DEBUG_INFO_0    0x01B0u
#define XR_PCIE_CTRL_SII_LINK_STATU      0x01B4u
#define XR_PCIE_CTRL_PHY_STATUS          0x01B8u
#define XR_PCIE_CTRL_PERST_N_OVERRIDE    0x0314u
#define XR_PCIE_CTRL_SMLH_LTSSM_STATE    0x0320u
#define XR_PCIE_CTRL_MASK_L12_DOZE       0x03E4u
#define XR_PCIE_CTRL_SYS_INT0_RAW        0x1000u
#define XR_PCIE_CTRL_SYS_INT0_MASK       0x1008u
#define XR_PCIE_CTRL_SYS_INT0_STATUS     0x100Cu

#define XR_PCIE_CTRL_APP_LTSSM_EN        (1u << 0u)
#define XR_PCIE_CTRL_APP_XFER_PENDING    (1u << 2u)
#define XR_PCIE_CTRL_RDLH_LINK_UP        (1u << 5u)
#define XR_PCIE_CTRL_SMLH_LINK_UP        (1u << 0u)
#define XR_PCIE_CTRL_PHY_MAC_PHYSTATUS   (1u << 0u)
#define XR_PCIE_CTRL_PERST_SRC_OVER      (1u << 1u)

/* Synopsys DWC PCIe DBI & Port Logic */
#define XR_PCI_VENDOR_ID                 0x0000u
#define XR_PCI_COMMAND                   0x0004u
#define XR_PCI_CLASS_REVISION            0x0008u
#define XR_PCI_HEADER_TYPE               0x000Cu
#define XR_PCI_BAR0                      0x0010u
#define XR_PCI_PRIMARY_BUS               0x0018u
#define XR_PCI_MEMORY_BASE               0x0020u
#define XR_PCI_PREF_MEMORY_BASE          0x0024u
#define XR_PCI_PREF_BASE_UPPER32         0x0028u
#define XR_PCI_PREF_LIMIT_UPPER32        0x002Cu
#define XR_PCI_SUBSYS_VENDOR_ID          0x002Cu
#define XR_PCI_CAPABILITY_LIST           0x0034u

#define XR_PCI_CAP_ID_PM                 0x01u
#define XR_PCI_CAP_ID_EXP                0x10u
#define XR_PCI_EXP_LNKCAP                0x0Cu
#define XR_PCI_EXP_LNKCTL                0x10u
#define XR_PCI_EXP_LNKSTA                0x12u
#define XR_PCI_EXP_LNKCTL2               0x30u

#define XR_DWC_PORT_LINK_CONTROL         0x0710u
#define XR_DWC_LANE_SKEW                 0x0714u
#define XR_DWC_LINK_WIDTH_SPEED_CTRL     0x080Cu
#define XR_DWC_MISC_CONTROL_1            0x08BCu
#define XR_DWC_AMBA_ERR_RESP_DEFAULT     0x08D0u
#define XR_DWC_COHERENCY_CONTROL_3       0x08E8u
#define XR_DWC_AUX_CLK_FREQ              0x0B40u

/* Synopsys DWC Unrolled Outbound iATU (base = 0xCE460000, stride = 0x200) */
#define XR_IATU_REGION_STRIDE            0x0200u
#define XR_IATU_REGION_CTRL1             0x0000u
#define XR_IATU_REGION_CTRL2             0x0004u
#define XR_IATU_LOWER_BASE               0x0008u
#define XR_IATU_UPPER_BASE               0x000Cu
#define XR_IATU_LIMIT                    0x0010u
#define XR_IATU_LOWER_TARGET             0x0014u
#define XR_IATU_UPPER_TARGET             0x0018u
#define XR_IATU_UPPER_LIMIT              0x0020u

#define XR_IATU_TYPE_MEM                 0x00u
#define XR_IATU_TYPE_CFG0                0x04u
#define XR_IATU_TYPE_CFG1                0x05u
#define XR_IATU_ENABLE                   0x80000000u

#define XR_PCIE1_XIAOMI_VID_DID          0x30021D72u
#define XR_PCIE_CRS_VID_DID              0xFFFF0001u

/* =========================================================================
 * Block Enum, Status, Ops & State
 * ========================================================================= */
typedef enum XringPcieBlock {
    XR_PCIE_BLK_PERI_CRG = 0,
    XR_PCIE_BLK_PERI_IOM,
    XR_PCIE_BLK_HSS2_IOM,
    XR_PCIE_BLK_HSS2_CRG,
    XR_PCIE_BLK_HSS2_TOP,
    XR_PCIE_BLK_PCTRL,
    XR_PCIE_BLK_PHY,
    XR_PCIE_BLK_PHY_APB0,
    XR_PCIE_BLK_CTRL,
    XR_PCIE_BLK_DBI,
    XR_PCIE_BLK_ATU,
    XR_PCIE_BLK_CFG,
    XR_PCIE_BLK_MEM32,
    XR_PCIE_BLK_PREF,
    XR_PCIE_BLK_COUNT
} XringPcieBlock;

typedef enum XringPcieGpioId {
    XR_PCIE_GPIO_EP_PMIC_EN = 0, /* GPIO_115 (bank4 bit 2) */
    XR_PCIE_GPIO_WF_RST     = 1, /* GPIO_113 (bank4 bit 0) */
    XR_PCIE_GPIO_PERST_N    = 2  /* GPIO_223 (bank7 bit 8) */
} XringPcieGpioId;

typedef enum XringPcieStatus {
    XR_PCIE_OK = 0,
    XR_PCIE_ERR_ARG = -1,
    XR_PCIE_ERR_EP_PWR = -2,
    XR_PCIE_ERR_CLK_DIV = -3,
    XR_PCIE_ERR_PLL_FFA = -4,
    XR_PCIE_ERR_PLL_LOCK = -5,
    XR_PCIE_ERR_MEM_SD = -6,
    XR_PCIE_ERR_SRAM_INIT = -7,
    XR_PCIE_ERR_PHY_STATUS = -8,
    XR_PCIE_ERR_LINK_TIMEOUT = -9,
    XR_PCIE_ERR_SMMU_BYPASS = -10,
    XR_PCIE_ERR_IATU_TIMEOUT = -11,
    XR_PCIE_ERR_NO_ENDPOINT = -12
} XringPcieStatus;

typedef struct XringPcieOps {
    void *ctx;
    uint32_t (*mmio_read32)(void *ctx, XringPcieBlock blk, uint32_t off);
    void (*mmio_write32)(void *ctx, XringPcieBlock blk, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    bool (*gpio_set)(void *ctx, XringPcieGpioId pin, bool high);
    bool (*gpio_get)(void *ctx, XringPcieGpioId pin, uint32_t *out_val);
    int (*ffa_enable_pcie_pll)(void *ctx, uint64_t vco_rate);
} XringPcieOps;

typedef struct XringPcieBarInfo {
    uint64_t assigned_pa;
    uint64_t size;
    bool     present;
    bool     is_64bit;
    bool     prefetchable;
    bool     is_io;
} XringPcieBarInfo;

typedef struct XringPcieState {
    uint32_t stage;
    int32_t  last_error;
    uint32_t pll_lock_reg;
    uint32_t phy_sram_rpt;
    uint32_t phy_status_reg;
    uint32_t ltssm_state;
    uint32_t link_debug0;
    uint32_t link_statu;
    uint32_t rc_vid_did;
    uint16_t rc_lnksta;
    uint32_t ep_vid_did;
    uint32_t ep_class_rev;
    uint32_t ep_subsys_vid_did;
    uint16_t ep_lnksta;
    uint8_t  ep_header_type;
    uint8_t  link_speed; /* 1=Gen1, 2=Gen2, 3=Gen3, 4=Gen4 */
    uint8_t  link_width;
    bool     smmu_bypassed;
    XringPcieBarInfo bars[6];
    uint32_t bar0_sample[4];
} XringPcieState;

static inline uint32_t xr_pcie_find_cap(const XringPcieOps *ops, XringPcieBlock blk, uint8_t target_cap)
{
    uint32_t cap_ptr = ops->mmio_read32(ops->ctx, blk, XR_PCI_CAPABILITY_LIST) & 0xFCu;
    for (uint32_t hop = 0u; hop < 48u && cap_ptr >= 0x40u && cap_ptr < 0x100u; ++hop) {
        uint32_t hdr = ops->mmio_read32(ops->ctx, blk, cap_ptr);
        if ((hdr & 0xFFu) == target_cap) {
            return cap_ptr;
        }
        uint32_t next = (hdr >> 8u) & 0xFCu;
        if (next == cap_ptr) break;
        cap_ptr = next;
    }
    return 0u;
}

static inline bool xr_pcie_wait_bits(const XringPcieOps *ops, XringPcieBlock blk,
                                     uint32_t off, uint32_t mask, uint32_t expect,
                                     uint32_t max_tries, uint32_t delay_us)
{
    for (uint32_t i = 0u; i < max_tries; ++i) {
        uint32_t v = ops->mmio_read32(ops->ctx, blk, off);
        if ((v & mask) == expect) return true;
        if (delay_us > 0u) ops->delay_us(ops->ctx, delay_us);
    }
    return false;
}

static inline XringPcieStatus xr_pcie_program_outbound_iatu(
    const XringPcieOps *ops, uint32_t region, uint32_t type,
    uint64_t cpu_base, uint64_t size, uint64_t pci_target)
{
    if (!ops || size == 0ULL) return XR_PCIE_ERR_ARG;
    uint32_t base = region * XR_IATU_REGION_STRIDE;
    uint64_t limit = cpu_base + size - 1ULL;

    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LOWER_BASE, (uint32_t)(cpu_base & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_BASE, (uint32_t)(cpu_base >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LIMIT, (uint32_t)(limit & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_LIMIT, (uint32_t)(limit >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LOWER_TARGET, (uint32_t)(pci_target & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_TARGET, (uint32_t)(pci_target >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL1, type);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL2, XR_IATU_ENABLE);

    if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL2,
                           XR_IATU_ENABLE, XR_IATU_ENABLE, 200u, 50u)) {
        return XR_PCIE_ERR_IATU_TIMEOUT;
    }
    return XR_PCIE_OK;
}

static inline XringPcieStatus xr_pcie_program_inbound_iatu(
    const XringPcieOps *ops, uint32_t region, uint32_t type,
    uint64_t pci_base, uint64_t size, uint64_t cpu_target)
{
    if (!ops || size == 0ULL) return XR_PCIE_ERR_ARG;
    /* DWC v5.x unroll inbound iATU region N sits at N * 0x200 + 0x100 */
    uint32_t base = region * XR_IATU_REGION_STRIDE + 0x100u;
    uint64_t limit = pci_base + size - 1ULL;

    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LOWER_BASE, (uint32_t)(pci_base & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_BASE, (uint32_t)(pci_base >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LIMIT, (uint32_t)(limit & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_LIMIT, (uint32_t)(limit >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_LOWER_TARGET, (uint32_t)(cpu_target & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_UPPER_TARGET, (uint32_t)(cpu_target >> 32u));
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL1, type);
    /* Address Match Mode (bit 30 = 0) + REGION_EN (bit 31 = 1) */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL2, XR_IATU_ENABLE);

    if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_ATU, base + XR_IATU_REGION_CTRL2,
                           XR_IATU_ENABLE, XR_IATU_ENABLE, 200u, 50u)) {
        return XR_PCIE_ERR_IATU_TIMEOUT;
    }
    return XR_PCIE_OK;
}

static inline XringPcieStatus xr_pcie_bypass_smmu_port1(const XringPcieOps *ops)
{
    /* TCU Q-channel CG + PD bypass */
    uint32_t pd = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TCU_QCH_PD_STATE);
    if ((pd & XR_SMMU_QACCEPTN_PD) != XR_SMMU_QACCEPTN_PD) {
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TCU_QCH_CG_CTRL, XR_SMMU_QREQN_CG_SET);
        if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TCU_QCH_CG_STATE,
                               XR_SMMU_QACCEPTN_CG_ST, XR_SMMU_QACCEPTN_CG_ST, 5000u, 10u)) {
            return XR_PCIE_ERR_SMMU_BYPASS;
        }
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TCU_QCH_PD_CTRL, XR_SMMU_QREQN_PD);
        if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TCU_QCH_PD_STATE,
                               XR_SMMU_QACCEPTN_PD, XR_SMMU_QACCEPTN_PD, 5000u, 10u)) {
            return XR_PCIE_ERR_SMMU_BYPASS;
        }
    }

    /* TBU1 Q-channel CG + PD bypass (PCIe1 uses TBU1) */
    pd = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TBU1_QCH_PD_STATE);
    if ((pd & XR_SMMU_QACCEPTN_PD) != XR_SMMU_QACCEPTN_PD) {
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TBU1_QCH_CG_CTRL, XR_SMMU_QREQN_CG_SET);
        if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TBU1_QCH_CG_STATE,
                               XR_SMMU_QACCEPTN_CG_ST, XR_SMMU_QACCEPTN_CG_ST, 5000u, 10u)) {
            return XR_PCIE_ERR_SMMU_BYPASS;
        }
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TBU1_QCH_PD_CTRL, XR_SMMU_QREQN_PD);
        if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_TOP, XR_HSS2_TOP_TBU1_QCH_PD_STATE,
                               XR_SMMU_QACCEPTN_PD, XR_SMMU_QACCEPTN_PD, 5000u, 10u)) {
            return XR_PCIE_ERR_SMMU_BYPASS;
        }
    }
    return XR_PCIE_OK;
}

static inline bool xr_pcie_link_is_up(const XringPcieOps *ops, uint32_t *out_dbg0, uint32_t *out_stat)
{
    uint32_t dbg0 = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_DEBUG_INFO_0);
    uint32_t stat = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_LINK_STATU);
    if (out_dbg0) *out_dbg0 = dbg0;
    if (out_stat) *out_stat = stat;
    return ((dbg0 & XR_PCIE_CTRL_RDLH_LINK_UP) != 0u) &&
           ((stat & XR_PCIE_CTRL_SMLH_LINK_UP) != 0u);
}

static inline void xr_pcie_setup_rc_dbi(const XringPcieOps *ops, uint32_t target_gen)
{
    /* Clear previous sys interrupts */
    for (uint32_t i = 0u; i < 4u; ++i) {
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SYS_INT0_RAW + i * 0x10u, 0xFFFFFFFFu);
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SYS_INT0_MASK + i * 0x10u, 0xFFFFFFFFu);
    }

    /* Pulse RC internal PERST override (pcie-xring.c:167-185) */
    uint32_t reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PERST_N_OVERRIDE);
    reg &= ~XR_PCIE_CTRL_PERST_SRC_OVER;
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PERST_N_OVERRIDE, reg);
    ops->delay_us(ops->ctx, 100000u);
    reg |= XR_PCIE_CTRL_PERST_SRC_OVER;
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PERST_N_OVERRIDE, reg);

    /* Elastic buffer half-full mode */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_LANE_SKEW);
    reg &= ~(1u << 26u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_LANE_SKEW, reg);

    /* Unlock DBI RO registers */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_MISC_CONTROL_1);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_MISC_CONTROL_1, reg | 1u);

    /* Xiaomi RC VID/DID + PCI-to-PCI bridge class (0x060400) */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_VENDOR_ID, XR_PCIE1_XIAOMI_VID_DID);
    uint32_t rev = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_CLASS_REVISION) & 0xFFu;
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_CLASS_REVISION, 0x06040000u | rev);

    /* Coherency control 3: set AWCACHE mode mask bits[14:11] */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_COHERENCY_CONTROL_3);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_COHERENCY_CONTROL_3, reg | 0x00007800u);

    /* AUX clock frequency = 20 MHz */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_AUX_CLK_FREQ);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_AUX_CLK_FREQ, (reg & ~0x3FFu) | 20u);

    /* Enable 0xFFFF0001 CRS response */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_AMBA_ERR_RESP_DEFAULT);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_AMBA_ERR_RESP_DEFAULT, (reg & ~0x18u) | (2u << 3u));

    /* Configure 1-lane mode (running-fdt.dts num-lanes = 1) */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_PORT_LINK_CONTROL);
    reg = (reg & ~(0x3Fu << 16u)) | (0x1u << 16u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_PORT_LINK_CONTROL, reg);

    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_LINK_WIDTH_SPEED_CTRL);
    reg = (reg & ~(0x1Fu << 8u)) | (0x1u << 8u) | (1u << 17u); /* 1 lane + DIRECT_SPEED_CHANGE */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_LINK_WIDTH_SPEED_CTRL, reg);

    /* Bus numbers (0 -> 1..1), Memory windows, and Command register */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_PRIMARY_BUS, 0x00010100u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_MEMORY_BASE, 0xDDF0DC00u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_PREF_MEMORY_BASE, 0xDBF0DA00u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_PREF_BASE_UPPER32, 0u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_PREF_LIMIT_UPPER32, 0u);
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_COMMAND);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_COMMAND, reg | 0x0007u);

    /* Set target link speed in PCIe Capability LNKCTL2 if capability found */
    uint32_t exp_cap = xr_pcie_find_cap(ops, XR_PCIE_BLK_DBI, XR_PCI_CAP_ID_EXP);
    if (exp_cap != 0u && target_gen >= 1u && target_gen <= 4u) {
        uint32_t lnkctl2 = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, exp_cap + XR_PCI_EXP_LNKCTL2);
        lnkctl2 = (lnkctl2 & ~0xFu) | target_gen;
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, exp_cap + XR_PCI_EXP_LNKCTL2, lnkctl2);
    }

    /* Relock DBI RO registers */
    reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_MISC_CONTROL_1);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_DBI, XR_DWC_MISC_CONTROL_1, reg & ~1u);
}

/* Enumerate Endpoint 01:00.0 over CFG0 iATU, size & assign BARs, and sample BAR0. */
static inline XringPcieStatus xr_pcie_enumerate_ep0(const XringPcieOps *ops, XringPcieState *st)
{
    /* Outbound iATU region 0: CFG0 -> Bus 1, Dev 0, Fn 0 */
    XringPcieStatus rc = xr_pcie_program_outbound_iatu(
        ops, 0u, XR_IATU_TYPE_CFG0,
        XR_PCIE1_CFG_PA, XR_PCIE1_CFG_SIZE, 0x01000000ULL);
    if (rc != XR_PCIE_OK) return rc;

    /* Read VID:DID with CRS retry up to 500 ms */
    uint32_t vid_did = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < 100u; ++i) {
        vid_did = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_VENDOR_ID);
        if (vid_did != XR_PCIE_CRS_VID_DID && vid_did != 0xFFFFFFFFu && vid_did != 0u) {
            break;
        }
        ops->delay_us(ops->ctx, 5000u);
    }
    st->ep_vid_did = vid_did;
    if (vid_did == 0xFFFFFFFFu || vid_did == 0u || vid_did == XR_PCIE_CRS_VID_DID) {
        return XR_PCIE_ERR_NO_ENDPOINT;
    }

    st->ep_class_rev = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_CLASS_REVISION);
    st->ep_header_type = (uint8_t)((ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_HEADER_TYPE) >> 16u) & 0x7Fu);
    st->ep_subsys_vid_did = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_SUBSYS_VENDOR_ID);

    uint32_t ep_exp = xr_pcie_find_cap(ops, XR_PCIE_BLK_CFG, XR_PCI_CAP_ID_EXP);
    if (ep_exp != 0u) {
        uint32_t ctl_sta = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, ep_exp + XR_PCI_EXP_LNKCTL);
        st->ep_lnksta = (uint16_t)(ctl_sta >> 16u);
    }

    /* Disable MEM/IO decoding while sizing BARs */
    uint32_t orig_cmd = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_COMMAND);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_COMMAND, orig_cmd & ~0x3u);

    uint64_t next_mem32 = XR_PCIE1_MEM32_PA;
    uint64_t end_mem32  = XR_PCIE1_MEM32_PA + XR_PCIE1_MEM32_SIZE;
    uint64_t next_pref  = XR_PCIE1_PREF_MEM_PA;
    uint64_t end_pref   = XR_PCIE1_PREF_MEM_PA + XR_PCIE1_PREF_MEM_SIZE;

    for (uint32_t b = 0u; b < 6u; ++b) {
        uint32_t off = XR_PCI_BAR0 + b * 4u;
        uint32_t orig = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, off);
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off, 0xFFFFFFFFu);
        uint32_t mask = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, off);
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off, orig);

        if (mask == 0u || mask == 0xFFFFFFFFu) continue;
        if ((orig & 1u) != 0u) {
            st->bars[b].present = true;
            st->bars[b].is_io = true;
            continue;
        }
        bool is64 = (((orig >> 1u) & 3u) == 2u) && (b < 5u);
        bool pref = ((orig & 8u) != 0u);
        uint64_t full_mask = (uint64_t)(mask & ~0xFu);
        if (is64) {
            uint32_t off_hi = XR_PCI_BAR0 + (b + 1u) * 4u;
            uint32_t orig_hi = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, off_hi);
            ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off_hi, 0xFFFFFFFFu);
            uint32_t mask_hi = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CFG, off_hi);
            ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off_hi, orig_hi);
            full_mask |= ((uint64_t)mask_hi << 32u);
        } else {
            full_mask |= 0xFFFFFFFF00000000ULL;
        }
        uint64_t size = (~full_mask) + 1ULL;
        if (size == 0ULL || size > 0x02000000ULL) {
            if (is64) ++b;
            continue;
        }

        uint64_t *cursor = pref ? &next_pref : &next_mem32;
        uint64_t limit   = pref ? end_pref   : end_mem32;
        uint64_t aligned = (*cursor + size - 1ULL) & ~(size - 1ULL);
        st->bars[b].present = true;
        st->bars[b].is_64bit = is64;
        st->bars[b].prefetchable = pref;
        st->bars[b].size = size;
        if (aligned + size <= limit) {
            st->bars[b].assigned_pa = aligned;
            *cursor = aligned + size;
            ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off, (uint32_t)(aligned & 0xFFFFFFFFULL));
            if (is64) {
                ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, off + 4u, (uint32_t)(aligned >> 32u));
            }
        }
        if (is64) ++b;
    }

    /* Enable Endpoint Memory Space + Bus Master */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CFG, XR_PCI_COMMAND, (orig_cmd & ~0x7u) | 0x0006u);

    /* Program outbound iATU Region 1 (MEM32) & Region 2 (PREF) 1:1 */
    (void)xr_pcie_program_outbound_iatu(ops, 1u, XR_IATU_TYPE_MEM,
                                        XR_PCIE1_MEM32_PA, XR_PCIE1_MEM32_SIZE, XR_PCIE1_MEM32_PA);
    (void)xr_pcie_program_outbound_iatu(ops, 2u, XR_IATU_TYPE_MEM,
                                        XR_PCIE1_PREF_MEM_PA, XR_PCIE1_PREF_MEM_SIZE, XR_PCIE1_PREF_MEM_PA);

    /* Non-destructive sample read of BAR0[0x00..0x0C] if assigned */
    if (st->bars[0].present && st->bars[0].assigned_pa != 0ULL) {
        XringPcieBlock bblk = st->bars[0].prefetchable ? XR_PCIE_BLK_PREF : XR_PCIE_BLK_MEM32;
        uint64_t bbase = st->bars[0].prefetchable ? XR_PCIE1_PREF_MEM_PA : XR_PCIE1_MEM32_PA;
        uint32_t boff = (uint32_t)(st->bars[0].assigned_pa - bbase);
        for (uint32_t i = 0u; i < 4u; ++i) {
            st->bar0_sample[i] = ops->mmio_read32(ops->ctx, bblk, boff + i * 4u);
        }
    }
    return XR_PCIE_OK;
}

/* Complete XRING O1 PCIe1 (Wi-Fi MT6639) bring-up & enumeration sequence.
 * fw_words/fw_count: Synopsys C20 PHY external ROM firmware (20,480 u32 words). */
static inline XringPcieStatus xring_pcie1_bring_up(
    const XringPcieOps *ops,
    const uint32_t *fw_words, size_t fw_count,
    uint32_t target_gen,
    bool force_clkreq,
    XringPcieState *st)
{
    if (!ops || !st || !ops->mmio_read32 || !ops->mmio_write32 ||
        !ops->delay_us || !ops->gpio_set || !ops->gpio_get || !ops->ffa_enable_pcie_pll) {
        return XR_PCIE_ERR_ARG;
    }
    memset(st, 0, sizeof(*st));

    /* Stage 1: Non-secure Pinmux + MT6639 Power-Up (EP_PMIC_EN + WF_RST) */
    st->stage = 1u;
    uint32_t m = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PERI_IOM, XR_IOM_GPIO_113_OFF);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PERI_IOM, XR_IOM_GPIO_113_OFF, m & ~0x7u);
    m = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PERI_IOM, XR_IOM_GPIO_115_OFF);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PERI_IOM, XR_IOM_GPIO_115_OFF, m & ~0x7u);
    m = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_IOM, XR_IOM_GPIO_222_OFF);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_IOM, XR_IOM_GPIO_222_OFF, (m & ~0x7u) | 1u);
    m = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_IOM, XR_IOM_GPIO_223_OFF);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_IOM, XR_IOM_GPIO_223_OFF, m & ~0x7u);

    /* Hold PERST_N LOW before powering EP */
    if (!ops->gpio_set(ops->ctx, XR_PCIE_GPIO_PERST_N, false)) {
        st->last_error = XR_PCIE_ERR_EP_PWR;
        return XR_PCIE_ERR_EP_PWR;
    }
    /* Power up MT6639 PMIC (GPIO_115=HIGH) and release WF_RST (GPIO_113 LOW->HIGH) */
    if (!ops->gpio_set(ops->ctx, XR_PCIE_GPIO_WF_RST, false) ||
        !ops->gpio_set(ops->ctx, XR_PCIE_GPIO_EP_PMIC_EN, true)) {
        st->last_error = XR_PCIE_ERR_EP_PWR;
        return XR_PCIE_ERR_EP_PWR;
    }
    ops->delay_us(ops->ctx, 20000u);
    if (!ops->gpio_set(ops->ctx, XR_PCIE_GPIO_WF_RST, true)) {
        st->last_error = XR_PCIE_ERR_EP_PWR;
        return XR_PCIE_ERR_EP_PWR;
    }
    ops->delay_us(ops->ctx, 50000u);

    uint32_t pmic_en_val = 0u;
    if (!ops->gpio_get(ops->ctx, XR_PCIE_GPIO_EP_PMIC_EN, &pmic_en_val) || pmic_en_val == 0u) {
        st->last_error = XR_PCIE_ERR_EP_PWR;
        return XR_PCIE_ERR_EP_PWR;
    }

    /* Stage 2: PERI_CRG pcie_aux (19.66 MHz) + HSS2_CRG clocks & resets */
    st->stage = 2u;
    /* PERI_CRG_CLKDIV23: SC_GT(bit12)=1, DIV(bits5:0)=24 (491.52M / 25 = 19.66M) */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PERI_CRG, XR_PERI_CRG_CLKDIV23,
                      (1u << 28u) | (1u << 12u) | (0x3Fu << 16u) | 24u);
    (void)xr_pcie_wait_bits(ops, XR_PCIE_BLK_PERI_CRG, XR_PERI_CRG_PERISTAT2,
                            XR_PERI_CRG_DIV_DONE_AUX, XR_PERI_CRG_DIV_DONE_AUX, 100u, 10u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PERI_CRG, XR_PERI_CRG_CLKGT0_W1S, XR_PERI_CRG_CLKGT0_PCIE_AUX);

    /* HSS2_CRG: enable bus_data scgt + pcie_fw div=/2 (val=1 -> 208.896 MHz) */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_CLKDIV1, (1u << 16u) | 1u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_CLKDIV2,
                      (0x7Fu << 16u) | (1u << 1u) | 1u);
    (void)xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_CLKST0,
                            XR_HSS2_CRG_DIV_DONE_FW, XR_HSS2_CRG_DIV_DONE_FW, 100u, 10u);

    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_CLKGT0_W1S, XR_HSS2_CLKGT0_PCIE1_MASK);
    ops->delay_us(ops->ctx, 50u);

    /* Assert PCIE1_POWER_UP_N cleanly before deasserting shared & core resets */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_RST0_W1C, XR_HSS2_RST0_PCIE1_POWER_UP_N);
    uint32_t rst_ro = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_RST0_RO);
    uint32_t need_rst = (~rst_ro) & (XR_HSS2_RST0_PCIE_COMMON | XR_HSS2_RST0_PCIE1_CORE);
    if (need_rst != 0u) {
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_RST0_W1S, need_rst);
    }
    ops->delay_us(ops->ctx, 50u);

    /* Stage 3: Diffbuf powerup + clk_pcie_pll via FF-A xsp1 */
    st->stage = 3u;
    uint32_t top_cfg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_SYS_TOP_CFG);
    top_cfg &= ~XR_PCIE_PHY_SW_PULL_DOWN;
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_SYS_TOP_CFG, top_cfg);

    uint64_t vco = (target_gen >= 4u) ? XR_PCIEPLL_VCO_RATE_4D8G : XR_PCIEPLL_VCO_RATE_2D4G;
    if (ops->ffa_enable_pcie_pll(ops->ctx, vco) != 0) {
        st->last_error = XR_PCIE_ERR_PLL_FFA;
        return XR_PCIE_ERR_PLL_FFA;
    }
    if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_PCIE_PLL_LOCK, 1u, 1u, 1000u, 10u)) {
        st->pll_lock_reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_PCIE_PLL_LOCK);
        st->last_error = XR_PCIE_ERR_PLL_LOCK;
        return XR_PCIE_ERR_PLL_LOCK;
    }
    st->pll_lock_reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_PCIE_PLL_LOCK);

    /* Stage 4: Deassert EP PERST_N + C20 PHY pre-init + PCTRL mem wake + PHY FW load */
    st->stage = 4u;
    ops->delay_us(ops->ctx, 100000u);
    (void)ops->gpio_set(ops->ctx, XR_PCIE_GPIO_PERST_N, true);

    /* Set RX0/RX1 CMN_REFCLK_MODE & clear diffbuf SW_DE_EMP (pcie-xring.c:1517-1530) */
    uint32_t rx0 = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_PIPE_RX0_CFG);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_PIPE_RX0_CFG, rx0 | XR_PCIE_PHY_CMN_REFCLK_MODE);
    uint32_t rx1 = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_PIPE_RX1_CFG);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_PIPE_RX1_CFG, rx1 | XR_PCIE_PHY_CMN_REFCLK_MODE);
    uint32_t sys_top = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_SYS_TOP_CFG);
    sys_top &= ~0x0000E000u; /* SW_DE_EMP_MASK */
    if (force_clkreq) {
        sys_top |= XR_PCIE_PHY_SW_MUX_CLKREQ;
    }
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_SYS_TOP_CFG, sys_top);

    /* Unmask L1.2 doze & clear APP_XFER_PENDING */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_MASK_L12_DOZE, 0u);
    uint32_t pm0 = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_PM_0);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_PM_0, pm0 & ~XR_PCIE_CTRL_APP_XFER_PENDING);

    /* Enable PHY PG mode + SRAM boot mode (when firmware provided) */
    uint32_t misc = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG);
    misc |= XR_PCIE_PHY_PG_MODE_EN;
    if (fw_words != NULL && fw_count > 0u) {
        misc &= ~0xFu;
        misc |= (0x3u << 2u); /* SRAM_BOOTLOAD_BYPASS_MODE = 3, SRAM_BYPASS_MODE = 0 */
    }
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG, misc);

    /* Exit PCTRL PCIe1 memory shutdown (hiword mask bit0=1, val bit0=0) */
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PCTRL, XR_PCTRL_MEM_LGROUP1, (1u << 16u));
    if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_PCTRL, XR_PCTRL_MEM_LPSTATUS1, 1u, 0u, 100u, 10u)) {
        st->last_error = XR_PCIE_ERR_MEM_SD;
        return XR_PCIE_ERR_MEM_SD;
    }

    /* Delay 100 us before deasserting PCIE1_POWER_UP_N (pcie-xring.c:1924) */
    ops->delay_us(ops->ctx, 100u);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_HSS2_CRG, XR_HSS2_CRG_RST0_W1S, XR_HSS2_RST0_PCIE1_POWER_UP_N);

    /* Load Synopsys C20 PHY external ROM firmware into APB0 SRAM */
    if (fw_words != NULL && fw_count > 0u) {
        if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_RPT,
                               XR_PCIE_PHY_SRAM_INIT_DONE, XR_PCIE_PHY_SRAM_INIT_DONE, 200u, 200u)) {
            st->phy_sram_rpt = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_RPT);
            st->last_error = XR_PCIE_ERR_SRAM_INIT;
            return XR_PCIE_ERR_SRAM_INIT;
        }
        st->phy_sram_rpt = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_RPT);
        for (size_t i = 0u; i < fw_count; ++i) {
            ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY_APB0, (uint32_t)((0x8000u + i) << 2u), fw_words[i]);
        }
        ops->mmio_write32(ops->ctx, XR_PCIE_BLK_PHY, XR_PCIE_PHY_MISC_CFG2, 1u);
    }

    /* Stage 5: DWC RC Init + PHYSTATUS + LTSSM Link Training + SMMU Bypass */
    st->stage = 5u;
    xr_pcie_setup_rc_dbi(ops, target_gen);
    st->rc_vid_did = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, XR_PCI_VENDOR_ID);

    if (!xr_pcie_wait_bits(ops, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PHY_STATUS,
                           XR_PCIE_CTRL_PHY_MAC_PHYSTATUS, XR_PCIE_CTRL_PHY_MAC_PHYSTATUS, 1000u, 1000u)) {
        st->phy_status_reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PHY_STATUS);
        st->ltssm_state = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE) & 0x3Fu;
        st->last_error = XR_PCIE_ERR_PHY_STATUS;
        return XR_PCIE_ERR_PHY_STATUS;
    }
    st->phy_status_reg = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_PHY_STATUS);

    uint32_t core_ctrl = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_CORE_CTRL);
    ops->mmio_write32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SII_CORE_CTRL, core_ctrl | XR_PCIE_CTRL_APP_LTSSM_EN);

    bool up = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (xr_pcie_link_is_up(ops, &st->link_debug0, &st->link_statu)) {
            up = true;
            break;
        }
        ops->delay_us(ops->ctx, 500u);
    }
    st->ltssm_state = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_CTRL, XR_PCIE_CTRL_SMLH_LTSSM_STATE) & 0x3Fu;
    if (!up) {
        st->last_error = XR_PCIE_ERR_LINK_TIMEOUT;
        return XR_PCIE_ERR_LINK_TIMEOUT;
    }

    uint32_t rc_exp = xr_pcie_find_cap(ops, XR_PCIE_BLK_DBI, XR_PCI_CAP_ID_EXP);
    if (rc_exp != 0u) {
        uint32_t ctl_sta = ops->mmio_read32(ops->ctx, XR_PCIE_BLK_DBI, rc_exp + XR_PCI_EXP_LNKCTL);
        st->rc_lnksta = (uint16_t)(ctl_sta >> 16u);
        st->link_speed = (uint8_t)(st->rc_lnksta & 0xFu);
        st->link_width = (uint8_t)((st->rc_lnksta >> 4u) & 0x3Fu);
    }

    /* Bypass HSS2 SMMU (TCU + TBU1) per running-fdt.dts bypass-smmu */
    XringPcieStatus smmu_rc = xr_pcie_bypass_smmu_port1(ops);
    if (smmu_rc != XR_PCIE_OK) {
        st->last_error = smmu_rc;
        return smmu_rc;
    }
    st->smmu_bypassed = true;

    /* Stage 6: Outbound iATU CFG0 + Endpoint 01:00.0 Enumeration + BAR Assignment */
    st->stage = 6u;
    XringPcieStatus ep_rc = xr_pcie_enumerate_ep0(ops, st);
    if (ep_rc != XR_PCIE_OK) {
        st->last_error = ep_rc;
        return ep_rc;
    }

    st->stage = 7u; /* READY: Link UP + SMMU bypassed + Endpoint enumerated + BARs assigned */
    st->last_error = XR_PCIE_OK;
    return XR_PCIE_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_PCIE_CORE_H */
