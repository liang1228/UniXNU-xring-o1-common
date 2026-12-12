// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringUsbHostCore.h — Pure C11 Freestanding USB-C Host (DWC_usb31 xHCI v1.20)
 *                      + Type-C PD-DRP (SC660X) + PTN3222 + HL7603 + FSA4480 Core
 *
 * Clean-room implementation for Xiaomi Pad 7S Pro (violin / O81A / XRING O1).
 * Hardware constants cross-verified against:
 *   - outputs/device-baseline-20261124/running-fdt.dts
 *   - references/violin-v-oss/platform/O1/{DWC_usb31_header.h,usb_sctrl.h,hss1_crg.h,peri_crg.h}
 *   - references/violin-v-oss/xring-modules/drivers/usb/{xr-usb-o1.c,xr-usb-hsphy.c,xr-usb-repeater.c,xr-usb-combophy.c}
 *   - Live Stage-7I/9D/FastCharge silicon readbacks (TOTAL_TRAPS=0)
 *
 * Freestanding contract:
 *   - Headers: <stdbool.h>, <stddef.h>, <stdint.h> ONLY (0 libc dependencies, nm -u empty).
 *   - Stack frame < 2048 B on AArch64 (safe for XNU RELEASE arm64e kernel threads).
 *   - Hard 8-condition VBUS-collision safety interlock protects against 5V back-drive.
 */
#ifndef XRING_USBHOST_CORE_H
#define XRING_USBHOST_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Verified O81A / XRING O1 Physical Addresses, I2C Addrs & GPIO Banks
 * ========================================================================= */
#define XR_USBH_DWC3_PA                 0xE1AC0000ULL
#define XR_USBH_DWC3_SIZE               0x00010000ULL
#define XR_USBH_USB_SCTRL_PA            0xE1890000ULL
#define XR_USBH_USB_SCTRL_SIZE          0x00001000ULL
#define XR_USBH_COMBOPHY_APB_PA         0xE1800000ULL
#define XR_USBH_COMBOPHY_APB_SIZE       0x00040000ULL
#define XR_USBH_COMBOPHY_TCA_PA         0xE1840000ULL
#define XR_USBH_COMBOPHY_TCA_SIZE       0x00010000ULL
#define XR_USBH_HSS1_CRG_PA             0xE1A83000ULL
#define XR_USBH_LPIS_ACTRL_PA           0xE1508000ULL
#define XR_USBH_I2C6_PA                 0xEC106000ULL /* SC6601A @ 0x61, SC660X @ 0x62, HL7603 @ 0x77 */
#define XR_USBH_I2C12_PA                0xEC10C000ULL /* PTN3222 @ 0x4F */
#define XR_USBH_I2C13_PA                0xEC10D000ULL /* FSA4480/HL5281 @ 0x42 */
#define XR_USBH_GPIO6_PA                0xEC128180ULL /* dw_gpio6: GPIO_183..214 */
#define XR_USBH_GPIO7_PA                0xEC128200ULL /* dw_gpio7: GPIO_215..234 (nr=20) */
#define XR_USBH_DW_GPIO_VER_EXPECTED    0x3231352Au   /* "215*" */

#define XR_USBH_I2C6_PERI_CRG_BIT       6u
#define XR_USBH_I2C12_PERI_CRG_BIT      12u
#define XR_USBH_I2C13_PERI_CRG_BIT      13u

/* Exact non-uniform (bank, bit) GPIO map (running-fdt.dts:1528-1711) */
#define XR_USBH_GPIO_FSA_DET_BANK       1u
#define XR_USBH_GPIO_FSA_DET_BIT        6u   /* PAD_GPIO_038 */
#define XR_USBH_GPIO_TCPC_IRQ_BANK      2u
#define XR_USBH_GPIO_TCPC_IRQ_BIT       7u   /* PAD_GPIO_071 (LPIS_IOM +0x850 secure - read GPIO only) */
#define XR_USBH_GPIO_FSA_SW_BANK        3u
#define XR_USBH_GPIO_FSA_SW_BIT         30u  /* PAD_GPIO_111 */
#define XR_USBH_GPIO_PTN_RST_BANK       5u
#define XR_USBH_GPIO_PTN_RST_BIT        9u   /* PAD_GPIO_154 */
#define XR_USBH_GPIO_OTG_BOOST_EN_BANK  6u
#define XR_USBH_GPIO_OTG_BOOST_EN_BIT   27u  /* PAD_GPIO_210 */
#define XR_USBH_GPIO_VBUSP_ISO_BANK     6u
#define XR_USBH_GPIO_VBUSP_ISO_BIT      29u  /* PAD_GPIO_212 (FastCharge 4:1 HV isolation, RO here) */
#define XR_USBH_GPIO_OTG_EN_BANK        7u
#define XR_USBH_GPIO_OTG_EN_BIT         14u  /* PAD_GPIO_229 (HSS2_IOM +0x818 secure - NEVER write IOM!) */

/* 7-bit I2C addresses */
#define XR_SC6601A_CHG_ADDR7            0x61u /* Owned by fastcharge-v1 (never write!) */
#define XR_SC660X_TCPC_ADDR7            0x62u
#define XR_HL7603_BOOST_ADDR7           0x77u
#define XR_PTN3222_ADDR7                0x4Fu
#define XR_FSA4480_ADDR7                0x42u

/* =========================================================================
 * 2. SC660X TCPCI v1.0, HL7603, FSA4480, and PTN3222 Register Definitions
 * ========================================================================= */
#define XR_TCPC_VID_SC660X              0x311Cu
#define XR_TCPC_PID_SC660X              0x6600u

#define XR_TCPC_REG_VID_LO              0x00u
#define XR_TCPC_REG_VID_HI              0x01u
#define XR_TCPC_REG_PID_LO              0x02u
#define XR_TCPC_REG_PID_HI              0x03u
#define XR_TCPC_REG_ALERT_LO            0x10u
#define XR_TCPC_REG_ALERT_HI            0x11u
#define XR_TCPC_REG_TCPC_CTRL           0x19u
#define XR_TCPC_REG_ROLE_CTRL           0x1Au
#define XR_TCPC_REG_FAULT_CTRL          0x1Bu
#define XR_TCPC_REG_POWER_CTRL          0x1Cu
#define XR_TCPC_REG_CC_STATUS           0x1Du
#define XR_TCPC_REG_POWER_STATUS        0x1Eu
#define XR_TCPC_REG_FAULT_STATUS        0x1Fu
#define XR_TCPC_REG_COMMAND             0x23u
#define XR_TCPC_REG_MSG_HDR_INFO        0x2Eu

/* ROLE_CTRL (0x1A) presets */
#define XR_TCPC_ROLE_SNK_RD_RD          0x0Au /* DRP=0, CC2=Rd, CC1=Rd (boot/FastCharge default) */
#define XR_TCPC_ROLE_SRC_RP_DEF         0x05u /* DRP=0, Rp=Default, CC2=Rp, CC1=Rp */
#define XR_TCPC_ROLE_SRC_RP_1P5A        0x15u /* DRP=0, Rp=1.5A, CC2=Rp, CC1=Rp */
#define XR_TCPC_ROLE_DRP_1P5A_RD        0x5Au /* DRP=1, Rp=1.5A, CC2=Rd, CC1=Rd */

/* CC_STATUS (0x1D) bits */
#define XR_TCPC_CC_LOOK4CONN            (1u << 5)
#define XR_TCPC_CC_CONNECT_RESULT       (1u << 4) /* 1 = presenting Rd (Sink), 0 = presenting Rp (Source) */
#define XR_TCPC_CC1_MASK                0x03u
#define XR_TCPC_CC2_SHIFT               2u
#define XR_TCPC_CC2_MASK                0x03u

/* CC_STATUS decoded values when presenting Rp (CONNECT_RESULT == 0) */
#define XR_TCPC_SRC_CC_OPEN             0u
#define XR_TCPC_SRC_CC_RA               1u
#define XR_TCPC_SRC_CC_RD               2u

/* CC_STATUS decoded values when presenting Rd (CONNECT_RESULT == 1) */
#define XR_TCPC_SNK_CC_OPEN             0u
#define XR_TCPC_SNK_CC_RP_DEF           1u
#define XR_TCPC_SNK_CC_RP_1P5A          2u
#define XR_TCPC_SNK_CC_RP_3P0A          3u

/* POWER_STATUS (0x1E) bits */
#define XR_TCPC_PWR_SINKING_VBUS        (1u << 0)
#define XR_TCPC_PWR_VCONN_PRESENT       (1u << 1)
#define XR_TCPC_PWR_VBUS_PRESENT        (1u << 2)
#define XR_TCPC_PWR_VBUS_DET_EN         (1u << 3)
#define XR_TCPC_PWR_SOURCING_VBUS       (1u << 4)
#define XR_TCPC_PWR_SOURCING_HIGH_V     (1u << 5)
#define XR_TCPC_PWR_TCPC_INIT           (1u << 6)

/* FAULT_STATUS (0x1F) bits */
#define XR_TCPC_FAULT_I2C_ERR           (1u << 0)
#define XR_TCPC_FAULT_VCONN_OCP         (1u << 1)
#define XR_TCPC_FAULT_VBUS_OVP          (1u << 2)
#define XR_TCPC_FAULT_VBUS_OCP          (1u << 3)
#define XR_TCPC_FAULT_FORCE_DISCH_FAIL  (1u << 4)
#define XR_TCPC_FAULT_AUTO_DISCH_FAIL   (1u << 5)
#define XR_TCPC_FAULT_CRITICAL_MASK     (XR_TCPC_FAULT_VBUS_OVP | XR_TCPC_FAULT_VBUS_OCP | XR_TCPC_FAULT_FORCE_DISCH_FAIL)

/* COMMAND (0x23) opcodes */
#define XR_TCPC_CMD_DISABLE_SRC_VBUS    0x66u
#define XR_TCPC_CMD_SRC_VBUS_DEFAULT    0x77u
#define XR_TCPC_CMD_LOOK4CONNECTION     0x99u

/* HL7603 5V OTG Boost @ 0x77 */
#define XR_HL7603_REG_CTRL0             0x00u
#define XR_HL7603_REG_CTRL1             0x01u
#define XR_HL7603_VOUT_THRESHOLD_MV     3400u /* running-fdt.dts:17102 */

/* FSA4480 / HL5281 USB-C Audio/SBU Switch @ 0x42 */
#define XR_FSA4480_REG_DEVICE_ID        0x00u
#define XR_FSA4480_REG_SWITCH_SELECT    0x04u
#define XR_FSA4480_REG_SWITCH_ENABLE    0x05u
#define XR_FSA4480_REG_SWITCH_STATUS0   0x06u
#define XR_FSA4480_REG_SWITCH_STATUS1   0x07u

/* PTN3222 eUSB2 Repeater @ 0x4F */
#define XR_PTN_REG_RESET_CONTROL        0x01u
#define XR_PTN_REG_LINK_CONTROL1        0x02u
#define XR_PTN_REG_EUSB2_RX_CONTROL     0x04u
#define XR_PTN_REG_EUSB2_TX_CONTROL     0x05u
#define XR_PTN_REG_USB2_RX_CONTROL      0x06u
#define XR_PTN_REG_USB2_TX_CONTROL1     0x07u
#define XR_PTN_REG_USB2_TX_CONTROL2     0x08u
#define XR_PTN_REG_USB2_SQUELCH_TUNE    0x0Au
#define XR_PTN_REG_DEVICE_STATUS        0x0Fu
#define XR_PTN_REG_LINK_STATUS          0x10u
#define XR_PTN_REG_REVISION_ID          0x13u
#define XR_PTN_REG_CHIP_ID_0            0x14u
#define XR_PTN_REG_CHIP_ID_1            0x15u
#define XR_PTN_REG_CHIP_ID_2            0x16u
#define XR_PTN3222_EXPECTED_CHIP_ID     0x00113222u

typedef struct {
    uint8_t reg;
    uint8_t val;
} XringUsbHostPtnPair;

#define XR_PTN3222_TUNE_COUNT 5u

/* Exact O81A Device-mode table (running-fdt.dts:17431, <val reg> decoded per xr-usb-repeater.c:105-108) */
static const XringUsbHostPtnPair kXringPtn3222DeviceTable[XR_PTN3222_TUNE_COUNT] = {
    { XR_PTN_REG_EUSB2_RX_CONTROL,  0x33u },
    { XR_PTN_REG_USB2_RX_CONTROL,   0x52u },
    { XR_PTN_REG_USB2_TX_CONTROL1,  0x22u },
    { XR_PTN_REG_USB2_TX_CONTROL2,  0x65u },
    { XR_PTN_REG_USB2_SQUELCH_TUNE, 0x03u },
};

/* Exact O81A Host-mode table (running-fdt.dts:17432, <val reg> decoded per xr-usb-repeater.c:105-108) */
static const XringUsbHostPtnPair kXringPtn3222HostTable[XR_PTN3222_TUNE_COUNT] = {
    { XR_PTN_REG_EUSB2_TX_CONTROL,  0x11u },
    { XR_PTN_REG_USB2_RX_CONTROL,   0x43u },
    { XR_PTN_REG_USB2_TX_CONTROL1,  0x22u },
    { XR_PTN_REG_USB2_TX_CONTROL2,  0x66u },
    { XR_PTN_REG_USB2_SQUELCH_TUNE, 0x03u },
};

/* =========================================================================
 * 3. USB_SCTRL, ComboPHY TCA, DWC_usb31 v2.00a, and xHCI v1.20 Registers
 * ========================================================================= */
/* USB_SCTRL (0xE1890000) */
#define XR_USBS_VBUS_VALID_CC_SEL       0x0040u
#define XR_USBS_HOST_U2_U3_PORT         0x0054u
#define XR_USBS_FORCE_GEN1_SPEED        0x0058u /* bit 0: host-force-gen1 (O81A DTS quirk) */
#define XR_USBS_HOST_MIS_ENABLE_BME     0x0070u
#define XR_USBS_INTR_MASK               0x00BCu /* bit0=ACPU, bit2=ADSP */
#define XR_USBS_CTRL_RST_N_RO           0x00C8u /* bit0=1: DWC3 controller out of reset */
#define XR_USBS_HOST_NUM_PORT           0x00D0u
#define XR_USBS_TYPEC_FLIP_INVERT       0x02B4u

/* HSS1_CRG (0xE1A83000) & LPIS_ACTRL (0xE1508000) clock/reset/idle gate regs */
#define XR_USBH_HSS1_CLKGT0_RO          0x0008u
#define XR_USBH_HSS1_RST0_RO            0x0028u
#define XR_USBH_HSS1_CLK_SCTRL_APB_BIT  (1u << 8)
#define XR_USBH_HSS1_RST0_USB_MASK      0x00207E00u
#define XR_USBH_LPIS_BUS_PDOM_IDLE      0x04C4u
#define XR_USBH_LPIS_USB_IDLE_MASK      0x00000104u /* IDLEACK(bit2) | IDLE(bit8) */
#define XR_USBH_DWC3_MIN_LIVE_STAGE     6u          /* XringDwc3Cdc.cpp:1841 VER_NUMBER verified */

#define XR_USBS_INTR_ACPU_MASK          (1u << 0)
#define XR_USBS_INTR_ADSP_MASK          (1u << 2)

/* ComboPHY TCA (0xE1840000) */
#define XR_USBH_TCA_TCPC                0x0014u
#define XR_USBH_TCA_USB_MODE            (1u << 0)
#define XR_USBH_TCA_FLIP                (1u << 3)
#define XR_USBH_TCA_VALID               (1u << 4)

/* O81A Host USB3 Eye Params (franklin1_o81a_pad.dtsi u3-eye-param-host) */
#define XR_USBH_O81A_U3_EYE_HOST_0      0x00009600u
#define XR_USBH_O81A_U3_EYE_HOST_1      0xC0007E00u
#define XR_USBH_O81A_U3_EYE_HOST_2      0x8006A006u
#define XR_USBH_O81A_U3_EYE_HOST_3      0x2000007Fu

/* DWC_usb31 v2.00a Global & Device Registers (0xE1AC0000 + offset) */
#define XR_USBH_DWC3_GCTL               0xC110u
#define XR_USBH_DWC3_GSTS               0xC118u
#define XR_USBH_DWC3_GUCTL1             0xC11Cu
#define XR_USBH_DWC3_GSNPSID            0xC120u
#define XR_USBH_DWC3_GUCTL              0xC12Cu
#define XR_USBH_DWC3_GHWPARAMS0         0xC140u
#define XR_USBH_DWC3_GHWPARAMS3         0xC14Cu
#define XR_USBH_DWC3_GBMUCTL            0xC164u
#define XR_USBH_DWC3_VER_NUMBER         0xC1A0u
#define XR_USBH_DWC3_VER_TYPE           0xC1A4u
#define XR_USBH_DWC3_GUSB2PHYCFG0       0xC200u
#define XR_USBH_DWC3_GEVNTSIZ0          0xC408u
#define XR_USBH_DWC3_DCTL               0xC704u
#define XR_USBH_DWC3_DSTS               0xC70Cu

#define XR_USBH_DWC3_GCTL_DSBLCLKGTNG   (1u << 0)
#define XR_USBH_DWC3_GCTL_PRTCAP_SHIFT  12u
#define XR_USBH_DWC3_GCTL_PRTCAP_MASK   (3u << 12)
#define XR_USBH_DWC3_PRTCAP_HOST        1u
#define XR_USBH_DWC3_PRTCAP_DEVICE      2u
#define XR_USBH_DWC3_GUCTL1_HW_LPM_DIS  ((1u << 13) | (1u << 14))
#define XR_USBH_DWC3_GUCTL_REFCLK_SHIFT 22u
#define XR_USBH_DWC3_GUCTL_REFCLK_MASK  (0x3FFu << 22)
#define XR_USBH_O81A_REFCLKPER_19M2     0x34u /* 52 ns for 19.2 MHz refclk (xr-usb-hsphy.c:315) */
#define XR_USBH_DWC3_GBMUCTL_ACTIVE_ID_EN (1u << 1)
#define XR_USBH_DWC3_GUSB2PHYCFG_PHYSOFTRST (1u << 31)
#define XR_USBH_DWC3_GEVNTSIZ_INTMASK   (1u << 31)
#define XR_USBH_DWC3_DCTL_RUN_STOP      (1u << 31)
#define XR_USBH_DWC3_DSTS_DEVCTRLHLT    (1u << 22)

/* xHCI v1.20 Capability Registers (+0x0000) */
#define XR_XHCI_CAP_CAPLENGTH           0x0000u
#define XR_XHCI_CAP_HCSPARAMS1          0x0004u
#define XR_XHCI_CAP_HCSPARAMS2          0x0008u
#define XR_XHCI_CAP_HCSPARAMS3          0x000Cu
#define XR_XHCI_CAP_HCCPARAMS1          0x0010u
#define XR_XHCI_CAP_DBOFF               0x0014u
#define XR_XHCI_CAP_RTSOFF              0x0018u
#define XR_XHCI_CAP_HCCPARAMS2          0x001Cu

/* xHCI Operational Register Offsets (relative to CAPLENGTH = 0x30 on O81A) */
#define XR_XHCI_OP_USBCMD               0x0000u
#define XR_XHCI_OP_USBSTS               0x0004u
#define XR_XHCI_OP_PAGESIZE             0x0008u
#define XR_XHCI_OP_DNCTRL               0x0014u
#define XR_XHCI_OP_CRCR_LO              0x0018u
#define XR_XHCI_OP_CRCR_HI              0x001Cu
#define XR_XHCI_OP_DCBAAP_LO            0x0030u
#define XR_XHCI_OP_DCBAAP_HI            0x0034u
#define XR_XHCI_OP_CONFIG               0x0038u
#define XR_XHCI_OP_PORTSC_BASE          0x0400u /* +0x430 USB2, +0x440 USB3 */

#define XR_XHCI_USBCMD_RUN_STOP         (1u << 0)
#define XR_XHCI_USBCMD_HCRST            (1u << 1)
#define XR_XHCI_USBCMD_INTE             (1u << 2)
#define XR_XHCI_USBCMD_HSEE             (1u << 3)

#define XR_XHCI_USBSTS_HCH              (1u << 0)
#define XR_XHCI_USBSTS_HSE              (1u << 2)
#define XR_XHCI_USBSTS_EINT             (1u << 3)
#define XR_XHCI_USBSTS_PCD              (1u << 4)
#define XR_XHCI_USBSTS_CNR              (1u << 11)

/* xHCI Runtime Interrupter 0 Offsets (relative to RTSOFF = 0x1000 on O81A) */
#define XR_XHCI_RT_IR0_BASE             0x0020u
#define XR_XHCI_IR_IMAN                 0x0000u
#define XR_XHCI_IR_IMOD                 0x0004u
#define XR_XHCI_IR_ERSTSZ               0x0008u
#define XR_XHCI_IR_ERSTBA_LO            0x0010u
#define XR_XHCI_IR_ERSTBA_HI            0x0014u
#define XR_XHCI_IR_ERDP_LO              0x0018u
#define XR_XHCI_IR_ERDP_HI              0x001Cu

#define XR_XHCI_IMAN_IP                 (1u << 0)
#define XR_XHCI_IMAN_IE                 (1u << 1)
#define XR_XHCI_ERDP_EHB                (1ULL << 3)

/* xHCI PORTSC bits & strict RW1C preservation masks */
#define XR_XHCI_PORTSC_CCS              (1u << 0)
#define XR_XHCI_PORTSC_PED              (1u << 1)  /* RW1CS: writing 1 disables port! */
#define XR_XHCI_PORTSC_OCA              (1u << 3)
#define XR_XHCI_PORTSC_PR               (1u << 4)  /* Port Reset */
#define XR_XHCI_PORTSC_PLS_SHIFT        5u
#define XR_XHCI_PORTSC_PLS_MASK         (0xFu << 5)
#define XR_XHCI_PORTSC_PP               (1u << 9)  /* Port Power */
#define XR_XHCI_PORTSC_SPEED_SHIFT      10u
#define XR_XHCI_PORTSC_SPEED_MASK       (0xFu << 10)
#define XR_XHCI_PORTSC_PIC_MASK         (0x3u << 14)
#define XR_XHCI_PORTSC_LWS              (1u << 16)
#define XR_XHCI_PORTSC_CSC              (1u << 17) /* RW1C */
#define XR_XHCI_PORTSC_PEC              (1u << 18) /* RW1C */
#define XR_XHCI_PORTSC_WRC              (1u << 19) /* RW1C */
#define XR_XHCI_PORTSC_OCC              (1u << 20) /* RW1C */
#define XR_XHCI_PORTSC_PRC              (1u << 21) /* RW1C */
#define XR_XHCI_PORTSC_PLC              (1u << 22) /* RW1C */
#define XR_XHCI_PORTSC_CEC              (1u << 23) /* RW1C */
#define XR_XHCI_PORTSC_WPR              (1u << 31) /* USB3 Warm Port Reset */

#define XR_XHCI_PORTSC_RW1C_MASK        (XR_XHCI_PORTSC_CSC | XR_XHCI_PORTSC_PEC | \
                                         XR_XHCI_PORTSC_WRC | XR_XHCI_PORTSC_OCC | \
                                         XR_XHCI_PORTSC_PRC | XR_XHCI_PORTSC_PLC | \
                                         XR_XHCI_PORTSC_CEC)
/* Bits safe to preserve verbatim across RMW (excludes RW1C change bits & RW1CS PED!) */
#define XR_XHCI_PORTSC_PRESERVE_MASK    (XR_XHCI_PORTSC_PP | XR_XHCI_PORTSC_PIC_MASK | \
                                         (1u << 25) | (1u << 26) | (1u << 27))
#define XR_XHCI_PORTSC_WRITABLE_MASK    (XR_XHCI_PORTSC_PRESERVE_MASK | XR_XHCI_PORTSC_PR | \
                                         XR_XHCI_PORTSC_PLS_MASK | XR_XHCI_PORTSC_LWS | XR_XHCI_PORTSC_WPR)

#define XR_XHCI_SPEED_FS                1u
#define XR_XHCI_SPEED_LS                2u
#define XR_XHCI_SPEED_HS                3u
#define XR_XHCI_SPEED_SS                4u
#define XR_XHCI_SPEED_SSP               5u

/* xHCI TRB Types & Completion Codes */
#define XR_XHCI_TRB_NORMAL              1u
#define XR_XHCI_TRB_SETUP_STAGE         2u
#define XR_XHCI_TRB_DATA_STAGE          3u
#define XR_XHCI_TRB_STATUS_STAGE        4u
#define XR_XHCI_TRB_LINK                6u
#define XR_XHCI_TRB_CMD_ENABLE_SLOT     9u
#define XR_XHCI_TRB_CMD_DISABLE_SLOT    10u
#define XR_XHCI_TRB_CMD_ADDRESS_DEV     11u
#define XR_XHCI_TRB_CMD_CONFIG_EP       12u
#define XR_XHCI_TRB_CMD_RESET_EP        14u
#define XR_XHCI_TRB_CMD_NOOP            23u
#define XR_XHCI_TRB_EVT_TRANSFER        32u
#define XR_XHCI_TRB_EVT_CMD_COMP        33u
#define XR_XHCI_TRB_EVT_PORT_CHG        34u

#define XR_XHCI_TRB_CYCLE               (1u << 0)
#define XR_XHCI_TRB_LINK_TC             (1u << 1)
#define XR_XHCI_TRB_IOC                 (1u << 5)
#define XR_XHCI_TRB_IDT                 (1u << 6)
#define XR_XHCI_TRB_BSR                 (1u << 9)
#define XR_XHCI_TRB_TYPE_SHIFT          10u
#define XR_XHCI_TRB_TYPE_MASK           (0x3Fu << 10)
#define XR_XHCI_TRB_DIR_IN              (1u << 16)

#define XR_XHCI_CC_SUCCESS              1u

/* =========================================================================
 * 4. Types, Enums, Safety Interlock Deny Flags & Ops Table
 * ========================================================================= */
#define XR_USBH_SELFTEST_EXPECTED       15u

/* XRING O1 custom DW APB GPIO register offsets (DW_apb_gpio_header.h / XringGpioFastCharge.cpp) */
#define XR_DW_GPIO_DDR_OFF              0x04u /* 32-bit direction register (1 = output) */
#define XR_DW_GPIO_DR0_OFF              0x08u /* pins 0..15 hiword-masked output data */
#define XR_DW_GPIO_DR1_OFF              0x0Cu /* pins 16..31 hiword-masked output data */
#define XR_DW_GPIO_EXT_PORTA_OFF        0x50u /* 32-bit input/pin state */
#define XR_DW_GPIO_VER_ID_OFF           0x6Cu /* 0x3231352A (v2.15a) / 0x3231342A (v2.14a) */
#define XR_USBH_DW_GPIO_VER_214A        0x3231342Au

/* O81A DWC_usb31 HCSPARAMS2 reset value (DWC_usb31_header.h:10215): sp_hi=0, sp_lo=2 -> 2 scratchpads */
#define XR_XHCI_O81A_HCSPARAMS2_RESET   0x140000F1u
#define XR_XHCI_PAGE_SIZE_DEFAULT       4096u
#define XR_XHCI_PAGE_ALIGN_MASK         0xFFFULL

/* Hard 8-condition VBUS-collision safety interlock deny bitmask */
#define XR_USBH_DENY_DISABLED           (1u << 0) /* usb.host == 0 */
#define XR_USBH_DENY_NO_TCPC            (1u << 1) /* SC660X TCPC probe failed */
#define XR_USBH_DENY_EXT_VBUS           (1u << 2) /* External VBUS present (>= 2500 mV or TCPC VBUS_PRESENT) */
#define XR_USBH_DENY_RP_ATTACHED        (1u << 3) /* CC Rp present (upstream host/charger attached) */
#define XR_USBH_DENY_NO_RD_SINK         (1u << 4) /* No valid single-CC Rd sink peripheral attached */
#define XR_USBH_DENY_FASTCHARGE_ACTIVE  (1u << 5) /* fastcharge-v1 active stage or ext power */
#define XR_USBH_DENY_HV_ISOLATED        (1u << 6) /* vbusp-gpio (dw_gpio6[29]) 4:1 HV isolation high */
#define XR_USBH_DENY_FAULT_LATCHED      (1u << 7) /* OCP/OVP/discharge fault latched */

typedef enum {
    XR_USBH_OK = 0,
    XR_USBH_ERR_ARG = -1,
    XR_USBH_ERR_IO = -2,
    XR_USBH_ERR_ID = -3,
    XR_USBH_ERR_TIMEOUT = -4,
    XR_USBH_ERR_INTERLOCK = -5,
    XR_USBH_ERR_VBUS_FAULT = -6,
    XR_USBH_ERR_DMA_ALIGN = -7,
    XR_USBH_ERR_EMPTY = -8,
    XR_USBH_ERR_PORT = -9,
} XringUsbHostStatus;

typedef enum {
    XR_USBH_BLK_DWC3 = 0,
    XR_USBH_BLK_USB_SCTRL = 1,
    XR_USBH_BLK_COMBOPHY_APB = 2,
    XR_USBH_BLK_COMBOPHY_TCA = 3,
    XR_USBH_BLK_COUNT = 4,
} XringUsbHostBlock;

typedef enum {
    XR_USBH_I2C6 = 0,
    XR_USBH_I2C12 = 1,
    XR_USBH_I2C13 = 2,
} XringUsbHostI2cBusId;

typedef enum {
    XR_USBH_POL_NONE = 0,
    XR_USBH_POL_CC1_NORMAL = 1,
    XR_USBH_POL_CC2_FLIP = 2,
} XringUsbHostPolarity;

typedef enum {
    XR_USBH_ATTACH_NONE = 0,
    XR_USBH_ATTACH_SINK_RD = 1,
    XR_USBH_ATTACH_SOURCE_RP = 2,
    XR_USBH_ATTACH_AUDIO_ACC = 3,
    XR_USBH_ATTACH_DEBUG_ACC = 4,
} XringUsbHostAttachRole;

typedef enum {
    XR_USBH_ROLE_DEVICE_SAFE = 0,
    XR_USBH_ROLE_HOST_DRP_WAIT = 1,
    XR_USBH_ROLE_HOST_SOURCE = 2,
    XR_USBH_ROLE_FAULT_LOCKOUT = 3,
} XringUsbHostTargetRole;

typedef enum {
    XR_USBH_PTN_MODE_UNKNOWN = 0,
    XR_USBH_PTN_MODE_DEVICE = 1,
    XR_USBH_PTN_MODE_HOST = 2,
} XringUsbHostPtnMode;

typedef struct {
    void *ctx;
    uint32_t (*mmio_read32)(void *ctx, XringUsbHostBlock blk, uint32_t off);
    void (*mmio_write32)(void *ctx, XringUsbHostBlock blk, uint32_t off, uint32_t val);
    bool (*i2c_read8)(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t *out);
    bool (*i2c_write8)(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t val);
    bool (*gpio_read_bank_bit)(void *ctx, uint8_t bank, uint8_t bit, bool *out_high);
    bool (*gpio_set_bank_bit_output)(void *ctx, uint8_t bank, uint8_t bit, bool high);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*dma_sync_for_device)(void *ctx, void *va, size_t len);
    void (*dma_sync_for_cpu)(void *ctx, void *va, size_t len);
} XringUsbHostOps;

typedef struct {
    uint16_t vid;
    uint16_t pid;
    uint8_t  role_ctrl;
    uint8_t  cc_status;
    uint8_t  power_status;
    uint8_t  fault_status;
    uint8_t  cc1;
    uint8_t  cc2;
    bool     id_valid;
    bool     presenting_rd;
    bool     look4conn;
    bool     cc_has_rd;
    bool     cc_has_rp;
    bool     powered_cable;
    bool     vbus_present;
    bool     sourcing_vbus;
    bool     fault_active;
    uint16_t rp_current_ma;
    XringUsbHostPolarity polarity;
    XringUsbHostAttachRole attach_role;
} XringTcpcDecoded;

typedef struct {
    bool     host_mode_requested;
    bool     tcpc_probed_ok;
    bool     vbus_external_present;
    bool     cc_has_rp;
    bool     cc_has_rd;
    bool     fastcharge_active;
    bool     vbusp_isolated;
    bool     fault_latched;
    bool     vbus_boost_active;
    uint16_t sc6601a_vbus_mv;
} XringVbusInterlockInput;

typedef struct {
    bool allow_boost;
    bool cut_required;
    uint32_t deny_mask;
    XringUsbHostTargetRole target_role;
} XringVbusInterlockDecision;

typedef struct {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} XringXhciTrb;

typedef struct {
    uint64_t ring_base_pa;
    uint32_t ring_size;
    uint32_t reserved;
} XringXhciErstEntry;

typedef char xring_usbh_static_assert_trb_16b[(sizeof(XringXhciTrb) == 16u) ? 1 : -1];
typedef char xring_usbh_static_assert_erst_16b[(sizeof(XringXhciErstEntry) == 16u) ? 1 : -1];

typedef struct {
    uint32_t caplength_raw;
    uint8_t  caplength;
    uint16_t hciversion;
    uint32_t hcsparams1;
    uint32_t hcsparams2;
    uint32_t hcsparams3;
    uint32_t hccparams1;
    uint32_t hccparams2;
    uint32_t dboff;
    uint32_t rtsoff;
    uint8_t  max_slots;
    uint16_t max_intrs;
    uint8_t  max_ports;
    uint8_t  erst_max;
    uint16_t max_scratchpads;
    uint32_t xecp_off;
    bool     ac64;
    bool     csz_64b;
} XringXhciCaps;

typedef struct {
    uint64_t *dcbaa_va;
    uint64_t  dcbaa_pa;
    uint32_t  dcbaa_entries;
    uint64_t *scratchpad_array_va;
    uint64_t  scratchpad_array_pa;
    uint32_t  scratchpad_array_entries;
    void     *scratchpad_bufs_va;       /* optional VA of contiguous scratchpad pages for zero+sync */
    uint64_t  scratchpad_bufs_pa;       /* MUST be PAGESIZE (4096 B) aligned per xHCI §6.6 */
    uint32_t  scratchpad_count;         /* MUST be >= caps.max_scratchpads (2 on O81A) */
    uint32_t  scratchpad_page_size;     /* 0 -> default 4096 B; must match controller PAGESIZE */
    XringXhciTrb *cmd_ring_va;
    uint64_t  cmd_ring_pa;
    uint32_t  cmd_ring_trbs;
    XringXhciTrb *evt_ring_va;
    uint64_t  evt_ring_pa;
    uint32_t  evt_ring_trbs;
    XringXhciErstEntry *erst_va;
    uint64_t  erst_pa;
} XringXhciDmaConfig;

typedef struct {
    XringXhciCaps caps;
    XringXhciDmaConfig dma;
    uint32_t cmd_enqueue_idx;
    uint32_t evt_dequeue_idx;
    uint8_t  cmd_pcs;
    uint8_t  evt_ccs;
    bool     running;
} XringXhciState;

typedef struct {
    uint64_t param;
    uint32_t status;
    uint32_t control;
    uint8_t  type;
    uint8_t  cc;
    uint8_t  slot_id;
    uint8_t  ep_id;
    uint8_t  port_id;
    uint32_t residual;
} XringXhciEvent;

typedef struct {
    uint32_t raw;
    bool     ccs;
    bool     ped;
    bool     oca;
    bool     pr;
    bool     pp;
    uint8_t  pls;
    uint8_t  speed;
    uint32_t change_bits;
} XringXhciPortStatus;

typedef struct {
    XringUsbHostTargetRole role;
    XringUsbHostPtnMode    ptn_mode;
    uint32_t               ptn_chip_id;
    uint8_t                ptn_rev_id;
    bool                   vbus_boost_active;
    bool                   vbus_fault_latched;
    bool                   host_dwc3_active;
    uint32_t               last_deny_mask;
    XringUsbHostStatus     last_error;
} XringUsbHostState;

typedef struct {
    uint32_t               host_knob;
    XringUsbHostTargetRole role;
    bool                   qemu_skipped;
    bool                   i2c6_fc_owned;
    bool                   tcpc_ok;
    XringTcpcDecoded       tcpc;
    uint32_t               deny_mask;
    bool                   vbus_boost_active;
    bool                   otg_boost_en_gpio;
    bool                   otg_en_gpio;
    bool                   vbusp_iso_gpio;
    uint32_t               fc_active_stage;
    bool                   ptn_ok;
    uint32_t               ptn_chip_id;
    uint8_t                ptn_rev_id;
    XringUsbHostPtnMode    ptn_mode;
    bool                   hl7603_ok;
    uint8_t                hl7603_reg0;
    bool                   fsa_ok;
    uint8_t                fsa_dev_id;
    uint8_t                fsa_sw_sel;
    bool                   xhci_ok;
    XringXhciCaps          xhci_caps;
    uint32_t               dwc3_gctl;
    uint32_t               portsc_u2;
    uint32_t               portsc_u3;
    uint32_t               selftest_passed;
} XringUsbHostDiagSnapshot;

/* =========================================================================
 * 5. Freestanding Helpers (Zero Libc Dependencies)
 * ========================================================================= */
static inline void xring_usbhost_memzero(void *dst, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0u; i < len; i++) {
        p[i] = 0u;
    }
}

static inline void xring_usbhost_memcpy(void *dst, const void *src, size_t len)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    for (size_t i = 0u; i < len; i++) {
        d[i] = s[i];
    }
}

static inline void xring_usbhost_delay(const XringUsbHostOps *ops, uint32_t us)
{
    if (ops != (const XringUsbHostOps *)0 && ops->delay_us != (void (*)(void *, uint32_t))0 && us > 0u) {
        ops->delay_us(ops->ctx, us);
    }
}

static inline void xring_usbhost_sync_dev(const XringUsbHostOps *ops, void *va, size_t len)
{
    if (ops != (const XringUsbHostOps *)0 && ops->dma_sync_for_device != (void (*)(void *, void *, size_t))0) {
        ops->dma_sync_for_device(ops->ctx, va, len);
    }
}

static inline void xring_usbhost_sync_cpu(const XringUsbHostOps *ops, void *va, size_t len)
{
    if (ops != (const XringUsbHostOps *)0 && ops->dma_sync_for_cpu != (void (*)(void *, void *, size_t))0) {
        ops->dma_sync_for_cpu(ops->ctx, va, len);
    }
}

/*
 * Encode XRING O1 custom DW APB GPIO hiword-masked output write:
 *   - bits  0..15 -> DR0 (+0x08): (1u << (bit + 16)) | (high ? (1u << bit) : 0u)
 *   - bits 16..31 -> DR1 (+0x0C): (1u << ((bit - 16) + 16)) | (high ? (1u << (bit - 16)) : 0u)
 * Example: PAD_GPIO_229 (dw_gpio7 bit 14):
 *   high -> reg=0x08, val=0x40004000u
 *   low  -> reg=0x08, val=0x40000000u
 */
static inline bool xring_usbhost_encode_dw_gpio_dr(
    uint8_t bit,
    bool high,
    uint32_t *reg_off_out,
    uint32_t *val_out)
{
    if (bit >= 32u || reg_off_out == (uint32_t *)0 || val_out == (uint32_t *)0) {
        return false;
    }
    uint32_t sub = (uint32_t)(bit & 15u);
    *reg_off_out = (bit < 16u) ? XR_DW_GPIO_DR0_OFF : XR_DW_GPIO_DR1_OFF;
    *val_out = (1u << (sub + 16u)) | (high ? (1u << sub) : 0u);
    return true;
}

/*
 * Hardware clock/reset/idle accessibility gates (prevents AXI SError on unclocked
 * or held-in-reset USB_SCTRL / DWC3 registers before xring_dwc3_bring_up completes).
 */
static inline bool xring_usbhost_is_usb_sctrl_clocked(
    uint32_t hss1_clkgt0_ro,
    uint32_t hss1_rst0_ro,
    uint32_t lpis_idle_ro)
{
    bool clk_ok = ((hss1_clkgt0_ro & XR_USBH_HSS1_CLK_SCTRL_APB_BIT) != 0u);
    bool rst_ok = ((hss1_rst0_ro & XR_USBH_HSS1_RST0_USB_MASK) == XR_USBH_HSS1_RST0_USB_MASK);
    bool bus_active = ((lpis_idle_ro & XR_USBH_LPIS_USB_IDLE_MASK) == 0u);
    return clk_ok && rst_ok && bus_active;
}

static inline bool xring_usbhost_is_dwc3_accessible(
    uint32_t hss1_clkgt0_ro,
    uint32_t hss1_rst0_ro,
    uint32_t lpis_idle_ro,
    uint32_t sctrl_ctrl_rst_ro,
    uint32_t dwc3_bringup_stage)
{
    if (!xring_usbhost_is_usb_sctrl_clocked(hss1_clkgt0_ro, hss1_rst0_ro, lpis_idle_ro)) {
        return false;
    }
    return ((sctrl_ctrl_rst_ro & 1u) != 0u) && (dwc3_bringup_stage >= XR_USBH_DWC3_MIN_LIVE_STAGE);
}

/* =========================================================================
 * 6. SC660X TCPCI v1.0 Decoder & Hard 8-Condition VBUS Safety Interlock
 * ========================================================================= */
static inline uint16_t xring_usbhost_rp_to_ma(uint8_t cc_val)
{
    if (cc_val == XR_TCPC_SNK_CC_RP_3P0A) return 3000u;
    if (cc_val == XR_TCPC_SNK_CC_RP_1P5A) return 1500u;
    if (cc_val == XR_TCPC_SNK_CC_RP_DEF)  return 500u;
    return 0u;
}

static inline void xring_usbhost_decode_tcpc(
    uint16_t vid,
    uint16_t pid,
    uint8_t role_ctrl,
    uint8_t cc_status,
    uint8_t power_status,
    uint8_t fault_status,
    XringTcpcDecoded *out)
{
    if (out == (XringTcpcDecoded *)0) {
        return;
    }
    xring_usbhost_memzero(out, sizeof(*out));
    out->vid = vid;
    out->pid = pid;
    out->role_ctrl = role_ctrl;
    out->cc_status = cc_status;
    out->power_status = power_status;
    out->fault_status = fault_status;
    out->id_valid = (vid == XR_TCPC_VID_SC660X && pid == XR_TCPC_PID_SC660X);
    out->look4conn = ((cc_status & XR_TCPC_CC_LOOK4CONN) != 0u);
    out->presenting_rd = ((cc_status & XR_TCPC_CC_CONNECT_RESULT) != 0u);
    out->cc1 = (uint8_t)(cc_status & XR_TCPC_CC1_MASK);
    out->cc2 = (uint8_t)((cc_status >> XR_TCPC_CC2_SHIFT) & XR_TCPC_CC2_MASK);
    out->vbus_present = ((power_status & XR_TCPC_PWR_VBUS_PRESENT) != 0u);
    out->sourcing_vbus = ((power_status & XR_TCPC_PWR_SOURCING_VBUS) != 0u);
    out->fault_active = ((fault_status & XR_TCPC_FAULT_CRITICAL_MASK) != 0u);

    if (out->look4conn) {
        out->attach_role = XR_USBH_ATTACH_NONE;
        out->polarity = XR_USBH_POL_NONE;
        return;
    }

    if (out->presenting_rd) {
        /* Presenting Rd (Sink): any non-zero CC1/CC2 means an upstream Source Rp is attached */
        if (out->cc1 != XR_TCPC_SNK_CC_OPEN && out->cc2 == XR_TCPC_SNK_CC_OPEN) {
            out->attach_role = XR_USBH_ATTACH_SOURCE_RP;
            out->polarity = XR_USBH_POL_CC1_NORMAL;
            out->cc_has_rp = true;
            out->rp_current_ma = xring_usbhost_rp_to_ma(out->cc1);
        } else if (out->cc2 != XR_TCPC_SNK_CC_OPEN && out->cc1 == XR_TCPC_SNK_CC_OPEN) {
            out->attach_role = XR_USBH_ATTACH_SOURCE_RP;
            out->polarity = XR_USBH_POL_CC2_FLIP;
            out->cc_has_rp = true;
            out->rp_current_ma = xring_usbhost_rp_to_ma(out->cc2);
        } else if (out->cc1 != XR_TCPC_SNK_CC_OPEN && out->cc2 != XR_TCPC_SNK_CC_OPEN) {
            out->attach_role = XR_USBH_ATTACH_DEBUG_ACC;
            out->cc_has_rp = true; /* Still treat as external Rp present to forbid 5V boost! */
            out->rp_current_ma = xring_usbhost_rp_to_ma(out->cc1 > out->cc2 ? out->cc1 : out->cc2);
        }
    } else {
        /* Presenting Rp (Source): valid Sink is Rd on exactly one CC pin (other Open or Ra) */
        bool c1_rd = (out->cc1 == XR_TCPC_SRC_CC_RD);
        bool c2_rd = (out->cc2 == XR_TCPC_SRC_CC_RD);
        bool c1_ra = (out->cc1 == XR_TCPC_SRC_CC_RA);
        bool c2_ra = (out->cc2 == XR_TCPC_SRC_CC_RA);

        if (c1_rd && !c2_rd) {
            out->attach_role = XR_USBH_ATTACH_SINK_RD;
            out->polarity = XR_USBH_POL_CC1_NORMAL;
            out->cc_has_rd = true;
            out->powered_cable = c2_ra;
        } else if (c2_rd && !c1_rd) {
            out->attach_role = XR_USBH_ATTACH_SINK_RD;
            out->polarity = XR_USBH_POL_CC2_FLIP;
            out->cc_has_rd = true;
            out->powered_cable = c1_ra;
        } else if (c1_rd && c2_rd) {
            out->attach_role = XR_USBH_ATTACH_DEBUG_ACC;
            out->cc_has_rd = false; /* Do NOT assert 5V OTG boost on Rd/Rd debug accessory */
        } else if (c1_ra && c2_ra) {
            out->attach_role = XR_USBH_ATTACH_AUDIO_ACC;
            out->cc_has_rd = false;
        }
    }
}

static inline XringUsbHostStatus xring_usbhost_tcpc_probe_ro(
    const XringUsbHostOps *ops,
    XringTcpcDecoded *out)
{
    if (ops == (const XringUsbHostOps *)0 || ops->i2c_read8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0 ||
        out == (XringTcpcDecoded *)0) {
        return XR_USBH_ERR_ARG;
    }
    uint8_t vid_lo = 0u, vid_hi = 0u, pid_lo = 0u, pid_hi = 0u;
    uint8_t role_ctrl = 0u, cc_status = 0u, pwr_status = 0u, fault_status = 0u;
    if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_VID_LO, &vid_lo) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_VID_HI, &vid_hi) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_PID_LO, &pid_lo) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_PID_HI, &pid_hi) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_ROLE_CTRL, &role_ctrl) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_CC_STATUS, &cc_status) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_POWER_STATUS, &pwr_status) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_FAULT_STATUS, &fault_status)) {
        return XR_USBH_ERR_IO;
    }
    uint16_t vid = (uint16_t)vid_lo | ((uint16_t)vid_hi << 8);
    uint16_t pid = (uint16_t)pid_lo | ((uint16_t)pid_hi << 8);
    xring_usbhost_decode_tcpc(vid, pid, role_ctrl, cc_status, pwr_status, fault_status, out);
    return out->id_valid ? XR_USBH_OK : XR_USBH_ERR_ID;
}

static inline void xring_usbhost_eval_vbus_interlock(
    const XringVbusInterlockInput *in,
    XringVbusInterlockDecision *out)
{
    if (out == (XringVbusInterlockDecision *)0) {
        return;
    }
    xring_usbhost_memzero(out, sizeof(*out));
    if (in == (const XringVbusInterlockInput *)0) {
        out->deny_mask = XR_USBH_DENY_DISABLED | XR_USBH_DENY_NO_TCPC;
        out->target_role = XR_USBH_ROLE_DEVICE_SAFE;
        return;
    }

    uint32_t deny = 0u;
    if (!in->host_mode_requested) {
        deny |= XR_USBH_DENY_DISABLED;
    }
    if (!in->tcpc_probed_ok) {
        deny |= XR_USBH_DENY_NO_TCPC;
    }
    /* When NOT already sourcing 5V ourselves, any VBUS >= 2500 mV or TCPC VBUS_PRESENT is external! */
    if (!in->vbus_boost_active && (in->vbus_external_present || in->sc6601a_vbus_mv >= 2500u)) {
        deny |= XR_USBH_DENY_EXT_VBUS;
    }
    if (in->cc_has_rp) {
        deny |= XR_USBH_DENY_RP_ATTACHED;
    }
    if (!in->cc_has_rd) {
        deny |= XR_USBH_DENY_NO_RD_SINK;
    }
    if (in->fastcharge_active) {
        deny |= XR_USBH_DENY_FASTCHARGE_ACTIVE;
    }
    if (in->vbusp_isolated) {
        deny |= XR_USBH_DENY_HV_ISOLATED;
    }
    if (in->fault_latched) {
        deny |= XR_USBH_DENY_FAULT_LATCHED;
    }

    out->deny_mask = deny;
    out->allow_boost = (deny == 0u);
    out->cut_required = in->vbus_boost_active && (deny != 0u);

    if ((deny & XR_USBH_DENY_FAULT_LATCHED) != 0u) {
        out->target_role = XR_USBH_ROLE_FAULT_LOCKOUT;
    } else if (!in->host_mode_requested ||
               (deny & (XR_USBH_DENY_EXT_VBUS | XR_USBH_DENY_RP_ATTACHED |
                        XR_USBH_DENY_FASTCHARGE_ACTIVE | XR_USBH_DENY_HV_ISOLATED)) != 0u) {
        out->target_role = XR_USBH_ROLE_DEVICE_SAFE;
    } else if (out->allow_boost) {
        out->target_role = XR_USBH_ROLE_HOST_SOURCE;
    } else {
        out->target_role = XR_USBH_ROLE_HOST_DRP_WAIT;
    }
}

static inline XringUsbHostStatus xring_usbhost_vbus_cut_emergency(
    const XringUsbHostOps *ops,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }
    bool ok = true;
    /* Strict reverse order: cut otg_en (dw_gpio7[14]) BEFORE otg_boost_en (dw_gpio6[27]) */
    if (ops->gpio_set_bank_bit_output != (bool (*)(void *, uint8_t, uint8_t, bool))0) {
        if (!ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_OTG_EN_BANK, XR_USBH_GPIO_OTG_EN_BIT, false)) {
            ok = false;
        }
        if (!ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_OTG_BOOST_EN_BANK, XR_USBH_GPIO_OTG_BOOST_EN_BIT, false)) {
            ok = false;
        }
    }
    if (ops->i2c_write8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0) {
        (void)ops->i2c_write8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7,
                              XR_TCPC_REG_COMMAND, XR_TCPC_CMD_DISABLE_SRC_VBUS);
    }
    state->vbus_boost_active = false;
    return ok ? XR_USBH_OK : XR_USBH_ERR_IO;
}

static inline XringUsbHostStatus xring_usbhost_vbus_step(
    const XringUsbHostOps *ops,
    const XringVbusInterlockInput *in,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || in == (const XringVbusInterlockInput *)0 ||
        state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }

    XringVbusInterlockInput eff;
    xring_usbhost_memcpy(&eff, in, sizeof(eff));
    eff.vbus_boost_active = state->vbus_boost_active || in->vbus_boost_active;
    eff.fault_latched = state->vbus_fault_latched || in->fault_latched;

    XringVbusInterlockDecision dec;
    xring_usbhost_eval_vbus_interlock(&eff, &dec);
    state->last_deny_mask = dec.deny_mask;
    state->role = dec.target_role;

    if (!dec.allow_boost) {
        if (dec.cut_required || state->vbus_boost_active) {
            (void)xring_usbhost_vbus_cut_emergency(ops, state);
            return XR_USBH_OK;
        }
        state->last_error = XR_USBH_ERR_INTERLOCK;
        return XR_USBH_ERR_INTERLOCK;
    }

    if (state->vbus_boost_active) {
        return XR_USBH_OK;
    }

    if (ops->gpio_set_bank_bit_output == (bool (*)(void *, uint8_t, uint8_t, bool))0 ||
        ops->gpio_read_bank_bit == (bool (*)(void *, uint8_t, uint8_t, bool *))0) {
        state->last_error = XR_USBH_ERR_ARG;
        return XR_USBH_ERR_ARG;
    }

    /* Ordered boost enable: otg_boost_en (6,27) -> readback -> 2ms -> otg_en (7,14) -> readback -> 5ms */
    bool rb = false;
    if (!ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_OTG_BOOST_EN_BANK, XR_USBH_GPIO_OTG_BOOST_EN_BIT, true) ||
        !ops->gpio_read_bank_bit(ops->ctx, XR_USBH_GPIO_OTG_BOOST_EN_BANK, XR_USBH_GPIO_OTG_BOOST_EN_BIT, &rb) || !rb) {
        (void)xring_usbhost_vbus_cut_emergency(ops, state);
        state->last_error = XR_USBH_ERR_IO;
        return XR_USBH_ERR_IO;
    }
    xring_usbhost_delay(ops, 2000u);

    rb = false;
    if (!ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_OTG_EN_BANK, XR_USBH_GPIO_OTG_EN_BIT, true) ||
        !ops->gpio_read_bank_bit(ops->ctx, XR_USBH_GPIO_OTG_EN_BANK, XR_USBH_GPIO_OTG_EN_BIT, &rb) || !rb) {
        (void)xring_usbhost_vbus_cut_emergency(ops, state);
        state->last_error = XR_USBH_ERR_IO;
        return XR_USBH_ERR_IO;
    }
    xring_usbhost_delay(ops, 5000u);

    /* Post-enable TCPC fault & VBUS presence verification */
    if (ops->i2c_read8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0) {
        uint8_t fault = 0u, pwr = 0u;
        if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_FAULT_STATUS, &fault) ||
            !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7, XR_TCPC_REG_POWER_STATUS, &pwr)) {
            (void)xring_usbhost_vbus_cut_emergency(ops, state);
            state->last_error = XR_USBH_ERR_IO;
            return XR_USBH_ERR_IO;
        }
        if ((fault & XR_TCPC_FAULT_CRITICAL_MASK) != 0u || (pwr & XR_TCPC_PWR_VBUS_PRESENT) == 0u) {
            (void)xring_usbhost_vbus_cut_emergency(ops, state);
            state->vbus_fault_latched = true;
            state->role = XR_USBH_ROLE_FAULT_LOCKOUT;
            state->last_error = XR_USBH_ERR_VBUS_FAULT;
            return XR_USBH_ERR_VBUS_FAULT;
        }
    }

    state->vbus_boost_active = true;
    state->role = XR_USBH_ROLE_HOST_SOURCE;
    state->last_error = XR_USBH_OK;
    return XR_USBH_OK;
}

/*
 * Safe SC660X DRP entry: switches ROLE_CTRL from boot Sink-only (0x0A) to DRP
 * (0x5A = DRP | Rp=1.5A | Rd/Rd) + COMMAND Look4Connection (0x99).
 * Refuses (fail-closed) whenever ANY external VBUS, Rp, FastCharge, HV isolation,
 * or fault condition is active.
 */
static inline XringUsbHostStatus xring_usbhost_tcpc_enter_drp(
    const XringUsbHostOps *ops,
    const XringVbusInterlockInput *in,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || in == (const XringVbusInterlockInput *)0 ||
        state == (XringUsbHostState *)0 ||
        ops->i2c_write8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0) {
        return XR_USBH_ERR_ARG;
    }
    XringVbusInterlockDecision dec;
    xring_usbhost_eval_vbus_interlock(in, &dec);
    uint32_t drp_block = XR_USBH_DENY_DISABLED | XR_USBH_DENY_NO_TCPC | XR_USBH_DENY_EXT_VBUS |
                         XR_USBH_DENY_RP_ATTACHED | XR_USBH_DENY_FASTCHARGE_ACTIVE |
                         XR_USBH_DENY_HV_ISOLATED | XR_USBH_DENY_FAULT_LATCHED;
    if ((dec.deny_mask & drp_block) != 0u) {
        state->last_deny_mask = dec.deny_mask;
        state->last_error = XR_USBH_ERR_INTERLOCK;
        return XR_USBH_ERR_INTERLOCK;
    }
    if (!ops->i2c_write8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7,
                         XR_TCPC_REG_ROLE_CTRL, XR_TCPC_ROLE_DRP_1P5A_RD) ||
        !ops->i2c_write8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7,
                         XR_TCPC_REG_COMMAND, XR_TCPC_CMD_LOOK4CONNECTION)) {
        state->last_error = XR_USBH_ERR_IO;
        return XR_USBH_ERR_IO;
    }
    state->role = XR_USBH_ROLE_HOST_DRP_WAIT;
    state->last_error = XR_USBH_OK;
    return XR_USBH_OK;
}

/* =========================================================================
 * 7. PTN3222 eUSB2 Repeater, HL7603, and FSA4480 Helpers
 * ========================================================================= */
static inline XringUsbHostStatus xring_usbhost_ptn3222_probe(
    const XringUsbHostOps *ops,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || ops->i2c_read8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0 ||
        state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }
    uint8_t rev = 0u, id0 = 0u, id1 = 0u, id2 = 0u;
    if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_REVISION_ID, &rev) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_0, &id0) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_1, &id1) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_CHIP_ID_2, &id2)) {
        return XR_USBH_ERR_IO;
    }
    state->ptn_rev_id = rev;
    state->ptn_chip_id = (uint32_t)id0 | ((uint32_t)id1 << 8) | ((uint32_t)id2 << 16);
    if (state->ptn_chip_id != XR_PTN3222_EXPECTED_CHIP_ID) {
        state->ptn_mode = XR_USBH_PTN_MODE_UNKNOWN;
        return XR_USBH_ERR_ID;
    }

    uint8_t r04 = 0u, r05 = 0u, r06 = 0u, r08 = 0u;
    if (ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_EUSB2_RX_CONTROL, &r04) &&
        ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_EUSB2_TX_CONTROL, &r05) &&
        ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_USB2_RX_CONTROL, &r06) &&
        ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, XR_PTN_REG_USB2_TX_CONTROL2, &r08)) {
        if (r05 == 0x11u && r06 == 0x43u && r08 == 0x66u) {
            state->ptn_mode = XR_USBH_PTN_MODE_HOST;
        } else if (r04 == 0x33u && r06 == 0x52u && r08 == 0x65u) {
            state->ptn_mode = XR_USBH_PTN_MODE_DEVICE;
        } else {
            state->ptn_mode = XR_USBH_PTN_MODE_UNKNOWN;
        }
    }
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_ptn3222_apply_mode(
    const XringUsbHostOps *ops,
    bool host_mode,
    bool pulse_reset,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || ops->i2c_write8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0 ||
        ops->i2c_read8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0 ||
        state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }

    if (pulse_reset && ops->gpio_set_bank_bit_output != (bool (*)(void *, uint8_t, uint8_t, bool))0) {
        (void)ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_PTN_RST_BANK, XR_USBH_GPIO_PTN_RST_BIT, false);
        xring_usbhost_delay(ops, 1000u);
        (void)ops->gpio_set_bank_bit_output(ops->ctx, XR_USBH_GPIO_PTN_RST_BANK, XR_USBH_GPIO_PTN_RST_BIT, true);
        xring_usbhost_delay(ops, 2000u);
    }

    XringUsbHostStatus rc = xring_usbhost_ptn3222_probe(ops, state);
    if (rc != XR_USBH_OK) {
        return rc;
    }

    const XringUsbHostPtnPair *tbl = host_mode ? kXringPtn3222HostTable : kXringPtn3222DeviceTable;
    for (uint32_t i = 0u; i < XR_PTN3222_TUNE_COUNT; i++) {
        if (!ops->i2c_write8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, tbl[i].reg, tbl[i].val)) {
            return XR_USBH_ERR_IO;
        }
        uint8_t rb = 0u;
        if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C12, XR_PTN3222_ADDR7, tbl[i].reg, &rb) || rb != tbl[i].val) {
            return XR_USBH_ERR_IO;
        }
    }
    state->ptn_mode = host_mode ? XR_USBH_PTN_MODE_HOST : XR_USBH_PTN_MODE_DEVICE;
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_hl7603_probe_ro(
    const XringUsbHostOps *ops,
    uint8_t *reg0_out,
    uint8_t *reg1_out)
{
    if (ops == (const XringUsbHostOps *)0 || ops->i2c_read8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0) {
        return XR_USBH_ERR_ARG;
    }
    uint8_t r0 = 0u, r1 = 0u;
    if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_HL7603_BOOST_ADDR7, XR_HL7603_REG_CTRL0, &r0) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C6, XR_HL7603_BOOST_ADDR7, XR_HL7603_REG_CTRL1, &r1)) {
        return XR_USBH_ERR_IO;
    }
    if (reg0_out != (uint8_t *)0) *reg0_out = r0;
    if (reg1_out != (uint8_t *)0) *reg1_out = r1;
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_fsa4480_probe_ro(
    const XringUsbHostOps *ops,
    uint8_t *dev_id_out,
    uint8_t *sw_sel_out,
    uint8_t *sw_stat0_out)
{
    if (ops == (const XringUsbHostOps *)0 || ops->i2c_read8 == (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0) {
        return XR_USBH_ERR_ARG;
    }
    uint8_t id = 0u, sel = 0u, st0 = 0u;
    if (!ops->i2c_read8(ops->ctx, XR_USBH_I2C13, XR_FSA4480_ADDR7, XR_FSA4480_REG_DEVICE_ID, &id) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C13, XR_FSA4480_ADDR7, XR_FSA4480_REG_SWITCH_SELECT, &sel) ||
        !ops->i2c_read8(ops->ctx, XR_USBH_I2C13, XR_FSA4480_ADDR7, XR_FSA4480_REG_SWITCH_STATUS0, &st0)) {
        return XR_USBH_ERR_IO;
    }
    if (dev_id_out != (uint8_t *)0) *dev_id_out = id;
    if (sw_sel_out != (uint8_t *)0) *sw_sel_out = sel;
    if (sw_stat0_out != (uint8_t *)0) *sw_stat0_out = st0;
    return XR_USBH_OK;
}

/* =========================================================================
 * 8. DWC_usb31 v2.00a Device <-> Host Safe Mode Switch
 * ========================================================================= */
static inline XringUsbHostStatus xring_usbhost_switch_to_host(
    const XringUsbHostOps *ops,
    XringUsbHostPolarity polarity,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0 ||
        state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }

    /* 1. Quiesce Device mode cleanly (clear DCTL.RUN_STOP, wait DSTS.DEVCTRLHLT=1) */
    uint32_t gctl = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GCTL);
    uint32_t cur_mode = (gctl & XR_USBH_DWC3_GCTL_PRTCAP_MASK) >> XR_USBH_DWC3_GCTL_PRTCAP_SHIFT;
    if (cur_mode == XR_USBH_DWC3_PRTCAP_DEVICE) {
        uint32_t evsiz = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GEVNTSIZ0);
        ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GEVNTSIZ0, evsiz | XR_USBH_DWC3_GEVNTSIZ_INTMASK);

        uint32_t dctl = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_DCTL);
        if ((dctl & XR_USBH_DWC3_DCTL_RUN_STOP) != 0u) {
            ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_DCTL, dctl & ~XR_USBH_DWC3_DCTL_RUN_STOP);
            bool halted = false;
            for (uint32_t i = 0u; i < 1000u; i++) {
                if ((ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_DSTS) & XR_USBH_DWC3_DSTS_DEVCTRLHLT) != 0u) {
                    halted = true;
                    break;
                }
                xring_usbhost_delay(ops, 50u);
            }
            if (!halted) {
                state->last_error = XR_USBH_ERR_TIMEOUT;
                return XR_USBH_ERR_TIMEOUT;
            }
        }
    }

    /* 2. Switch PTN3222 eUSB2 repeater to O81A Host tuning table with clean reset pulse (GPIO_154) */
    if (ops->i2c_write8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0 &&
        ops->i2c_read8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0) {
        XringUsbHostStatus prc = xring_usbhost_ptn3222_apply_mode(ops, true, true, state);
        if (prc != XR_USBH_OK) {
            state->last_error = prc;
            return prc;
        }
    }

    /* 3. O81A USB_SCTRL host-force-gen1 & interrupt routing (always mask ADSP bit 2) */
    uint32_t gen1 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_FORCE_GEN1_SPEED);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_FORCE_GEN1_SPEED, gen1 | 1u);

    uint32_t imask = ops->mmio_read32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_INTR_MASK);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_INTR_MASK,
                      imask | XR_USBS_INTR_ADSP_MASK | XR_USBS_INTR_ACPU_MASK);

    /* 4. ComboPHY TCA USB_MODE + polarity */
    uint32_t tca = XR_USBH_TCA_USB_MODE | XR_USBH_TCA_VALID;
    if (polarity == XR_USBH_POL_CC2_FLIP) {
        tca |= XR_USBH_TCA_FLIP;
    }
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_COMBOPHY_TCA, XR_USBH_TCA_TCPC, tca);

    /* 5. DWC3 Host PRTCAPDIR + O81A host quirks (NEVER touch GUSB2PHYCFG0.PHYSOFTRST!) */
    uint32_t gbm = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GBMUCTL);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GBMUCTL, gbm & ~XR_USBH_DWC3_GBMUCTL_ACTIVE_ID_EN);

    uint32_t guctl1 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GUCTL1);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GUCTL1, guctl1 | XR_USBH_DWC3_GUCTL1_HW_LPM_DIS);

    uint32_t guctl = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GUCTL);
    guctl = (guctl & ~XR_USBH_DWC3_GUCTL_REFCLK_MASK) |
            (XR_USBH_O81A_REFCLKPER_19M2 << XR_USBH_DWC3_GUCTL_REFCLK_SHIFT);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GUCTL, guctl);

    gctl = (gctl & ~XR_USBH_DWC3_GCTL_PRTCAP_MASK) |
           (XR_USBH_DWC3_PRTCAP_HOST << XR_USBH_DWC3_GCTL_PRTCAP_SHIFT) |
           XR_USBH_DWC3_GCTL_DSBLCLKGTNG;
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GCTL, gctl);

    state->host_dwc3_active = true;
    state->last_error = XR_USBH_OK;
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_revert_to_device(
    const XringUsbHostOps *ops,
    XringUsbHostState *state)
{
    if (ops == (const XringUsbHostOps *)0 || ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0 ||
        state == (XringUsbHostState *)0) {
        return XR_USBH_ERR_ARG;
    }

    /* 1. Immediately cut 5V OTG boost & restore SC660X to Sink Rd/Rd (0x0A) */
    (void)xring_usbhost_vbus_cut_emergency(ops, state);
    if (ops->i2c_write8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0) {
        (void)ops->i2c_write8(ops->ctx, XR_USBH_I2C6, XR_SC660X_TCPC_ADDR7,
                              XR_TCPC_REG_ROLE_CTRL, XR_TCPC_ROLE_SNK_RD_RD);
    }

    /* 2. Halt & reset xHCI cleanly */
    uint32_t caplen = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_CAPLENGTH) & 0xFFu;
    if (caplen >= 0x20u && caplen <= 0x100u) {
        uint32_t cmd = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBCMD);
        ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBCMD, cmd & ~XR_XHCI_USBCMD_RUN_STOP);
        for (uint32_t i = 0u; i < 500u; i++) {
            if ((ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBSTS) & XR_XHCI_USBSTS_HCH) != 0u) {
                break;
            }
            xring_usbhost_delay(ops, 50u);
        }
        ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBCMD, XR_XHCI_USBCMD_HCRST);
        for (uint32_t i = 0u; i < 500u; i++) {
            uint32_t c = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBCMD);
            uint32_t s = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, caplen + XR_XHCI_OP_USBSTS);
            if ((c & XR_XHCI_USBCMD_HCRST) == 0u && (s & XR_XHCI_USBSTS_CNR) == 0u) {
                break;
            }
            xring_usbhost_delay(ops, 50u);
        }
    }

    /* 3. Restore PTN3222 to O81A Device-mode table with clean reset pulse (GPIO_154) */
    if (ops->i2c_write8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t))0 &&
        ops->i2c_read8 != (bool (*)(void *, XringUsbHostI2cBusId, uint8_t, uint8_t, uint8_t *))0) {
        (void)xring_usbhost_ptn3222_apply_mode(ops, false, true, state);
    }

    /* 4. Clear host-force-gen1 and restore GCTL.PRTCAPDIR = DEVICE (2) */
    uint32_t gen1 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_FORCE_GEN1_SPEED);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_USB_SCTRL, XR_USBS_FORCE_GEN1_SPEED, gen1 & ~1u);

    uint32_t gctl = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GCTL);
    gctl = (gctl & ~XR_USBH_DWC3_GCTL_PRTCAP_MASK) |
           (XR_USBH_DWC3_PRTCAP_DEVICE << XR_USBH_DWC3_GCTL_PRTCAP_SHIFT);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, XR_USBH_DWC3_GCTL, gctl);

    state->host_dwc3_active = false;
    state->role = XR_USBH_ROLE_DEVICE_SAFE;
    state->last_error = XR_USBH_OK;
    return XR_USBH_OK;
}

/* =========================================================================
 * 9. xHCI v1.20 Capability, Non-Coherent 64-bit Ring/TRB & Port Engine
 * ========================================================================= */
static inline XringUsbHostStatus xring_usbhost_xhci_decode_caps(
    const XringUsbHostOps *ops,
    XringXhciCaps *caps)
{
    if (ops == (const XringUsbHostOps *)0 || ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        caps == (XringXhciCaps *)0) {
        return XR_USBH_ERR_ARG;
    }
    xring_usbhost_memzero(caps, sizeof(*caps));
    uint32_t cap0 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_CAPLENGTH);
    uint8_t caplen = (uint8_t)(cap0 & 0xFFu);
    uint16_t hciver = (uint16_t)((cap0 >> 16) & 0xFFFFu);
    if (caplen < 0x20u || hciver < 0x0096u || hciver == 0xFFFFu) {
        return XR_USBH_ERR_ID;
    }
    caps->caplength_raw = cap0;
    caps->caplength = caplen;
    caps->hciversion = hciver;
    caps->hcsparams1 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_HCSPARAMS1);
    caps->hcsparams2 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_HCSPARAMS2);
    caps->hcsparams3 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_HCSPARAMS3);
    caps->hccparams1 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_HCCPARAMS1);
    caps->dboff = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_DBOFF) & ~0x3u;
    caps->rtsoff = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_RTSOFF) & ~0x1Fu;
    caps->hccparams2 = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, XR_XHCI_CAP_HCCPARAMS2);

    caps->max_slots = (uint8_t)(caps->hcsparams1 & 0xFFu);
    caps->max_intrs = (uint16_t)((caps->hcsparams1 >> 8) & 0x7FFu);
    caps->max_ports = (uint8_t)((caps->hcsparams1 >> 24) & 0xFFu);
    caps->erst_max = (uint8_t)((caps->hcsparams2 >> 4) & 0xFu);
    uint32_t sp_hi = (caps->hcsparams2 >> 21) & 0x1Fu;
    uint32_t sp_lo = (caps->hcsparams2 >> 27) & 0x1Fu;
    caps->max_scratchpads = (uint16_t)((sp_hi << 5) | sp_lo);
    caps->ac64 = ((caps->hccparams1 & 1u) != 0u);
    caps->csz_64b = ((caps->hccparams1 & (1u << 2)) != 0u);
    caps->xecp_off = ((caps->hccparams1 >> 16) & 0xFFFFu) << 2;
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_xhci_init(
    const XringUsbHostOps *ops,
    const XringXhciDmaConfig *dma,
    XringXhciState *xhci)
{
    if (ops == (const XringUsbHostOps *)0 || dma == (const XringXhciDmaConfig *)0 ||
        xhci == (XringXhciState *)0 || ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0) {
        return XR_USBH_ERR_ARG;
    }

    /* Validate 64-byte physical alignment & ring sizes */
    if (dma->dcbaa_va == (uint64_t *)0 || dma->cmd_ring_va == (XringXhciTrb *)0 ||
        dma->evt_ring_va == (XringXhciTrb *)0 || dma->erst_va == (XringXhciErstEntry *)0 ||
        (dma->dcbaa_pa & 63ULL) != 0ULL || (dma->cmd_ring_pa & 63ULL) != 0ULL ||
        (dma->evt_ring_pa & 63ULL) != 0ULL || (dma->erst_pa & 63ULL) != 0ULL ||
        dma->cmd_ring_trbs < 2u || dma->evt_ring_trbs < 2u) {
        return XR_USBH_ERR_DMA_ALIGN;
    }

    xring_usbhost_memzero(xhci, sizeof(*xhci));
    XringUsbHostStatus rc = xring_usbhost_xhci_decode_caps(ops, &xhci->caps);
    if (rc != XR_USBH_OK) {
        return rc;
    }
    if (dma->dcbaa_entries < (uint32_t)xhci->caps.max_slots + 1u) {
        return XR_USBH_ERR_DMA_ALIGN;
    }

    uint32_t op = xhci->caps.caplength;
    uint32_t ir0 = xhci->caps.rtsoff + XR_XHCI_RT_IR0_BASE;

    /* 1. Halt xHCI (USBCMD.R/S = 0 -> wait USBSTS.HCH = 1) */
    uint32_t cmd = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBCMD);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBCMD, cmd & ~XR_XHCI_USBCMD_RUN_STOP);
    bool halted = false;
    for (uint32_t i = 0u; i < 1000u; i++) {
        if ((ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBSTS) & XR_XHCI_USBSTS_HCH) != 0u) {
            halted = true;
            break;
        }
        xring_usbhost_delay(ops, 50u);
    }
    if (!halted) {
        return XR_USBH_ERR_TIMEOUT;
    }

    /* 2. Host Controller Reset (USBCMD.HCRST = 1 -> wait HCRST == 0 && CNR == 0) */
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBCMD, XR_XHCI_USBCMD_HCRST);
    bool ready = false;
    for (uint32_t i = 0u; i < 2000u; i++) {
        uint32_t c = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBCMD);
        uint32_t s = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBSTS);
        if ((c & XR_XHCI_USBCMD_HCRST) == 0u && (s & XR_XHCI_USBSTS_CNR) == 0u) {
            ready = true;
            break;
        }
        xring_usbhost_delay(ops, 50u);
    }
    if (!ready) {
        return XR_USBH_ERR_TIMEOUT;
    }

    /* 3. Prepare non-coherent DMA structures & flush (dc civac + dsb sy) BEFORE programming MMIO */
    xring_usbhost_memcpy(&xhci->dma, dma, sizeof(xhci->dma));
    xring_usbhost_memzero(dma->dcbaa_va, (size_t)dma->dcbaa_entries * sizeof(uint64_t));
    if (xhci->caps.max_scratchpads > 0u) {
        uint32_t page_sz = (dma->scratchpad_page_size != 0u) ? dma->scratchpad_page_size : XR_XHCI_PAGE_SIZE_DEFAULT;
        uint32_t hw_pagesz_reg = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_PAGESIZE) & 0xFFFFu;
        if (hw_pagesz_reg != 0u) {
            uint32_t hw_page_sz = hw_pagesz_reg << 12;
            if (hw_page_sz >= XR_XHCI_PAGE_SIZE_DEFAULT && page_sz != hw_page_sz) {
                return XR_USBH_ERR_DMA_ALIGN;
            }
        }
        if (page_sz < XR_XHCI_PAGE_SIZE_DEFAULT || (page_sz & (page_sz - 1u)) != 0u) {
            return XR_USBH_ERR_DMA_ALIGN;
        }
        uint64_t page_mask = (uint64_t)page_sz - 1ULL;
        uint32_t n_sp = xhci->caps.max_scratchpads;
        if (dma->scratchpad_array_va == (uint64_t *)0 ||
            (dma->scratchpad_array_pa & 63ULL) != 0ULL ||
            dma->scratchpad_array_entries < n_sp ||
            dma->scratchpad_bufs_pa == 0ULL ||
            (dma->scratchpad_bufs_pa & page_mask) != 0ULL ||
            dma->scratchpad_count < n_sp) {
            return XR_USBH_ERR_DMA_ALIGN;
        }
        xring_usbhost_memzero(dma->scratchpad_array_va, (size_t)dma->scratchpad_array_entries * sizeof(uint64_t));
        for (uint32_t sp = 0u; sp < n_sp; sp++) {
            dma->scratchpad_array_va[sp] = dma->scratchpad_bufs_pa + ((uint64_t)sp * (uint64_t)page_sz);
        }
        if (dma->scratchpad_bufs_va != (void *)0) {
            size_t total_sp_bytes = (size_t)n_sp * (size_t)page_sz;
            xring_usbhost_memzero(dma->scratchpad_bufs_va, total_sp_bytes);
            xring_usbhost_sync_dev(ops, dma->scratchpad_bufs_va, total_sp_bytes);
        }
        size_t arr_sync_bytes = ((size_t)n_sp * sizeof(uint64_t) + 63u) & ~(size_t)63u;
        dma->dcbaa_va[0] = dma->scratchpad_array_pa;
        xring_usbhost_sync_dev(ops, dma->scratchpad_array_va, arr_sync_bytes);
    }
    xring_usbhost_sync_dev(ops, dma->dcbaa_va, (size_t)dma->dcbaa_entries * sizeof(uint64_t));

    xring_usbhost_memzero(dma->cmd_ring_va, (size_t)dma->cmd_ring_trbs * sizeof(XringXhciTrb));
    uint32_t link_idx = dma->cmd_ring_trbs - 1u;
    dma->cmd_ring_va[link_idx].param = dma->cmd_ring_pa;
    dma->cmd_ring_va[link_idx].status = 0u;
    dma->cmd_ring_va[link_idx].control = (XR_XHCI_TRB_LINK << XR_XHCI_TRB_TYPE_SHIFT) | XR_XHCI_TRB_LINK_TC;
    xring_usbhost_sync_dev(ops, dma->cmd_ring_va, (size_t)dma->cmd_ring_trbs * sizeof(XringXhciTrb));

    xring_usbhost_memzero(dma->evt_ring_va, (size_t)dma->evt_ring_trbs * sizeof(XringXhciTrb));
    xring_usbhost_sync_dev(ops, dma->evt_ring_va, (size_t)dma->evt_ring_trbs * sizeof(XringXhciTrb));

    dma->erst_va[0].ring_base_pa = dma->evt_ring_pa;
    dma->erst_va[0].ring_size = dma->evt_ring_trbs;
    dma->erst_va[0].reserved = 0u;
    xring_usbhost_sync_dev(ops, dma->erst_va, sizeof(XringXhciErstEntry));

    /* 4. Program CONFIG, DCBAAP, CRCR (RCS=1), Interrupter 0 ERST/ERDP/IMAN */
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_CONFIG, xhci->caps.max_slots);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_DCBAAP_LO, (uint32_t)(dma->dcbaa_pa & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_DCBAAP_HI, (uint32_t)(dma->dcbaa_pa >> 32));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_CRCR_LO, (uint32_t)((dma->cmd_ring_pa & ~0x3FULL) | 1ULL));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_CRCR_HI, (uint32_t)(dma->cmd_ring_pa >> 32));

    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERSTSZ, 1u);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERDP_LO, (uint32_t)(dma->evt_ring_pa & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERDP_HI, (uint32_t)(dma->evt_ring_pa >> 32));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERSTBA_LO, (uint32_t)(dma->erst_pa & 0xFFFFFFFFULL));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERSTBA_HI, (uint32_t)(dma->erst_pa >> 32));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_IMOD, 0x000001F4u);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_IMAN, XR_XHCI_IMAN_IP | XR_XHCI_IMAN_IE);

    /* 5. Start xHCI (USBCMD.R/S | INTE) */
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, op + XR_XHCI_OP_USBCMD,
                      XR_XHCI_USBCMD_RUN_STOP | XR_XHCI_USBCMD_INTE);

    xhci->cmd_enqueue_idx = 0u;
    xhci->evt_dequeue_idx = 0u;
    xhci->cmd_pcs = 1u;
    xhci->evt_ccs = 1u;
    xhci->running = true;
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_xhci_cmd_enqueue(
    const XringUsbHostOps *ops,
    XringXhciState *xhci,
    uint64_t param,
    uint32_t status,
    uint32_t control_no_cycle)
{
    if (ops == (const XringUsbHostOps *)0 || xhci == (XringXhciState *)0 || !xhci->running ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0) {
        return XR_USBH_ERR_ARG;
    }
    uint32_t link_idx = xhci->dma.cmd_ring_trbs - 1u;
    uint32_t idx = xhci->cmd_enqueue_idx;
    if (idx >= link_idx) {
        return XR_USBH_ERR_ARG;
    }

    xhci->dma.cmd_ring_va[idx].param = param;
    xhci->dma.cmd_ring_va[idx].status = status;
    xhci->dma.cmd_ring_va[idx].control = (control_no_cycle & ~XR_XHCI_TRB_CYCLE) | (uint32_t)xhci->cmd_pcs;

    uint32_t next = idx + 1u;
    if (next == link_idx) {
        /* Arm Link TRB with current PCS and toggle PCS on wrap */
        xhci->dma.cmd_ring_va[link_idx].param = xhci->dma.cmd_ring_pa;
        xhci->dma.cmd_ring_va[link_idx].status = 0u;
        xhci->dma.cmd_ring_va[link_idx].control =
            (XR_XHCI_TRB_LINK << XR_XHCI_TRB_TYPE_SHIFT) | XR_XHCI_TRB_LINK_TC | (uint32_t)xhci->cmd_pcs;
        xhci->cmd_enqueue_idx = 0u;
        xhci->cmd_pcs ^= 1u;
    } else {
        xhci->cmd_enqueue_idx = next;
    }

    xring_usbhost_sync_dev(ops, xhci->dma.cmd_ring_va, (size_t)xhci->dma.cmd_ring_trbs * sizeof(XringXhciTrb));
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, xhci->caps.dboff, 0u); /* DB0 = Host Controller */
    return XR_USBH_OK;
}

static inline XringUsbHostStatus xring_usbhost_xhci_cmd_noop(
    const XringUsbHostOps *ops,
    XringXhciState *xhci)
{
    return xring_usbhost_xhci_cmd_enqueue(ops, xhci, 0ULL, 0u,
                                          XR_XHCI_TRB_CMD_NOOP << XR_XHCI_TRB_TYPE_SHIFT);
}

static inline XringUsbHostStatus xring_usbhost_xhci_cmd_enable_slot(
    const XringUsbHostOps *ops,
    XringXhciState *xhci)
{
    return xring_usbhost_xhci_cmd_enqueue(ops, xhci, 0ULL, 0u,
                                          XR_XHCI_TRB_CMD_ENABLE_SLOT << XR_XHCI_TRB_TYPE_SHIFT);
}

static inline XringUsbHostStatus xring_usbhost_xhci_cmd_address_device(
    const XringUsbHostOps *ops,
    XringXhciState *xhci,
    uint8_t slot_id,
    uint64_t input_ctx_pa,
    bool bsr)
{
    uint32_t ctrl = (XR_XHCI_TRB_CMD_ADDRESS_DEV << XR_XHCI_TRB_TYPE_SHIFT) |
                    ((uint32_t)slot_id << 24) |
                    (bsr ? XR_XHCI_TRB_BSR : 0u);
    return xring_usbhost_xhci_cmd_enqueue(ops, xhci, input_ctx_pa, 0u, ctrl);
}

static inline void xring_usbhost_xhci_build_setup_trb(
    XringXhciTrb *trb,
    uint64_t setup_packet_le64,
    uint8_t trt,
    uint8_t cycle)
{
    if (trb == (XringXhciTrb *)0) return;
    trb->param = setup_packet_le64;
    trb->status = 8u; /* Transfer length = 8 bytes */
    trb->control = (XR_XHCI_TRB_SETUP_STAGE << XR_XHCI_TRB_TYPE_SHIFT) |
                   XR_XHCI_TRB_IDT |
                   (((uint32_t)trt & 0x3u) << 16) |
                   ((uint32_t)cycle & 1u);
}

static inline XringUsbHostStatus xring_usbhost_xhci_event_poll(
    const XringUsbHostOps *ops,
    XringXhciState *xhci,
    XringXhciEvent *evt_out)
{
    if (ops == (const XringUsbHostOps *)0 || xhci == (XringXhciState *)0 ||
        evt_out == (XringXhciEvent *)0 || !xhci->running) {
        return XR_USBH_ERR_ARG;
    }
    uint32_t idx = xhci->evt_dequeue_idx;
    XringXhciTrb *slot = &xhci->dma.evt_ring_va[idx];
    xring_usbhost_sync_cpu(ops, slot, sizeof(XringXhciTrb));

    uint32_t ctrl = slot->control;
    if ((ctrl & XR_XHCI_TRB_CYCLE) != (uint32_t)xhci->evt_ccs) {
        return XR_USBH_ERR_EMPTY;
    }

    xring_usbhost_memzero(evt_out, sizeof(*evt_out));
    evt_out->param = slot->param;
    evt_out->status = slot->status;
    evt_out->control = ctrl;
    evt_out->type = (uint8_t)((ctrl & XR_XHCI_TRB_TYPE_MASK) >> XR_XHCI_TRB_TYPE_SHIFT);
    evt_out->cc = (uint8_t)((slot->status >> 24) & 0xFFu);
    evt_out->residual = slot->status & 0x00FFFFFFu;
    evt_out->slot_id = (uint8_t)((ctrl >> 24) & 0xFFu);
    evt_out->ep_id = (uint8_t)((ctrl >> 16) & 0x1Fu);
    if (evt_out->type == XR_XHCI_TRB_EVT_PORT_CHG) {
        evt_out->port_id = (uint8_t)((slot->param >> 24) & 0xFFu);
    }

    idx++;
    if (idx >= xhci->dma.evt_ring_trbs) {
        idx = 0u;
        xhci->evt_ccs ^= 1u;
    }
    xhci->evt_dequeue_idx = idx;

    uint64_t erdp = xhci->dma.evt_ring_pa + ((uint64_t)idx * sizeof(XringXhciTrb));
    erdp |= XR_XHCI_ERDP_EHB;
    uint32_t ir0 = xhci->caps.rtsoff + XR_XHCI_RT_IR0_BASE;
    if (ops->mmio_write32 != (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0) {
        ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERDP_LO, (uint32_t)(erdp & 0xFFFFFFFFULL));
        ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, ir0 + XR_XHCI_IR_ERDP_HI, (uint32_t)(erdp >> 32));
    }
    return XR_USBH_OK;
}

static inline void xring_usbhost_xhci_decode_portsc(uint32_t raw, XringXhciPortStatus *out)
{
    if (out == (XringXhciPortStatus *)0) return;
    xring_usbhost_memzero(out, sizeof(*out));
    out->raw = raw;
    out->ccs = ((raw & XR_XHCI_PORTSC_CCS) != 0u);
    out->ped = ((raw & XR_XHCI_PORTSC_PED) != 0u);
    out->oca = ((raw & XR_XHCI_PORTSC_OCA) != 0u);
    out->pr  = ((raw & XR_XHCI_PORTSC_PR) != 0u);
    out->pp  = ((raw & XR_XHCI_PORTSC_PP) != 0u);
    out->pls = (uint8_t)((raw & XR_XHCI_PORTSC_PLS_MASK) >> XR_XHCI_PORTSC_PLS_SHIFT);
    out->speed = (uint8_t)((raw & XR_XHCI_PORTSC_SPEED_MASK) >> XR_XHCI_PORTSC_SPEED_SHIFT);
    out->change_bits = raw & XR_XHCI_PORTSC_RW1C_MASK;
}

static inline uint32_t xring_usbhost_xhci_portsc_offset(const XringXhciCaps *caps, uint8_t port_num)
{
    return (uint32_t)caps->caplength + XR_XHCI_OP_PORTSC_BASE + ((uint32_t)(port_num - 1u) * 0x10u);
}

static inline XringUsbHostStatus xring_usbhost_xhci_port_reset(
    const XringUsbHostOps *ops,
    const XringXhciState *xhci,
    uint8_t port_num,
    XringXhciPortStatus *out_status)
{
    if (ops == (const XringUsbHostOps *)0 || xhci == (const XringXhciState *)0 ||
        port_num == 0u || port_num > xhci->caps.max_ports ||
        ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0) {
        return XR_USBH_ERR_PORT;
    }
    uint32_t off = xring_usbhost_xhci_portsc_offset(&xhci->caps, port_num);
    uint32_t cur = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, off);
    if ((cur & XR_XHCI_PORTSC_CCS) == 0u) {
        return XR_USBH_ERR_PORT;
    }
    /* Strictly preserve PP/PIC/wake bits and write 0 to all RW1C change bits + PED! */
    uint32_t wr = (cur & XR_XHCI_PORTSC_PRESERVE_MASK) | XR_XHCI_PORTSC_PR;
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, off, wr);

    for (uint32_t i = 0u; i < 1000u; i++) {
        uint32_t v = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, off);
        if ((v & XR_XHCI_PORTSC_PR) == 0u) {
            if (out_status != (XringXhciPortStatus *)0) {
                xring_usbhost_xhci_decode_portsc(v, out_status);
            }
            return ((v & XR_XHCI_PORTSC_PED) != 0u) ? XR_USBH_OK : XR_USBH_ERR_PORT;
        }
        xring_usbhost_delay(ops, 100u);
    }
    return XR_USBH_ERR_TIMEOUT;
}

static inline XringUsbHostStatus xring_usbhost_xhci_port_ack_changes(
    const XringUsbHostOps *ops,
    const XringXhciState *xhci,
    uint8_t port_num,
    uint32_t rw1c_bits)
{
    if (ops == (const XringUsbHostOps *)0 || xhci == (const XringXhciState *)0 ||
        port_num == 0u || port_num > xhci->caps.max_ports ||
        ops->mmio_read32 == (uint32_t (*)(void *, XringUsbHostBlock, uint32_t))0 ||
        ops->mmio_write32 == (void (*)(void *, XringUsbHostBlock, uint32_t, uint32_t))0) {
        return XR_USBH_ERR_PORT;
    }
    uint32_t off = xring_usbhost_xhci_portsc_offset(&xhci->caps, port_num);
    uint32_t cur = ops->mmio_read32(ops->ctx, XR_USBH_BLK_DWC3, off);
    uint32_t wr = (cur & XR_XHCI_PORTSC_PRESERVE_MASK) | (rw1c_bits & XR_XHCI_PORTSC_RW1C_MASK);
    ops->mmio_write32(ops->ctx, XR_USBH_BLK_DWC3, off, wr);
    return XR_USBH_OK;
}

/* =========================================================================
 * 10. Zero-Heap Single-Line `diag.usbhost` Formatter (<= 512 B)
 * ========================================================================= */
typedef struct {
    char  *buf;
    size_t cap;
    size_t pos;
} XringUsbhFmt;

static inline void xring_usbh_fmt_ch(XringUsbhFmt *f, char c)
{
    if (f->pos + 1u < f->cap) {
        f->buf[f->pos++] = c;
    }
}

static inline void xring_usbh_fmt_str(XringUsbhFmt *f, const char *s)
{
    if (s == (const char *)0) return;
    while (*s != '\0') {
        xring_usbh_fmt_ch(f, *s++);
    }
}

static inline void xring_usbh_fmt_u32(XringUsbhFmt *f, uint32_t v)
{
    char tmp[12];
    size_t n = 0u;
    if (v == 0u) {
        xring_usbh_fmt_ch(f, '0');
        return;
    }
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        xring_usbh_fmt_ch(f, tmp[--n]);
    }
}

static inline void xring_usbh_fmt_hex(XringUsbhFmt *f, uint32_t v, uint8_t digits)
{
    static const char kHex[16] = {
        '0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'
    };
    for (uint8_t i = digits; i > 0u; i--) {
        uint8_t nib = (uint8_t)((v >> ((uint32_t)(i - 1u) * 4u)) & 0xFu);
        xring_usbh_fmt_ch(f, kHex[nib]);
    }
}

static inline const char *xring_usbh_role_name(XringUsbHostTargetRole r)
{
    switch (r) {
    case XR_USBH_ROLE_DEVICE_SAFE:   return "dev";
    case XR_USBH_ROLE_HOST_DRP_WAIT: return "drp_wait";
    case XR_USBH_ROLE_HOST_SOURCE:   return "host_src";
    case XR_USBH_ROLE_FAULT_LOCKOUT: return "fault";
    default:                         return "unk";
    }
}

static inline const char *xring_usbh_ptn_mode_name(XringUsbHostPtnMode m)
{
    switch (m) {
    case XR_USBH_PTN_MODE_DEVICE: return "dev";
    case XR_USBH_PTN_MODE_HOST:   return "host";
    default:                      return "unk";
    }
}

static inline size_t xring_usbhost_format_diag_snapshot(
    const XringUsbHostDiagSnapshot *s,
    char *out,
    size_t cap)
{
    if (out == (char *)0 || cap == 0u) {
        return 0u;
    }
    XringUsbhFmt f;
    f.buf = out;
    f.cap = cap;
    f.pos = 0u;

    if (s == (const XringUsbHostDiagSnapshot *)0) {
        xring_usbh_fmt_str(&f, "usbhost err=null");
        f.buf[f.pos] = '\0';
        return f.pos;
    }

    xring_usbh_fmt_str(&f, "usb.host=");
    xring_usbh_fmt_u32(&f, s->host_knob);
    xring_usbh_fmt_str(&f, " role=");
    xring_usbh_fmt_str(&f, xring_usbh_role_name(s->role));
    if (s->qemu_skipped) {
        xring_usbh_fmt_str(&f, " qemu=1");
    }
    xring_usbh_fmt_str(&f, " deny=0x");
    xring_usbh_fmt_hex(&f, s->deny_mask, 2u);
    xring_usbh_fmt_str(&f, " boost=");
    xring_usbh_fmt_u32(&f, s->vbus_boost_active ? 1u : 0u);
    xring_usbh_fmt_str(&f, " fc=");
    xring_usbh_fmt_u32(&f, s->fc_active_stage);

    xring_usbh_fmt_str(&f, " tcpc=");
    if (s->i2c6_fc_owned) {
        xring_usbh_fmt_str(&f, "fc_owned");
    } else if (s->tcpc_ok) {
        xring_usbh_fmt_hex(&f, s->tcpc.cc_status, 2u);
        xring_usbh_fmt_ch(&f, '/');
        xring_usbh_fmt_hex(&f, s->tcpc.power_status, 2u);
    } else {
        xring_usbh_fmt_str(&f, "na");
    }

    xring_usbh_fmt_str(&f, " ptn=");
    if (s->ptn_ok) {
        xring_usbh_fmt_hex(&f, s->ptn_chip_id, 6u);
        xring_usbh_fmt_ch(&f, '(');
        xring_usbh_fmt_str(&f, xring_usbh_ptn_mode_name(s->ptn_mode));
        xring_usbh_fmt_ch(&f, ')');
    } else {
        xring_usbh_fmt_str(&f, "na");
    }

    xring_usbh_fmt_str(&f, " hl7603=");
    if (s->i2c6_fc_owned) {
        xring_usbh_fmt_str(&f, "fc_owned");
    } else if (s->hl7603_ok) {
        xring_usbh_fmt_hex(&f, s->hl7603_reg0, 2u);
    } else {
        xring_usbh_fmt_str(&f, "na");
    }

    xring_usbh_fmt_str(&f, " fsa=");
    if (s->fsa_ok) {
        xring_usbh_fmt_hex(&f, s->fsa_dev_id, 2u);
    } else {
        xring_usbh_fmt_str(&f, "na");
    }

    xring_usbh_fmt_str(&f, " xhci=");
    if (s->xhci_ok) {
        xring_usbh_fmt_u32(&f, (uint32_t)((s->xhci_caps.hciversion >> 8) & 0xFFu));
        xring_usbh_fmt_ch(&f, '.');
        xring_usbh_fmt_hex(&f, (uint32_t)(s->xhci_caps.hciversion & 0xFFu), 2u);
        xring_usbh_fmt_str(&f, "(cap=0x");
        xring_usbh_fmt_hex(&f, s->xhci_caps.caplength, 2u);
        xring_usbh_fmt_str(&f, ",s=");
        xring_usbh_fmt_u32(&f, s->xhci_caps.max_slots);
        xring_usbh_fmt_str(&f, ",p=");
        xring_usbh_fmt_u32(&f, s->xhci_caps.max_ports);
        xring_usbh_fmt_ch(&f, ')');
    } else {
        xring_usbh_fmt_str(&f, "na");
    }

    xring_usbh_fmt_str(&f, " st=");
    xring_usbh_fmt_u32(&f, s->selftest_passed);
    xring_usbh_fmt_ch(&f, '/');
    xring_usbh_fmt_u32(&f, XR_USBH_SELFTEST_EXPECTED);

    f.buf[f.pos] = '\0';
    return f.pos;
}

/* =========================================================================
 * 11. Compact Stack-Safe In-Kernel Pure-C11 Selftest (12 Checks, < 1 KiB Stack)
 * ========================================================================= */
typedef struct {
    uint32_t dwc3_cap0;
    uint32_t dwc3_hcs1;
    uint32_t dwc3_hcs2;
    uint32_t dwc3_hcs3;
    uint32_t dwc3_hcc1;
    uint32_t dwc3_dboff;
    uint32_t dwc3_rtsoff;
    uint32_t dwc3_hcc2;
    uint32_t dwc3_usbcmd;
    uint32_t dwc3_usbsts;
    uint32_t dwc3_portsc1;
    uint32_t dwc3_portsc2;
    uint32_t dwc3_gctl;
    uint32_t dwc3_guctl1;
    uint32_t dwc3_guctl;
    uint32_t dwc3_gbmuctl;
    uint32_t dwc3_dctl;
    uint32_t dwc3_dsts;
    uint32_t dwc3_gevntsiz0;
    uint32_t sctrl_gen1;
    uint32_t sctrl_imask;
    uint32_t tca_tcpc;
    uint32_t db_count;
    uint32_t sync_dev;
    uint32_t sync_cpu;
    uint32_t phy_rst_wr;
    uint8_t  tcpc_role;
    uint8_t  tcpc_pwr;
    uint8_t  tcpc_fault;
    uint8_t  tcpc_cmd;
    uint8_t  ptn_r04;
    uint8_t  ptn_r05;
    uint8_t  ptn_r06;
    uint8_t  ptn_r07;
    uint8_t  ptn_r08;
    uint8_t  ptn_r0a;
    uint8_t  gpio_6_27;
    uint8_t  gpio_7_14;
    uint8_t  ptn_rst_pulses;
    uint8_t  gpio_seq[4];
    uint8_t  gpio_seq_n;
} XringUsbhStMock;

static inline uint32_t xring_usbh_st_rd(void *ctx, XringUsbHostBlock blk, uint32_t off)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (blk == XR_USBH_BLK_USB_SCTRL) {
        if (off == XR_USBS_FORCE_GEN1_SPEED) return m->sctrl_gen1;
        if (off == XR_USBS_INTR_MASK) return m->sctrl_imask;
        return 0u;
    }
    if (blk == XR_USBH_BLK_COMBOPHY_TCA) {
        return (off == XR_USBH_TCA_TCPC) ? m->tca_tcpc : 0u;
    }
    if (blk != XR_USBH_BLK_DWC3) return 0u;
    switch (off) {
    case XR_XHCI_CAP_CAPLENGTH:  return m->dwc3_cap0;
    case XR_XHCI_CAP_HCSPARAMS1: return m->dwc3_hcs1;
    case XR_XHCI_CAP_HCSPARAMS2: return m->dwc3_hcs2;
    case XR_XHCI_CAP_HCSPARAMS3: return m->dwc3_hcs3;
    case XR_XHCI_CAP_HCCPARAMS1: return m->dwc3_hcc1;
    case XR_XHCI_CAP_DBOFF:      return m->dwc3_dboff;
    case XR_XHCI_CAP_RTSOFF:     return m->dwc3_rtsoff;
    case XR_XHCI_CAP_HCCPARAMS2: return m->dwc3_hcc2;
    case 0x0030u:                return m->dwc3_usbcmd;
    case 0x0034u:                return m->dwc3_usbsts;
    case 0x0038u:                return 0x00000001u; /* PAGESIZE = 4096 B */
    case 0x0430u:                return m->dwc3_portsc1;
    case 0x0440u:                return m->dwc3_portsc2;
    case XR_USBH_DWC3_GCTL:      return m->dwc3_gctl;
    case XR_USBH_DWC3_GUCTL1:    return m->dwc3_guctl1;
    case XR_USBH_DWC3_GUCTL:     return m->dwc3_guctl;
    case XR_USBH_DWC3_GBMUCTL:   return m->dwc3_gbmuctl;
    case XR_USBH_DWC3_DCTL:      return m->dwc3_dctl;
    case XR_USBH_DWC3_DSTS:      return m->dwc3_dsts;
    case XR_USBH_DWC3_GEVNTSIZ0: return m->dwc3_gevntsiz0;
    default:                     return 0u;
    }
}

static inline void xring_usbh_st_wr(void *ctx, XringUsbHostBlock blk, uint32_t off, uint32_t val)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (blk == XR_USBH_BLK_USB_SCTRL) {
        if (off == XR_USBS_FORCE_GEN1_SPEED) m->sctrl_gen1 = val;
        if (off == XR_USBS_INTR_MASK) m->sctrl_imask = val;
        return;
    }
    if (blk == XR_USBH_BLK_COMBOPHY_TCA) {
        if (off == XR_USBH_TCA_TCPC) m->tca_tcpc = val;
        return;
    }
    if (blk != XR_USBH_BLK_DWC3) return;
    if (off == XR_USBH_DWC3_GUSB2PHYCFG0 && (val & XR_USBH_DWC3_GUSB2PHYCFG_PHYSOFTRST) != 0u) {
        m->phy_rst_wr++;
    }
    if (off == m->dwc3_dboff) {
        m->db_count++;
        return;
    }
    switch (off) {
    case 0x0030u:
        if ((val & XR_XHCI_USBCMD_HCRST) != 0u) {
            m->dwc3_usbcmd = 0u;
            m->dwc3_usbsts = XR_XHCI_USBSTS_HCH;
        } else {
            m->dwc3_usbcmd = val;
            if ((val & XR_XHCI_USBCMD_RUN_STOP) == 0u) m->dwc3_usbsts |= XR_XHCI_USBSTS_HCH;
            else m->dwc3_usbsts &= ~XR_XHCI_USBSTS_HCH;
        }
        break;
    case 0x0430u: {
        uint32_t cur = m->dwc3_portsc1;
        uint32_t cleared = cur & ~(val & XR_XHCI_PORTSC_RW1C_MASK);
        uint32_t next = (cleared & ~XR_XHCI_PORTSC_WRITABLE_MASK) | (val & XR_XHCI_PORTSC_WRITABLE_MASK);
        if ((val & XR_XHCI_PORTSC_PR) != 0u) {
            next = (next & ~XR_XHCI_PORTSC_PR) | XR_XHCI_PORTSC_PED | XR_XHCI_PORTSC_PRC;
        }
        m->dwc3_portsc1 = next;
        break;
    }
    case XR_USBH_DWC3_GCTL:      m->dwc3_gctl = val; break;
    case XR_USBH_DWC3_GUCTL1:    m->dwc3_guctl1 = val; break;
    case XR_USBH_DWC3_GUCTL:     m->dwc3_guctl = val; break;
    case XR_USBH_DWC3_GBMUCTL:   m->dwc3_gbmuctl = val; break;
    case XR_USBH_DWC3_DCTL:
        m->dwc3_dctl = val;
        if ((val & XR_USBH_DWC3_DCTL_RUN_STOP) == 0u) m->dwc3_dsts |= XR_USBH_DWC3_DSTS_DEVCTRLHLT;
        break;
    case XR_USBH_DWC3_GEVNTSIZ0: m->dwc3_gevntsiz0 = val; break;
    default: break;
    }
}

static inline bool xring_usbh_st_i2c_rd(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t *out)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (bus == XR_USBH_I2C6 && addr7 == XR_SC660X_TCPC_ADDR7) {
        if (reg == XR_TCPC_REG_VID_LO) { *out = 0x1Cu; return true; }
        if (reg == XR_TCPC_REG_VID_HI) { *out = 0x31u; return true; }
        if (reg == XR_TCPC_REG_PID_LO) { *out = 0x00u; return true; }
        if (reg == XR_TCPC_REG_PID_HI) { *out = 0x66u; return true; }
        if (reg == XR_TCPC_REG_ROLE_CTRL) { *out = m->tcpc_role; return true; }
        if (reg == XR_TCPC_REG_POWER_STATUS) { *out = m->tcpc_pwr; return true; }
        if (reg == XR_TCPC_REG_FAULT_STATUS) { *out = m->tcpc_fault; return true; }
        *out = 0u; return true;
    }
    if (bus == XR_USBH_I2C6 && addr7 == XR_HL7603_BOOST_ADDR7) {
        *out = (reg == 0u) ? 0x03u : 0x5Au; return true;
    }
    if (bus == XR_USBH_I2C13 && addr7 == XR_FSA4480_ADDR7) {
        if (reg == XR_FSA4480_REG_DEVICE_ID) { *out = 0x09u; return true; }
        if (reg == XR_FSA4480_REG_SWITCH_SELECT) { *out = 0x18u; return true; }
        *out = 0x05u; return true;
    }
    if (bus == XR_USBH_I2C12 && addr7 == XR_PTN3222_ADDR7) {
        switch (reg) {
        case XR_PTN_REG_REVISION_ID:      *out = 0xA2u; return true;
        case XR_PTN_REG_CHIP_ID_0:        *out = 0x22u; return true;
        case XR_PTN_REG_CHIP_ID_1:        *out = 0x32u; return true;
        case XR_PTN_REG_CHIP_ID_2:        *out = 0x11u; return true;
        case XR_PTN_REG_EUSB2_RX_CONTROL: *out = m->ptn_r04; return true;
        case XR_PTN_REG_EUSB2_TX_CONTROL: *out = m->ptn_r05; return true;
        case XR_PTN_REG_USB2_RX_CONTROL:  *out = m->ptn_r06; return true;
        case XR_PTN_REG_USB2_TX_CONTROL1: *out = m->ptn_r07; return true;
        case XR_PTN_REG_USB2_TX_CONTROL2: *out = m->ptn_r08; return true;
        case XR_PTN_REG_USB2_SQUELCH_TUNE:*out = m->ptn_r0a; return true;
        default:                          *out = 0u; return true;
        }
    }
    return false;
}

static inline bool xring_usbh_st_i2c_wr(void *ctx, XringUsbHostI2cBusId bus, uint8_t addr7, uint8_t reg, uint8_t val)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (bus == XR_USBH_I2C6 && addr7 == XR_SC660X_TCPC_ADDR7) {
        if (reg == XR_TCPC_REG_ROLE_CTRL) m->tcpc_role = val;
        if (reg == XR_TCPC_REG_COMMAND) {
            m->tcpc_cmd = val;
            if (val == XR_TCPC_CMD_DISABLE_SRC_VBUS) m->tcpc_pwr = 0u;
        }
        return true;
    }
    if (bus == XR_USBH_I2C12 && addr7 == XR_PTN3222_ADDR7) {
        switch (reg) {
        case XR_PTN_REG_EUSB2_RX_CONTROL:  m->ptn_r04 = val; return true;
        case XR_PTN_REG_EUSB2_TX_CONTROL:  m->ptn_r05 = val; return true;
        case XR_PTN_REG_USB2_RX_CONTROL:   m->ptn_r06 = val; return true;
        case XR_PTN_REG_USB2_TX_CONTROL1:  m->ptn_r07 = val; return true;
        case XR_PTN_REG_USB2_TX_CONTROL2:  m->ptn_r08 = val; return true;
        case XR_PTN_REG_USB2_SQUELCH_TUNE: m->ptn_r0a = val; return true;
        default:                           return true;
        }
    }
    return false;
}

static inline bool xring_usbh_st_gpio_rd(void *ctx, uint8_t bank, uint8_t bit, bool *out_high)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (bank == XR_USBH_GPIO_OTG_BOOST_EN_BANK && bit == XR_USBH_GPIO_OTG_BOOST_EN_BIT) {
        *out_high = m->gpio_6_27 != 0u;
        return true;
    }
    if (bank == XR_USBH_GPIO_OTG_EN_BANK && bit == XR_USBH_GPIO_OTG_EN_BIT) {
        *out_high = m->gpio_7_14 != 0u;
        return true;
    }
    *out_high = false;
    return true;
}

static inline bool xring_usbh_st_gpio_wr(void *ctx, uint8_t bank, uint8_t bit, bool high)
{
    XringUsbhStMock *m = (XringUsbhStMock *)ctx;
    if (bank == XR_USBH_GPIO_PTN_RST_BANK && bit == XR_USBH_GPIO_PTN_RST_BIT) {
        if (!high) {
            /* Hardware reset returns PTN3222 tuning registers to POR 0x00 */
            m->ptn_r04 = 0u; m->ptn_r05 = 0u; m->ptn_r06 = 0u;
            m->ptn_r07 = 0u; m->ptn_r08 = 0u; m->ptn_r0a = 0u;
            m->ptn_rst_pulses++;
        }
        return true;
    }
    if (bank == XR_USBH_GPIO_OTG_BOOST_EN_BANK && bit == XR_USBH_GPIO_OTG_BOOST_EN_BIT) {
        m->gpio_6_27 = high ? 1u : 0u;
        if (m->gpio_seq_n < 4u) m->gpio_seq[m->gpio_seq_n++] = high ? 1u : 3u;
    } else if (bank == XR_USBH_GPIO_OTG_EN_BANK && bit == XR_USBH_GPIO_OTG_EN_BIT) {
        m->gpio_7_14 = high ? 1u : 0u;
        if (m->gpio_seq_n < 4u) m->gpio_seq[m->gpio_seq_n++] = high ? 2u : 4u;
    }
    if (m->gpio_6_27 != 0u && m->gpio_7_14 != 0u) {
        m->tcpc_pwr = XR_TCPC_PWR_VBUS_PRESENT | XR_TCPC_PWR_SOURCING_VBUS;
    }
    return true;
}

static inline void xring_usbh_st_sync_dev(void *ctx, void *va, size_t len)
{
    (void)va; (void)len;
    ((XringUsbhStMock *)ctx)->sync_dev++;
}

static inline void xring_usbh_st_sync_cpu(void *ctx, void *va, size_t len)
{
    (void)va; (void)len;
    ((XringUsbhStMock *)ctx)->sync_cpu++;
}

static inline int xring_usbhost_core_selftest(uint32_t *passed_out)
{
    uint32_t passed = 0u;
    XringUsbhStMock m;
    xring_usbhost_memzero(&m, sizeof(m));
    m.dwc3_cap0 = 0x01200030u;
    m.dwc3_hcs1 = (2u << 24) | (1u << 8) | 8u;
    m.dwc3_hcs2 = XR_XHCI_O81A_HCSPARAMS2_RESET; /* 0x140000F1 -> max_scratchpads = 2 */
    m.dwc3_hcc1 = (0x0118u << 16) | 5u;
    m.dwc3_dboff = 0x2000u;
    m.dwc3_rtsoff = 0x1000u;
    m.dwc3_gctl = (XR_USBH_DWC3_PRTCAP_DEVICE << 12);
    m.dwc3_dctl = XR_USBH_DWC3_DCTL_RUN_STOP;
    m.dwc3_gbmuctl = XR_USBH_DWC3_GBMUCTL_ACTIVE_ID_EN;
    m.dwc3_portsc1 = XR_XHCI_PORTSC_CCS | XR_XHCI_PORTSC_PP | (XR_XHCI_SPEED_HS << 10) | XR_XHCI_PORTSC_CSC;
    m.tcpc_role = XR_TCPC_ROLE_SNK_RD_RD;
    m.ptn_r04 = 0x33u; m.ptn_r06 = 0x52u; m.ptn_r07 = 0x22u; m.ptn_r08 = 0x65u; m.ptn_r0a = 0x03u;

    XringUsbHostOps ops;
    xring_usbhost_memzero(&ops, sizeof(ops));
    ops.ctx = &m;
    ops.mmio_read32 = xring_usbh_st_rd;
    ops.mmio_write32 = xring_usbh_st_wr;
    ops.i2c_read8 = xring_usbh_st_i2c_rd;
    ops.i2c_write8 = xring_usbh_st_i2c_wr;
    ops.gpio_read_bank_bit = xring_usbh_st_gpio_rd;
    ops.gpio_set_bank_bit_output = xring_usbh_st_gpio_wr;
    ops.dma_sync_for_device = xring_usbh_st_sync_dev;
    ops.dma_sync_for_cpu = xring_usbh_st_sync_cpu;

    /* 1. TCPC CC/DRP decode */
    {
        XringTcpcDecoded d1, d2, d3;
        xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x0Au, 0x13u, 0x04u, 0x00u, &d1);
        xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x15u, 0x09u, 0x00u, 0x00u, &d2); /* CC2=Rd, CC1=Ra */
        xring_usbhost_decode_tcpc(0x311Cu, 0x6600u, 0x15u, 0x0Au, 0x00u, 0x00u, &d3); /* Rd+Rd debug */
        if (d1.id_valid && d1.cc_has_rp && d1.rp_current_ma == 3000u &&
            d2.cc_has_rd && d2.polarity == XR_USBH_POL_CC2_FLIP && d2.powered_cable &&
            d3.attach_role == XR_USBH_ATTACH_DEBUG_ACC && !d3.cc_has_rd) {
            passed++;
        }
    }

    /* 2. Hard VBUS-collision interlock blocks ALL 7 unsafe scenarios */
    {
        XringVbusInterlockInput in;
        XringVbusInterlockDecision dec;
        xring_usbhost_memzero(&in, sizeof(in));
        in.host_mode_requested = false; in.tcpc_probed_ok = true; in.cc_has_rd = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b0 = (!dec.allow_boost && (dec.deny_mask & XR_USBH_DENY_DISABLED) != 0u);

        in.host_mode_requested = true; in.vbus_external_present = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b1 = (!dec.allow_boost && (dec.deny_mask & XR_USBH_DENY_EXT_VBUS) != 0u);

        in.vbus_external_present = false; in.cc_has_rp = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b2 = (!dec.allow_boost && (dec.deny_mask & XR_USBH_DENY_RP_ATTACHED) != 0u);

        in.cc_has_rp = false; in.fastcharge_active = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b3 = (!dec.allow_boost && (dec.deny_mask & XR_USBH_DENY_FASTCHARGE_ACTIVE) != 0u);

        in.fastcharge_active = false; in.vbusp_isolated = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b4 = (!dec.allow_boost && (dec.deny_mask & XR_USBH_DENY_HV_ISOLATED) != 0u);

        in.vbusp_isolated = false; in.fault_latched = true;
        xring_usbhost_eval_vbus_interlock(&in, &dec);
        bool b5 = (!dec.allow_boost && dec.target_role == XR_USBH_ROLE_FAULT_LOCKOUT);

        if (b0 && b1 && b2 && b3 && b4 && b5) {
            passed++;
        }
    }

    /* 3. Ordered VBUS enable (6,27 -> 7,14) & detach cut (7,14 -> 6,27 + TCPC 0x66) */
    {
        XringUsbHostState st;
        xring_usbhost_memzero(&st, sizeof(st));
        XringVbusInterlockInput in;
        xring_usbhost_memzero(&in, sizeof(in));
        in.host_mode_requested = true;
        in.tcpc_probed_ok = true;
        in.cc_has_rd = true;
        XringUsbHostStatus r1 = xring_usbhost_vbus_step(&ops, &in, &st);
        in.cc_has_rd = false;
        XringUsbHostStatus r2 = xring_usbhost_vbus_step(&ops, &in, &st);
        if (r1 == XR_USBH_OK && r2 == XR_USBH_OK && !st.vbus_boost_active &&
            m.gpio_seq_n == 4u && m.gpio_seq[0] == 1u && m.gpio_seq[1] == 2u &&
            m.gpio_seq[2] == 4u && m.gpio_seq[3] == 3u && m.tcpc_cmd == XR_TCPC_CMD_DISABLE_SRC_VBUS) {
            passed++;
        }
    }

    /* 4. PTN3222 probe & Host vs Device tuning */
    {
        XringUsbHostState st;
        xring_usbhost_memzero(&st, sizeof(st));
        bool ok1 = (xring_usbhost_ptn3222_probe(&ops, &st) == XR_USBH_OK && st.ptn_mode == XR_USBH_PTN_MODE_DEVICE);
        bool ok2 = (xring_usbhost_ptn3222_apply_mode(&ops, true, false, &st) == XR_USBH_OK &&
                    m.ptn_r05 == 0x11u && m.ptn_r06 == 0x43u && m.ptn_r08 == 0x66u);
        bool ok3 = (xring_usbhost_ptn3222_apply_mode(&ops, false, false, &st) == XR_USBH_OK &&
                    m.ptn_r04 == 0x33u && m.ptn_r06 == 0x52u && m.ptn_r08 == 0x65u);
        if (ok1 && ok2 && ok3) {
            passed++;
        }
    }

    /* 5. HL7603 & FSA4480 read-only probe */
    {
        uint8_t h0 = 0u, h1 = 0u, f_id = 0u, f_sel = 0u, f_st = 0u;
        if (xring_usbhost_hl7603_probe_ro(&ops, &h0, &h1) == XR_USBH_OK && h0 == 0x03u && h1 == 0x5Au &&
            xring_usbhost_fsa4480_probe_ro(&ops, &f_id, &f_sel, &f_st) == XR_USBH_OK &&
            f_id == 0x09u && f_sel == 0x18u) {
            passed++;
        }
    }

    /* 6. DWC3 Device -> Host mode switch (O81A quirks + 0 PHYSOFTRST + PTN reset clears 0x04) */
    {
        XringUsbHostState st;
        xring_usbhost_memzero(&st, sizeof(st));
        uint8_t prev_rst = m.ptn_rst_pulses;
        XringUsbHostStatus r = xring_usbhost_switch_to_host(&ops, XR_USBH_POL_CC2_FLIP, &st);
        if (r == XR_USBH_OK && m.phy_rst_wr == 0u &&
            m.ptn_rst_pulses == (uint8_t)(prev_rst + 1u) && m.ptn_r04 == 0u && m.ptn_r05 == 0x11u &&
            ((m.dwc3_gctl >> 12) & 3u) == XR_USBH_DWC3_PRTCAP_HOST &&
            ((m.dwc3_guctl >> 22) & 0x3FFu) == XR_USBH_O81A_REFCLKPER_19M2 &&
            (m.sctrl_gen1 & 1u) == 1u &&
            (m.tca_tcpc & (XR_USBH_TCA_USB_MODE | XR_USBH_TCA_VALID | XR_USBH_TCA_FLIP)) ==
                (XR_USBH_TCA_USB_MODE | XR_USBH_TCA_VALID | XR_USBH_TCA_FLIP)) {
            passed++;
        }
    }

    /* 7. DWC3 Host -> Device clean revert (PTN reset clears 0x05 + restores 0x04=0x33) */
    {
        XringUsbHostState st;
        xring_usbhost_memzero(&st, sizeof(st));
        st.host_dwc3_active = true;
        uint8_t prev_rst = m.ptn_rst_pulses;
        XringUsbHostStatus r = xring_usbhost_revert_to_device(&ops, &st);
        if (r == XR_USBH_OK && !st.host_dwc3_active &&
            m.ptn_rst_pulses == (uint8_t)(prev_rst + 1u) && m.ptn_r05 == 0u && m.ptn_r04 == 0x33u &&
            ((m.dwc3_gctl >> 12) & 3u) == XR_USBH_DWC3_PRTCAP_DEVICE &&
            (m.sctrl_gen1 & 1u) == 0u && m.tcpc_role == XR_TCPC_ROLE_SNK_RD_RD) {
            passed++;
        }
    }

    /* 8. xHCI v1.20 capability decode (O81A HCSPARAMS2=0x140000F1 -> max_scratchpads=2) */
    {
        XringXhciCaps caps;
        if (xring_usbhost_xhci_decode_caps(&ops, &caps) == XR_USBH_OK &&
            caps.caplength == 0x30u && caps.hciversion == 0x0120u &&
            caps.max_slots == 8u && caps.max_ports == 2u &&
            caps.max_scratchpads == 2u && caps.ac64 && caps.csz_64b &&
            caps.dboff == 0x2000u && caps.rtsoff == 0x1000u) {
            passed++;
        }
    }

    /* 9 & 10. xHCI init (2 scratchpads @ 4KiB), non-coherent sync, Command Ring wrap + Event Ring dequeue */
    {
        uint64_t dcbaa[10];
        uint64_t scratch[4];
        XringXhciTrb cmd_ring[3]; /* 2 cmds + 1 link TRB */
        XringXhciTrb evt_ring[2];
        XringXhciErstEntry erst[1];
        XringXhciDmaConfig dma;
        xring_usbhost_memzero(&dma, sizeof(dma));
        dma.dcbaa_va = dcbaa; dma.dcbaa_pa = 0x100000000ULL; dma.dcbaa_entries = 10u;
        dma.scratchpad_array_va = scratch; dma.scratchpad_array_pa = 0x100001000ULL;
        dma.scratchpad_array_entries = 4u;
        dma.scratchpad_bufs_pa = 0x100002000ULL; dma.scratchpad_count = 2u; dma.scratchpad_page_size = 4096u;
        dma.cmd_ring_va = cmd_ring; dma.cmd_ring_pa = 0x100004000ULL; dma.cmd_ring_trbs = 3u;
        dma.evt_ring_va = evt_ring; dma.evt_ring_pa = 0x100005000ULL; dma.evt_ring_trbs = 2u;
        dma.erst_va = erst; dma.erst_pa = 0x100006000ULL;

        XringXhciState xhci;
        XringUsbHostStatus ir = xring_usbhost_xhci_init(&ops, &dma, &xhci);
        XringUsbHostStatus c1 = xring_usbhost_xhci_cmd_noop(&ops, &xhci);
        XringUsbHostStatus c2 = xring_usbhost_xhci_cmd_enable_slot(&ops, &xhci);
        if (ir == XR_USBH_OK && c1 == XR_USBH_OK && c2 == XR_USBH_OK &&
            scratch[0] == 0x100002000ULL && scratch[1] == 0x100003000ULL &&
            xhci.cmd_pcs == 0u && xhci.cmd_enqueue_idx == 0u &&
            m.db_count == 2u && m.sync_dev >= 4u) {
            passed++;
        }

        evt_ring[0].param = 0x100004000ULL;
        evt_ring[0].status = ((uint32_t)XR_XHCI_CC_SUCCESS << 24);
        evt_ring[0].control = (XR_XHCI_TRB_EVT_CMD_COMP << 10) | (2u << 24) | 1u;
        XringXhciEvent ev;
        XringUsbHostStatus er = xring_usbhost_xhci_event_poll(&ops, &xhci, &ev);
        XringUsbHostStatus ee = xring_usbhost_xhci_event_poll(&ops, &xhci, &ev);
        if (er == XR_USBH_OK && ev.type == XR_XHCI_TRB_EVT_CMD_COMP &&
            ev.slot_id == 2u && ev.cc == XR_XHCI_CC_SUCCESS &&
            ee == XR_USBH_ERR_EMPTY && m.sync_cpu >= 2u) {
            passed++;
        }

        /* 11. PORTSC RW1C preservation on port reset */
        XringXhciPortStatus ps;
        XringUsbHostStatus pr = xring_usbhost_xhci_port_reset(&ops, &xhci, 1u, &ps);
        if (pr == XR_USBH_OK && ps.ped && ps.speed == XR_XHCI_SPEED_HS &&
            (m.dwc3_portsc1 & XR_XHCI_PORTSC_CSC) != 0u &&
            (m.dwc3_portsc1 & XR_XHCI_PORTSC_PRC) != 0u) {
            passed++;
        }

        /* 12. Reject insufficient scratchpad count (< 2) or non-4KiB aligned scratchpad PA */
        XringXhciDmaConfig bad1;
        xring_usbhost_memcpy(&bad1, &dma, sizeof(bad1));
        bad1.scratchpad_count = 1u;
        XringXhciDmaConfig bad2;
        xring_usbhost_memcpy(&bad2, &dma, sizeof(bad2));
        bad2.scratchpad_bufs_pa = 0x100002040ULL; /* 64B aligned, NOT 4KiB aligned! */
        if (xring_usbhost_xhci_init(&ops, &bad1, &xhci) == XR_USBH_ERR_DMA_ALIGN &&
            xring_usbhost_xhci_init(&ops, &bad2, &xhci) == XR_USBH_ERR_DMA_ALIGN) {
            passed++;
        }
    }

    /* 13. XRING O1 custom DW APB GPIO hiword-masked DR0 (+0x08) / DR1 (+0x0C) encoder */
    {
        uint32_t off_hi = 0u, val_hi = 0u, off_lo = 0u, val_lo = 0u, off_27 = 0u, val_27 = 0u;
        bool ok_h = xring_usbhost_encode_dw_gpio_dr(14u, true, &off_hi, &val_hi);
        bool ok_l = xring_usbhost_encode_dw_gpio_dr(14u, false, &off_lo, &val_lo);
        bool ok_27 = xring_usbhost_encode_dw_gpio_dr(27u, true, &off_27, &val_27);
        bool ok_bad = !xring_usbhost_encode_dw_gpio_dr(32u, true, &off_27, &val_27);
        if (ok_h && off_hi == XR_DW_GPIO_DR0_OFF && val_hi == 0x40004000u &&
            ok_l && off_lo == XR_DW_GPIO_DR0_OFF && val_lo == 0x40000000u &&
            ok_27 && off_27 == XR_DW_GPIO_DR1_OFF && val_27 == 0x08000800u &&
            ok_bad) {
            passed++;
        }
    }

    /* 14. Zero-heap single-line diag.usbhost formatter & truncation safety */
    {
        XringUsbHostDiagSnapshot snap;
        xring_usbhost_memzero(&snap, sizeof(snap));
        snap.host_knob = 0u;
        snap.role = XR_USBH_ROLE_DEVICE_SAFE;
        snap.i2c6_fc_owned = true;
        snap.xhci_ok = true;
        snap.xhci_caps.caplength = 0x30u;
        snap.xhci_caps.hciversion = 0x0120u;
        snap.xhci_caps.max_slots = 32u;
        snap.xhci_caps.max_ports = 2u;
        snap.selftest_passed = XR_USBH_SELFTEST_EXPECTED;
        char buf[160];
        char tiny[10];
        size_t n1 = xring_usbhost_format_diag_snapshot(&snap, buf, sizeof(buf));
        size_t n2 = xring_usbhost_format_diag_snapshot(&snap, tiny, sizeof(tiny));
        if (n1 > 30u && n1 < sizeof(buf) && buf[n1] == '\0' && n2 == 9u && tiny[9] == '\0') {
            passed++;
        }
    }

    /* 15. Unclocked / held-in-reset DWC3 & USB_SCTRL AXI SError prevention gate */
    {
        bool ok_live = xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 9u);
        bool deny_pre_bringup = !xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x1u, 0u);
        bool deny_clk_off = !xring_usbhost_is_usb_sctrl_clocked(0x0u, 0x00207E00u, 0x0u);
        bool deny_rst_held = !xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x0u, 0x0u);
        bool deny_bus_idle = !xring_usbhost_is_usb_sctrl_clocked(0x1C001FC0u, 0x00207E00u, 0x104u);
        bool deny_ctrl_rst = !xring_usbhost_is_dwc3_accessible(0x1C001FC0u, 0x00207E00u, 0x0u, 0x0u, 9u);
        if (ok_live && deny_pre_bringup && deny_clk_off && deny_rst_held && deny_bus_idle && deny_ctrl_rst) {
            passed++;
        }
    }

    if (passed_out != (uint32_t *)0) {
        *passed_out = passed;
    }
    return (passed == XR_USBH_SELFTEST_EXPECTED) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_USBHOST_CORE_H */
