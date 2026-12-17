#ifndef XRING_BT_UART_CORE_V2_H
#define XRING_BT_UART_CORE_V2_H

/*
 * XringBtUartCore.h (bt@2.4) — Clean-room Freestanding C11 Core for
 * MediaTek MT6639 Bluetooth over XRING O1 dwuart3@0xEC118000 (UART3_4).
 *
 * Silicon-Exact & Source-Verified against:
 *   - outputs/device-baseline-20261124/running-fdt.dts (dwuart3, /bt, /connfem, pinctrl@0)
 *   - outputs/sensors-stage2-shub/android-slot-a-pull/runtime/android17-fdt.dtb
 *   - references/violin-v-oss/platform/O1/{peri_crg.h, ioc_reg.h, dw_apb_uart_reg.h, DW_apb_gpio_header.h, pctrl.h}
 *   - references/violin-v-oss/xring-modules/drivers/clk/{platform/clk-o1.c, xr-clk-scgate.c, xr-clk-divider.c}
 *   - references/violin-v-oss/xring-modules/drivers/pinctrl/{pinctrl-o1.c, pinctrl-xr-main.c}
 *   - references/violin-v-oss/xring-modules/drivers/uart/xring_uart.c
 *   - references/violin-v-oss/xring-modules/drivers/connectivity/bt/linux_v2/{btmtk_main.c, uart/btmtktty.c, usb/btmtkusb.c, proj/btmtk_proj_sp.c, proj/btmtk_proj_sp_debug.c}
 *   - references/violin-v-oss/xring-modules/drivers/connectivity/wlan/core/gen4m/{chips/mt6639/mt6639.c, include/chips/coda/mt6639/cb_infra_rgu.h, os/linux/hif/common/kal_pdma.c}
 *   - outputs/device-baseline-20261124/mt6639-firmware/BT_RAM_CODE_MT6639_x12_dx3_1_hdr.bin (740,468 B)
 *   - 24A446 /usr/sbin/bluetoothd disassembly (0x10026fcb8..0x100270290, 0x1004d25c0..0x1004d2b10)
 *
 * bt@2.4 Silicon Fixes (resolving wave2.9q-live din[31]=0->1 with silent BGF):
 *   1. Staged Wi-Fi-Safe MT6639 E2 BGF Recovery Ladder:
 *      - Attempt 1 (pure Android host GPIO/UART3 flow): ZERO BAR0 writes!
 *      - Attempt 2a (ONLY if Attempt 1 gets RX_TIMEOUT, bt.rgu_kick=1, pcie>=7,
 *        ep=0x663914C3, CONN_CFG_IP_VERSION==E1/E2, rgu0 valid):
 *        Hard-fenced single-register RMW on CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610,
 *        BAR0+0x1F8610) ONLY — asserts BYPASS_BTDMA_2_SLP_PROT[16] | BT_SUBSYS_RST[4] |
 *        BT_WHOLE_PATH_RST[0] for 10 ms, then deasserts [4]/[0] while enabling
 *        PAD_BT_SUBSYS_RST_EN[7] and STRICTLY PRESERVING bit 6 (BYPASS_WFDMA_2_SLP_PROT)
 *        and all other bits! ZERO touches to 0x70028600 (WF_SUBSYS_RST) or
 *        0x7C000000..0x7C000FFF (cmdbt-protected CONN_RGU_ON per kal_pdma.c:L1101-1109)!
 *      - Attempt 2b (ONLY if Attempt 2a still times out, 0 extra BAR0 writes):
 *        Clean external PAD_GPIO_114 (BT_RST) 50 ms LOW -> 150 ms HIGH re-toggle now
 *        that PAD_BT_SUBSYS_RST_EN[7] == 1, followed by WMT GETBAUD retry.
 *   2. Expanded ZERO-WRITE Static-BAR0 RO X-Ray (0 remap touches):
 *      - CONN_RGU_ON RO: 0x7C000010 (WF_PWR_CTL), 0x7C000124/144 (BGF RST_B),
 *        0x7C000400/404/414/424 (WF/BGF PWR_ST & ACK_ST)
 *      - CONN_CFG RO: 0x7C011444/454/464 (GALS WF/CONN2BT/BT2CONN SLP_STATUS)
 *      - CONN_HOST_CSR_TOP RO: 0x7C060030 (BGF_LPCTL), 0x7C0601A0/1A4/1A8 (WAKEPU)
 *      - CONN_CFG_ON / BUS_CR_ON RO: 0x7C001208 (BT_PWRCTRL0), 0x7C00E500 (SEC_CTRL)
 *      - CBTOP / CB_INFRA RO: 0x70003014/3100 (UDS cnt/rsv), 0x70005330..5360
 *        (CBTOP_GPIO_MODE3..6), 0x70025304/5410/5414, 0x70028600/8610/8730.
 *
 * Constraints:
 *   - Pure freestanding C11/C++ header: 0 libc, 0 heap allocation, 0 XNU headers.
 *   - Strict non-secure MMIO fence: PERI_CRG / PERI_IOM / PERIR_IOC offsets < 0x0800.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringConnv3ArbiterCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. XRING O1 Silicon MMIO Constants (All Non-Secure < 0x0800 where gated)
 * ============================================================================ */

#define XR_BT_PERI_CRG_PA               0xEC001000u
#define XR_BT_PERI_IOM_PA               0xEC130000u /* tile 3 in running-fdt.dts */
#define XR_BT_PERIR_IOC_PA              0xEC139000u /* tile 1 in running-fdt.dts */
#define XR_BT_DWUART3_PA                0xEC118000u
#define XR_BT_DWUART3_MAP_SIZE          0x00001000u
#define XR_BT_PCTRL_PAGE3_PA            0xEC003000u /* ACPU_PCTRL + 0x1000 */
#define XR_BT_PCTRL_UART3_DBG_OFF       0x000000C0u /* PCTRL_UART3_DEBUG = 0x10C0 (read-only) */
#define XR_BT_NS_REG_LIMIT              0x00000800u /* ioc-non-secure-size = 0x800 */

#define XR_BT_GPLL_HZ                   1671168000u /* clk_gpll fixed rate in clk-o1.c:L722 */
#define XR_BT_DWUART3_CLK_HZ            238738286u  /* 1671168000 / 7 (DIV_CLK_UART=6); FDT ~238.74M */
#define XR_BT_DWUART3_DLF_BITS          4u
#define XR_BT_DWUART3_GIC_SPI           0x90u       /* GIC INTID = 0x90 + 32 = 176 */
#define XR_BT_DWUART3_GIC_INTID         176u

#define XR_BT_BAUD_INIT                 115200u
#define XR_BT_BAUD_4M                   4000000u    /* PIO-safe high-speed default with AFCE */
#define XR_BT_BAUD_12M                  12000000u   /* O81A FDT baudrate (0x00B71B00) */

/* PERI_CRG UART3 Clock, Parent SC_GT/Divider & Reset (platform/O1/peri_crg.h, all < 0x0800) */
#define XR_PERI_CRG_CLKGT1_W1S          0x0010u
#define XR_PERI_CRG_CLKGT1_W1C          0x0014u
#define XR_PERI_CRG_CLKGT1_RO           0x0018u
#define XR_PERI_CRG_PCLK_UART3_ABRG     (1u << 18u)
#define XR_PERI_CRG_CLK_UART3           (1u << 20u)
#define XR_PERI_CRG_UART3_CLK_MASK      (XR_PERI_CRG_PCLK_UART3_ABRG | XR_PERI_CRG_CLK_UART3)

#define XR_PERI_CRG_RST2_W1S            0x0120u /* active-low _N DEASSERT */
#define XR_PERI_CRG_RST2_W1C            0x0124u /* active-low _N ASSERT */
#define XR_PERI_CRG_RST2_RO             0x0128u /* 1 = out of reset */
#define XR_PERI_CRG_RST2_UART3_N        (1u << 21u)

/* Parent clk_uart_sc_gt & clk_uart_div (clk-o1.c:L1568-1584, hiword-masked!) */
#define XR_PERI_CRG_CLKDIV3             0x020Cu
#define XR_PERI_CRG_CLKDIV3_DIV_MASK    0x0000003Fu /* bits [5:0]: div = val + 1 */
#define XR_PERI_CRG_CLKDIV3_DIV_WMASK   0x003F0000u /* hiword mask [21:16] */
#define XR_PERI_CRG_CLKDIV3_SC_GT_UART  (1u << 12u) /* SC_GT_CLK_UART */
#define XR_PERI_CRG_CLKDIV3_SC_GT_WMASK (1u << 28u) /* hiword mask bit 28 */
#define XR_PERI_CRG_CLKDIV3_TARGET_DIV  6u          /* 1671168000 / (6 + 1) = 238,738,286 Hz */
#define XR_PERI_CRG_PERISTAT0           0x0300u
#define XR_PERI_CRG_PERISTAT0_UART_DONE (1u << 4u)  /* DIV_DONE_CLK_UART */

/* PERI_IOM (tile 3, 0xEC130000) & PERIR_IOC (tile 1, 0xEC139000) offsets (pinctrl-o1.c) */
#define XR_PERI_IOM_GPIO084_OFF         0x0074u /* 116: BT_FIND_MY_PHONE (PowerOffBLE) */
#define XR_PERI_IOM_GPIO114_OFF         0x00D0u /* 208: BT_RST */
#define XR_PERI_IOM_GPIO128_OFF         0x0108u /* 264: UART3_TXD */
#define XR_PERI_IOM_GPIO129_OFF         0x010Cu /* 268: UART3_RXD */
#define XR_PERI_IOM_GPIO130_OFF         0x0110u /* 272: UART3_CTS */
#define XR_PERI_IOM_GPIO131_OFF         0x0114u /* 276: UART3_RTS */

#define XR_PERIR_IOC_GPIO084_OFF        0x0008u /*   8: BT_FIND_MY_PHONE (PowerOffBLE) */
#define XR_PERIR_IOC_GPIO114_OFF        0x0064u /* 100: BT_RST */
#define XR_PERIR_IOC_GPIO128_OFF        0x009Cu /* 156: UART3_TXD */
#define XR_PERIR_IOC_GPIO129_OFF        0x00A0u /* 160: UART3_RXD */
#define XR_PERIR_IOC_GPIO130_OFF        0x00A4u /* 164: UART3_CTS */
#define XR_PERIR_IOC_GPIO131_OFF        0x00A8u /* 168: UART3_RTS */

/* platform/O1/ioc_reg.h bitfields */
#define XR_IOM_MUX_MASK                 0x00000007u
#define XR_MUX_FUNC_GPIO                0u
#define XR_MUX_FUNC_UART3_4             1u

#define XR_IOC_SL_MASK                  (1u << 0u)
#define XR_IOC_ST_MASK                  (1u << 1u)
#define XR_IOC_PULL_SHIFT               2u
#define XR_IOC_PULL_MASK                (0x3u << 2u)
#define XR_IOC_PULL_NONE                (0x0u << 2u)
#define XR_IOC_PULL_DOWN                (0x1u << 2u)
#define XR_IOC_PULL_UP                  (0x2u << 2u)
#define XR_IOC_DS_SHIFT                 4u
#define XR_IOC_DS_MASK                  (0xFu << 4u)
#define XR_IOC_DS_1                     (0x1u << 4u) /* drive-strength = <0x01> in running-fdt.dts */

/* Synopsys DW APB UART registers (reg-shift=2, reg-io-width=4) */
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
#define XR_DW_UART_USR                  0x7Cu
#define XR_DW_UART_TFL                  0x80u
#define XR_DW_UART_RFL                  0x84u
#define XR_DW_UART_DLF                  0xC0u
#define XR_DW_UART_CPR                  0xF4u
#define XR_DW_UART_UCV                  0xF8u
#define XR_DW_UART_UCV_403A             0x3430332Au /* DW_CC_UART_COMP_VERSION header */
#define XR_DW_UART_UCV_404A             0x3430342Au /* Verified live violin silicon UCV */
#define XR_DW_UART_UCV_EXPECT           XR_DW_UART_UCV_404A

#define XR_DW_LCR_8N1                   0x03u
#define XR_DW_LCR_DLAB                  0x80u

#define XR_DW_FCR_ENABLE_FIFO           0x01u
#define XR_DW_FCR_CLEAR_RCVR            0x02u
#define XR_DW_FCR_CLEAR_XMIT            0x04u
#define XR_DW_FCR_R_TRIG_1BYTE          0x00u /* RX trigger 1 byte (timed loopback) */
#define XR_DW_FCR_R_TRIG_HALF           0x80u /* RX trigger 1/2 full */
#define XR_DW_FCR_DEFAULT               (XR_DW_FCR_ENABLE_FIFO | XR_DW_FCR_R_TRIG_HALF)

#define XR_DW_MCR_DTR                   0x01u
#define XR_DW_MCR_RTS                   0x02u
#define XR_DW_MCR_OUT2                  0x08u
#define XR_DW_MCR_LOOP                  0x10u
#define XR_DW_MCR_AFCE                  0x20u
/* Exact xring_uart.c:xr_uart_startup() modem control lines (RTS_N=LOW, DTR_N=LOW, OUT2=1) */
#define XR_DW_MCR_BASE                  (XR_DW_MCR_DTR | XR_DW_MCR_RTS | XR_DW_MCR_OUT2)

#define XR_DW_LSR_DR                    0x01u
#define XR_DW_LSR_OE                    0x02u
#define XR_DW_LSR_PE                    0x04u
#define XR_DW_LSR_FE                    0x08u
#define XR_DW_LSR_BI                    0x10u
#define XR_DW_LSR_THRE                  0x20u
#define XR_DW_LSR_TEMT                  0x40u
#define XR_DW_LSR_ERR_MASK              (XR_DW_LSR_OE | XR_DW_LSR_PE | XR_DW_LSR_FE | XR_DW_LSR_BI)

#define XR_DW_USR_BUSY                  0x01u
#define XR_DW_USR_TFNF                  0x02u

#define XR_DW_IIR_ID_MASK               0x0Fu
#define XR_DW_IIR_NO_INT                0x01u
#define XR_DW_IIR_BUSY                  0x07u
#define XR_DW_IIR_RX_TIMEOUT            0x0Cu

/* Timed MCR.LOOP burst length: 33 bytes => 32 inter-byte intervals = 320 UART bit-times */
#define XR_BT_LB_BURST_LEN              33u
#define XR_BT_LB_MEAS_BITS              320u
#define XR_BT_CAL_MIN_CLK_HZ            1000000u
#define XR_BT_CAL_MAX_CLK_HZ            500000000u

/* ============================================================================
 * 2. HCI / WMT / Patch V2 / CONNFEM / Darwin UART.SK Protocol Constants
 * ============================================================================ */

#define XR_H4_PKT_CMD                   0x01u
#define XR_H4_PKT_ACL                   0x02u
#define XR_H4_PKT_SCO                   0x03u
#define XR_H4_PKT_EVT                   0x04u
#define XR_H4_PKT_ISO                   0x05u
#define XR_H4_PKT_WAKEUP                0xFFu
#define XR_H4_PKT_ZERO                  0x00u

#define XR_BT_H4_MAX_FRAME              2060u /* Full A2DP 3-DH5 / HID ACL / ISO H4 frame */

/* MT6639 Patch V2 Header Constants (btmtk_define.h + BT_RAM_CODE_MT6639_x12_dx3_1_hdr.bin) */
#define XR_MT6639_FW_HDR_SIZE           32u
#define XR_MT6639_FW_GD_SIZE            64u
#define XR_MT6639_FW_SEC_MAP_OFF        (XR_MT6639_FW_HDR_SIZE + XR_MT6639_FW_GD_SIZE) /* 0x60 */
#define XR_MT6639_FW_SEC_MAP_SIZE       64u
#define XR_MT6639_FW_SEC_SPEC_BYTES     52u
#define XR_MT6639_FW_MAX_SECTIONS       16u
#define XR_MT6639_PATCH_DL_HDR_LEN      62u /* 10B WMT hdr + 52B u4SecSpec */
#define XR_MT6639_PATCH_PHASE3_LEN      10u
#define XR_MT6639_PATCH_NEED_DL         0x00u
#define XR_MT6639_PATCH_DL_BY_OTHER     0x01u
#define XR_MT6639_PATCH_READY           0x02u

/* WMT Opcodes */
#define XR_MT6639_WMT_OP_PATCH          0x01u
#define XR_MT6639_WMT_OP_WAKEUP         0x03u
#define XR_MT6639_WMT_OP_BAUD           0x04u
#define XR_MT6639_WMT_OP_POWER          0x06u
#define XR_MT6639_WMT_OP_REG_RW         0x08u
#define XR_MT6639_WMT_OP_CONNFEM        0x55u

/* O81A CONNFEM Constants (running-fdt.dts: qm42195 + qm45197, 12 pins) */
#define XR_MT6639_CONNFEM_BASE_LEN      26u /* 14 hdr + 12 tail */
#define XR_MT6639_CONNFEM_MAX_PINS      64u
#define XR_MT6639_CONNFEM_MAX_WMT_LEN   251u
#define XR_O81A_CONNFEM_FEM_ID          0x00330102u /* (3<<20)|(1<<8)|(3<<16)|2 */
#define XR_O81A_CONNFEM_PIN_COUNT       12u
#define XR_O81A_CONNFEM_WIRE_LEN        62u

/* Standard HCI Opcodes */
#define XR_HCI_OP_RESET                 0x0C03u
#define XR_HCI_OP_READ_LOCAL_VER        0x1001u
#define XR_HCI_OP_READ_BD_ADDR          0x1009u
#define XR_HCI_MFR_BROADCOM             0x000Fu
#define XR_HCI_MFR_MEDIATEK             0x0046u

/* Verified 24A446 bluetoothd com.apple.uart.sk.bluetooth sockopts */
#define XR_DARWIN_UARTSK_OPT_SET_RING   0x800C5414u /* {u32 slot_size, u32 rx_slots, u32 tx_slots} */
#define XR_DARWIN_UARTSK_OPT_GET_UUID   0x40105412u /* returns 16-byte Skywalk kernel-pipe UUID */
#define XR_DARWIN_UARTSK_OPT_TIOCGETA   0x40487413u /* 72-byte struct termios */
#define XR_DARWIN_UARTSK_OPT_TIOCSETA   0x80487414u /* 72-byte struct termios */
#define XR_DARWIN_UARTSK_OPT_TIOCSETAW  0x80487415u
#define XR_DARWIN_UARTSK_OPT_TIOCSETAF  0x80487416u
#define XR_DARWIN_UARTSK_OPT_IOSSIOSPD  0x80045402u

/* Error Codes */
#define XR_BT_OK                        0
#define XR_BT_ERR_ARG                   -1
#define XR_BT_ERR_SEC_FENCE             -2
#define XR_BT_ERR_CLK_RST               -3
#define XR_BT_ERR_BAUD                  -4
#define XR_BT_ERR_LCR_BUSY              -5
#define XR_BT_ERR_TX_TIMEOUT            -6
#define XR_BT_ERR_RX_TIMEOUT            -7
#define XR_BT_ERR_DEAD_BUS              -8
#define XR_BT_ERR_BUF_SMALL             -9
#define XR_BT_ERR_FW_PARSE              -10
#define XR_BT_ERR_WMT_MISMATCH          -11
#define XR_BT_ERR_PATCH_STATUS          -12
#define XR_BT_ERR_POWER_ON              -13
#define XR_BT_ERR_HCI_STATUS            -14
#define XR_BT_ERR_WIFI_BUSY             -15
#define XR_BT_ERR_LOOPBACK              -16
#define XR_BT_ERR_RGU_FENCE             -17

/* ============================================================================
 * 2B. MT6639 Static-BAR0 BT-Only RGU Recovery & Hard cmdbt/Wi-Fi Safety Fence
 *     (Verified verbatim: cb_infra_rgu.h:L95-148, mt6639.c:L3251-3259,
 *      btmtkusb.c:L2222-2245, btmtktty.c:L1800-1807, kal_pdma.c:L1101-1109)
 * ============================================================================ */

#define XR_MT6639_CONN_VER_E1               0x03010001u
#define XR_MT6639_CONN_VER_E2               0x03010002u

/* CB_INFRA_RGU (0x70028000 -> static BAR0 + 0x1F8000, PA 0xDC1F8000) */
#define XR_MT6639_CB_RGU_WF_SUBSYS_RST      0x70028600u /* RO ONLY — HARD-FORBIDDEN FOR WRITE! */
#define XR_MT6639_CB_RGU_BT_SUBSYS_RST      0x70028610u /* SOLE writable BAR0 CR in bt@2.4! */
#define XR_MT6639_CB_RGU_BT_SUBSYS_OFF      0x0610u     /* page offset inside 0xDC1F8000 */
#define XR_MT6639_CB_RGU_SLP_PROT_RDY       0x70028730u /* RO ONLY */

/* CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610) bitfields (cb_infra_rgu.h:L95-148) */
#define XR_MT6639_BT_RGU_WHOLE_PATH_RST     (1u << 0u)  /* 0x00000001: BT whole-path reset */
#define XR_MT6639_BT_RGU_SUBSYS_RST         (1u << 4u)  /* 0x00000010: BT subsystem reset */
#define XR_MT6639_BT_RGU_RST_MASK           (XR_MT6639_BT_RGU_SUBSYS_RST | XR_MT6639_BT_RGU_WHOLE_PATH_RST)
#define XR_MT6639_BT_RGU_WFDMA2_SLP_BYPASS  (1u << 6u)  /* 0x00000040: MUST PRESERVE VERBATIM! */
#define XR_MT6639_BT_RGU_PAD_RST_EN         (1u << 7u)  /* 0x00000080: PAD_BT_SUBSYS_RST_EN */
#define XR_MT6639_BT_RGU_BTDMA2_SLP_BYPASS  (1u << 16u) /* 0x00010000: BYPASS_BTDMA_2_SLP_PROT */

#define XR_MT6639_BT_RGU_ASSERT_HOLD_MS     10u         /* mt6639.c:L3256 kalMdelay(10) */
#define XR_MT6639_BT_RGU_SETTLE_MS          150u        /* BGF ROM boot settle after deassert */

/*
 * Single-address allowlist for MT6639 static BAR0 recovery writes:
 *   - Allows ONLY CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610).
 *   - Hard-refuses WF_SUBSYS_RST (0x70028600), cmdbt-protected CONN_RGU_ON
 *     (0x7C000000..0x7C000FFF) & 0x7C050000..0x7C051000 (kal_pdma.c:L1101-1109),
 *     PCIE2AP remap CRs, WFDMA0, LPCTL, and every other chip address!
 */
static inline bool xr_mt6639_bt_rgu_write_allowed(uint32_t chip_addr)
{
    return chip_addr == XR_MT6639_CB_RGU_BT_SUBSYS_RST;
}

static inline bool xr_mt6639_bt_rgu_is_valid_ver(uint32_t ver)
{
    return (ver == XR_MT6639_CONN_VER_E1) || (ver == XR_MT6639_CONN_VER_E2);
}

static inline bool xr_mt6639_bt_rgu_is_valid_val(uint32_t val)
{
    return (val != 0xFFFFFFFFu) && (((val >> 16u) & 0xFFFFu) != 0xDEADu);
}

/*
 * Cold-boot RGU fast-path predicate (bt@2.5):
 *   On cold boot after Wi-Fi bring-up, CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610)
 *   starts at 0x00010340 (bit 7 PAD_BT_SUBSYS_RST_EN == 0), so external
 *   PAD_GPIO_114 BT_RST alone cannot release BGF core reset. Running the
 *   guarded 0x70028610 pulse right after BT_RST rises (while RXD is still
 *   Phase-1 GPIO+PD) wakes BGF immediately and eliminates the ~2.2 s Attempt-1
 *   timeout! On warm re-enable (0x000103C0, bit 7 == 1), returns false -> 0 BAR0 writes.
 */
static inline bool xr_mt6639_bt_rgu_needs_fastpath(uint32_t conn_ver,
                                                   uint32_t rgu_bt,
                                                   bool allow_rgu_kick,
                                                   uint32_t pcie_stage)
{
    if (!allow_rgu_kick || !xr_connv3_pcie_stage_safe_for_bt(pcie_stage)) {
        return false;
    }
    if (pcie_stage < XR_CONNV3_PCIE_STAGE_READY || pcie_stage == XR_CONNV3_PCIE_STAGE_QEMU) {
        return false;
    }
    if (!xr_mt6639_bt_rgu_is_valid_ver(conn_ver) ||
        rgu_bt == 0u ||
        !xr_mt6639_bt_rgu_is_valid_val(rgu_bt)) {
        return false;
    }
    return (rgu_bt & XR_MT6639_BT_RGU_PAD_RST_EN) == 0u;
}

/*
 * Bit-preserving RMW calculations for CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610):
 *   - STRICTLY preserves bit 6 (BYPASS_WFDMA_2_SLP_PROT) whether 0 or 1,
 *     plus bits [31:17], [15:8] (REVERT_CYCLE), [5] (REVERT_EN), [3:1].
 */
static inline uint32_t xr_mt6639_bt_rgu_compute_assert(uint32_t rgu0)
{
    return rgu0 | XR_MT6639_BT_RGU_BTDMA2_SLP_BYPASS | XR_MT6639_BT_RGU_RST_MASK;
}

static inline uint32_t xr_mt6639_bt_rgu_compute_deassert(uint32_t rgu0)
{
    return (rgu0 & ~XR_MT6639_BT_RGU_RST_MASK) |
           XR_MT6639_BT_RGU_BTDMA2_SLP_BYPASS |
           XR_MT6639_BT_RGU_PAD_RST_EN;
}

typedef struct XrBtMtRguOps {
    void *ctx;
    bool (*read_conn_ver)(void *ctx, uint32_t *ver_out);
    bool (*rgu_read32)(void *ctx, uint32_t chip_addr, uint32_t *val_out);
    bool (*rgu_write32)(void *ctx, uint32_t chip_addr, uint32_t val);
    void (*on_pre_kick_snapshot)(void *ctx);
    void (*sleep_ms)(void *ctx, uint32_t ms);
} XrBtMtRguOps;

static inline int xr_mt6639_bt_rgu_pulse(const XrBtMtRguOps *rgu_ops,
                                         uint32_t pcie_stage,
                                         bool allow_rgu_kick,
                                         uint32_t *rgu_pre_out,
                                         uint32_t *rgu_post_out)
{
    if (!allow_rgu_kick) {
        return XR_BT_ERR_RGU_FENCE;
    }
    if (!rgu_ops || !rgu_ops->read_conn_ver || !rgu_ops->rgu_read32 || !rgu_ops->rgu_write32) {
        return XR_BT_ERR_ARG;
    }
    if (pcie_stage < XR_CONNV3_PCIE_STAGE_READY || pcie_stage == XR_CONNV3_PCIE_STAGE_QEMU) {
        return XR_BT_ERR_WIFI_BUSY;
    }
    uint32_t ver = 0u;
    if (!rgu_ops->read_conn_ver(rgu_ops->ctx, &ver) || !xr_mt6639_bt_rgu_is_valid_ver(ver)) {
        return XR_BT_ERR_DEAD_BUS;
    }
    uint32_t rgu0 = 0xFFFFFFFFu;
    if (!rgu_ops->rgu_read32(rgu_ops->ctx, XR_MT6639_CB_RGU_BT_SUBSYS_RST, &rgu0) ||
        !xr_mt6639_bt_rgu_is_valid_val(rgu0)) {
        return XR_BT_ERR_DEAD_BUS;
    }
    if (rgu_pre_out) {
        *rgu_pre_out = rgu0;
    }
    if (rgu_ops->on_pre_kick_snapshot) {
        rgu_ops->on_pre_kick_snapshot(rgu_ops->ctx);
    }
    if (!xr_mt6639_bt_rgu_write_allowed(XR_MT6639_CB_RGU_BT_SUBSYS_RST)) {
        return XR_BT_ERR_RGU_FENCE;
    }
    uint32_t assert_val   = xr_mt6639_bt_rgu_compute_assert(rgu0);
    uint32_t deassert_val = xr_mt6639_bt_rgu_compute_deassert(rgu0);

    if (!rgu_ops->rgu_write32(rgu_ops->ctx, XR_MT6639_CB_RGU_BT_SUBSYS_RST, assert_val)) {
        return XR_BT_ERR_RGU_FENCE;
    }
    if (rgu_ops->sleep_ms) {
        rgu_ops->sleep_ms(rgu_ops->ctx, XR_MT6639_BT_RGU_ASSERT_HOLD_MS);
    }
    if (!rgu_ops->rgu_write32(rgu_ops->ctx, XR_MT6639_CB_RGU_BT_SUBSYS_RST, deassert_val)) {
        return XR_BT_ERR_RGU_FENCE;
    }
    if (rgu_ops->sleep_ms) {
        rgu_ops->sleep_ms(rgu_ops->ctx, XR_MT6639_BT_RGU_SETTLE_MS);
    }
    uint32_t rgu1 = deassert_val;
    (void)rgu_ops->rgu_read32(rgu_ops->ctx, XR_MT6639_CB_RGU_BT_SUBSYS_RST, &rgu1);
    if (rgu_post_out) {
        *rgu_post_out = rgu1;
    }
    return XR_BT_OK;
}

/* Bring-up Stages (telemetry for diag.bt) */
typedef enum XrBtBringupStage {
    XR_BT_STAGE_IDLE         = 0,
    XR_BT_STAGE_WAIT_WIFI    = 1,
    XR_BT_STAGE_CLK_PINMUX1  = 2,
    XR_BT_STAGE_BT_RST_HIGH  = 3,
    XR_BT_STAGE_PINMUX2_RXD  = 4,
    XR_BT_STAGE_WMT_GETBAUD  = 5,
    XR_BT_STAGE_WMT_CTSRTS   = 6,
    XR_BT_STAGE_WMT_SETBAUD1 = 7,
    XR_BT_STAGE_WMT_WAKE1    = 8,
    XR_BT_STAGE_PATCH_V2     = 9,
    XR_BT_STAGE_CONNFEM      = 10,
    XR_BT_STAGE_WMT_SETBAUD2 = 11,
    XR_BT_STAGE_WMT_WAKE2    = 12,
    XR_BT_STAGE_WMT_PWR_ON   = 13,
    XR_BT_STAGE_HCI_PROBE    = 14,
    XR_BT_STAGE_READY        = 15,
    XR_BT_STAGE_ERROR        = 16
} XrBtBringupStage;

/* ============================================================================
 * 3. Freestanding Memory & Endian Helpers (0 libc symbols!)
 * ============================================================================ */

static inline void xr_bt_memzero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static inline void xr_bt_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static inline bool xr_bt_memeq(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static inline uint16_t xr_bt_get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8u);
}

static inline uint32_t xr_bt_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static inline void xr_bt_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static inline void xr_bt_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static inline bool xr_bt_offset_is_non_secure(uint32_t offset)
{
    return offset < XR_BT_NS_REG_LIMIT;
}

/* ============================================================================
 * 4. Hardware Ops, Clock/Reset, 2-Phase Pinmux & DW APB UART Core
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
    void     (*sleep_ms)(void *ctx, uint32_t ms);
    uint64_t (*now_us)(void *ctx); /* optional monotonic microsecond clock (CNTPCT_EL0) */
} XrBtUartHwOps;

typedef struct XrBtUartDivisor {
    uint32_t quot;
    uint32_t dlf;
    uint32_t actual_baud;
} XrBtUartDivisor;

typedef struct XrBtUartIrqStats {
    uint32_t busy_clears;
    uint32_t rx_timeout_war_clears;
    uint32_t dead_bus_aborts;
    uint32_t line_errors;
    uint32_t rx_bytes;
} XrBtUartIrqStats;

/*
 * Dynamic DW_UART_DLF bit-width probe matching xring_uart.c:L589-598:
 *   write ~0U -> read back mask -> fls(mask), restoring old_dlf afterwards.
 */
static inline uint32_t xr_bt_uart_probe_dlf_bits(const XrBtUartHwOps *ops)
{
    if (!ops || !ops->uart_read32 || !ops->uart_write32) {
        return XR_BT_DWUART3_DLF_BITS;
    }
    uint32_t old_dlf = ops->uart_read32(ops->ctx, XR_DW_UART_DLF);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLF, 0xFFFFFFFFu);
    uint32_t reg = ops->uart_read32(ops->ctx, XR_DW_UART_DLF);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLF, old_dlf);
    if (reg == 0u || reg == 0xFFFFFFFFu) {
        return XR_BT_DWUART3_DLF_BITS;
    }
    uint32_t bits = 0u;
    while (reg != 0u && bits < 8u) {
        reg >>= 1u;
        bits++;
    }
    return (bits >= 1u && bits <= 8u) ? bits : XR_BT_DWUART3_DLF_BITS;
}

/*
 * Generalized fractional baud divisor matching xring_uart.c:dwuart_get_divisor()
 * for any probed DLF width (1..8 bits, typically 4 or 6 bits on Synopsys DW UART).
 */
static inline bool xr_bt_uart_calc_divisor_ex(uint32_t clk_hz,
                                              uint32_t baud,
                                              uint32_t dlf_bits,
                                              XrBtUartDivisor *out)
{
    if (!out || clk_hz == 0u || baud == 0u || dlf_bits < 1u || dlf_bits > 8u) {
        return false;
    }
    uint64_t base_baud = (uint64_t)baud * 16u;
    uint64_t quot      = (uint64_t)clk_hz / base_baud;
    uint64_t rem       = (uint64_t)clk_hz % base_baud;
    uint64_t scale     = 1ULL << dlf_bits;
    uint64_t dlf       = ((rem * scale) + (base_baud / 2u)) / base_baud;
    if (dlf >= scale) {
        quot++;
        dlf = 0u;
    }
    if (quot == 0u || quot > 0xFFFFu) {
        return false;
    }
    uint64_t denom = (quot << dlf_bits) + dlf;
    if (denom == 0u) {
        return false;
    }
    uint64_t num = ((uint64_t)clk_hz * scale) / 16u;
    out->quot        = (uint32_t)quot;
    out->dlf         = (uint32_t)dlf;
    out->actual_baud = (uint32_t)((num + (denom / 2u)) / denom);
    return true;
}

static inline bool xr_bt_uart_calc_divisor(uint32_t clk_hz,
                                           uint32_t baud,
                                           XrBtUartDivisor *out)
{
    return xr_bt_uart_calc_divisor_ex(clk_hz, baud, XR_BT_DWUART3_DLF_BITS, out);
}

/*
 * Compute actual live dwuart3 input clock from PERI_CRG_CLKDIV3 (0x020C)
 * matching xr-clk-divider.c:xr_divider_recalc_rate() (DIV_ROUND_UP_ULL):
 *   clk_uart_ini = DIV_ROUND_UP(1671168000, (clkdiv3 & 0x3F) + 1)
 */
static inline uint32_t xr_bt_uart_calc_clk_hz(uint32_t clkdiv3)
{
    uint32_t div = (clkdiv3 & XR_PERI_CRG_CLKDIV3_DIV_MASK) + 1u;
    return (uint32_t)(((uint64_t)XR_BT_GPLL_HZ + (uint64_t)(div - 1u)) / (uint64_t)div);
}

static inline int xr_bt_uart_enable_clk_rst_ex(const XrBtUartHwOps *ops,
                                               uint32_t *actual_clk_hz_out,
                                               uint32_t *clkdiv3_before_out,
                                               uint32_t *clkdiv3_after_out)
{
    if (!ops || !ops->crg_read32 || !ops->crg_write32) {
        return XR_BT_ERR_ARG;
    }
    if (!xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_RO) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_W1S) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_W1C) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_RST2_RO) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKDIV3) ||
        !xr_bt_offset_is_non_secure(XR_PERI_CRG_PERISTAT0)) {
        return XR_BT_ERR_SEC_FENCE;
    }

    /* 1. Snapshot PERI_CRG_CLKDIV3 & ungate parent clk_uart_sc_gt (bit 12, hiword bit 28) */
    uint32_t div_before = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKDIV3);
    if (clkdiv3_before_out) {
        *clkdiv3_before_out = div_before;
    }
    ops->crg_write32(ops->ctx, XR_PERI_CRG_CLKDIV3,
                     XR_PERI_CRG_CLKDIV3_SC_GT_WMASK | XR_PERI_CRG_CLKDIV3_SC_GT_UART);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 5u);
    }

    /* 2. Ensure DIV_CLK_UART == 6 (1671.168 MHz / 7 = 238,738,286 Hz, hiword-masked [5:0]) */
    uint32_t div_now = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKDIV3);
    if ((div_now & XR_PERI_CRG_CLKDIV3_DIV_MASK) != XR_PERI_CRG_CLKDIV3_TARGET_DIV) {
        ops->crg_write32(ops->ctx, XR_PERI_CRG_CLKDIV3,
                         XR_PERI_CRG_CLKDIV3_DIV_WMASK | XR_PERI_CRG_CLKDIV3_TARGET_DIV);
        for (uint32_t i = 0u; i < 100u; ++i) {
            uint32_t st0 = ops->crg_read32(ops->ctx, XR_PERI_CRG_PERISTAT0);
            if ((st0 & XR_PERI_CRG_PERISTAT0_UART_DONE) != 0u) {
                break;
            }
            if (ops->delay_us) {
                ops->delay_us(ops->ctx, 10u);
            }
        }
        div_now = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKDIV3);
    }
    if (clkdiv3_after_out) {
        *clkdiv3_after_out = div_now;
    }
    if ((div_now & XR_PERI_CRG_CLKDIV3_SC_GT_UART) == 0u) {
        return XR_BT_ERR_CLK_RST;
    }
    if (actual_clk_hz_out) {
        *actual_clk_hz_out = xr_bt_uart_calc_clk_hz(div_now);
    }

    /* 3. Ungate pclk_uart3_abrg (bit 18) & clk_uart3 (bit 20) */
    ops->crg_write32(ops->ctx, XR_PERI_CRG_CLKGT1_W1S, XR_PERI_CRG_UART3_CLK_MASK);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 10u);
    }
    uint32_t clk_ro = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKGT1_RO);
    if ((clk_ro & XR_PERI_CRG_UART3_CLK_MASK) != XR_PERI_CRG_UART3_CLK_MASK) {
        return XR_BT_ERR_CLK_RST;
    }

    /* 4. Clean reset pulse on IP_RST_UART3_N (bit 21): assert W1C -> deassert W1S */
    ops->crg_write32(ops->ctx, XR_PERI_CRG_RST2_W1C, XR_PERI_CRG_RST2_UART3_N);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 10u);
    }
    ops->crg_write32(ops->ctx, XR_PERI_CRG_RST2_W1S, XR_PERI_CRG_RST2_UART3_N);
    if (ops->delay_us) {
        ops->delay_us(ops->ctx, 10u);
    }
    uint32_t rst_ro = ops->crg_read32(ops->ctx, XR_PERI_CRG_RST2_RO);
    if ((rst_ro & XR_PERI_CRG_RST2_UART3_N) == 0u) {
        return XR_BT_ERR_CLK_RST;
    }
    return XR_BT_OK;
}

static inline int xr_bt_uart_enable_clk_rst(const XrBtUartHwOps *ops)
{
    return xr_bt_uart_enable_clk_rst_ex(ops, NULL, NULL, NULL);
}

static inline int xr_bt_uart_set_pad(const XrBtUartHwOps *ops,
                                     uint32_t iom_off,
                                     uint32_t ioc_off,
                                     uint32_t mux_func,
                                     uint32_t pull_bits)
{
    if (!ops || !ops->iom_read32 || !ops->iom_write32 ||
        !ops->ioc_read32 || !ops->ioc_write32) {
        return XR_BT_ERR_ARG;
    }
    if (!xr_bt_offset_is_non_secure(iom_off) || !xr_bt_offset_is_non_secure(ioc_off)) {
        return XR_BT_ERR_SEC_FENCE;
    }
    uint32_t ioc = ops->ioc_read32(ops->ctx, ioc_off);
    ioc &= ~(XR_IOC_PULL_MASK | XR_IOC_DS_MASK | XR_IOC_ST_MASK | XR_IOC_SL_MASK);
    ioc |= (pull_bits & XR_IOC_PULL_MASK) | XR_IOC_DS_1;
    ops->ioc_write32(ops->ctx, ioc_off, ioc);

    uint32_t iom = ops->iom_read32(ops->ctx, iom_off);
    iom &= ~XR_IOM_MUX_MASK;
    iom |= (mux_func & XR_IOM_MUX_MASK);
    ops->iom_write32(ops->ctx, iom_off, iom);
    return XR_BT_OK;
}

/*
 * PAD_GPIO_084 (BT_FIND_MY_PHONE / PowerOffBLE exit pulse):
 * Exact Android franklin1_o81a_pad_bt_overlay.dtsi + btmtk_proj_sp.c:L1634-1637:
 *   PERI_IOM+0x74 = GPIO(0), PERIR_IOC+0x08 = bias-disable + DS1 (0x10),
 *   dw_gpio3 bit 3: HIGH -> 5 ms -> LOW -> 5 ms.
 */
static inline int xr_bt_pulse_find_my_phone(const XrBtUartHwOps *uart_ops,
                                            const XrConnv3HwOps *gpio_ops,
                                            uint8_t *pulsed_out)
{
    if (pulsed_out) *pulsed_out = 0u;
    if (!uart_ops || !gpio_ops || !gpio_ops->gpio_write) {
        return XR_BT_ERR_ARG;
    }
    int rc = xr_bt_uart_set_pad(uart_ops, XR_PERI_IOM_GPIO084_OFF, XR_PERIR_IOC_GPIO084_OFF,
                                XR_MUX_FUNC_GPIO, XR_IOC_PULL_NONE);
    if (rc != XR_BT_OK) {
        return rc;
    }
    if (!gpio_ops->gpio_write(gpio_ops->ctx, XR_PAD_GPIO_BT_FMD, true)) {
        return XR_BT_OK; /* Optional on legacy mocks without dw_gpio3 */
    }
    if (uart_ops->sleep_ms) {
        uart_ops->sleep_ms(uart_ops->ctx, 5u);
    } else if (uart_ops->delay_us) {
        uart_ops->delay_us(uart_ops->ctx, 5000u);
    }
    if (gpio_ops->gpio_write(gpio_ops->ctx, XR_PAD_GPIO_BT_FMD, false)) {
        if (pulsed_out) *pulsed_out = 1u;
    }
    if (uart_ops->sleep_ms) {
        uart_ops->sleep_ms(uart_ops->ctx, 5u);
    } else if (uart_ops->delay_us) {
        uart_ops->delay_us(uart_ops->ctx, 5000u);
    }
    return XR_BT_OK;
}

/*
 * Split 2-phase UART3_4 pinmux matching Android btmtktty.c (L1019-L1035):
 *   Phase 1 (AFTER dwuart3 115200/MCR.RTS=1 setup, BEFORE BT_RST high):
 *     - PAD_GPIO_114 (BT_RST): GPIO func, no-pull
 *     - PAD_GPIO_128 (TXD):    UART3_4, no-pull (idle-HIGH driven by dwuart3!)
 *     - PAD_GPIO_130 (CTS):    UART3_4, pull-down
 *     - PAD_GPIO_131 (RTS):    UART3_4, no-pull (RTS_N=LOW driven by dwuart3 MCR.RTS=1!)
 *     - PAD_GPIO_129 (RXD):    GPIO func, pull-down (uart3_4_rxd_init — prevents back-power!)
 *   Phase 2 (150 ms AFTER BT_RST high):
 *     - PAD_GPIO_129 (RXD):    UART3_4, pull-up (uart3_4_rxd_default)
 */
static inline int xr_bt_uart_configure_pins_phase1(const XrBtUartHwOps *ops)
{
    int rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO114_OFF, XR_PERIR_IOC_GPIO114_OFF,
                                XR_MUX_FUNC_GPIO, XR_IOC_PULL_NONE);
    if (rc != XR_BT_OK) return rc;
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO128_OFF, XR_PERIR_IOC_GPIO128_OFF,
                            XR_MUX_FUNC_UART3_4, XR_IOC_PULL_NONE);
    if (rc != XR_BT_OK) return rc;
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO129_OFF, XR_PERIR_IOC_GPIO129_OFF,
                            XR_MUX_FUNC_GPIO, XR_IOC_PULL_DOWN);
    if (rc != XR_BT_OK) return rc;
    rc = xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO130_OFF, XR_PERIR_IOC_GPIO130_OFF,
                            XR_MUX_FUNC_UART3_4, XR_IOC_PULL_DOWN);
    if (rc != XR_BT_OK) return rc;
    return xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO131_OFF, XR_PERIR_IOC_GPIO131_OFF,
                              XR_MUX_FUNC_UART3_4, XR_IOC_PULL_NONE);
}

static inline int xr_bt_uart_configure_pins_phase2_rxd(const XrBtUartHwOps *ops)
{
    return xr_bt_uart_set_pad(ops, XR_PERI_IOM_GPIO129_OFF, XR_PERIR_IOC_GPIO129_OFF,
                              XR_MUX_FUNC_UART3_4, XR_IOC_PULL_UP);
}

static inline int xr_bt_uart_write_lcr_retry(const XrBtUartHwOps *ops, uint32_t lcr)
{
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        ops->uart_write32(ops->ctx, XR_DW_UART_LCR, lcr);
        uint32_t cur = ops->uart_read32(ops->ctx, XR_DW_UART_LCR) & 0xFFu;
        if (cur == (lcr & 0xFFu)) {
            return XR_BT_OK;
        }
        (void)ops->uart_read32(ops->ctx, XR_DW_UART_USR);
        /* Match xring_uart.c:xr_uart_force_idle() when DW UART reports LCR busy */
        if (tries >= 2u) {
            ops->uart_write32(ops->ctx, XR_DW_UART_FCR, XR_DW_FCR_ENABLE_FIFO);
            ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                              XR_DW_FCR_ENABLE_FIFO | XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);
            ops->uart_write32(ops->ctx, XR_DW_UART_FCR, 0u);
            (void)ops->uart_read32(ops->ctx, XR_DW_UART_RBR);
        }
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 5u);
        }
    }
    return XR_BT_ERR_LCR_BUSY;
}

static inline int xr_bt_uart_set_baud_ex(const XrBtUartHwOps *ops,
                                         uint32_t clk_hz,
                                         uint32_t baud,
                                         uint32_t dlf_bits,
                                         bool hw_fc)
{
    if (!ops || !ops->uart_read32 || !ops->uart_write32) {
        return XR_BT_ERR_ARG;
    }
    XrBtUartDivisor div;
    if (!xr_bt_uart_calc_divisor_ex(clk_hz, baud, dlf_bits, &div)) {
        return XR_BT_ERR_BAUD;
    }

    /* Disable UART interrupts while reconfiguring divisor */
    ops->uart_write32(ops->ctx, XR_DW_UART_IER, 0u);

    /* Wait bounded for TX shift register idle & USR not busy */
    for (uint32_t i = 0u; i < 200u; ++i) {
        uint32_t usr = ops->uart_read32(ops->ctx, XR_DW_UART_USR);
        if ((usr & XR_DW_USR_BUSY) == 0u) {
            break;
        }
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 5u);
        }
    }

    int rc = xr_bt_uart_write_lcr_retry(ops, XR_DW_LCR_8N1 | XR_DW_LCR_DLAB);
    if (rc != XR_BT_OK) {
        return rc;
    }
    uint32_t dlf_mask = (1u << dlf_bits) - 1u;
    ops->uart_write32(ops->ctx, XR_DW_UART_DLL, div.quot & 0xFFu);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLH, (div.quot >> 8u) & 0xFFu);
    ops->uart_write32(ops->ctx, XR_DW_UART_DLF, div.dlf & dlf_mask);

    rc = xr_bt_uart_write_lcr_retry(ops, XR_DW_LCR_8N1);
    if (rc != XR_BT_OK) {
        return rc;
    }
    ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                      XR_DW_FCR_DEFAULT | XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);
    /* Match xring_uart.c:xr_uart_startup(): MCR = DTR|RTS|OUT2 (RTS_N = LOW) + optional AFCE */
    ops->uart_write32(ops->ctx, XR_DW_UART_MCR,
                      XR_DW_MCR_BASE | (hw_fc ? XR_DW_MCR_AFCE : 0u));
    return XR_BT_OK;
}

static inline int xr_bt_uart_set_baud(const XrBtUartHwOps *ops,
                                      uint32_t clk_hz,
                                      uint32_t baud,
                                      bool hw_fc)
{
    return xr_bt_uart_set_baud_ex(ops, clk_hz, baud, XR_BT_DWUART3_DLF_BITS, hw_fc);
}

static inline void xr_bt_uart_drain_rx(const XrBtUartHwOps *ops, uint32_t max_bytes)
{
    if (!ops || !ops->uart_read32) {
        return;
    }
    for (uint32_t i = 0u; i < max_bytes; ++i) {
        uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu || (lsr & XR_DW_LSR_DR) == 0u) {
            break;
        }
        (void)ops->uart_read32(ops->ctx, XR_DW_UART_RBR);
    }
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

static inline int xr_bt_uart_tx_flush(const XrBtUartHwOps *ops, uint32_t max_spins)
{
    if (!ops || !ops->uart_read32) {
        return XR_BT_ERR_ARG;
    }
    for (uint32_t s = 0u; s < max_spins; ++s) {
        uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu) {
            return XR_BT_ERR_DEAD_BUS;
        }
        if ((lsr & XR_DW_LSR_TEMT) != 0u) {
            return XR_BT_OK;
        }
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 5u);
        }
    }
    return XR_BT_ERR_TX_TIMEOUT;
}

/*
 * Bounded polled RX of `want` bytes with full wire-level noise & LSR error tracking.
 * Records:
 *   - `got_out`        : non-noise payload bytes collected
 *   - `noise_00_out`   : count of stripped 0x00 bytes (break / framing null)
 *   - `noise_ff_out`   : count of stripped 0xFF bytes (MT6639 sleeper / wakeup)
 *   - `lsr_err_or_out` : bitwise OR of all LSR error bits (OE|PE|FE|BI) observed
 *   - `raw_sample`     : first up to `raw_cap` raw bytes read off RBR (including 0x00/0xFF!)
 */
static inline int xr_bt_uart_rx_poll_exact_diag(const XrBtUartHwOps *ops,
                                                uint8_t *buf,
                                                size_t want,
                                                uint32_t timeout_ms,
                                                bool strip_leading_noise,
                                                size_t *got_out,
                                                uint32_t *noise_00_out,
                                                uint32_t *noise_ff_out,
                                                uint32_t *lsr_err_or_out,
                                                uint8_t *raw_sample,
                                                uint8_t *raw_len_inout,
                                                size_t raw_cap)
{
    if (!ops || !ops->uart_read32 || (!buf && want > 0u)) {
        return XR_BT_ERR_ARG;
    }
    size_t got = 0u;
    uint32_t max_iters = (timeout_ms == 0u) ? 1u : (timeout_ms * 50u);
    uint32_t idle_iters = 0u;

    while (got < want && idle_iters < max_iters) {
        uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu) {
            if (got_out) *got_out = got;
            return XR_BT_ERR_DEAD_BUS;
        }
        if ((lsr & XR_DW_LSR_ERR_MASK) != 0u && lsr_err_or_out) {
            *lsr_err_or_out |= (lsr & XR_DW_LSR_ERR_MASK);
        }
        if ((lsr & XR_DW_LSR_DR) != 0u) {
            uint8_t b = (uint8_t)(ops->uart_read32(ops->ctx, XR_DW_UART_RBR) & 0xFFu);
            if (raw_sample && raw_len_inout && (size_t)(*raw_len_inout) < raw_cap) {
                raw_sample[*raw_len_inout] = b;
                (*raw_len_inout)++;
            }
            if (strip_leading_noise && got == 0u && (b == 0xFFu || b == 0x00u)) {
                if (b == 0x00u && noise_00_out) (*noise_00_out)++;
                if (b == 0xFFu && noise_ff_out) (*noise_ff_out)++;
                idle_iters = 0u;
                continue;
            }
            buf[got++] = b;
            idle_iters = 0u;
            continue;
        }
        idle_iters++;
        if (ops->delay_us) {
            ops->delay_us(ops->ctx, 20u);
        }
    }
    if (got_out) *got_out = got;
    return (got == want) ? (int)got : XR_BT_ERR_RX_TIMEOUT;
}

static inline int xr_bt_uart_rx_poll_exact_ex(const XrBtUartHwOps *ops,
                                              uint8_t *buf,
                                              size_t want,
                                              uint32_t timeout_ms,
                                              bool strip_leading_noise,
                                              size_t *got_out)
{
    return xr_bt_uart_rx_poll_exact_diag(ops, buf, want, timeout_ms, strip_leading_noise,
                                         got_out, NULL, NULL, NULL, NULL, NULL, 0u);
}

static inline int xr_bt_uart_rx_poll_exact(const XrBtUartHwOps *ops,
                                           uint8_t *buf,
                                           size_t want,
                                           uint32_t timeout_ms,
                                           bool strip_leading_noise)
{
    return xr_bt_uart_rx_poll_exact_diag(ops, buf, want, timeout_ms, strip_leading_noise,
                                         NULL, NULL, NULL, NULL, NULL, NULL, 0u);
}

/*
 * Self-Measuring 33-Byte DW_apb_uart Internal Loopback Clock Calibration Probe:
 *   - Runs with MCR.LOOP=1 (external TXD held idle-HIGH, RXD disconnected ->
 *     0 bytes emitted onto MT6639 wire!).
 *   - Pushes 33 bytes into the 64-byte TX FIFO back-to-back and times t1 - t0
 *     between RX byte 0 and RX byte 32 (EXACTLY 32 * 10 = 320 UART bit-times!).
 *   - From dt_us and the programmed (quot, dlf, dlf_bits), computes exact
 *     physical baud rate & true physical dwuart3 clock frequency (`meas_clk_hz`)!
 *   - Always restores non-loopback MCR (with DTR|RTS|OUT2) & default FCR!
 */
static inline int xr_bt_uart_timed_loopback_probe(const XrBtUartHwOps *ops,
                                                  uint32_t programmed_clk_hz,
                                                  uint32_t target_baud,
                                                  uint32_t dlf_bits,
                                                  uint32_t *out_dt_us,
                                                  uint32_t *out_meas_baud,
                                                  uint32_t *out_meas_clk_hz)
{
    if (!ops || !ops->uart_read32 || !ops->uart_write32) {
        return XR_BT_ERR_ARG;
    }
    if (out_dt_us)       *out_dt_us       = 0u;
    if (out_meas_baud)   *out_meas_baud   = 0u;
    if (out_meas_clk_hz) *out_meas_clk_hz = 0u;

    uint8_t pat[XR_BT_LB_BURST_LEN];
    for (uint32_t i = 0u; i < XR_BT_LB_BURST_LEN; ++i) {
        pat[i] = (uint8_t)((0x55u + (i * 0x1Du)) & 0xFFu);
    }

    uint32_t saved_mcr = ops->uart_read32(ops->ctx, XR_DW_UART_MCR) & 0xFFu;
    ops->uart_write32(ops->ctx, XR_DW_UART_MCR, XR_DW_MCR_LOOP | XR_DW_MCR_BASE);
    /* Enable FIFO with 1-byte RX trigger so LSR.DR fires immediately on byte 0 and byte 32 */
    ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                      XR_DW_FCR_ENABLE_FIFO | XR_DW_FCR_R_TRIG_1BYTE |
                      XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);
    xr_bt_uart_drain_rx(ops, 64u);

    /*
     * Interleaved full-duplex loopback streaming:
     *   - Keeps 1..4 bytes in flight in the TX FIFO (via USR.TFNF or LSR.THRE)
     *     so the TX shift register runs 100% back-to-back with ZERO inter-byte
     *     idle gaps AND ZERO risk of RX FIFO overflow on any FIFO depth (16/32/64B),
     *     even with IER.PTIME=0 where LSR.THRE only asserts when TX FIFO is empty!
     *   - Drains RX immediately as each byte arrives (LSR.DR=1), stamping t0 on
     *     byte 0 and t1 on byte 32 -> (t1 - t0) is EXACTLY 320 UART bit-times!
     */
    uint32_t tx_idx = 0u;
    uint32_t rx_idx = 0u;
    uint32_t idle   = 0u;
    uint64_t t0 = 0u, t1 = 0u;
    int rc = XR_BT_OK;

    while (rx_idx < XR_BT_LB_BURST_LEN && idle < 500000u) {
        bool progress = false;

        /* 1. Drain RX first so t0 / t1 capture exact serialization arrival time */
        uint32_t lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu) {
            rc = XR_BT_ERR_DEAD_BUS;
            break;
        }
        if ((lsr & XR_DW_LSR_DR) != 0u) {
            uint8_t b = (uint8_t)(ops->uart_read32(ops->ctx, XR_DW_UART_RBR) & 0xFFu);
            uint64_t now = ops->now_us ? ops->now_us(ops->ctx) : 0u;
            if (rx_idx == 0u) {
                t0 = now;
            }
            if (rx_idx == XR_BT_LB_BURST_LEN - 1u) {
                t1 = now;
            }
            if (b != pat[rx_idx]) {
                rc = XR_BT_ERR_LOOPBACK;
                break;
            }
            rx_idx++;
            progress = true;
            idle = 0u;
        }

        /* 2. Feed TX pipeline (keep <= 4 bytes in flight so TX stays saturated & RX never overruns) */
        if (tx_idx < XR_BT_LB_BURST_LEN && (tx_idx - rx_idx) < 4u) {
            uint32_t usr = ops->uart_read32(ops->ctx, XR_DW_UART_USR);
            if (((lsr & XR_DW_LSR_THRE) != 0u) || ((usr & XR_DW_USR_TFNF) != 0u)) {
                ops->uart_write32(ops->ctx, XR_DW_UART_THR, (uint32_t)pat[tx_idx]);
                tx_idx++;
                progress = true;
                idle = 0u;
            }
        }

        if (!progress) {
            idle++;
            if (ops->delay_us) {
                ops->delay_us(ops->ctx, 1u);
            }
        }
    }
    if (rc == XR_BT_OK && (tx_idx != XR_BT_LB_BURST_LEN || rx_idx != XR_BT_LB_BURST_LEN)) {
        rc = XR_BT_ERR_LOOPBACK;
    }

    /* Wait for TX shift register idle before dropping loopback so 0 glitch hits wire */
    (void)xr_bt_uart_tx_flush(ops, 10000u);

    /* Always restore non-loopback MCR (with DTR|RTS|OUT2) & default FCR */
    ops->uart_write32(ops->ctx, XR_DW_UART_MCR,
                      (saved_mcr & ~XR_DW_MCR_LOOP) | XR_DW_MCR_BASE);
    ops->uart_write32(ops->ctx, XR_DW_UART_FCR,
                      XR_DW_FCR_DEFAULT | XR_DW_FCR_CLEAR_RCVR | XR_DW_FCR_CLEAR_XMIT);
    xr_bt_uart_drain_rx(ops, 64u);

    if (rc == XR_BT_OK && ops->now_us && t1 > t0) {
        uint64_t dt = t1 - t0;
        if (out_dt_us) {
            *out_dt_us = (dt > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)dt;
        }
        if (dt >= 50ULL) {
            uint64_t meas_baud = ((uint64_t)XR_BT_LB_MEAS_BITS * 1000000ULL + (dt / 2ULL)) / dt;
            if (out_meas_baud) {
                *out_meas_baud = (meas_baud > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)meas_baud;
            }
            XrBtUartDivisor div;
            if (xr_bt_uart_calc_divisor_ex(programmed_clk_hz, target_baud, dlf_bits, &div)) {
                uint64_t denom = ((uint64_t)div.quot << dlf_bits) + (uint64_t)div.dlf;
                uint64_t half  = 1ULL << (dlf_bits - 1u);
                uint64_t meas_clk = ((meas_baud * 16ULL * denom) + half) >> dlf_bits;
                if (out_meas_clk_hz) {
                    *out_meas_clk_hz = (meas_clk > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)meas_clk;
                }
            }
        }
    }
    return rc;
}

static inline int xr_bt_uart_loopback_probe(const XrBtUartHwOps *ops)
{
    return xr_bt_uart_timed_loopback_probe(ops, XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT,
                                           XR_BT_DWUART3_DLF_BITS, NULL, NULL, NULL);
}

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
        if (stats) stats->rx_timeout_war_clears++;
        return 0;
    }

    int count = 0;
    for (uint32_t guard = 0u; guard < 128u; ++guard) {
        if ((lsr & XR_DW_LSR_DR) == 0u) {
            break;
        }
        uint8_t b = (uint8_t)(ops->uart_read32(ops->ctx, XR_DW_UART_RBR) & 0xFFu);
        if (rx_out && (size_t)count < rx_cap) {
            rx_out[count] = b;
        }
        count++;
        if (stats) stats->rx_bytes++;
        lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        if (lsr == 0xFFu) {
            if (stats) stats->dead_bus_aborts++;
            return XR_BT_ERR_DEAD_BUS;
        }
    }
    return count;
}

/* ============================================================================
 * 5. Exact MT6639 WMT, Patch V2, CONNFEM (0x55) & HCI Encoders
 * ============================================================================ */

static inline int xr_mt6639_encode_wmt_getbaud(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[9] = {
        0x01u, 0x6Fu, 0xFCu, 0x05u, 0x01u, 0x04u, 0x01u, 0x00u, 0x02u
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

/* Exact 48-byte btmtk_uart_send_enable_ctxrtx() from btmtktty.c */
static inline int xr_mt6639_encode_wmt_enable_ctsrts(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[48] = {
        0x01u, 0x6Fu, 0xFCu, 0x2Cu, 0x01u, 0x08u, 0x28u, 0x00u,
        0x01u, 0x01u, 0x00u, 0x03u,
        0x10u, 0x00u, 0x09u, 0x80u, 0x02u, 0x00u, 0x00u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
        0x34u, 0x53u, 0x00u, 0x70u, 0x00u, 0x00u, 0x02u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
        0x44u, 0x53u, 0x00u, 0x70u, 0x00u, 0x00u, 0x04u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

/*
 * Exact 14-byte MT6639 WMT SETBAUD (for baud <= 12 Mbaud; btmtktty.c):
 *   [0..8]  = 01 6F FC 0A 01 04 06 00 01
 *   [9..11] = 24-bit LE baudrate (4M = 00 09 3D; 12M = 00 1B B7)
 *   [12]    = flowctrl: 0x40 = BT_HW_FC (CTS/RTS), 0x00 = none
 *   [13]    = (hub_en << 4) | ((!rhw_en) << 1) | ((!crc_en) << 0)
 *             Pre-DL (hub=0, rhw=0, crc=0) => 0x03
 *             Post-DL (hub=0, rhw=1, crc=0) => 0x01
 */
static inline int xr_mt6639_encode_wmt_setbaud(uint8_t *buf,
                                               size_t cap,
                                               uint32_t baud,
                                               bool hw_fc,
                                               bool hub_en,
                                               bool rhw_en,
                                               bool crc_en)
{
    if (!buf || cap < 14u) return XR_BT_ERR_BUF_SMALL;
    if (baud == 0u || baud > 0x00FFFFFFu) return XR_BT_ERR_BAUD;
    buf[0]  = 0x01u;
    buf[1]  = 0x6Fu;
    buf[2]  = 0xFCu;
    buf[3]  = 0x0Au;
    buf[4]  = 0x01u;
    buf[5]  = XR_MT6639_WMT_OP_BAUD;
    buf[6]  = 0x06u;
    buf[7]  = 0x00u;
    buf[8]  = 0x01u;
    buf[9]  = (uint8_t)(baud & 0xFFu);
    buf[10] = (uint8_t)((baud >> 8u) & 0xFFu);
    buf[11] = (uint8_t)((baud >> 16u) & 0xFFu);
    buf[12] = hw_fc ? 0x40u : 0x00u;
    buf[13] = (uint8_t)(((hub_en ? 1u : 0u) << 4u) |
                        ((rhw_en ? 0u : 1u) << 1u) |
                        (crc_en ? 0u : 1u));
    return 14;
}

static inline int xr_mt6639_encode_wmt_wakeup_fallback(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[10] = {
        0x01u, 0x6Fu, 0xFCu, 0x06u, 0x01u, 0x03u, 0x02u, 0x00u, 0x03u, 0x01u
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

static inline int xr_mt6639_encode_wmt_power_on(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[10] = {
        0x01u, 0x6Fu, 0xFCu, 0x06u, 0x01u, 0x06u, 0x02u, 0x00u, 0x00u, 0x01u
    };
    if (!buf || cap < sizeof(kCmd)) return XR_BT_ERR_BUF_SMALL;
    xr_bt_memcpy(buf, kCmd, sizeof(kCmd));
    return (int)sizeof(kCmd);
}

/* 62-byte Patch V2 Section DL Header (btmtk_main.c:L1934) */
static inline int xr_mt6639_encode_patch_v2_dl_hdr(uint8_t *buf,
                                                   size_t cap,
                                                   const uint8_t sec_spec_52b[52])
{
    if (!buf || !sec_spec_52b) return XR_BT_ERR_ARG;
    if (cap < XR_MT6639_PATCH_DL_HDR_LEN) return XR_BT_ERR_BUF_SMALL;
    static const uint8_t kHdr[10] = {
        0x01u, 0x6Fu, 0xFCu, 0x3Au, 0x01u, 0x01u, 0x36u, 0x00u, 0x00u, 0x01u
    };
    xr_bt_memcpy(buf, kHdr, sizeof(kHdr));
    xr_bt_memcpy(buf + 10u, sec_spec_52b, XR_MT6639_FW_SEC_SPEC_BYTES);
    return (int)XR_MT6639_PATCH_DL_HDR_LEN;
}

/* 10-byte PATCH_PHASE3 completion trailer after raw DMA section payload */
static inline int xr_mt6639_encode_patch_phase3(uint8_t *buf, size_t cap)
{
    static const uint8_t kCmd[10] = {
        0x02u, 0x6Fu, 0xFCu, 0x05u, 0x00u, 0x01u, 0x01u, 0x01u, 0x00u, 0x03u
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
    uint8_t  fe_main_bt_share_lp2g;
    uint8_t  fe_conn_spdt;
    uint8_t  fe_reserved;
} XrMt6639ConnfemConfig;

/* Exact O81A Xiaomi Pad 7S Pro qm42195_qm45197 CONNFEM table from running-fdt.dts */
static inline XrMt6639ConnfemConfig xr_mt6639_o81a_connfem_config(void)
{
    static const XrMt6639ConnfemPin kO81aPins[XR_O81A_CONNFEM_PIN_COUNT] = {
        {0x00u, 0x03u, 0x00u}, {0x01u, 0x02u, 0x00u}, {0x02u, 0x04u, 0x00u},
        {0x04u, 0x83u, 0x00u}, {0x05u, 0x82u, 0x00u}, {0x06u, 0x84u, 0x00u},
        {0x12u, 0x4Au, 0x00u}, {0x0Cu, 0x4Bu, 0x00u}, {0x14u, 0x4Cu, 0x00u},
        {0x0Eu, 0xCAu, 0x00u}, {0x0Fu, 0xCBu, 0x00u}, {0x10u, 0xCCu, 0x00u}
    };
    XrMt6639ConnfemConfig cfg;
    cfg.fem_id                = XR_O81A_CONNFEM_FEM_ID;
    cfg.bt_fem_id             = 0x00000000u;
    cfg.pins                  = kO81aPins;
    cfg.pin_count             = XR_O81A_CONNFEM_PIN_COUNT;
    cfg.bt_flag               = 0x03u; /* epa_elna */
    cfg.bt_vid                = 0x03u; /* qm42195 */
    cfg.bt_pid                = 0x01u; /* qm42195 */
    cfg.rxmode                = 0x00u;
    cfg.fe_ant_cnt            = 0x81u;
    cfg.fe_main_bt_share_lp2g = 0x80u;
    cfg.fe_conn_spdt          = 0x80u;
    cfg.fe_reserved           = 0x80u;
    return cfg;
}

static inline int xr_mt6639_encode_wmt_connfem(uint8_t *buf,
                                               size_t cap,
                                               const XrMt6639ConnfemConfig *cfg)
{
    if (!buf || !cfg) return XR_BT_ERR_ARG;
    if (cfg->bt_vid == 0u && cfg->bt_pid == 0u) return 0;
    if (cfg->pin_count > 0u && !cfg->pins) return XR_BT_ERR_ARG;
    if (cfg->pin_count > XR_MT6639_CONNFEM_MAX_PINS) return XR_BT_ERR_ARG;

    size_t cmd_len = (size_t)XR_MT6639_CONNFEM_BASE_LEN + 3u * (size_t)cfg->pin_count;
    size_t wmt_len = cmd_len - 8u;
    if (wmt_len > XR_MT6639_CONNFEM_MAX_WMT_LEN) return XR_BT_ERR_ARG;
    if (cap < cmd_len) return XR_BT_ERR_BUF_SMALL;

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

static inline int xr_bt_encode_hci_cmd0(uint8_t *buf, size_t cap, uint16_t opcode)
{
    if (!buf || cap < 4u) return XR_BT_ERR_BUF_SMALL;
    buf[0] = XR_H4_PKT_CMD;
    xr_bt_put_le16(buf + 1u, opcode);
    buf[3] = 0x00u;
    return 4;
}

/* ============================================================================
 * 6. MT6639 Patch V2 Little-Endian Firmware Parser
 * ============================================================================ */

typedef struct XrMt6639PatchSection {
    uint32_t sec_type;
    uint32_t file_offset;
    uint32_t sec_size;
    uint32_t dl_addr;
    uint32_t dl_size;
    uint32_t bin_type;       /* spec[4] — matched against bt_bin_type[6] */
    uint32_t dl_mode_crc;    /* spec[5] */
    uint32_t crc;            /* spec[6] */
    uint8_t  dma_flag;       /* spec[5] & 0xFF (1 = raw UART DMA) */
    uint8_t  bin_index;      /* (spec[5] >> 16) & 0xFF */
    uint8_t  raw_spec[XR_MT6639_FW_SEC_SPEC_BYTES];
} XrMt6639PatchSection;

typedef struct XrMt6639PatchImage {
    uint32_t section_num;
    XrMt6639PatchSection sections[XR_MT6639_FW_MAX_SECTIONS];
    uint32_t boot_section_count;
    uint32_t boot_total_bytes;
} XrMt6639PatchImage;

static inline int xr_mt6639_parse_patch_v2(const uint8_t *fw,
                                           size_t fw_len,
                                           XrMt6639PatchImage *out)
{
    if (!fw || !out) return XR_BT_ERR_ARG;
    xr_bt_memzero(out, sizeof(*out));

    if (fw_len < XR_MT6639_FW_SEC_MAP_OFF) {
        return XR_BT_ERR_FW_PARSE;
    }
    uint32_t sec_num = xr_bt_get_le32(fw + XR_MT6639_FW_HDR_SIZE + 12u);
    if (sec_num == 0u || sec_num > XR_MT6639_FW_MAX_SECTIONS) {
        return XR_BT_ERR_FW_PARSE;
    }
    size_t map_end = (size_t)XR_MT6639_FW_SEC_MAP_OFF + (size_t)sec_num * XR_MT6639_FW_SEC_MAP_SIZE;
    if (map_end > fw_len) {
        return XR_BT_ERR_FW_PARSE;
    }

    out->section_num = sec_num;
    for (uint32_t i = 0u; i < sec_num; ++i) {
        const uint8_t *ent = fw + XR_MT6639_FW_SEC_MAP_OFF + i * XR_MT6639_FW_SEC_MAP_SIZE;
        XrMt6639PatchSection *s = &out->sections[i];
        s->sec_type    = xr_bt_get_le32(ent + 0u);
        s->file_offset = xr_bt_get_le32(ent + 4u);
        s->sec_size    = xr_bt_get_le32(ent + 8u);
        xr_bt_memcpy(s->raw_spec, ent + 12u, XR_MT6639_FW_SEC_SPEC_BYTES);

        s->dl_addr     = xr_bt_get_le32(s->raw_spec + 0u);
        s->dl_size     = xr_bt_get_le32(s->raw_spec + 4u);
        s->bin_type    = xr_bt_get_le32(s->raw_spec + 16u); /* spec[4] */
        s->dl_mode_crc = xr_bt_get_le32(s->raw_spec + 20u); /* spec[5] */
        s->crc         = xr_bt_get_le32(s->raw_spec + 24u); /* spec[6] */
        s->dma_flag    = (uint8_t)(s->dl_mode_crc & 0xFFu);
        s->bin_index   = (uint8_t)((s->dl_mode_crc >> 16u) & 0xFFu);

        /* Strict bounds validation against overflow */
        if ((uint64_t)s->file_offset > (uint64_t)fw_len) {
            return XR_BT_ERR_FW_PARSE;
        }
        if ((uint64_t)s->dl_size > (uint64_t)fw_len - (uint64_t)s->file_offset) {
            return XR_BT_ERR_FW_PARSE;
        }
        if ((uint64_t)s->sec_size > (uint64_t)fw_len - (uint64_t)s->file_offset) {
            return XR_BT_ERR_FW_PARSE;
        }
        if (s->dl_size > 0u &&
            (s->bin_type == 0x00000000u || s->bin_type == 0x00000002u ||
             s->bin_type == 0x00000003u || s->bin_type == 0x00000080u ||
             s->bin_type == 0x00000090u || s->bin_type == 0x00010000u)) {
            out->boot_section_count++;
            out->boot_total_bytes += s->dl_size;
        }
    }
    return XR_BT_OK;
}

/* ============================================================================
 * 7. H4 Byte-Stream Reassembler & Darwin 24A446 UART.SK / VSC Helpers
 * ============================================================================ */

typedef struct XrBtH4Frame {
    uint8_t  pkt_type;
    uint16_t len;
    uint8_t  data[XR_BT_H4_MAX_FRAME];
} XrBtH4Frame;

typedef struct XrBtH4Parser {
    uint8_t  state; /* 0=wait type, 1=wait hdr, 2=wait payload */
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

/*
 * Feed 1 UART byte. Strips MT6639 0xFF/0x00 sleeper bytes at frame boundaries.
 * Returns 1 when a full frame is written to *out, 0 otherwise.
 */
static inline int xr_bt_h4_parser_feed(XrBtH4Parser *p, uint8_t b, XrBtH4Frame *out)
{
    if (!p || !out) return 0;

    if (p->state == 0u) {
        if (b == XR_H4_PKT_WAKEUP || b == XR_H4_PKT_ZERO) {
            p->noise_bytes_stripped++;
            return 0;
        }
        uint16_t hdr_need = 0u;
        if (b == XR_H4_PKT_EVT)      hdr_need = 3u;
        else if (b == XR_H4_PKT_ACL) hdr_need = 5u;
        else if (b == XR_H4_PKT_SCO) hdr_need = 4u;
        else if (b == XR_H4_PKT_ISO) hdr_need = 5u;
        else if (b == XR_H4_PKT_CMD) hdr_need = 4u;
        else {
            p->malformed_resets++;
            return 0;
        }
        p->pkt_type   = b;
        p->hdr_need   = hdr_need;
        p->total_need = hdr_need;
        p->pos        = 0u;
        p->buf[p->pos++] = b;
        p->state      = 1u;
        return 0;
    }

    if (p->pos >= XR_BT_H4_MAX_FRAME) {
        p->state = 0u;
        p->pos   = 0u;
        p->malformed_resets++;
        return 0;
    }
    p->buf[p->pos++] = b;

    if (p->state == 1u && p->pos == p->hdr_need) {
        uint16_t payload_len = 0u;
        if (p->pkt_type == XR_H4_PKT_EVT) {
            payload_len = p->buf[2];
        } else if (p->pkt_type == XR_H4_PKT_ACL) {
            payload_len = xr_bt_get_le16(&p->buf[3]);
        } else if (p->pkt_type == XR_H4_PKT_SCO || p->pkt_type == XR_H4_PKT_CMD) {
            payload_len = p->buf[3];
        } else if (p->pkt_type == XR_H4_PKT_ISO) {
            payload_len = (uint16_t)(xr_bt_get_le16(&p->buf[3]) & 0x3FFFu);
        }
        uint32_t total = (uint32_t)p->hdr_need + (uint32_t)payload_len;
        if (total > XR_BT_H4_MAX_FRAME) {
            p->state = 0u;
            p->pos   = 0u;
            p->malformed_resets++;
            return 0;
        }
        p->total_need = (uint16_t)total;
        p->state      = 2u;
    }

    if (p->state == 2u && p->pos == p->total_need) {
        out->pkt_type = p->pkt_type;
        out->len      = p->total_need;
        xr_bt_memcpy(out->data, p->buf, p->total_need);
        p->state = 0u;
        p->pos   = 0u;
        p->frames_completed++;
        return 1;
    }
    return 0;
}

typedef struct XrBtUartSkRingCfg {
    uint32_t slot_size;
    uint32_t rx_slots;
    uint32_t tx_slots;
} XrBtUartSkRingCfg;

/* Parse 24A446 bluetoothd setsockopt(0x800C5414) 12-byte ring geometry */
static inline bool xr_bt_parse_uart_sk_ring_opt(uint32_t optname,
                                                const uint8_t *data,
                                                size_t len,
                                                XrBtUartSkRingCfg *out)
{
    if (!data || !out || optname != XR_DARWIN_UARTSK_OPT_SET_RING || len != 12u) {
        return false;
    }
    uint32_t slot_sz = xr_bt_get_le32(data + 0u);
    uint32_t rx_sl   = xr_bt_get_le32(data + 4u);
    uint32_t tx_sl   = xr_bt_get_le32(data + 8u);
    if (slot_sz < 64u || slot_sz > 4096u || rx_sl == 0u || tx_sl == 0u ||
        rx_sl > 1024u || tx_sl > 1024u) {
        return false;
    }
    out->slot_size = slot_sz;
    out->rx_slots  = rx_sl;
    out->tx_slots  = tx_sl;
    return true;
}

/*
 * Slice 2A helper: rewrite HCI_Read_Local_Version_Information (0x1001)
 * manufacturer field from MediaTek (0x0046) to Broadcom (0x000F) so unpatched
 * stock 24A446 bluetoothd stays on its Broadcom code path without rejecting 0x0046.
 */
static inline bool xr_bt_rewrite_local_version_mfr(uint8_t *evt,
                                                   size_t len,
                                                   uint16_t target_mfr)
{
    if (!evt || len < 15u) return false;
    if (evt[0] != XR_H4_PKT_EVT || evt[1] != 0x0Eu || evt[2] < 12u) return false;
    if (xr_bt_get_le16(evt + 4u) != XR_HCI_OP_READ_LOCAL_VER) return false;
    if (evt[6] != 0x00u) return false;
    xr_bt_put_le16(evt + 11u, target_mfr);
    return true;
}

/* ============================================================================
 * 8. Full Slice 1 MT6639 End-to-End Hardware Bring-Up Engine
 * ============================================================================ */

typedef struct XrBtBringupTelemetry {
    uint32_t stage;
    int32_t  last_error;
    uint32_t active_baud;
    uint32_t fw_total_bytes;
    uint32_t fw_sections_done;
    uint32_t fw_sections_skipped;
    uint32_t fw_payload_sent;
    uint32_t connfem_sent;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint8_t  hci_ver;
    uint16_t hci_rev;
    uint8_t  lmp_ver;
    uint16_t lmp_mfr;
    uint16_t lmp_subver;
    uint8_t  bd_addr[6];
    bool     bd_addr_valid;
    bool     wifi_safe;

    /* bt@2.2 + bt@2.3 live silicon diagnostics (CRG / IOM / IOC / UART3 / GPIO / BAR0 RO) */
    uint32_t uart_clk_hz;
    uint32_t dlf_bits;
    uint32_t lb_dt_us;
    uint32_t lb_meas_baud;
    uint32_t lb_meas_clk_hz;
    uint8_t  clk_calibrated;
    uint8_t  fmd_pulsed;
    uint8_t  loopback_ok;
    uint8_t  last_rx_sample_len;
    uint8_t  last_rx_sample[16];
    uint8_t  raw_rx_len;
    uint8_t  raw_rx_sample[16];
    uint32_t rx_noise_00;
    uint32_t rx_noise_ff;
    uint32_t lsr_err_or;

    uint32_t clkdiv3_before;
    uint32_t clkdiv3_after;
    uint32_t clkgt1_ro;
    uint32_t rst2_ro;
    uint32_t uart_ucv;
    uint32_t uart_cpr;
    uint32_t uart_lcr;
    uint32_t uart_mcr;
    uint32_t uart_lsr;
    uint32_t uart_msr;
    uint32_t uart_usr;
    uint32_t uart_tfl;
    uint32_t uart_rfl;
    uint32_t iom_snap[5]; /* GPIO 114, 128, 129, 130, 131 */
    uint32_t ioc_snap[5]; /* GPIO 114, 128, 129, 130, 131 */
    uint32_t gpio3_ver;
    uint32_t gpio3_ddr;
    uint32_t gpio3_ext;
    uint32_t gpio4_ver;
    uint32_t gpio4_ddr;
    uint32_t gpio4_ext;
    uint32_t gpio0_ext;        /* LPIS dw_gpio0 (bit 3 = MT6376_FAULTB, RO) */
    uint32_t gpio1_ext;        /* LPIS dw_gpio1 (bits 3/4=UART1_4, bit 5=BT_WAKE_AP, RO) */
    uint32_t pctrl_uart3_dbg;  /* ACPU_PCTRL + 0x10C0 (RO) */

    /* Read-only static MT6639 BAR0 diagnostics (populated ONLY when pcie_stage>=7, 0 remap!) */
    uint32_t mt_conn_ver;      /* 0x7C011000 (BAR0 + 0x101000) */
    uint32_t mt_pwr_pre;       /* 0x7C060A10 (BAR0 + 0x0E0A10) before BT_RST */
    uint32_t mt_pwr_post;      /* 0x7C060A10 (BAR0 + 0x0E0A10) after BT_RST / RGU */
    uint32_t mt_bgf_pre;       /* 0x7C000020 (BAR0 + 0x0F0020) before BT_RST */
    uint32_t mt_bgf_post;      /* 0x7C000020 (BAR0 + 0x0F0020) after BT_RST / RGU */
    uint32_t mt_din_pre;       /* 0x70005200 (BAR0 + 0x1E5200) before BT_RST */
    uint32_t mt_din_post;      /* 0x70005200 (BAR0 + 0x1E5200) after BT_RST / RGU */
    uint32_t mt_strap;         /* 0x7C060A00 (BAR0 + 0x0E0A00) */
    uint32_t mt_vlp;           /* 0x70007204 (BAR0 + 0x1E7204) */
    uint32_t mt_bt_off;        /* 0x70025414 (BAR0 + 0x1F5414) */

    /* bt@2.4/v2.5 expanded RO static-BAR0 X-Ray + guarded 0x70028610 RGU recovery telemetry */
    uint8_t  mt_rgu_kick_allowed;
    uint8_t  mt_rgu_fastpath;  /* 1=cold-boot fast-path pulsed 0x70028610 before Attempt 1 (bit 7 was 0) */
    uint8_t  mt_rgu_kicked;
    uint8_t  mt_rgu_pad_retry;
    uint8_t  mt_rgu_woke_chip; /* 0=no/n/a, 1=Attempt2a RGU pulse, 2=Attempt2b PAD_BT_RST, 3=Fast-Path */
    uint32_t mt_rgu_wf;        /* 0x70028600 (RO compare ONLY!) */
    uint32_t mt_rgu_bt_pre;    /* 0x70028610 before RGU kick */
    uint32_t mt_rgu_bt_post;   /* 0x70028610 after RGU kick */
    uint32_t mt_slp_prot_rdy;  /* 0x70028730 (RO) */
    uint32_t mt_wf_pwr_ctl;    /* 0x7C000010 (RO compare vs 0x7C000020 0xFEE1C001) */
    uint32_t mt_bgf_cpu_rst;   /* 0x7C000124 (RO) */
    uint32_t mt_bgf_sw_rst;    /* 0x7C000144 (RO) */
    uint32_t mt_wf_pwr_st;     /* 0x7C000400 (RO) */
    uint32_t mt_bgf_pwr_st_pre;/* 0x7C000404 (RO pre) */
    uint32_t mt_bgf_pwr_st_post;/* 0x7C000404 (RO post) */
    uint32_t mt_bgf_on_ack;    /* 0x7C000414 (RO) */
    uint32_t mt_bgf_off_ack;   /* 0x7C000424 (RO) */
    uint32_t mt_slp_wf;        /* 0x7C011444 (RO) */
    uint32_t mt_slp_c2b_pre;   /* 0x7C011454 (RO pre, [23:22] GALS CONN2BT) */
    uint32_t mt_slp_c2b_post;  /* 0x7C011454 (RO post) */
    uint32_t mt_slp_b2c;       /* 0x7C011464 (RO) */
    uint32_t mt_bgf_lpctl;     /* 0x7C060030 (RO) */
    uint32_t mt_wakepu_top;    /* 0x7C0601A0 (RO) */
    uint32_t mt_wakepu_wf;     /* 0x7C0601A4 (RO) */
    uint32_t mt_wakepu_bt;     /* 0x7C0601A8 (RO) */
    uint32_t mt_bt_pwrctrl0;   /* 0x7C001208 (RO) */
    uint32_t mt_sec_ctrl;      /* 0x7C00E500 (RO) */
    uint32_t mt_uds_cnt;       /* 0x70003014 (RO) */
    uint32_t mt_uds_rsv;       /* 0x70003100 (RO) */
    uint32_t mt_cb_mode3;      /* 0x70005330 (RO: GPIO24..31 incl. GPIO28 CTS/RTS & GPIO31 BT_RST) */
    uint32_t mt_cb_mode4;      /* 0x70005340 (RO: GPIO32..39 incl. GPIO36 CTS/RTS) */
    uint32_t mt_cb_mode5;      /* 0x70005350 (RO: GPIO47[30:28]) */
    uint32_t mt_cb_mode6;      /* 0x70005360 (RO: GPIO49[6:4]) */
    uint32_t mt_slp_304;       /* 0x70025304 (RO) */
    uint32_t mt_wf_off;        /* 0x70025410 (RO) */
} XrBtBringupTelemetry;

static inline void xr_bt_uart_snapshot_hw(const XrBtUartHwOps *ops,
                                          XrBtBringupTelemetry *tel)
{
    if (!ops || !tel) {
        return;
    }
    if (ops->crg_read32) {
        tel->clkdiv3_after = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKDIV3);
        tel->clkgt1_ro     = ops->crg_read32(ops->ctx, XR_PERI_CRG_CLKGT1_RO);
        tel->rst2_ro       = ops->crg_read32(ops->ctx, XR_PERI_CRG_RST2_RO);
    }
    if (ops->iom_read32) {
        tel->iom_snap[0] = ops->iom_read32(ops->ctx, XR_PERI_IOM_GPIO114_OFF);
        tel->iom_snap[1] = ops->iom_read32(ops->ctx, XR_PERI_IOM_GPIO128_OFF);
        tel->iom_snap[2] = ops->iom_read32(ops->ctx, XR_PERI_IOM_GPIO129_OFF);
        tel->iom_snap[3] = ops->iom_read32(ops->ctx, XR_PERI_IOM_GPIO130_OFF);
        tel->iom_snap[4] = ops->iom_read32(ops->ctx, XR_PERI_IOM_GPIO131_OFF);
    }
    if (ops->ioc_read32) {
        tel->ioc_snap[0] = ops->ioc_read32(ops->ctx, XR_PERIR_IOC_GPIO114_OFF);
        tel->ioc_snap[1] = ops->ioc_read32(ops->ctx, XR_PERIR_IOC_GPIO128_OFF);
        tel->ioc_snap[2] = ops->ioc_read32(ops->ctx, XR_PERIR_IOC_GPIO129_OFF);
        tel->ioc_snap[3] = ops->ioc_read32(ops->ctx, XR_PERIR_IOC_GPIO130_OFF);
        tel->ioc_snap[4] = ops->ioc_read32(ops->ctx, XR_PERIR_IOC_GPIO131_OFF);
    }
    if (ops->uart_read32) {
        tel->uart_ucv = ops->uart_read32(ops->ctx, XR_DW_UART_UCV);
        tel->uart_cpr = ops->uart_read32(ops->ctx, XR_DW_UART_CPR);
        tel->uart_lcr = ops->uart_read32(ops->ctx, XR_DW_UART_LCR) & 0xFFu;
        tel->uart_mcr = ops->uart_read32(ops->ctx, XR_DW_UART_MCR) & 0xFFu;
        tel->uart_lsr = ops->uart_read32(ops->ctx, XR_DW_UART_LSR) & 0xFFu;
        tel->uart_msr = ops->uart_read32(ops->ctx, XR_DW_UART_MSR) & 0xFFu;
        tel->uart_usr = ops->uart_read32(ops->ctx, XR_DW_UART_USR) & 0xFFu;
        tel->uart_tfl = ops->uart_read32(ops->ctx, XR_DW_UART_TFL) & 0xFFu;
        tel->uart_rfl = ops->uart_read32(ops->ctx, XR_DW_UART_RFL) & 0xFFu;
    }
}

static inline int xr_bt_wmt_xfer(const XrBtUartHwOps *ops,
                                 const uint8_t *tx,
                                 size_t tx_len,
                                 uint8_t *rx_out,
                                 size_t rx_want,
                                 const uint8_t *exp_prefix,
                                 size_t exp_prefix_len,
                                 uint32_t timeout_ms,
                                 XrBtBringupTelemetry *tel)
{
    int rc = xr_bt_uart_tx_poll(ops, tx, tx_len, 20000u);
    if (rc != XR_BT_OK) return rc;
    if (tel) tel->tx_bytes += (uint32_t)tx_len;
    rc = xr_bt_uart_tx_flush(ops, 10000u);
    if (rc != XR_BT_OK) return rc;

    size_t got = 0u;
    rc = xr_bt_uart_rx_poll_exact_diag(
        ops, rx_out, rx_want, timeout_ms, true, &got,
        tel ? &tel->rx_noise_00 : NULL,
        tel ? &tel->rx_noise_ff : NULL,
        tel ? &tel->lsr_err_or  : NULL,
        tel ? tel->raw_rx_sample : NULL,
        tel ? &tel->raw_rx_len   : NULL,
        tel ? sizeof(tel->raw_rx_sample) : 0u);
    if (tel && got > 0u) {
        size_t copy_n = (got < sizeof(tel->last_rx_sample)) ? got : sizeof(tel->last_rx_sample);
        xr_bt_memcpy(tel->last_rx_sample, rx_out, copy_n);
        tel->last_rx_sample_len = (uint8_t)copy_n;
    }
    if (rc < 0) {
        if (tel && got > 0u) tel->rx_bytes += (uint32_t)got;
        return rc;
    }
    if (tel) tel->rx_bytes += (uint32_t)rc;

    if (exp_prefix && exp_prefix_len > 0u) {
        if (exp_prefix_len > rx_want || !xr_bt_memeq(rx_out, exp_prefix, exp_prefix_len)) {
            return XR_BT_ERR_WMT_MISMATCH;
        }
    }
    return XR_BT_OK;
}

static inline int xr_bt_hci_cmd_wait_cc(const XrBtUartHwOps *ops,
                                        uint16_t opcode,
                                        uint8_t *evt_out,
                                        size_t evt_cap,
                                        size_t *evt_len_out,
                                        uint32_t timeout_ms,
                                        XrBtBringupTelemetry *tel)
{
    uint8_t cmd[4];
    int n = xr_bt_encode_hci_cmd0(cmd, sizeof(cmd), opcode);
    if (n < 0) return n;

    int rc = xr_bt_uart_tx_poll(ops, cmd, (size_t)n, 20000u);
    if (rc != XR_BT_OK) return rc;
    if (tel) tel->tx_bytes += (uint32_t)n;

    /* Read 3-byte H4 event header first (04 <evt_code> <plen>) */
    uint8_t hdr[3];
    rc = xr_bt_uart_rx_poll_exact(ops, hdr, 3u, timeout_ms, true);
    if (rc < 0) return rc;
    if (tel) tel->rx_bytes += 3u;

    if (hdr[0] != XR_H4_PKT_EVT) return XR_BT_ERR_WMT_MISMATCH;
    size_t plen = hdr[2];
    if (3u + plen > evt_cap) return XR_BT_ERR_BUF_SMALL;

    evt_out[0] = hdr[0];
    evt_out[1] = hdr[1];
    evt_out[2] = hdr[2];
    if (plen > 0u) {
        rc = xr_bt_uart_rx_poll_exact(ops, evt_out + 3u, plen, timeout_ms, false);
        if (rc < 0) return rc;
        if (tel) tel->rx_bytes += (uint32_t)plen;
    }
    if (evt_len_out) *evt_len_out = 3u + plen;

    if (evt_out[1] != 0x0Eu || plen < 4u) return XR_BT_ERR_HCI_STATUS;
    if (xr_bt_get_le16(evt_out + 4u) != opcode) return XR_BT_ERR_HCI_STATUS;
    if (evt_out[6] != 0x00u) return XR_BT_ERR_HCI_STATUS;
    return XR_BT_OK;
}

/*
 * Complete Slice 1 MT6639 Bluetooth Bring-Up Sequence (Silicon-Exact O81A v2.4):
 *   1. Pre-parse Patch V2 firmware & verify Wi-Fi coexistence stage safety.
 *   2. Ungate PERI_CRG UART3 clocks/reset -> dynamically probe DW_UART_DLF width ->
 *      configure dwuart3 @ 115200 8N1 with MCR=DTR|RTS|OUT2 (RTS_N=LOW, TXD=HIGH!) ->
 *      run timed 33-byte MCR.LOOP baud-clock calibration (auto-recalibrating if
 *      physical sclk deviates >3% from nominal 238.738 MHz!).
 *   3. Pulse PAD_GPIO_084 (BT_FIND_MY_PHONE / PowerOffBLE exit: HIGH->5ms->LOW).
 *   4. Phase 1 pinmux (TXD=UART3_4 idle-HIGH, CTS=UART3_4 PD, RTS=UART3_4 RTS_N=LOW,
 *      RXD kept GPIO PD input).
 *   5. Clean BT_RST reset pulse (PAD_GPIO_114 driven LOW 50 ms -> HIGH 150 ms +
 *      EXT_PORTA readback == 1; ZERO Wi-Fi/PMIC disturbance!).
 *   6. Phase 2 pinmux: switch PAD_GPIO_129 (RXD) to UART3_4 + PU.
 *   7. Attempt 1 WMT GETBAUD (4 attempts, 0 BAR0 writes!).
 *      If Attempt 1 times out AND rgu_ops != NULL AND allow_rgu_kick == true:
 *        - Attempt 2a: Guarded BT-only RMW pulse on CB_INFRA_RGU_BT_SUBSYS_RST
 *          (0x70028610) preserving bit 6 (BYPASS_WFDMA_2_SLP_PROT), enabling bit 7
 *          (PAD_BT_SUBSYS_RST_EN=1), then retry WMT GETBAUD (2 attempts).
 *        - Attempt 2b (if 2a times out, 0 extra BAR0 writes): Clean external
 *          PAD_GPIO_114 BT_RST 50ms/150ms pulse with PAD_BT_SUBSYS_RST_EN=1,
 *          then retry WMT GETBAUD (2 attempts).
 *   8. WMT ENABLE CTS/RTS -> Pre-DL WMT SETBAUD -> host baud + AFCE=1 -> 0xFF.
 *   9. Ordered Patch V2 download (`bt_bin_type[6]`: 0x00, 0x02, 0x03, [CONNFEM 0x55],
 *      0x80, 0x90, 0x10000) + raw DMA payload + PATCH_PHASE3.
 *  10. Post-DL WMT SETBAUD (rhw=1) + Post-DL 0xFF (fallback WMT wake).
 *  11. WMT POWER ON (with 0x02 busy retry).
 *  12. HCI_Reset -> HCI_Read_Local_Version_Information -> HCI_Read_BD_ADDR.
 */
static inline int xr_mt6639_bt_bringup_ex(XrConnv3Arbiter *arb,
                                          const XrConnv3HwOps *gpio_ops,
                                          const XrBtUartHwOps *uart_ops,
                                          const XrBtMtRguOps *rgu_ops,
                                          bool allow_rgu_kick,
                                          uint32_t pcie_stage,
                                          uint32_t target_baud,
                                          const uint8_t *fw_buf,
                                          size_t fw_len,
                                          XrMt6639PatchImage *img_scratch,
                                          XrBtBringupTelemetry *tel)
{
    if (!arb || !gpio_ops || !uart_ops || !fw_buf || fw_len == 0u || !img_scratch || !tel) {
        return XR_BT_ERR_ARG;
    }
    /* Preserve any pre-populated RO host/BAR0 diagnostic fields across bringup */
    uint32_t saved_mt_ver          = tel->mt_conn_ver;
    uint32_t saved_mt_pwr_pre      = tel->mt_pwr_pre;
    uint32_t saved_mt_bgf_pre      = tel->mt_bgf_pre;
    uint32_t saved_mt_din_pre      = tel->mt_din_pre;
    uint32_t saved_mt_strap        = tel->mt_strap;
    uint32_t saved_mt_vlp          = tel->mt_vlp;
    uint32_t saved_mt_bt_off       = tel->mt_bt_off;
    uint32_t saved_mt_rgu_wf       = tel->mt_rgu_wf;
    uint32_t saved_mt_rgu_bt_pre   = tel->mt_rgu_bt_pre;
    uint32_t saved_mt_slp_prot_rdy = tel->mt_slp_prot_rdy;
    uint32_t saved_mt_wf_pwr_ctl   = tel->mt_wf_pwr_ctl;
    uint32_t saved_mt_bgf_cpu_rst  = tel->mt_bgf_cpu_rst;
    uint32_t saved_mt_bgf_sw_rst   = tel->mt_bgf_sw_rst;
    uint32_t saved_mt_wf_pwr_st    = tel->mt_wf_pwr_st;
    uint32_t saved_mt_bgf_st_pre   = tel->mt_bgf_pwr_st_pre;
    uint32_t saved_mt_bgf_on_ack   = tel->mt_bgf_on_ack;
    uint32_t saved_mt_bgf_off_ack  = tel->mt_bgf_off_ack;
    uint32_t saved_mt_slp_wf       = tel->mt_slp_wf;
    uint32_t saved_mt_slp_c2b_pre  = tel->mt_slp_c2b_pre;
    uint32_t saved_mt_slp_b2c      = tel->mt_slp_b2c;
    uint32_t saved_mt_bgf_lpctl    = tel->mt_bgf_lpctl;
    uint32_t saved_mt_wakepu_top   = tel->mt_wakepu_top;
    uint32_t saved_mt_wakepu_wf    = tel->mt_wakepu_wf;
    uint32_t saved_mt_wakepu_bt    = tel->mt_wakepu_bt;
    uint32_t saved_mt_bt_pwrctrl0  = tel->mt_bt_pwrctrl0;
    uint32_t saved_mt_sec_ctrl     = tel->mt_sec_ctrl;
    uint32_t saved_mt_uds_cnt      = tel->mt_uds_cnt;
    uint32_t saved_mt_uds_rsv      = tel->mt_uds_rsv;
    uint32_t saved_mt_cb_mode3     = tel->mt_cb_mode3;
    uint32_t saved_mt_cb_mode4     = tel->mt_cb_mode4;
    uint32_t saved_mt_cb_mode5     = tel->mt_cb_mode5;
    uint32_t saved_mt_cb_mode6     = tel->mt_cb_mode6;
    uint32_t saved_mt_slp_304      = tel->mt_slp_304;
    uint32_t saved_mt_wf_off       = tel->mt_wf_off;
    xr_bt_memzero(tel, sizeof(*tel));
    tel->mt_conn_ver          = saved_mt_ver;
    tel->mt_pwr_pre           = saved_mt_pwr_pre;
    tel->mt_bgf_pre           = saved_mt_bgf_pre;
    tel->mt_din_pre           = saved_mt_din_pre;
    tel->mt_strap             = saved_mt_strap;
    tel->mt_vlp               = saved_mt_vlp;
    tel->mt_bt_off            = saved_mt_bt_off;
    tel->mt_rgu_kick_allowed  = allow_rgu_kick ? 1u : 0u;
    tel->mt_rgu_wf            = saved_mt_rgu_wf;
    tel->mt_rgu_bt_pre        = saved_mt_rgu_bt_pre;
    tel->mt_slp_prot_rdy      = saved_mt_slp_prot_rdy;
    tel->mt_wf_pwr_ctl        = saved_mt_wf_pwr_ctl;
    tel->mt_bgf_cpu_rst       = saved_mt_bgf_cpu_rst;
    tel->mt_bgf_sw_rst        = saved_mt_bgf_sw_rst;
    tel->mt_wf_pwr_st         = saved_mt_wf_pwr_st;
    tel->mt_bgf_pwr_st_pre    = saved_mt_bgf_st_pre;
    tel->mt_bgf_on_ack        = saved_mt_bgf_on_ack;
    tel->mt_bgf_off_ack       = saved_mt_bgf_off_ack;
    tel->mt_slp_wf            = saved_mt_slp_wf;
    tel->mt_slp_c2b_pre       = saved_mt_slp_c2b_pre;
    tel->mt_slp_b2c           = saved_mt_slp_b2c;
    tel->mt_bgf_lpctl         = saved_mt_bgf_lpctl;
    tel->mt_wakepu_top        = saved_mt_wakepu_top;
    tel->mt_wakepu_wf         = saved_mt_wakepu_wf;
    tel->mt_wakepu_bt         = saved_mt_wakepu_bt;
    tel->mt_bt_pwrctrl0       = saved_mt_bt_pwrctrl0;
    tel->mt_sec_ctrl          = saved_mt_sec_ctrl;
    tel->mt_uds_cnt           = saved_mt_uds_cnt;
    tel->mt_uds_rsv           = saved_mt_uds_rsv;
    tel->mt_cb_mode3          = saved_mt_cb_mode3;
    tel->mt_cb_mode4          = saved_mt_cb_mode4;
    tel->mt_cb_mode5          = saved_mt_cb_mode5;
    tel->mt_cb_mode6          = saved_mt_cb_mode6;
    tel->mt_slp_304           = saved_mt_slp_304;
    tel->mt_wf_off            = saved_mt_wf_off;
    tel->fw_total_bytes       = (uint32_t)fw_len;

    if (target_baud != XR_BT_BAUD_4M && target_baud != XR_BT_BAUD_12M) {
        target_baud = XR_BT_BAUD_4M;
    }

    /* Pre-parse and validate Patch V2 firmware BEFORE touching any hardware! */
    int rc = xr_mt6639_parse_patch_v2(fw_buf, fw_len, img_scratch);
    if (rc != XR_BT_OK) {
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }

    /* 1. Wi-Fi coexistence safety check */
    tel->stage = XR_BT_STAGE_WAIT_WIFI;
    if (!xr_connv3_pcie_stage_safe_for_bt(pcie_stage)) {
        tel->last_error = XR_BT_ERR_WIFI_BUSY;
        return XR_BT_ERR_WIFI_BUSY;
    }

    /* 2. Ungate PERI_CRG CLKDIV3 (SC_GT_CLK_UART + DIV=6) + UART3 clock/reset FIRST */
    tel->stage = XR_BT_STAGE_CLK_PINMUX1;
    uint32_t live_uart_clk = XR_BT_DWUART3_CLK_HZ;
    rc = xr_bt_uart_enable_clk_rst_ex(uart_ops, &live_uart_clk,
                                      &tel->clkdiv3_before, &tel->clkdiv3_after);
    tel->uart_clk_hz = live_uart_clk;
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }

    /*
     * 2b. Android-exact pre-BT_RST UART3 setup:
     * Probe DW_UART_DLF width (xring_uart.c:L589-598), program 115200 8N1 with
     * MCR = DTR|RTS|OUT2 (0x0B -> UART3_RTS_N=LOW, TXD=HIGH!), and run timed
     * 33-byte internal MCR.LOOP clock calibration BEFORE connecting external pads
     * or raising BT_RST!
     */
    uint32_t dlf_bits = xr_bt_uart_probe_dlf_bits(uart_ops);
    tel->dlf_bits = dlf_bits;

    rc = xr_bt_uart_set_baud_ex(uart_ops, live_uart_clk, XR_BT_BAUD_INIT, dlf_bits, false);
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }
    tel->active_baud = XR_BT_BAUD_INIT;

    uint32_t lb_dt_us = 0u, lb_baud = 0u, lb_clk = 0u;
    rc = xr_bt_uart_timed_loopback_probe(uart_ops, live_uart_clk, XR_BT_BAUD_INIT, dlf_bits,
                                         &lb_dt_us, &lb_baud, &lb_clk);
    tel->lb_dt_us       = lb_dt_us;
    tel->lb_meas_baud   = lb_baud;
    tel->lb_meas_clk_hz = lb_clk;
    if (rc != XR_BT_OK) {
        tel->loopback_ok = 0u;
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }

    /*
     * Auto-calibrate live_uart_clk if hardware timer proves physical dwuart3
     * clock deviates >3% from nominal 238,738,286 Hz (e.g. different SEL_CLK_IP_SW)!
     */
    if (lb_dt_us >= 100u && lb_baud > 0u &&
        lb_clk >= XR_BT_CAL_MIN_CLK_HZ && lb_clk <= XR_BT_CAL_MAX_CLK_HZ) {
        uint32_t diff = (lb_baud > XR_BT_BAUD_INIT)
                            ? (lb_baud - XR_BT_BAUD_INIT)
                            : (XR_BT_BAUD_INIT - lb_baud);
        if ((uint64_t)diff * 100ULL > (uint64_t)XR_BT_BAUD_INIT * 3ULL) {
            live_uart_clk       = lb_clk;
            tel->uart_clk_hz    = live_uart_clk;
            tel->clk_calibrated = 1u;
            rc = xr_bt_uart_set_baud_ex(uart_ops, live_uart_clk, XR_BT_BAUD_INIT, dlf_bits, false);
            if (rc != XR_BT_OK) {
                xr_bt_uart_snapshot_hw(uart_ops, tel);
                tel->stage = XR_BT_STAGE_ERROR;
                tel->last_error = rc;
                return rc;
            }
            uint32_t dt2 = 0u, b2 = 0u, c2 = 0u;
            rc = xr_bt_uart_timed_loopback_probe(uart_ops, live_uart_clk, XR_BT_BAUD_INIT, dlf_bits,
                                                 &dt2, &b2, &c2);
            if (rc != XR_BT_OK) {
                tel->loopback_ok = 0u;
                xr_bt_uart_snapshot_hw(uart_ops, tel);
                tel->stage = XR_BT_STAGE_ERROR;
                tel->last_error = rc;
                return rc;
            }
            tel->lb_dt_us     = dt2;
            tel->lb_meas_baud = b2;
            /* Clamp high-speed target baud safely if physical sclk is slower than 16 * target */
            if (live_uart_clk < target_baud * 16u) {
                if (live_uart_clk >= XR_BT_BAUD_4M * 16u) {
                    target_baud = XR_BT_BAUD_4M;
                } else {
                    target_baud = XR_BT_BAUD_INIT;
                }
            }
        }
    }
    tel->loopback_ok = 1u;

    /* 2c. Pulse PAD_GPIO_084 (BT_FIND_MY_PHONE: HIGH -> 5 ms -> LOW) to exit PowerOffBLE */
    rc = xr_bt_pulse_find_my_phone(uart_ops, gpio_ops, &tel->fmd_pulsed);
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }

    /* 2d. Phase 1 pinmux: now exposes UART3 TXD=HIGH and RTS_N=LOW matching Android! */
    rc = xr_bt_uart_configure_pins_phase1(uart_ops);
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }

    /* 3. Clean BT_RST pulse (PAD_GPIO_114 LOW 50 ms -> HIGH 150 ms) + physical readback */
    tel->stage = XR_BT_STAGE_BT_RST_HIGH;
    rc = xr_connv3_bt_power_on(arb, gpio_ops, pcie_stage, true);
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }
    tel->wifi_safe = (arb->wf_rst_touches_blocked == 0u &&
                      arb->pmic_touches_blocked == 0u);

    /*
     * 3b. bt@2.5 Cold-Boot RGU Fast-Path (while RXD is still Phase-1 GPIO+PD!):
     *     Check RO CONN_VER + CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610).
     *     - Cold boot (bit 7 PAD_BT_SUBSYS_RST_EN == 0, e.g. 0x00010340): pulse
     *       0x70028610 immediately (preserving bit 6 verbatim!), eliminating the
     *       ~2.2 s Attempt-1 blind timeout!
     *     - Warm re-enable (bit 7 == 1, e.g. 0x000103C0) or bt.rgu_kick == 0:
     *       0 BAR0 writes!
     */
    if (rgu_ops && allow_rgu_kick && rgu_ops->read_conn_ver && rgu_ops->rgu_read32) {
        uint32_t fp_ver = 0u, fp_rgu0 = 0u;
        if (rgu_ops->read_conn_ver(rgu_ops->ctx, &fp_ver) &&
            rgu_ops->rgu_read32(rgu_ops->ctx, XR_MT6639_CB_RGU_BT_SUBSYS_RST, &fp_rgu0) &&
            xr_mt6639_bt_rgu_needs_fastpath(fp_ver, fp_rgu0, allow_rgu_kick, pcie_stage)) {
            uint32_t rgu_pre = 0u, rgu_post = 0u;
            int krc = xr_mt6639_bt_rgu_pulse(rgu_ops, pcie_stage, allow_rgu_kick,
                                             &rgu_pre, &rgu_post);
            if (krc == XR_BT_OK) {
                tel->mt_rgu_fastpath = 1u;
                tel->mt_rgu_kicked   = 1u;
                tel->mt_rgu_bt_pre   = rgu_pre;
                tel->mt_rgu_bt_post  = rgu_post;
            }
        }
    }

    /* 4. Phase 2 pinmux: switch UART3_RXD to UART3_4 + pull-up & drain stale RX */
    tel->stage = XR_BT_STAGE_PINMUX2_RXD;
    rc = xr_bt_uart_configure_pins_phase2_rxd(uart_ops);
    if (rc != XR_BT_OK) {
        xr_bt_uart_snapshot_hw(uart_ops, tel);
        tel->stage = XR_BT_STAGE_ERROR;
        tel->last_error = rc;
        return rc;
    }
    xr_bt_uart_drain_rx(uart_ops, 256u);

    /* 5a. WMT GETBAUD (4 attempts: pure x2, 0xFF wake + GETBAUD, RTS toggle + GETBAUD) */
    tel->stage = XR_BT_STAGE_WMT_GETBAUD;
    {
        uint8_t cmd[16], rx[16];
        static const uint8_t kExpGetBaud[9] = {
            0x04u, 0xE4u, 0x0Au, 0x02u, 0x04u, 0x06u, 0x00u, 0x00u, 0x02u
        };
        int cmd_len = xr_mt6639_encode_wmt_getbaud(cmd, sizeof(cmd));
        rc = XR_BT_ERR_RX_TIMEOUT;
        for (uint32_t retry = 0u; retry < 4u; ++retry) {
            if (retry == 2u) {
                /* Fallback 1: send 0xFF wakeup byte in case BGF ROM/FW is in low-power wait */
                uint8_t wake = XR_H4_PKT_WAKEUP;
                (void)xr_bt_uart_tx_poll(uart_ops, &wake, 1u, 10000u);
                (void)xr_bt_uart_tx_flush(uart_ops, 5000u);
                if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 20u);
            } else if (retry == 3u) {
                /* Fallback 2: pulse MCR.RTS (deassert -> 5 ms -> reassert) */
                uart_ops->uart_write32(uart_ops->ctx, XR_DW_UART_MCR, XR_DW_MCR_DTR | XR_DW_MCR_OUT2);
                if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 5u);
                uart_ops->uart_write32(uart_ops->ctx, XR_DW_UART_MCR, XR_DW_MCR_BASE);
                if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 10u);
            }
            xr_bt_uart_drain_rx(uart_ops, 64u);
            rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 13u,
                                kExpGetBaud, sizeof(kExpGetBaud), 500u, tel);
            if (rc == XR_BT_OK) {
                if (tel->mt_rgu_fastpath && tel->mt_rgu_woke_chip == 0u) {
                    tel->mt_rgu_woke_chip = 3u;
                }
                break;
            }
            if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 50u);
        }

        /*
         * bt@2.4/v2.5 Attempt 2a/2b: ONLY if Attempt 1 timed out AND bt.rgu_kick=1
         * AND MT6639 static BAR0 is live (pcie_stage>=7, E1/E2):
         *   2a. If fast-path did NOT already pulse 0x70028610 (e.g. warm boot where
         *       bit 7 was already 1 yet BGF hung): run guarded BT-only RMW pulse on
         *       CB_INFRA_RGU_BT_SUBSYS_RST (0x70028610) preserving bit 6 verbatim,
         *       then retry WMT GETBAUD (2 attempts).
         *   2b. If still timing out (0 extra BAR0 writes): clean external
         *       PAD_GPIO_114 BT_RST 50ms/150ms pulse with PAD_BT_SUBSYS_RST_EN=1,
         *       then retry WMT GETBAUD (2 attempts).
         */
        if (rc == XR_BT_ERR_RX_TIMEOUT && rgu_ops && allow_rgu_kick) {
            bool rgu_ready_for_pad = (tel->mt_rgu_kicked != 0u);
            if (!rgu_ready_for_pad) {
                uint32_t rgu_pre = 0u, rgu_post = 0u;
                /* Keep RXD in Phase-1 GPIO PD during RGU pulse so ROM sees Android-exact lines */
                (void)xr_bt_uart_configure_pins_phase1(uart_ops);
                int krc = xr_mt6639_bt_rgu_pulse(rgu_ops, pcie_stage, allow_rgu_kick,
                                                 &rgu_pre, &rgu_post);
                (void)xr_bt_uart_configure_pins_phase2_rxd(uart_ops);
                if (krc == XR_BT_OK) {
                    tel->mt_rgu_kicked  = 1u;
                    tel->mt_rgu_bt_pre  = rgu_pre;
                    tel->mt_rgu_bt_post = rgu_post;
                    rgu_ready_for_pad   = true;
                    for (uint32_t r2 = 0u; r2 < 2u; ++r2) {
                        if (r2 == 1u) {
                            uint8_t wake = XR_H4_PKT_WAKEUP;
                            (void)xr_bt_uart_tx_poll(uart_ops, &wake, 1u, 10000u);
                            (void)xr_bt_uart_tx_flush(uart_ops, 5000u);
                            if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 20u);
                        }
                        xr_bt_uart_drain_rx(uart_ops, 64u);
                        rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 13u,
                                            kExpGetBaud, sizeof(kExpGetBaud), 500u, tel);
                        if (rc == XR_BT_OK) {
                            tel->mt_rgu_woke_chip = 1u;
                            break;
                        }
                        if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 50u);
                    }
                }
            }

            /* Attempt 2b: external PAD_GPIO_114 BT_RST pulse now that PAD_BT_SUBSYS_RST_EN=1 */
            if (rc == XR_BT_ERR_RX_TIMEOUT && rgu_ready_for_pad) {
                tel->mt_rgu_pad_retry = 1u;
                (void)xr_bt_uart_configure_pins_phase1(uart_ops);
                int prc = xr_connv3_bt_power_on(arb, gpio_ops, pcie_stage, true);
                (void)xr_bt_uart_configure_pins_phase2_rxd(uart_ops);
                if (prc == XR_CONNV3_OK) {
                    for (uint32_t r3 = 0u; r3 < 2u; ++r3) {
                        if (r3 == 1u) {
                            uint8_t wake = XR_H4_PKT_WAKEUP;
                            (void)xr_bt_uart_tx_poll(uart_ops, &wake, 1u, 10000u);
                            (void)xr_bt_uart_tx_flush(uart_ops, 5000u);
                            if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 20u);
                        }
                        xr_bt_uart_drain_rx(uart_ops, 64u);
                        rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 13u,
                                            kExpGetBaud, sizeof(kExpGetBaud), 500u, tel);
                        if (rc == XR_BT_OK) {
                            tel->mt_rgu_woke_chip = 2u;
                            break;
                        }
                        if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 50u);
                    }
                }
            }
        }

        if (rc != XR_BT_OK) {
            xr_bt_uart_snapshot_hw(uart_ops, tel);
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
    }

    /* 5b. WMT ENABLE CTS/RTS (48 B) */
    tel->stage = XR_BT_STAGE_WMT_CTSRTS;
    {
        uint8_t cmd[48], rx[16];
        static const uint8_t kExpCtsRts[11] = {
            0x04u, 0xE4u, 0x08u, 0x02u, 0x08u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x03u
        };
        int cmd_len = xr_mt6639_encode_wmt_enable_ctsrts(cmd, sizeof(cmd));
        rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 11u,
                            kExpCtsRts, sizeof(kExpCtsRts), 500u, tel);
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
    }

    /* 5c. Pre-DL WMT SETBAUD (hw_fc=1, hub=0, rhw=0, crc=0 -> cmd[13]=0x03) */
    tel->stage = XR_BT_STAGE_WMT_SETBAUD1;
    {
        uint8_t cmd[16], rx[16];
        static const uint8_t kExpSetBaud[9] = {
            0x04u, 0xE4u, 0x06u, 0x02u, 0x04u, 0x02u, 0x00u, 0x00u, 0x01u
        };
        int cmd_len = xr_mt6639_encode_wmt_setbaud(cmd, sizeof(cmd), target_baud,
                                                  true, false, false, false);
        rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 9u,
                            kExpSetBaud, sizeof(kExpSetBaud), 500u, tel);
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
        (void)xr_bt_uart_tx_flush(uart_ops, 5000u);
        rc = xr_bt_uart_set_baud_ex(uart_ops, live_uart_clk, target_baud, dlf_bits, true);
        if (rc != XR_BT_OK) {
            xr_bt_uart_snapshot_hw(uart_ops, tel);
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
        tel->active_baud = target_baud;
    }

    /* 5d. Pre-DL Wakeup 0xFF */
    tel->stage = XR_BT_STAGE_WMT_WAKE1;
    {
        uint8_t wake = XR_H4_PKT_WAKEUP;
        uint8_t rx[16];
        static const uint8_t kExpWake1[9] = {
            0x04u, 0xE4u, 0x06u, 0x02u, 0x03u, 0x02u, 0x00u, 0x00u, 0x03u
        };
        rc = xr_bt_wmt_xfer(uart_ops, &wake, 1u, rx, 9u,
                            kExpWake1, sizeof(kExpWake1), 500u, tel);
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
    }

    /* 6. Ordered Patch V2 Download (`bt_bin_type[6]`) + O81A CONNFEM (0x55) */
    tel->stage = XR_BT_STAGE_PATCH_V2;
    {
        static const uint32_t kBinOrder[6] = {
            0x00000000u, 0x00000002u, 0x00000003u,
            0x00000080u, 0x00000090u, 0x00010000u
        };
        static const uint8_t kExpPatchPrefix[7] = {
            0x04u, 0xE4u, 0x05u, 0x02u, 0x01u, 0x01u, 0x00u
        };
        static const uint8_t kExpPhase3[8] = {
            0x04u, 0xE4u, 0x05u, 0x02u, 0x01u, 0x01u, 0x00u, 0x00u
        };

        for (size_t bi = 0u; bi < 6u; ++bi) {
            uint32_t want_type = kBinOrder[bi];
            for (uint32_t si = 0u; si < img_scratch->section_num; ++si) {
                const XrMt6639PatchSection *s = &img_scratch->sections[si];
                if (s->bin_type != want_type || s->dl_size == 0u) {
                    continue;
                }
                uint8_t dl_hdr[64], rx[16];
                int hlen = xr_mt6639_encode_patch_v2_dl_hdr(dl_hdr, sizeof(dl_hdr), s->raw_spec);
                if (hlen < 0) {
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = hlen;
                    return hlen;
                }

                uint8_t status = 0xFFu;
                for (uint32_t retry = 0u; retry < 20u; ++retry) {
                    rc = xr_bt_wmt_xfer(uart_ops, dl_hdr, (size_t)hlen, rx, 8u,
                                        kExpPatchPrefix, sizeof(kExpPatchPrefix), 1000u, tel);
                    if (rc != XR_BT_OK) {
                        tel->stage = XR_BT_STAGE_ERROR;
                        tel->last_error = rc;
                        return rc;
                    }
                    status = rx[7];
                    if (status == XR_MT6639_PATCH_NEED_DL || status == XR_MT6639_PATCH_READY) {
                        break;
                    }
                    if (status == XR_MT6639_PATCH_DL_BY_OTHER) {
                        if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 100u);
                        continue;
                    }
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = XR_BT_ERR_PATCH_STATUS;
                    return XR_BT_ERR_PATCH_STATUS;
                }

                if (status == XR_MT6639_PATCH_READY) {
                    tel->fw_sections_skipped++;
                    continue;
                }
                if (status != XR_MT6639_PATCH_NEED_DL) {
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = XR_BT_ERR_PATCH_STATUS;
                    return XR_BT_ERR_PATCH_STATUS;
                }

                /* Stream raw DMA payload bytes (HW CTS/RTS paces transfer cleanly) */
                const uint8_t *payload = fw_buf + s->file_offset;
                rc = xr_bt_uart_tx_poll(uart_ops, payload, s->dl_size, 50000u);
                if (rc != XR_BT_OK) {
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = rc;
                    return rc;
                }
                tel->tx_bytes        += s->dl_size;
                tel->fw_payload_sent += s->dl_size;
                (void)xr_bt_uart_tx_flush(uart_ops, 20000u);
                if (uart_ops->delay_us) uart_ops->delay_us(uart_ops->ctx, 1000u);

                /* Send 10-byte PATCH_PHASE3 completion command */
                uint8_t p3[16];
                int p3len = xr_mt6639_encode_patch_phase3(p3, sizeof(p3));
                rc = xr_bt_wmt_xfer(uart_ops, p3, (size_t)p3len, rx, 8u,
                                    kExpPhase3, sizeof(kExpPhase3), 1000u, tel);
                if (rc != XR_BT_OK) {
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = rc;
                    return rc;
                }
                tel->fw_sections_done++;
            }

            /*
             * btmtk_main.c:L2644: Send O81A CONNFEM (0x55) IMMEDIATELY after
             * bin_type == 0x00000003 completes, BEFORE BT calibration sections!
             */
            if (want_type == 0x00000003u) {
                tel->stage = XR_BT_STAGE_CONNFEM;
                XrMt6639ConnfemConfig fem_cfg = xr_mt6639_o81a_connfem_config();
                uint8_t fem_cmd[80], rx[16];
                static const uint8_t kExpFem[9] = {
                    0x04u, 0xE4u, 0x06u, 0x02u, 0x55u, 0x02u, 0x00u, 0x00u, 0x01u
                };
                int flen = xr_mt6639_encode_wmt_connfem(fem_cmd, sizeof(fem_cmd), &fem_cfg);
                if (flen < 0) {
                    tel->stage = XR_BT_STAGE_ERROR;
                    tel->last_error = flen;
                    return flen;
                }
                if (flen > 0) {
                    rc = xr_bt_wmt_xfer(uart_ops, fem_cmd, (size_t)flen, rx, 9u,
                                        kExpFem, sizeof(kExpFem), 1000u, tel);
                    if (rc != XR_BT_OK) {
                        tel->stage = XR_BT_STAGE_ERROR;
                        tel->last_error = rc;
                        return rc;
                    }
                    tel->connfem_sent = 1u;
                }
                tel->stage = XR_BT_STAGE_PATCH_V2;
            }
        }
    }

    /* 7a. Post-DL WMT SETBAUD (rhw=1 -> cmd[13]=0x01) */
    tel->stage = XR_BT_STAGE_WMT_SETBAUD2;
    {
        uint8_t cmd[16], rx[16];
        static const uint8_t kExpSetBaud[9] = {
            0x04u, 0xE4u, 0x06u, 0x02u, 0x04u, 0x02u, 0x00u, 0x00u, 0x01u
        };
        int cmd_len = xr_mt6639_encode_wmt_setbaud(cmd, sizeof(cmd), target_baud,
                                                  true, false, true, false);
        rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 9u,
                            kExpSetBaud, sizeof(kExpSetBaud), 500u, tel);
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
    }

    /* 7b. Post-DL Wakeup 0xFF (with 10-byte WMT fallback) */
    tel->stage = XR_BT_STAGE_WMT_WAKE2;
    {
        uint8_t wake = XR_H4_PKT_WAKEUP;
        uint8_t rx[16];
        static const uint8_t kExpWake2[10] = {
            0x04u, 0xE4u, 0x07u, 0x02u, 0x03u, 0x03u, 0x00u, 0x00u, 0x03u, 0x01u
        };
        rc = xr_bt_wmt_xfer(uart_ops, &wake, 1u, rx, 10u,
                            kExpWake2, sizeof(kExpWake2), 500u, tel);
        if (rc != XR_BT_OK) {
            uint8_t fb[16];
            int fblen = xr_mt6639_encode_wmt_wakeup_fallback(fb, sizeof(fb));
            rc = xr_bt_wmt_xfer(uart_ops, fb, (size_t)fblen, rx, 10u,
                                kExpWake2, sizeof(kExpWake2), 500u, tel);
        }
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }
    }

    /* 8. WMT POWER ON (with 0x02 busy retry up to 20x) */
    tel->stage = XR_BT_STAGE_WMT_PWR_ON;
    {
        uint8_t cmd[16], rx[16];
        static const uint8_t kExpPwrPrefix[7] = {
            0x04u, 0xE4u, 0x05u, 0x02u, 0x06u, 0x01u, 0x00u
        };
        int cmd_len = xr_mt6639_encode_wmt_power_on(cmd, sizeof(cmd));
        bool pwr_ok = false;
        for (uint32_t retry = 0u; retry < 20u; ++retry) {
            rc = xr_bt_wmt_xfer(uart_ops, cmd, (size_t)cmd_len, rx, 8u,
                                kExpPwrPrefix, sizeof(kExpPwrPrefix), 1000u, tel);
            if (rc != XR_BT_OK) {
                tel->stage = XR_BT_STAGE_ERROR;
                tel->last_error = rc;
                return rc;
            }
            if (rx[7] == 0x00u) {
                pwr_ok = true;
                break;
            }
            if (rx[7] == 0x02u) {
                if (uart_ops->sleep_ms) uart_ops->sleep_ms(uart_ops->ctx, 50u);
                continue;
            }
            break;
        }
        if (!pwr_ok) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = XR_BT_ERR_POWER_ON;
            return XR_BT_ERR_POWER_ON;
        }
    }

    /* 9. Standard HCI Probe: HCI_Reset -> Read_Local_Version -> Read_BD_ADDR */
    tel->stage = XR_BT_STAGE_HCI_PROBE;
    {
        uint8_t evt[64];
        size_t evt_len = 0u;

        rc = xr_bt_hci_cmd_wait_cc(uart_ops, XR_HCI_OP_RESET, evt, sizeof(evt), &evt_len, 1000u, tel);
        if (rc != XR_BT_OK) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = rc;
            return rc;
        }

        rc = xr_bt_hci_cmd_wait_cc(uart_ops, XR_HCI_OP_READ_LOCAL_VER, evt, sizeof(evt), &evt_len, 1000u, tel);
        if (rc != XR_BT_OK || evt_len < 15u) {
            tel->stage = XR_BT_STAGE_ERROR;
            tel->last_error = (rc != XR_BT_OK) ? rc : XR_BT_ERR_HCI_STATUS;
            return tel->last_error;
        }
        tel->hci_ver    = evt[7];
        tel->hci_rev    = xr_bt_get_le16(evt + 8u);
        tel->lmp_ver    = evt[10];
        tel->lmp_mfr    = xr_bt_get_le16(evt + 11u);
        tel->lmp_subver = xr_bt_get_le16(evt + 13u);

        rc = xr_bt_hci_cmd_wait_cc(uart_ops, XR_HCI_OP_READ_BD_ADDR, evt, sizeof(evt), &evt_len, 1000u, tel);
        if (rc == XR_BT_OK && evt_len >= 13u) {
            xr_bt_memcpy(tel->bd_addr, evt + 7u, 6u);
            tel->bd_addr_valid = true;
        }
    }

    xr_bt_uart_snapshot_hw(uart_ops, tel);
    tel->stage      = XR_BT_STAGE_READY;
    tel->last_error = XR_BT_OK;
    return XR_BT_OK;
}

static inline int xr_mt6639_bt_bringup(XrConnv3Arbiter *arb,
                                       const XrConnv3HwOps *gpio_ops,
                                       const XrBtUartHwOps *uart_ops,
                                       uint32_t pcie_stage,
                                       uint32_t target_baud,
                                       const uint8_t *fw_buf,
                                       size_t fw_len,
                                       XrMt6639PatchImage *img_scratch,
                                       XrBtBringupTelemetry *tel)
{
    return xr_mt6639_bt_bringup_ex(arb, gpio_ops, uart_ops, NULL, false,
                                   pcie_stage, target_baud, fw_buf, fw_len,
                                   img_scratch, tel);
}

/* ============================================================================
 * 9. Built-In Freestanding 32-Check Boot Selftest (Zero MMIO, QEMU-Safe!)
 * ============================================================================ */

#define XR_BT_V2_SELFTEST_TOTAL 32u

typedef struct XrBtMockMtRgu {
    uint32_t conn_ver;
    uint32_t rgu_wf;
    uint32_t rgu_bt;
    uint32_t write_seq[4];
    uint32_t write_count;
    uint32_t forbidden_writes;
    uint32_t snap_calls;
    uint32_t sleep_ms_total;
} XrBtMockMtRgu;

static inline bool xr_bt_m_rgu_ver(void *ctx, uint32_t *ver_out)
{
    *ver_out = ((XrBtMockMtRgu *)ctx)->conn_ver;
    return true;
}

static inline bool xr_bt_m_rgu_r(void *ctx, uint32_t chip_addr, uint32_t *val_out)
{
    XrBtMockMtRgu *m = (XrBtMockMtRgu *)ctx;
    if (chip_addr == XR_MT6639_CB_RGU_BT_SUBSYS_RST) { *val_out = m->rgu_bt; return true; }
    if (chip_addr == XR_MT6639_CB_RGU_WF_SUBSYS_RST) { *val_out = m->rgu_wf; return true; }
    return false;
}

static inline bool xr_bt_m_rgu_w(void *ctx, uint32_t chip_addr, uint32_t val)
{
    XrBtMockMtRgu *m = (XrBtMockMtRgu *)ctx;
    if (!xr_mt6639_bt_rgu_write_allowed(chip_addr)) {
        m->forbidden_writes++;
        return false;
    }
    m->rgu_bt = val;
    if (m->write_count < 4u) {
        m->write_seq[m->write_count] = val;
    }
    m->write_count++;
    return true;
}

static inline void xr_bt_m_rgu_snap(void *ctx)
{
    ((XrBtMockMtRgu *)ctx)->snap_calls++;
}

static inline void xr_bt_m_rgu_sleep(void *ctx, uint32_t ms)
{
    ((XrBtMockMtRgu *)ctx)->sleep_ms_total += ms;
}

typedef struct XrBtMockGpio {
    uint32_t wf_rst, bt_rst, pmic_en, fmd;
    uint32_t w_wf, w_bt, w_pmic, w_fmd;
    uint32_t sleep_total_ms;
} XrBtMockGpio;

static inline bool xr_bt_mock_gpio_read(void *ctx, uint32_t pad, uint32_t *out)
{
    XrBtMockGpio *m = (XrBtMockGpio *)ctx;
    if (pad == XR_PAD_GPIO_WF_RST)     { *out = m->wf_rst;  return true; }
    if (pad == XR_PAD_GPIO_BT_RST)     { *out = m->bt_rst;  return true; }
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) { *out = m->pmic_en; return true; }
    if (pad == XR_PAD_GPIO_BT_FMD)     { *out = m->fmd;     return true; }
    return false;
}

static inline bool xr_bt_mock_gpio_write(void *ctx, uint32_t pad, bool high)
{
    XrBtMockGpio *m = (XrBtMockGpio *)ctx;
    if (pad == XR_PAD_GPIO_WF_RST)     { m->wf_rst  = high ? 1u : 0u; m->w_wf++;   return true; }
    if (pad == XR_PAD_GPIO_BT_RST)     { m->bt_rst  = high ? 1u : 0u; m->w_bt++;   return true; }
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) { m->pmic_en = high ? 1u : 0u; m->w_pmic++; return true; }
    if (pad == XR_PAD_GPIO_BT_FMD)     { m->fmd     = high ? 1u : 0u; m->w_fmd++;  return true; }
    return false;
}

static inline void xr_bt_mock_sleep_ms(void *ctx, uint32_t ms)
{
    XrBtMockGpio *m = (XrBtMockGpio *)ctx;
    m->sleep_total_ms += ms;
}

/* Compact register-file mock (~220 B stack) keeping selftest frame << 2048 B! */
typedef struct XrBtMockRegFile {
    uint32_t clkgt1, rst2, clkdiv3, peristat0;
    uint32_t iom[6]; /* 0:114, 1:128, 2:129, 3:130, 4:131, 5:084 */
    uint32_t ioc[6]; /* 0:114, 1:128, 2:129, 3:130, 4:131, 5:084 */
    uint32_t lcr, mcr, fcr, dll, dlh, dlf, ier, lsr, iir, usr;
    uint32_t dlf_mask;      /* 0 => default 0x0F (4 bits) */
    uint32_t sim_clk_hz;    /* if > 0, drives simulated now_us per RX byte in loopback */
    uint64_t sim_time_us;
    uint8_t  lb_fifo[64];
    uint32_t lb_head, lb_tail;
    bool     lb_corrupt;
} XrBtMockRegFile;

static inline int xr_bt_m_iom_idx(uint32_t off)
{
    if (off == XR_PERI_IOM_GPIO114_OFF) return 0;
    if (off == XR_PERI_IOM_GPIO128_OFF) return 1;
    if (off == XR_PERI_IOM_GPIO129_OFF) return 2;
    if (off == XR_PERI_IOM_GPIO130_OFF) return 3;
    if (off == XR_PERI_IOM_GPIO131_OFF) return 4;
    if (off == XR_PERI_IOM_GPIO084_OFF) return 5;
    return -1;
}

static inline int xr_bt_m_ioc_idx(uint32_t off)
{
    if (off == XR_PERIR_IOC_GPIO114_OFF) return 0;
    if (off == XR_PERIR_IOC_GPIO128_OFF) return 1;
    if (off == XR_PERIR_IOC_GPIO129_OFF) return 2;
    if (off == XR_PERIR_IOC_GPIO130_OFF) return 3;
    if (off == XR_PERIR_IOC_GPIO131_OFF) return 4;
    if (off == XR_PERIR_IOC_GPIO084_OFF) return 5;
    return -1;
}

static inline uint32_t xr_bt_m_crg_r(void *c, uint32_t off)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    if (off == XR_PERI_CRG_CLKGT1_RO) return r->clkgt1;
    if (off == XR_PERI_CRG_RST2_RO)   return r->rst2;
    if (off == XR_PERI_CRG_CLKDIV3)   return r->clkdiv3;
    if (off == XR_PERI_CRG_PERISTAT0) return r->peristat0;
    return 0u;
}
static inline void xr_bt_m_crg_w(void *c, uint32_t off, uint32_t v)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    if (off == XR_PERI_CRG_CLKDIV3) {
        uint32_t mask = (v >> 16u) & 0xFFFFu;
        r->clkdiv3 = (r->clkdiv3 & ~mask) | (v & mask);
        if ((mask & XR_PERI_CRG_CLKDIV3_DIV_MASK) != 0u) {
            r->peristat0 |= XR_PERI_CRG_PERISTAT0_UART_DONE;
        }
    } else if (off == XR_PERI_CRG_CLKGT1_W1S) {
        r->clkgt1 |= v;
    } else if (off == XR_PERI_CRG_CLKGT1_W1C) {
        r->clkgt1 &= ~v;
    } else if (off == XR_PERI_CRG_RST2_W1S) {
        r->rst2 |= v;
    } else if (off == XR_PERI_CRG_RST2_W1C) {
        r->rst2 &= ~v;
    }
}
static inline uint32_t xr_bt_m_iom_r(void *c, uint32_t off)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    int idx = xr_bt_m_iom_idx(off);
    return (idx >= 0) ? r->iom[idx] : 0u;
}
static inline void xr_bt_m_iom_w(void *c, uint32_t off, uint32_t v)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    int idx = xr_bt_m_iom_idx(off);
    if (idx >= 0) r->iom[idx] = v;
}
static inline uint32_t xr_bt_m_ioc_r(void *c, uint32_t off)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    int idx = xr_bt_m_ioc_idx(off);
    return (idx >= 0) ? r->ioc[idx] : 0u;
}
static inline void xr_bt_m_ioc_w(void *c, uint32_t off, uint32_t v)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    int idx = xr_bt_m_ioc_idx(off);
    if (idx >= 0) r->ioc[idx] = v;
}
static inline uint64_t xr_bt_m_now_us(void *c)
{
    return ((XrBtMockRegFile *)c)->sim_time_us;
}
static inline uint32_t xr_bt_m_uart_r(void *c, uint32_t off)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    if (off == XR_DW_UART_LCR) return r->lcr;
    if (off == XR_DW_UART_MCR) return r->mcr;
    if (off == XR_DW_UART_DLF) return r->dlf;
    if (off == XR_DW_UART_LSR) {
        uint32_t lsr = r->lsr;
        if (r->lb_head != r->lb_tail) lsr |= XR_DW_LSR_DR;
        return lsr;
    }
    if (off == XR_DW_UART_RBR && (r->lcr & XR_DW_LCR_DLAB) == 0u) {
        if (r->lb_head == r->lb_tail) return 0u;
        uint8_t b = r->lb_fifo[r->lb_head];
        r->lb_head = (r->lb_head + 1u) & 63u;
        if (r->sim_clk_hz > 0u) {
            uint32_t dmask = r->dlf_mask ? r->dlf_mask : 0x0Fu;
            uint32_t dbits = 0u, m = dmask;
            while (m != 0u) { dbits++; m >>= 1u; }
            if (dbits == 0u) dbits = 4u;
            uint64_t quot = ((uint64_t)r->dlh << 8u) | (uint64_t)r->dll;
            uint64_t denom = (quot << dbits) + (uint64_t)(r->dlf & dmask);
            if (denom > 0u) {
                /* 10 bit-times per byte in us = 10 * 1e6 * 16 * denom / (sim_clk_hz * 2^dbits) */
                uint64_t byte_us = (160000000ULL * denom) / ((uint64_t)r->sim_clk_hz << dbits);
                if (byte_us == 0u) byte_us = 1u;
                r->sim_time_us += byte_us;
            }
        }
        return b;
    }
    if (off == XR_DW_UART_IIR) return r->iir;
    if (off == XR_DW_UART_USR) return r->usr;
    if (off == XR_DW_UART_UCV) return XR_DW_UART_UCV_EXPECT;
    return 0u;
}
static inline void xr_bt_m_uart_w(void *c, uint32_t off, uint32_t v)
{
    XrBtMockRegFile *r = (XrBtMockRegFile *)c;
    if (off == XR_DW_UART_LCR) r->lcr = v;
    else if (off == XR_DW_UART_MCR) r->mcr = v;
    else if (off == XR_DW_UART_FCR) {
        r->fcr = v;
        if ((v & XR_DW_FCR_CLEAR_RCVR) != 0u) {
            r->lb_head = 0u; r->lb_tail = 0u;
        }
    }
    else if (off == XR_DW_UART_IER) r->ier = v;
    else if (off == XR_DW_UART_DLF) {
        uint32_t dmask = r->dlf_mask ? r->dlf_mask : 0x0Fu;
        r->dlf = v & dmask;
    }
    else if (off == XR_DW_UART_DLL && (r->lcr & XR_DW_LCR_DLAB)) r->dll = v & 0xFFu;
    else if (off == XR_DW_UART_DLH && (r->lcr & XR_DW_LCR_DLAB)) r->dlh = v & 0xFFu;
    else if (off == XR_DW_UART_THR && (r->lcr & XR_DW_LCR_DLAB) == 0u) {
        if ((r->mcr & XR_DW_MCR_LOOP) != 0u) {
            uint32_t next = (r->lb_tail + 1u) & 63u;
            if (next != r->lb_head) {
                r->lb_fifo[r->lb_tail] = (uint8_t)((v & 0xFFu) ^ (r->lb_corrupt ? 0xFFu : 0x00u));
                r->lb_tail = next;
            }
        }
    }
}

typedef struct XrBtMockDwGpioBank {
    uint32_t ddr;
    uint32_t dr;
    uint32_t ver_id;
    uint32_t write_seq[8];
    uint32_t write_count;
    bool     wifi_glitched;
} XrBtMockDwGpioBank;

static inline uint32_t xr_bt_m_dwgpio_r(void *c, uint32_t off)
{
    XrBtMockDwGpioBank *g = (XrBtMockDwGpioBank *)c;
    if (off == XR_CONNV3_DW_GPIO_DDR)    return g->ddr;
    if (off == XR_CONNV3_DW_GPIO_DR0)    return g->dr & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_DR1)    return (g->dr >> 16u) & 0xFFFFu;
    if (off == XR_CONNV3_DW_GPIO_EXT)    return g->dr & g->ddr;
    if (off == XR_CONNV3_DW_GPIO_VER_ID) return g->ver_id;
    return 0u;
}

static inline void xr_bt_m_dwgpio_w(void *c, uint32_t off, uint32_t v)
{
    XrBtMockDwGpioBank *g = (XrBtMockDwGpioBank *)c;
    uint32_t prev_wifi_ext = (g->dr & g->ddr) & ((1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN));
    if (g->write_count < 8u) {
        g->write_seq[g->write_count++] = off;
    }
    if (off == XR_CONNV3_DW_GPIO_DDR) {
        g->ddr = v;
    } else if (off == XR_CONNV3_DW_GPIO_DR0) {
        uint32_t mask = (v >> 16u) & 0xFFFFu;
        g->dr = (g->dr & ~mask) | (v & mask);
    } else if (off == XR_CONNV3_DW_GPIO_DR1) {
        uint32_t mask = ((v >> 16u) & 0xFFFFu) << 16u;
        g->dr = (g->dr & ~mask) | (((v & 0xFFFFu) << 16u) & mask);
    }
    uint32_t now_wifi_ext = (g->dr & g->ddr) & ((1u << XR_GPIO4_BIT_WF_RST) | (1u << XR_GPIO4_BIT_EP_PMIC_EN));
    if (now_wifi_ext != prev_wifi_ext) {
        g->wifi_glitched = true;
    }
}

static inline bool xr_bt_mock_stuck_low_read(void *ctx, uint32_t pad, uint32_t *out)
{
    XrBtMockGpio *m = (XrBtMockGpio *)ctx;
    if (pad == XR_PAD_GPIO_WF_RST)     { *out = m->wf_rst;  return true; }
    if (pad == XR_PAD_GPIO_BT_RST)     { *out = 0u;         return true; } /* physically stuck low! */
    if (pad == XR_PAD_GPIO_EP_PMIC_EN) { *out = m->pmic_en; return true; }
    return false;
}

/*
 * Compact scratch helper so xr_bt_v2_run_selftest_with_scratch keeps stack
 * frame < 1.6 KiB under -Wframe-larger-than=2048 even when fully inlined.
 */
static inline int xr_bt_v2_run_selftest_with_scratch(uint32_t *passed_out,
                                                     XrMt6639PatchImage *img_buf,
                                                     XrBtH4Parser *hp_buf,
                                                     XrBtH4Frame *fr_buf)
{
    uint32_t pass = 0u;
    if (!img_buf || !hp_buf || !fr_buf) {
        if (passed_out) *passed_out = 0u;
        return XR_BT_ERR_ARG;
    }

    /* 1. dw_gpio4 hiword-masked DR encoding for BT_RST (bit 1) — silicon-exact offsets! */
    {
        uint32_t off = 0u, val = 0u;
        if (XR_CONNV3_DW_GPIO_DDR == 0x04u && XR_CONNV3_DW_GPIO_DR0 == 0x08u &&
            XR_CONNV3_DW_GPIO_DR1 == 0x0Cu && XR_CONNV3_DW_GPIO_EXT == 0x50u &&
            xr_connv3_encode_dw_gpio_dr(XR_GPIO4_BIT_BT_RST, true, &off, &val) &&
            off == 0x08u && val == ((1u << 17u) | (1u << 1u))) {
            pass++;
        }
    }

    /* 2. Coexistence: Wi-Fi active & stage=7 -> clean 50ms LOW + 150ms HIGH on ONLY GPIO_114! */
    {
        XrBtMockGpio mg;
        xr_bt_memzero(&mg, sizeof(mg));
        mg.wf_rst = 1u; mg.pmic_en = 1u; mg.bt_rst = 0u;
        XrConnv3HwOps gops = { &mg, xr_bt_mock_gpio_read, xr_bt_mock_gpio_write, xr_bt_mock_sleep_ms };
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, false);
        int rc = xr_connv3_bt_power_on(&arb, &gops, 7u, true);
        if (rc == XR_CONNV3_OK && mg.bt_rst == 1u && mg.w_bt == 2u &&
            mg.w_wf == 0u && mg.w_pmic == 0u &&
            mg.sleep_total_ms == (XR_CONNV3_BT_RST_LOW_HOLD_MS + XR_CONNV3_BT_RST_HIGH_SETTLE_MS) &&
            arb.wifi_owns_pmic) {
            pass++;
        }
    }

    /* 3. Coexistence: Wi-Fi mid-bringup (stage=3) -> returns ERR_WIFI_BUSY with 0 GPIO writes! */
    {
        XrBtMockGpio mg;
        xr_bt_memzero(&mg, sizeof(mg));
        mg.wf_rst = 1u; mg.pmic_en = 1u;
        XrConnv3HwOps gops = { &mg, xr_bt_mock_gpio_read, xr_bt_mock_gpio_write, xr_bt_mock_sleep_ms };
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, false);
        int rc = xr_connv3_bt_power_on(&arb, &gops, 3u, true);
        if (rc == XR_CONNV3_ERR_WIFI_BUSY && mg.w_bt == 0u && mg.w_wf == 0u && mg.w_pmic == 0u) {
            pass++;
        }
    }

    /* 4. Coexistence: BT power-off while Wi-Fi active drops ONLY GPIO_114, NEVER GPIO_115! */
    {
        XrBtMockGpio mg;
        xr_bt_memzero(&mg, sizeof(mg));
        mg.wf_rst = 1u; mg.pmic_en = 1u; mg.bt_rst = 1u;
        XrConnv3HwOps gops = { &mg, xr_bt_mock_gpio_read, xr_bt_mock_gpio_write, xr_bt_mock_sleep_ms };
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, false);
        (void)xr_connv3_bt_power_on(&arb, &gops, 7u, false);
        int rc = xr_connv3_bt_power_off(&arb, &gops, 7u);
        if (rc == XR_CONNV3_OK && mg.bt_rst == 0u && mg.pmic_en == 1u && mg.w_pmic == 0u && mg.w_wf == 0u) {
            pass++;
        }
    }

    /* 5. Guarded GPIO write strictly blocks WF_RST & EP_PMIC_EN while Wi-Fi active */
    {
        XrBtMockGpio mg;
        xr_bt_memzero(&mg, sizeof(mg));
        mg.wf_rst = 1u; mg.pmic_en = 1u;
        XrConnv3HwOps gops = { &mg, xr_bt_mock_gpio_read, xr_bt_mock_gpio_write, xr_bt_mock_sleep_ms };
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, true);
        (void)xr_connv3_probe_live_state(&arb, &gops, NULL, NULL, NULL);
        int r1 = xr_connv3_guarded_gpio_write(&arb, &gops, XR_PAD_GPIO_WF_RST, false);
        int r2 = xr_connv3_guarded_gpio_write(&arb, &gops, XR_PAD_GPIO_EP_PMIC_EN, false);
        if (r1 == XR_CONNV3_ERR_FORBIDDEN_PIN && r2 == XR_CONNV3_ERR_FORBIDDEN_PIN &&
            mg.w_wf == 0u && mg.w_pmic == 0u) {
            pass++;
        }
    }

    /* 6. Security fence rejects secure offsets >= 0x800 (e.g. PERICTRL2 0x9C0) */
    if (xr_bt_offset_is_non_secure(XR_PERI_CRG_CLKGT1_W1S) &&
        xr_bt_offset_is_non_secure(XR_PERI_IOM_GPIO084_OFF) &&
        xr_bt_offset_is_non_secure(XR_PERIR_IOC_GPIO084_OFF) &&
        xr_bt_offset_is_non_secure(XR_PERI_IOM_GPIO131_OFF) &&
        xr_bt_offset_is_non_secure(XR_PERIR_IOC_GPIO131_OFF) &&
        !xr_bt_offset_is_non_secure(0x0800u) &&
        !xr_bt_offset_is_non_secure(0x09C0u)) {
        pass++;
    }

    /* 7. Clock/reset + 2-phase pinmux (RXD stays GPIO PD in Phase 1, UART3_4 PU in Phase 2) */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT;
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        int r1 = xr_bt_uart_enable_clk_rst(&uops);
        int r2 = xr_bt_uart_configure_pins_phase1(&uops);
        uint32_t p1_iom = rf.iom[2] & XR_IOM_MUX_MASK;
        uint32_t p1_ioc = rf.ioc[2] & XR_IOC_PULL_MASK;
        int r3 = xr_bt_uart_configure_pins_phase2_rxd(&uops);
        uint32_t p2_iom = rf.iom[2] & XR_IOM_MUX_MASK;
        uint32_t p2_ioc = rf.ioc[2] & XR_IOC_PULL_MASK;
        if (r1 == XR_BT_OK && r2 == XR_BT_OK && r3 == XR_BT_OK &&
            p1_iom == XR_MUX_FUNC_GPIO && p1_ioc == XR_IOC_PULL_DOWN &&
            p2_iom == XR_MUX_FUNC_UART3_4 && p2_ioc == XR_IOC_PULL_UP) {
            pass++;
        }
    }

    /* 8. Fractional baud divisor @ 238.74 MHz (115200, 4M, 12M within 1.5%) */
    {
        XrBtUartDivisor d1, d4, d12;
        if (xr_bt_uart_calc_divisor(XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_INIT, &d1) &&
            xr_bt_uart_calc_divisor(XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_4M, &d4) &&
            xr_bt_uart_calc_divisor(XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_12M, &d12) &&
            d1.quot == 129u && d4.quot == 3u && d12.quot == 1u) {
            pass++;
        }
    }

    /* 9. DW UART IRQ quirks: IIR_BUSY, RX_TIMEOUT with LSR_DR=0, and LSR=0xFF dead-bus */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        XrBtUartIrqStats st;
        xr_bt_memzero(&st, sizeof(st));
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        rf.iir = XR_DW_IIR_BUSY;
        int c1 = xr_bt_uart_handle_irq(&uops, NULL, 0u, &st);
        rf.iir = XR_DW_IIR_RX_TIMEOUT; rf.lsr = 0u;
        int c2 = xr_bt_uart_handle_irq(&uops, NULL, 0u, &st);
        rf.iir = 0x04u; rf.lsr = 0xFFu;
        int c3 = xr_bt_uart_handle_irq(&uops, NULL, 0u, &st);
        if (c1 == 0 && c2 == 0 && c3 == XR_BT_ERR_DEAD_BUS &&
            st.busy_clears == 1u && st.rx_timeout_war_clears == 1u && st.dead_bus_aborts == 1u) {
            pass++;
        }
    }

    /* 10. WMT GETBAUD & ENABLE CTS/RTS exact wire frames */
    {
        uint8_t gb[16], cr[48];
        int l1 = xr_mt6639_encode_wmt_getbaud(gb, sizeof(gb));
        int l2 = xr_mt6639_encode_wmt_enable_ctsrts(cr, sizeof(cr));
        if (l1 == 9 && gb[5] == 0x04u && gb[8] == 0x02u &&
            l2 == 48 && cr[3] == 0x2Cu && cr[5] == 0x08u && cr[11] == 0x03u && cr[47] == 0xFFu) {
            pass++;
        }
    }

    /* 11. WMT SETBAUD pre-DL (rhw=0 -> 0x03) & post-DL (rhw=1 -> 0x01) at 4M & 12M */
    {
        uint8_t b4_pre[16], b12_post[16];
        int l1 = xr_mt6639_encode_wmt_setbaud(b4_pre, sizeof(b4_pre), XR_BT_BAUD_4M, true, false, false, false);
        int l2 = xr_mt6639_encode_wmt_setbaud(b12_post, sizeof(b12_post), XR_BT_BAUD_12M, true, false, true, false);
        if (l1 == 14 && b4_pre[9] == 0x00u && b4_pre[10] == 0x09u && b4_pre[11] == 0x3Du &&
            b4_pre[12] == 0x40u && b4_pre[13] == 0x03u &&
            l2 == 14 && b12_post[9] == 0x00u && b12_post[10] == 0x1Bu && b12_post[11] == 0xB7u &&
            b12_post[12] == 0x40u && b12_post[13] == 0x01u) {
            pass++;
        }
    }

    /* 12. Exact 62-byte O81A CONNFEM (0x55) wire frame matches running-fdt.dts bit-for-bit */
    {
        XrMt6639ConnfemConfig cfg = xr_mt6639_o81a_connfem_config();
        uint8_t wire[80];
        int flen = xr_mt6639_encode_wmt_connfem(wire, sizeof(wire), &cfg);
        static const uint8_t kExpected62[62] = {
            0x01u, 0x6Fu, 0xFCu, 0x3Au, 0x01u, 0x55u, 0x36u, 0x00u, 0x01u,
            0x02u, 0x01u, 0x33u, 0x00u, 0x0Cu,
            0x00u, 0x03u, 0x00u, 0x01u, 0x02u, 0x00u, 0x02u, 0x04u, 0x00u,
            0x04u, 0x83u, 0x00u, 0x05u, 0x82u, 0x00u, 0x06u, 0x84u, 0x00u,
            0x12u, 0x4Au, 0x00u, 0x0Cu, 0x4Bu, 0x00u, 0x14u, 0x4Cu, 0x00u,
            0x0Eu, 0xCAu, 0x00u, 0x0Fu, 0xCBu, 0x00u, 0x10u, 0xCCu, 0x00u,
            0x03u, 0x03u, 0x01u, 0x00u, 0x81u, 0x80u, 0x80u, 0x80u,
            0x00u, 0x00u, 0x00u, 0x00u
        };
        if (flen == 62 && xr_bt_memeq(wire, kExpected62, 62u)) {
            pass++;
        }
    }

    /* 13. Patch V2 62B DL header & 10B PATCH_PHASE3 & WMT POWER ON encoders */
    {
        uint8_t spec[52], dl[64], p3[16], po[16];
        xr_bt_memzero(spec, sizeof(spec));
        xr_bt_put_le32(spec, 0xE0900000u);
        int l1 = xr_mt6639_encode_patch_v2_dl_hdr(dl, sizeof(dl), spec);
        int l2 = xr_mt6639_encode_patch_phase3(p3, sizeof(p3));
        int l3 = xr_mt6639_encode_wmt_power_on(po, sizeof(po));
        if (l1 == 62 && dl[3] == 0x3Au && dl[6] == 0x36u && xr_bt_get_le32(dl + 10u) == 0xE0900000u &&
            l2 == 10 && p3[0] == 0x02u && p3[9] == 0x03u &&
            l3 == 10 && po[5] == 0x06u && po[9] == 0x01u) {
            pass++;
        }
    }

    /* 14. Synthetic Patch V2 LE firmware parser & bounds-check rejection */
    {
        uint8_t synth[0x100];
        xr_bt_memzero(synth, sizeof(synth));
        xr_bt_put_le32(synth + XR_MT6639_FW_HDR_SIZE + 12u, 1u);
        uint8_t *s0 = synth + XR_MT6639_FW_SEC_MAP_OFF;
        xr_bt_put_le32(s0 + 0u,  0x00010002u);
        xr_bt_put_le32(s0 + 4u,  0x000000C0u);
        xr_bt_put_le32(s0 + 8u,  32u);
        xr_bt_put_le32(s0 + 12u, 0x00900000u);
        xr_bt_put_le32(s0 + 16u, 32u);
        xr_bt_put_le32(s0 + 28u, 0x00000002u);
        xr_bt_put_le32(s0 + 32u, 0x00000101u);
        int ok = xr_mt6639_parse_patch_v2(synth, sizeof(synth), img_buf);
        bool parsed_ok = (ok == XR_BT_OK && img_buf->section_num == 1u &&
                          img_buf->boot_section_count == 1u &&
                          img_buf->boot_total_bytes == 32u &&
                          img_buf->sections[0].dma_flag == 1u);
        xr_bt_put_le32(s0 + 16u, 0x00100000u);
        int rej = xr_mt6639_parse_patch_v2(synth, sizeof(synth), img_buf);
        if (parsed_ok && rej == XR_BT_ERR_FW_PARSE) {
            pass++;
        }
    }

    /* 15. H4 parser strips leading 0xFF/0x00 sleeper noise and reassembles HCI Event */
    {
        xr_bt_h4_parser_init(hp_buf);
        static const uint8_t kStream[] = {
            0xFFu, 0x00u, 0xFFu,
            0x04u, 0x0Eu, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u
        };
        int done = 0;
        for (size_t i = 0u; i < sizeof(kStream); ++i) {
            done = xr_bt_h4_parser_feed(hp_buf, kStream[i], fr_buf);
        }
        if (done == 1 && fr_buf->pkt_type == XR_H4_PKT_EVT && fr_buf->len == 7u &&
            hp_buf->noise_bytes_stripped == 3u && hp_buf->frames_completed == 1u) {
            pass++;
        }
    }

    /* 16. H4 parser handles oversized frame rejection cleanly without OOB */
    {
        xr_bt_h4_parser_init(hp_buf);
        static const uint8_t kBigAcl[5] = { 0x02u, 0x01u, 0x00u, 0xFFu, 0x7Fu };
        int done = 0;
        for (size_t i = 0u; i < sizeof(kBigAcl); ++i) {
            done |= xr_bt_h4_parser_feed(hp_buf, kBigAcl[i], fr_buf);
        }
        if (done == 0 && hp_buf->malformed_resets == 1u && hp_buf->state == 0u) {
            pass++;
        }
    }

    /* 17. 24A446 bluetoothd UART.SK setsockopt(0x800C5414) ring geometry decoder */
    {
        uint8_t opt12[12];
        xr_bt_put_le32(opt12 + 0u, 1024u);
        xr_bt_put_le32(opt12 + 4u, 63u);
        xr_bt_put_le32(opt12 + 8u, 63u);
        XrBtUartSkRingCfg cfg;
        bool ok  = xr_bt_parse_uart_sk_ring_opt(XR_DARWIN_UARTSK_OPT_SET_RING, opt12, 12u, &cfg);
        bool bad = xr_bt_parse_uart_sk_ring_opt(XR_DARWIN_UARTSK_OPT_SET_RING, opt12, 8u, &cfg);
        if (ok && !bad && cfg.slot_size == 1024u && cfg.rx_slots == 63u && cfg.tx_slots == 63u) {
            pass++;
        }
    }

    /* 18. Slice 2A Local Version manufacturer rewrite (0x0046 MTK -> 0x000F Broadcom) */
    {
        uint8_t evt[15] = {
            0x04u, 0x0Eu, 0x0Cu, 0x01u, 0x01u, 0x10u, 0x00u,
            0x0Cu, 0x01u, 0x00u, 0x0Cu, 0x46u, 0x00u, 0x02u, 0x00u
        };
        if (xr_bt_rewrite_local_version_mfr(evt, sizeof(evt), XR_HCI_MFR_BROADCOM) &&
            xr_bt_get_le16(evt + 11u) == XR_HCI_MFR_BROADCOM) {
            pass++;
        }
    }

    /* 19. bt@2.2 Defect #1 regression: register-level dw_gpio4 DR0(0x08) before DDR(0x04), 0 Wi-Fi glitches! */
    {
        XrBtMockDwGpioBank g4;
        xr_bt_memzero(&g4, sizeof(g4));
        g4.ver_id = XR_CONNV3_DW_GPIO_VER1;
        g4.ddr = (1u << 0u) | (1u << 2u) | (1u << 16u);
        g4.dr  = (1u << 0u) | (1u << 2u);
        bool in_ok  = xr_connv3_dw_gpio_set_input_bit(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g4, XR_GPIO4_BIT_UART3_RXD);
        bool wf_blk = !xr_connv3_dw_gpio_write_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g4, XR_GPIO4_BIT_WF_RST, false);
        bool bt_ok  = xr_connv3_dw_gpio_write_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g4, XR_GPIO4_BIT_BT_RST, true);
        uint32_t ext = xr_bt_m_dwgpio_r(&g4, XR_CONNV3_DW_GPIO_EXT);
        if (xr_connv3_is_valid_gpio_ver(g4.ver_id) && in_ok && wf_blk && bt_ok &&
            !g4.wifi_glitched && (g4.ddr & (1u << 16u)) == 0u &&
            ext == ((1u << 0u) | (1u << 1u) | (1u << 2u)) &&
            g4.write_count == 3u &&
            g4.write_seq[1] == XR_CONNV3_DW_GPIO_DR0 &&
            g4.write_seq[2] == XR_CONNV3_DW_GPIO_DDR) {
            pass++;
        }
    }

    /* 20. bt@2.2 Defect #2 regression: PERI_CRG_CLKDIV3 (0x020C) SC_GT_CLK_UART + DIV=6 + live Hz math */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.clkdiv3 = (1u << 13u) | (5u << 6u);
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        uint32_t clk_hz = 0u, d_before = 0u, d_after = 0u;
        int rc = xr_bt_uart_enable_clk_rst_ex(&uops, &clk_hz, &d_before, &d_after);
        uint32_t expected_div6  = xr_bt_uart_calc_clk_hz(6u);
        uint32_t expected_div15 = xr_bt_uart_calc_clk_hz(15u);
        if (rc == XR_BT_OK && d_before == ((1u << 13u) | (5u << 6u)) &&
            (d_after & XR_PERI_CRG_CLKDIV3_SC_GT_UART) != 0u &&
            (d_after & XR_PERI_CRG_CLKDIV3_DIV_MASK) == 6u &&
            (d_after & ((1u << 13u) | (0x3Fu << 6u))) == ((1u << 13u) | (5u << 6u)) &&
            clk_hz == 238738286u && expected_div6 == 238738286u && expected_div15 == 104448000u) {
            pass++;
        }
    }

    /* 21. bt@2.2/v2.3 regression: 33-byte dwuart3 MCR.LOOP loopback pass/fail & clean restore */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT;
        rf.mcr = XR_DW_MCR_BASE;
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        int ok_rc = xr_bt_uart_loopback_probe(&uops);
        bool mcr_clean = ((rf.mcr & XR_DW_MCR_LOOP) == 0u && (rf.mcr & XR_DW_MCR_BASE) == XR_DW_MCR_BASE);
        rf.lb_corrupt = true;
        int fail_rc = xr_bt_uart_loopback_probe(&uops);
        bool mcr_clean2 = ((rf.mcr & XR_DW_MCR_LOOP) == 0u);
        if (ok_rc == XR_BT_OK && mcr_clean && fail_rc == XR_BT_ERR_LOOPBACK && mcr_clean2) {
            pass++;
        }
    }

    /* 22. bt@2.2 Defect #1 guard: power_on fails fast if physical BT_RST EXT_PORTA stays 0 */
    {
        XrBtMockGpio mg;
        xr_bt_memzero(&mg, sizeof(mg));
        mg.wf_rst = 1u; mg.pmic_en = 1u; mg.bt_rst = 0u;
        XrConnv3HwOps gops = { &mg, xr_bt_mock_stuck_low_read, xr_bt_mock_gpio_write, xr_bt_mock_sleep_ms };
        XrConnv3Arbiter arb;
        xr_connv3_arbiter_init(&arb, false);
        int rc = xr_connv3_bt_power_on(&arb, &gops, 7u, true);
        if (rc == XR_CONNV3_ERR_GPIO_FAIL && !arb.bt_rst_high && !arb.bt_rst_phys &&
            mg.w_wf == 0u && mg.w_pmic == 0u) {
            pass++;
        }
    }

    /* 23. bt@2.3 Dynamic DW_UART_DLF probe (4-bit & 6-bit) + generalized divisor math */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.dlf_mask = 0x3Fu; /* 6-bit DLF */
        rf.dlf = 0x15u;
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        uint32_t b6 = xr_bt_uart_probe_dlf_bits(&uops);
        bool restored = (rf.dlf == 0x15u);
        rf.dlf_mask = 0x0Fu; /* 4-bit DLF */
        uint32_t b4 = xr_bt_uart_probe_dlf_bits(&uops);
        XrBtUartDivisor d6;
        bool div_ok = xr_bt_uart_calc_divisor_ex(XR_BT_DWUART3_CLK_HZ, XR_BT_BAUD_4M, 6u, &d6);
        /* 238,738,286 / (16 * 4,000,000) = 3.730286 -> quot=3, dlf=round(0.730286 * 64) = 47 */
        if (b6 == 6u && restored && b4 == 4u && div_ok && d6.quot == 3u && d6.dlf == 47u) {
            pass++;
        }
    }

    /* 24. bt@2.3 Timed MCR.LOOP clock measurement (both nominal 238.74M and 38.4M/7 mismatch!) */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.lsr        = XR_DW_LSR_THRE | XR_DW_LSR_TEMT;
        rf.dlf_mask   = 0x0Fu;
        rf.sim_clk_hz = 238738286u; /* Nominal */
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, xr_bt_m_now_us
        };
        (void)xr_bt_uart_set_baud_ex(&uops, 238738286u, XR_BT_BAUD_INIT, 4u, false);
        uint32_t dt1 = 0u, b1 = 0u, c1 = 0u;
        int r1 = xr_bt_uart_timed_loopback_probe(&uops, 238738286u, XR_BT_BAUD_INIT, 4u, &dt1, &b1, &c1);
        /* Now simulate actual silicon running at 38.4 MHz / 7 = 5,485,714 Hz while programmed for 238.74M! */
        rf.sim_clk_hz = 5485714u;
        uint32_t dt2 = 0u, b2 = 0u, c2 = 0u;
        int r2 = xr_bt_uart_timed_loopback_probe(&uops, 238738286u, XR_BT_BAUD_INIT, 4u, &dt2, &b2, &c2);
        if (r1 == XR_BT_OK && b1 >= 113000u && b1 <= 117500u &&
            c1 >= 234000000u && c1 <= 243000000u &&
            r2 == XR_BT_OK && b2 >= 2550u && b2 <= 2750u &&
            c2 >= 5300000u && c2 <= 5650000u) {
            pass++;
        }
    }

    /* 25. bt@2.3 PAD_GPIO_084 (BT_FIND_MY_PHONE) guarded dw_gpio3 bit-3-only pulse */
    {
        XrBtMockDwGpioBank g3;
        xr_bt_memzero(&g3, sizeof(g3));
        g3.ver_id = XR_CONNV3_DW_GPIO_VER1;
        g3.ddr    = (1u << 0u) | (1u << 7u); /* unrelated dw_gpio3 pins */
        g3.dr     = (1u << 0u) | (1u << 7u);
        bool blk0 = !xr_connv3_dw_gpio3_write_fmd_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g3, 0u, false);
        bool blk7 = !xr_connv3_dw_gpio3_write_fmd_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g3, 7u, false);
        bool hi_ok = xr_connv3_dw_gpio3_write_fmd_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g3, XR_GPIO3_BIT_BT_FMD, true);
        uint32_t ext_hi = xr_bt_m_dwgpio_r(&g3, XR_CONNV3_DW_GPIO_EXT);
        bool lo_ok = xr_connv3_dw_gpio3_write_fmd_pin(xr_bt_m_dwgpio_r, xr_bt_m_dwgpio_w, &g3, XR_GPIO3_BIT_BT_FMD, false);
        uint32_t ext_lo = xr_bt_m_dwgpio_r(&g3, XR_CONNV3_DW_GPIO_EXT);
        if (blk0 && blk7 && hi_ok && lo_ok &&
            ext_hi == ((1u << 0u) | (1u << 3u) | (1u << 7u)) &&
            ext_lo == ((1u << 0u) | (1u << 7u))) {
            pass++;
        }
    }

    /* 26. bt@2.3 RX noise/LSR visibility: 0x00/0xFF noise & FE/BI are counted and captured raw! */
    {
        XrBtMockRegFile rf;
        xr_bt_memzero(&rf, sizeof(rf));
        rf.lsr = XR_DW_LSR_THRE | XR_DW_LSR_TEMT | XR_DW_LSR_FE;
        rf.lb_fifo[0] = 0x00u;
        rf.lb_fifo[1] = 0xFFu;
        rf.lb_fifo[2] = 0x04u;
        rf.lb_head = 0u;
        rf.lb_tail = 3u;
        XrBtUartHwOps uops = {
            &rf, xr_bt_m_crg_r, xr_bt_m_crg_w, xr_bt_m_iom_r, xr_bt_m_iom_w,
            xr_bt_m_ioc_r, xr_bt_m_ioc_w, xr_bt_m_uart_r, xr_bt_m_uart_w, NULL, NULL, NULL
        };
        uint8_t out[4], raw[8];
        uint8_t raw_len = 0u;
        size_t got = 0u;
        uint32_t n00 = 0u, nff = 0u, lsr_err = 0u;
        int rc = xr_bt_uart_rx_poll_exact_diag(&uops, out, 2u, 1u, true, &got,
                                               &n00, &nff, &lsr_err, raw, &raw_len, sizeof(raw));
        if (rc == XR_BT_ERR_RX_TIMEOUT && got == 1u && out[0] == 0x04u &&
            n00 == 1u && nff == 1u && lsr_err == XR_DW_LSR_FE &&
            raw_len == 3u && raw[0] == 0x00u && raw[1] == 0xFFu && raw[2] == 0x04u) {
            pass++;
        }
    }

    /* 27. bt@2.4 MT6639 BAR0 single-address write fence (ONLY 0x70028610; refuses WF & cmdbt!) */
    if (xr_mt6639_bt_rgu_write_allowed(XR_MT6639_CB_RGU_BT_SUBSYS_RST) &&
        !xr_mt6639_bt_rgu_write_allowed(XR_MT6639_CB_RGU_WF_SUBSYS_RST) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C000010u) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C000020u) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C000404u) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C050000u) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C02100Cu) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C024208u) &&
        !xr_mt6639_bt_rgu_write_allowed(0x7C060010u) &&
        xr_mt6639_bt_rgu_is_valid_ver(XR_MT6639_CONN_VER_E1) &&
        xr_mt6639_bt_rgu_is_valid_ver(XR_MT6639_CONN_VER_E2) &&
        !xr_mt6639_bt_rgu_is_valid_ver(0xFFFFFFFFu) &&
        !xr_mt6639_bt_rgu_is_valid_val(0xFFFFFFFFu) &&
        !xr_mt6639_bt_rgu_is_valid_val(0xDEAD0001u)) {
        pass++;
    }

    /* 28. bt@2.4 Bit-preserving 0x70028610 RMW math (preserves bit 6 BYPASS_WFDMA_2_SLP_PROT!) */
    {
        /* Case A: bit 6 == 1 (matches mt6639.c 0x10340) */
        uint32_t a1 = xr_mt6639_bt_rgu_compute_assert(0x00010340u);
        uint32_t d1 = xr_mt6639_bt_rgu_compute_deassert(0x00010340u);
        /* Case B: bit 6 == 0 (MUST stay 0, NEVER flip WFDMA sleep-protect!) */
        uint32_t a0 = xr_mt6639_bt_rgu_compute_assert(0x00000300u);
        uint32_t d0 = xr_mt6639_bt_rgu_compute_deassert(0x00000300u);
        if (a1 == 0x00010351u && d1 == 0x000103C0u &&
            a0 == 0x00010311u && d0 == 0x00010380u) {
            pass++;
        }
    }

    /* 29. bt@2.4 Guarded RGU pulse executes 10ms assert + 150ms deassert & preserves WF RGU */
    {
        XrBtMockMtRgu mr;
        xr_bt_memzero(&mr, sizeof(mr));
        mr.conn_ver = XR_MT6639_CONN_VER_E2;
        mr.rgu_wf   = 0x00010340u;
        mr.rgu_bt   = 0x00010340u;
        XrBtMtRguOps rops = {
            &mr, xr_bt_m_rgu_ver, xr_bt_m_rgu_r, xr_bt_m_rgu_w,
            xr_bt_m_rgu_snap, xr_bt_m_rgu_sleep
        };
        uint32_t pre = 0u, post = 0u;
        int rc = xr_mt6639_bt_rgu_pulse(&rops, 7u, true, &pre, &post);
        if (rc == XR_BT_OK && pre == 0x00010340u && post == 0x000103C0u &&
            mr.write_count == 2u && mr.write_seq[0] == 0x00010351u &&
            mr.write_seq[1] == 0x000103C0u && mr.rgu_wf == 0x00010340u &&
            mr.forbidden_writes == 0u && mr.snap_calls == 1u &&
            mr.sleep_ms_total == (XR_MT6639_BT_RGU_ASSERT_HOLD_MS + XR_MT6639_BT_RGU_SETTLE_MS)) {
            pass++;
        }
    }

    /* 30. bt@2.4 RGU kill-switch (bt.rgu_kick=0), PCIe busy, wrong ver, & dead-bus -> 0 writes! */
    {
        XrBtMockMtRgu mr;
        xr_bt_memzero(&mr, sizeof(mr));
        mr.conn_ver = XR_MT6639_CONN_VER_E2;
        mr.rgu_bt   = 0x00010340u;
        XrBtMtRguOps rops = {
            &mr, xr_bt_m_rgu_ver, xr_bt_m_rgu_r, xr_bt_m_rgu_w,
            xr_bt_m_rgu_snap, xr_bt_m_rgu_sleep
        };
        int r_off  = xr_mt6639_bt_rgu_pulse(&rops, 7u, false, NULL, NULL);
        int r_busy = xr_mt6639_bt_rgu_pulse(&rops, 3u, true, NULL, NULL);
        int r_qemu = xr_mt6639_bt_rgu_pulse(&rops, XR_CONNV3_PCIE_STAGE_QEMU, true, NULL, NULL);
        mr.conn_ver = 0xFFFFFFFFu;
        int r_ver  = xr_mt6639_bt_rgu_pulse(&rops, 7u, true, NULL, NULL);
        mr.conn_ver = XR_MT6639_CONN_VER_E2;
        mr.rgu_bt   = 0xFFFFFFFFu;
        int r_dead = xr_mt6639_bt_rgu_pulse(&rops, 7u, true, NULL, NULL);
        if (r_off == XR_BT_ERR_RGU_FENCE && r_busy == XR_BT_ERR_WIFI_BUSY &&
            r_qemu == XR_BT_ERR_WIFI_BUSY && r_ver == XR_BT_ERR_DEAD_BUS &&
            r_dead == XR_BT_ERR_DEAD_BUS && mr.write_count == 0u && mr.snap_calls == 0u) {
            pass++;
        }
    }

    /* 31. bt@2.5 Cold-boot RGU fast-path predicate: fires on bit7==0, 0 writes on warm bit7==1 */
    if (xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0x00010340u, true, 7u) &&
        xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E1, 0x00000300u, true, 7u) &&
        !xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0x000103C0u, true, 7u) &&
        !xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0x00010340u, false, 7u) &&
        !xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0x00010340u, true, 3u) &&
        !xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0x00010340u, true, XR_CONNV3_PCIE_STAGE_QEMU) &&
        !xr_mt6639_bt_rgu_needs_fastpath(0xFFFFFFFFu, 0x00010340u, true, 7u) &&
        !xr_mt6639_bt_rgu_needs_fastpath(XR_MT6639_CONN_VER_E2, 0xFFFFFFFFu, true, 7u)) {
        pass++;
    }

    /* 32. bt@2.5 Cold-boot RGU fast-path bit-6=0 preservation end-to-end math */
    {
        XrBtMockMtRgu mr;
        xr_bt_memzero(&mr, sizeof(mr));
        mr.conn_ver = XR_MT6639_CONN_VER_E2;
        mr.rgu_wf   = 0x00010380u;
        mr.rgu_bt   = 0x00000300u; /* bit 6 == 0, bit 7 == 0 */
        XrBtMtRguOps rops = {
            &mr, xr_bt_m_rgu_ver, xr_bt_m_rgu_r, xr_bt_m_rgu_w,
            xr_bt_m_rgu_snap, xr_bt_m_rgu_sleep
        };
        uint32_t pre = 0u, post = 0u;
        bool need_before = xr_mt6639_bt_rgu_needs_fastpath(mr.conn_ver, mr.rgu_bt, true, 7u);
        int rc = xr_mt6639_bt_rgu_pulse(&rops, 7u, true, &pre, &post);
        bool need_after = xr_mt6639_bt_rgu_needs_fastpath(mr.conn_ver, mr.rgu_bt, true, 7u);
        if (need_before && rc == XR_BT_OK && !need_after &&
            pre == 0x00000300u && post == 0x00010380u &&
            (post & XR_MT6639_BT_RGU_WFDMA2_SLP_BYPASS) == 0u &&
            mr.rgu_wf == 0x00010380u && mr.forbidden_writes == 0u) {
            pass++;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == XR_BT_V2_SELFTEST_TOTAL) ? XR_BT_OK : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_BT_UART_CORE_V2_H */
