/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringSensorCore.h — Pure C11 Freestanding Core for XRING O1 (O81A / violin)
 *
 * Clean-room implementation grounded in live O81A FDT /proc/iomem and 24A446 IOHIDEventDriver:
 *   - Strict NS-EL1 MMIO & PMIC SPMI security fence validators (hard-rejects TZ/red-line addresses)
 *   - LPIS_IPC_NS (ARM PL320 VC 0x40/0x42) & SHUB_NS_DDR (0x55AA SHM ring) packet codec
 *   - O81A BMI3XY [02 04 05] / QMC6308 [01 03 05] 1-based orthogonal axis remapper
 *   - iPadOS 4-way orientation FSM with shock rejection, angular hysteresis, dwell debounce, & tilt solver
 *   - ALS lux log-domain EWMA + asymmetric hysteresis + AppleARMBacklight Q16.16 brightness-nits curve
 *   - 24A446 IOHIDEventDriver-verified USB HID Sensor (0x20) + 0xFF0C/0x03 descriptors & report encoders
 *   - Freestanding single-line CR/LF-free COM4 diag.sensors formatter & 16-case deterministic selftest
 *
 * Zero libc / zero floating-point / zero external symbols (-ffreestanding -nostdlib nm -u == empty).
 */
#ifndef XRING_SENSOR_CORE_H
#define XRING_SENSOR_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Verified XRING O1 (O81A) Hardware Addresses & NS Fence Boundaries
 * ========================================================================= */

#define XRING_LPIS_CRG_BASE            0xE0020000ULL
#define XRING_LPIS_CRG_NS_LIMIT        0x00000800U /* >= 0x800 traps ESR=0x96000010 */
#define XRING_LPIS_CRG_CLKGT2_W1S      0x00000010U
#define XRING_LPIS_CRG_RST2_W1S        0x00000020U
#define XRING_LPIS_CRG_RST2_RO         0x00000028U

#define XRING_LPIS_ACTRL_BASE             0xE1508000ULL
#define XRING_LPIS_ACTRL_NS_LIMIT         0x00000800U
#define XRING_LPIS_ACTRL_SH_DFX_DOT       0x00000080U
#define XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS 0x00000080U /* shub_boot_core.c:48 bit 29 ready */
#define XRING_LPIS_ACTRL_SH_DFX_DUMP      0x00000084U
#define XRING_LPIS_ACTRL_SH_STATUS        0x00000088U
#define XRING_LPIS_ACTRL_SH_AOC_ON        0x000007C4U

#define XRING_SH_SYS_STATUS_READY_BIT     29U
#define XRING_SH_SYS_STATUS_READY_MASK    (1U << XRING_SH_SYS_STATUS_READY_BIT)
#define XRING_SH_BOOT_APP_INIT_END        0x0000CB12U /* shub_boot_core.c:24 BOARD_APP_INIT_END */
#define XRING_SH_SWITCH_ON                0x0000AB34U
#define XRING_SH_RECOVERY_SHIFT           24U         /* sensorhub_dfx.h:51 */
#define XRING_SH_BOOT_MSG_MASK            0x0000FFFFU /* sensorhub_dfx.h:52 */
#define XRING_SH_FLAG_ALL_READY           0x00000001U
#define XRING_SH_FLAG_RESET_POWER_DOWN    0x00000010U
#define XRING_SH_AOC_ON_BMRW_STEP1        0x00020000U /* aoc_power_sync_reg_reset (shub_boot.ko) */
#define XRING_SH_AOC_ON_BMRW_STEP2        0x00040000U

#define XRING_LPIS_IPC_NS_BASE            0xE1509000ULL
#define XRING_LPIS_IPC_NS_SIZE            0x00001000U
#define XRING_PERI_IPC0_NS_BASE           0xEC011000ULL
#define XRING_PERI_IPC0_NS_SIZE           0x00001000U
#define XRING_PL320_PERIPHID              0x00041320U
#define XRING_PL320_PERIPHID0_OFF         0x00000FE0U
#define XRING_PL320_MBOX_COUNT            24U         /* ipc_resource.h AO_NS: 7+10+4+2+1 = 24 */
#define XRING_PL320_MBOX_STRIDE           0x00000040U
#define XRING_PL320_MMIS_BASE             0x00000800U /* ipc_reg.h:47 IPCMMIS(irq)=irq*8+0x800 */
#define XRING_PL320_MRIS_BASE             0x00000804U /* ipc_reg.h:48 IPCMRIS(irq)=irq*8+0x804 */
#define XRING_PL320_CFG_STAT              0x00000900U /* ipc_reg.h:50 IPCM_CFG_STAT */
#define XRING_PL320_DR_NEW_BASE           0x00000A00U /* ipc_reg.h:52 IPCMxDR_NEW(m,dr)=m*0x20+dr*4+0xA00 */
#define XRING_PL320_DR_NEW_STRIDE         0x00000020U
#define XRING_PL320_DR_RAW_WORDS          7U
#define XRING_PL320_DR_NEW_WORDS          8U
#define XRING_PL320_TOTAL_WORDS           (XRING_PL320_DR_RAW_WORDS + XRING_PL320_DR_NEW_WORDS)

#define XRING_PL320_REG_SOURCE            0x00U
#define XRING_PL320_REG_DSET              0x04U
#define XRING_PL320_REG_DCLEAR            0x08U
#define XRING_PL320_REG_DSTATUS           0x0CU
#define XRING_PL320_REG_MODE              0x10U
#define XRING_PL320_REG_MSET              0x14U
#define XRING_PL320_REG_MCLEAR            0x18U
#define XRING_PL320_REG_MSTATUS           0x1CU
#define XRING_PL320_REG_SEND              0x20U
#define XRING_PL320_REG_DR0               0x24U

/* Verified O81A LPIS_IPC_NS & PERI_IPC0_NS Virtual Channels (running-fdt.dts:18754-18960) */
#define XRING_SHUB_IPC_VC_DATA            0x40U /* LPIS_IPC_NS: tx=0, dst=7, rx=7, src=0, fast_ack=1, com=1 */
#define XRING_SHUB_IPC_VC_DEFAULT         0x42U /* LPIS_IPC_NS: tx=0, dst=7, rx=9, src=2, fast_ack=0, com=1 */
#define XRING_SHUB_IPC_VC_LPCTRL          0x04U /* PERI_IPC0_NS: tx=4, dst=18, rx=12, src=1 */

/* Verified O81A SHUB DDR Layout (sensorhub_ddr_layout.h) */
#define XRING_SHUB_SEC_DDR_BASE        0x43E80000ULL /* TZ-ONLY: NEVER TOUCH */
#define XRING_SHUB_NS_DDR_LOG          0x45000000ULL /* 1 MiB (0xFFFF0 ring + 16 B tail hdr) */
#define XRING_SHUB_NS_DDR_LOG_SIZE     0x00100000U   /* 1 MiB */
#define XRING_SHUB_LOG_RING_BYTES      0x000FFFF0U   /* 1,048,560 B circular ASCII log ring (shub_log_daemon) */
#define XRING_SHUB_LOG_RD_PTR_ADDR     0x450FFFF0ULL /* sensorhub_dfx.h:41 SH_LOG_HEAD_WR_OFFSET */
#define XRING_SHUB_LOG_HEAD_ADDR       0x450FFFF0ULL /* +0: u32 wr_ptr (NuttX), +4: u32 rd_ptr (AP) */
#define XRING_SHUB_LOG_HDR_WR_OFF      0U
#define XRING_SHUB_LOG_HDR_RD_OFF      4U
#define XRING_SHUB_LOG_HDR_BYTES       8U
#define XRING_SHUB_NS_DDR_DUMP         0x45100000ULL /* 2 MiB */
#define XRING_SHUB_NS_DDR_DTS          0x45300000ULL /* 64 KiB */
#define XRING_SHUB_NS_DDR_IPC_AP2SH    0x45310000ULL /* 192 KiB */
#define XRING_SHUB_NS_DDR_IPC_SH2AP    0x45340000ULL /* 256 KiB */
#define XRING_SHUB_NS_DDR_SDC          0x45380000ULL /* 1 MiB */
#define XRING_SHUB_NS_DDR_BASE         0x45000000ULL
#define XRING_SHUB_NS_DDR_END          0x45480000ULL

#define XRING_FIRQ_BASE                0xE0804000ULL
#define XRING_FIRQ_SIZE                0x00001000U
#define XRING_SPI10_TZPC_BASE          0xE080C000ULL /* TZPC_SHUB_SPI10_CASE: FORBIDDEN */

#define XRING_I2C4_BASE                0xEC104000ULL
#define XRING_I2C4_SIZE                0x00001000U
#define XRING_PERI_CRG_I2C4_BIT        4U
#define XRING_SC96231_I2C_ADDR         0x38U /* Focus Pen wireless dock charger */
#define XRING_CS40L26_DISABLED_ADDR    0x43U /* status="disable" on O81A: NEVER PROBE */

/* Verified PMIC NS SPMI (< 0x2000) vs Secure (>= 0x2000) + SPMI Ch1 Controller */
#define XRING_SPMI_BASE                0xE0001000ULL
#define XRING_SPMI_SIZE                0x00002000U
#define XRING_SPMI_CH1_DATA0           0x01A0U /* BURST1_DATA0 (RDATA0 & WDATA0) */
#define XRING_SPMI_CH1_CMD             0x01B0U /* BURST1_ENTRY (CMD & STATUS) */
#define XRING_SPMI_CMD_EN              (1U << 31)
#define XRING_SPMI_TRANS_FAIL          (1U << 30)
#define XRING_SPMI_TRANS_DONE          (1U << 29)
#define XRING_SPMI_SLAVEID_SHIFT       24U
#define XRING_SPMI_SLAVEADDR_SHIFT     8U
#define XRING_SPMI_OPC_EXT_WRITEL      0x30U
#define XRING_SPMI_OPC_EXT_READL       0x38U
#define XRING_PMIC_MAIN_USID           0x0FU

#define XRING_PMIC_NS_LIMIT            0x2000U
#define XRING_PMIC_PWR_SW_EN_BIT       0x01U /* SW_*_PWR_EN write enable */
#define XRING_PMIC_PWR_VR_EN_BIT       0x80U /* VR_*_EN hardware readback */
#define XRING_PMIC_RTC_TIME_0_REG      0x0228U
#define XRING_PMIC_RTC_RELOAD_EN_REG   0x0230U
#define XRING_PMIC_RTC_CNT_EN_REG      0x0244U
#define XRING_PMIC_AUXADC_START_REG    0x0400U
#define XRING_PMIC_AUXADC_DATAL_REG    0x0403U
#define XRING_PMIC_AUXADC_DONE_REG     0x040BU
#define XRING_PMIC_LLDO3_PWR_REG       0x0A00U /* XR_REGL_UNSEC: 1.20 V (power-id 0x12) */
#define XRING_PMIC_LLDO3_VSET_REG      0x0A03U
#define XRING_PMIC_LLDO3_VSET_MASK     0x7FU
#define XRING_PMIC_LLDO3_VSET_1V2      0x46U   /* (1200 - 540)/10 + 4 = 70 */
#define XRING_PMIC_MLDO4_PWR_REG       0x0A10U /* XR_REGL_UNSEC: 1.80 V (power-id 0x18) */
#define XRING_PMIC_MLDO4_VSET_REG      0x0A13U
#define XRING_PMIC_MLDO4_VSET_MASK     0x1FU
#define XRING_PMIC_MLDO4_VSET_1V8      0x0FU   /* (1800 - 1650)/10 = 15 */
#define XRING_PMIC_HLDO6_PWR_REG       0x0A34U /* XR_REGL_UNSEC: 3.30 V (power-id 0x22) */
#define XRING_PMIC_HLDO6_VSET_REG      0x0A37U
#define XRING_PMIC_HLDO6_VSET_MASK     0x1FU
#define XRING_PMIC_HLDO6_VSET_3V3      0x18U   /* (3300 - 2700)/25 = 24 */
#define XRING_PMIC_MLDO5_FORBIDDEN_REG 0x246BU /* SECURE: HARD RED LINE */

/* O81A Board Mounting Orientations (running-fdt.dts:21614,21644)
 * 1-based signed axis encoding: {1:+X, 2:-X, 3:+Y, 4:-Y, 5:+Z, 6:-Z} */
#define XRING_O81A_AMG1_ORIENTATION    { 2U, 4U, 5U } /* (-X, -Y, +Z), det=+1 */
#define XRING_O81A_MAG1_ORIENTATION    { 1U, 3U, 5U } /* (+X, +Y, +Z), det=+1 */

/* SHUB IPC Tags & Commands (platform/O1/ipc_{tags,cmds}_sh_ap.h + A17 shub_boot.ko) */
#define XRING_SH_TAG_PM_AP_SR          1U
#define XRING_SH_TAG_DFX               2U
#define XRING_SH_TAG_WKUP_SH_TEST      4U
#define XRING_SH_TAG_SENSOR_FRAMEWORK  5U
#define XRING_SH_TAG_REGULATOR         6U
#define XRING_SH_TAG_TIME_SYNC         8U
#define XRING_SH_TAG_HALL              12U
#define XRING_SH_TAG_PM_SCREEN_EVENT   18U
#define XRING_SH_TAG_SENSOR_PROBE      0x13U /* 19: A17 shub_sensor.ko dl_ipc_recv_cb (14 B probe bitmap) */
#define XRING_SH_TAG_A17_BOOT_PROBE    0x17U /* 23: Android 17 shub_boot.ko shub_boot_probe */

#define XRING_SH_CMD_PM_AP_SR_ON       1U
#define XRING_SH_CMD_PM_AP_SR_OFF      2U
#define XRING_SH_CMD_PM_SCREEN_ON      3U
#define XRING_SH_CMD_PM_SCREEN_OFF     4U
#define XRING_SH_CMD_DFX_RECOVERY      1U
#define XRING_SH_CMD_DFX_LOGSAVE       2U
#define XRING_SH_CMD_DFX_LOGFLUSH      3U    /* ipc_cmds_sh_ap.h:25 flush NuttX SRAM logs to 0x45000000 */
#define XRING_SH_CMD_WKUP_SH_TEST      2U
#define XRING_SH_CMD_BOOT_STATE        1U
#define XRING_SH_CMD_TIME_UPDATE       1U
#define XRING_SH_CMD_HALL_EVENT        1U
#define XRING_SH_CMD_REGULATOR_REQ     1U
#define XRING_SH_CMD_REGULATOR_ACK     2U
#define XRING_SH_CMD_A17_BOOT_PROBE    0x05U /* Android 17 shub_boot.ko VC 0x42 trigger */

/* LPCTRL IPC Tags & Commands (platform/O1/ipc_tags_lpctrl_ap.h & ipc_cmds_lpctrl_ap.h) */
#define XRING_LP_TAG_SH_RST            1U
#define XRING_LP_CMD_SH_RST            1U
#define XRING_LP_CMD_SH_LOG            2U

/* Exact ipc_protocol.h & ipc_protocol_sh.h wire constants */
#define XRING_IPC_PKT_TYPE_SHORT       0U
#define XRING_IPC_PKT_TYPE_LONG        1U
#define XRING_IPC_PKT_TYPE_SHM         2U
#define XRING_IPC_PKT_TYPE_FIXED_SHM   3U

#define XRING_IPC_PKT_HDR_BYTES        8U
#define XRING_IPC_MAX_PKT_BYTES        60U
#define XRING_IPC_MAX_PAYLOAD_BYTES    (XRING_IPC_MAX_PKT_BYTES - XRING_IPC_PKT_HDR_BYTES)

#define XRING_SHUB_SHM_AP2SH_SIZE      0x30000U /* 192 KiB */
#define XRING_SHUB_SHM_SH2AP_SIZE      0x40000U /* 256 KiB */
#define XRING_SHUB_SHM_MAGIC           0x55AAU  /* 15-bit magic field in struct ipc_shm */
#define XRING_SHUB_SHM_PKT_BYTES       16U      /* sizeof(struct ipc_shm_pkt) */
#define XRING_SHUB_SHM_HDR_BYTES       4U       /* sizeof(struct ipc_shm) */
#define XRING_SHUB_SHM_MAX_PAYLOAD     (65536U - XRING_SHUB_SHM_HDR_BYTES)

/* 24A446 IOHIDEventDriver Sensor Report IDs & Exact Lengths */
#define XRING_HID_RPT_ID_ACCEL         1U
#define XRING_HID_RPT_ID_GYRO          2U
#define XRING_HID_RPT_ID_ORIENT        3U
#define XRING_HID_RPT_ID_MAG           4U
#define XRING_HID_RPT_ID_ALS           5U
#define XRING_HID_RPT_ID_TEMP          6U
#define XRING_HID_RPT_ID_VENDOR_PING   8U

#define XRING_HID_ACCEL_REPORT_BYTES   7U
#define XRING_HID_GYRO_REPORT_BYTES    7U
#define XRING_HID_ORIENT_REPORT_BYTES  7U
#define XRING_HID_MAG_REPORT_BYTES     7U
#define XRING_HID_ALS_REPORT_BYTES     5U
#define XRING_HID_TEMP_REPORT_BYTES    3U

#define XRING_SENSORS_SELFTEST_COUNT   16U

/* =========================================================================
 * 2. Strict NS-EL1 Security & Hardware Fence Validators
 * ========================================================================= */

static inline bool xring_sensor_range_within(uint64_t addr, uint32_t size,
                                             uint64_t base, uint64_t limit)
{
    if (size == 0U || addr < base) {
        return false;
    }
    if (addr > UINT64_MAX - (uint64_t)size) {
        return false;
    }
    return (addr + (uint64_t)size) <= limit;
}

/* Strict ARMv9.2 memory-type separation:
 *   - xring_sensor_dev_mmio_is_ns_safe(): Device-nGnRnE MMIO registers ONLY (excludes DRAM!)
 *   - xring_sensor_dram_is_ns_safe():     Normal WB DRAM (SHUB_NS_DDR) ONLY (excludes MMIO!)
 *   - xring_sensor_mmio_is_ns_safe():     Union of allowed NS-EL1 windows */
static inline bool xring_sensor_dev_mmio_is_ns_safe(uint64_t phys_addr, uint32_t size)
{
    if (size == 0U) {
        return false;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_LPIS_CRG_BASE,
                                  XRING_LPIS_CRG_BASE + XRING_LPIS_CRG_NS_LIMIT)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_LPIS_ACTRL_BASE,
                                  XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_NS_LIMIT)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_LPIS_IPC_NS_BASE,
                                  XRING_LPIS_IPC_NS_BASE + XRING_LPIS_IPC_NS_SIZE)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_PERI_IPC0_NS_BASE,
                                  XRING_PERI_IPC0_NS_BASE + XRING_PERI_IPC0_NS_SIZE)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_FIRQ_BASE,
                                  XRING_FIRQ_BASE + XRING_FIRQ_SIZE)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_SPMI_BASE,
                                  XRING_SPMI_BASE + XRING_SPMI_SIZE)) {
        return true;
    }
    if (xring_sensor_range_within(phys_addr, size,
                                  XRING_I2C4_BASE,
                                  XRING_I2C4_BASE + XRING_I2C4_SIZE)) {
        return true;
    }
    return false;
}

static inline bool xring_sensor_dram_is_ns_safe(uint64_t phys_addr, uint32_t size)
{
    return xring_sensor_range_within(phys_addr, size,
                                     XRING_SHUB_NS_DDR_BASE,
                                     XRING_SHUB_NS_DDR_END);
}

static inline bool xring_sensor_mmio_is_ns_safe(uint64_t phys_addr, uint32_t size)
{
    return xring_sensor_dev_mmio_is_ns_safe(phys_addr, size) ||
           xring_sensor_dram_is_ns_safe(phys_addr, size);
}

static inline bool xring_sensor_pmic_is_ns_safe(uint32_t reg_offset)
{
    return reg_offset < XRING_PMIC_NS_LIMIT;
}

static inline bool xring_sensor_i2c4_addr_is_allowed(uint8_t addr)
{
    /* Only SC96231@0x38 is enabled for pen dock; CS40L26@0x43 is disabled on O81A. */
    return addr == XRING_SC96231_I2C_ADDR;
}

static inline uint32_t xring_pl320_mbox_reg_offset(uint8_t mbox, uint32_t reg_off)
{
    if (mbox >= XRING_PL320_MBOX_COUNT || reg_off >= XRING_PL320_MBOX_STRIDE ||
        (reg_off & 0x3U) != 0U) {
        return UINT32_MAX;
    }
    return ((uint32_t)mbox * XRING_PL320_MBOX_STRIDE) + reg_off;
}

static inline uint32_t xring_pl320_dr_new_offset(uint8_t mbox, uint8_t word_idx)
{
    if (mbox >= XRING_PL320_MBOX_COUNT || word_idx >= XRING_PL320_DR_NEW_WORDS) {
        return UINT32_MAX;
    }
    /* Exact ipc_reg.h:52: IPCMxDR_NEW(m, dr) = ((m) * 0x20) + ((dr) * 4) + 0x0a00 */
    return XRING_PL320_DR_NEW_BASE + ((uint32_t)mbox * XRING_PL320_DR_NEW_STRIDE) +
           ((uint32_t)word_idx * 4U);
}

/* =========================================================================
 * 3. PL320 LPIS_IPC_NS & SHUB_NS_DDR (ipc_protocol.h / ipc_protocol_sh.h)
 * ========================================================================= */

/* Exact wire layout of struct ipc_pkt_header (platform/O1/ipc_protocol.h):
 *   [0]    seqid    (u8)
 *   [1]    control  (subid:4 | end:1<<4 | resp:1<<5 | type:2<<6)
 *   [2..3] tag      (u16 LE)
 *   [4]    cmd      (u8)
 *   [5]    rsvd     (u8)
 *   [6..7] data_len (u16 LE) */
typedef struct {
    uint8_t  seqid;
    uint8_t  control;
    uint16_t tag;
    uint8_t  cmd;
    uint8_t  rsvd;
    uint16_t data_len;
} xring_ipc_pkt_hdr_t;

static inline uint8_t xring_ipc_make_control(uint8_t subid, bool end, bool resp, uint8_t type)
{
    return (uint8_t)((subid & 0x0FU) |
                     ((end ? 1U : 0U) << 4U) |
                     ((resp ? 1U : 0U) << 5U) |
                     ((type & 0x03U) << 6U));
}

/* Exact wire layout of struct ipc_shm_pkt (16 B) & struct ipc_shm (4 B) (ipc_protocol_sh.h):
 *   ipc_shm_pkt: [0..7] ipc_pkt_header, [8..11] shm_addr_offset (u32 LE), [12..15] shm_len (u32 LE)
 *   ipc_shm:     [0..1] (bf:1 | magic:15<<1) (u16 LE, magic==0x55AA), [2..3] data_len (u16 LE) */
typedef struct {
    xring_ipc_pkt_hdr_t header;
    uint32_t            shm_addr_offset;
    uint32_t            shm_len;
} xring_ipc_shm_pkt_t;

typedef struct {
    uint8_t  bf;
    uint16_t magic;
    uint16_t data_len;
} xring_shub_shm_hdr_t;

static inline int xring_ipc_encode_pkt(uint8_t *out, size_t out_cap,
                                       const xring_ipc_pkt_hdr_t *hdr,
                                       const uint8_t *payload, size_t payload_len,
                                       size_t *out_len)
{
    if (out == NULL || hdr == NULL || out_len == NULL) {
        return -1;
    }
    if (payload_len > XRING_IPC_MAX_PAYLOAD_BYTES) {
        return -2;
    }
    if (payload_len > 0U && payload == NULL) {
        return -3;
    }
    size_t total = XRING_IPC_PKT_HDR_BYTES + payload_len;
    if (out_cap < total) {
        return -4;
    }
    uint16_t dl = (uint16_t)payload_len;
    out[0] = hdr->seqid;
    out[1] = hdr->control;
    out[2] = (uint8_t)(hdr->tag & 0xFFU);
    out[3] = (uint8_t)((hdr->tag >> 8U) & 0xFFU);
    out[4] = hdr->cmd;
    out[5] = hdr->rsvd;
    out[6] = (uint8_t)(dl & 0xFFU);
    out[7] = (uint8_t)((dl >> 8U) & 0xFFU);
    for (size_t i = 0U; i < payload_len; ++i) {
        out[XRING_IPC_PKT_HDR_BYTES + i] = payload[i];
    }
    *out_len = total;
    return 0;
}

static inline int xring_ipc_decode_pkt(const uint8_t *in, size_t in_len,
                                       xring_ipc_pkt_hdr_t *hdr_out,
                                       const uint8_t **payload_out,
                                       size_t *payload_len_out)
{
    if (in == NULL || hdr_out == NULL || payload_out == NULL || payload_len_out == NULL) {
        return -1;
    }
    if (in_len < XRING_IPC_PKT_HDR_BYTES || in_len > XRING_IPC_MAX_PKT_BYTES) {
        return -2;
    }
    uint16_t dl = (uint16_t)((uint16_t)in[6] | ((uint16_t)in[7] << 8U));
    if (dl > XRING_IPC_MAX_PAYLOAD_BYTES ||
        (size_t)dl + XRING_IPC_PKT_HDR_BYTES > in_len) {
        return -3;
    }
    hdr_out->seqid    = in[0];
    hdr_out->control  = in[1];
    hdr_out->tag      = (uint16_t)((uint16_t)in[2] | ((uint16_t)in[3] << 8U));
    hdr_out->cmd      = in[4];
    hdr_out->rsvd     = in[5];
    hdr_out->data_len = dl;
    *payload_out      = in + XRING_IPC_PKT_HDR_BYTES;
    *payload_len_out  = (size_t)dl;
    return 0;
}

static inline int xring_ipc_encode_shm_pkt(uint8_t *out, size_t out_cap,
                                           uint8_t seqid, uint16_t tag, uint8_t cmd,
                                           bool need_resp, uint32_t shm_offset,
                                           uint32_t shm_len, uint32_t window_size)
{
    if (out == NULL || out_cap < XRING_SHUB_SHM_PKT_BYTES) {
        return -1;
    }
    if (shm_len == 0U || shm_offset > window_size || shm_len > window_size - shm_offset) {
        return -2;
    }
    xring_ipc_pkt_hdr_t hdr = {
        .seqid    = seqid,
        .control  = xring_ipc_make_control(0U, true, need_resp, XRING_IPC_PKT_TYPE_SHM),
        .tag      = tag,
        .cmd      = cmd,
        .rsvd     = 0U,
        .data_len = 8U
    };
    uint8_t body[8];
    body[0] = (uint8_t)(shm_offset & 0xFFU);
    body[1] = (uint8_t)((shm_offset >> 8U) & 0xFFU);
    body[2] = (uint8_t)((shm_offset >> 16U) & 0xFFU);
    body[3] = (uint8_t)((shm_offset >> 24U) & 0xFFU);
    body[4] = (uint8_t)(shm_len & 0xFFU);
    body[5] = (uint8_t)((shm_len >> 8U) & 0xFFU);
    body[6] = (uint8_t)((shm_len >> 16U) & 0xFFU);
    body[7] = (uint8_t)((shm_len >> 24U) & 0xFFU);
    size_t written = 0U;
    return xring_ipc_encode_pkt(out, out_cap, &hdr, body, sizeof(body), &written);
}

static inline int xring_ipc_decode_shm_pkt(const uint8_t *in, size_t in_len,
                                           uint32_t window_size,
                                           xring_ipc_shm_pkt_t *out)
{
    if (in == NULL || out == NULL || in_len < XRING_SHUB_SHM_PKT_BYTES) {
        return -1;
    }
    const uint8_t *pl = NULL;
    size_t pl_len = 0U;
    if (xring_ipc_decode_pkt(in, in_len, &out->header, &pl, &pl_len) != 0) {
        return -2;
    }
    uint8_t ptype = (uint8_t)((out->header.control >> 6U) & 0x03U);
    if (ptype != XRING_IPC_PKT_TYPE_SHM || pl_len != 8U) {
        return -3;
    }
    uint32_t off = (uint32_t)pl[0] | ((uint32_t)pl[1] << 8U) |
                   ((uint32_t)pl[2] << 16U) | ((uint32_t)pl[3] << 24U);
    uint32_t sln = (uint32_t)pl[4] | ((uint32_t)pl[5] << 8U) |
                   ((uint32_t)pl[6] << 16U) | ((uint32_t)pl[7] << 24U);
    if (sln == 0U || off > window_size || sln > window_size - off) {
        return -4;
    }
    out->shm_addr_offset = off;
    out->shm_len         = sln;
    return 0;
}

static inline int xring_shub_shm_encode(uint8_t *out, size_t out_cap,
                                        uint8_t bf,
                                        const uint8_t *payload, size_t payload_len,
                                        size_t *out_len)
{
    if (out == NULL || out_len == NULL) {
        return -1;
    }
    if (payload_len > XRING_SHUB_SHM_MAX_PAYLOAD) {
        return -2;
    }
    if (payload_len > 0U && payload == NULL) {
        return -3;
    }
    size_t total = XRING_SHUB_SHM_HDR_BYTES + payload_len;
    if (out_cap < total) {
        return -4;
    }
    /* struct ipc_shm: uint16_t bf:1; uint16_t magic:15; uint16_t data_len; */
    uint16_t w0 = (uint16_t)(((XRING_SHUB_SHM_MAGIC & 0x7FFFU) << 1U) | (bf & 0x1U));
    uint16_t dl = (uint16_t)payload_len;
    out[0] = (uint8_t)(w0 & 0xFFU);
    out[1] = (uint8_t)((w0 >> 8U) & 0xFFU);
    out[2] = (uint8_t)(dl & 0xFFU);
    out[3] = (uint8_t)((dl >> 8U) & 0xFFU);
    for (size_t i = 0U; i < payload_len; ++i) {
        out[XRING_SHUB_SHM_HDR_BYTES + i] = payload[i];
    }
    *out_len = total;
    return 0;
}

static inline int xring_shub_shm_decode(const uint8_t *in, size_t in_len,
                                        xring_shub_shm_hdr_t *hdr_out,
                                        const uint8_t **payload_out,
                                        size_t *payload_len_out)
{
    if (in == NULL || hdr_out == NULL || payload_out == NULL || payload_len_out == NULL) {
        return -1;
    }
    if (in_len < XRING_SHUB_SHM_HDR_BYTES) {
        return -2;
    }
    uint16_t w0    = (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8U));
    uint8_t  bf    = (uint8_t)(w0 & 0x1U);
    uint16_t magic = (uint16_t)((w0 >> 1U) & 0x7FFFU);
    if (magic != (XRING_SHUB_SHM_MAGIC & 0x7FFFU)) {
        return -3;
    }
    uint16_t plen = (uint16_t)((uint16_t)in[2] | ((uint16_t)in[3] << 8U));
    if (plen > XRING_SHUB_SHM_MAX_PAYLOAD ||
        (size_t)plen + XRING_SHUB_SHM_HDR_BYTES > in_len) {
        return -4;
    }
    hdr_out->bf       = bf;
    hdr_out->magic    = magic;
    hdr_out->data_len = plen;
    *payload_out      = in + XRING_SHUB_SHM_HDR_BYTES;
    *payload_len_out  = (size_t)plen;
    return 0;
}

/* =========================================================================
 * 4. O81A Axis Remap, Integer Tilt Solver & iPadOS Orientation FSM
 * ========================================================================= */

typedef enum {
    XRING_ORIENT_UNKNOWN              = 0,
    XRING_ORIENT_PORTRAIT             = 1,
    XRING_ORIENT_PORTRAIT_UPSIDE_DOWN = 2,
    XRING_ORIENT_LANDSCAPE_LEFT       = 3,
    XRING_ORIENT_LANDSCAPE_RIGHT      = 4,
    XRING_ORIENT_FACE_UP              = 5,
    XRING_ORIENT_FACE_DOWN            = 6
} xring_sensor_orientation_t;

static inline int xring_sensor_remap_axes(const int32_t raw[3],
                                          const uint8_t orient[3],
                                          int32_t out[3])
{
    if (raw == NULL || orient == NULL || out == NULL) {
        return -1;
    }
    uint8_t used_mask = 0U;
    int32_t tmp[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; ++i) {
        uint8_t code = orient[i];
        if (code < 1U || code > 6U) {
            return -2;
        }
        uint8_t axis = (uint8_t)((code - 1U) / 2U); /* 0=X, 1=Y, 2=Z */
        uint8_t bit  = (uint8_t)(1U << axis);
        if ((used_mask & bit) != 0U) {
            return -3; /* singular / duplicate axis */
        }
        used_mask |= bit;
        bool neg = (((code - 1U) & 1U) != 0U);
        int64_t v = (int64_t)raw[axis];
        if (neg) {
            v = -v;
        }
        if (v > (int64_t)INT32_MAX) v = (int64_t)INT32_MAX;
        if (v < (int64_t)INT32_MIN) v = (int64_t)INT32_MIN;
        tmp[i] = (int32_t)v;
    }
    if (used_mask != 0x07U) {
        return -4;
    }
    out[0] = tmp[0];
    out[1] = tmp[1];
    out[2] = tmp[2];
    return 0;
}

static inline int32_t xring_sensor_iabs32(int32_t v)
{
    int64_t w = (int64_t)v;
    if (w < 0) w = -w;
    if (w > (int64_t)INT32_MAX) w = (int64_t)INT32_MAX;
    return (int32_t)w;
}

static inline uint32_t xring_sensor_isqrt64(uint64_t n)
{
    uint64_t x = n;
    uint64_t res = 0ULL;
    uint64_t bit = 1ULL << 62U;
    while (bit > x) {
        bit >>= 2U;
    }
    while (bit != 0ULL) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1U) + bit;
        } else {
            res >>= 1U;
        }
        bit >>= 2U;
    }
    return (uint32_t)res;
}

/* Pure integer atan2 in tenths of a degree ([-1800, +1800]), max error < 0.25 deg */
static inline int16_t xring_sensor_atan2_ddeg(int32_t y, int32_t x)
{
    if (x == 0 && y == 0) {
        return 0;
    }
    int64_t ax = (x < 0) ? -(int64_t)x : (int64_t)x;
    int64_t ay = (y < 0) ? -(int64_t)y : (int64_t)y;
    int64_t angle = 0;

    if (ax >= ay) {
        int64_t r = (ay * 10000LL) / ax; /* 0..10000 */
        angle = (r * (450LL * 10000LL + 156LL * (10000LL - r))) / 100000000LL;
    } else {
        int64_t r = (ax * 10000LL) / ay;
        int64_t sub = (r * (450LL * 10000LL + 156LL * (10000LL - r))) / 100000000LL;
        angle = 900LL - sub;
    }

    if (x < 0) {
        angle = 1800LL - angle;
    }
    if (y < 0) {
        angle = -angle;
    }
    if (angle > 1800LL) angle = 1800LL;
    if (angle < -1800LL) angle = -1800LL;
    return (int16_t)angle;
}

/* Computes device tilt angles (0.1 deg) for IOHIDEventDriver kIOHIDOrientationTypeTilt */
static inline void xring_sensor_accel_to_tilt_ddeg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg,
                                                   int16_t *tilt_x_out, int16_t *tilt_y_out,
                                                   int16_t *tilt_z_out)
{
    uint64_t ax2 = (uint64_t)((int64_t)ax_mg * (int64_t)ax_mg);
    uint64_t ay2 = (uint64_t)((int64_t)ay_mg * (int64_t)ay_mg);
    uint64_t az2 = (uint64_t)((int64_t)az_mg * (int64_t)az_mg);
    int32_t yz = (int32_t)xring_sensor_isqrt64(ay2 + az2);
    int32_t xz = (int32_t)xring_sensor_isqrt64(ax2 + az2);
    int32_t xy = (int32_t)xring_sensor_isqrt64(ax2 + ay2);

    if (tilt_x_out != NULL) *tilt_x_out = xring_sensor_atan2_ddeg(ax_mg, yz);
    if (tilt_y_out != NULL) *tilt_y_out = xring_sensor_atan2_ddeg(ay_mg, xz);
    if (tilt_z_out != NULL) *tilt_z_out = xring_sensor_atan2_ddeg(xy, az_mg);
}

typedef struct {
    xring_sensor_orientation_t current;
    xring_sensor_orientation_t pending;
    xring_sensor_orientation_t last_upright;
    uint32_t dwell_required;
    uint32_t dwell_count;
} xring_orientation_fsm_t;

static inline void xring_orientation_fsm_init(xring_orientation_fsm_t *fsm,
                                              uint32_t dwell_required)
{
    if (fsm == NULL) {
        return;
    }
    fsm->current        = XRING_ORIENT_UNKNOWN;
    fsm->pending        = XRING_ORIENT_UNKNOWN;
    fsm->last_upright   = XRING_ORIENT_UNKNOWN;
    fsm->dwell_required = (dwell_required == 0U) ? 1U : dwell_required;
    fsm->dwell_count    = 0U;
}

static inline xring_sensor_orientation_t xring_orientation_fsm_update(
    xring_orientation_fsm_t *fsm, int32_t ax_mg, int32_t ay_mg, int32_t az_mg)
{
    if (fsm == NULL) {
        return XRING_ORIENT_UNKNOWN;
    }

    /* 1. Gravity magnitude gate [0.55 G, 1.60 G] rejects free-fall and impact shocks */
    int64_t x = (int64_t)ax_mg;
    int64_t y = (int64_t)ay_mg;
    int64_t z = (int64_t)az_mg;
    int64_t mag2 = x * x + y * y + z * z;
    if (mag2 < 302500LL || mag2 > 2560000LL) {
        fsm->dwell_count = 0U;
        return fsm->current;
    }

    int32_t abx = xring_sensor_iabs32(ax_mg);
    int32_t aby = xring_sensor_iabs32(ay_mg);
    int32_t abz = xring_sensor_iabs32(az_mg);
    uint32_t mag = xring_sensor_isqrt64((uint64_t)mag2);

    xring_sensor_orientation_t candidate = XRING_ORIENT_UNKNOWN;

    /* 2. Flat zone (|az| >= 0.866 * |a|, i.e. within ~30 deg of horizontal)
     *    Apple CoreMotion right-handed frame (+Z out of screen):
     *    lying flat FaceUp feels gravity along -Z (az_mg <= 0). */
    if ((uint64_t)(uint32_t)abz * 1000ULL >= (uint64_t)mag * 866ULL) {
        candidate = (az_mg <= 0) ? XRING_ORIENT_FACE_UP : XRING_ORIENT_FACE_DOWN;
    } else if ((uint64_t)(uint32_t)abz * 1000ULL <= (uint64_t)mag * 766ULL) {
        /* 3. Upright 4-way classification with 10-deg hysteresis around 45-deg diagonals:
         *    dominant axis must exceed secondary by factor >= 1.42 (~55 deg vs 35 deg) */
        if ((int64_t)aby * 100LL >= (int64_t)abx * 142LL) {
            candidate = (ay_mg < 0) ? XRING_ORIENT_PORTRAIT : XRING_ORIENT_PORTRAIT_UPSIDE_DOWN;
        } else if ((int64_t)abx * 100LL >= (int64_t)aby * 142LL) {
            candidate = (ax_mg < 0) ? XRING_ORIENT_LANDSCAPE_LEFT : XRING_ORIENT_LANDSCAPE_RIGHT;
        } else {
            /* Inside diagonal deadzone: preserve current state without resetting abruptly */
            fsm->dwell_count = 0U;
            return fsm->current;
        }
    } else {
        /* Between flat and upright hysteresis shell (30..40 deg): hold current state */
        fsm->dwell_count = 0U;
        return fsm->current;
    }

    if (candidate == fsm->current) {
        fsm->pending = candidate;
        fsm->dwell_count = fsm->dwell_required;
        return fsm->current;
    }

    if (candidate == fsm->pending) {
        if (fsm->dwell_count < fsm->dwell_required) {
            fsm->dwell_count++;
        }
    } else {
        fsm->pending = candidate;
        fsm->dwell_count = 1U;
    }

    if (fsm->dwell_count >= fsm->dwell_required) {
        fsm->current = candidate;
        if (candidate >= XRING_ORIENT_PORTRAIT &&
            candidate <= XRING_ORIENT_LANDSCAPE_RIGHT) {
            fsm->last_upright = candidate;
        }
    }
    return fsm->current;
}

/* =========================================================================
 * 5. ALS (stk3bcx / tsl2522) Smoothing & AppleARMBacklight Brightness Curve
 * ========================================================================= */

#define XRING_ALS_NITS_MIN_Q1616       (2 << 16)
#define XRING_ALS_NITS_MAX_Q1616       (500 << 16)

static inline int32_t xring_als_lux_to_nits1616(uint32_t lux)
{
    /* Piecewise-linear perceptual curve aligned with ViolinBacklight [2, 500] nits */
    static const uint32_t kLuxPts[8]  = { 0U, 10U, 50U, 200U, 500U, 2000U, 5000U, 10000U };
    static const uint32_t kNitsPts[8] = { 12U, 35U, 90U, 175U, 260U, 380U, 455U, 500U };

    if (lux >= kLuxPts[7]) {
        return (int32_t)(kNitsPts[7] << 16U);
    }
    for (int i = 0; i < 7; ++i) {
        if (lux <= kLuxPts[i + 1]) {
            uint64_t span_lux  = (uint64_t)(kLuxPts[i + 1] - kLuxPts[i]);
            uint64_t delta_lux = (uint64_t)(lux - kLuxPts[i]);
            uint64_t n0_q16    = ((uint64_t)kNitsPts[i]) << 16U;
            uint64_t n1_q16    = ((uint64_t)kNitsPts[i + 1]) << 16U;
            uint64_t interp    = n0_q16 + ((n1_q16 - n0_q16) * delta_lux) / span_lux;
            if (interp < (uint64_t)XRING_ALS_NITS_MIN_Q1616) interp = (uint64_t)XRING_ALS_NITS_MIN_Q1616;
            if (interp > (uint64_t)XRING_ALS_NITS_MAX_Q1616) interp = (uint64_t)XRING_ALS_NITS_MAX_Q1616;
            return (int32_t)interp;
        }
    }
    return XRING_ALS_NITS_MAX_Q1616;
}

typedef struct {
    bool     initialized;
    uint32_t smoothed_lux;
    uint32_t committed_lux;
    int32_t  target_nits1616;
    uint16_t last_raw_ch0;
    uint16_t last_raw_ch1;
    uint8_t  brighten_dwell;
    uint8_t  dim_dwell;
} xring_als_state_t;

static inline void xring_als_init(xring_als_state_t *als)
{
    if (als == NULL) {
        return;
    }
    als->initialized     = false;
    als->smoothed_lux    = 0U;
    als->committed_lux   = 0U;
    als->target_nits1616 = xring_als_lux_to_nits1616(0U);
    als->last_raw_ch0    = 0U;
    als->last_raw_ch1    = 0U;
    als->brighten_dwell  = 0U;
    als->dim_dwell       = 0U;
}

/* Returns true when committed_lux / target_nits1616 changed past hysteresis */
static inline bool xring_als_update(xring_als_state_t *als, uint32_t lux,
                                    uint16_t raw_ch0, uint16_t raw_ch1)
{
    if (als == NULL) {
        return false;
    }
    if (lux > 100000U) {
        lux = 100000U;
    }
    als->last_raw_ch0 = raw_ch0;
    als->last_raw_ch1 = raw_ch1;

    if (!als->initialized) {
        als->initialized     = true;
        als->smoothed_lux    = lux;
        als->committed_lux   = lux;
        als->target_nits1616 = xring_als_lux_to_nits1616(lux);
        als->brighten_dwell  = 0U;
        als->dim_dwell       = 0U;
        return true;
    }

    /* EWMA alpha = 1/4: smoothed = (3 * smoothed + lux) / 4 */
    als->smoothed_lux = (uint32_t)(((uint64_t)als->smoothed_lux * 3ULL + (uint64_t)lux) / 4ULL);

    uint32_t hi_thresh = als->committed_lux + (als->committed_lux / 4U) + 5U; /* +25% + 5 lux */
    uint32_t lo_drop   = (als->committed_lux * 3U) / 10U + 5U;               /* -30% - 5 lux */
    uint32_t lo_thresh = (als->committed_lux > lo_drop) ? (als->committed_lux - lo_drop) : 0U;

    if (als->smoothed_lux >= hi_thresh) {
        als->dim_dwell = 0U;
        als->brighten_dwell++;
        if (als->brighten_dwell >= 2U) {
            als->committed_lux   = als->smoothed_lux;
            als->target_nits1616 = xring_als_lux_to_nits1616(als->committed_lux);
            als->brighten_dwell  = 0U;
            return true;
        }
    } else if (als->smoothed_lux <= lo_thresh && als->committed_lux > 0U) {
        als->brighten_dwell = 0U;
        als->dim_dwell++;
        if (als->dim_dwell >= 3U) {
            als->committed_lux   = als->smoothed_lux;
            als->target_nits1616 = xring_als_lux_to_nits1616(als->committed_lux);
            als->dim_dwell       = 0U;
            return true;
        }
    } else {
        als->brighten_dwell = 0U;
        als->dim_dwell      = 0U;
    }
    return false;
}

/* =========================================================================
 * 6. 24A446 IOHIDEventDriver Sensor HID Report Descriptor & Encoders
 * ========================================================================= */

static inline const uint8_t *xring_sensor_hid_descriptor(size_t *out_len)
{
    /* Verified against 24A446 IOHIDEventDriver.cpp (parseAccelElement, parseGyroElement,
     * parseDeviceOrientationElement, parseCompassElement, parseTemperatureElement) +
     * 0xFF0C/0x03 HID Sensor matching personality (never suppresses virtual keyboard). */
    static const uint8_t kSensorHidDesc[] = {
        /* 1. Accelerometer 3D (Report ID 1: 3x int16 milli-g, Unit Exponent -3) */
        0x05, 0x20,                   /* Usage Page (Sensor) */
        0x09, 0x73,                   /* Usage (Accelerometer 3D) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_ACCEL, /*   Report ID (1) */
        0x55, 0x0D,                   /*   Unit Exponent (-3) -> milli-g to G in IOHIDEventDriver */
        0x16, 0x00, 0x80,             /*   Logical Minimum (-32768) */
        0x26, 0xFF, 0x7F,             /*   Logical Maximum (32767) */
        0x75, 0x10,                   /*   Report Size (16) */
        0x95, 0x03,                   /*   Report Count (3) */
        0x0A, 0x53, 0x04,             /*   Usage (Acceleration Axis X = 0x0453) */
        0x0A, 0x54, 0x04,             /*   Usage (Acceleration Axis Y = 0x0454) */
        0x0A, 0x55, 0x04,             /*   Usage (Acceleration Axis Z = 0x0455) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0,                         /* End Collection */

        /* 2. Gyrometer 3D (Report ID 2: 3x int16 0.1 deg/s, Unit Exponent -1) */
        0x05, 0x20,                   /* Usage Page (Sensor) */
        0x09, 0x76,                   /* Usage (Gyrometer 3D) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_GYRO,  /*   Report ID (2) */
        0x55, 0x0F,                   /*   Unit Exponent (-1) */
        0x16, 0x00, 0x80,             /*   Logical Minimum (-32768) */
        0x26, 0xFF, 0x7F,             /*   Logical Maximum (32767) */
        0x75, 0x10,                   /*   Report Size (16) */
        0x95, 0x03,                   /*   Report Count (3) */
        0x0A, 0x57, 0x04,             /*   Usage (Angular Velocity X = 0x0457) */
        0x0A, 0x58, 0x04,             /*   Usage (Angular Velocity Y = 0x0458) */
        0x0A, 0x59, 0x04,             /*   Usage (Angular Velocity Z = 0x0459) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0,                         /* End Collection */

        /* 3. Device Orientation Tilt (Report ID 3: 3x int16 0.1 deg, Unit Exponent -1) */
        0x05, 0x20,                   /* Usage Page (Sensor) */
        0x09, 0x8A,                   /* Usage (Device Orientation) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_ORIENT,/*   Report ID (3) */
        0x55, 0x0F,                   /*   Unit Exponent (-1) */
        0x16, 0xF8, 0xF8,             /*   Logical Minimum (-1800) */
        0x26, 0x08, 0x07,             /*   Logical Maximum (+1800) */
        0x75, 0x10,                   /*   Report Size (16) */
        0x95, 0x03,                   /*   Report Count (3) */
        0x0A, 0x7F, 0x04,             /*   Usage (Tilt X = 0x047F) */
        0x0A, 0x80, 0x04,             /*   Usage (Tilt Y = 0x0480) */
        0x0A, 0x81, 0x04,             /*   Usage (Tilt Z = 0x0481) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0,                         /* End Collection */

        /* 4. Compass 3D (Report ID 4: 3x int16 0.1 uT, Unit Exponent -1) */
        0x05, 0x20,                   /* Usage Page (Sensor) */
        0x09, 0x83,                   /* Usage (Compass 3D) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_MAG,   /*   Report ID (4) */
        0x55, 0x0F,                   /*   Unit Exponent (-1) */
        0x16, 0x00, 0x80,             /*   Logical Minimum (-32768) */
        0x26, 0xFF, 0x7F,             /*   Logical Maximum (32767) */
        0x75, 0x10,                   /*   Report Size (16) */
        0x95, 0x03,                   /*   Report Count (3) */
        0x0A, 0x85, 0x04,             /*   Usage (Magnetic Flux X = 0x0485) */
        0x0A, 0x86, 0x04,             /*   Usage (Magnetic Flux Y = 0x0486) */
        0x0A, 0x87, 0x04,             /*   Usage (Magnetic Flux Z = 0x0487) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0,                         /* End Collection */

        /* 5. Ambient Light Sensor (Report ID 5: uint32 lux, Unit Exponent 0) */
        0x05, 0x20,                   /* Usage Page (Sensor) */
        0x09, 0x41,                   /* Usage (Ambient Light) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_ALS,   /*   Report ID (5) */
        0x55, 0x00,                   /*   Unit Exponent (0) */
        0x15, 0x00,                   /*   Logical Minimum (0) */
        0x27, 0xA0, 0x86, 0x01, 0x00, /*   Logical Maximum (100000) */
        0x75, 0x20,                   /*   Report Size (32) */
        0x95, 0x01,                   /*   Report Count (1) */
        0x0A, 0xD1, 0x04,             /*   Usage (Light Illuminance = 0x04D1) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0,                         /* End Collection */

        /* 6. Vendor HID Sensor Matching Collection (0xFF0C / 0x03 in 24A446 IOHIDEventDriver) */
        0x06, 0x0C, 0xFF,             /* Usage Page (0xFF0C) */
        0x09, 0x03,                   /* Usage (0x03) */
        0xA1, 0x01,                   /* Collection (Application) */
        0x85, XRING_HID_RPT_ID_VENDOR_PING, /* Report ID (8) */
        0x15, 0x00,                   /*   Logical Minimum (0) */
        0x26, 0xFF, 0x00,             /*   Logical Maximum (255) */
        0x75, 0x08,                   /*   Report Size (8) */
        0x95, 0x01,                   /*   Report Count (1) */
        0x09, 0x03,                   /*   Usage (0x03) */
        0x81, 0x02,                   /*   Input (Data, Var, Abs) */
        0xC0                          /* End Collection */
    };
    if (out_len != NULL) {
        *out_len = sizeof(kSensorHidDesc);
    }
    return kSensorHidDesc;
}

static inline int16_t xring_sensor_clamp_i16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static inline size_t xring_sensor_encode_vec3_report(uint8_t *out, size_t out_cap,
                                                     uint8_t report_id,
                                                     int32_t x, int32_t y, int32_t z)
{
    if (out == NULL || out_cap < 7U) {
        return 0U;
    }
    uint16_t ux = (uint16_t)xring_sensor_clamp_i16(x);
    uint16_t uy = (uint16_t)xring_sensor_clamp_i16(y);
    uint16_t uz = (uint16_t)xring_sensor_clamp_i16(z);
    out[0] = report_id;
    out[1] = (uint8_t)(ux & 0xFFU);
    out[2] = (uint8_t)((ux >> 8U) & 0xFFU);
    out[3] = (uint8_t)(uy & 0xFFU);
    out[4] = (uint8_t)((uy >> 8U) & 0xFFU);
    out[5] = (uint8_t)(uz & 0xFFU);
    out[6] = (uint8_t)((uz >> 8U) & 0xFFU);
    return 7U;
}

static inline size_t xring_sensor_encode_accel_report(uint8_t *out, size_t out_cap,
                                                      int32_t ax_mg, int32_t ay_mg, int32_t az_mg)
{
    return xring_sensor_encode_vec3_report(out, out_cap, XRING_HID_RPT_ID_ACCEL, ax_mg, ay_mg, az_mg);
}

static inline size_t xring_sensor_encode_gyro_report(uint8_t *out, size_t out_cap,
                                                     int32_t gx_ddps, int32_t gy_ddps, int32_t gz_ddps)
{
    return xring_sensor_encode_vec3_report(out, out_cap, XRING_HID_RPT_ID_GYRO, gx_ddps, gy_ddps, gz_ddps);
}

static inline size_t xring_sensor_encode_orient_report(uint8_t *out, size_t out_cap,
                                                       int16_t tilt_x_ddeg, int16_t tilt_y_ddeg,
                                                       int16_t tilt_z_ddeg)
{
    return xring_sensor_encode_vec3_report(out, out_cap, XRING_HID_RPT_ID_ORIENT,
                                           tilt_x_ddeg, tilt_y_ddeg, tilt_z_ddeg);
}

static inline size_t xring_sensor_encode_als_report(uint8_t *out, size_t out_cap, uint32_t lux)
{
    if (out == NULL || out_cap < XRING_HID_ALS_REPORT_BYTES) {
        return 0U;
    }
    out[0] = XRING_HID_RPT_ID_ALS;
    out[1] = (uint8_t)(lux & 0xFFU);
    out[2] = (uint8_t)((lux >> 8U) & 0xFFU);
    out[3] = (uint8_t)((lux >> 16U) & 0xFFU);
    out[4] = (uint8_t)((lux >> 24U) & 0xFFU);
    return XRING_HID_ALS_REPORT_BYTES;
}

/* =========================================================================
 * 7. Freestanding Single-Line COM4 diag.sensors Formatter (Zero libc)
 * ========================================================================= */

typedef struct {
    uint32_t enabled;
    uint32_t autobrightness;
    uint32_t qemu;
    uint32_t selftest_ok;
    uint32_t shub_status;
    uint32_t pl320_id;
    uint32_t orient;
    int32_t  ax_mg;
    int32_t  ay_mg;
    int32_t  az_mg;
    uint32_t lux;
    int32_t  nits1616;
    uint32_t pen_dock;
    uint32_t imu_reports;
    uint32_t als_reports;
    uint32_t stylus_reports;
    /* Stage 2 SHUB live telemetry (append-only, backward-compatible) */
    uint32_t shub_mode;
    uint32_t shub_state;
    uint32_t shub_tx;
    uint32_t shub_rx;
    uint32_t pmic_rails;
} xring_sensors_diag_snapshot_t;

static inline void xring_fmt_append_str(char *buf, size_t cap, size_t *pos, const char *s)
{
    if (buf == NULL || cap == 0U || pos == NULL || s == NULL) return;
    while (*s != '\0' && (*pos + 1U) < cap) {
        char c = *s++;
        if (c == '\r' || c == '\n') c = ' ';
        buf[(*pos)++] = c;
    }
    buf[*pos] = '\0';
}

static inline void xring_fmt_append_u32(char *buf, size_t cap, size_t *pos, uint32_t v)
{
    char tmp[12];
    size_t n = 0U;
    if (v == 0U) {
        tmp[n++] = '0';
    } else {
        while (v > 0U && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
    }
    while (n > 0U && (*pos + 1U) < cap) {
        buf[(*pos)++] = tmp[--n];
    }
    if (cap > 0U) buf[*pos] = '\0';
}

static inline void xring_fmt_append_i32(char *buf, size_t cap, size_t *pos, int32_t v)
{
    if (v < 0) {
        xring_fmt_append_str(buf, cap, pos, "-");
        uint32_t mag = (uint32_t)(-(int64_t)v);
        xring_fmt_append_u32(buf, cap, pos, mag);
    } else {
        xring_fmt_append_u32(buf, cap, pos, (uint32_t)v);
    }
}

static inline void xring_fmt_append_hex32(char *buf, size_t cap, size_t *pos, uint32_t v)
{
    static const char kHex[17] = "0123456789abcdef";
    xring_fmt_append_str(buf, cap, pos, "0x");
    bool started = false;
    for (int shift = 28; shift >= 0; shift -= 4) {
        uint8_t nib = (uint8_t)((v >> (uint32_t)shift) & 0xFU);
        if (nib != 0U || started || shift == 0) {
            started = true;
            if ((*pos + 1U) < cap) {
                buf[(*pos)++] = kHex[nib];
            }
        }
    }
    if (cap > 0U) buf[*pos] = '\0';
}

static inline size_t xring_sensors_format_diag_line(char *out, size_t cap,
                                                    const xring_sensors_diag_snapshot_t *s)
{
    if (out == NULL || cap == 0U || s == NULL) {
        return 0U;
    }
    size_t pos = 0U;
    out[0] = '\0';
    xring_fmt_append_str(out, cap, &pos, "sensors en=");
    xring_fmt_append_u32(out, cap, &pos, s->enabled);
    xring_fmt_append_str(out, cap, &pos, " ab=");
    xring_fmt_append_u32(out, cap, &pos, s->autobrightness);
    xring_fmt_append_str(out, cap, &pos, " qemu=");
    xring_fmt_append_u32(out, cap, &pos, s->qemu);
    xring_fmt_append_str(out, cap, &pos, " st=");
    xring_fmt_append_u32(out, cap, &pos, s->selftest_ok);
    xring_fmt_append_str(out, cap, &pos, " shub=");
    xring_fmt_append_hex32(out, cap, &pos, s->shub_status);
    xring_fmt_append_str(out, cap, &pos, " pl320=");
    xring_fmt_append_hex32(out, cap, &pos, s->pl320_id);
    xring_fmt_append_str(out, cap, &pos, " orient=");
    xring_fmt_append_u32(out, cap, &pos, s->orient);
    xring_fmt_append_str(out, cap, &pos, " acc=(");
    xring_fmt_append_i32(out, cap, &pos, s->ax_mg);
    xring_fmt_append_str(out, cap, &pos, ",");
    xring_fmt_append_i32(out, cap, &pos, s->ay_mg);
    xring_fmt_append_str(out, cap, &pos, ",");
    xring_fmt_append_i32(out, cap, &pos, s->az_mg);
    xring_fmt_append_str(out, cap, &pos, ") lux=");
    xring_fmt_append_u32(out, cap, &pos, s->lux);
    xring_fmt_append_str(out, cap, &pos, " nits=");
    xring_fmt_append_i32(out, cap, &pos, s->nits1616 >> 16);
    xring_fmt_append_str(out, cap, &pos, " dock=");
    xring_fmt_append_u32(out, cap, &pos, s->pen_dock);
    xring_fmt_append_str(out, cap, &pos, " rpt=(");
    xring_fmt_append_u32(out, cap, &pos, s->imu_reports);
    xring_fmt_append_str(out, cap, &pos, ",");
    xring_fmt_append_u32(out, cap, &pos, s->als_reports);
    xring_fmt_append_str(out, cap, &pos, ",");
    xring_fmt_append_u32(out, cap, &pos, s->stylus_reports);
    xring_fmt_append_str(out, cap, &pos, ") sh=");
    xring_fmt_append_u32(out, cap, &pos, s->shub_mode);
    xring_fmt_append_str(out, cap, &pos, "/");
    xring_fmt_append_u32(out, cap, &pos, s->shub_state);
    xring_fmt_append_str(out, cap, &pos, " ipc=(");
    xring_fmt_append_u32(out, cap, &pos, s->shub_tx);
    xring_fmt_append_str(out, cap, &pos, ",");
    xring_fmt_append_u32(out, cap, &pos, s->shub_rx);
    xring_fmt_append_str(out, cap, &pos, ") pmic=");
    xring_fmt_append_hex32(out, cap, &pos, s->pmic_rails);
    return pos;
}

/* =========================================================================
 * 8. 16-Case Deterministic Boot Selftest (Safe on Host, QEMU & Live Silicon)
 * ========================================================================= */

static inline int xring_sensors_core_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0U;

    /* 1. NS MMIO fences allow verified windows */
    if (xring_sensor_mmio_is_ns_safe(XRING_LPIS_ACTRL_BASE + XRING_LPIS_ACTRL_SH_DFX_SYS_STATUS, 4U) &&
        xring_sensor_mmio_is_ns_safe(XRING_LPIS_IPC_NS_BASE + XRING_PL320_PERIPHID0_OFF, 16U) &&
        xring_sensor_mmio_is_ns_safe(XRING_PERI_IPC0_NS_BASE + XRING_PL320_PERIPHID0_OFF, 16U) &&
        xring_sensor_mmio_is_ns_safe(XRING_SHUB_NS_DDR_IPC_AP2SH, 64U)) {
        pass++;
    }
    /* 2. NS MMIO fences hard-reject TZ red lines */
    if (!xring_sensor_mmio_is_ns_safe(XRING_LPIS_CRG_BASE + 0x800ULL, 4U) &&
        !xring_sensor_mmio_is_ns_safe(XRING_SPI10_TZPC_BASE, 4U) &&
        !xring_sensor_mmio_is_ns_safe(XRING_SHUB_SEC_DDR_BASE, 4U)) {
        pass++;
    }
    /* 3. PMIC NS (< 0x2000) & I2C4 CS40L26-disabled fences */
    if (xring_sensor_pmic_is_ns_safe(XRING_PMIC_LLDO3_PWR_REG) &&
        !xring_sensor_pmic_is_ns_safe(XRING_PMIC_MLDO5_FORBIDDEN_REG) &&
        xring_sensor_i2c4_addr_is_allowed(XRING_SC96231_I2C_ADDR) &&
        !xring_sensor_i2c4_addr_is_allowed(XRING_CS40L26_DISABLED_ADDR)) {
        pass++;
    }
    /* 4. PL320 register offset math (24 mailboxes, DR_NEW at 0x0A00 stride 0x20) */
    if (xring_pl320_mbox_reg_offset(7U, XRING_PL320_REG_SOURCE) == 0x1C0U &&
        xring_pl320_mbox_reg_offset(23U, XRING_PL320_REG_SOURCE) == 0x5C0U &&
        xring_pl320_dr_new_offset(0U, 0U) == 0x0A00U &&
        xring_pl320_dr_new_offset(7U, 7U) == 0x0AFCU &&
        xring_pl320_mbox_reg_offset(24U, 0U) == UINT32_MAX &&
        xring_pl320_dr_new_offset(24U, 0U) == UINT32_MAX) {
        pass++;
    }
    /* 5. PL320 IPC packet roundtrip (exact ipc_protocol.h wire layout) */
    {
        xring_ipc_pkt_hdr_t h = {
            9U,
            xring_ipc_make_control(0U, true, false, XRING_IPC_PKT_TYPE_SHORT),
            XRING_SH_TAG_SENSOR_FRAMEWORK,
            XRING_SH_CMD_BOOT_STATE,
            0U,
            4U
        };
        const uint8_t pl[4] = { 0xA1U, 0xB2U, 0xC3U, 0xD4U };
        uint8_t wire[XRING_IPC_MAX_PKT_BYTES];
        size_t wlen = 0U;
        xring_ipc_pkt_hdr_t dh;
        const uint8_t *dpl = NULL;
        size_t dlen = 0U;
        if (xring_ipc_encode_pkt(wire, sizeof(wire), &h, pl, 4U, &wlen) == 0 &&
            xring_ipc_decode_pkt(wire, wlen, &dh, &dpl, &dlen) == 0 &&
            dh.seqid == 9U && dh.tag == XRING_SH_TAG_SENSOR_FRAMEWORK &&
            dlen == 4U && dpl[3] == 0xD4U) {
            pass++;
        }
    }
    /* 6. SHUB NS DDR ipc_shm_pkt (16B) + struct ipc_shm (4B, 0x55AA) roundtrip + bad-magic reject */
    {
        const uint8_t pl[4] = { 1U, 2U, 3U, 4U };
        uint8_t shm_pkt[XRING_SHUB_SHM_PKT_BYTES];
        xring_ipc_shm_pkt_t dpkt;
        uint8_t buf[32];
        size_t slen = 0U;
        xring_shub_shm_hdr_t sh;
        const uint8_t *spl = NULL;
        size_t splen = 0U;
        if (xring_ipc_encode_shm_pkt(shm_pkt, sizeof(shm_pkt), 7U, XRING_SH_TAG_SENSOR_FRAMEWORK,
                                     1U, false, 0x100U, 8U, XRING_SHUB_SHM_AP2SH_SIZE) == 0 &&
            xring_ipc_decode_shm_pkt(shm_pkt, sizeof(shm_pkt), XRING_SHUB_SHM_AP2SH_SIZE, &dpkt) == 0 &&
            dpkt.shm_addr_offset == 0x100U && dpkt.shm_len == 8U &&
            xring_shub_shm_encode(buf, sizeof(buf), 1U, pl, 4U, &slen) == 0 &&
            xring_shub_shm_decode(buf, slen, &sh, &spl, &splen) == 0 &&
            sh.bf == 1U && sh.magic == XRING_SHUB_SHM_MAGIC && splen == 4U) {
            buf[1] ^= 0x80U;
            if (xring_shub_shm_decode(buf, slen, &sh, &spl, &splen) != 0) {
                pass++;
            }
        }
    }
    /* 7. O81A BMI3XY [02 04 05] axis remap */
    {
        const uint8_t amg[3] = XRING_O81A_AMG1_ORIENTATION;
        const int32_t raw[3] = { 100, -250, 990 };
        int32_t out[3] = { 0, 0, 0 };
        if (xring_sensor_remap_axes(raw, amg, out) == 0 &&
            out[0] == -100 && out[1] == 250 && out[2] == 990) {
            pass++;
        }
    }
    /* 8. Singular orientation rejection */
    {
        const uint8_t bad[3] = { 1U, 2U, 5U };
        const int32_t raw[3] = { 1, 2, 3 };
        int32_t out[3] = { 0, 0, 0 };
        if (xring_sensor_remap_axes(raw, bad, out) != 0) {
            pass++;
        }
    }
    /* 9. Orientation FSM portrait dwell commit */
    {
        xring_orientation_fsm_t fsm;
        xring_orientation_fsm_init(&fsm, 2U);
        (void)xring_orientation_fsm_update(&fsm, 0, -1000, 0);
        if (xring_orientation_fsm_update(&fsm, 0, -1000, 0) == XRING_ORIENT_PORTRAIT) {
            pass++;
        }
    }
    /* 10. Orientation FSM diagonal deadzone hysteresis + shock rejection */
    {
        xring_orientation_fsm_t fsm;
        xring_orientation_fsm_init(&fsm, 2U);
        (void)xring_orientation_fsm_update(&fsm, 0, -1000, 0);
        (void)xring_orientation_fsm_update(&fsm, 0, -1000, 0);
        xring_sensor_orientation_t o1 = xring_orientation_fsm_update(&fsm, -707, -707, 0);
        xring_sensor_orientation_t o2 = xring_orientation_fsm_update(&fsm, 0, 0, 0);
        xring_sensor_orientation_t o3 = xring_orientation_fsm_update(&fsm, 3000, 0, 0);
        if (o1 == XRING_ORIENT_PORTRAIT && o2 == XRING_ORIENT_PORTRAIT && o3 == XRING_ORIENT_PORTRAIT) {
            pass++;
        }
    }
    /* 11. Orientation FSM landscape + CoreMotion face-up (az<=0) preserves last_upright */
    {
        xring_orientation_fsm_t fsm;
        xring_orientation_fsm_init(&fsm, 2U);
        (void)xring_orientation_fsm_update(&fsm, -990, 0, 0);
        (void)xring_orientation_fsm_update(&fsm, -990, 0, 0);
        (void)xring_orientation_fsm_update(&fsm, 0, 0, -1000);
        xring_sensor_orientation_t o = xring_orientation_fsm_update(&fsm, 0, 0, -1000);
        (void)xring_orientation_fsm_update(&fsm, 0, 0, 1000);
        xring_sensor_orientation_t o2 = xring_orientation_fsm_update(&fsm, 0, 0, 1000);
        if (o == XRING_ORIENT_FACE_UP && o2 == XRING_ORIENT_FACE_DOWN &&
            fsm.last_upright == XRING_ORIENT_LANDSCAPE_LEFT) {
            pass++;
        }
    }
    /* 12. Integer tilt solver sanity */
    {
        int16_t tx = 0, ty = 0, tz = 0;
        xring_sensor_accel_to_tilt_ddeg(0, -1000, 0, &tx, &ty, &tz);
        if (tx == 0 && ty <= -880 && ty >= -910) {
            pass++;
        }
    }
    /* 13. ALS perceptual curve monotonic & bounded [2, 500] nits */
    {
        int32_t a = xring_als_lux_to_nits1616(0U);
        int32_t b = xring_als_lux_to_nits1616(200U);
        int32_t c = xring_als_lux_to_nits1616(15000U);
        if (a >= XRING_ALS_NITS_MIN_Q1616 && a < b && b < c && c == XRING_ALS_NITS_MAX_Q1616) {
            pass++;
        }
    }
    /* 14. ALS hysteresis ignores minor noise and commits major jump */
    {
        xring_als_state_t als;
        xring_als_init(&als);
        bool c0 = xring_als_update(&als, 100U, 200U, 50U);
        bool c1 = xring_als_update(&als, 108U, 210U, 52U);
        bool c2 = false;
        for (int i = 0; i < 6; ++i) {
            if (xring_als_update(&als, 1200U, 2400U, 500U)) {
                c2 = true;
                break;
            }
        }
        if (c0 && !c1 && c2 && als.committed_lux > 200U) {
            pass++;
        }
    }
    /* 15. HID sensor descriptor & accel/ALS encoders */
    {
        size_t dlen = 0U;
        const uint8_t *d = xring_sensor_hid_descriptor(&dlen);
        uint8_t r1[8], r5[8];
        if (d != NULL && dlen >= 64U && d[0] == 0x05U && d[1] == 0x20U &&
            xring_sensor_encode_accel_report(r1, sizeof(r1), 0, -1000, 0) == XRING_HID_ACCEL_REPORT_BYTES &&
            xring_sensor_encode_als_report(r5, sizeof(r5), 400U) == XRING_HID_ALS_REPORT_BYTES) {
            pass++;
        }
    }
    /* 16. Single-line CR/LF-free COM4 diag formatter */
    {
        xring_sensors_diag_snapshot_t snap = {
            1U, 0U, 1U, 1U, 1U, XRING_PL320_PERIPHID, XRING_ORIENT_PORTRAIT,
            0, -1000, 0, 150U, (150 << 16), 0U, 3U, 2U, 1U,
            1U, 6U, 4U, 8U, 0x07U
        };
        char buf[256];
        size_t n = xring_sensors_format_diag_line(buf, sizeof(buf), &snap);
        bool clean = (n > 20U && n < sizeof(buf));
        for (size_t i = 0U; i < n; ++i) {
            if (buf[i] == '\r' || buf[i] == '\n') clean = false;
        }
        if (clean) {
            pass++;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == XRING_SENSORS_SELFTEST_COUNT) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_SENSOR_CORE_H */
