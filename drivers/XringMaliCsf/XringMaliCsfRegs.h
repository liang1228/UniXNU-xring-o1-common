/*
 * XRING O1 Immortalis-G925 MC16 (Mali CSF Arch v13 / Krake) Hardware Register Map.
 *
 * All addresses and bitfields verified against:
 *   1. references/violin-v-oss (avalon_r49p1-04eac0, xr_ip_regulator_gpc.c,
 *      xr_ip_regulator_core.c, xring_hwspinlock.c, vote_mng_hal.c)
 *   2. Stage-9A-1 & Stage-9A-2 live silicon proofs on violin (0401481180981540)
 *
 * TrustZone firewall rule (PRJ-060):
 *   - NEVER access >= +0x800 in PERI_CRG (0xEC001000), GPU_CRG (0xE9E01000),
 *     or LPCTRL_GPU (0xE9E03000) from NS-EL1 (raises ESR=0x96000010).
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef XRING_MALI_CSF_REGS_H
#define XRING_MALI_CSF_REGS_H

#include <stdint.h>

/* ---- XRING O1 Power / Clock / Arbiter Control Plane ---- */
#define XRING_FID_BL31_GPU_POWER_GET        0xC3002300ULL
#define XRING_FID_BL31_GPU_PROFILE_GET      0xC3002301ULL

#define XRING_PERI_CRG_BASE                 0xEC001000ULL
#define XRING_PERI_CRG_AUTOFSCTRL27         (XRING_PERI_CRG_BASE + 0x0614ULL)
#define XRING_AUTOFS_ON                     0x00010001U
#define XRING_AUTOFS_OFF                    0x00010000U

#define XRING_VOTE_MNG_XCTRL_BASE           0xEB010000ULL
#define XRING_VM_M1_EN                      (XRING_VOTE_MNG_XCTRL_BASE + 0x000ULL)
#define XRING_VM_M1_ACK                     (XRING_VOTE_MNG_XCTRL_BASE + 0x004ULL)
#define XRING_VM_M1_CH2_MSG0                (XRING_VOTE_MNG_XCTRL_BASE + 0x038ULL)
#define XRING_VM_M1_CH2_MSG1                (XRING_VOTE_MNG_XCTRL_BASE + 0x03CULL)
#define XRING_VM_M1_CH2_MSG2                (XRING_VOTE_MNG_XCTRL_BASE + 0x040ULL)
#define XRING_VM_M1_CH2_MSG3                (XRING_VOTE_MNG_XCTRL_BASE + 0x044ULL)
#define XRING_VM_M1_CH2_BIT                 (1U << 2)
#define XRING_VDD_GPU_ID                    0U
#define XRING_MEDIA_POWER_OFF               0U
#define XRING_MEDIA_POWER_ON                1U

#define XRING_HWSPINLOCK_BASE               0xEC006000ULL
#define XRING_HWLOCK_GRP1_REQ               (XRING_HWSPINLOCK_BASE + 0x00CULL)
#define XRING_HWLOCK_GRP1_MIDH              (XRING_HWSPINLOCK_BASE + 0x010ULL)
#define XRING_HWLOCK_GRP1_MIDL              (XRING_HWSPINLOCK_BASE + 0x014ULL)
#define XRING_HWLOCK_XR_MID                 3U
#define XRING_HWLOCK_GPU_REQ_VAL            0x00000403U /* lock 10 (grp1 bit2), mid=3 */
#define XRING_HWLOCK_GPU_CLR_VAL            0x00040003U
#define XRING_HWLOCK_GPU_MIDL_SHIFT         16U

#define XRING_GPU_CTRL_BASE                 0xE9E00000ULL
#define XRING_GPU_CTRL_ADB_Q_CFG            (XRING_GPU_CTRL_BASE + 0x040ULL)
#define XRING_GPU_CTRL_Q_STATE_2            (XRING_GPU_CTRL_BASE + 0x048ULL)
#define XRING_GPU_CTRL_SND_SYS_CTRL         (XRING_GPU_CTRL_BASE + 0x08CULL)
#define XRING_GPU_CTRL_MEMREPAIR_OFFSET     0x008CU
#define XRING_GPU_ADB_SLV_ALL_BITS          0x003C0000U
#define XRING_GPU_ADB_STATE_ON              0x00000249U
#define XRING_GPU_ADB_STATE_OFF_MASK        0x00000FFFU
#define XRING_GPU_SND_SYS_BIT16             0x00010000U
#define XRING_GPU_MEMREPAIR_ALL16_MASK      0x0000FFFFU

#define XRING_GPU_CRG_BASE                  0xE9E01000ULL
#define XRING_GPU_CRG_CLKST0                (XRING_GPU_CRG_BASE + 0x020ULL)
#define XRING_GPU_CRG_RST0                  (XRING_GPU_CRG_BASE + 0x02CULL)
#define XRING_GPU_CRG_PLL_LOCK              (XRING_GPU_CRG_BASE + 0x040ULL)

#define XRING_GPU_LPCTRL_BASE               0xE9E03000ULL
#define XRING_LPCTRL_GPC_PU_REQ             (XRING_GPU_LPCTRL_BASE + 0x000ULL)
#define XRING_LPCTRL_INTR_PU                (XRING_GPU_LPCTRL_BASE + 0x00CULL)
#define XRING_LPCTRL_TOP_LP_STAT            (XRING_GPU_LPCTRL_BASE + 0x108ULL)
#define XRING_GPC_ENABLE                    0x00010001U
#define XRING_GPC_DISABLE                   0x00010000U
#define XRING_GPC_POWER_ON_DONE             0x00000004U
#define XRING_GPC_POWER_OFF_DONE            0x00000008U

/* ---- Mali-G925 MC16 (Immortalis / Krake, Arch v13) MMIO Registers ---- */
#define MALI_GPU_PHYS_BASE                  0xE9F80000ULL
#define MALI_GPU_MMIO_SIZE                  0x01000000ULL /* 16 MiB */
#define MALI_GPU_KMD_MAP_SIZE               0x00200000U   /* 2 MiB: Control/Job/MMU/UserReg + DB0..DB23 */

/* GPU Control Block (+0x0000) */
#define MALI_REG_GPU_ID                     0x0000U
#define MALI_REG_L2_FEATURES                0x0004U
#define MALI_REG_CORE_FEATURES              0x0008U
#define MALI_REG_TILER_FEATURES             0x000CU
#define MALI_REG_MEM_FEATURES               0x0010U
#define MALI_REG_MMU_FEATURES               0x0014U
#define MALI_REG_AS_PRESENT                 0x0018U
#define MALI_REG_CSF_ID                     0x001CU
#define MALI_REG_GPU_IRQ_RAWSTAT            0x0020U
#define MALI_REG_GPU_IRQ_CLEAR              0x0024U
#define MALI_REG_GPU_IRQ_MASK               0x0028U
#define MALI_REG_GPU_IRQ_STATUS             0x002CU
#define MALI_REG_GPU_COMMAND                0x0030U
#define MALI_REG_GPU_STATUS                 0x0034U
#define MALI_REG_GPU_FAULTSTATUS            0x003CU
#define MALI_REG_GPU_FAULTADDRESS_LO        0x0040U
#define MALI_REG_GPU_FAULTADDRESS_HI        0x0044U
#define MALI_REG_PWR_KEY                    0x0050U
#define MALI_REG_PWR_OVERRIDE0              0x0054U
#define MALI_REG_GPU_FEATURES_LO            0x0060U
#define MALI_REG_GPU_FEATURES_HI            0x0064U
#define MALI_REG_TIMESTAMP_OFFSET_LO        0x0088U
#define MALI_REG_TIMESTAMP_OFFSET_HI        0x008CU
#define MALI_REG_TIMESTAMP_LO               0x0098U
#define MALI_REG_TIMESTAMP_HI               0x009CU
#define MALI_REG_THREAD_MAX_THREADS         0x00A0U
#define MALI_REG_THREAD_MAX_WORKGROUP_SIZE  0x00A4U
#define MALI_REG_THREAD_MAX_BARRIER_SIZE    0x00A8U
#define MALI_REG_THREAD_FEATURES            0x00ACU
#define MALI_REG_TEXTURE_FEATURES_0         0x00B0U
#define MALI_REG_TEXTURE_FEATURES_1         0x00B4U
#define MALI_REG_TEXTURE_FEATURES_2         0x00B8U
#define MALI_REG_TEXTURE_FEATURES_3         0x00BCU
#define MALI_REG_GPU_COMMAND_ARG0_LO        0x00D0U
#define MALI_REG_GPU_COMMAND_ARG0_HI        0x00D4U
#define MALI_REG_GPU_COMMAND_ARG1_LO        0x00D8U
#define MALI_REG_GPU_COMMAND_ARG1_HI        0x00DCU
#define MALI_REG_USER_LATEST_FLUSH          0x10000U

#define MALI_PWR_KEY_UNLOCK                 0x2968A819U
#define MALI_PWR_OVERRIDE0_INIT             0x00010000U
#define MALI_PWR_OVERRIDE0_ACTIVE           0x000F0000U

#define MALI_REG_SHADER_PRESENT_LO          0x0100U
#define MALI_REG_SHADER_PRESENT_HI          0x0104U
#define MALI_REG_TILER_PRESENT_LO           0x0110U
#define MALI_REG_TILER_PRESENT_HI           0x0114U
#define MALI_REG_L2_PRESENT_LO              0x0120U
#define MALI_REG_L2_PRESENT_HI              0x0124U

#define MALI_REG_SHADER_READY_LO            0x0140U
#define MALI_REG_SHADER_READY_HI            0x0144U
#define MALI_REG_TILER_READY_LO             0x0150U
#define MALI_REG_TILER_READY_HI             0x0154U
#define MALI_REG_L2_READY_LO                0x0160U
#define MALI_REG_L2_READY_HI                0x0164U

#define MALI_REG_SHADER_PWRON_LO            0x0180U
#define MALI_REG_SHADER_PWRON_HI            0x0184U
#define MALI_REG_SHADER_PWRFEATURES         0x0188U
#define MALI_REG_TILER_PWRON_LO             0x0190U
#define MALI_REG_TILER_PWRON_HI             0x0194U
#define MALI_REG_L2_PWRON_LO                0x01A0U
#define MALI_REG_L2_PWRON_HI                0x01A4U

#define MALI_REG_SHADER_PWROFF_LO           0x01C0U
#define MALI_REG_SHADER_PWROFF_HI           0x01C4U
#define MALI_REG_TILER_PWROFF_LO            0x01D0U
#define MALI_REG_TILER_PWROFF_HI            0x01D4U
#define MALI_REG_L2_PWROFF_LO               0x01E0U
#define MALI_REG_L2_PWROFF_HI               0x01E4U

#define MALI_REG_SHADER_PWRTRANS_LO         0x0200U
#define MALI_REG_SHADER_PWRTRANS_HI         0x0204U
#define MALI_REG_L2_PWRTRANS_LO             0x0220U
#define MALI_REG_L2_PWRTRANS_HI             0x0224U

#define MALI_REG_COHERENCY_FEATURES         0x0300U
#define MALI_REG_COHERENCY_ENABLE           0x0304U
#define MALI_REG_AMBA_ENABLE                0x0304U /* Arch >= 12.0.1: [4:0] proto, [6:5] shareable/inv */
#define MALI_COHERENCY_NONE                 0x0000001FU
#define MALI_AMBA_ENABLE_COHERENCY_MASK     0x0000001FU
#define MALI_AMBA_ENABLE_SHAREABLE_CACHE    (1U << 5)
#define MALI_AMBA_ENABLE_INVALIDATE_HINT    (1U << 6)

#define MALI_REG_MCU_CONTROL                0x0700U
#define MALI_REG_MCU_STATUS                 0x0704U
#define MALI_MCU_CONTROL_DISABLE            0x0U
#define MALI_MCU_CONTROL_ENABLE             0x1U
#define MALI_MCU_CONTROL_AUTO               0x2U
#define MALI_MCU_STATUS_DISABLED            0x0U
#define MALI_MCU_STATUS_ENABLED             0x1U
#define MALI_MCU_STATUS_HALT                0x2U
#define MALI_MCU_STATUS_FATAL               0x3U

#define MALI_REG_CSF_CONFIG                 0x0F00U
#define MALI_REG_SHADER_CONFIG              0x0F04U
#define MALI_REG_TILER_CONFIG               0x0F08U
#define MALI_REG_L2_MMU_CONFIG              0x0F0CU
#define MALI_SC_DISABLE_CRC_AFBC_COMPRESSED (1U << 1)

#define MALI_GPU_CMD_SOFT_RESET             0x00000101U
#define MALI_GPU_CMD_HARD_RESET             0x00000201U
#define MALI_GPU_CMD_CACHE_CLN_INV_L2       0x00000304U /* Arch >= 12 FLUSH_PT */
#define MALI_GPU_CMD_CACHE_CLN_INV_L2_LSC   0x00003304U /* Arch >= 12 FLUSH_MEM */
#define MALI_GPU_CMD_CACHE_CLN_INV_FULL     0x00023304U
#define MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2     0x00004308U
#define MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_L2_LSC 0x00006308U
#define MALI_GPU_CMD_FLUSH_PA_RANGE_CLN_INV_FULL   0x00007308U

#define MALI_GPU_IRQ_FAULT                  (1U << 0)
#define MALI_GPU_IRQ_PROTECTED_FAULT        (1U << 1)
#define MALI_GPU_IRQ_RESET_COMPLETED        (1U << 8)
#define MALI_GPU_IRQ_POWER_CHANGED_SINGLE   (1U << 9)
#define MALI_GPU_IRQ_POWER_CHANGED_ALL      (1U << 10)
#define MALI_GPU_IRQ_CLEAN_CACHES_COMPLETED (1U << 17)
#define MALI_GPU_IRQ_DOORBELL_MIRROR        (1U << 18) /* NEVER enable in GPU_IRQ_MASK (cannot be cleared) */
#define MALI_GPU_IRQ_MCU_STATUS             (1U << 19)
#define MALI_GPU_IRQ_FLUSH_PA_RANGE_COMPLETED (1U << 20)
#define MALI_GPU_IRQ_REG_COMMON             (MALI_GPU_IRQ_FAULT | MALI_GPU_IRQ_PROTECTED_FAULT | \
                                             MALI_GPU_IRQ_RESET_COMPLETED | MALI_GPU_IRQ_POWER_CHANGED_ALL | \
                                             MALI_GPU_IRQ_MCU_STATUS) /* 0x00080503 */

/* Job Control Block (+0x1000) */
#define MALI_REG_JOB_IRQ_RAWSTAT            0x1000U
#define MALI_REG_JOB_IRQ_CLEAR              0x1004U
#define MALI_REG_JOB_IRQ_MASK               0x1008U
#define MALI_REG_JOB_IRQ_STATUS             0x100CU
#define MALI_JOB_IRQ_GLOBAL_IF              (1U << 31)

/* MMU Stage 1 Control Block (+0x2000) & Address Spaces (+0x2400 + n*0x40) */
#define MALI_REG_MMU_IRQ_RAWSTAT            0x2000U
#define MALI_REG_MMU_IRQ_CLEAR              0x2004U
#define MALI_REG_MMU_IRQ_MASK               0x2008U
#define MALI_REG_MMU_IRQ_STATUS             0x200CU
#define MALI_MMU_IRQ_PAGE_FAULT_MASK        0x0000FFFFU /* Bits [15:0]: AS0..AS15 Page Faults */
#define MALI_MMU_IRQ_REQ_COMPLETE_MASK      0xFFFF0000U /* Bits [31:16]: AS0..AS15 REQ_COMPLETE (Mali CSF, not faults) */

#define MALI_MMU_AS_BASE(n)                 (0x2400U + ((uint32_t)(n) * 0x40U))
#define MALI_AS_TRANSTAB_LO(n)              (MALI_MMU_AS_BASE(n) + 0x00U)
#define MALI_AS_TRANSTAB_HI(n)              (MALI_MMU_AS_BASE(n) + 0x04U)
#define MALI_AS_MEMATTR_LO(n)               (MALI_MMU_AS_BASE(n) + 0x08U)
#define MALI_AS_MEMATTR_HI(n)               (MALI_MMU_AS_BASE(n) + 0x0CU)
#define MALI_AS_LOCKADDR_LO(n)              (MALI_MMU_AS_BASE(n) + 0x10U)
#define MALI_AS_LOCKADDR_HI(n)              (MALI_MMU_AS_BASE(n) + 0x14U)
#define MALI_AS_COMMAND(n)                  (MALI_MMU_AS_BASE(n) + 0x18U)
#define MALI_AS_FAULTSTATUS(n)              (MALI_MMU_AS_BASE(n) + 0x1CU)
#define MALI_AS_FAULTADDRESS_LO(n)          (MALI_MMU_AS_BASE(n) + 0x20U)
#define MALI_AS_FAULTADDRESS_HI(n)          (MALI_MMU_AS_BASE(n) + 0x24U)
#define MALI_AS_STATUS(n)                   (MALI_MMU_AS_BASE(n) + 0x28U)
#define MALI_AS_TRANSCFG_LO(n)              (MALI_MMU_AS_BASE(n) + 0x30U)
#define MALI_AS_TRANSCFG_HI(n)              (MALI_MMU_AS_BASE(n) + 0x34U)
#define MALI_AS_FAULTEXTRA_LO(n)            (MALI_MMU_AS_BASE(n) + 0x38U)
#define MALI_AS_FAULTEXTRA_HI(n)            (MALI_MMU_AS_BASE(n) + 0x3CU)

#define MALI_AS_CMD_NOP                     0x0U
#define MALI_AS_CMD_UPDATE                  0x1U
#define MALI_AS_CMD_LOCK                    0x2U
#define MALI_AS_CMD_UNLOCK                  0x3U
#define MALI_AS_CMD_FLUSH_PT                0x4U
#define MALI_AS_CMD_FLUSH_MEM               0x5U
#define MALI_AS_STATUS_ACTIVE               (1U << 0)
#define MALI_AS_STATUS_ACTIVE_INT           (1U << 1) /* BASE_HW_ISSUE_TURSEHW_2716 */

/* AArch64 4K LPAE MMU Configuration (verbatim from avalon_r49p1) */
#define MALI_AS_TRANSCFG_UNMAPPED           0x0000000000000001ULL
#define MALI_AS_TRANSCFG_AARCH64_4K_NC_SYS  0x0000000042000006ULL /* MODE=6, PTW_WB=2<<24, R_ALLOC=1<<30, SH=0 */
#define MALI_AS_MEMATTR_AARCH64_DEFAULT     0x00084C8D888D8F88ULL
#define MALI_MEMATTR_IDX_IMPL_DEF           0U /* 0x88: WB impl-def */
#define MALI_MEMATTR_IDX_NON_CACHEABLE      5U /* 0x4C: Non-Cacheable */
#define MALI_MEMATTR_IDX_SHARED             6U /* 0x08: Shared coherent */

/* Doorbells Block (+0x80000, 64 KiB stride) */
#define MALI_REG_DOORBELL(n)                (0x80000U + ((uint32_t)(n) * 0x10000U))

/* CSF Firmware v0.3 Binary Format */
#define MALI_CSF_FW_MAGIC                   0xC3F13A6EU
#define MALI_CSF_FW_VER_MAJOR               0U
#define MALI_CSF_FW_VER_MINOR               3U
#define MALI_CSF_FW_HDR_MIN_SIZE            20U

#define MALI_CSF_ENTRY_INTERFACE            0U
#define MALI_CSF_ENTRY_CONFIG               1U
#define MALI_CSF_ENTRY_TRACE_BUFFER         3U
#define MALI_CSF_ENTRY_TIMELINE_META        4U
#define MALI_CSF_ENTRY_BUILD_INFO           6U
#define MALI_CSF_ENTRY_FUNC_CALL_LIST       7U
#define MALI_CSF_ENTRY_CORE_DUMP            9U

#define MALI_CSF_FLAG_READ                  (1U << 0)
#define MALI_CSF_FLAG_WRITE                 (1U << 1)
#define MALI_CSF_FLAG_EXECUTE               (1U << 2)
#define MALI_CSF_FLAG_CACHE_MODE_MASK       (3U << 3)
#define MALI_CSF_FLAG_CACHE_NONE            (0U << 3)
#define MALI_CSF_FLAG_CACHE_CACHED          (1U << 3)
#define MALI_CSF_FLAG_CACHE_UNCACHED_COH    (2U << 3)
#define MALI_CSF_FLAG_CACHE_CACHED_COH      (3U << 3)
#define MALI_CSF_FLAG_PROTECTED             (1U << 5)
#define MALI_CSF_FLAG_SHARED                (1U << 30)
#define MALI_CSF_FLAG_ZERO                  (1U << 31)
#define MALI_CSF_SUPPORTED_FLAGS            (MALI_CSF_FLAG_READ | MALI_CSF_FLAG_WRITE | \
                                             MALI_CSF_FLAG_EXECUTE | MALI_CSF_FLAG_CACHE_MODE_MASK | \
                                             MALI_CSF_FLAG_PROTECTED | MALI_CSF_FLAG_SHARED | \
                                             MALI_CSF_FLAG_ZERO)

/* CSF Global Shared Interface Offsets (inside SHARED section, VA 0x04000000) */
#define MALI_GLB_VERSION                    0x0000U
#define MALI_GLB_FEATURES                   0x0004U
#define MALI_GLB_INPUT_VA                   0x0008U
#define MALI_GLB_OUTPUT_VA                  0x000CU
#define MALI_GLB_GROUP_NUM                  0x0010U
#define MALI_GLB_GROUP_STRIDE               0x0014U
#define MALI_GLB_PRFCNT_SIZE                0x0018U
#define MALI_GLB_INSTR_FEATURES             0x001CU

#define MALI_GLB_IN_REQ                     0x0000U
#define MALI_GLB_IN_ACK_IRQ_MASK            0x0004U
#define MALI_GLB_IN_DB_REQ                  0x0008U
#define MALI_GLB_IN_PROGRESS_TIMER          0x0010U
#define MALI_GLB_IN_PWROFF_TIMER            0x0014U
#define MALI_GLB_IN_ALLOC_EN_LO             0x0018U
#define MALI_GLB_IN_ALLOC_EN_HI             0x001CU
#define MALI_GLB_OUT_ACK                    0x0000U
#define MALI_GLB_OUT_DB_ACK                 0x0008U

#define MALI_GLB_REQ_HALT_MASK              (1U << 0)
#define MALI_GLB_REQ_CFG_PROGRESS_TIMER     (1U << 1)
#define MALI_GLB_REQ_CFG_ALLOC_EN           (1U << 2)
#define MALI_GLB_REQ_CFG_PWROFF_TIMER       (1U << 3)
#define MALI_GLB_REQ_PING_MASK              (1U << 8)

/* MCU AS0 Shared Interface VA Window (mali_kbase_reg_track.h) */
#define MALI_MCU_SHARED_VA_BASE             0x04000000U
#define MALI_MCU_SHARED_VA_END              0x08000000U

/* CSG & CS Capability Tables inside Shared Interface (relative to 0x04000000) */
#define MALI_GROUP_CONTROL_0                0x1000U
#define MALI_GROUP_FEATURES                 0x0000U
#define MALI_GROUP_INPUT_VA                 0x0004U
#define MALI_GROUP_OUTPUT_VA                0x0008U
#define MALI_GROUP_SUSPEND_SIZE             0x000CU
#define MALI_GROUP_PROTM_SUSPEND_SIZE       0x0010U
#define MALI_GROUP_STREAM_NUM               0x0014U
#define MALI_GROUP_STREAM_STRIDE            0x0018U
#define MALI_STREAM_CONTROL_0               0x0040U
#define MALI_STREAM_FEATURES                0x0000U
#define MALI_STREAM_INPUT_VA                0x0004U
#define MALI_STREAM_OUTPUT_VA               0x0008U
/* Mali CSF STREAM_FEATURES[7:0] encodes (work_reg_count - 1) (Linux panthor_fw.h CS_FEATURES_WORK_REGS):
 * live Immortalis-G925 MC16 reports 0x0007107F => 0x7F + 1 = 128 work registers, 16 scoreboards. */
#define MALI_STREAM_FEATURES_WORK_REGS(f)   (((uint32_t)((f) & 0xFFU)) + 1U)
#define MALI_STREAM_FEATURES_SCOREBOARDS(f) ((uint32_t)(((f) >> 8U) & 0xFFU))

/* CSG Input / Output Block Offsets */
#define MALI_CSG_IN_REQ                     0x0000U
#define MALI_CSG_IN_ACK_IRQ_MASK            0x0004U
#define MALI_CSG_IN_DB_REQ                  0x0008U
#define MALI_CSG_IN_IRQ_ACK                 0x000CU
#define MALI_CSG_IN_ALLOW_COMPUTE_LO        0x0020U
#define MALI_CSG_IN_ALLOW_COMPUTE_HI        0x0024U
#define MALI_CSG_IN_ALLOW_FRAGMENT_LO       0x0028U
#define MALI_CSG_IN_ALLOW_FRAGMENT_HI       0x002CU
#define MALI_CSG_IN_ALLOW_OTHER             0x0030U
#define MALI_CSG_IN_EP_REQ_LO               0x0034U
#define MALI_CSG_IN_EP_REQ_HI               0x0038U
#define MALI_CSG_IN_SUSPEND_BUF_LO          0x0040U
#define MALI_CSG_IN_SUSPEND_BUF_HI          0x0044U
#define MALI_CSG_IN_PROTM_SUSPEND_BUF_LO    0x0048U
#define MALI_CSG_IN_PROTM_SUSPEND_BUF_HI    0x004CU
#define MALI_CSG_IN_CONFIG                  0x0050U

#define MALI_CSG_OUT_ACK                    0x0000U
#define MALI_CSG_OUT_DB_ACK                 0x0008U
#define MALI_CSG_OUT_IRQ_REQ                0x000CU

#define MALI_CSG_STATE_MASK                 0x7U
#define MALI_CSG_STATE_TERMINATE            0x0U
#define MALI_CSG_STATE_START                0x1U
#define MALI_CSG_STATE_SUSPEND              0x2U
#define MALI_CSG_STATE_RESUME               0x3U
#define MALI_CSG_REQ_EP_CFG_MASK            (1U << 4)
#define MALI_CSG_REQ_STATUS_UPDATE_MASK     (1U << 5)
#define MALI_CSG_REQ_PROGRESS_TIMER_MASK    (1U << 31)

/* CS Kernel Input / Output Block Offsets */
#define MALI_CS_IN_REQ                      0x0000U
#define MALI_CS_IN_CONFIG                   0x0004U
#define MALI_CS_IN_ACK_IRQ_MASK             0x000CU
#define MALI_CS_IN_BASE_LO                  0x0010U
#define MALI_CS_IN_BASE_HI                  0x0014U
#define MALI_CS_IN_SIZE                     0x0018U
#define MALI_CS_IN_USER_INPUT_LO            0x0030U
#define MALI_CS_IN_USER_INPUT_HI            0x0034U
#define MALI_CS_IN_USER_OUTPUT_LO           0x0038U
#define MALI_CS_IN_USER_OUTPUT_HI           0x003CU

#define MALI_CS_OUT_ACK                     0x0000U
#define MALI_CS_OUT_STATUS_CMD_PTR_LO       0x0040U
#define MALI_CS_OUT_STATUS_CMD_PTR_HI       0x0044U
#define MALI_CS_OUT_STATUS_WAIT             0x0048U
#define MALI_CS_OUT_STATUS_BLOCKED_REASON   0x0060U
#define MALI_CS_OUT_FAULT                   0x0080U
#define MALI_CS_OUT_FATAL                   0x0084U
#define MALI_CS_OUT_FAULT_INFO_LO           0x0088U
#define MALI_CS_OUT_FAULT_INFO_HI           0x008CU
#define MALI_CS_OUT_FATAL_INFO_LO           0x0090U
#define MALI_CS_OUT_FATAL_INFO_HI           0x0094U

#define MALI_CS_STATE_MASK                  0x7U
#define MALI_CS_STATE_STOP                  0x0U
#define MALI_CS_STATE_START                 0x1U
#define MALI_CS_REQ_IDLE_EMPTY_MASK         (1U << 10)
#define MALI_CS_REQ_TILER_OOM_MASK          (1U << 26)
#define MALI_CS_REQ_FATAL_MASK              (1U << 30)
#define MALI_CS_REQ_FAULT_MASK              (1U << 31)

/* CS User I/O Pages */
#define MALI_CS_USER_INSERT_LO              0x0000U
#define MALI_CS_USER_INSERT_HI              0x0004U
#define MALI_CS_USER_EXTRACT_INIT_LO        0x0008U
#define MALI_CS_USER_EXTRACT_INIT_HI        0x000CU
#define MALI_CS_USER_EXTRACT_LO             0x0000U
#define MALI_CS_USER_EXTRACT_HI             0x0004U
#define MALI_CS_USER_ACTIVE                 0x0008U

/* Mali Arch v13 CSF 64-bit Instruction Opcodes (verified from Mesa v13.xml) */
#define MALI_CS_OP_NOP                      0U
#define MALI_CS_OP_MOVE48                   1U
#define MALI_CS_OP_MOVE32                   2U
#define MALI_CS_OP_WAIT                     3U
#define MALI_CS_OP_LOAD_MULTIPLE            20U
#define MALI_CS_OP_STORE_MULTIPLE           21U
#define MALI_CS_OP_CALL                     32U
#define MALI_CS_OP_FLUSH_CACHE2             36U
#define MALI_CS_OP_SYNC_ADD32               37U
#define MALI_CS_OP_SYNC_SET32               38U
#define MALI_CS_OP_SYNC_WAIT32              39U
#define MALI_CS_OP_SYNC_ADD64               51U
#define MALI_CS_OP_SYNC_SET64               52U

#define MALI_CS_FLUSH_MODE_NONE             0U
#define MALI_CS_FLUSH_MODE_CLEAN            1U
#define MALI_CS_FLUSH_MODE_INVALIDATE       2U
#define MALI_CS_FLUSH_MODE_CLEAN_AND_INV    3U

#define MALI_CS_SYNC_SCOPE_SYSTEM           0U
#define MALI_CS_SYNC_SCOPE_CSG              2U

/* Mali CSF Tiler Heap Hardware Format (avalon_r49p1 mali_kbase_csf_tiler_heap_def.h) */
#define MALI_TILER_HEAP_CTX_SIZE            32U
#define MALI_TILER_HEAP_CTX_ALIGN           64U
#define MALI_TILER_HEAP_CHUNK_HDR_SIZE      64U
#define MALI_TILER_HEAP_CHUNK_MIN_SIZE      (128U * 1024U)
#define MALI_TILER_HEAP_CHUNK_MAX_SIZE      (8U * 1024U * 1024U)
#define MALI_TILER_HEAP_MAX_CHUNKS          64U

#endif /* XRING_MALI_CSF_REGS_H */
