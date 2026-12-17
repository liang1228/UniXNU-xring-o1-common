/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMediaSmmuCore.h — Clean-room pure C11 freestanding ARM SMMUv3 hardware
 * core for Xiaomi Pad 7S Pro (violin / O81A / XRING O1) media subsystems:
 *   - media2_smmu@0xE540_0000 (VENC: TCU@0xE560_0000, TBU4@0xE560_1100,
 *     ID@0xE560_2000, SID=4, SSID=8, SSIDV=1, 3 ports +0x80..+0xA0)
 *   - media1_smmu@0xE780_0000 (VDEC: TCU@0xE7A0_4000, TBU0@0xE7A0_5000,
 *     ID@0xE7A0_3200, SID=2, SSID=3, SSIDV=1, 2 ports +0x00..+0x14)
 *
 * Strictly NS-EL1 MMIO only (zero SMC/HVC calls), zero libc dependencies,
 * native 16 KiB 3-level Stage-1 LPAE tables (TG0=0b10, OAS=40b) aligned 1:1
 * with XNU arm64e pages, mandatory COHACC=0 cache maintenance enforcement,
 * and [4 GiB, 8 GiB) IOVA fencing.
 */
#ifndef XRING_MEDIA_SMMU_CORE_H
#define XRING_MEDIA_SMMU_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Hardware Instances, Live IDRs & Register Offsets (NS-EL1 MMIO Only)
 * ============================================================================ */

enum XringMsmmuInstance {
    XRING_MSMMU_MEDIA2_VENC = 0,
    XRING_MSMMU_MEDIA1_VDEC = 1
};

/* Live-verified IDR0/1/3/5 on both media1_smmu and media2_smmu */
#define XRING_MSMMU_IDR0_LIVE               0x080F7E0Fu /* S1P=1, S2P=1, COHACC=0, CD2L=1, ST_LVL=2LVL */
#define XRING_MSMMU_IDR1_LIVE               0x0E739D08u /* SIDSIZE=8, SSIDSIZE=20, CMDQS=19, EVTQS=19 */
#define XRING_MSMMU_IDR3_LIVE               0x0000003Cu
#define XRING_MSMMU_IDR5_LIVE               0x00200072u /* FDT: STALL_MAX=0x20, OAS=40b(2), GRAN4K/16K/64K */
#define XRING_MSMMU_IDR5_SILICON            0x01000072u /* Live O81A silicon: STALL_MAX=0x100, OAS=40b, GRAN16K=1 */

/* Physical MMIO windows */
#define XRING_MSMMU_MEDIA2_BASE             0xE5400000ULL
#define XRING_MSMMU_MEDIA2_SIZE             0x00020000ULL
#define XRING_MSMMU_MEDIA2_TCU_BASE         0xE5600000ULL
#define XRING_MSMMU_MEDIA2_TBU4_BASE        0xE5601100ULL
#define XRING_MSMMU_MEDIA2_ID_BASE          0xE5602000ULL

#define XRING_MSMMU_MEDIA1_BASE             0xE7800000ULL
#define XRING_MSMMU_MEDIA1_SIZE             0x00020000ULL
#define XRING_MSMMU_MEDIA1_TCU_BASE         0xE7A04000ULL
#define XRING_MSMMU_MEDIA1_TBU0_BASE        0xE7A05000ULL
#define XRING_MSMMU_MEDIA1_ID_BASE          0xE7A03200ULL

/* IOVA window [4 GiB, 8 GiB) & AFBC PA sideband */
#define XRING_MSMMU_IOVA_MIN                0x100000000ULL
#define XRING_MSMMU_IOVA_MAX                0x200000000ULL
#define XRING_MSMMU_AFBC_PA_BIT38           (1ULL << 38)

/* ARM SMMUv3 architectural register offsets (ARM IHI0070) */
#define XRING_MSMMU_REG_IDR0                0x0000u
#define XRING_MSMMU_REG_IDR1                0x0004u
#define XRING_MSMMU_REG_IDR3                0x000Cu
#define XRING_MSMMU_REG_IDR5                0x0014u
#define XRING_MSMMU_REG_CR0                 0x0020u
#define XRING_MSMMU_REG_CR0ACK              0x0024u
#define XRING_MSMMU_REG_CR1                 0x0028u
#define XRING_MSMMU_REG_CR2                 0x002Cu
#define XRING_MSMMU_REG_GBPA                0x0044u
#define XRING_MSMMU_REG_IRQ_CTRL            0x0050u
#define XRING_MSMMU_REG_IRQ_CTRLACK         0x0054u
#define XRING_MSMMU_REG_GERROR              0x0060u
#define XRING_MSMMU_REG_GERRORN             0x0064u
#define XRING_MSMMU_REG_STRTAB_BASE         0x0080u
#define XRING_MSMMU_REG_STRTAB_CFG          0x0088u
#define XRING_MSMMU_REG_CMDQ_BASE           0x0090u
#define XRING_MSMMU_REG_CMDQ_PROD           0x0098u
#define XRING_MSMMU_REG_CMDQ_CONS           0x009Cu
#define XRING_MSMMU_REG_EVTQ_BASE           0x00A0u
#define XRING_MSMMU_REG_EVTQ_PROD           0x100A8u
#define XRING_MSMMU_REG_EVTQ_CONS           0x100ACu

/* CR0 / CR1 / CR2 / STRTAB bits */
#define XRING_MSMMU_CR0_SMMUEN              (1u << 0)
#define XRING_MSMMU_CR0_PRIQEN              (1u << 1)
#define XRING_MSMMU_CR0_EVTQEN              (1u << 2)
#define XRING_MSMMU_CR0_CMDQEN              (1u << 3)
#define XRING_MSMMU_CR1_TABLE_SH_SHIFT      10u
#define XRING_MSMMU_CR1_TABLE_OC_SHIFT      8u
#define XRING_MSMMU_CR1_TABLE_IC_SHIFT      6u
#define XRING_MSMMU_CR1_QUEUE_SH_SHIFT      4u
#define XRING_MSMMU_CR1_QUEUE_OC_SHIFT      2u
#define XRING_MSMMU_CR1_QUEUE_IC_SHIFT      0u
#define XRING_MSMMU_CR1_CACHE_NC            0u
#define XRING_MSMMU_CR1_CACHE_WB            1u
#define XRING_MSMMU_CR1_SH_OSH              2u
#define XRING_MSMMU_CR1_SH_ISH              3u
#define XRING_MSMMU_CR1_NC_OSH              0x00000820u
#define XRING_MSMMU_CR1_WB_ISH              0x00000D75u /* Matches xring_smmuv3.c arm_smmu_device_reset */
#define XRING_MSMMU_CR2_E2H                 (1u << 0)
#define XRING_MSMMU_CR2_RECINVSID           (1u << 1)
#define XRING_MSMMU_CR2_PTM                 (1u << 2)
#define XRING_MSMMU_GBPA_ABORT              (1u << 20)
#define XRING_MSMMU_GBPA_UPDATE             (1u << 31)
#define XRING_MSMMU_STRTAB_BASE_RA          (1ULL << 62)
#define XRING_MSMMU_STRTAB_BASE_ADDR_MASK   0x000FFFFFFFFFFFC0ULL
#define XRING_MSMMU_STRTAB_CFG_FMT_LINEAR   (0u << 16)
#define XRING_MSMMU_STRTAB_CFG_FMT_2LVL     (1u << 16)
#define XRING_MSMMU_STRTAB_CFG_SPLIT_SHIFT  6u
#define XRING_MSMMU_STRTAB_CFG_LOG2_MASK    0x3Fu

/* TCU / TBU Q-channel wrapper registers (NS MMIO) */
#define XRING_MSMMU_TCU_QCH_CG_CTRL         0x08u
#define XRING_MSMMU_TCU_QCH_CG_STATE        0x0Cu
#define XRING_MSMMU_TCU_QCH_PD_CTRL         0x10u
#define XRING_MSMMU_TCU_QCH_PD_STATE        0x14u
#define XRING_MSMMU_TBU_QCH_CG_CTRL         0x0Cu
#define XRING_MSMMU_TBU_QCH_CG_STATE        0x10u
#define XRING_MSMMU_TBU_QCH_PD_CTRL         0x14u
#define XRING_MSMMU_TBU_QCH_PD_STATE        0x18u
#define XRING_MSMMU_QCH_CG_CTRL_EN          (1u << 17)
#define XRING_MSMMU_QREQN_CG_SET            0x00010100u
#define XRING_MSMMU_QACCEPTN_CG_ST          (1u << 7)
#define XRING_MSMMU_QREQN_PD                (1u << 0)
#define XRING_MSMMU_QACCEPTN_PD             (1u << 2)

/* IDR bitfields */
#define XRING_MSMMU_IDR0_S2P                (1u << 0)
#define XRING_MSMMU_IDR0_S1P                (1u << 1)
#define XRING_MSMMU_IDR0_TTF_SHIFT          2u
#define XRING_MSMMU_IDR0_TTF_MASK           0x3u
#define XRING_MSMMU_IDR0_TTF_AARCH64        2u
#define XRING_MSMMU_IDR0_TTF_AARCH32_64     3u
#define XRING_MSMMU_IDR0_COHACC             (1u << 4)
#define XRING_MSMMU_IDR0_ASID16             (1u << 12)
#define XRING_MSMMU_IDR0_SEV                (1u << 14)
#define XRING_MSMMU_IDR0_CD2L               (1u << 19)
#define XRING_MSMMU_IDR0_ST_LVL_SHIFT       27u
#define XRING_MSMMU_IDR0_ST_LVL_MASK        0x3u

#define XRING_MSMMU_IDR1_SIDSIZE_MASK       0x3Fu
#define XRING_MSMMU_IDR1_SSIDSIZE_SHIFT     6u
#define XRING_MSMMU_IDR1_SSIDSIZE_MASK      0x1Fu
#define XRING_MSMMU_IDR1_EVTQS_SHIFT        16u
#define XRING_MSMMU_IDR1_CMDQS_SHIFT        21u
#define XRING_MSMMU_IDR1_QS_MASK            0x1Fu

#define XRING_MSMMU_IDR5_OAS_MASK           0x7u
#define XRING_MSMMU_IDR5_GRAN4K             (1u << 4)
#define XRING_MSMMU_IDR5_GRAN16K            (1u << 5)
#define XRING_MSMMU_IDR5_GRAN64K            (1u << 6)

/* STE bitfields (64 bytes = 8 dwords) */
#define XRING_MSMMU_STE_0_V                 (1ULL << 0)
#define XRING_MSMMU_STE_0_CFG_SHIFT         1u
#define XRING_MSMMU_STE_CFG_BYPASS          4ULL
#define XRING_MSMMU_STE_CFG_S1_TRANS        5ULL
#define XRING_MSMMU_STE_0_S1FMT_SHIFT       4u
#define XRING_MSMMU_STE_0_S1FMT_LINEAR      0ULL
#define XRING_MSMMU_STE_0_S1FMT_64K_L2      2ULL
#define XRING_MSMMU_STE_0_S1CTXPTR_MASK     0x000FFFFFFFFFFFC0ULL
#define XRING_MSMMU_STE_0_S1CDMAX_SHIFT     59u
#define XRING_MSMMU_STE_1_S1DSS_TERMINATE   0ULL
#define XRING_MSMMU_STE_1_S1DSS_BYPASS      1ULL
#define XRING_MSMMU_STE_1_S1DSS_SSID0       2ULL
#define XRING_MSMMU_STE_1_S1CIR_SHIFT       2u
#define XRING_MSMMU_STE_1_S1COR_SHIFT       4u
#define XRING_MSMMU_STE_1_S1CSH_SHIFT       6u
#define XRING_MSMMU_STE_1_S1C_NC            0ULL
#define XRING_MSMMU_STE_1_S1C_WBRA          1ULL
#define XRING_MSMMU_STE_1_S1STALLD          (1ULL << 27)
#define XRING_MSMMU_STE_1_STRW_SHIFT        30u
#define XRING_MSMMU_STE_1_SHCFG_SHIFT       44u
#define XRING_MSMMU_STE_1_SHCFG_INCOMING    1ULL
#define XRING_MSMMU_STE_1_PRIVCFG_SHIFT     48u
#define XRING_MSMMU_STE_1_PRIVCFG_UNPRIV    2ULL

/* CD bitfields (64 bytes = 8 dwords) */
#define XRING_MSMMU_CD_0_T0SZ_SHIFT         0u
#define XRING_MSMMU_CD_0_TG0_SHIFT          6u
#define XRING_MSMMU_CD_TG0_4K               0ULL
#define XRING_MSMMU_CD_TG0_64K              1ULL
#define XRING_MSMMU_CD_TG0_16K              2ULL
#define XRING_MSMMU_CD_0_IRGN0_SHIFT        8u
#define XRING_MSMMU_CD_0_ORGN0_SHIFT        10u
#define XRING_MSMMU_CD_0_SH0_SHIFT          12u
#define XRING_MSMMU_CD_RGN_NC               0ULL
#define XRING_MSMMU_CD_RGN_WBWA             1ULL
#define XRING_MSMMU_CD_SH_OSH               2ULL
#define XRING_MSMMU_CD_SH_ISH               3ULL
#define XRING_MSMMU_CD_0_EPD1               (1ULL << 30)
#define XRING_MSMMU_CD_0_V                  (1ULL << 31)
#define XRING_MSMMU_CD_0_IPS_SHIFT          32u
#define XRING_MSMMU_CD_IPS_40BIT            2ULL
#define XRING_MSMMU_CD_0_AA64               (1ULL << 41)
#define XRING_MSMMU_CD_0_S                  (1ULL << 44)
#define XRING_MSMMU_CD_0_R                  (1ULL << 45)
#define XRING_MSMMU_CD_0_A                  (1ULL << 46)
#define XRING_MSMMU_CD_0_ASET               (1ULL << 47)
#define XRING_MSMMU_CD_0_ASID_SHIFT         48u
#define XRING_MSMMU_CD_1_TTB0_MASK          0x000FFFFFFFFFFFF0ULL
#define XRING_MSMMU_MAIR_IDX_NC             0u
#define XRING_MSMMU_MAIR_IDX_WBWA           1u
#define XRING_MSMMU_MAIR_DEFAULT            0x000000000000FF44ULL

/* 3-level 16 KiB LPAE geometry */
#define XRING_MSMMU_PAGE_SHIFT_16K          14u
#define XRING_MSMMU_PAGE_SIZE_16K           (1ULL << XRING_MSMMU_PAGE_SHIFT_16K)
#define XRING_MSMMU_PAGE_MASK_16K           (XRING_MSMMU_PAGE_SIZE_16K - 1ULL)
#define XRING_MSMMU_PT16K_ENTRIES           2048u
#define XRING_MSMMU_PT16K_LVL_MASK          0x7FFULL
#define XRING_MSMMU_PT16K_L1_SHIFT          36u
#define XRING_MSMMU_PT16K_L2_SHIFT          25u
#define XRING_MSMMU_PT16K_L3_SHIFT          14u
#define XRING_MSMMU_PT16K_T0SZ_MIN          17u
#define XRING_MSMMU_PT16K_T0SZ_DEFAULT      24u
#define XRING_MSMMU_PT16K_T0SZ_MAX          27u

#define XRING_MSMMU_LPAE_DESC_VALID         (1ULL << 0)
#define XRING_MSMMU_LPAE_DESC_TYPE_MASK     0x3ULL
#define XRING_MSMMU_LPAE_DESC_TABLE         0x3ULL
#define XRING_MSMMU_LPAE_DESC_PAGE          0x3ULL
#define XRING_MSMMU_LPAE_PTE_ATTR_SHIFT     2u
#define XRING_MSMMU_LPAE_PTE_AP_SHIFT       6u
#define XRING_MSMMU_LPAE_PTE_AP_RW_PRIV     0ULL
#define XRING_MSMMU_LPAE_PTE_AP_RW_UNPRIV   1ULL
#define XRING_MSMMU_LPAE_PTE_AP_RO_PRIV     2ULL
#define XRING_MSMMU_LPAE_PTE_AP_RO_UNPRIV   3ULL
#define XRING_MSMMU_LPAE_PTE_SH_SHIFT       8u
#define XRING_MSMMU_LPAE_PTE_AF             (1ULL << 10)
#define XRING_MSMMU_LPAE_PTE_NG             (1ULL << 11)
#define XRING_MSMMU_LPAE_PTE_PXN            (1ULL << 53)
#define XRING_MSMMU_LPAE_PTE_UXN            (1ULL << 54)
#define XRING_MSMMU_LPAE_ADDR_MASK_16K      0x0000FFFFFFFFC000ULL

/* Mapping flags */
#define XRING_MSMMU_MAP_READ                (1u << 0)
#define XRING_MSMMU_MAP_WRITE               (1u << 1)
#define XRING_MSMMU_MAP_CACHE               (1u << 2)
#define XRING_MSMMU_MAP_NOEXEC              (1u << 3)
#define XRING_MSMMU_MAP_PRIV                (1u << 4)
#define XRING_MSMMU_MAP_AFBC_SIDEBAND       (1u << 5)

/* Queue & Command opcodes */
#define XRING_MSMMU_Q_BASE_RWA              (1ULL << 62)
#define XRING_MSMMU_Q_BASE_ADDR_MASK        0x000FFFFFFFFFFFE0ULL
#define XRING_MSMMU_Q_BASE_LOG2_MASK        0x1FULL
#define XRING_MSMMU_Q_MAX_LOG2              19u
#define XRING_MSMMU_Q_OVF_BIT               (1u << 31)
#define XRING_MSMMU_CMDQ_CONS_ERR_SHIFT     24u
#define XRING_MSMMU_CMDQ_CONS_ERR_MASK      0x7Fu

#define XRING_MSMMU_CMD_CFGI_STE            0x03u
#define XRING_MSMMU_CMD_CFGI_ALL            0x04u
#define XRING_MSMMU_CMD_CFGI_CD             0x05u
#define XRING_MSMMU_CMD_TLBI_NH_ASID        0x11u
#define XRING_MSMMU_CMD_TLBI_NH_VA          0x12u
#define XRING_MSMMU_CMD_TLBI_NSNH_ALL       0x30u
#define XRING_MSMMU_CMD_SYNC                0x46u

#define XRING_MSMMU_EVT_C_BAD_STREAMID      0x02u
#define XRING_MSMMU_EVT_C_BAD_STE           0x04u
#define XRING_MSMMU_EVT_F_STREAM_DISABLED   0x06u
#define XRING_MSMMU_EVT_C_BAD_SUBSTREAMID   0x08u
#define XRING_MSMMU_EVT_C_BAD_CD            0x0Au
#define XRING_MSMMU_EVT_F_TRANSLATION       0x10u
#define XRING_MSMMU_EVT_F_ADDR_SIZE         0x11u
#define XRING_MSMMU_EVT_F_ACCESS            0x12u
#define XRING_MSMMU_EVT_F_PERMISSION        0x13u

#define XRING_MSMMU_EVTQ_0_SSV              (1ULL << 11)
#define XRING_MSMMU_EVTQ_0_SSID_SHIFT       12u
#define XRING_MSMMU_EVTQ_0_SSID_MASK        0xFFFFFULL
#define XRING_MSMMU_EVTQ_0_SID_SHIFT        32u
#define XRING_MSMMU_EVTQ_1_STAG_MASK        0xFFFFULL
#define XRING_MSMMU_EVTQ_1_STALL            (1ULL << 31)
#define XRING_MSMMU_EVTQ_1_RNW              (1ULL << 35)
#define XRING_MSMMU_EVTQ_1_S2               (1ULL << 39)
#define XRING_MSMMU_EVTQ_3_IPA_MASK         0x000FFFFFFFFFF000ULL

#define XRING_MSMMU_CTX_MAX_MAPPINGS        32u

enum XringMsmmuStatus {
    XRING_MSMMU_OK              = 0,
    XRING_MSMMU_ERR_INVAL       = -1,
    XRING_MSMMU_ERR_CAP         = -2,
    XRING_MSMMU_ERR_ALIGN       = -3,
    XRING_MSMMU_ERR_IOVA_FENCE  = -4,
    XRING_MSMMU_ERR_OAS         = -5,
    XRING_MSMMU_ERR_NOMEM       = -6,
    XRING_MSMMU_ERR_ALREADY_MAP = -7,
    XRING_MSMMU_ERR_NOT_MAPPED  = -8,
    XRING_MSMMU_ERR_COHERENCY   = -9,
    XRING_MSMMU_ERR_TIMEOUT     = -10,
    XRING_MSMMU_ERR_FULL        = -11,
    XRING_MSMMU_ERR_EMPTY       = -12,
    XRING_MSMMU_ERR_CERROR      = -13,
    XRING_MSMMU_ERR_OVERFLOW    = -14
};

/* ============================================================================
 * 2. Core Data Structures
 * ============================================================================ */

struct XringMsmmuProfile {
    enum XringMsmmuInstance inst;
    uint64_t smmu_base;
    uint64_t smmu_size;
    uint64_t tcu_base;
    uint64_t tbu_base;
    uint64_t id_base;
    uint32_t sid;
    uint32_t ssid;
    uint32_t ssidv;
    uint32_t id_port_count;
    uint32_t id_port_base_off;
    uint8_t min_s1_cd_max;
    uint64_t iova_min;
    uint64_t iova_max;
    uint32_t eventq_spi;
    uint32_t cmdq_sync_spi;
    uint32_t gerror_spi;
};

struct XringMsmmuCaps {
    bool s1p;
    bool s2p;
    uint8_t ttf;
    bool cohacc;
    bool needs_sw_cache_maint;
    bool asid16;
    bool sev;
    bool cd2l;
    uint8_t st_level;
    uint8_t sid_bits;
    uint8_t ssid_bits;
    uint8_t cmdq_log2size;
    uint8_t evtq_log2size;
    uint8_t oas_bits;
    bool gran4k;
    bool gran16k;
    bool gran64k;
};

struct XringMsmmuSte {
    uint64_t dw[8];
};

struct XringMsmmuCd {
    uint64_t dw[8];
};

struct XringMsmmuCmd {
    uint64_t dw[2];
};

struct XringMsmmuEvtRaw {
    uint64_t dw[4];
};

#ifdef __cplusplus
static_assert(sizeof(struct XringMsmmuSte) == 64u, "SMMUv3 STE must be 64 bytes");
static_assert(sizeof(struct XringMsmmuCd) == 64u, "SMMUv3 CD must be 64 bytes");
static_assert(sizeof(struct XringMsmmuCmd) == 16u, "SMMUv3 CMDQ entry must be 16 bytes");
static_assert(sizeof(struct XringMsmmuEvtRaw) == 32u, "SMMUv3 EVTQ entry must be 32 bytes");
#else
_Static_assert(sizeof(struct XringMsmmuSte) == 64u, "SMMUv3 STE must be 64 bytes");
_Static_assert(sizeof(struct XringMsmmuCd) == 64u, "SMMUv3 CD must be 64 bytes");
_Static_assert(sizeof(struct XringMsmmuCmd) == 16u, "SMMUv3 CMDQ entry must be 16 bytes");
_Static_assert(sizeof(struct XringMsmmuEvtRaw) == 32u, "SMMUv3 EVTQ entry must be 32 bytes");
#endif

struct XringMsmmuSteConfig {
    enum XringMsmmuInstance inst;
    uint32_t sid;
    uint8_t s1_cd_max;
    uint8_t s1_fmt;
    uint8_t s1_dss;
    uint64_t s1_ctx_ptr_pa;
    uint8_t oas_bits;
    bool cohacc;
    bool stall_enable;
};

struct XringMsmmuCdConfig {
    uint32_t ssid;
    uint16_t asid;
    uint8_t tg0;
    uint8_t t0sz;
    uint8_t ips;
    uint8_t oas_bits;
    uint64_t ttb0_pa;
    uint64_t mair;
    bool cohacc;
    bool stall_enable;
};

struct XringMsmmuPtOps {
    int (*alloc_table)(void *ctx, uint64_t **out_va, uint64_t *out_pa);
    void (*free_table)(void *ctx, uint64_t *va, uint64_t pa);
    uint64_t *(*pa_to_va)(void *ctx, uint64_t pa);
    void (*cache_clean)(void *ctx, const void *va, size_t len);
};

struct XringMsmmuPt16k {
    struct XringMsmmuPtOps ops;
    void *ctx;
    uint64_t *l1_va;
    uint64_t l1_pa;
    uint8_t t0sz;
    uint8_t oas_bits;
    bool cohacc;
    uint64_t mapped_pages;
};

struct XringMsmmuHwOps {
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void (*wr64)(void *ctx, uint32_t off, uint64_t val);
};

struct XringMsmmuHwEnableCfg {
    uint64_t strtab_base_pa;
    uint32_t strtab_log2size;
    bool strtab_2lvl;
    uint32_t strtab_split;
    uint64_t cmdq_base_pa;
    uint32_t cmdq_log2size;
    struct XringMsmmuCmd *cmdq_entries; /* Optional VA for pre-SMMUEN CFGI_ALL + TLBI_NSNH_ALL + SYNC */
    void (*cache_clean)(void *ctx, const void *va, size_t len);
    void *cache_ctx;
    void (*udelay)(void *ctx, uint32_t us);
    void *udelay_ctx;
    uint64_t evtq_base_pa;
    uint32_t evtq_log2size;
    bool cohacc;
    uint32_t poll_limit;
    uint32_t cr1_override; /* Optional explicit CR1 (0 = auto NC/OSH for COHACC=0, WB/ISH for COHACC=1) */
};

struct XringMsmmuQueueOps {
    uint32_t (*rd32)(void *ctx, uint32_t off);
    void (*wr32)(void *ctx, uint32_t off, uint32_t val);
    void (*cache_clean)(void *ctx, const void *va, size_t len);
    void (*cache_inval)(void *ctx, void *va, size_t len);
};

struct XringMsmmuCmdq {
    struct XringMsmmuQueueOps ops;
    void *ctx;
    void *cache_ctx;
    struct XringMsmmuCmd *entries;
    uint64_t base_pa;
    uint32_t log2_entries;
    uint32_t prod;
    uint32_t cons;
    bool cohacc;
};

struct XringMsmmuEvtDecoded {
    uint8_t event_id;
    bool ssidv;
    uint32_t sid;
    uint32_t ssid;
    uint16_t stag;
    bool stall;
    bool rnw;
    bool s2;
    uint64_t iova;
    uint64_t ipa;
    bool is_known_fault;
};

struct XringMsmmuEvtQueue {
    struct XringMsmmuQueueOps ops;
    void *ctx;
    void *cache_ctx;
    struct XringMsmmuEvtRaw *entries;
    uint64_t base_pa;
    uint32_t log2_entries;
    uint32_t prod;
    uint32_t cons;
    bool cohacc;
    bool overflow_seen;
};

struct XringMsmmuIovaSlot {
    bool active;
    uint64_t iova;
    uint32_t page_count;
};

struct XringMsmmuCtxInitParams {
    enum XringMsmmuInstance inst;
    uint16_t asid;
    bool cohacc;
    struct XringMsmmuSte *ste_slot;
    struct XringMsmmuCd *cd_table;
    uint64_t cd_table_pa;
    struct XringMsmmuCmd *cmdq_entries;
    uint64_t cmdq_base_pa;
    uint32_t cmdq_log2_entries;
    struct XringMsmmuEvtRaw *evtq_entries;
    uint64_t evtq_base_pa;
    uint32_t evtq_log2_entries;
    struct XringMsmmuPtOps pt_ops;
    void *pt_ctx;
    struct XringMsmmuQueueOps q_ops;
    void *q_ctx;
    void (*cache_clean)(void *ctx, const void *va, size_t len);
    void (*cache_inval)(void *ctx, void *va, size_t len);
    void *cache_ctx;
};

struct XringMsmmuContext {
    bool initialized;
    struct XringMsmmuProfile profile;
    bool cohacc;
    uint8_t oas_bits;
    uint16_t asid;
    struct XringMsmmuSte *ste_slot;
    struct XringMsmmuCd *cd_table;
    uint64_t cd_table_pa;
    struct XringMsmmuPt16k pt;
    struct XringMsmmuCmdq cmdq;
    struct XringMsmmuEvtQueue evtq;
    void (*cache_clean)(void *ctx, const void *va, size_t len);
    void (*cache_inval)(void *ctx, void *va, size_t len);
    void *cache_ctx;
    uint64_t iova_cursor;
    struct XringMsmmuIovaSlot slots[XRING_MSMMU_CTX_MAX_MAPPINGS];
    uint32_t cache_clean_ops;
    uint32_t cache_inval_ops;
    uint32_t smmu_cmds_issued;
};

/* ============================================================================
 * 3. Freestanding Byte Helpers (Zero Libc)
 * ============================================================================ */

static inline void xring_msmmu_memzero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    size_t i;
    for (i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static inline uint8_t xring_msmmu_oas_bits(uint8_t code)
{
    switch (code) {
    case 0u: return 32u;
    case 1u: return 36u;
    case 2u: return 40u;
    case 3u: return 42u;
    case 4u: return 44u;
    case 5u: return 48u;
    case 6u: return 52u;
    default: return 0u;
    }
}

static inline uint64_t xring_msmmu_oas_limit(uint8_t bits)
{
    if (bits == 0u || bits >= 64u) {
        return 0ULL;
    }
    return 1ULL << bits;
}

/* ============================================================================
 * 4. Hardware Profiles & Capability Decoder
 * ============================================================================ */

static inline struct XringMsmmuProfile xring_msmmu_get_profile(enum XringMsmmuInstance inst)
{
    struct XringMsmmuProfile p;
    xring_msmmu_memzero(&p, sizeof(p));
    p.inst = inst;
    p.iova_min = XRING_MSMMU_IOVA_MIN;
    p.iova_max = XRING_MSMMU_IOVA_MAX;
    if (inst == XRING_MSMMU_MEDIA1_VDEC) {
        p.smmu_base = XRING_MSMMU_MEDIA1_BASE;
        p.smmu_size = XRING_MSMMU_MEDIA1_SIZE;
        p.tcu_base = XRING_MSMMU_MEDIA1_TCU_BASE;
        p.tbu_base = XRING_MSMMU_MEDIA1_TBU0_BASE;
        p.id_base = XRING_MSMMU_MEDIA1_ID_BASE;
        p.sid = 2u;
        p.ssid = 3u;
        p.ssidv = 1u;
        p.id_port_count = 2u;
        p.id_port_base_off = 0x00u;
        p.min_s1_cd_max = 2u; /* 4 CDs covers SSID=3 */
        p.eventq_spi = 219u;
        p.cmdq_sync_spi = 220u;
        p.gerror_spi = 221u;
    } else {
        p.smmu_base = XRING_MSMMU_MEDIA2_BASE;
        p.smmu_size = XRING_MSMMU_MEDIA2_SIZE;
        p.tcu_base = XRING_MSMMU_MEDIA2_TCU_BASE;
        p.tbu_base = XRING_MSMMU_MEDIA2_TBU4_BASE;
        p.id_base = XRING_MSMMU_MEDIA2_ID_BASE;
        p.sid = 4u;
        p.ssid = 8u;
        p.ssidv = 1u;
        p.id_port_count = 3u;
        p.id_port_base_off = 0x80u;
        p.min_s1_cd_max = 4u; /* 16 CDs covers SSID=8 */
        p.eventq_spi = 296u;
        p.cmdq_sync_spi = 297u;
        p.gerror_spi = 298u;
    }
    return p;
}

static inline int xring_msmmu_decode_caps(uint32_t idr0, uint32_t idr1,
                                          uint32_t idr3, uint32_t idr5,
                                          struct XringMsmmuCaps *out)
{
    (void)idr3;
    if (!out) {
        return XRING_MSMMU_ERR_INVAL;
    }
    xring_msmmu_memzero(out, sizeof(*out));
    out->s2p = (idr0 & XRING_MSMMU_IDR0_S2P) != 0u;
    out->s1p = (idr0 & XRING_MSMMU_IDR0_S1P) != 0u;
    out->ttf = (uint8_t)((idr0 >> XRING_MSMMU_IDR0_TTF_SHIFT) & XRING_MSMMU_IDR0_TTF_MASK);
    out->cohacc = (idr0 & XRING_MSMMU_IDR0_COHACC) != 0u;
    out->needs_sw_cache_maint = !out->cohacc;
    out->asid16 = (idr0 & XRING_MSMMU_IDR0_ASID16) != 0u;
    out->sev = (idr0 & XRING_MSMMU_IDR0_SEV) != 0u;
    out->cd2l = (idr0 & XRING_MSMMU_IDR0_CD2L) != 0u;
    out->st_level = (uint8_t)((idr0 >> XRING_MSMMU_IDR0_ST_LVL_SHIFT) & XRING_MSMMU_IDR0_ST_LVL_MASK);

    out->sid_bits = (uint8_t)(idr1 & XRING_MSMMU_IDR1_SIDSIZE_MASK);
    out->ssid_bits = (uint8_t)((idr1 >> XRING_MSMMU_IDR1_SSIDSIZE_SHIFT) & XRING_MSMMU_IDR1_SSIDSIZE_MASK);
    out->evtq_log2size = (uint8_t)((idr1 >> XRING_MSMMU_IDR1_EVTQS_SHIFT) & XRING_MSMMU_IDR1_QS_MASK);
    out->cmdq_log2size = (uint8_t)((idr1 >> XRING_MSMMU_IDR1_CMDQS_SHIFT) & XRING_MSMMU_IDR1_QS_MASK);

    out->oas_bits = xring_msmmu_oas_bits((uint8_t)(idr5 & XRING_MSMMU_IDR5_OAS_MASK));
    out->gran4k = (idr5 & XRING_MSMMU_IDR5_GRAN4K) != 0u;
    out->gran16k = (idr5 & XRING_MSMMU_IDR5_GRAN16K) != 0u;
    out->gran64k = (idr5 & XRING_MSMMU_IDR5_GRAN64K) != 0u;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_validate_caps(const struct XringMsmmuCaps *caps,
                                            enum XringMsmmuInstance inst)
{
    struct XringMsmmuProfile p = xring_msmmu_get_profile(inst);
    if (!caps) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (!caps->s1p || !caps->gran16k || caps->oas_bits < 40u) {
        return XRING_MSMMU_ERR_CAP;
    }
    if (caps->ttf != XRING_MSMMU_IDR0_TTF_AARCH64 &&
        caps->ttf != XRING_MSMMU_IDR0_TTF_AARCH32_64) {
        return XRING_MSMMU_ERR_CAP;
    }
    if (caps->sid_bits >= 32u || caps->ssid_bits >= 32u) {
        return XRING_MSMMU_ERR_CAP;
    }
    if ((1u << caps->sid_bits) <= p.sid || (1u << caps->ssid_bits) <= p.ssid) {
        return XRING_MSMMU_ERR_CAP;
    }
    return XRING_MSMMU_OK;
}

/* ============================================================================
 * 5. TCU/TBU Q-Channel Handshake & NS SID/SSID Wrapper Programming
 * ============================================================================ */

static inline int xring_msmmu_qch_power_ctrl_ex(uint32_t (*rd32)(void *ctx, uint32_t off),
                                                void (*wr32)(void *ctx, uint32_t off, uint32_t val),
                                                void *ctx,
                                                bool is_tbu,
                                                bool power_on,
                                                uint32_t poll_limit,
                                                void (*udelay_fn)(void *ctx, uint32_t us),
                                                void *udelay_ctx,
                                                uint32_t *out_cg_state,
                                                uint32_t *out_pd_state)
{
    uint32_t cg_ctrl  = is_tbu ? XRING_MSMMU_TBU_QCH_CG_CTRL  : XRING_MSMMU_TCU_QCH_CG_CTRL;
    uint32_t cg_state = is_tbu ? XRING_MSMMU_TBU_QCH_CG_STATE : XRING_MSMMU_TCU_QCH_CG_STATE;
    uint32_t pd_ctrl  = is_tbu ? XRING_MSMMU_TBU_QCH_PD_CTRL  : XRING_MSMMU_TCU_QCH_PD_CTRL;
    uint32_t pd_state = is_tbu ? XRING_MSMMU_TBU_QCH_PD_STATE : XRING_MSMMU_TCU_QCH_PD_STATE;
    uint32_t i;
    uint32_t last_cg = 0u, last_pd = 0u;

    if (out_cg_state) *out_cg_state = 0u;
    if (out_pd_state) *out_pd_state = 0u;
    if (!rd32 || !wr32 || poll_limit == 0u) {
        return XRING_MSMMU_ERR_INVAL;
    }

    if (!is_tbu && power_on) {
        last_pd = rd32(ctx, pd_state);
        if ((last_pd & XRING_MSMMU_QACCEPTN_PD) != 0u) {
            if (out_cg_state) *out_cg_state = rd32(ctx, cg_state);
            if (out_pd_state) *out_pd_state = last_pd;
            return XRING_MSMMU_OK;
        }
    }

    wr32(ctx, cg_ctrl, XRING_MSMMU_QREQN_CG_SET);
    for (i = 0u; i < poll_limit; ++i) {
        last_cg = rd32(ctx, cg_state);
        if ((last_cg & XRING_MSMMU_QACCEPTN_CG_ST) != 0u) {
            break;
        }
        if (udelay_fn) {
            udelay_fn(udelay_ctx, 10u);
        }
    }
    if (i == poll_limit) {
        if (out_cg_state) *out_cg_state = last_cg;
        if (out_pd_state) *out_pd_state = rd32(ctx, pd_state);
        return XRING_MSMMU_ERR_TIMEOUT;
    }

    if (power_on) {
        wr32(ctx, pd_ctrl, XRING_MSMMU_QREQN_PD);
        for (i = 0u; i < poll_limit; ++i) {
            last_pd = rd32(ctx, pd_state);
            if ((last_pd & XRING_MSMMU_QACCEPTN_PD) != 0u) {
                break;
            }
            if (udelay_fn) {
                udelay_fn(udelay_ctx, 10u);
            }
        }
        if (i == poll_limit) {
            if (out_cg_state) *out_cg_state = last_cg;
            if (out_pd_state) *out_pd_state = last_pd;
            return XRING_MSMMU_ERR_TIMEOUT;
        }
        wr32(ctx, cg_ctrl, XRING_MSMMU_QREQN_CG_SET | XRING_MSMMU_QCH_CG_CTRL_EN);
        if (out_cg_state) *out_cg_state = rd32(ctx, cg_state);
        if (out_pd_state) *out_pd_state = last_pd;
        return XRING_MSMMU_OK;
    }

    wr32(ctx, pd_ctrl, 0u);
    for (i = 0u; i < poll_limit; ++i) {
        last_pd = rd32(ctx, pd_state);
        if ((last_pd & XRING_MSMMU_QACCEPTN_PD) == 0u) {
            break;
        }
        if (udelay_fn) {
            udelay_fn(udelay_ctx, 10u);
        }
    }
    if (i == poll_limit) {
        if (out_cg_state) *out_cg_state = last_cg;
        if (out_pd_state) *out_pd_state = last_pd;
        return XRING_MSMMU_ERR_TIMEOUT;
    }

    wr32(ctx, cg_ctrl, 0u);
    for (i = 0u; i < poll_limit; ++i) {
        last_cg = rd32(ctx, cg_state);
        if ((last_cg & XRING_MSMMU_QACCEPTN_CG_ST) == 0u) {
            break;
        }
        if (udelay_fn) {
            udelay_fn(udelay_ctx, 10u);
        }
    }
    if (out_cg_state) *out_cg_state = last_cg;
    if (out_pd_state) *out_pd_state = last_pd;
    if (i == poll_limit) {
        return XRING_MSMMU_ERR_TIMEOUT;
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_qch_power_ctrl(uint32_t (*rd32)(void *ctx, uint32_t off),
                                             void (*wr32)(void *ctx, uint32_t off, uint32_t val),
                                             void *ctx,
                                             bool is_tbu,
                                             bool power_on,
                                             uint32_t poll_limit)
{
    return xring_msmmu_qch_power_ctrl_ex(rd32, wr32, ctx, is_tbu, power_on, poll_limit,
                                         NULL, NULL, NULL, NULL);
}

static inline void xring_msmmu_program_sid_ports(void (*id_wr32)(void *ctx, uint32_t off, uint32_t val),
                                                 void *ctx,
                                                 enum XringMsmmuInstance inst,
                                                 uint32_t sid,
                                                 uint32_t ssid,
                                                 uint32_t ssidv)
{
    struct XringMsmmuProfile p = xring_msmmu_get_profile(inst);
    uint32_t i;
    if (!id_wr32) {
        return;
    }
    for (i = 0u; i < p.id_port_count; ++i) {
        uint32_t base = p.id_port_base_off + i * 0x0Cu;
        id_wr32(ctx, base + 0x00u, sid);
        id_wr32(ctx, base + 0x04u, ssid);
        id_wr32(ctx, base + 0x08u, ssidv);
    }
}

/* ============================================================================
 * 6. STE & CD Builders (COHACC=0 Enforced)
 * ============================================================================ */

static inline int xring_msmmu_build_ste_s1(struct XringMsmmuSte *ste,
                                           const struct XringMsmmuSteConfig *cfg,
                                           void (*cache_clean)(void *ctx, const void *va, size_t len),
                                           void *ctx)
{
    struct XringMsmmuProfile p;
    uint64_t limit, attr, sh, dw0, dw1;

    if (!ste || !cfg) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (!cfg->cohacc && !cache_clean) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    if (cfg->s1_ctx_ptr_pa == 0ULL || (cfg->s1_ctx_ptr_pa & 0x3FULL) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    limit = xring_msmmu_oas_limit(cfg->oas_bits ? cfg->oas_bits : 40u);
    if (limit == 0ULL || cfg->s1_ctx_ptr_pa >= limit) {
        return XRING_MSMMU_ERR_OAS;
    }
    if (cfg->s1_cd_max > 20u || cfg->s1_dss > XRING_MSMMU_STE_1_S1DSS_SSID0) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (cfg->s1_fmt != XRING_MSMMU_STE_0_S1FMT_LINEAR &&
        cfg->s1_fmt != XRING_MSMMU_STE_0_S1FMT_64K_L2) {
        return XRING_MSMMU_ERR_INVAL;
    }
    p = xring_msmmu_get_profile(cfg->inst);
    if (cfg->sid == p.sid && cfg->s1_cd_max < p.min_s1_cd_max) {
        return XRING_MSMMU_ERR_CAP;
    }

    xring_msmmu_memzero(ste, sizeof(*ste));
    attr = cfg->cohacc ? XRING_MSMMU_STE_1_S1C_WBRA : XRING_MSMMU_STE_1_S1C_NC;
    sh = cfg->cohacc ? XRING_MSMMU_CD_SH_ISH : XRING_MSMMU_CD_SH_OSH;

    dw1 = (uint64_t)cfg->s1_dss |
          (attr << XRING_MSMMU_STE_1_S1CIR_SHIFT) |
          (attr << XRING_MSMMU_STE_1_S1COR_SHIFT) |
          (sh << XRING_MSMMU_STE_1_S1CSH_SHIFT) |
          (XRING_MSMMU_STE_1_PRIVCFG_UNPRIV << XRING_MSMMU_STE_1_PRIVCFG_SHIFT);
    if (!cfg->stall_enable) {
        dw1 |= XRING_MSMMU_STE_1_S1STALLD;
    }
    dw0 = XRING_MSMMU_STE_0_V |
          (XRING_MSMMU_STE_CFG_S1_TRANS << XRING_MSMMU_STE_0_CFG_SHIFT) |
          ((uint64_t)cfg->s1_fmt << XRING_MSMMU_STE_0_S1FMT_SHIFT) |
          (cfg->s1_ctx_ptr_pa & XRING_MSMMU_STE_0_S1CTXPTR_MASK) |
          ((uint64_t)cfg->s1_cd_max << XRING_MSMMU_STE_0_S1CDMAX_SHIFT);

    /* Publish dw[1] before dw[0] (V=1) */
    ste->dw[1] = dw1;
    ste->dw[0] = dw0;
    if (!cfg->cohacc) {
        cache_clean(ctx, ste, sizeof(*ste));
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_build_ste_bypass(struct XringMsmmuSte *ste,
                                               bool cohacc,
                                               void (*cache_clean)(void *ctx, const void *va, size_t len),
                                               void *ctx)
{
    if (!ste) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (!cohacc && !cache_clean) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    xring_msmmu_memzero(ste, sizeof(*ste));
    ste->dw[1] = (XRING_MSMMU_STE_1_SHCFG_INCOMING << XRING_MSMMU_STE_1_SHCFG_SHIFT);
    ste->dw[0] = XRING_MSMMU_STE_0_V | (XRING_MSMMU_STE_CFG_BYPASS << XRING_MSMMU_STE_0_CFG_SHIFT);
    if (!cohacc) {
        cache_clean(ctx, ste, sizeof(*ste));
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_build_cd_s1(struct XringMsmmuCd *cd,
                                          const struct XringMsmmuCdConfig *cfg,
                                          void (*cache_clean)(void *ctx, const void *va, size_t len),
                                          void *ctx)
{
    uint64_t limit, rgn, sh, dw0;

    if (!cd || !cfg) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (!cfg->cohacc && !cache_clean) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    if (cfg->tg0 != XRING_MSMMU_CD_TG0_16K) {
        return XRING_MSMMU_ERR_CAP;
    }
    if (cfg->t0sz < XRING_MSMMU_PT16K_T0SZ_MIN || cfg->t0sz > XRING_MSMMU_PT16K_T0SZ_MAX) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (cfg->ips != XRING_MSMMU_CD_IPS_40BIT) {
        return XRING_MSMMU_ERR_OAS;
    }
    if (cfg->ttb0_pa == 0ULL || (cfg->ttb0_pa & XRING_MSMMU_PAGE_MASK_16K) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    limit = xring_msmmu_oas_limit(cfg->oas_bits ? cfg->oas_bits : 40u);
    if (limit == 0ULL || cfg->ttb0_pa >= limit) {
        return XRING_MSMMU_ERR_OAS;
    }

    xring_msmmu_memzero(cd, sizeof(*cd));
    rgn = cfg->cohacc ? XRING_MSMMU_CD_RGN_WBWA : XRING_MSMMU_CD_RGN_NC;
    sh = cfg->cohacc ? XRING_MSMMU_CD_SH_ISH : XRING_MSMMU_CD_SH_OSH;

    cd->dw[1] = cfg->ttb0_pa & XRING_MSMMU_CD_1_TTB0_MASK;
    cd->dw[2] = 0ULL;
    cd->dw[3] = cfg->mair ? cfg->mair : XRING_MSMMU_MAIR_DEFAULT;

    dw0 = ((uint64_t)cfg->t0sz << XRING_MSMMU_CD_0_T0SZ_SHIFT) |
          ((uint64_t)cfg->tg0 << XRING_MSMMU_CD_0_TG0_SHIFT) |
          (rgn << XRING_MSMMU_CD_0_IRGN0_SHIFT) |
          (rgn << XRING_MSMMU_CD_0_ORGN0_SHIFT) |
          (sh << XRING_MSMMU_CD_0_SH0_SHIFT) |
          XRING_MSMMU_CD_0_EPD1 |
          XRING_MSMMU_CD_0_V |
          ((uint64_t)cfg->ips << XRING_MSMMU_CD_0_IPS_SHIFT) |
          XRING_MSMMU_CD_0_AA64 |
          XRING_MSMMU_CD_0_R |
          XRING_MSMMU_CD_0_A |
          XRING_MSMMU_CD_0_ASET |
          ((uint64_t)cfg->asid << XRING_MSMMU_CD_0_ASID_SHIFT);
    if (cfg->stall_enable) {
        dw0 |= XRING_MSMMU_CD_0_S;
    }

    cd->dw[0] = dw0;
    if (!cfg->cohacc) {
        cache_clean(ctx, cd, sizeof(*cd));
    }
    return XRING_MSMMU_OK;
}

static inline bool xring_msmmu_cd_is_noncoherent(const struct XringMsmmuCd *cd)
{
    uint64_t irgn0, orgn0, sh0;
    if (!cd) {
        return false;
    }
    irgn0 = (cd->dw[0] >> XRING_MSMMU_CD_0_IRGN0_SHIFT) & 0x3ULL;
    orgn0 = (cd->dw[0] >> XRING_MSMMU_CD_0_ORGN0_SHIFT) & 0x3ULL;
    sh0   = (cd->dw[0] >> XRING_MSMMU_CD_0_SH0_SHIFT) & 0x3ULL;
    return (irgn0 == XRING_MSMMU_CD_RGN_NC) &&
           (orgn0 == XRING_MSMMU_CD_RGN_NC) &&
           (sh0 == XRING_MSMMU_CD_SH_OSH);
}

/* ============================================================================
 * 7. 3-Level 16 KiB Stage-1 LPAE Page Table Engine
 * ============================================================================ */

static inline int xring_msmmu_check_iova_page(uint64_t iova)
{
    if ((iova & XRING_MSMMU_PAGE_MASK_16K) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    if (iova < XRING_MSMMU_IOVA_MIN || iova >= XRING_MSMMU_IOVA_MAX) {
        return XRING_MSMMU_ERR_IOVA_FENCE;
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_pt16k_init(struct XringMsmmuPt16k *pt,
                                         const struct XringMsmmuPtOps *ops,
                                         void *ctx,
                                         uint8_t t0sz,
                                         uint8_t oas_bits,
                                         bool cohacc)
{
    uint64_t *l1_va = NULL;
    uint64_t l1_pa = 0ULL;

    if (!pt || !ops || !ops->alloc_table || !ops->pa_to_va) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (t0sz < XRING_MSMMU_PT16K_T0SZ_MIN || t0sz > XRING_MSMMU_PT16K_T0SZ_MAX) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (oas_bits < 40u || oas_bits > 48u) {
        return XRING_MSMMU_ERR_OAS;
    }
    if (!cohacc && !ops->cache_clean) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    if (ops->alloc_table(ctx, &l1_va, &l1_pa) != 0 ||
        !l1_va || l1_pa == 0ULL || (l1_pa & XRING_MSMMU_PAGE_MASK_16K) != 0ULL) {
        return XRING_MSMMU_ERR_NOMEM;
    }
    if (l1_pa >= xring_msmmu_oas_limit(oas_bits)) {
        if (ops->free_table) {
            ops->free_table(ctx, l1_va, l1_pa);
        }
        return XRING_MSMMU_ERR_OAS;
    }

    xring_msmmu_memzero(l1_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
    if (!cohacc) {
        ops->cache_clean(ctx, l1_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
    }

    pt->ops = *ops;
    pt->ctx = ctx;
    pt->l1_va = l1_va;
    pt->l1_pa = l1_pa;
    pt->t0sz = t0sz;
    pt->oas_bits = oas_bits;
    pt->cohacc = cohacc;
    pt->mapped_pages = 0ULL;
    return XRING_MSMMU_OK;
}

static inline uint64_t xring_msmmu_make_leaf_pte(uint64_t pa, uint32_t flags, bool cohacc)
{
    uint64_t eff_pa = pa;
    uint64_t pte = XRING_MSMMU_LPAE_DESC_PAGE | XRING_MSMMU_LPAE_PTE_AF | XRING_MSMMU_LPAE_PTE_NG;
    uint64_t ap;

    if ((flags & XRING_MSMMU_MAP_AFBC_SIDEBAND) != 0u) {
        eff_pa |= XRING_MSMMU_AFBC_PA_BIT38;
    }
    if ((flags & XRING_MSMMU_MAP_CACHE) != 0u && cohacc) {
        pte |= ((uint64_t)XRING_MSMMU_MAIR_IDX_WBWA << XRING_MSMMU_LPAE_PTE_ATTR_SHIFT) |
               (XRING_MSMMU_CD_SH_ISH << XRING_MSMMU_LPAE_PTE_SH_SHIFT);
    } else {
        pte |= ((uint64_t)XRING_MSMMU_MAIR_IDX_NC << XRING_MSMMU_LPAE_PTE_ATTR_SHIFT) |
               (XRING_MSMMU_CD_SH_OSH << XRING_MSMMU_LPAE_PTE_SH_SHIFT);
    }

    if ((flags & XRING_MSMMU_MAP_PRIV) != 0u) {
        ap = ((flags & XRING_MSMMU_MAP_WRITE) != 0u) ? XRING_MSMMU_LPAE_PTE_AP_RW_PRIV : XRING_MSMMU_LPAE_PTE_AP_RO_PRIV;
    } else {
        ap = ((flags & XRING_MSMMU_MAP_WRITE) != 0u) ? XRING_MSMMU_LPAE_PTE_AP_RW_UNPRIV : XRING_MSMMU_LPAE_PTE_AP_RO_UNPRIV;
    }
    pte |= (ap << XRING_MSMMU_LPAE_PTE_AP_SHIFT);
    if ((flags & XRING_MSMMU_MAP_NOEXEC) != 0u) {
        pte |= XRING_MSMMU_LPAE_PTE_PXN | XRING_MSMMU_LPAE_PTE_UXN;
    }
    return pte | (eff_pa & XRING_MSMMU_LPAE_ADDR_MASK_16K);
}

static inline int xring_msmmu_pt16k_map_page(struct XringMsmmuPt16k *pt,
                                             uint64_t iova,
                                             uint64_t pa,
                                             uint32_t flags)
{
    uint64_t limit, l1_idx, l2_idx, l3_idx;
    uint64_t *l2_va;
    uint64_t *l3_va;
    int rc;

    if (!pt || !pt->l1_va) {
        return XRING_MSMMU_ERR_INVAL;
    }
    rc = xring_msmmu_check_iova_page(iova);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }
    if ((pa & XRING_MSMMU_PAGE_MASK_16K) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    limit = xring_msmmu_oas_limit(pt->oas_bits);
    if (pa >= limit || (pa + XRING_MSMMU_PAGE_SIZE_16K) > limit) {
        return XRING_MSMMU_ERR_OAS;
    }

    l1_idx = (iova >> XRING_MSMMU_PT16K_L1_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l2_idx = (iova >> XRING_MSMMU_PT16K_L2_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l3_idx = (iova >> XRING_MSMMU_PT16K_L3_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;

    if ((pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_DESC_VALID) == 0ULL) {
        uint64_t *new_va = NULL;
        uint64_t new_pa = 0ULL;
        if (pt->ops.alloc_table(pt->ctx, &new_va, &new_pa) != 0 ||
            !new_va || (new_pa & XRING_MSMMU_PAGE_MASK_16K) != 0ULL || new_pa >= limit) {
            return XRING_MSMMU_ERR_NOMEM;
        }
        xring_msmmu_memzero(new_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
        if (!pt->cohacc) {
            pt->ops.cache_clean(pt->ctx, new_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
        }
        pt->l1_va[l1_idx] = (new_pa & XRING_MSMMU_LPAE_ADDR_MASK_16K) | XRING_MSMMU_LPAE_DESC_TABLE;
        if (!pt->cohacc) {
            pt->ops.cache_clean(pt->ctx, &pt->l1_va[l1_idx], sizeof(uint64_t));
        }
        l2_va = new_va;
    } else {
        l2_va = pt->ops.pa_to_va(pt->ctx, pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
        if (!l2_va) {
            return XRING_MSMMU_ERR_INVAL;
        }
    }

    if ((l2_va[l2_idx] & XRING_MSMMU_LPAE_DESC_VALID) == 0ULL) {
        uint64_t *new_va = NULL;
        uint64_t new_pa = 0ULL;
        if (pt->ops.alloc_table(pt->ctx, &new_va, &new_pa) != 0 ||
            !new_va || (new_pa & XRING_MSMMU_PAGE_MASK_16K) != 0ULL || new_pa >= limit) {
            return XRING_MSMMU_ERR_NOMEM;
        }
        xring_msmmu_memzero(new_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
        if (!pt->cohacc) {
            pt->ops.cache_clean(pt->ctx, new_va, (size_t)XRING_MSMMU_PAGE_SIZE_16K);
        }
        l2_va[l2_idx] = (new_pa & XRING_MSMMU_LPAE_ADDR_MASK_16K) | XRING_MSMMU_LPAE_DESC_TABLE;
        if (!pt->cohacc) {
            pt->ops.cache_clean(pt->ctx, &l2_va[l2_idx], sizeof(uint64_t));
        }
        l3_va = new_va;
    } else {
        l3_va = pt->ops.pa_to_va(pt->ctx, l2_va[l2_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
        if (!l3_va) {
            return XRING_MSMMU_ERR_INVAL;
        }
    }

    if ((l3_va[l3_idx] & XRING_MSMMU_LPAE_DESC_VALID) != 0ULL) {
        return XRING_MSMMU_ERR_ALREADY_MAP;
    }
    l3_va[l3_idx] = xring_msmmu_make_leaf_pte(pa, flags, pt->cohacc);
    if (!pt->cohacc) {
        pt->ops.cache_clean(pt->ctx, &l3_va[l3_idx], sizeof(uint64_t));
    }
    pt->mapped_pages++;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_pt16k_unmap_page(struct XringMsmmuPt16k *pt, uint64_t iova)
{
    uint64_t l1_idx, l2_idx, l3_idx;
    uint64_t *l2_va;
    uint64_t *l3_va;
    int rc;

    if (!pt || !pt->l1_va) {
        return XRING_MSMMU_ERR_INVAL;
    }
    rc = xring_msmmu_check_iova_page(iova);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }

    l1_idx = (iova >> XRING_MSMMU_PT16K_L1_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l2_idx = (iova >> XRING_MSMMU_PT16K_L2_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l3_idx = (iova >> XRING_MSMMU_PT16K_L3_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;

    if ((pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_DESC_VALID) == 0ULL) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }
    l2_va = pt->ops.pa_to_va(pt->ctx, pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
    if (!l2_va || (l2_va[l2_idx] & XRING_MSMMU_LPAE_DESC_VALID) == 0ULL) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }
    l3_va = pt->ops.pa_to_va(pt->ctx, l2_va[l2_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
    if (!l3_va || (l3_va[l3_idx] & XRING_MSMMU_LPAE_DESC_VALID) == 0ULL) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }

    l3_va[l3_idx] = 0ULL;
    if (!pt->cohacc) {
        pt->ops.cache_clean(pt->ctx, &l3_va[l3_idx], sizeof(uint64_t));
    }
    if (pt->mapped_pages > 0ULL) {
        pt->mapped_pages--;
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_pt16k_map_sg(struct XringMsmmuPt16k *pt,
                                           uint64_t base_iova,
                                           const uint64_t *pa_pages,
                                           size_t page_count,
                                           uint32_t flags)
{
    size_t i;
    uint64_t total_bytes;
    int rc;

    if (!pt || !pa_pages || page_count == 0u) {
        return XRING_MSMMU_ERR_INVAL;
    }
    rc = xring_msmmu_check_iova_page(base_iova);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }
    if (page_count > ((XRING_MSMMU_IOVA_MAX - XRING_MSMMU_IOVA_MIN) / XRING_MSMMU_PAGE_SIZE_16K)) {
        return XRING_MSMMU_ERR_IOVA_FENCE;
    }
    total_bytes = (uint64_t)page_count * XRING_MSMMU_PAGE_SIZE_16K;
    if (total_bytes > (XRING_MSMMU_IOVA_MAX - base_iova)) {
        return XRING_MSMMU_ERR_IOVA_FENCE;
    }

    for (i = 0u; i < page_count; ++i) {
        rc = xring_msmmu_pt16k_map_page(pt, base_iova + (uint64_t)i * XRING_MSMMU_PAGE_SIZE_16K,
                                        pa_pages[i], flags);
        if (rc != XRING_MSMMU_OK) {
            while (i > 0u) {
                --i;
                (void)xring_msmmu_pt16k_unmap_page(pt, base_iova + (uint64_t)i * XRING_MSMMU_PAGE_SIZE_16K);
            }
            return rc;
        }
    }
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_pt16k_walk(const struct XringMsmmuPt16k *pt,
                                         uint64_t iova,
                                         uint64_t *out_pa,
                                         uint64_t *out_pte)
{
    uint64_t l1_idx, l2_idx, l3_idx, pte;
    uint64_t *l2_va;
    uint64_t *l3_va;

    if (!pt || !pt->l1_va || !out_pa) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (iova < XRING_MSMMU_IOVA_MIN || iova >= XRING_MSMMU_IOVA_MAX) {
        return XRING_MSMMU_ERR_IOVA_FENCE;
    }
    l1_idx = (iova >> XRING_MSMMU_PT16K_L1_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l2_idx = (iova >> XRING_MSMMU_PT16K_L2_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;
    l3_idx = (iova >> XRING_MSMMU_PT16K_L3_SHIFT) & XRING_MSMMU_PT16K_LVL_MASK;

    if ((pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_DESC_TYPE_MASK) != XRING_MSMMU_LPAE_DESC_TABLE) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }
    l2_va = pt->ops.pa_to_va(pt->ctx, pt->l1_va[l1_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
    if (!l2_va || (l2_va[l2_idx] & XRING_MSMMU_LPAE_DESC_TYPE_MASK) != XRING_MSMMU_LPAE_DESC_TABLE) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }
    l3_va = pt->ops.pa_to_va(pt->ctx, l2_va[l2_idx] & XRING_MSMMU_LPAE_ADDR_MASK_16K);
    if (!l3_va || (l3_va[l3_idx] & XRING_MSMMU_LPAE_DESC_TYPE_MASK) != XRING_MSMMU_LPAE_DESC_PAGE) {
        return XRING_MSMMU_ERR_NOT_MAPPED;
    }

    pte = l3_va[l3_idx];
    *out_pa = (pte & XRING_MSMMU_LPAE_ADDR_MASK_16K) | (iova & XRING_MSMMU_PAGE_MASK_16K);
    if (out_pte) {
        *out_pte = pte;
    }
    return XRING_MSMMU_OK;
}

/* ============================================================================
 * 8. SMMUv3 Controller Hardware Enable / Disable, CMDQ & EVTQ
 * ============================================================================ */

static inline uint32_t xring_msmmu_q_idx(uint32_t ptr, uint32_t log2_n)
{
    return ptr & ((1u << log2_n) - 1u);
}

static inline uint32_t xring_msmmu_q_wrp(uint32_t ptr, uint32_t log2_n)
{
    return ptr & (1u << log2_n);
}

static inline bool xring_msmmu_q_is_empty(uint32_t prod, uint32_t cons, uint32_t log2_n)
{
    return (xring_msmmu_q_idx(prod, log2_n) == xring_msmmu_q_idx(cons, log2_n)) &&
           (xring_msmmu_q_wrp(prod, log2_n) == xring_msmmu_q_wrp(cons, log2_n));
}

static inline bool xring_msmmu_q_is_full(uint32_t prod, uint32_t cons, uint32_t log2_n)
{
    return (xring_msmmu_q_idx(prod, log2_n) == xring_msmmu_q_idx(cons, log2_n)) &&
           (xring_msmmu_q_wrp(prod, log2_n) != xring_msmmu_q_wrp(cons, log2_n));
}

static inline uint32_t xring_msmmu_q_inc(uint32_t ptr, uint32_t delta, uint32_t log2_n)
{
    uint32_t raw = (xring_msmmu_q_wrp(ptr, log2_n) | xring_msmmu_q_idx(ptr, log2_n)) + delta;
    return (ptr & XRING_MSMMU_Q_OVF_BIT) | xring_msmmu_q_wrp(raw, log2_n) | xring_msmmu_q_idx(raw, log2_n);
}

static inline int xring_msmmu_hw_write_cr0(const struct XringMsmmuHwOps *ops,
                                           void *ctx,
                                           uint32_t cr0,
                                           uint32_t poll_limit)
{
    uint32_t i;
    if (!ops || !ops->rd32 || !ops->wr32 || poll_limit == 0u) {
        return XRING_MSMMU_ERR_INVAL;
    }
    ops->wr32(ctx, XRING_MSMMU_REG_CR0, cr0);
    for (i = 0u; i < poll_limit; ++i) {
        if (ops->rd32(ctx, XRING_MSMMU_REG_CR0ACK) == cr0) {
            return XRING_MSMMU_OK;
        }
    }
    return XRING_MSMMU_ERR_TIMEOUT;
}

static inline int xring_msmmu_hw_disable(const struct XringMsmmuHwOps *ops,
                                         void *ctx,
                                         uint32_t poll_limit)
{
    return xring_msmmu_hw_write_cr0(ops, ctx, 0u, poll_limit);
}

static inline uint32_t xring_msmmu_hw_clear_gerror(const struct XringMsmmuHwOps *ops, void *ctx)
{
    uint32_t gerror, gerrorn, active;
    if (!ops || !ops->rd32 || !ops->wr32) {
        return 0u;
    }
    gerror = ops->rd32(ctx, XRING_MSMMU_REG_GERROR);
    gerrorn = ops->rd32(ctx, XRING_MSMMU_REG_GERRORN);
    active = gerror ^ gerrorn;
    if (active != 0u) {
        ops->wr32(ctx, XRING_MSMMU_REG_GERRORN, gerror);
    }
    return active;
}

static inline int xring_msmmu_hw_update_gbpa(const struct XringMsmmuHwOps *ops,
                                             void *ctx,
                                             uint32_t set_bits,
                                             uint32_t clr_bits,
                                             uint32_t poll_limit)
{
    uint32_t i, reg;
    if (!ops || !ops->rd32 || !ops->wr32 || poll_limit == 0u) {
        return XRING_MSMMU_ERR_INVAL;
    }
    for (i = 0u; i < poll_limit; ++i) {
        reg = ops->rd32(ctx, XRING_MSMMU_REG_GBPA);
        if ((reg & XRING_MSMMU_GBPA_UPDATE) == 0u) {
            break;
        }
    }
    if (i == poll_limit) {
        return XRING_MSMMU_ERR_TIMEOUT;
    }
    reg = (reg & ~clr_bits) | set_bits;
    ops->wr32(ctx, XRING_MSMMU_REG_GBPA, reg | XRING_MSMMU_GBPA_UPDATE);
    for (i = 0u; i < poll_limit; ++i) {
        reg = ops->rd32(ctx, XRING_MSMMU_REG_GBPA);
        if ((reg & XRING_MSMMU_GBPA_UPDATE) == 0u) {
            return XRING_MSMMU_OK;
        }
    }
    return XRING_MSMMU_ERR_TIMEOUT;
}

/* Global Bypass mode (CR0.SMMUEN=0, GBPA.ABORT=0): matches xring_smmuv3.c
 * arm_smmu_device_reset(bypass=true) and proven pcie_smmu direct-PA DMA. */
static inline int xring_msmmu_hw_enable_bypass(const struct XringMsmmuHwOps *ops,
                                               void *ctx,
                                               uint32_t poll_limit)
{
    uint32_t limit = poll_limit ? poll_limit : 10000u;
    int rc;
    if (!ops || !ops->rd32 || !ops->wr32) {
        return XRING_MSMMU_ERR_INVAL;
    }
    rc = xring_msmmu_hw_disable(ops, ctx, limit);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }
    (void)xring_msmmu_hw_clear_gerror(ops, ctx);
    rc = xring_msmmu_hw_update_gbpa(ops, ctx, 0u, XRING_MSMMU_GBPA_ABORT, limit);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }
    if ((ops->rd32(ctx, XRING_MSMMU_REG_CR0) & XRING_MSMMU_CR0_SMMUEN) != 0u ||
        (ops->rd32(ctx, XRING_MSMMU_REG_GBPA) & XRING_MSMMU_GBPA_ABORT) != 0u) {
        return XRING_MSMMU_ERR_CAP;
    }
    return XRING_MSMMU_OK;
}

static inline void xring_msmmu_cmd_cfgi_ste(struct XringMsmmuCmd *cmd, uint32_t sid, bool leaf)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_CFGI_STE | ((uint64_t)sid << 32);
    cmd->dw[1] = leaf ? 1ULL : 0ULL;
}

static inline void xring_msmmu_cmd_cfgi_all(struct XringMsmmuCmd *cmd)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_CFGI_ALL;
    cmd->dw[1] = 31ULL;
}

static inline void xring_msmmu_cmd_cfgi_cd(struct XringMsmmuCmd *cmd,
                                           uint32_t sid,
                                           uint32_t ssid,
                                           bool leaf)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_CFGI_CD |
                 (((uint64_t)ssid & 0xFFFFFULL) << 12) |
                 ((uint64_t)sid << 32);
    cmd->dw[1] = leaf ? 1ULL : 0ULL;
}

static inline void xring_msmmu_cmd_tlbi_nh_asid(struct XringMsmmuCmd *cmd,
                                                uint16_t asid,
                                                uint16_t vmid)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_TLBI_NH_ASID |
                 ((uint64_t)vmid << 32) |
                 ((uint64_t)asid << 48);
    cmd->dw[1] = 0ULL;
}

static inline void xring_msmmu_cmd_tlbi_nsnh_all(struct XringMsmmuCmd *cmd)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_TLBI_NSNH_ALL;
    cmd->dw[1] = 0ULL;
}

static inline void xring_msmmu_cmd_sync_sev(struct XringMsmmuCmd *cmd)
{
    cmd->dw[0] = (uint64_t)XRING_MSMMU_CMD_SYNC |
                 (2ULL << 12) | /* CS = SEV */
                 (3ULL << 22) | /* MSH = ISH */
                 (0xFULL << 24);
    cmd->dw[1] = 0ULL;
}

static inline int xring_msmmu_cmdq_init(struct XringMsmmuCmdq *q,
                                        const struct XringMsmmuQueueOps *ops,
                                        void *ctx,
                                        struct XringMsmmuCmd *entries,
                                        uint64_t base_pa,
                                        uint32_t log2_entries,
                                        bool cohacc)
{
    if (!q || !ops || !ops->rd32 || !ops->wr32 || !entries) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (log2_entries == 0u || log2_entries > XRING_MSMMU_Q_MAX_LOG2 || (base_pa & 0x1FULL) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    if (!cohacc && !ops->cache_clean) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    q->ops = *ops;
    q->ctx = ctx;
    q->cache_ctx = ctx;
    q->entries = entries;
    q->base_pa = base_pa;
    q->log2_entries = log2_entries;
    q->prod = ops->rd32(ctx, XRING_MSMMU_REG_CMDQ_PROD);
    q->cons = ops->rd32(ctx, XRING_MSMMU_REG_CMDQ_CONS);
    q->cohacc = cohacc;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_cmdq_push(struct XringMsmmuCmdq *q,
                                        const struct XringMsmmuCmd *cmd)
{
    uint32_t cons_val, slot;
    if (!q || !cmd || !q->entries) {
        return XRING_MSMMU_ERR_INVAL;
    }
    cons_val = q->ops.rd32(q->ctx, XRING_MSMMU_REG_CMDQ_CONS);
    q->cons = cons_val;
    if (((cons_val >> XRING_MSMMU_CMDQ_CONS_ERR_SHIFT) & XRING_MSMMU_CMDQ_CONS_ERR_MASK) != 0u) {
        return XRING_MSMMU_ERR_CERROR;
    }
    if (xring_msmmu_q_is_full(q->prod, q->cons, q->log2_entries)) {
        return XRING_MSMMU_ERR_FULL;
    }
    slot = xring_msmmu_q_idx(q->prod, q->log2_entries);
    q->entries[slot] = *cmd;
    if (!q->cohacc) {
        q->ops.cache_clean(q->cache_ctx, &q->entries[slot], sizeof(struct XringMsmmuCmd));
    }
    q->prod = xring_msmmu_q_inc(q->prod, 1u, q->log2_entries);
    q->ops.wr32(q->ctx, XRING_MSMMU_REG_CMDQ_PROD, q->prod);
    return XRING_MSMMU_OK;
}

static inline uint32_t xring_msmmu_cmdq_cerror(uint32_t cons_val)
{
    return (cons_val >> XRING_MSMMU_CMDQ_CONS_ERR_SHIFT) & XRING_MSMMU_CMDQ_CONS_ERR_MASK;
}

static inline int xring_msmmu_cmdq_wait_drained(struct XringMsmmuCmdq *q,
                                                uint32_t poll_limit,
                                                void (*udelay)(void *ctx, uint32_t us),
                                                void *udelay_ctx)
{
    uint32_t i, limit, cons_val;
    if (!q || !q->ops.rd32) {
        return XRING_MSMMU_ERR_INVAL;
    }
    limit = poll_limit ? poll_limit : 10000u;
    for (i = 0u; i < limit; ++i) {
        cons_val = q->ops.rd32(q->ctx, XRING_MSMMU_REG_CMDQ_CONS);
        q->cons = cons_val;
        if (xring_msmmu_cmdq_cerror(cons_val) != 0u) {
            return XRING_MSMMU_ERR_CERROR;
        }
        if (xring_msmmu_q_is_empty(q->prod, cons_val, q->log2_entries)) {
            return XRING_MSMMU_OK;
        }
        if (udelay) {
            udelay(udelay_ctx, 10u);
        }
    }
    return XRING_MSMMU_ERR_TIMEOUT;
}

static inline int xring_msmmu_hw_enable(const struct XringMsmmuHwOps *ops,
                                        void *ctx,
                                        const struct XringMsmmuHwEnableCfg *cfg)
{
    uint32_t cr1, cr2, st_cfg, i;
    uint32_t cache_attr, sh_attr;
    uint32_t limit;
    int rc;

    if (!ops || !ops->rd32 || !ops->wr32 || !ops->wr64 || !cfg) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if ((cfg->strtab_base_pa & 0x3FULL) != 0ULL ||
        (cfg->cmdq_base_pa & 0x1FULL) != 0ULL ||
        (cfg->evtq_base_pa & 0x1FULL) != 0ULL ||
        cfg->cmdq_log2size == 0u || cfg->cmdq_log2size > XRING_MSMMU_Q_MAX_LOG2 ||
        cfg->evtq_log2size == 0u || cfg->evtq_log2size > XRING_MSMMU_Q_MAX_LOG2) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    limit = cfg->poll_limit ? cfg->poll_limit : 10000u;

    /* 1. Disable SMMU first, acknowledge stale global errors, and disable SMMU IRQs */
    rc = xring_msmmu_hw_disable(ops, ctx, limit);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }
    (void)xring_msmmu_hw_clear_gerror(ops, ctx);
    ops->wr32(ctx, XRING_MSMMU_REG_IRQ_CTRL, 0u);
    for (i = 0u; i < limit; ++i) {
        if (ops->rd32(ctx, XRING_MSMMU_REG_IRQ_CTRLACK) == 0u) {
            break;
        }
    }
    if (i == limit) {
        return XRING_MSMMU_ERR_TIMEOUT;
    }

    /* 2. Program CR1 (NC/OSH when COHACC=0 unless explicitly overridden) & CR2 */
    if (cfg->cr1_override != 0u) {
        cr1 = cfg->cr1_override;
    } else {
        cache_attr = cfg->cohacc ? XRING_MSMMU_CR1_CACHE_WB : XRING_MSMMU_CR1_CACHE_NC;
        sh_attr = cfg->cohacc ? XRING_MSMMU_CR1_SH_ISH : XRING_MSMMU_CR1_SH_OSH;
        cr1 = (sh_attr << XRING_MSMMU_CR1_TABLE_SH_SHIFT) |
              (cache_attr << XRING_MSMMU_CR1_TABLE_OC_SHIFT) |
              (cache_attr << XRING_MSMMU_CR1_TABLE_IC_SHIFT) |
              (sh_attr << XRING_MSMMU_CR1_QUEUE_SH_SHIFT) |
              (cache_attr << XRING_MSMMU_CR1_QUEUE_OC_SHIFT) |
              (cache_attr << XRING_MSMMU_CR1_QUEUE_IC_SHIFT);
    }
    cr2 = XRING_MSMMU_CR2_PTM | XRING_MSMMU_CR2_RECINVSID;
    ops->wr32(ctx, XRING_MSMMU_REG_CR1, cr1);
    ops->wr32(ctx, XRING_MSMMU_REG_CR2, cr2);

    /* 3. Program Stream Table */
    st_cfg = (cfg->strtab_2lvl ? XRING_MSMMU_STRTAB_CFG_FMT_2LVL : XRING_MSMMU_STRTAB_CFG_FMT_LINEAR) |
             ((cfg->strtab_split & 0x1Fu) << XRING_MSMMU_STRTAB_CFG_SPLIT_SHIFT) |
             (cfg->strtab_log2size & XRING_MSMMU_STRTAB_CFG_LOG2_MASK);
    ops->wr64(ctx, XRING_MSMMU_REG_STRTAB_BASE,
              XRING_MSMMU_STRTAB_BASE_RA | (cfg->strtab_base_pa & XRING_MSMMU_STRTAB_BASE_ADDR_MASK));
    ops->wr32(ctx, XRING_MSMMU_REG_STRTAB_CFG, st_cfg);

    /* 4. Program CMDQ and enable CR0.CMDQEN first (mirrors arm_smmu_device_reset) */
    ops->wr64(ctx, XRING_MSMMU_REG_CMDQ_BASE,
              XRING_MSMMU_Q_BASE_RWA | (cfg->cmdq_base_pa & XRING_MSMMU_Q_BASE_ADDR_MASK) |
              ((uint64_t)cfg->cmdq_log2size & XRING_MSMMU_Q_BASE_LOG2_MASK));
    ops->wr32(ctx, XRING_MSMMU_REG_CMDQ_PROD, 0u);
    ops->wr32(ctx, XRING_MSMMU_REG_CMDQ_CONS, 0u);
    rc = xring_msmmu_hw_write_cr0(ops, ctx, XRING_MSMMU_CR0_CMDQEN, limit);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }

    /* 5. Program EVTQ (Page 1 PROD/CONS) and enable CR0.EVTQEN */
    ops->wr64(ctx, XRING_MSMMU_REG_EVTQ_BASE,
              XRING_MSMMU_Q_BASE_RWA | (cfg->evtq_base_pa & XRING_MSMMU_Q_BASE_ADDR_MASK) |
              ((uint64_t)cfg->evtq_log2size & XRING_MSMMU_Q_BASE_LOG2_MASK));
    ops->wr32(ctx, XRING_MSMMU_REG_EVTQ_PROD, 0u);
    ops->wr32(ctx, XRING_MSMMU_REG_EVTQ_CONS, 0u);
    rc = xring_msmmu_hw_write_cr0(ops, ctx, XRING_MSMMU_CR0_CMDQEN | XRING_MSMMU_CR0_EVTQEN, limit);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }

    /* 5b. Global invalidation (CFGI_ALL + TLBI_NSNH_ALL + CMD_SYNC) before CR0.SMMUEN=1
     *     (matches xring_smmuv3.c:3885-3897 arm_smmu_device_reset). */
    if (cfg->cmdq_entries != NULL) {
        struct XringMsmmuQueueOps qops;
        struct XringMsmmuCmdq init_q;
        struct XringMsmmuCmd cmd;

        xring_msmmu_memzero(&qops, sizeof(qops));
        qops.rd32 = ops->rd32;
        qops.wr32 = ops->wr32;
        qops.cache_clean = cfg->cache_clean;
        rc = xring_msmmu_cmdq_init(&init_q, &qops, ctx, cfg->cmdq_entries,
                                   cfg->cmdq_base_pa, cfg->cmdq_log2size, cfg->cohacc);
        if (rc != XRING_MSMMU_OK) {
            return rc;
        }
        if (cfg->cache_ctx) {
            init_q.cache_ctx = cfg->cache_ctx;
        }
        xring_msmmu_cmd_cfgi_all(&cmd);
        if ((rc = xring_msmmu_cmdq_push(&init_q, &cmd)) != XRING_MSMMU_OK) {
            return rc;
        }
        xring_msmmu_cmd_tlbi_nsnh_all(&cmd);
        if ((rc = xring_msmmu_cmdq_push(&init_q, &cmd)) != XRING_MSMMU_OK) {
            return rc;
        }
        xring_msmmu_cmd_sync_sev(&cmd);
        if ((rc = xring_msmmu_cmdq_push(&init_q, &cmd)) != XRING_MSMMU_OK) {
            return rc;
        }
        rc = xring_msmmu_cmdq_wait_drained(&init_q, limit, cfg->udelay, cfg->udelay_ctx);
        if (rc != XRING_MSMMU_OK) {
            return rc;
        }
    }

    /* 6. Enable SMMU translation (CR0.SMMUEN | CR0.CMDQEN | CR0.EVTQEN) */
    return xring_msmmu_hw_write_cr0(
        ops, ctx, XRING_MSMMU_CR0_SMMUEN | XRING_MSMMU_CR0_CMDQEN | XRING_MSMMU_CR0_EVTQEN, limit);
}

static inline int xring_msmmu_evtq_init(struct XringMsmmuEvtQueue *q,
                                        const struct XringMsmmuQueueOps *ops,
                                        void *ctx,
                                        struct XringMsmmuEvtRaw *entries,
                                        uint64_t base_pa,
                                        uint32_t log2_entries,
                                        bool cohacc)
{
    if (!q || !ops || !ops->rd32 || !ops->wr32 || !entries) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (log2_entries == 0u || log2_entries > XRING_MSMMU_Q_MAX_LOG2 || (base_pa & 0x1FULL) != 0ULL) {
        return XRING_MSMMU_ERR_ALIGN;
    }
    if (!cohacc && !ops->cache_inval) {
        return XRING_MSMMU_ERR_COHERENCY;
    }
    q->ops = *ops;
    q->ctx = ctx;
    q->cache_ctx = ctx;
    q->entries = entries;
    q->base_pa = base_pa;
    q->log2_entries = log2_entries;
    q->prod = 0u;
    q->cons = 0u;
    q->cohacc = cohacc;
    q->overflow_seen = false;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_evt_decode(const struct XringMsmmuEvtRaw *raw,
                                         struct XringMsmmuEvtDecoded *out)
{
    if (!raw || !out) {
        return XRING_MSMMU_ERR_INVAL;
    }
    xring_msmmu_memzero(out, sizeof(*out));
    out->event_id = (uint8_t)(raw->dw[0] & 0xFFULL);
    out->ssidv = (raw->dw[0] & XRING_MSMMU_EVTQ_0_SSV) != 0ULL;
    out->ssid = (uint32_t)((raw->dw[0] >> XRING_MSMMU_EVTQ_0_SSID_SHIFT) & XRING_MSMMU_EVTQ_0_SSID_MASK);
    out->sid = (uint32_t)(raw->dw[0] >> XRING_MSMMU_EVTQ_0_SID_SHIFT);
    out->stag = (uint16_t)(raw->dw[1] & XRING_MSMMU_EVTQ_1_STAG_MASK);
    out->stall = (raw->dw[1] & XRING_MSMMU_EVTQ_1_STALL) != 0ULL;
    out->rnw = (raw->dw[1] & XRING_MSMMU_EVTQ_1_RNW) != 0ULL;
    out->s2 = (raw->dw[1] & XRING_MSMMU_EVTQ_1_S2) != 0ULL;
    out->iova = raw->dw[2];
    out->ipa = raw->dw[3] & XRING_MSMMU_EVTQ_3_IPA_MASK;
    out->is_known_fault = (out->event_id == XRING_MSMMU_EVT_F_TRANSLATION) ||
                          (out->event_id == XRING_MSMMU_EVT_F_ADDR_SIZE) ||
                          (out->event_id == XRING_MSMMU_EVT_F_ACCESS) ||
                          (out->event_id == XRING_MSMMU_EVT_F_PERMISSION) ||
                          (out->event_id == XRING_MSMMU_EVT_C_BAD_STREAMID) ||
                          (out->event_id == XRING_MSMMU_EVT_C_BAD_STE) ||
                          (out->event_id == XRING_MSMMU_EVT_F_STREAM_DISABLED) ||
                          (out->event_id == XRING_MSMMU_EVT_C_BAD_SUBSTREAMID) ||
                          (out->event_id == XRING_MSMMU_EVT_C_BAD_CD);
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_evtq_pop(struct XringMsmmuEvtQueue *q,
                                       struct XringMsmmuEvtDecoded *out)
{
    uint32_t prod_val, slot;
    bool ovf_toggle;
    if (!q || !out || !q->entries) {
        return XRING_MSMMU_ERR_INVAL;
    }
    prod_val = q->ops.rd32(q->ctx, XRING_MSMMU_REG_EVTQ_PROD);
    ovf_toggle = ((prod_val & XRING_MSMMU_Q_OVF_BIT) != (q->cons & XRING_MSMMU_Q_OVF_BIT));
    if (ovf_toggle) {
        q->overflow_seen = true;
    }
    q->prod = prod_val;

    if (xring_msmmu_q_is_empty(q->prod, q->cons, q->log2_entries)) {
        if (ovf_toggle) {
            q->cons = (q->prod & XRING_MSMMU_Q_OVF_BIT) |
                      xring_msmmu_q_wrp(q->cons, q->log2_entries) |
                      xring_msmmu_q_idx(q->cons, q->log2_entries);
            q->ops.wr32(q->ctx, XRING_MSMMU_REG_EVTQ_CONS, q->cons);
            return XRING_MSMMU_ERR_OVERFLOW;
        }
        return XRING_MSMMU_ERR_EMPTY;
    }

    slot = xring_msmmu_q_idx(q->cons, q->log2_entries);
    if (!q->cohacc) {
        q->ops.cache_inval(q->cache_ctx, &q->entries[slot], sizeof(struct XringMsmmuEvtRaw));
    }
    (void)xring_msmmu_evt_decode(&q->entries[slot], out);
    q->cons = xring_msmmu_q_inc(q->cons, 1u, q->log2_entries);
    if (ovf_toggle) {
        q->cons = (q->prod & XRING_MSMMU_Q_OVF_BIT) |
                  xring_msmmu_q_wrp(q->cons, q->log2_entries) |
                  xring_msmmu_q_idx(q->cons, q->log2_entries);
    }
    q->ops.wr32(q->ctx, XRING_MSMMU_REG_EVTQ_CONS, q->cons);
    return XRING_MSMMU_OK;
}

/* ============================================================================
 * 9. Unified Media SMMU Context (STE + CD + 16K PT + CMDQ/EVTQ + IOVA Pool)
 * ============================================================================ */

static inline int xring_msmmu_ctx_init(struct XringMsmmuContext *mctx,
                                       const struct XringMsmmuCtxInitParams *p)
{
    struct XringMsmmuCdConfig ccfg;
    struct XringMsmmuSteConfig scfg;
    struct XringMsmmuCmd cmd;
    uint32_t cd_slots;
    int rc;

    if (!mctx || !p || !p->ste_slot || !p->cd_table) {
        return XRING_MSMMU_ERR_INVAL;
    }
    if (!p->cohacc && (!p->cache_clean || !p->cache_inval)) {
        return XRING_MSMMU_ERR_COHERENCY;
    }

    xring_msmmu_memzero(mctx, sizeof(*mctx));
    mctx->profile = xring_msmmu_get_profile(p->inst);
    mctx->cohacc = p->cohacc;
    mctx->oas_bits = 40u;
    mctx->asid = p->asid ? p->asid : 1u;
    mctx->ste_slot = p->ste_slot;
    mctx->cd_table = p->cd_table;
    mctx->cd_table_pa = p->cd_table_pa;
    mctx->cache_clean = p->cache_clean;
    mctx->cache_inval = p->cache_inval;
    mctx->cache_ctx = p->cache_ctx;
    mctx->iova_cursor = mctx->profile.iova_min;

    rc = xring_msmmu_pt16k_init(&mctx->pt, &p->pt_ops, p->pt_ctx,
                                XRING_MSMMU_PT16K_T0SZ_DEFAULT, mctx->oas_bits, mctx->cohacc);
    if (rc != XRING_MSMMU_OK) return rc;

    rc = xring_msmmu_cmdq_init(&mctx->cmdq, &p->q_ops, p->q_ctx,
                               p->cmdq_entries, p->cmdq_base_pa, p->cmdq_log2_entries, mctx->cohacc);
    if (rc != XRING_MSMMU_OK) return rc;
    if (p->cache_ctx) {
        mctx->cmdq.cache_ctx = p->cache_ctx;
    }

    rc = xring_msmmu_evtq_init(&mctx->evtq, &p->q_ops, p->q_ctx,
                               p->evtq_entries, p->evtq_base_pa, p->evtq_log2_entries, mctx->cohacc);
    if (rc != XRING_MSMMU_OK) return rc;
    if (p->cache_ctx) {
        mctx->evtq.cache_ctx = p->cache_ctx;
    }

    cd_slots = 1u << mctx->profile.min_s1_cd_max;
    xring_msmmu_memzero(mctx->cd_table, (size_t)cd_slots * sizeof(struct XringMsmmuCd));
    if (!mctx->cohacc) {
        mctx->cache_clean(mctx->cache_ctx, mctx->cd_table,
                          (size_t)cd_slots * sizeof(struct XringMsmmuCd));
        mctx->cache_clean_ops++;
    }

    xring_msmmu_memzero(&ccfg, sizeof(ccfg));
    ccfg.ssid = mctx->profile.ssid;
    ccfg.asid = mctx->asid;
    ccfg.tg0 = XRING_MSMMU_CD_TG0_16K;
    ccfg.t0sz = XRING_MSMMU_PT16K_T0SZ_DEFAULT;
    ccfg.ips = XRING_MSMMU_CD_IPS_40BIT;
    ccfg.oas_bits = mctx->oas_bits;
    ccfg.ttb0_pa = mctx->pt.l1_pa;
    ccfg.mair = XRING_MSMMU_MAIR_DEFAULT;
    ccfg.cohacc = mctx->cohacc;
    rc = xring_msmmu_build_cd_s1(&mctx->cd_table[mctx->profile.ssid], &ccfg,
                                 mctx->cache_clean, mctx->cache_ctx);
    if (rc != XRING_MSMMU_OK) return rc;
    if (!mctx->cohacc) mctx->cache_clean_ops++;

    xring_msmmu_memzero(&scfg, sizeof(scfg));
    scfg.inst = p->inst;
    scfg.sid = mctx->profile.sid;
    scfg.s1_cd_max = mctx->profile.min_s1_cd_max;
    scfg.s1_fmt = XRING_MSMMU_STE_0_S1FMT_LINEAR;
    scfg.s1_dss = XRING_MSMMU_STE_1_S1DSS_TERMINATE;
    scfg.s1_ctx_ptr_pa = mctx->cd_table_pa;
    scfg.oas_bits = mctx->oas_bits;
    scfg.cohacc = mctx->cohacc;
    rc = xring_msmmu_build_ste_s1(mctx->ste_slot, &scfg, mctx->cache_clean, mctx->cache_ctx);
    if (rc != XRING_MSMMU_OK) return rc;
    if (!mctx->cohacc) mctx->cache_clean_ops++;

    xring_msmmu_cmd_cfgi_ste(&cmd, mctx->profile.sid, true);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    xring_msmmu_cmd_cfgi_cd(&cmd, mctx->profile.sid, mctx->profile.ssid, true);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    xring_msmmu_cmd_tlbi_nh_asid(&cmd, mctx->asid, 0u);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    xring_msmmu_cmd_sync_sev(&cmd);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    mctx->initialized = true;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_ctx_map_sg(struct XringMsmmuContext *mctx,
                                         const uint64_t *pa_pages,
                                         uint32_t page_count,
                                         uint32_t map_flags,
                                         uint64_t *out_iova)
{
    uint32_t slot = XRING_MSMMU_CTX_MAX_MAPPINGS;
    uint32_t i;
    uint64_t bytes, base_iova;
    struct XringMsmmuCmd cmd;
    int rc;

    if (!mctx || !mctx->initialized || !pa_pages || page_count == 0u || !out_iova) {
        return XRING_MSMMU_ERR_INVAL;
    }
    for (i = 0u; i < XRING_MSMMU_CTX_MAX_MAPPINGS; ++i) {
        if (!mctx->slots[i].active) {
            slot = i;
            break;
        }
    }
    if (slot == XRING_MSMMU_CTX_MAX_MAPPINGS) {
        return XRING_MSMMU_ERR_NOMEM;
    }

    bytes = (uint64_t)page_count * XRING_MSMMU_PAGE_SIZE_16K;
    if (bytes > (mctx->profile.iova_max - mctx->iova_cursor)) {
        return XRING_MSMMU_ERR_IOVA_FENCE;
    }
    base_iova = mctx->iova_cursor;

    rc = xring_msmmu_pt16k_map_sg(&mctx->pt, base_iova, pa_pages, page_count, map_flags);
    if (rc != XRING_MSMMU_OK) {
        return rc;
    }

    xring_msmmu_cmd_tlbi_nh_asid(&cmd, mctx->asid, 0u);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    xring_msmmu_cmd_sync_sev(&cmd);
    if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
    mctx->smmu_cmds_issued++;

    mctx->slots[slot].active = true;
    mctx->slots[slot].iova = base_iova;
    mctx->slots[slot].page_count = page_count;
    mctx->iova_cursor += bytes;
    *out_iova = base_iova;
    return XRING_MSMMU_OK;
}

static inline int xring_msmmu_ctx_unmap(struct XringMsmmuContext *mctx, uint64_t base_iova)
{
    uint32_t i, p;
    struct XringMsmmuCmd cmd;
    int rc;

    if (!mctx || !mctx->initialized) {
        return XRING_MSMMU_ERR_INVAL;
    }
    for (i = 0u; i < XRING_MSMMU_CTX_MAX_MAPPINGS; ++i) {
        if (mctx->slots[i].active && mctx->slots[i].iova == base_iova) {
            for (p = 0u; p < mctx->slots[i].page_count; ++p) {
                rc = xring_msmmu_pt16k_unmap_page(
                    &mctx->pt, base_iova + (uint64_t)p * XRING_MSMMU_PAGE_SIZE_16K);
                if (rc != XRING_MSMMU_OK) {
                    return rc;
                }
            }
            mctx->slots[i].active = false;
            mctx->slots[i].iova = 0ULL;
            mctx->slots[i].page_count = 0u;

            xring_msmmu_cmd_tlbi_nh_asid(&cmd, mctx->asid, 0u);
            if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
            mctx->smmu_cmds_issued++;

            xring_msmmu_cmd_sync_sev(&cmd);
            if ((rc = xring_msmmu_cmdq_push(&mctx->cmdq, &cmd)) != XRING_MSMMU_OK) return rc;
            mctx->smmu_cmds_issued++;
            return XRING_MSMMU_OK;
        }
    }
    return XRING_MSMMU_ERR_NOT_MAPPED;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MEDIA_SMMU_CORE_H */
