/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMt6639Core.h — Pure C11 Core for MediaTek MT6639 (14c3:6639) on XRING O1 PCIe1
 *
 * Verified verbatim against references/violin-v-oss (wlan/core/gen4m):
 *   - chips/mt6639/mt6639.c (mt6639_bus2chip_cr_mapping, set_cbinfra_remap, mt6639_mcu_init,
 *     mt6639WfdmaManualPrefetch, mt6639WpdmaConfig, mt6639_fw_dl_ops)
 *   - chips/common/fw_dl.c (Patch Format V2, Connac RAM tailer, TX16 raw FWDL scatter)
 *   - include/chips/mt6639.h + include/chips/fw_dl.h + include/nic_init_cmd_event.h
 *   - include/wsys_cmd_handler_fw.h + include/nic_cmd_event.h (GET_NIC_CAPABILITY_V2)
 *   - chips/common/cmm_asic_connac3x.c (LPCTL Driver Own, WFDMA control, Init/Cmd TXD)
 *
 * Zero XNU/IOKit/Linux dependencies; testable standalone on host with ASan + UBSan.
 */
#ifndef XRING_MT6639_CORE_H
#define XRING_MT6639_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "XringMt6639Nvram.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. MT6639 Chip / CODA Register Constants (IS_MOBILE_SEGMENT = 1)
 * ========================================================================= */
#define MT6639_PCI_VID_DID                       0x663914C3u
#define MT6639_EXPECTED_CHIP_ID                  0x6639u
#define MT6639_CONNINFRA_VER_E1                  0x03010001u
#define MT6639_CONNINFRA_VER_E2                  0x03010002u
#define MT6639_WF_VERSION_ID                     0x03010001u
#define MT6639_MCU_IDLE_ROMCODE                  0x00001D1Eu
#define MT6639_WIFI_FUNC_READY_BITS              0x00000003u /* WIFI_FUNC_NO_CR4_READY_BITS */

/* Remapping constants (mt6639.h + cmm_asic_connac3x.h) */
#define MT6639_CONN_INFRA_REMAPPING_OFFSET       0x64000000u
#define MT6639_PCIE2AP_REMAP_BASE_ADDR           0x00060000u
#define MT6639_AP2WF_REMAP_BASE_ADDR             0x7C500000u

/* PCIe MAC IREG (0x74030000 -> BAR0 + 0x1D0000) */
#define MT6639_PCIE_MAC_BRIDGE_VER               0x74030000u
#define MT6639_PCIE_MAC_HW_DATE_CODE             0x7403001Cu
#define MT6639_PCIE_MAC_IMASK_HOST               0x74030188u
#define MT6639_PCIE_MAC_ISTATUS_HOST             0x7403018Cu

/* CBTOP / CB_INFRA (0x70020000 -> BAR0 + 0x1F0000) */
#define MT6639_CB_INFRA_CRYPTO_MCU_OWN           0x70025030u
#define MT6639_CB_INFRA_CRYPTO_MCU_OWN_SET       0x70025034u
#define MT6639_CB_INFRA_PCIE_REMAP_WF            0x70026554u
#define MT6639_CB_INFRA_PCIE_REMAP_WF_BT         0x70026558u
#define MT6639_CB_INFRA_RGU_WF_SUBSYS_RST        0x70028600u

/* CONN_INFRA CFG / HOST_CSR_TOP / BUS_CR_VON / MCU_BUS_CR */
#define MT6639_CONN_CFG_IP_VERSION               0x7C011000u
#define MT6639_CONN_BUS_VON_PCIE2AP_REMAP_0_76   0x7C02100Cu
#define MT6639_CONN_BUS_VON_PCIE2AP_REMAP_1_BA   0x7C021034u
#define MT6639_CONN_HOST_CSR_WF_BN0_LPCTL        0x7C060010u
#define MT6639_CONN_HOST_CSR_WF_BN0_IRQ_STAT     0x7C060014u
#define MT6639_CONN_CFG_ON_CONN_ON_MISC          0x7C0600F0u
#define MT6639_CONN_CFG_ON_CONN_ON_EMI_ADDR      0x7C060D0Cu /* static BAR0 + 0x0E0D0C */
#define MT6639_EMI_SIZE_ADDR                     0x7C05B2E0u /* MCU_SW_CR_BASE + 0x1E0 (L1 remap 0x1805) */
#define MT6639_CONN_HOST_CSR_WAKEPU_TOP          0x7C0601A0u
#define MT6639_CONN_HOST_CSR_CONNSYS_PWR_STATES  0x7C060A10u
#define MT6639_WF_TOP_CFG_ON_ROMCODE_INDEX       0x81021604u
#define MT6639_CONN_MCU_BUS_AP2WF_REMAP_1        0x830C0120u

/* CONN_DBG_CTL (0x7C023000 -> static BAR0 + 0x0D3000, conn_dbg_ctl.h + dbg_mt6639.c) */
#define MT6639_CONN_DBG_CTL_BASE                 0x7C023000u
#define MT6639_CONN_DBG_CTL_WF_MCU_DBGOUT_SEL    (MT6639_CONN_DBG_CTL_BASE + 0x604u)
#define MT6639_CONN_DBG_CTL_WF_MCU_GPR_LOG       (MT6639_CONN_DBG_CTL_BASE + 0x608u)
#define MT6639_CONN_DBG_CTL_WF_MCU_PC_LOG_SEL    (MT6639_CONN_DBG_CTL_BASE + 0x60Cu)
#define MT6639_CONN_DBG_CTL_WF_MCU_PC_LOG        (MT6639_CONN_DBG_CTL_BASE + 0x610u)
#define MT6639_CONN_DBG_CTL_WF_MCU_GPR_LOG_SEL   (MT6639_CONN_DBG_CTL_BASE + 0x614u)
#define MT6639_CONN_DBG_CURRENT_PC_IDX           0x22u       /* dbg_mt6639.c:2886 */

/* L2-mapped TOP HCR / HVR / FVR */
#define MT6639_TOP_HCR                           0x88000000u
#define MT6639_TOP_HVR                           0x88000000u
#define MT6639_TOP_FVR                           0x88000004u

/* LPCTL bits (mt66xx_reg.h:897-899) */
#define MT6639_LPCR_HOST_SET_OWN                 (1u << 0u)
#define MT6639_LPCR_HOST_CLR_OWN                 (1u << 1u)
#define MT6639_LPCR_AP_HOST_OWNER_STATE_SYNC     (1u << 2u)

/* WFDMA0 Host DMA (0x7C024000 -> BAR0 + 0x0D4000) */
#define MT6639_WFDMA0_BASE                       0x7C024000u
#define MT6639_WFDMA0_HOST_INT_STA               (MT6639_WFDMA0_BASE + 0x200u)
#define MT6639_WFDMA0_HOST_INT_ENA               (MT6639_WFDMA0_BASE + 0x204u)
#define MT6639_WFDMA0_GLO_CFG                    (MT6639_WFDMA0_BASE + 0x208u)
#define MT6639_WFDMA0_RST_DTX_PTR                (MT6639_WFDMA0_BASE + 0x20Cu)
#define MT6639_WFDMA0_RST_DRX_PTR                (MT6639_WFDMA0_BASE + 0x280u)
#define MT6639_WFDMA0_PAUSE_RX_Q_TH10            (MT6639_WFDMA0_BASE + 0x260u)
#define MT6639_WFDMA0_PAUSE_RX_Q_TH54            (MT6639_WFDMA0_BASE + 0x268u)
#define MT6639_WFDMA0_PAUSE_RX_Q_TH1110          (MT6639_WFDMA0_BASE + 0x274u)
#define MT6639_WFDMA0_PAUSE_RX_Q_TH_DEFAULT      0x00020002u /* mt6639ConfigWfdmaRxRingThreshold */
#define MT6639_WFDMA0_PAUSE_RX_Q_TH_HIGH_TPUT    0x00010001u /* mt6639.c:2144 high-tput data RXQ */
#define MT6639_WFDMA0_GLO_CFG_EXT0               (MT6639_WFDMA0_BASE + 0x2B0u)
#define MT6639_WFDMA0_GLO_CFG_EXT1               (MT6639_WFDMA0_BASE + 0x2B4u)
#define MT6639_WFDMA0_GLO_CFG_EXT2               (MT6639_WFDMA0_BASE + 0x2B8u)

#define MT6639_WFDMA0_TX_RING0_CTRL0             (MT6639_WFDMA0_BASE + 0x300u)
#define MT6639_WFDMA0_TX_RING15_CTRL0            (MT6639_WFDMA0_BASE + 0x3F0u)
#define MT6639_WFDMA0_TX_RING16_CTRL0            (MT6639_WFDMA0_BASE + 0x400u)
#define MT6639_WFDMA0_RX_RING4_CTRL0             (MT6639_WFDMA0_BASE + 0x540u)
#define MT6639_WFDMA0_RX_RING5_CTRL0             (MT6639_WFDMA0_BASE + 0x550u)
#define MT6639_WFDMA0_RX_RING6_CTRL0             (MT6639_WFDMA0_BASE + 0x560u)
#define MT6639_WFDMA0_RX_RING7_CTRL0             (MT6639_WFDMA0_BASE + 0x570u)

/* HIF DMASHDL (0x7C026000 -> static BAR0 + 0x0D6000, wf_hif_dmashdl_top.h) */
#define MT6639_DMASHDL_BASE                      0x7C026000u
#define MT6639_DMASHDL_OPTIONAL_CONTROL          (MT6639_DMASHDL_BASE + 0x08u)
#define MT6639_DMASHDL_PAGE_SETTING              (MT6639_DMASHDL_BASE + 0x0Cu)
#define MT6639_DMASHDL_REFILL_CONTROL            (MT6639_DMASHDL_BASE + 0x10u)
#define MT6639_DMASHDL_PACKET_MAX_SIZE           (MT6639_DMASHDL_BASE + 0x1Cu)
#define MT6639_DMASHDL_GROUP0_CONTROL            (MT6639_DMASHDL_BASE + 0x20u)
#define MT6639_DMASHDL_QUEUE_MAPPING0            (MT6639_DMASHDL_BASE + 0x60u)
#define MT6639_DMASHDL_HIF_SCHEDULER_SETTING0    (MT6639_DMASHDL_BASE + 0x70u)

#define MT6639_WFDMA0_TX_RING0_EXT_CTRL          (MT6639_WFDMA0_BASE + 0x600u)
#define MT6639_WFDMA0_TX_RING15_EXT_CTRL         (MT6639_WFDMA0_BASE + 0x63Cu)
#define MT6639_WFDMA0_TX_RING16_EXT_CTRL         (MT6639_WFDMA0_BASE + 0x640u)
#define MT6639_WFDMA0_RX_RING4_EXT_CTRL          (MT6639_WFDMA0_BASE + 0x690u)
#define MT6639_WFDMA0_RX_RING5_EXT_CTRL          (MT6639_WFDMA0_BASE + 0x694u)
#define MT6639_WFDMA0_RX_RING6_EXT_CTRL          (MT6639_WFDMA0_BASE + 0x698u)
#define MT6639_WFDMA0_RX_RING7_EXT_CTRL          (MT6639_WFDMA0_BASE + 0x69Cu)

/* WPDMA_GLO_CFG bits (wf_wfdma_host_dma0.h:1810-1889) */
#define MT6639_GLO_CFG_TX_DMA_EN                 (1u << 0u)
#define MT6639_GLO_CFG_TX_DMA_BUSY               (1u << 1u)
#define MT6639_GLO_CFG_RX_DMA_EN                 (1u << 2u)
#define MT6639_GLO_CFG_RX_DMA_BUSY               (1u << 3u)
#define MT6639_GLO_CFG_TX_WB_DDONE               (1u << 6u)
#define MT6639_GLO_CFG_FIFO_LITTLE_ENDIAN        (1u << 12u)
#define MT6639_GLO_CFG_CSR_RX_WB_DDONE           (1u << 13u)
#define MT6639_GLO_CFG_CSR_DISP_BASE_CHAIN_EN    (1u << 15u)
#define MT6639_GLO_CFG_CSR_LBK_RX_Q_SEL_EN       (1u << 20u)
#define MT6639_GLO_CFG_OMIT_RX_INFO_PFET2        (1u << 21u)
#define MT6639_GLO_CFG_OMIT_TX_INFO              (1u << 28u)
#define MT6639_GLO_CFG_CLK_GATE_DIS              (1u << 30u)

/* ROM INIT CMD / EVENT constants (nic_init_cmd_event.h + wsys_cmd_handler_fw.h) */
#define MT6639_INIT_CMD_ID_DOWNLOAD_CONFIG       0x01u
#define MT6639_INIT_CMD_ID_WIFI_START            0x02u
#define MT6639_INIT_CMD_ID_ACCESS_REG            0x03u
#define MT6639_INIT_CMD_ID_PATCH_START           0x05u
#define MT6639_INIT_CMD_ID_PATCH_FINISH          0x07u
#define MT6639_INIT_CMD_ID_PHY_ACTION            0x08u
#define MT6639_INIT_CMD_ID_PATCH_SEMA_CTRL       0x10u

#define MT6639_INIT_EVENT_ID_CMD_RESULT          0x01u
#define MT6639_INIT_EVENT_ID_ACCESS_REG          0x02u
#define MT6639_INIT_EVENT_ID_PATCH_SEMA_CTRL     0x04u
#define MT6639_INIT_EVENT_ID_PHY_ACTION          0x05u

#define MT6639_INIT_CMD_PQ_ID                    0x8000u
#define MT6639_INIT_CMD_PKT_TYPE_ID              0xA0u
#define MT6639_INIT_EVT_PKT_TYPE_E000            0xE000u
#define MT6639_INIT_EVT_PKT_TYPE_RXEVT           0x0007u /* Confirmed on live MT6639 E2 ROM */
#define MT6639_RXD_SIZE                          32u     /* MT6639_RX_INIT_DESC_LENGTH / RX_DESC_LENGTH */

/* Patch V2 & Connac RAM download flags (fw_dl.h) */
#define MT6639_PATCH_V2_MAGIC                    0xFFFFFFFFu
#define MT6639_PATCH_SEC_TYPE_BIN_INFO           0x00000002u
#define MT6639_PATCH_STATUS_NO_SEMA_NEED         0u
#define MT6639_PATCH_STATUS_NO_NEED              1u
#define MT6639_PATCH_STATUS_GET_SEMA_NEED        2u

#define MT6639_DL_CFG_ENCRYPTION_MODE            (1u << 0u)
#define MT6639_DL_CFG_KEY_INDEX_MASK             (3u << 1u)
#define MT6639_DL_CFG_RESET_OPTION               (1u << 3u)
#define MT6639_DL_CFG_ENCRY_MODE_SEL             (1u << 6u)
#define MT6639_DL_CFG_ACK_OPTION                 (1u << 31u)

#define MT6639_FW_FEAT_ENCRY                     (1u << 0u)
#define MT6639_FW_FEAT_KEY_MASK                  (3u << 1u)
#define MT6639_FW_FEAT_COMPRESS                  (1u << 3u)
#define MT6639_FW_FEAT_ENCRY_MODE                (1u << 4u)
#define MT6639_FW_FEAT_OVERRIDE_RAM_ADDR         (1u << 5u)
#define MT6639_FW_FEAT_NOT_DOWNLOAD              (1u << 6u)
#define MT6639_FW_FEAT_DL_TO_EMI                 (1u << 7u)

/* Unified Command / Event constants (Connac3x MT6639, nic_uni_cmd_event.h) */
#define MT6639_UNI_CMD_ID_DEVINFO                0x01u
#define MT6639_UNI_CMD_ID_BSSINFO                0x02u
#define MT6639_UNI_CMD_ID_STAREC                 0x03u
#define MT6639_UNI_CMD_ID_EDCA_SET               0x04u
#define MT6639_UNI_CMD_ID_BAND_CONFIG            0x08u
#define MT6639_UNI_CMD_ID_WSYS_CONFIG            0x0Bu
#define MT6639_UNI_CMD_ID_CHIP_CONFIG            0x0Eu
#define MT6639_UNI_CMD_ID_POWER_CTRL             0x0Fu
#define MT6639_UNI_CMD_ID_SET_DOMAIN_INFO        0x15u
#define MT6639_UNI_CMD_ID_SCAN_REQ               0x16u
#define MT6639_UNI_CMD_ID_CNM                    0x27u
#define MT6639_UNI_CMD_ID_MBMC                   0x28u
#define MT6639_UNI_CMD_ID_NVRAM_SETTINGS         0x2Eu
#define MT6639_UNI_CMD_CHIP_CFG_TAG_NIC_CAP      0x0003u

#define MT6639_UNI_CMD_OPT_ACK                   (1u << 0u)
#define MT6639_UNI_CMD_OPT_UNI_CMD               (1u << 1u)
#define MT6639_UNI_CMD_OPT_SET_QUERY             (1u << 2u)
#define MT6639_UNI_EVT_OPT_UNI_EVT               (1u << 1u)

#define MT6639_UNI_EVENT_ID_CMD_RESULT           0x01u
#define MT6639_UNI_EVENT_ID_FW_LOG_2_HOST        0x04u
#define MT6639_UNI_EVENT_ID_BEACON_TIMEOUT       0x0Cu
#define MT6639_UNI_EVENT_ID_SCAN_DONE            0x0Eu
#define MT6639_UNI_EVENT_ID_MBMC                 0x28u
#define MT6639_UNI_EVENT_ID_BSS_IS_ABSENCE       0x29u
#define MT6639_UNI_EVENT_ID_CHIP_CAPABILITY      0x43u
#define MT6639_TAG_CAP_HW_VERSION                0x05u
#define MT6639_TAG_CAP_SW_VERSION                0x06u
#define MT6639_TAG_CAP_MAC_ADDR                  0x07u
#define MT6639_TAG_CAP_PHY_CAP                   0x08u
#define MT6639_TAG_CAP_6G_CAP                    0x18u

/* DMA Arena Layout inside an 8 MiB (0x800000) Inbound iATU Region 0 mapped at PCI bus 0x80000000.
 * Optional split descriptor ring window (64 KiB Normal-NC on Inbound iATU Region 2 at PCI 0x80F00000)
 * keeps 16B hardware descriptors uncached (zero cacheline sharing hazard) while packet payload buffers
 * run in Normal Write-Back cacheable memory with directional dc cvac (TX) / dc civac (RX). */
#define MT6639_DMA_PCI_BASE                      0x80000000u
#define MT6639_DMA_ARENA_BYTES                   0x00800000u /* 8 MiB */
#define MT6639_RING_PCI_BASE                     0x80F00000u
#define MT6639_RING_ARENA_BYTES                  0x00010000u /* 64 KiB */

/* MCU Shared EMI (12 MiB, Inbound iATU Region 1 mapped at PCI bus 0x81000000, matching O81A rsv_mem_wifi_mcu_emi) */
#define MT6639_EMI_PCI_BASE                      0x81000000u
#define MT6639_EMI_BYTES                         0x00C00000u /* 12 MiB */
#define MT6639_EMI_CAL_OFFSET                    0x00018000u /* RF CAL output (0xf8018000) */
#define MT6639_EMI_FW_LOG_BASE                   0x00538000u /* mt6639.c:1192 fw_log_info.base */
#define MT6639_EMI_FW_LOG_MAX_SUB_LEN            0x00020000u /* fw_log_emi.c:23 MAX_FW_LOG_SIZE */
#define MT6639_RING_DESC_BYTES                   16u
#define MT6639_TX15_DESC_COUNT                   16u
#define MT6639_TX16_DESC_COUNT                   64u
#define MT6639_RX6_DESC_COUNT                    256u
#define MT6639_RX7_DESC_COUNT                    64u
#define MT6639_TX0_DESC_COUNT                    1024u
#define MT6639_RX4_DESC_COUNT                    1024u
#define MT6639_RX5_DESC_COUNT                    64u
#define MT6639_TX_CMD_BUF_BYTES                  2048u
#define MT6639_TX_DATA_BUF_BYTES                 2048u
#define MT6639_FWDL_CHUNK_BYTES                  2048u       /* CMD_PKT_SIZE_FOR_IMAGE */
#define MT6639_RX_BUF_BYTES                      4096u

/* Descriptor rings occupy [0x00000..0x0A000) (< 64 KiB MT6639_RING_ARENA_BYTES) */
#define MT6639_OFF_TX15_RING                     0x00000u /*   16 * 16 =    256 B */
#define MT6639_OFF_TX16_RING                     0x00400u /*   64 * 16 =  1,024 B */
#define MT6639_OFF_RX6_RING                      0x00800u /*  256 * 16 =  4,096 B */
#define MT6639_OFF_TX0_RING                      0x01800u /* 1024 * 16 = 16,384 B */
#define MT6639_OFF_RX4_RING                      0x05800u /* 1024 * 16 = 16,384 B */
#define MT6639_OFF_RX5_RING                      0x09800u /*   64 * 16 =  1,024 B */
#define MT6639_OFF_RX7_RING                      0x09C00u /*   64 * 16 =  1,024 B (ends 0x0A000 < 0x10000) */

/* Packet buffers occupy [0x010000..0x7C0000) (7.75 MiB < 8 MiB MT6639_DMA_ARENA_BYTES) */
#define MT6639_OFF_TX15_BUFS                     0x010000u /*   16 * 2048 =  32 KiB */
#define MT6639_OFF_TX16_BUFS                     0x018000u /*   64 * 2048 = 128 KiB */
#define MT6639_OFF_RX6_BUFS                      0x040000u /*  256 * 4096 =   1 MiB (ends 0x140000) */
#define MT6639_OFF_RX4_BUFS                      0x140000u /* 1024 * 4096 =   4 MiB (ends 0x540000) */
#define MT6639_OFF_TX0_BUFS                      0x540000u /* 1024 * 2048 =   2 MiB (ends 0x740000) */
#define MT6639_OFF_RX5_BUFS                      0x740000u /*   64 * 4096 = 256 KiB (ends 0x780000) */
#define MT6639_OFF_RX7_BUFS                      0x780000u /*   64 * 4096 = 256 KiB (ends 0x7C0000 < 0x800000) */

/* =========================================================================
 * 2. Types, Descriptors, Ops & State
 * ========================================================================= */
typedef enum Mt6639Status {
    MT6639_OK = 0,
    MT6639_ERR_ARG = -1,
    MT6639_ERR_PCIE_MAC_DEAD = -2,
    MT6639_ERR_DRV_OWN_TIMEOUT = -3,
    MT6639_ERR_CONNINFRA_VER = -4,
    MT6639_ERR_ROM_TIMEOUT = -5,
    MT6639_ERR_WFDMA_BUSY = -6,
    MT6639_ERR_TX_DMA_TIMEOUT = -7,
    MT6639_ERR_RX_EVT_TIMEOUT = -8,
    MT6639_ERR_FW_PARSE = -9,
    MT6639_ERR_PATCH_SEMA = -10,
    MT6639_ERR_FWDL_CMD_FAIL = -11,
    MT6639_ERR_FWDL_TX16_TIMEOUT = -12,
    MT6639_ERR_FW_READY_TIMEOUT = -13,
    MT6639_ERR_CAP_V2_TIMEOUT = -14,
    MT6639_ERR_PHY_ACTION = -15
} Mt6639Status;

typedef struct Mt6639CrMapEntry {
    uint32_t chip_addr;
    uint32_t bus_addr;
    uint32_t range;
} Mt6639CrMapEntry;

typedef struct Mt6639WfdmaDesc {
    uint32_t sdp0;
    uint32_t ctrl;   /* [31]=DMADONE, [30]=LS0, [29:16]=SDL0, [15]=BURST, [14]=LS1, [13:0]=SDL1 */
    uint32_t sdp1;
    uint32_t info;
} Mt6639WfdmaDesc;

typedef struct Mt6639Ops {
    void *ctx;
    uint32_t (*bar0_read32)(void *ctx, uint32_t off);
    void (*bar0_write32)(void *ctx, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*dma_flush)(void *ctx, uint32_t arena_off, uint32_t len);
    /* Optional V68 split-ring / directional-cache callbacks (NULL = legacy single-arena fallback) */
    uint8_t *ring_va;
    uint32_t ring_pci_base;
    void (*dma_clean)(void *ctx, uint32_t arena_off, uint32_t len);
    void (*dma_invalidate)(void *ctx, uint32_t arena_off, uint32_t len);
    void (*ring_barrier)(void *ctx);
} Mt6639Ops;

static inline uint8_t *mt6639_ring_va(const Mt6639Ops *ops, uint8_t *arena_va)
{
    return (ops && ops->ring_va) ? ops->ring_va : arena_va;
}

static inline uint32_t mt6639_ring_pci(const Mt6639Ops *ops, uint32_t pci_arena_base)
{
    return (ops && ops->ring_va) ? ops->ring_pci_base : pci_arena_base;
}

static inline void mt6639_ring_sync(const Mt6639Ops *ops, uint32_t ring_off, uint32_t len)
{
    if (!ops) return;
    if (ops->ring_va) {
        if (ops->ring_barrier) ops->ring_barrier(ops->ctx);
    } else if (ops->dma_flush) {
        ops->dma_flush(ops->ctx, ring_off, len);
    }
}

static inline void mt6639_buf_clean(const Mt6639Ops *ops, uint32_t buf_off, uint32_t len)
{
    if (!ops) return;
    if (ops->dma_clean) ops->dma_clean(ops->ctx, buf_off, len);
    else if (ops->dma_flush) ops->dma_flush(ops->ctx, buf_off, len);
}

static inline void mt6639_buf_inval(const Mt6639Ops *ops, uint32_t buf_off, uint32_t len)
{
    if (!ops) return;
    if (ops->dma_invalidate) ops->dma_invalidate(ops->ctx, buf_off, len);
    else if (ops->dma_flush) ops->dma_flush(ops->ctx, buf_off, len);
}

typedef struct Mt6639State {
    uint32_t stage;
    int32_t  last_error;
    uint32_t cb_remap_before;
    uint32_t cb_remap_after;
    uint32_t pcie_mac_ver;
    uint32_t pcie_mac_date;
    uint32_t lpctl_before;
    uint32_t lpctl_after;
    uint32_t conninfra_ver;
    uint32_t connsys_pwr_states;
    uint32_t conn_on_misc;
    uint32_t top_hcr_l2;
    uint32_t top_fvr_l2;
    uint32_t romcode_idx;
    uint32_t crypto_own;
    uint32_t emi_pci_base;
    uint32_t emi_size;
    uint32_t emi_addr_reg;
    uint32_t emi_size_reg;
    uint32_t glo_cfg;
    uint32_t host_int_sta;

    /* Live WFDMA0 ring cursors */
    uint32_t tx15_cidx;
    uint32_t tx15_didx;
    uint32_t tx16_cidx;
    uint32_t tx16_tail;
    uint32_t tx0_cidx;
    uint32_t tx0_tail;
    uint32_t tx0_pkts;
    uint16_t tx0_token_seq;
    uint32_t rx6_cidx;
    uint32_t rx6_didx;
    uint32_t rx6_next;
    uint32_t rx7_cidx;
    uint32_t rx7_next;
    uint32_t rx4_cidx;
    uint32_t rx4_next;
    uint32_t rx5_cidx;
    uint32_t rx5_next;
    uint32_t rx4_pkts;
    uint32_t rx5_pkts;
    uint32_t rx6_pkts;
    uint32_t rx7_pkts;
    uint8_t  cmd_seq;
    bool     dmashdl_done;

    uint32_t tx15_desc_ctrl;
    uint32_t rx6_desc_ctrl;
    uint32_t rom_evt_len;
    uint32_t rom_evt_hdr;
    uint32_t rom_evt_words[12];
    uint32_t rom_hvr_val;
    bool     tx_dma_done;
    bool     rx_evt_done;
    bool     rom_reg_matched;

    /* Phase 2B-1: Firmware download & live RAM MCU state */
    uint8_t  patch_sema_status;
    uint8_t  last_cmd_evt_status;
    uint32_t patch_sections_dl;
    uint32_t patch_bytes_dl;
    int32_t  phy_fem_rc;
    int32_t  phy_cal_rc;
    uint16_t phy_fem_tag;
    uint8_t  phy_fem_status;
    uint8_t  phy_cal_event;
    uint8_t  phy_cal_status;
    uint32_t phy_cal_emi_addr;
    uint32_t phy_cal_emi_len;
    uint32_t phy_cal_temperature;
    uint32_t phy_nvram_len;
    uint32_t ram_regions_dl;
    uint32_t ram_bytes_dl;
    uint32_t ram_entry_addr;
    uint32_t fw_ready_misc;
    uint32_t fw_ready_wait_ms;
    uint32_t fw_unsolicited_evts;
    uint32_t first_unsol_len;
    uint32_t first_unsol_w0;
    uint32_t first_unsol_w8;
    uint32_t first_unsol_w9;
    uint32_t cap_evt_len;
    uint16_t cap_elem_cnt;
    uint16_t fw_product_id;
    uint8_t  fw_eco_ver;
    uint32_t fw_top_ip_id;
    uint16_t fw_sw_ver;
    uint16_t fw_build_num;
    char     fw_branch[8];
    char     fw_date[20];
    uint8_t  mac_addr[6];
    bool     mac_valid;
    uint8_t  phy_ht;
    uint8_t  phy_vht;
    uint8_t  phy_5g;
    uint8_t  cap_6g_support;
    uint8_t  cap_6g_path;
    uint8_t  cap_dbdc_aa;
    uint8_t  cap_dbdc_aa_min_freq;
    uint32_t nvram_frags_sent;
    bool     patch_done;
    bool     ram_done;
    bool     fw_ready;
    bool     cap_v2_ok;
} Mt6639State;

static inline bool mt6639_has_6g_rf_path(const Mt6639State *st)
{
    return st->cap_6g_support != 0u && st->cap_6g_path != 0u;
}

typedef struct Mt6639McuPcSample {
    uint32_t pc;
    uint32_t lp;
} Mt6639McuPcSample;

typedef struct Mt6639EmiFwLogRing {
    bool     valid;
    uint32_t hdr_off;
    uint32_t buf_off;
    uint32_t length;
    uint32_t rp;
    uint32_t wp;
    uint32_t iwp;
} Mt6639EmiFwLogRing;

typedef struct Mt6639EmiFwLogInfo {
    bool               magic_ok;
    Mt6639EmiFwLogRing wifi;
    Mt6639EmiFwLogRing mcu;
} Mt6639EmiFwLogInfo;

/* =========================================================================
 * 3. L0 Static Map + L1 (pcie2ap) + L2 (ap2wf) Register Access
 * ========================================================================= */
static inline uint32_t mt6639_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24u) | ((uint32_t)p[1] << 16u) |
           ((uint32_t)p[2] << 8u)  | (uint32_t)p[3];
}

static inline uint32_t mt6639_le32(const uint8_t *p)
{
    uint32_t v = 0u;
    memcpy(&v, p, 4u);
    return v;
}

static inline uint16_t mt6639_le16(const uint8_t *p)
{
    uint16_t v = 0u;
    memcpy(&v, p, 2u);
    return v;
}

static inline bool mt6639_chip_to_static_bar0(uint32_t chip_addr, uint32_t *out_bar0_off)
{
    static const Mt6639CrMapEntry kMap[] = {
        { 0x830C0000u, 0x000000u, 0x001000u }, /* WF_MCU_BUS_CR_REMAP */
        { 0x54000000u, 0x002000u, 0x001000u }, /* WFDMA PCIE0 MCU DMA0 */
        { 0x55000000u, 0x003000u, 0x001000u }, /* WFDMA PCIE0 MCU DMA1 */
        { 0x57000000u, 0x005000u, 0x001000u }, /* WFDMA MCU wrap CR */
        { 0x820C0000u, 0x008000u, 0x004000u }, /* WF_UMAC_TOP (PLE) */
        { 0x820C8000u, 0x00C000u, 0x002000u }, /* WF_UMAC_TOP (PSE) */
        { 0x820CC000u, 0x00E000u, 0x002000u }, /* WF_UMAC_TOP (PP) */
        { 0x74030000u, 0x1D0000u, 0x002000u }, /* PCIe MAC (IS_MOBILE_SEGMENT) */
        { 0x40000000u, 0x070000u, 0x010000u }, /* WF_UMAC_SYSRAM */
        { 0x00400000u, 0x080000u, 0x010000u }, /* WF_MCU_SYSRAM */
        { 0x00410000u, 0x090000u, 0x010000u }, /* WF_MCU_SYSRAM cfg */
        { 0x820B0000u, 0x0AE000u, 0x001000u }, /* WFSYS_ON */
        { 0x80020000u, 0x0B0000u, 0x010000u }, /* WF_TOP_MISC_OFF */
        { 0x81020000u, 0x0C0000u, 0x010000u }, /* WF_TOP_MISC_ON */
        { 0x7C020000u, 0x0D0000u, 0x010000u }, /* CONN_INFRA WFDMA + BUS_CR_VON */
        { 0x7C060000u, 0x0E0000u, 0x010000u }, /* CONN_HOST_CSR_TOP + CFG_ON */
        { 0x7C000000u, 0x0F0000u, 0x010000u }, /* CONN_INFRA */
        { 0x7C010000u, 0x100000u, 0x010000u }, /* CONN_INFRA CFG */
        { 0x7C030000u, 0x1A0000u, 0x010000u }, /* CONN_INFRA_ON_CCIF */
        { 0x70020000u, 0x1F0000u, 0x010000u }, /* CBTOP CB_INFRA */
        { 0x7C500000u, 0x060000u, 0x010000u }, /* Dynamic remap window */
        { 0x70000000u, 0x1E0000u, 0x009000u }, /* CBTOP */
    };
    for (size_t i = 0u; i < sizeof(kMap) / sizeof(kMap[0]); ++i) {
        if (chip_addr >= kMap[i].chip_addr && (chip_addr - kMap[i].chip_addr) < kMap[i].range) {
            if (out_bar0_off) *out_bar0_off = kMap[i].bus_addr + (chip_addr - kMap[i].chip_addr);
            return true;
        }
    }
    return false;
}

static inline uint32_t mt6639_reg_rd32(const Mt6639Ops *ops, uint32_t chip_addr)
{
    uint32_t bar0_off = 0u;
    if (mt6639_chip_to_static_bar0(chip_addr, &bar0_off)) {
        return ops->bar0_read32(ops->ctx, bar0_off);
    }

    uint32_t remap_reg_off = 0u;
    (void)mt6639_chip_to_static_bar0(MT6639_CONN_BUS_VON_PCIE2AP_REMAP_0_76, &remap_reg_off);

    if ((chip_addr >= 0x18000000u && chip_addr < 0x20000000u) ||
        (chip_addr >= 0x7C000000u && chip_addr < 0x80000000u)) {
        uint32_t phy = (chip_addr >= 0x7C000000u) ? (chip_addr - MT6639_CONN_INFRA_REMAPPING_OFFSET) : chip_addr;
        uint32_t backup = ops->bar0_read32(ops->ctx, remap_reg_off);
        uint32_t tmp = (backup & ~0x0000FFFFu) | ((phy >> 16u) & 0xFFFFu);
        ops->bar0_write32(ops->ctx, remap_reg_off, tmp);
        uint32_t val = ops->bar0_read32(ops->ctx, MT6639_PCIE2AP_REMAP_BASE_ADDR + (phy & 0xFFFFu));
        ops->bar0_write32(ops->ctx, remap_reg_off, backup);
        return val;
    }

    uint32_t ap2wf_off = 0u;
    (void)mt6639_chip_to_static_bar0(MT6639_CONN_MCU_BUS_AP2WF_REMAP_1, &ap2wf_off);
    uint32_t backup = ops->bar0_read32(ops->ctx, remap_reg_off);
    uint32_t l1_base = ((MT6639_AP2WF_REMAP_BASE_ADDR - MT6639_CONN_INFRA_REMAPPING_OFFSET) >> 16u) & 0xFFFFu;
    ops->bar0_write32(ops->ctx, remap_reg_off, (backup & ~0x0000FFFFu) | l1_base);
    ops->bar0_write32(ops->ctx, ap2wf_off, chip_addr);
    uint32_t val = ops->bar0_read32(ops->ctx, MT6639_PCIE2AP_REMAP_BASE_ADDR);
    ops->bar0_write32(ops->ctx, remap_reg_off, backup);
    return val;
}

static inline void mt6639_reg_wr32(const Mt6639Ops *ops, uint32_t chip_addr, uint32_t val)
{
    uint32_t bar0_off = 0u;
    if (mt6639_chip_to_static_bar0(chip_addr, &bar0_off)) {
        ops->bar0_write32(ops->ctx, bar0_off, val);
        return;
    }

    uint32_t remap_reg_off = 0u;
    (void)mt6639_chip_to_static_bar0(MT6639_CONN_BUS_VON_PCIE2AP_REMAP_0_76, &remap_reg_off);
    if ((chip_addr >= 0x18000000u && chip_addr < 0x20000000u) ||
        (chip_addr >= 0x7C000000u && chip_addr < 0x80000000u)) {
        uint32_t phy = (chip_addr >= 0x7C000000u) ? (chip_addr - MT6639_CONN_INFRA_REMAPPING_OFFSET) : chip_addr;
        uint32_t backup = ops->bar0_read32(ops->ctx, remap_reg_off);
        uint32_t tmp = (backup & ~0x0000FFFFu) | ((phy >> 16u) & 0xFFFFu);
        ops->bar0_write32(ops->ctx, remap_reg_off, tmp);
        ops->bar0_write32(ops->ctx, MT6639_PCIE2AP_REMAP_BASE_ADDR + (phy & 0xFFFFu), val);
        ops->bar0_write32(ops->ctx, remap_reg_off, backup);
        return;
    }

    uint32_t ap2wf_off = 0u;
    (void)mt6639_chip_to_static_bar0(MT6639_CONN_MCU_BUS_AP2WF_REMAP_1, &ap2wf_off);
    uint32_t backup = ops->bar0_read32(ops->ctx, remap_reg_off);
    uint32_t l1_base = ((MT6639_AP2WF_REMAP_BASE_ADDR - MT6639_CONN_INFRA_REMAPPING_OFFSET) >> 16u) & 0xFFFFu;
    ops->bar0_write32(ops->ctx, remap_reg_off, (backup & ~0x0000FFFFu) | l1_base);
    ops->bar0_write32(ops->ctx, ap2wf_off, chip_addr);
    ops->bar0_write32(ops->ctx, MT6639_PCIE2AP_REMAP_BASE_ADDR, val);
    ops->bar0_write32(ops->ctx, remap_reg_off, backup);
}

/* =========================================================================
 * 4. Hardware Bring-Up: CB_INFRA Remap -> PCIe MAC -> Driver Own -> ROM 0x1D1E
 * ========================================================================= */
static inline Mt6639Status mt6639_hw_bring_up(const Mt6639Ops *ops, Mt6639State *st)
{
    if (!ops || !st || !ops->bar0_read32 || !ops->bar0_write32 || !ops->delay_us) {
        return MT6639_ERR_ARG;
    }
    memset(st, 0, sizeof(*st));

    /* Stage 1: set_cbinfra_remap FIRST via always-mapped CBTOP (0x1F0000) */
    st->stage = 1u;
    st->cb_remap_before = mt6639_reg_rd32(ops, MT6639_CB_INFRA_PCIE_REMAP_WF);
    mt6639_reg_wr32(ops, MT6639_CB_INFRA_PCIE_REMAP_WF, 0x74037001u);
    mt6639_reg_wr32(ops, MT6639_CB_INFRA_PCIE_REMAP_WF_BT, 0x70007000u);
    ops->delay_us(ops->ctx, 100u);
    st->cb_remap_after = mt6639_reg_rd32(ops, MT6639_CB_INFRA_PCIE_REMAP_WF);

    /* Stage 2: Read MT6639 PCIe MAC IREG window (BAR0 + 0x1D0000) */
    st->stage = 2u;
    st->pcie_mac_ver = mt6639_reg_rd32(ops, MT6639_PCIE_MAC_BRIDGE_VER);
    st->pcie_mac_date = mt6639_reg_rd32(ops, MT6639_PCIE_MAC_HW_DATE_CODE);
    if (st->cb_remap_after == 0xFFFFFFFFu && st->pcie_mac_ver == 0xFFFFFFFFu) {
        st->last_error = MT6639_ERR_PCIE_MAC_DEAD;
        return MT6639_ERR_PCIE_MAC_DEAD;
    }

    /* Stage 3: Driver Own handshake (asicConnac3xLowPowerOwnClear) */
    st->stage = 3u;
    st->lpctl_before = mt6639_reg_rd32(ops, MT6639_CONN_HOST_CSR_WF_BN0_LPCTL);
    mt6639_reg_wr32(ops, MT6639_CONN_HOST_CSR_WF_BN0_LPCTL, MT6639_LPCR_HOST_CLR_OWN);
    bool own_ok = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        uint32_t v = mt6639_reg_rd32(ops, MT6639_CONN_HOST_CSR_WF_BN0_LPCTL);
        st->lpctl_after = v;
        if ((v & MT6639_LPCR_AP_HOST_OWNER_STATE_SYNC) == 0u && v != 0xFFFFFFFFu) {
            own_ok = true;
            break;
        }
        ops->delay_us(ops->ctx, 500u);
    }
    if (!own_ok) {
        st->last_error = MT6639_ERR_DRV_OWN_TIMEOUT;
        return MT6639_ERR_DRV_OWN_TIMEOUT;
    }

    /* Stage 4: Force ConnInfra wakeup & poll CONN_CFG_IP_VERSION */
    st->stage = 4u;
    mt6639_reg_wr32(ops, MT6639_CONN_HOST_CSR_WAKEPU_TOP, 1u);
    bool ver_ok = false;
    for (uint32_t i = 0u; i < 200u; ++i) {
        uint32_t ver = mt6639_reg_rd32(ops, MT6639_CONN_CFG_IP_VERSION);
        st->conninfra_ver = ver;
        if (ver == MT6639_CONNINFRA_VER_E1 || ver == MT6639_CONNINFRA_VER_E2) {
            ver_ok = true;
            break;
        }
        ops->delay_us(ops->ctx, 1000u);
    }
    st->connsys_pwr_states = mt6639_reg_rd32(ops, MT6639_CONN_HOST_CSR_CONNSYS_PWR_STATES);
    st->conn_on_misc = mt6639_reg_rd32(ops, MT6639_CONN_CFG_ON_CONN_ON_MISC);
    if (!ver_ok) {
        st->last_error = MT6639_ERR_CONNINFRA_VER;
        return MT6639_ERR_CONNINFRA_VER;
    }

    /* Stage 5: mt6639_mcu_init — crypto own + wait ROMCODE_INDEX == 0x1D1E + L2 TOP_HCR/FVR */
    st->stage = 5u;
    mt6639_reg_wr32(ops, MT6639_CB_INFRA_CRYPTO_MCU_OWN_SET, 1u);
    bool rom_ok = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        uint32_t idx = mt6639_reg_rd32(ops, MT6639_WF_TOP_CFG_ON_ROMCODE_INDEX);
        st->romcode_idx = idx;
        if (idx == MT6639_MCU_IDLE_ROMCODE) {
            rom_ok = true;
            break;
        }
        ops->delay_us(ops->ctx, 1000u);
    }
    st->crypto_own = mt6639_reg_rd32(ops, MT6639_CB_INFRA_CRYPTO_MCU_OWN);
    if (!rom_ok) {
        st->last_error = MT6639_ERR_ROM_TIMEOUT;
        return MT6639_ERR_ROM_TIMEOUT;
    }

    mt6639_reg_wr32(ops, MT6639_CONN_BUS_VON_PCIE2AP_REMAP_1_BA, 0x18051803u);
    st->top_hcr_l2 = mt6639_reg_rd32(ops, MT6639_TOP_HCR);
    st->top_fvr_l2 = mt6639_reg_rd32(ops, MT6639_TOP_FVR);
    return MT6639_OK;
}

/* =========================================================================
 * 5. WFDMA0 Ring Setup & Persistent TX15 / TX16 / RX6 Transport
 * ========================================================================= */
static inline uint8_t mt6639_next_seq(Mt6639State *st)
{
    st->cmd_seq = (uint8_t)(st->cmd_seq + 1u);
    if (st->cmd_seq == 0u) st->cmd_seq = 1u;
    return st->cmd_seq;
}

static inline uint32_t mt6639_build_init_cmd(
    uint8_t *buf, size_t cap, uint8_t cid, uint8_t seq_num,
    const void *payload, uint32_t payload_len)
{
    /* 32B HW_MAC_CONNAC3X_TX_DESC + 32B INIT_HIF_TX_HEADER + payload */
    const uint32_t total = 64u + payload_len;
    if (!buf || total > cap) return 0u;
    memset(buf, 0, total);

    uint32_t dw0 = (total & 0xFFFFu) | (2u << 23u); /* PKT_FT_CMD */
    uint32_t dw1 = (1u << 14u);                     /* HEADER_FORMAT_COMMAND */
    memcpy(buf + 0u, &dw0, 4u);
    memcpy(buf + 4u, &dw1, 4u);

    uint16_t cmd_len = (uint16_t)(total - 32u);
    uint16_t pq_id = MT6639_INIT_CMD_PQ_ID;
    memcpy(buf + 32u, &cmd_len, 2u);
    memcpy(buf + 34u, &pq_id, 2u);
    buf[36u] = cid;
    buf[37u] = MT6639_INIT_CMD_PKT_TYPE_ID;
    buf[38u] = 0u;
    buf[39u] = seq_num;
    if (payload && payload_len > 0u) {
        memcpy(buf + 64u, payload, payload_len);
    }
    return total;
}

static inline uint32_t mt6639_build_init_access_reg_cmd(
    uint8_t *buf, size_t cap, uint32_t reg_addr, uint8_t seq_num)
{
    uint8_t payload[12];
    memset(payload, 0, sizeof(payload));
    memcpy(payload + 4u, &reg_addr, 4u);
    return mt6639_build_init_cmd(buf, cap, MT6639_INIT_CMD_ID_ACCESS_REG, seq_num,
                                 payload, (uint32_t)sizeof(payload));
}

static inline uint32_t mt6639_build_uni_cmd(
    uint8_t *buf, size_t cap, uint16_t cid, uint8_t option, uint8_t seq_num,
    const void *payload, uint32_t payload_len)
{
    /* CONNAC3X_WIFI_UNI_CMD: 32B TXD + 16B header + payload (cmm_asic_connac3x.h:498-516) */
    const uint32_t total = 48u + payload_len;
    if (!buf || total > cap) return 0u;
    memset(buf, 0, total);

    uint32_t dw0 = (total & 0xFFFFu) | (2u << 23u); /* PKT_FT_CMD */
    uint32_t dw1 = (1u << 14u);                     /* HEADER_FORMAT_COMMAND */
    memcpy(buf + 0u, &dw0, 4u);
    memcpy(buf + 4u, &dw1, 4u);

    uint16_t cmd_len = (uint16_t)(total - 32u);
    memcpy(buf + 32u, &cmd_len, 2u);
    memcpy(buf + 34u, &cid, 2u);
    buf[36u] = 0u;                           /* aucReserved[0] */
    buf[37u] = MT6639_INIT_CMD_PKT_TYPE_ID;  /* 0xA0 */
    buf[38u] = 0u;                           /* ucFragNum */
    buf[39u] = seq_num;                      /* ucSeqNum */
    /* [40..41] u2Checksum = 0 */
    buf[42u] = 0u;                           /* ucS2DIndex = S2D_INDEX_CMD_H2N */
    buf[43u] = option;                       /* UNI_CMD_OPT_BIT_1_UNI_CMD | ... */
    /* [44..47] aucReserved2[4] = 0 */
    if (payload && payload_len > 0u) {
        memcpy(buf + 48u, payload, payload_len);
    }
    return total;
}

static inline Mt6639Status mt6639_wfdma_init_rings(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st)
{
    if (!ops || !arena_va || !st || !ops->dma_flush) return MT6639_ERR_ARG;

    st->stage = 6u;
    uint32_t glo = mt6639_reg_rd32(ops, MT6639_WFDMA0_GLO_CFG);
    glo &= ~(MT6639_GLO_CFG_TX_DMA_EN | MT6639_GLO_CFG_RX_DMA_EN);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_GLO_CFG, glo);
    bool idle = false;
    for (uint32_t i = 0u; i < 200u; ++i) {
        glo = mt6639_reg_rd32(ops, MT6639_WFDMA0_GLO_CFG);
        if ((glo & (MT6639_GLO_CFG_TX_DMA_BUSY | MT6639_GLO_CFG_RX_DMA_BUSY)) == 0u) {
            idle = true;
            break;
        }
        ops->delay_us(ops->ctx, 500u);
    }
    if (!idle) {
        st->last_error = MT6639_ERR_WFDMA_BUSY;
        return MT6639_ERR_WFDMA_BUSY;
    }

    mt6639_reg_wr32(ops, MT6639_WFDMA0_HOST_INT_ENA, 0u);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_HOST_INT_STA, 0xFFFFFFFFu);
    mt6639_reg_wr32(ops, MT6639_PCIE_MAC_IMASK_HOST, 0u);

    /* mt6639WfdmaManualPrefetch (mt6639.c:1694-1778) */
    uint32_t pf = 0u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING4_EXT_CTRL, (pf & 0xFFFF0000u) | 0x8u); pf += 0x00800000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING5_EXT_CTRL, (pf & 0xFFFF0000u) | 0x8u); pf += 0x00800000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_EXT_CTRL, (pf & 0xFFFF0000u) | 0x8u); pf += 0x00800000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_EXT_CTRL, (pf & 0xFFFF0000u) | 0x4u); pf += 0x00400000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING16_EXT_CTRL, (pf & 0xFFFF0000u) | 0x4u);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_EXT_CTRL + 0u, (pf & 0xFFFF0000u) | 0x10u); pf += 0x01000000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_EXT_CTRL + 4u, (pf & 0xFFFF0000u) | 0x10u); pf += 0x01000000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_EXT_CTRL + 8u, (pf & 0xFFFF0000u) | 0x4u); pf += 0x00400000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_EXT_CTRL + 12u, (pf & 0xFFFF0000u) | 0x4u); pf += 0x00400000u;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING15_EXT_CTRL, (pf & 0xFFFF0000u) | 0x4u);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_RST_DTX_PTR, 0xFFFFFFFFu);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RST_DRX_PTR, 0xFFFFFFFFu);

    uint8_t *ring_va = mt6639_ring_va(ops, arena_va);
    const uint32_t ring_pci = mt6639_ring_pci(ops, pci_arena_base);

    memset(ring_va + MT6639_OFF_TX15_RING, 0, MT6639_TX15_DESC_COUNT * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_TX16_RING, 0, MT6639_TX16_DESC_COUNT * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_TX0_RING,  0, MT6639_TX0_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_RX6_RING,  0, MT6639_RX6_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_RX7_RING,  0, MT6639_RX7_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_RX4_RING,  0, MT6639_RX4_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    memset(ring_va + MT6639_OFF_RX5_RING,  0, MT6639_RX5_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    memset(arena_va + MT6639_OFF_RX6_BUFS,  0, MT6639_RX6_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    memset(arena_va + MT6639_OFF_RX7_BUFS,  0, MT6639_RX7_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    memset(arena_va + MT6639_OFF_RX4_BUFS,  0, MT6639_RX4_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    memset(arena_va + MT6639_OFF_RX5_BUFS,  0, MT6639_RX5_DESC_COUNT  * MT6639_RX_BUF_BYTES);

    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_RX6_RING);
    for (uint32_t i = 0u; i < MT6639_RX6_DESC_COUNT; ++i) {
        rx6[i].sdp0 = pci_arena_base + MT6639_OFF_RX6_BUFS + i * MT6639_RX_BUF_BYTES;
        rx6[i].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
        rx6[i].sdp1 = 0u;
        rx6[i].info = 0u;
    }
    Mt6639WfdmaDesc *rx7 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_RX7_RING);
    for (uint32_t i = 0u; i < MT6639_RX7_DESC_COUNT; ++i) {
        rx7[i].sdp0 = pci_arena_base + MT6639_OFF_RX7_BUFS + i * MT6639_RX_BUF_BYTES;
        rx7[i].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
        rx7[i].sdp1 = 0u;
        rx7[i].info = 0u;
    }
    Mt6639WfdmaDesc *rx4 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_RX4_RING);
    for (uint32_t i = 0u; i < MT6639_RX4_DESC_COUNT; ++i) {
        rx4[i].sdp0 = pci_arena_base + MT6639_OFF_RX4_BUFS + i * MT6639_RX_BUF_BYTES;
        rx4[i].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
        rx4[i].sdp1 = 0u;
        rx4[i].info = 0u;
    }
    Mt6639WfdmaDesc *rx5 = (Mt6639WfdmaDesc *)(ring_va + MT6639_OFF_RX5_RING);
    for (uint32_t i = 0u; i < MT6639_RX5_DESC_COUNT; ++i) {
        rx5[i].sdp0 = pci_arena_base + MT6639_OFF_RX5_BUFS + i * MT6639_RX_BUF_BYTES;
        rx5[i].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
        rx5[i].sdp1 = 0u;
        rx5[i].info = 0u;
    }

    mt6639_ring_sync(ops, MT6639_OFF_TX15_RING, MT6639_TX15_DESC_COUNT * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_TX16_RING, MT6639_TX16_DESC_COUNT * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_TX0_RING,  MT6639_TX0_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_RX6_RING,  MT6639_RX6_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_RX7_RING,  MT6639_RX7_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_RX4_RING,  MT6639_RX4_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    mt6639_ring_sync(ops, MT6639_OFF_RX5_RING,  MT6639_RX5_DESC_COUNT  * MT6639_RING_DESC_BYTES);
    ops->dma_flush(ops->ctx, MT6639_OFF_RX6_BUFS,  MT6639_RX6_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    ops->dma_flush(ops->ctx, MT6639_OFF_RX7_BUFS,  MT6639_RX7_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    ops->dma_flush(ops->ctx, MT6639_OFF_RX4_BUFS,  MT6639_RX4_DESC_COUNT  * MT6639_RX_BUF_BYTES);
    ops->dma_flush(ops->ctx, MT6639_OFF_RX5_BUFS,  MT6639_RX5_DESC_COUNT  * MT6639_RX_BUF_BYTES);

    st->tx15_cidx = 0u;
    st->tx16_cidx = 0u;
    st->tx16_tail = 0u;
    st->tx0_cidx  = 0u;
    st->tx0_tail  = 0u;
    st->tx0_token_seq = 0u;
    st->rx6_cidx  = MT6639_RX6_DESC_COUNT - 1u;
    st->rx6_next  = 0u;
    st->rx7_cidx  = MT6639_RX7_DESC_COUNT - 1u;
    st->rx7_next  = 0u;
    st->rx4_cidx  = MT6639_RX4_DESC_COUNT - 1u;
    st->rx4_next  = 0u;
    st->rx5_cidx  = MT6639_RX5_DESC_COUNT - 1u;
    st->rx5_next  = 0u;
    st->cmd_seq   = 0u;

    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0x0u, ring_pci + MT6639_OFF_TX0_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0x4u, MT6639_TX0_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0x8u, 0u);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0x0u, ring_pci + MT6639_OFF_TX15_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0x4u, MT6639_TX15_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0x8u, 0u);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING16_CTRL0 + 0x0u, ring_pci + MT6639_OFF_TX16_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING16_CTRL0 + 0x4u, MT6639_TX16_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING16_CTRL0 + 0x8u, 0u);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING4_CTRL0 + 0x0u, ring_pci + MT6639_OFF_RX4_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING4_CTRL0 + 0x4u, MT6639_RX4_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING4_CTRL0 + 0x8u, st->rx4_cidx);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING5_CTRL0 + 0x0u, ring_pci + MT6639_OFF_RX5_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING5_CTRL0 + 0x4u, MT6639_RX5_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING5_CTRL0 + 0x8u, st->rx5_cidx);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x0u, ring_pci + MT6639_OFF_RX6_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x4u, MT6639_RX6_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x8u, st->rx6_cidx);

    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x0u, ring_pci + MT6639_OFF_RX7_RING);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x4u, MT6639_RX7_DESC_COUNT);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x8u, st->rx7_cidx);

    glo = MT6639_GLO_CFG_TX_DMA_EN
        | MT6639_GLO_CFG_RX_DMA_EN
        | MT6639_GLO_CFG_TX_WB_DDONE
        | MT6639_GLO_CFG_FIFO_LITTLE_ENDIAN
        | MT6639_GLO_CFG_CSR_RX_WB_DDONE
        | MT6639_GLO_CFG_CSR_DISP_BASE_CHAIN_EN
        | MT6639_GLO_CFG_CSR_LBK_RX_Q_SEL_EN
        | MT6639_GLO_CFG_OMIT_RX_INFO_PFET2
        | MT6639_GLO_CFG_OMIT_TX_INFO
        | MT6639_GLO_CFG_CLK_GATE_DIS;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_GLO_CFG, glo);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_GLO_CFG_EXT1, 0x8C800404u | (1u << 28u));
    mt6639_reg_wr32(ops, MT6639_WFDMA0_GLO_CFG_EXT2, 0x44u);
    /* Match Android mt6639ConfigWfdmaRxRingThreshold(ad, 0, FALSE) (mt6639.c:2147-2158) */
    for (uint32_t th = MT6639_WFDMA0_PAUSE_RX_Q_TH10; th <= MT6639_WFDMA0_PAUSE_RX_Q_TH1110; th += 4u) {
        mt6639_reg_wr32(ops, th, MT6639_WFDMA0_PAUSE_RX_Q_TH_DEFAULT);
    }
    st->glo_cfg = mt6639_reg_rd32(ops, MT6639_WFDMA0_GLO_CFG);
    return MT6639_OK;
}

/* Program MT6639 MCU EMI base & size registers BEFORE Patch/PHY/RAM download
 * (verbatim match to Android mt6639SetupMcuEmiAddr, mt6639.c:2916-2933). */
static inline Mt6639Status mt6639_setup_mcu_emi(
    const Mt6639Ops *ops, uint32_t pci_emi_base, uint32_t emi_size, Mt6639State *st)
{
    if (!ops || !ops->bar0_read32 || !ops->bar0_write32) return MT6639_ERR_ARG;
    if (pci_emi_base == 0u || (pci_emi_base & 0xFFFFu) != 0u || emi_size < 0x600000u) {
        return MT6639_ERR_ARG;
    }
    mt6639_reg_wr32(ops, MT6639_CONN_CFG_ON_CONN_ON_EMI_ADDR, pci_emi_base >> 16u);
    mt6639_reg_wr32(ops, MT6639_EMI_SIZE_ADDR, emi_size);
    if (st) {
        st->emi_pci_base = pci_emi_base;
        st->emi_size = emi_size;
        st->emi_addr_reg = mt6639_reg_rd32(ops, MT6639_CONN_CFG_ON_CONN_ON_EMI_ADDR);
        st->emi_size_reg = mt6639_reg_rd32(ops, MT6639_EMI_SIZE_ADDR);
    }
    return MT6639_OK;
}

/* Sample live WM MCU PC and GPR/LP via static CONN_DBG_CTL (dbg_mt6639.c:2084-2130, 5606-5614). */
static inline bool mt6639_read_mcu_pc_sample(const Mt6639Ops *ops, Mt6639McuPcSample *out)
{
    if (!ops || !out || !ops->bar0_read32 || !ops->bar0_write32) return false;
    uint32_t v = mt6639_reg_rd32(ops, MT6639_CONN_DBG_CTL_WF_MCU_PC_LOG_SEL);
    mt6639_reg_wr32(ops, MT6639_CONN_DBG_CTL_WF_MCU_PC_LOG_SEL, (v & ~0x3Fu) | MT6639_CONN_DBG_CURRENT_PC_IDX);
    v = mt6639_reg_rd32(ops, MT6639_CONN_DBG_CTL_WF_MCU_GPR_LOG_SEL);
    mt6639_reg_wr32(ops, MT6639_CONN_DBG_CTL_WF_MCU_GPR_LOG_SEL, (v & ~0x3Fu) | 0x3Fu);
    v = mt6639_reg_rd32(ops, MT6639_CONN_DBG_CTL_WF_MCU_DBGOUT_SEL);
    mt6639_reg_wr32(ops, MT6639_CONN_DBG_CTL_WF_MCU_DBGOUT_SEL, v & ~0x7u);
    out->pc = mt6639_reg_rd32(ops, MT6639_CONN_DBG_CTL_WF_MCU_PC_LOG);
    out->lp = mt6639_reg_rd32(ops, MT6639_CONN_DBG_CTL_WF_MCU_GPR_LOG);
    return true;
}

static inline void mt6639_parse_emi_fw_log_sub(
    const uint8_t *emi_va, uint32_t emi_bytes, uint32_t rel_base, uint32_t sub_len,
    Mt6639EmiFwLogRing *out)
{
    memset(out, 0, sizeof(*out));
    /* Real MT6639 firmware places WF_WM sub-header immediately after key[8] at +0x40 (64B) */
    if (rel_base < 64u || (rel_base & 7u) != 0u || sub_len == 0u || (sub_len & 7u) != 0u ||
        sub_len > MT6639_EMI_FW_LOG_MAX_SUB_LEN) {
        return;
    }
    if (rel_base > emi_bytes - MT6639_EMI_FW_LOG_BASE) return;
    uint32_t hdr_off = MT6639_EMI_FW_LOG_BASE + rel_base;
    if (hdr_off > emi_bytes - 32u) return;
    uint32_t buf_off = hdr_off + 32u;
    if (sub_len > emi_bytes - buf_off) return;
    out->valid = true;
    out->hdr_off = hdr_off;
    out->buf_off = buf_off;
    out->length = sub_len;
    out->rp = mt6639_le32(emi_va + hdr_off + 0u);
    out->wp = mt6639_le32(emi_va + hdr_off + 4u);
    out->iwp = mt6639_le32(emi_va + hdr_off + 8u);
}

/* Parse FW_LOG_COMMON_HEADER & FW_LOG_SUB_HEADER from MCU EMI (fw_log.h + fw_log_emi.c). */
static inline bool mt6639_parse_emi_fw_log(
    const uint8_t *emi_va, uint32_t emi_bytes, Mt6639EmiFwLogInfo *out)
{
    if (!emi_va || !out) return false;
    memset(out, 0, sizeof(*out));
    if (emi_bytes < MT6639_EMI_FW_LOG_BASE + 96u) return false;
    const uint8_t *hdr = emi_va + MT6639_EMI_FW_LOG_BASE;
    if (memcmp(hdr + 56u, "EMIFWLOG", 8u) != 0) return false;
    out->magic_ok = true;
    mt6639_parse_emi_fw_log_sub(emi_va, emi_bytes, mt6639_le32(hdr + 0u), mt6639_le32(hdr + 4u), &out->wifi);
    mt6639_parse_emi_fw_log_sub(emi_va, emi_bytes, mt6639_le32(hdr + 8u), mt6639_le32(hdr + 12u), &out->mcu);
    return true;
}

/* Extract sanitized printable ASCII tail bytes from an EMI FW log ring. */
static inline uint32_t mt6639_extract_emi_fw_log_tail(
    const uint8_t *emi_va, uint32_t emi_bytes, const Mt6639EmiFwLogRing *ring,
    char *out, uint32_t out_cap)
{
    if (!out || out_cap == 0u) return 0u;
    out[0] = '\0';
    if (!emi_va || !ring || !ring->valid || out_cap == 1u) return 0u;
    if (ring->buf_off > emi_bytes || ring->length > emi_bytes - ring->buf_off || ring->length == 0u) {
        return 0u;
    }
    uint32_t wp = (ring->iwp > 0u && ring->iwp < ring->length) ? ring->iwp
                : ((ring->wp > 0u && ring->wp < ring->length) ? ring->wp : 0u);
    if (wp == 0u) return 0u;

    const uint8_t *buf = emi_va + ring->buf_off;
    uint32_t max_take = out_cap - 1u;
    if (max_take > ring->length) max_take = ring->length;

    bool wrapped = (ring->rp > wp) || (buf[ring->length - 1u] != 0u);
    uint32_t take = (wp >= max_take || wrapped) ? max_take : wp;
    uint32_t start = (wp >= take) ? (wp - take) : (ring->length - (take - wp));

    for (uint32_t i = 0u; i < take; ++i) {
        uint8_t b = buf[(start + i) % ring->length];
        if (b >= 0x20u && b <= 0x7Eu) out[i] = (char)b;
        else if (b == '\n' || b == '\r' || b == '\t') out[i] = ' ';
        else out[i] = '.';
    }
    out[take] = '\0';
    return take;
}

static inline Mt6639Status mt6639_tx15_submit_wait(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, const uint8_t *pkt, uint32_t pkt_len, uint32_t timeout_ms)
{
    if (!pkt || pkt_len == 0u || pkt_len > MT6639_TX_CMD_BUF_BYTES) return MT6639_ERR_ARG;

    uint32_t slot = st->tx15_cidx;
    uint32_t buf_off = MT6639_OFF_TX15_BUFS + slot * MT6639_TX_CMD_BUF_BYTES;
    memcpy(arena_va + buf_off, pkt, pkt_len);
    mt6639_buf_clean(ops, buf_off, (pkt_len + 63u) & ~63u);

    Mt6639WfdmaDesc *tx15 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_TX15_RING);
    tx15[slot].sdp0 = pci_arena_base + buf_off;
    tx15[slot].ctrl = (1u << 30u) | ((pkt_len & 0x3FFFu) << 16u); /* LS0=1, DMADONE=0 */
    tx15[slot].sdp1 = 0u;
    tx15[slot].info = 0u;
    mt6639_ring_sync(ops, MT6639_OFF_TX15_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);

    st->tx15_cidx = (slot + 1u) % MT6639_TX15_DESC_COUNT;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0x8u, st->tx15_cidx);

    uint32_t iters = timeout_ms * 10u; /* 100 us step */
    for (uint32_t i = 0u; i < iters; ++i) {
        mt6639_ring_sync(ops, MT6639_OFF_TX15_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
        uint32_t ctrl = tx15[slot].ctrl;
        st->tx15_desc_ctrl = ctrl;
        if ((ctrl & (1u << 31u)) != 0u) {
            st->tx_dma_done = true;
            st->tx15_didx = mt6639_reg_rd32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0xCu);
            return MT6639_OK;
        }
        ops->delay_us(ops->ctx, 100u);
    }
    st->tx15_didx = mt6639_reg_rd32(ops, MT6639_WFDMA0_TX_RING15_CTRL0 + 0xCu);
    st->last_error = MT6639_ERR_TX_DMA_TIMEOUT;
    return MT6639_ERR_TX_DMA_TIMEOUT;
}

static inline Mt6639Status mt6639_rx6_poll_one(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_len, uint32_t timeout_ms)
{
    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_RX6_RING);
    uint32_t slot = st->rx6_next;
    uint32_t iters = timeout_ms * 10u; /* 100 us step */

    for (uint32_t i = 0u; i < iters; ++i) {
        mt6639_ring_sync(ops, MT6639_OFF_RX6_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
        uint32_t ctrl = rx6[slot].ctrl;
        st->rx6_desc_ctrl = ctrl;
        if ((ctrl & (1u << 31u)) != 0u) {
            st->rx_evt_done = true;
            uint32_t pkt_len = (ctrl >> 16u) & 0x3FFFu;
            if (pkt_len > MT6639_RX_BUF_BYTES) pkt_len = MT6639_RX_BUF_BYTES;
            uint32_t buf_off = MT6639_OFF_RX6_BUFS + slot * MT6639_RX_BUF_BYTES;
            mt6639_buf_inval(ops, buf_off, (pkt_len + 63u) & ~63u);

            uint32_t copy_len = (pkt_len < out_cap) ? pkt_len : out_cap;
            if (out_buf && copy_len > 0u) {
                memcpy(out_buf, arena_va + buf_off, copy_len);
            }
            if (out_len) *out_len = pkt_len;

            /* Re-arm consumed RX6 descriptor immediately */
            rx6[slot].sdp0 = pci_arena_base + buf_off;
            rx6[slot].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
            rx6[slot].sdp1 = 0u;
            rx6[slot].info = 0u;
            mt6639_ring_sync(ops, MT6639_OFF_RX6_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);

            st->rx6_cidx = slot;
            st->rx6_next = (slot + 1u) % MT6639_RX6_DESC_COUNT;
            mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x8u, st->rx6_cidx);
            st->rx6_didx = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0xCu);
            return MT6639_OK;
        }
        ops->delay_us(ops->ctx, 100u);
    }

    st->rx6_didx = mt6639_reg_rd32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0xCu);
    st->last_error = MT6639_ERR_RX_EVT_TIMEOUT;
    return MT6639_ERR_RX_EVT_TIMEOUT;
}

static inline bool mt6639_parse_init_evt_hdr(
    const uint8_t *rx_buf, uint32_t rx_len, uint8_t *out_eid, uint8_t *out_seq, uint32_t *out_payload_off)
{
    /* Verified on live MT6639 E2 silicon: 32B HW_MAC_RX_DESC_T + 8B INIT_WIFI_EVENT (pkt_type=0x0007 or 0xE000) */
    static const uint32_t kBases[2] = { MT6639_RXD_SIZE, 0u };
    for (uint32_t b = 0u; b < 2u; ++b) {
        uint32_t base = kBases[b];
        if (rx_len < base + 8u) continue;
        uint16_t pkt_type = mt6639_le16(rx_buf + base + 2u);
        if (pkt_type == MT6639_INIT_EVT_PKT_TYPE_RXEVT || pkt_type == MT6639_INIT_EVT_PKT_TYPE_E000) {
            if (out_eid) *out_eid = rx_buf[base + 4u];
            if (out_seq) *out_seq = rx_buf[base + 5u];
            if (out_payload_off) *out_payload_off = base + 8u;
            return true;
        }
    }
    return false;
}

static inline Mt6639Status mt6639_send_init_cmd_wait_evt(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st,
    uint8_t cid, const void *payload, uint32_t payload_len,
    uint8_t expected_eid, uint8_t *evt_buf, uint32_t evt_cap,
    uint32_t *out_evt_len, uint32_t *out_payload_off, uint32_t timeout_ms)
{
    uint8_t cmd_pkt[1024];
    uint8_t seq = mt6639_next_seq(st);
    uint32_t cmd_len = mt6639_build_init_cmd(cmd_pkt, sizeof(cmd_pkt), cid, seq, payload, payload_len);
    if (cmd_len == 0u) return MT6639_ERR_ARG;

    Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, st, cmd_pkt, cmd_len, 500u);
    if (rc != MT6639_OK) return rc;

    for (uint32_t tries = 0u; tries < 32u; ++tries) {
        uint32_t rx_len = 0u;
        rc = mt6639_rx6_poll_one(ops, arena_va, pci_arena_base, st, evt_buf, evt_cap, &rx_len, timeout_ms);
        if (rc != MT6639_OK) return rc;
        uint8_t eid = 0u, eseq = 0u;
        uint32_t poff = 0u;
        uint32_t copied_len = rx_len < evt_cap ? rx_len : evt_cap;
        if (mt6639_parse_init_evt_hdr(evt_buf, copied_len, &eid, &eseq, &poff) &&
            eid == expected_eid && (cid != MT6639_INIT_CMD_ID_PHY_ACTION || eseq == seq)) {
            if (out_evt_len) *out_evt_len = copied_len;
            if (out_payload_off) *out_payload_off = poff;
            return MT6639_OK;
        }
        st->fw_unsolicited_evts++;
    }
    st->last_error = MT6639_ERR_RX_EVT_TIMEOUT;
    return MT6639_ERR_RX_EVT_TIMEOUT;
}

/* Stream raw firmware bytes on WFDMA0 TX Ring 16 (CONNAC3X_FWDL_TX_RING_IDX, NO TXD header!) */
static inline Mt6639Status mt6639_tx16_stream_section(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st,
    const uint8_t *data, uint32_t len)
{
    if (!data && len > 0u) return MT6639_ERR_ARG;
    Mt6639WfdmaDesc *tx16 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_TX16_RING);
    uint32_t off = 0u;

    while (off < len) {
        /* Recycle completed descriptors before queueing next batch */
        while (st->tx16_tail != st->tx16_cidx) {
            uint32_t t = st->tx16_tail;
            mt6639_ring_sync(ops, MT6639_OFF_TX16_RING + t * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
            if ((tx16[t].ctrl & (1u << 31u)) == 0u) break;
            st->tx16_tail = (t + 1u) % MT6639_TX16_DESC_COUNT;
        }

        uint32_t inflight = (st->tx16_cidx + MT6639_TX16_DESC_COUNT - st->tx16_tail) % MT6639_TX16_DESC_COUNT;
        if (inflight >= (MT6639_TX16_DESC_COUNT - 2u)) {
            /* Wait for tail descriptor to finish */
            bool freed = false;
            uint32_t t = st->tx16_tail;
            for (uint32_t w = 0u; w < 10000u; ++w) {
                mt6639_ring_sync(ops, MT6639_OFF_TX16_RING + t * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
                if ((tx16[t].ctrl & (1u << 31u)) != 0u) {
                    st->tx16_tail = (t + 1u) % MT6639_TX16_DESC_COUNT;
                    freed = true;
                    break;
                }
                ops->delay_us(ops->ctx, 50u);
            }
            if (!freed) {
                st->last_error = MT6639_ERR_FWDL_TX16_TIMEOUT;
                return MT6639_ERR_FWDL_TX16_TIMEOUT;
            }
            continue;
        }

        /* Queue up to 16 chunks before kicking TX16 CIDX */
        uint32_t batch = 0u;
        while (off < len && batch < 16u) {
            uint32_t next_cidx = (st->tx16_cidx + 1u) % MT6639_TX16_DESC_COUNT;
            if (next_cidx == st->tx16_tail) break;

            uint32_t chunk = len - off;
            if (chunk > MT6639_FWDL_CHUNK_BYTES) chunk = MT6639_FWDL_CHUNK_BYTES;

            uint32_t slot = st->tx16_cidx;
            uint32_t buf_off = MT6639_OFF_TX16_BUFS + slot * MT6639_FWDL_CHUNK_BYTES;
            memcpy(arena_va + buf_off, data + off, chunk);
            mt6639_buf_clean(ops, buf_off, (chunk + 63u) & ~63u);

            tx16[slot].sdp0 = pci_arena_base + buf_off;
            tx16[slot].ctrl = (1u << 30u) | ((chunk & 0x3FFFu) << 16u); /* LS0=1, DMADONE=0 */
            tx16[slot].sdp1 = 0u;
            tx16[slot].info = 0u;
            mt6639_ring_sync(ops, MT6639_OFF_TX16_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);

            st->tx16_cidx = next_cidx;
            off += chunk;
            batch++;
        }
        mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING16_CTRL0 + 0x8u, st->tx16_cidx);
    }

    /* Drain all in-flight TX16 chunks before returning */
    while (st->tx16_tail != st->tx16_cidx) {
        uint32_t t = st->tx16_tail;
        bool done = false;
        for (uint32_t w = 0u; w < 20000u; ++w) {
            mt6639_ring_sync(ops, MT6639_OFF_TX16_RING + t * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
            if ((tx16[t].ctrl & (1u << 31u)) != 0u) {
                done = true;
                break;
            }
            ops->delay_us(ops->ctx, 50u);
        }
        if (!done) {
            st->last_error = MT6639_ERR_FWDL_TX16_TIMEOUT;
            return MT6639_ERR_FWDL_TX16_TIMEOUT;
        }
        st->tx16_tail = (t + 1u) % MT6639_TX16_DESC_COUNT;
    }
    return MT6639_OK;
}

/* Phase 2A ROM register access probe (now uses persistent rings & exact 32B Connac3x RXD parser) */
static inline Mt6639Status mt6639_wfdma_rom_probe(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st)
{
    Mt6639Status rc = mt6639_wfdma_init_rings(ops, arena_va, pci_arena_base, st);
    if (rc != MT6639_OK) return rc;

    st->stage = 7u;
    uint8_t payload[12];
    memset(payload, 0, sizeof(payload));
    uint32_t reg_addr = MT6639_TOP_HVR;
    memcpy(payload + 4u, &reg_addr, 4u);

    uint8_t evt_buf[256];
    memset(evt_buf, 0, sizeof(evt_buf));
    uint32_t evt_len = 0u, poff = 0u;
    rc = mt6639_send_init_cmd_wait_evt(
        ops, arena_va, pci_arena_base, st,
        MT6639_INIT_CMD_ID_ACCESS_REG, payload, (uint32_t)sizeof(payload),
        MT6639_INIT_EVENT_ID_ACCESS_REG, evt_buf, (uint32_t)sizeof(evt_buf),
        &evt_len, &poff, 500u);
    st->host_int_sta = mt6639_reg_rd32(ops, MT6639_WFDMA0_HOST_INT_STA);
    if (rc != MT6639_OK) return rc;

    st->rom_evt_len = evt_len;
    for (uint32_t w = 0u; w < 12u; ++w) {
        st->rom_evt_words[w] = mt6639_le32(evt_buf + w * 4u);
    }
    st->rom_evt_hdr = st->rom_evt_words[0];

    if (evt_len >= poff + 8u) {
        uint32_t raddr = mt6639_le32(evt_buf + poff + 0u);
        uint32_t rdata = mt6639_le32(evt_buf + poff + 4u);
        if (raddr == MT6639_TOP_HVR) {
            st->rom_hvr_val = rdata;
            st->rom_reg_matched = true;
        }
    }
    st->stage = 8u;
    return MT6639_OK;
}

/* =========================================================================
 * 6. Phase 2B-1: Patch V2 + Connac RAM Download + Ready + GET_NIC_CAPABILITY_V2
 * ========================================================================= */
static inline uint32_t mt6639_patch_datamode_v2(uint32_t sec_info)
{
    uint32_t mode = MT6639_DL_CFG_ACK_OPTION;
    if (sec_info == 0xFFFFFFFFu) return mode;
    uint32_t enc = (sec_info >> 24u) & 0xFFu;
    if (enc == 0x01u) { /* AES */
        mode |= MT6639_DL_CFG_ENCRYPTION_MODE
             |  (((sec_info & 0xFFu) << 1u) & MT6639_DL_CFG_KEY_INDEX_MASK)
             |  MT6639_DL_CFG_RESET_OPTION;
    } else if (enc == 0x02u) { /* SCRAMBLE */
        mode |= MT6639_DL_CFG_ENCRYPTION_MODE
             |  MT6639_DL_CFG_ENCRY_MODE_SEL
             |  MT6639_DL_CFG_RESET_OPTION;
    }
    return mode;
}

static inline uint32_t mt6639_ram_datamode(uint8_t feat)
{
    uint32_t mode = MT6639_DL_CFG_ACK_OPTION;
    if ((feat & MT6639_FW_FEAT_ENCRY) != 0u) {
        mode |= MT6639_DL_CFG_RESET_OPTION
             |  (feat & MT6639_FW_FEAT_KEY_MASK)
             |  MT6639_DL_CFG_ENCRYPTION_MODE;
        if ((feat & MT6639_FW_FEAT_ENCRY_MODE) != 0u) {
            mode |= MT6639_DL_CFG_ENCRY_MODE_SEL;
        }
    }
    return mode;
}

static inline Mt6639Status mt6639_download_patch_v2(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st,
    const uint8_t *patch_buf, size_t patch_len)
{
    if (!ops || !arena_va || !st || !patch_buf || patch_len < 96u) {
        if (st) st->last_error = MT6639_ERR_FW_PARSE;
        return MT6639_ERR_FW_PARSE;
    }

    st->stage = 9u;
    uint32_t patch_ver = mt6639_le32(patch_buf + 24u);
    if (patch_ver != MT6639_PATCH_V2_MAGIC) {
        st->last_error = MT6639_ERR_FW_PARSE;
        return MT6639_ERR_FW_PARSE;
    }
    uint32_t sec_num = mt6639_be32(patch_buf + 32u + 12u); /* PATCH_GLO_DESC.section_num */
    if (sec_num == 0u || sec_num > 32u || (size_t)(96u + sec_num * 64u) > patch_len) {
        st->last_error = MT6639_ERR_FW_PARSE;
        return MT6639_ERR_FW_PARSE;
    }

    /* 1. Patch Semaphore Control (fw_dl.c:wlanPatchIsDownloaded) */
    uint8_t sema_status = MT6639_PATCH_STATUS_NO_SEMA_NEED;
    for (uint32_t attempt = 0u; attempt < 20u; ++attempt) {
        if (attempt > 0u) ops->delay_us(ops->ctx, 50000u);
        uint8_t scmd[4] = { 1u, 0u, 0u, 0u }; /* PATCH_GET_SEMA_CONTROL */
        uint8_t evt[128];
        uint32_t elen = 0u, poff = 0u;
        Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
            ops, arena_va, pci_arena_base, st,
            MT6639_INIT_CMD_ID_PATCH_SEMA_CTRL, scmd, 4u,
            MT6639_INIT_EVENT_ID_PATCH_SEMA_CTRL, evt, (uint32_t)sizeof(evt),
            &elen, &poff, 1000u);
        if (rc != MT6639_OK) return rc;
        sema_status = (elen > poff) ? evt[poff] : 0xFFu;
        st->patch_sema_status = sema_status;
        if (sema_status != MT6639_PATCH_STATUS_NO_SEMA_NEED) break;
    }
    if (sema_status == MT6639_PATCH_STATUS_NO_NEED) {
        st->patch_done = true;
        return MT6639_OK;
    }
    if (sema_status != MT6639_PATCH_STATUS_GET_SEMA_NEED) {
        st->last_error = MT6639_ERR_PATCH_SEMA;
        return MT6639_ERR_PATCH_SEMA;
    }

    /* 2. Download each Patch V2 section */
    uint32_t sec_info_last = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < sec_num; ++i) {
        const uint8_t *smap = patch_buf + 96u + i * 64u;
        uint32_t stype = mt6639_be32(smap + 0u);
        if ((stype & 0xFFFFu) != MT6639_PATCH_SEC_TYPE_BIN_INFO) continue;
        sec_info_last = mt6639_be32(smap + 20u);
    }
    uint32_t data_mode = mt6639_patch_datamode_v2(sec_info_last);

    for (uint32_t i = 0u; i < sec_num; ++i) {
        const uint8_t *smap = patch_buf + 96u + i * 64u;
        uint32_t stype  = mt6639_be32(smap + 0u);
        uint32_t soff   = mt6639_be32(smap + 4u);
        uint32_t dl_adr = mt6639_be32(smap + 12u);
        uint32_t dl_sz  = mt6639_be32(smap + 16u);
        if ((stype & 0xFFFFu) != MT6639_PATCH_SEC_TYPE_BIN_INFO) continue;
        if (dl_sz == 0u || (size_t)soff > patch_len || (size_t)dl_sz > patch_len - (size_t)soff) {
            st->last_error = MT6639_ERR_FW_PARSE;
            return MT6639_ERR_FW_PARSE;
        }

        uint8_t cfg[12];
        memcpy(cfg + 0u, &dl_adr, 4u);
        memcpy(cfg + 4u, &dl_sz, 4u);
        memcpy(cfg + 8u, &data_mode, 4u);
        uint8_t evt[128];
        uint32_t elen = 0u, poff = 0u;
        Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
            ops, arena_va, pci_arena_base, st,
            MT6639_INIT_CMD_ID_PATCH_START, cfg, 12u,
            MT6639_INIT_EVENT_ID_CMD_RESULT, evt, (uint32_t)sizeof(evt),
            &elen, &poff, 1000u);
        if (rc != MT6639_OK) return rc;
        st->last_cmd_evt_status = (elen > poff) ? evt[poff] : 0xFFu;
        if (st->last_cmd_evt_status != 0u) {
            st->last_error = MT6639_ERR_FWDL_CMD_FAIL;
            return MT6639_ERR_FWDL_CMD_FAIL;
        }

        rc = mt6639_tx16_stream_section(ops, arena_va, pci_arena_base, st, patch_buf + soff, dl_sz);
        if (rc != MT6639_OK) return rc;

        st->patch_sections_dl++;
        st->patch_bytes_dl += dl_sz;
    }

    /* 3. Patch Finish (INIT_CMD_ID_PATCH_FINISH, ucCheckCrc=0, ucType=0 WF) */
    uint8_t fcmd[4] = { 0u, 0u, 0u, 0u };
    uint8_t evt[128];
    uint32_t elen = 0u, poff = 0u;
    Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
        ops, arena_va, pci_arena_base, st,
        MT6639_INIT_CMD_ID_PATCH_FINISH, fcmd, 4u,
        MT6639_INIT_EVENT_ID_CMD_RESULT, evt, (uint32_t)sizeof(evt),
        &elen, &poff, 2000u);
    if (rc != MT6639_OK) return rc;
    st->last_cmd_evt_status = (elen > poff) ? evt[poff] : 0xFFu;
    if (st->last_cmd_evt_status != 0u) {
        st->last_error = MT6639_ERR_FWDL_CMD_FAIL;
        return MT6639_ERR_FWDL_CMD_FAIL;
    }

    st->patch_done = true;
    return MT6639_OK;
}

/* gen4m pre_cal.c and nic_init_cmd_event.h: lengths exclude the enclosing header.
 * COM_FEM is uint32_t ID, uint32_t pin count, 32 three-byte pins,
 * nine common flags and three bytes of tail padding. LAA has eight pin slots. */
enum {
    MT6639_PHY_TAG_NVRAM = 0, MT6639_PHY_TAG_CAL = 1,
    MT6639_PHY_TAG_COM_FEM = 2, MT6639_PHY_TAG_LAA = 3,
    MT6639_PHY_HEADER_BYTES = 8, MT6639_PHY_TLV_BYTES = 4,
    MT6639_PHY_NVRAM_BYTES = MT6639_O81A_EPAELNA_NVRAM_BYTES,
    MT6639_PHY_COM_FEM_BYTES = 116, MT6639_PHY_LAA_BYTES = 40,
    MT6639_PHY_FEM_PAYLOAD_BYTES = 176 + MT6639_O81A_EPAELNA_NVRAM_BYTES, /* 496B -> 560B INIT CMD */
    MT6639_PHY_CAL_PAYLOAD_BYTES = 184 + MT6639_O81A_EPAELNA_NVRAM_BYTES, /* 504B -> 568B INIT CMD */
    MT6639_PHY_FORCE_CAL_REQ = 0x01, MT6639_PHY_FORCE_CAL_RSP = 0x81,
    MT6639_PHY_RESPONSE_BYTES = 16, MT6639_PHY_RESPONSE_TIMEOUT_MS = 10000
};
#define MT6639_PHY_MAGIC 0x556789AAu

static inline uint32_t mt6639_build_phy_action_connfem(uint8_t *out, size_t cap, bool force_cal)
{
    static const uint8_t violin_pins[][3] = {
        {0x00, 0x03, 0}, {0x01, 0x02, 0}, {0x02, 0x04, 0},
        {0x04, 0x83, 0}, {0x05, 0x82, 0}, {0x06, 0x84, 0},
        {0x12, 0x4a, 0}, {0x0c, 0x4b, 0}, {0x14, 0x4c, 0},
        {0x0e, 0xca, 0}, {0x0f, 0xcb, 0}, {0x10, 0xcc, 0}
    };
    static const uint8_t common_flags[9] = {0x00, 0x81, 0x80, 0x80, 0x80};
    const uint32_t len = force_cal ? MT6639_PHY_CAL_PAYLOAD_BYTES : MT6639_PHY_FEM_PAYLOAD_BYTES;
    if (!out || cap < len) return 0u;
    memset(out, 0, len);
    const uint32_t magic = MT6639_PHY_MAGIC;
    const uint16_t body_len = (uint16_t)(len - MT6639_PHY_HEADER_BYTES);
    memcpy(out, &magic, sizeof(magic));
    out[4] = force_cal ? 4u : 3u;
    out[5] = 1u;
    memcpy(out + 6u, &body_len, sizeof(body_len));

    uint8_t *tlv = out + MT6639_PHY_HEADER_BYTES;
    if (force_cal) {
        tlv[0] = MT6639_PHY_TAG_CAL;
        tlv[2] = 4u; /* INIT_CMD_PHY_ACTION_CAL: force, no EMI backup, no skip */
        tlv[4] = MT6639_PHY_FORCE_CAL_REQ;
        tlv += MT6639_PHY_TLV_BYTES + 4u;
    }
    /* O81A factory ePA/eLNA NVRAM extract (Tags 7,8,9,21 = 319B -> 4B-aligned 320B),
     * matching Android pre_cal.c:wlanGetEpaElnaFromNvram() -> LEN[560] / LEN[568]. */
    const uint16_t nvram_len = (uint16_t)MT6639_PHY_NVRAM_BYTES;
    tlv[0] = MT6639_PHY_TAG_NVRAM;
    memcpy(tlv + 2u, &nvram_len, sizeof(nvram_len));
    memcpy(tlv + MT6639_PHY_TLV_BYTES, MT6639_O81A_EPAELNA_NVRAM, MT6639_PHY_NVRAM_BYTES);
    tlv += MT6639_PHY_TLV_BYTES + MT6639_PHY_NVRAM_BYTES;
    tlv[0] = MT6639_PHY_TAG_COM_FEM;
    tlv[2] = MT6639_PHY_COM_FEM_BYTES;
    uint8_t *fem = tlv + MT6639_PHY_TLV_BYTES;
    const uint32_t fem_id = 0x00330102u; /* O81A qm42195 + qm45197 */
    const uint32_t pins = sizeof(violin_pins) / sizeof(violin_pins[0]);
    memcpy(fem, &fem_id, sizeof(fem_id));
    memcpy(fem + 4u, &pins, sizeof(pins));
    memcpy(fem + 8u, violin_pins, sizeof(violin_pins));
    memcpy(fem + 8u + 32u * 3u, common_flags, sizeof(common_flags));
    tlv = fem + MT6639_PHY_COM_FEM_BYTES;
    tlv[0] = MT6639_PHY_TAG_LAA;
    tlv[2] = MT6639_PHY_LAA_BYTES;
    const uint32_t laa_chip_id = 0x6985u; /* mediatek,mt6985-connfem; zero LAA pins */
    memcpy(tlv + MT6639_PHY_TLV_BYTES, &laa_chip_id, sizeof(laa_chip_id));
    return len;
}

static inline Mt6639Status mt6639_phy_action_step(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, bool force_cal)
{
    uint8_t payload[MT6639_PHY_CAL_PAYLOAD_BYTES];
    uint8_t event[256];
    uint32_t len = mt6639_build_phy_action_connfem(payload, sizeof(payload), force_cal);
    uint32_t event_len = 0u, off = 0u;
    Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
        ops, arena_va, pci_arena_base, st, MT6639_INIT_CMD_ID_PHY_ACTION,
        payload, len, MT6639_INIT_EVENT_ID_PHY_ACTION, event, sizeof(event),
        &event_len, &off, MT6639_PHY_RESPONSE_TIMEOUT_MS);
    if (rc != MT6639_OK) return rc;
    const uint8_t *hdr = event + off;
    const uint32_t min_body = MT6639_PHY_TLV_BYTES + MT6639_PHY_RESPONSE_BYTES;
    if (event_len - off < MT6639_PHY_HEADER_BYTES + min_body ||
        mt6639_le32(hdr) != MT6639_PHY_MAGIC || hdr[4] == 0u || hdr[5] != 1u) {
        return MT6639_ERR_PHY_ACTION;
    }
    const uint32_t body = mt6639_le16(hdr + 6u);
    const uint8_t *tlv = hdr + MT6639_PHY_HEADER_BYTES;
    const uint16_t tag = mt6639_le16(tlv);
    const uint32_t tlv_len = mt6639_le16(tlv + 2u);
    if (body < min_body || body > event_len - off - MT6639_PHY_HEADER_BYTES ||
        tlv_len < MT6639_PHY_RESPONSE_BYTES || tlv_len > body - MT6639_PHY_TLV_BYTES) {
        return MT6639_ERR_PHY_ACTION;
    }
    const uint8_t *rsp = tlv + MT6639_PHY_TLV_BYTES;
    if (!force_cal) {
        st->phy_fem_tag = tag;
        st->phy_fem_status = rsp[1];
        return (tag == MT6639_PHY_TAG_COM_FEM || tag == MT6639_PHY_TAG_NVRAM) && rsp[1] == 0u
            ? MT6639_OK : MT6639_ERR_PHY_ACTION;
    }
    st->phy_cal_event = rsp[0];
    st->phy_cal_status = rsp[1];
    st->phy_cal_emi_addr = mt6639_le32(rsp + 4u);
    st->phy_cal_emi_len = mt6639_le32(rsp + 8u);
    st->phy_cal_temperature = mt6639_le32(rsp + 12u);
    return tag == MT6639_PHY_TAG_CAL && rsp[0] == MT6639_PHY_FORCE_CAL_RSP && rsp[1] == 0u
        ? MT6639_OK : MT6639_ERR_PHY_ACTION;
}

static inline Mt6639Status mt6639_phy_action_connfem(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st)
{
    st->phy_fem_tag = 0xffffu;
    st->phy_fem_status = st->phy_cal_event = st->phy_cal_status = 0xffu;
    st->phy_nvram_len = MT6639_PHY_NVRAM_BYTES;
    const int32_t previous_error = st->last_error;
    Mt6639Status fem_rc = mt6639_phy_action_step(ops, arena_va, pci_arena_base, st, false);
    st->phy_fem_rc = fem_rc;
    /* Android also makes the force-cal exchange after the standalone FEM
     * exchange. The CAL command carries the same FEM/LAA settings again. */
    Mt6639Status cal_rc = mt6639_phy_action_step(ops, arena_va, pci_arena_base, st, true);
    st->phy_cal_rc = cal_rc;
    st->last_error = cal_rc == MT6639_OK ? previous_error : cal_rc;
    return cal_rc;
}

static inline Mt6639Status mt6639_download_ram_connac(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st,
    const uint8_t *ram_buf, size_t ram_len)
{
    if (!ops || !arena_va || !st || !ram_buf || ram_len < 76u) {
        if (st) st->last_error = MT6639_ERR_FW_PARSE;
        return MT6639_ERR_FW_PARSE;
    }

    st->stage = 10u;
    /* TAILER_COMMON_FORMAT_T is the final 36 bytes */
    const uint8_t *com = ram_buf + (ram_len - 36u);
    uint8_t reg_num = com[2u];
    if (reg_num == 0u || reg_num > 16u || (size_t)(36u + (size_t)reg_num * 40u) >= ram_len) {
        st->last_error = MT6639_ERR_FW_PARSE;
        return MT6639_ERR_FW_PARSE;
    }
    const size_t reg_table_off = ram_len - 36u - (size_t)reg_num * 40u;

    /* Validate all region lengths before starting download */
    size_t file_off = 0u;
    uint32_t ram_entry = 0u;
    for (uint8_t i = 0u; i < reg_num; ++i) {
        const uint8_t *rt = ram_buf + reg_table_off + (size_t)i * 40u;
        uint32_t addr = mt6639_le32(rt + 16u);
        uint32_t rlen = mt6639_le32(rt + 20u);
        uint8_t  feat = rt[24u];
        if ((feat & (MT6639_FW_FEAT_COMPRESS | MT6639_FW_FEAT_DL_TO_EMI)) != 0u) {
            st->last_error = MT6639_ERR_FW_PARSE;
            return MT6639_ERR_FW_PARSE;
        }
        if ((size_t)rlen > reg_table_off - file_off) {
            st->last_error = MT6639_ERR_FW_PARSE;
            return MT6639_ERR_FW_PARSE;
        }
        if ((feat & MT6639_FW_FEAT_OVERRIDE_RAM_ADDR) != 0u && ram_entry == 0u) {
            ram_entry = addr;
        }
        file_off += rlen;
    }
    st->ram_entry_addr = ram_entry;

    /* Download each Connac RAM region */
    file_off = 0u;
    for (uint8_t i = 0u; i < reg_num; ++i) {
        const uint8_t *rt = ram_buf + reg_table_off + (size_t)i * 40u;
        uint32_t addr = mt6639_le32(rt + 16u);
        uint32_t rlen = mt6639_le32(rt + 20u);
        uint8_t  feat = rt[24u];

        if ((feat & MT6639_FW_FEAT_NOT_DOWNLOAD) != 0u || rlen == 0u) {
            file_off += rlen;
            continue;
        }
        uint32_t data_mode = mt6639_ram_datamode(feat);
        uint8_t cfg[12];
        memcpy(cfg + 0u, &addr, 4u);
        memcpy(cfg + 4u, &rlen, 4u);
        memcpy(cfg + 8u, &data_mode, 4u);
        uint8_t evt[128];
        uint32_t elen = 0u, poff = 0u;
        Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
            ops, arena_va, pci_arena_base, st,
            MT6639_INIT_CMD_ID_DOWNLOAD_CONFIG, cfg, 12u,
            MT6639_INIT_EVENT_ID_CMD_RESULT, evt, (uint32_t)sizeof(evt),
            &elen, &poff, 1000u);
        if (rc != MT6639_OK) return rc;
        st->last_cmd_evt_status = (elen > poff) ? evt[poff] : 0xFFu;
        if (st->last_cmd_evt_status != 0u) {
            st->last_error = MT6639_ERR_FWDL_CMD_FAIL;
            return MT6639_ERR_FWDL_CMD_FAIL;
        }

        rc = mt6639_tx16_stream_section(ops, arena_va, pci_arena_base, st, ram_buf + file_off, rlen);
        if (rc != MT6639_OK) return rc;

        file_off += rlen;
        st->ram_regions_dl++;
        st->ram_bytes_dl += rlen;
    }

    /* Send INIT_CMD_ID_WIFI_START (0x02) */
    uint8_t scmd[8];
    uint32_t override_flags = (ram_entry != 0u) ? 1u : 0u; /* START_OVERRIDE_START_ADDRESS */
    memcpy(scmd + 0u, &override_flags, 4u);
    memcpy(scmd + 4u, &ram_entry, 4u);
    uint8_t evt[128];
    uint32_t elen = 0u, poff = 0u;
    Mt6639Status rc = mt6639_send_init_cmd_wait_evt(
        ops, arena_va, pci_arena_base, st,
        MT6639_INIT_CMD_ID_WIFI_START, scmd, 8u,
        MT6639_INIT_EVENT_ID_CMD_RESULT, evt, (uint32_t)sizeof(evt),
        &elen, &poff, 3000u);
    if (rc != MT6639_OK) return rc;
    st->last_cmd_evt_status = (elen > poff) ? evt[poff] : 0xFFu;
    if (st->last_cmd_evt_status != 0u) {
        st->last_error = MT6639_ERR_FWDL_CMD_FAIL;
        return MT6639_ERR_FWDL_CMD_FAIL;
    }

    st->ram_done = true;
    return MT6639_OK;
}

static inline Mt6639Status mt6639_wait_fw_ready_and_query_cap(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base, Mt6639State *st)
{
    if (!ops || !arena_va || !st) return MT6639_ERR_ARG;

    /* Stage 11: Poll CONN_ON_MISC (0x7C0600F0) for WIFI_FUNC_NO_CR4_READY_BITS (0x3) */
    st->stage = 11u;
    bool ready = false;
    for (uint32_t ms = 0u; ms < 3000u; ++ms) {
        uint32_t misc = mt6639_reg_rd32(ops, MT6639_CONN_CFG_ON_CONN_ON_MISC);
        st->fw_ready_misc = misc;
        if ((misc & MT6639_WIFI_FUNC_READY_BITS) == MT6639_WIFI_FUNC_READY_BITS && misc != 0xFFFFFFFFu) {
            st->fw_ready_wait_ms = ms;
            ready = true;
            break;
        }
        ops->delay_us(ops->ctx, 1000u);
    }
    if (!ready) {
        st->last_error = MT6639_ERR_FW_READY_TIMEOUT;
        return MT6639_ERR_FW_READY_TIMEOUT;
    }
    st->fw_ready = true;

    /* Stage 12: Send Connac3x Unified Command UNI_CMD_ID_CHIP_CONFIG (0x0E) Tag 0x0003
     * -> receive UNI_EVENT_ID_CHIP_CAPABILITY (0x43) (nic_uni_cmd_event.c:1973-2120) */
    st->stage = 12u;
    uint8_t cap_req[8];
    memset(cap_req, 0, sizeof(cap_req));
    uint16_t req_tag = MT6639_UNI_CMD_CHIP_CFG_TAG_NIC_CAP; /* 0x0003 */
    uint16_t req_len = 4u;                                  /* sizeof(UNI_CMD_CHIP_CONFIG_NIC_CAPABILITY) */
    memcpy(cap_req + 4u, &req_tag, 2u);
    memcpy(cap_req + 6u, &req_len, 2u);

    uint8_t cmd_pkt[64];
    uint8_t seq = mt6639_next_seq(st);
    uint32_t cmd_len = mt6639_build_uni_cmd(
        cmd_pkt, sizeof(cmd_pkt),
        MT6639_UNI_CMD_ID_CHIP_CONFIG,
        MT6639_UNI_CMD_OPT_UNI_CMD, /* QUERY: BIT(1)=1, BIT(2)=0 */
        seq, cap_req, (uint32_t)sizeof(cap_req));
    Mt6639Status rc = mt6639_tx15_submit_wait(ops, arena_va, pci_arena_base, st, cmd_pkt, cmd_len, 1000u);
    if (rc != MT6639_OK) return rc;

    uint8_t rx_buf[2048];
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        uint32_t rx_len = 0u;
        rc = mt6639_rx6_poll_one(ops, arena_va, pci_arena_base, st, rx_buf, (uint32_t)sizeof(rx_buf), &rx_len, 2000u);
        if (rc != MT6639_OK) {
            st->last_error = MT6639_ERR_CAP_V2_TIMEOUT;
            return MT6639_ERR_CAP_V2_TIMEOUT;
        }
        if (st->fw_unsolicited_evts == 0u && rx_len >= 40u) {
            st->first_unsol_len = rx_len;
            st->first_unsol_w0  = mt6639_le32(rx_buf + 0u);
            st->first_unsol_w8  = mt6639_le32(rx_buf + 32u);
            st->first_unsol_w9  = mt6639_le32(rx_buf + 36u);
        }
        if (rx_len < MT6639_RXD_SIZE + 16u) {
            st->fw_unsolicited_evts++;
            continue;
        }
        /* struct WIFI_UNI_EVENT sits at offset 32 (size 12B); UNI_EVENT_CHIP_CAPABILITY at offset 44 */
        uint8_t eid = rx_buf[MT6639_RXD_SIZE + 4u];
        uint8_t opt = rx_buf[MT6639_RXD_SIZE + 6u];
        if ((opt & MT6639_UNI_EVT_OPT_UNI_EVT) == 0u || eid != MT6639_UNI_EVENT_ID_CHIP_CAPABILITY) {
            st->fw_unsolicited_evts++;
            continue;
        }

        st->cap_evt_len = rx_len;
        const uint32_t body_base = MT6639_RXD_SIZE + 12u; /* 44 */
        uint16_t evt_pkt_len = mt6639_le16(rx_buf + MT6639_RXD_SIZE);
        uint32_t limit = (rx_len < (uint32_t)sizeof(rx_buf)) ? rx_len : (uint32_t)sizeof(rx_buf);
        if (evt_pkt_len >= 16u && (MT6639_RXD_SIZE + (uint32_t)evt_pkt_len) < limit) {
            limit = MT6639_RXD_SIZE + (uint32_t)evt_pkt_len;
        }
        st->cap_elem_cnt = mt6639_le16(rx_buf + body_base);

        /* TAG_FOR_EACH: 4-byte TAG_HDR { u2Tag, u2Length (inclusive of 4B hdr) } */
        uint32_t off = body_base + 4u;
        while (off + 4u <= limit) {
            uint16_t tag = mt6639_le16(rx_buf + off + 0u);
            uint16_t tlen = mt6639_le16(rx_buf + off + 2u);
            if (tlen < 4u || tlen > limit - off) break;
            const uint8_t *b = rx_buf + off + 4u;
            uint32_t blen = (uint32_t)(tlen - 4u);
            if (tag == MT6639_TAG_CAP_HW_VERSION && blen >= 16u) {
                st->fw_product_id = mt6639_le16(b + 0u);
                st->fw_eco_ver = b[2u];
                st->fw_top_ip_id = mt6639_le32(b + 12u);
            } else if (tag == MT6639_TAG_CAP_SW_VERSION && blen >= 24u) {
                st->fw_sw_ver = mt6639_le16(b + 0u);
                st->fw_build_num = mt6639_le16(b + 2u);
                memcpy(st->fw_branch, b + 4u, 4u);
                st->fw_branch[4] = '\0';
                memcpy(st->fw_date, b + 8u, 16u);
                st->fw_date[16] = '\0';
            } else if (tag == MT6639_TAG_CAP_MAC_ADDR && blen >= 6u) {
                memcpy(st->mac_addr, b, 6u);
                bool any_nz = false;
                for (uint32_t k = 0u; k < 6u; ++k) {
                    if (st->mac_addr[k] != 0u) any_nz = true;
                }
                st->mac_valid = any_nz && ((st->mac_addr[0] & 1u) == 0u);
            } else if (tag == MT6639_TAG_CAP_PHY_CAP && blen >= 3u) {
                st->phy_ht = b[0u];
                st->phy_vht = b[1u];
                st->phy_5g = b[2u];
            } else if (tag == MT6639_TAG_CAP_6G_CAP && blen >= 4u) {
                /* struct CAP_6G_CAP (nic_cmd_event.h + nicCfgChipCap6GCap) */
                st->cap_6g_support = b[0u];
                st->cap_6g_path = b[1u];
                st->cap_dbdc_aa = b[2u];
                st->cap_dbdc_aa_min_freq = b[3u];
            }
            off += tlen;
        }
        st->cap_v2_ok = true;
        st->stage = 13u;
        return MT6639_OK;
    }

    st->last_error = MT6639_ERR_CAP_V2_TIMEOUT;
    return MT6639_ERR_CAP_V2_TIMEOUT;
}

/* =========================================================================
 * 7. Phase 2B-2: DMASHDL Init & Non-Blocking RX6 / RX4 / RX5 Ring Helpers
 * ========================================================================= */
static inline void mt6639_dmashdl_init(const Mt6639Ops *ops, Mt6639State *st)
{
    if (!ops || !st) return;

    /* Exact PCIe values from hal_dmashdl_mt6639.c + hal_dmashdl_mt6639.h */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_PACKET_MAX_SIZE, (0x18u << 16u) | 0x1u);
    mt6639_reg_wr32(ops, MT6639_DMASHDL_REFILL_CONTROL, 0xFFF00000u); /* Groups 0..3 refill enabled */

    for (uint32_t g = 0u; g < 16u; ++g) {
        uint32_t val = 0u;
        if (g < 4u) {
            val = (0x5E0u << 16u) | 0x10u; /* max=0x5E0, min=0x10 */
        } else if (g == 15u) {
            val = (0x30u << 16u) | 0x0u;   /* CMD group max=0x30 */
        }
        mt6639_reg_wr32(ops, MT6639_DMASHDL_GROUP0_CONTROL + g * 4u, val);
    }

    /* Queue-to-group mapping (Q0..31 -> 4x 32-bit nibble registers) */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_QUEUE_MAPPING0 + 0x0u, 0x21112000u); /* Q0..7 */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_QUEUE_MAPPING0 + 0x4u, 0x21112000u); /* Q8..15 */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_QUEUE_MAPPING0 + 0x8u, 0x00030003u); /* Q16..23 */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_QUEUE_MAPPING0 + 0xCu, 0x00000000u); /* Q24..31 */

    /* Priority-to-group mapping (P0..15) */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_HIF_SCHEDULER_SETTING0 + 0x0u, 0x76540123u);
    mt6639_reg_wr32(ops, MT6639_DMASHDL_HIF_SCHEDULER_SETTING0 + 0x4u, 0xFEDCBA98u);

    /* PAGE_SETTING (slot arbiter=0) & OPTIONAL_CONTROL (PCIe ack_cnt_th=5, active groups=0..3+15) */
    mt6639_reg_wr32(ops, MT6639_DMASHDL_PAGE_SETTING, 0x003E1000u);
    mt6639_reg_wr32(ops, MT6639_DMASHDL_OPTIONAL_CONTROL, 0x7005800Fu);
    /* Match Android mt6639ConfigWfdmaRxRingThreshold(ad, 2, TRUE) for high-throughput data RX4/RX5 */
    mt6639_reg_wr32(ops, MT6639_WFDMA0_PAUSE_RX_Q_TH54, MT6639_WFDMA0_PAUSE_RX_Q_TH_HIGH_TPUT);
    st->dmashdl_done = true;
}

/* Zero-copy / batch RX6 (Unified Events & Band-0 TX_FREE_DONE) helpers */
static inline bool mt6639_rx6_peek(
    const Mt6639Ops *ops, uint8_t *arena_va, Mt6639State *st,
    uint32_t *out_slot, const uint8_t **out_ptr, uint32_t *out_len)
{
    if (!ops || !arena_va || !st) return false;
    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_RX6_RING);
    uint32_t slot = st->rx6_next;

    mt6639_ring_sync(ops, MT6639_OFF_RX6_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    uint32_t ctrl = rx6[slot].ctrl;
    st->rx6_desc_ctrl = ctrl;
    if ((ctrl & (1u << 31u)) == 0u) return false;

    uint32_t pkt_len = (ctrl >> 16u) & 0x3FFFu;
    if (pkt_len > MT6639_RX_BUF_BYTES) pkt_len = MT6639_RX_BUF_BYTES;
    uint32_t buf_off = MT6639_OFF_RX6_BUFS + slot * MT6639_RX_BUF_BYTES;
    mt6639_buf_inval(ops, buf_off, (pkt_len + 63u) & ~63u);

    if (out_slot) *out_slot = slot;
    if (out_ptr)  *out_ptr  = arena_va + buf_off;
    if (out_len)  *out_len  = pkt_len;
    return true;
}

static inline void mt6639_rx6_rearm(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint32_t slot)
{
    Mt6639WfdmaDesc *rx6 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_RX6_RING);
    uint32_t buf_off = MT6639_OFF_RX6_BUFS + slot * MT6639_RX_BUF_BYTES;
    rx6[slot].sdp0 = pci_arena_base + buf_off;
    rx6[slot].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
    rx6[slot].sdp1 = 0u;
    rx6[slot].info = 0u;
    if (!ops->ring_va && ops->dma_flush) {
        ops->dma_flush(ops->ctx, MT6639_OFF_RX6_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    }
    st->rx6_cidx = slot;
    st->rx6_next = (slot + 1u) % MT6639_RX6_DESC_COUNT;
    st->rx6_pkts++;
}

static inline void mt6639_rx6_commit_cidx(const Mt6639Ops *ops, const Mt6639State *st)
{
    if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING6_CTRL0 + 0x8u, st->rx6_cidx);
}

/* Non-blocking pop of one completed packet from RX Ring 6 (Unified Events) */
static inline bool mt6639_rx6_try_pop(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_len)
{
    uint32_t slot = 0u, pkt_len = 0u;
    const uint8_t *ptr = NULL;
    if (!mt6639_rx6_peek(ops, arena_va, st, &slot, &ptr, &pkt_len)) return false;
    uint32_t copy_len = (pkt_len < out_cap) ? pkt_len : out_cap;
    if (out_buf && copy_len > 0u) memcpy(out_buf, ptr, copy_len);
    if (out_len) *out_len = pkt_len;
    mt6639_rx6_rearm(ops, arena_va, pci_arena_base, st, slot);
    mt6639_rx6_commit_cidx(ops, st);
    return true;
}

/* Zero-copy / batch RX Ring 4 (Band 0/Unified) & RX Ring 5 (Band 1) data frame helpers */
static inline bool mt6639_rx_data_peek(
    const Mt6639Ops *ops, uint8_t *arena_va, Mt6639State *st, uint32_t ring_idx,
    uint32_t *out_slot, const uint8_t **out_ptr, uint32_t *out_len)
{
    if (!ops || !arena_va || !st || (ring_idx != 4u && ring_idx != 5u)) return false;
    const uint32_t ring_off = (ring_idx == 4u) ? MT6639_OFF_RX4_RING : MT6639_OFF_RX5_RING;
    const uint32_t bufs_off = (ring_idx == 4u) ? MT6639_OFF_RX4_BUFS : MT6639_OFF_RX5_BUFS;
    uint32_t slot           = (ring_idx == 4u) ? st->rx4_next : st->rx5_next;

    Mt6639WfdmaDesc *ring = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + ring_off);
    mt6639_ring_sync(ops, ring_off + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    uint32_t ctrl = ring[slot].ctrl;
    if ((ctrl & (1u << 31u)) == 0u) return false;

    uint32_t pkt_len = (ctrl >> 16u) & 0x3FFFu;
    if (pkt_len > MT6639_RX_BUF_BYTES) pkt_len = MT6639_RX_BUF_BYTES;
    uint32_t buf_off = bufs_off + slot * MT6639_RX_BUF_BYTES;
    mt6639_buf_inval(ops, buf_off, (pkt_len + 63u) & ~63u);

    if (out_slot) *out_slot = slot;
    if (out_ptr)  *out_ptr  = arena_va + buf_off;
    if (out_len)  *out_len  = pkt_len;
    return true;
}

static inline void mt6639_rx_data_rearm(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint32_t ring_idx, uint32_t slot)
{
    const uint32_t ring_off = (ring_idx == 4u) ? MT6639_OFF_RX4_RING : MT6639_OFF_RX5_RING;
    const uint32_t bufs_off = (ring_idx == 4u) ? MT6639_OFF_RX4_BUFS : MT6639_OFF_RX5_BUFS;
    const uint32_t desc_cnt = (ring_idx == 4u) ? MT6639_RX4_DESC_COUNT : MT6639_RX5_DESC_COUNT;
    uint32_t *next_ptr      = (ring_idx == 4u) ? &st->rx4_next : &st->rx5_next;
    uint32_t *cidx_ptr      = (ring_idx == 4u) ? &st->rx4_cidx : &st->rx5_cidx;
    uint32_t *pkts_ptr      = (ring_idx == 4u) ? &st->rx4_pkts : &st->rx5_pkts;

    Mt6639WfdmaDesc *ring = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + ring_off);
    uint32_t buf_off = bufs_off + slot * MT6639_RX_BUF_BYTES;
    ring[slot].sdp0 = pci_arena_base + buf_off;
    ring[slot].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
    ring[slot].sdp1 = 0u;
    ring[slot].info = 0u;
    if (!ops->ring_va && ops->dma_flush) {
        ops->dma_flush(ops->ctx, ring_off + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    }

    *cidx_ptr = slot;
    *next_ptr = (slot + 1u) % desc_cnt;
    (*pkts_ptr)++;
}

static inline void mt6639_rx_data_commit_cidx(
    const Mt6639Ops *ops, const Mt6639State *st, uint32_t ring_idx)
{
    const uint32_t ctrl0_addr = (ring_idx == 4u) ? MT6639_WFDMA0_RX_RING4_CTRL0 : MT6639_WFDMA0_RX_RING5_CTRL0;
    const uint32_t cidx       = (ring_idx == 4u) ? st->rx4_cidx : st->rx5_cidx;
    if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
    mt6639_reg_wr32(ops, ctrl0_addr + 0x8u, cidx);
}

/* Non-blocking pop of one completed 802.11/802.3 frame from RX Ring 4 or RX Ring 5 */
static inline bool mt6639_rx_data_try_pop(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint32_t ring_idx, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_len)
{
    uint32_t slot = 0u, pkt_len = 0u;
    const uint8_t *ptr = NULL;
    if (!mt6639_rx_data_peek(ops, arena_va, st, ring_idx, &slot, &ptr, &pkt_len)) return false;
    uint32_t copy_len = (pkt_len < out_cap) ? pkt_len : out_cap;
    if (out_buf && copy_len > 0u) memcpy(out_buf, ptr, copy_len);
    if (out_len) *out_len = pkt_len;
    mt6639_rx_data_rearm(ops, arena_va, pci_arena_base, st, ring_idx, slot);
    mt6639_rx_data_commit_cidx(ops, st, ring_idx);
    return true;
}

/* Batch drain RX Ring 7 (Band 1 TxFreeDone / ICS) with a single CIDX commit */
static inline uint32_t mt6639_rx7_drain_batch(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint32_t max_pkts)
{
    if (!ops || !arena_va || !st) return 0u;
    Mt6639WfdmaDesc *rx7 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_RX7_RING);
    uint32_t drained = 0u;
    if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
    for (uint32_t i = 0u; i < max_pkts; ++i) {
        uint32_t slot = st->rx7_next;
        if (!ops->ring_va && ops->dma_flush) {
            ops->dma_flush(ops->ctx, MT6639_OFF_RX7_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
        }
        if ((rx7[slot].ctrl & (1u << 31u)) == 0u) break;
        uint32_t buf_off = MT6639_OFF_RX7_BUFS + slot * MT6639_RX_BUF_BYTES;
        rx7[slot].sdp0 = pci_arena_base + buf_off;
        rx7[slot].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
        rx7[slot].sdp1 = 0u;
        rx7[slot].info = 0u;
        if (!ops->ring_va && ops->dma_flush) {
            ops->dma_flush(ops->ctx, MT6639_OFF_RX7_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
        }
        st->rx7_cidx = slot;
        st->rx7_next = (slot + 1u) % MT6639_RX7_DESC_COUNT;
        st->rx7_pkts++;
        drained++;
    }
    if (drained > 0u) {
        if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
        mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x8u, st->rx7_cidx);
    }
    return drained;
}

/* Non-blocking pop of one completed event from RX Ring 7 (Band 1 TxFreeDone / ICS) */
static inline bool mt6639_rx7_try_pop(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint8_t *out_buf, uint32_t out_cap, uint32_t *out_len)
{
    if (!ops || !arena_va || !st) return false;
    Mt6639WfdmaDesc *rx7 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_RX7_RING);
    uint32_t slot = st->rx7_next;

    mt6639_ring_sync(ops, MT6639_OFF_RX7_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    uint32_t ctrl = rx7[slot].ctrl;
    if ((ctrl & (1u << 31u)) == 0u) return false;

    uint32_t pkt_len = (ctrl >> 16u) & 0x3FFFu;
    if (pkt_len > MT6639_RX_BUF_BYTES) pkt_len = MT6639_RX_BUF_BYTES;
    uint32_t buf_off = MT6639_OFF_RX7_BUFS + slot * MT6639_RX_BUF_BYTES;
    if (out_buf && out_cap > 0u) {
        mt6639_buf_inval(ops, buf_off, (pkt_len + 63u) & ~63u);
        uint32_t copy_len = (pkt_len < out_cap) ? pkt_len : out_cap;
        memcpy(out_buf, arena_va + buf_off, copy_len);
    }
    if (out_len) *out_len = pkt_len;

    rx7[slot].sdp0 = pci_arena_base + buf_off;
    rx7[slot].ctrl = (MT6639_RX_BUF_BYTES & 0x3FFFu) << 16u;
    rx7[slot].sdp1 = 0u;
    rx7[slot].info = 0u;
    mt6639_ring_sync(ops, MT6639_OFF_RX7_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);

    st->rx7_cidx = slot;
    st->rx7_next = (slot + 1u) % MT6639_RX7_DESC_COUNT;
    st->rx7_pkts++;
    mt6639_reg_wr32(ops, MT6639_WFDMA0_RX_RING7_CTRL0 + 0x8u, st->rx7_cidx);
    return true;
}

/* Batch TX0 Cut-Through helpers: reclaim once, fill N slots with 1 copy each, kick CIDX once */
static inline uint32_t mt6639_tx0_reclaim(
    const Mt6639Ops *ops, uint8_t *arena_va, Mt6639State *st)
{
    if (!ops || !arena_va || !st) return 0u;
    Mt6639WfdmaDesc *tx0 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_TX0_RING);
    uint32_t reclaimed = 0u;
    if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
    while (st->tx0_tail != st->tx0_cidx) {
        uint32_t t = st->tx0_tail;
        if (!ops->ring_va && ops->dma_flush) {
            ops->dma_flush(ops->ctx, MT6639_OFF_TX0_RING + t * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
        }
        if ((tx0[t].ctrl & (1u << 31u)) == 0u) break;
        st->tx0_tail = (t + 1u) % MT6639_TX0_DESC_COUNT;
        reclaimed++;
    }
    return reclaimed;
}

static inline bool mt6639_tx0_acquire_slot(
    uint8_t *arena_va, const Mt6639State *st, uint32_t *out_slot, uint8_t **out_payload_dst)
{
    if (!arena_va || !st || !out_slot || !out_payload_dst) return false;
    uint32_t slot = st->tx0_cidx;
    uint32_t next_cidx = (slot + 1u) % MT6639_TX0_DESC_COUNT;
    if (next_cidx == st->tx0_tail) return false;
    uint32_t buf_off = MT6639_OFF_TX0_BUFS + slot * MT6639_TX_DATA_BUF_BYTES;
    *out_slot = slot;
    *out_payload_dst = arena_va + buf_off + 64u;
    return true;
}

static inline void mt6639_tx0_enqueue_prepared(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, uint32_t slot, const uint8_t txd32[32], uint32_t frame_len)
{
    Mt6639WfdmaDesc *tx0 = (Mt6639WfdmaDesc *)(mt6639_ring_va(ops, arena_va) + MT6639_OFF_TX0_RING);
    uint32_t buf_off = MT6639_OFF_TX0_BUFS + slot * MT6639_TX_DATA_BUF_BYTES;
    uint8_t *dst = arena_va + buf_off;
    memcpy(dst, txd32, 32u);

    /* 32B CONNAC_APPEND (fillTxDescAppendByHostV2): bind token_id == slot (0..1023) */
    memset(dst + 32u, 0, 32u);
    uint16_t token_id = (uint16_t)(slot & 0x0FFFu);
    st->tx0_token_seq = (uint16_t)((token_id + 1u) & 0x0FFFu);
    uint16_t msdu_id = (uint16_t)(token_id | 0x8000u); /* TXD_MSDU_ID_VLD */
    uint32_t payload_pa = pci_arena_base + buf_off + 64u;
    uint16_t len0 = (uint16_t)((frame_len & 0x0FFFu) | 0x8000u); /* TXD_LEN_ML_V2 */
    memcpy(dst + 32u + 0u,  &msdu_id, 2u);
    memcpy(dst + 32u + 8u,  &payload_pa, 4u);
    memcpy(dst + 32u + 12u, &len0, 2u);

    mt6639_buf_clean(ops, buf_off, (64u + frame_len + 63u) & ~63u);

    tx0[slot].sdp0 = pci_arena_base + buf_off;
    tx0[slot].ctrl = (1u << 30u) | (64u << 16u); /* LS0=1, SDLen0=64, DMADONE=0 */
    tx0[slot].sdp1 = 0u;
    tx0[slot].info = 0u;
    if (!ops->ring_va && ops->dma_flush) {
        ops->dma_flush(ops->ctx, MT6639_OFF_TX0_RING + slot * MT6639_RING_DESC_BYTES, MT6639_RING_DESC_BYTES);
    }

    st->tx0_cidx = (slot + 1u) % MT6639_TX0_DESC_COUNT;
    st->tx0_pkts++;
}

static inline void mt6639_tx0_commit_cidx(const Mt6639Ops *ops, const Mt6639State *st)
{
    if (ops->ring_va && ops->ring_barrier) ops->ring_barrier(ops->ctx);
    mt6639_reg_wr32(ops, MT6639_WFDMA0_TX_RING0_CTRL0 + 0x8u, st->tx0_cidx);
}

/* Non-blocking submit of one Connac3x PCIe Cut-Through frame on WFDMA0 TX Ring 0.
 * Layout in 2 KiB TX0 slot (hal_pdma.c:4187 + cmm_asic_common.c:fillTxDescAppendByHostV2):
 *   [0..31]   : 32B HW_MAC_CONNAC3X_TX_DESC (txd32)
 *   [32..63]  : 32B CONNAC_APPEND (au2MsduId[0]=token|0x8000, u4Ptr0=slot_pa+64, u2Len0=len|0x8000)
 *   [64..64+N]: Frame payload (Ethernet-II or 802.11), N <= 1984
 * DMAD points to slot_pa with SDLen0 = 64 (TXD + CONNAC_APPEND). */
static inline Mt6639Status mt6639_tx0_submit(
    const Mt6639Ops *ops, uint8_t *arena_va, uint32_t pci_arena_base,
    Mt6639State *st, const uint8_t txd32[32], const uint8_t *frame, uint32_t frame_len)
{
    if (!ops || !arena_va || !st || !txd32 || !frame || frame_len == 0u ||
        frame_len > (MT6639_TX_DATA_BUF_BYTES - 64u)) {
        return MT6639_ERR_ARG;
    }
    (void)mt6639_tx0_reclaim(ops, arena_va, st);
    uint32_t slot = 0u;
    uint8_t *dst = NULL;
    if (!mt6639_tx0_acquire_slot(arena_va, st, &slot, &dst)) {
        return MT6639_ERR_TX_DMA_TIMEOUT;
    }
    memcpy(dst, frame, frame_len);
    mt6639_tx0_enqueue_prepared(ops, arena_va, pci_arena_base, st, slot, txd32, frame_len);
    mt6639_tx0_commit_cidx(ops, st);
    return MT6639_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MT6639_CORE_H */
