/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringVcodecCore.h — Clean-room pure C11 freestanding Hardware Video Codec
 * core for Xiaomi Pad 7S Pro (violin / O81A / XRING O1):
 *   - VENC (VC9000E 0x9000 + VCMD 0x4342 @ 0xE530_0000, Media2 isolated domain)
 *   - VDEC (VC9000D 0x9001 + VCMD 0x4342 @ 0xE740_0000, Media1 display-guarded domain)
 *   - Strict TZ/SMC red-line guard (hard-blocks SMC 0xC3000C00 = 0 emissions)
 *   - Ordered power/clock/DVS/GPC/xsp1-FF-A state machines with full rollback
 *   - Dual-codec VCMD 64-bit command buffer emitter, verifier, and circular ring
 *   - Runtime knob policy (vcodec.hw=0 default + QEMU bypass) & diag.vcodec formatter
 */
#ifndef XRING_VCODEC_CORE_H
#define XRING_VCODEC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringMediaSmmuCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Security Boundary, FF-A v1.0 xsp1 Conduit & Runtime Knob Policy
 * ============================================================================ */

/* STRICTLY FORBIDDEN from Media1/Media2/VDEC/VENC paths */
#define XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL 0xC3000C00ULL

/* ARM FF-A v1.0 constants (verified against live xrsp_driver.ko & xr_regulator.ko) */
#define XRING_VCODEC_FFA_ERROR_32           0x84000060ULL
#define XRING_VCODEC_FFA_SUCCESS_32         0x84000061ULL
#define XRING_VCODEC_FFA_INTERRUPT_32       0x84000062ULL
#define XRING_VCODEC_FFA_VERSION_32         0x84000063ULL
#define XRING_VCODEC_FFA_ID_GET_32          0x84000069ULL
#define XRING_VCODEC_FFA_RUN_32             0x8400006DULL
#define XRING_VCODEC_FFA_DIRECT_REQ_64      0xC400006FULL
#define XRING_VCODEC_FFA_DIRECT_RESP_64     0xC4000070ULL
#define XRING_VCODEC_FFA_VERSION_1_0        0x00010000ULL
#define XRING_VCODEC_FFA_XSP1_PART_ID       0x8001u

/* xsp1 FF-A message function IDs */
#define XRING_VCODEC_FFA_FID_REG_OFF        0xC3000500ULL
#define XRING_VCODEC_FFA_FID_REG_ON         0xC3000501ULL
#define XRING_VCODEC_FFA_FID_CLK_DVFS       0xC3002800ULL
#define XRING_VCODEC_DVS_CFG_VDEC           2ULL
#define XRING_VCODEC_DVS_CFG_VENC           4ULL
#define XRING_VCODEC_DVS_BYPASS             0ULL
#define XRING_VCODEC_DVS_UNBYPASS           1ULL

/* Regulator IDs (ip_regulator_define.h) */
#define XRING_VCODEC_REG_MEDIA1_SUBSYS      0x08u
#define XRING_VCODEC_REG_VDEC_CORE          0x0Cu
#define XRING_VCODEC_REG_MEDIA2_SUBSYS      0x0Du
#define XRING_VCODEC_REG_VENC_SUBSYS        0x0Fu
#define XRING_VCODEC_REG_VDEC_SUBSYS        0x11u
#define XRING_VCODEC_PWR_OFF                0u
#define XRING_VCODEC_PWR_ON                 1u

/* LPcore vote_mng@0xE010_6000 Arbiter 2 (4-word message matching xr_ip_regulator_core.c & XringMaliCsf.cpp) */
#define XRING_VCODEC_VOTE_MNG_BASE          0xE0106000ULL
#define XRING_VCODEC_VOTE_M1_EN_OFF         0x00u
#define XRING_VCODEC_VOTE_M1_ACK_OFF        0x04u
#define XRING_VCODEC_VOTE_ARB2_MSG0_OFF     0x38u
#define XRING_VCODEC_VOTE_ARB2_MSG1_OFF     0x3Cu
#define XRING_VCODEC_VOTE_ARB2_MSG2_OFF     0x40u
#define XRING_VCODEC_VOTE_ARB2_MSG3_OFF     0x44u
#define XRING_VCODEC_VOTE_MSG_FILL          0xFFu
#define XRING_VCODEC_VOTE_ARB2_BIT          (1u << 2)
#define XRING_VCODEC_VOTE_POLL_MAX          2000u /* 2000 * 100 us = 200 ms */
#define XRING_VCODEC_VOTE_OFF_SETTLE_MAX    200u  /* 200 * 100 us = 20 ms best-effort ASYNC settle */

/* Hardware Media DVS@0xEB01_6000 */
#define XRING_VCODEC_DVS_MEDIA_BASE         0xEB016000ULL
#define XRING_VCODEC_DVS_LOWTEMP_OFF        0x78Cu
#define XRING_VCODEC_DVS_LOWTEMP_MASK       0xC000u
#define XRING_VCODEC_DVS_LOWTEMP_SHIFT      14u
#define XRING_VCODEC_DVS_RECORD_OFF         0x790u
#define XRING_VCODEC_DVS_VDEC_REC_MASK      0x000Cu
#define XRING_VCODEC_DVS_VDEC_REC_SHIFT     2u
#define XRING_VCODEC_DVS_VENC_REC_MASK      0x00C0u
#define XRING_VCODEC_DVS_VENC_REC_SHIFT     6u
#define XRING_VCODEC_DVS_VENC_CH            3u
#define XRING_VCODEC_DVS_VENC_POLL_ID       7u

/* MEDIA2_CRG@0xE560_9000 offsets & bits */
#define XRING_VCODEC_M2_CRG_BASE            0xE5609000ULL
#define XRING_VCODEC_M2_CRG_CLKGT0_W1S      0x0010u
#define XRING_VCODEC_M2_CRG_CLKGT0_W1C      0x0014u
#define XRING_VCODEC_M2_CRG_CLKGT0_RO       0x0018u
#define XRING_VCODEC_M2_CRG_CLKST2          0x0020u
#define XRING_VCODEC_M2_CRG_RST0_W1S        0x0090u
#define XRING_VCODEC_M2_CRG_RST0_W1C        0x0094u
#define XRING_VCODEC_M2_CRG_RST0_RO         0x0098u
#define XRING_VCODEC_M2_CRG_CLKDIV3         0x0150u
#define XRING_VCODEC_M2_CRG_CLKDIV8         0x0190u
#define XRING_VCODEC_M2_CRG_CLKGT1_W1S      0x0230u
#define XRING_VCODEC_M2_CRG_CLKGT1_W1C      0x0234u
#define XRING_VCODEC_M2_CRG_CLKGT1_RO       0x0238u
#define XRING_VCODEC_M2_CRG_CLKST5          0x0240u
#define XRING_VCODEC_M2_CRG_RST1_W1S        0x0270u
#define XRING_VCODEC_M2_CRG_RST1_W1C        0x0274u
#define XRING_VCODEC_M2_CRG_RST1_RO         0x0278u
/* Hiword-masked SC_GT source gates (clk-o1.c:2441,2482: CLK_GATE_HIWORD_MASK) */
#define XRING_VCODEC_M2_CLKDIV3_SC_GT_BUS_HIWORD 0x00800080u /* SC_GT_ACLK_MEDIA2_BUS (bit 7) */
#define XRING_VCODEC_M2_CLKDIV8_SC_GT_NOC_HIWORD 0x00010001u /* SC_GT_CLK_MEDIA2_NOC_DATA (bit 0) */
#define XRING_VCODEC_M2_CLKGT0_VENC_CORE    (1u << 0)
#define XRING_VCODEC_M2_CLKGT0_ACLK_TCU     (1u << 2)
#define XRING_VCODEC_M2_CLKGT0_VENC_AXI     (1u << 3)
#define XRING_VCODEC_M2_CLKGT0_VENC_CFG     (1u << 9)
#define XRING_VCODEC_M2_CLKGT0_PCLK_TPC     (1u << 12)
#define XRING_VCODEC_M2_CLKGT0_PCLK_TCU     (1u << 15)
#define XRING_VCODEC_M2_CLKGT1_ACLK_BUS     (1u << 2)
#define XRING_VCODEC_M2_CLKGT1_NOC_DATA     (1u << 6)
#define XRING_VCODEC_M2_RST0_VENC_MASK      ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5))
#define XRING_VCODEC_M2_RST0_PRST_TPC       (1u << 9)
#define XRING_VCODEC_M2_RST1_TCU            (1u << 13)
#define XRING_VCODEC_M2_RST1_NOC            (1u << 14)
#define XRING_VCODEC_M2_RST1_NOC_DATA       (1u << 25)

/* MEDIA1_CRG@0xE7A0_0000 offsets & bits (VDEC + TCU + DPU DVFS bypass guard) */
#define XRING_VCODEC_M1_CRG_BASE            0xE7A00000ULL
#define XRING_VCODEC_M1_CRG_CLKSW0          0x0000u
#define XRING_VCODEC_M1_CRG_CLKST0          0x0004u
#define XRING_VCODEC_M1_CRG_CLKDIV2         0x000Cu
#define XRING_VCODEC_M1_CRG_CLKST1          0x001Cu
#define XRING_VCODEC_M1_CRG_CLKGT0_W1S      0x0020u
#define XRING_VCODEC_M1_CRG_CLKGT0_W1C      0x0024u
#define XRING_VCODEC_M1_CRG_CLKGT0_RO       0x0028u
#define XRING_VCODEC_M1_CRG_CLKST2          0x0030u
#define XRING_VCODEC_M1_CRG_CLKGT2_W1S      0x0060u
#define XRING_VCODEC_M1_CRG_CLKGT2_W1C      0x0064u
#define XRING_VCODEC_M1_CRG_CLKGT2_RO       0x0068u
#define XRING_VCODEC_M1_CRG_RST0_W1S        0x0080u
#define XRING_VCODEC_M1_CRG_RST0_W1C        0x0084u
#define XRING_VCODEC_M1_CRG_RST0_RO         0x0088u
#define XRING_VCODEC_M1_CRG_DPU_DVFS_BYPASS 0x0114u
#define XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC 0x0260u
#define XRING_VCODEC_M1_CRG_INTR_CLR_VDEC   0x0268u
#define XRING_VCODEC_M1_CRG_INTR_PU_VDEC    0x026Cu
#define XRING_VCODEC_M1_CRG_GPC_STAT_VDEC   0x0274u
#define XRING_VCODEC_M1_CLKDIV2_SC_GT_VDEC_HIWORD 0x00010001u
#define XRING_VCODEC_M1_CLKGT0_TCU_MASK     ((1u << 4) | (1u << 19))
#define XRING_VCODEC_M1_RST0_TCU_BIT        (1u << 30)
#define XRING_VCODEC_M1_GPC_HIMASK_ENABLE   0x00010001u
#define XRING_VCODEC_M1_GPC_HIMASK_DISABLE  0x00010000u
#define XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT (1u << 2)
#define XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT (1u << 3)
#define XRING_VCODEC_M1_CLKGT2_VDEC_MASK    0x0000007Fu
#define XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK 0x0000005Au
#define XRING_VCODEC_M1_RST0_VDEC_MASK      0x0000001Fu

/* Clocks & rates */
#define XRING_VCODEC_CLK_ACLK_MEDIA2_BUS    0x1BAu
#define XRING_VCODEC_CLK_MEDIA2_NOC_DATA    0x1B1u
#define XRING_VCODEC_CLK_PCLK_MEDIA2_CFG    0x1C2u
#define XRING_VCODEC_CLK_VENC_CORE          0x168u
#define XRING_VCODEC_CLK_VDEC_CORE          0x143u
#define XRING_VCODEC_VENC_RATE_104M5_HZ     104500000ULL
#define XRING_VCODEC_VENC_RATE_334M2_HZ     334233600ULL
#define XRING_VCODEC_VENC_RATE_600M_HZ      600000000ULL
#define XRING_VCODEC_VENC_RATE_960M_HZ      960000000ULL
#define XRING_VCODEC_VDEC_RATE_26M1_HZ      26112000ULL
#define XRING_VCODEC_VDEC_RATE_417M8_HZ     417792000ULL

/* Physical MMIO bases & submodule offsets */
#define XRING_VCODEC_VENC0_BASE             0xE5300000ULL
#define XRING_VCODEC_VENC0_SIZE             0x00080000u
#define XRING_VCODEC_VENC0_SPI              280u
#define XRING_VCODEC_VDEC0_BASE             0xE7400000ULL
#define XRING_VCODEC_VDEC0_SIZE             0x00080000u
#define XRING_VCODEC_VDEC0_SPI              211u

#define XRING_VCODEC_VENC_OFF_VCMD          0x0000u
#define XRING_VCODEC_VENC_SIZE_VCMD         0x0100u
#define XRING_VCODEC_VENC_OFF_SLICE         0x0100u
#define XRING_VCODEC_VENC_SIZE_SLICE        0x0100u
#define XRING_VCODEC_VENC_OFF_MAIN          0x1000u
#define XRING_VCODEC_VENC_SIZE_MAIN         0x0800u
#define XRING_VCODEC_VENC_OFF_EFBC          0x1C00u
#define XRING_VCODEC_VENC_SIZE_EFBC         0x0400u
#define XRING_VCODEC_VENC_OFF_AXIFE0        0x2000u
#define XRING_VCODEC_VENC_SIZE_AXIFE0       0x1000u

#define XRING_VCODEC_VDEC_OFF_VCMD          0x0000u
#define XRING_VCODEC_VDEC_SIZE_VCMD         0x0078u
#define XRING_VCODEC_VDEC_OFF_AXIFE         0x0400u
#define XRING_VCODEC_VDEC_SIZE_AXIFE        0x0400u
#define XRING_VCODEC_VDEC_OFF_MAIN          0x0800u
#define XRING_VCODEC_VDEC_SIZE_MAIN         0x0C00u

/* Hardware IDs & key registers */
#define XRING_VCODEC_VCMD_PRODUCT_ID        0x4342u
#define XRING_VCODEC_VCE_PRODUCT_ID         0x9000u
#define XRING_VCODEC_VCD_PRODUCT_ID         0x9001u
#define XRING_VCODEC_VCMD_HW_ID_1_5_9       0x43421509u
#define XRING_VCODEC_VCMD_HW_ID_SILICON     0x43421500u /* Live O81A silicon VCMD v1.5.0 */
#define XRING_VCODEC_VCE_HW_ID_SILICON      0x90009100u /* Live O81A silicon VC9000E */

#define XRING_VCODEC_VCMD_REG_HW_ID         0x00u
#define XRING_VCODEC_VCMD_REG_BUILDDATE     0x04u
#define XRING_VCODEC_VCMD_REG_EXT_INT_SRC   0x08u
#define XRING_VCODEC_VCMD_REG_EXE_CNT       0x0Cu
#define XRING_VCODEC_VCMD_REG_CMD_EXE       0x10u
#define XRING_VCODEC_VCMD_REG_CMD_EXE_MSB   0x14u
#define XRING_VCODEC_VCMD_REG_AXI_TOTALR    0x1Cu
#define XRING_VCODEC_VCMD_REG_AXI_TOTALAR   0x20u
#define XRING_VCODEC_VCMD_REG_AXI_TOTALW    0x2Cu
#define XRING_VCODEC_VCMD_REG_AXI_TOTALAW   0x30u
#define XRING_VCODEC_VCMD_REG_AXI_TOTALB    0x38u
#define XRING_VCODEC_VCMD_REG_WORK_STATE    0x3Cu
#define XRING_VCODEC_VCMD_REG_CONTROL       0x40u
#define XRING_VCODEC_VCMD_REG_INT_STATUS    0x44u
#define XRING_VCODEC_VCMD_REG_INT_CTL       0x48u
#define XRING_VCODEC_VCMD_REG_TIMEOUT       0x4Cu
#define XRING_VCODEC_VCMD_REG_EXE_ADDR_LSB  0x50u
#define XRING_VCODEC_VCMD_REG_EXE_ADDR_MSB  0x54u
#define XRING_VCODEC_VCMD_REG_EXE_LENGTH    0x58u
#define XRING_VCODEC_VCMD_REG_AXI_CFG       0x5Cu
#define XRING_VCODEC_VCMD_REG_RDY_CNT       0x60u
#define XRING_VCODEC_VCMD_REG_EXT_INT_GATE  0x64u
#define XRING_VCODEC_VCMD_REG_EXE_ID        0x68u

#define XRING_VCODEC_VCE_REG_HW_ID          0x0000u
#define XRING_VCODEC_VCE_REG_INTERRUPT      0x0004u
#define XRING_VCODEC_VCE_REG_CLK_GATE_SRAM  0x000Cu
#define XRING_VCODEC_VCE_CG_SRAM_INIT       0xFC060000u
#define XRING_VCODEC_VCE_SWREG_OUT_LSB      8u
#define XRING_VCODEC_VCE_SWREG_IN_Y_LSB     12u
#define XRING_VCODEC_VCE_SWREG_IN_Y_MSB     53u
#define XRING_VCODEC_VCE_SWREG_OUT_MSB      59u
#define XRING_VCODEC_VCE_SWREG_COUNT        512u
#define XRING_VCODEC_VCE_FUSE_COUNT         8u

#define XRING_VCODEC_VCD_REG_HW_ID          0x0000u
#define XRING_VCODEC_VCD_REG_INTERRUPT      0x0004u /* swreg 1 */
#define XRING_VCODEC_VCD_SWREG_CFG_STAT     23u     /* +0x05C */
#define XRING_VCODEC_VCD_SWREG_SYNTH_CFG    50u     /* +0x0C8 */
#define XRING_VCODEC_VCD_SWREG_SYNTH_CFG_2  54u     /* +0x0D8 */
#define XRING_VCODEC_VCD_SWREG_SYNTH_CFG_3  56u     /* +0x0E0 */
#define XRING_VCODEC_VCD_SWREG_PP_SYNTH_CFG 60u     /* +0x0F0 */
#define XRING_VCODEC_VCD_SWREG_IN_BS_MSB    168u    /* 64-bit stream base MSB */
#define XRING_VCODEC_VCD_SWREG_IN_BS_LSB    169u    /* 64-bit stream base LSB */
#define XRING_VCODEC_VCD_SWREG_OUT_PIC_MSB  64u     /* 64-bit output picture MSB */
#define XRING_VCODEC_VCD_SWREG_OUT_PIC_LSB  65u     /* 64-bit output picture LSB */
#define XRING_VCODEC_VCD_SWREG_PP_CFG_STAT  260u    /* +0x410 */
#define XRING_VCODEC_VCD_SWREG_BUILD_ID     309u    /* +0x4D4 */

#define XRING_VCODEC_AXIFE_REG_HWCFG        0x00u
#define XRING_VCODEC_AXIFE_REG_FRONTEND_EN  0x28u
#define XRING_VCODEC_AXIFE_REG_WORK_MODE    0x2Cu
#define XRING_VCODEC_AXIFE_REG_FLUSH_EN     0x8Cu
#define XRING_VCODEC_AXIFE_FLUSH_DONE_BIT   (1u << 31)

/* VCMD Opcodes & IRQ masks */
#define XRING_VCODEC_VCMD_SLOT_MAX_BYTES    8192u
#define XRING_VCODEC_VCMD_SLOT_NUM_MAX      64u
#define XRING_VCODEC_VCMD_OP_MASK           (0x1Fu << 27)
#define XRING_VCODEC_VCMD_OP_WREG           (0x01u << 27)
#define XRING_VCODEC_VCMD_OP_END            (0x02u << 27)
#define XRING_VCODEC_VCMD_OP_NOP            (0x03u << 27)
#define XRING_VCODEC_VCMD_OP_STALL          (0x09u << 27)
#define XRING_VCODEC_VCMD_OP_RREG           (0x16u << 27)
#define XRING_VCODEC_VCMD_OP_JMP            (0x19u << 27)
#define XRING_VCODEC_VCMD_OP_CLRINT         (0x1Au << 27)
#define XRING_VCODEC_VCMD_JMP_RDY_BIT       (1u << 26)
#define XRING_VCODEC_VCMD_JMP_IE_BIT        (1u << 25)
#define XRING_VCODEC_VCMD_VCE_RDY_MASK      0x0001u
#define XRING_VCODEC_VCMD_VCD_RDY_MASK      0x0100u
#define XRING_VCODEC_VCMD_CLRINT_RW1C       0u
#define XRING_VCODEC_VCMD_CLRINT_VCD_RW1C   1u /* Verified in Android 17 libvpudec.so DWLPrepareCmds@0x581d0 */
#define XRING_VCODEC_VCMD_IRQ_END           (1u << 0)
#define XRING_VCODEC_VCMD_IRQ_BUS_ERR       (1u << 1)
#define XRING_VCODEC_VCMD_IRQ_TIMEOUT       (1u << 2)
#define XRING_VCODEC_VCMD_IRQ_CMD_ERR       (1u << 3)
#define XRING_VCODEC_VCMD_IRQ_ABORT         (1u << 4)

enum XringVcodecHwMode {
    XRING_VCODEC_HW_OFF             = 0,
    XRING_VCODEC_HW_RO_PREFLIGHT    = 1,
    XRING_VCODEC_HW_PROBE_CYCLE     = 2,
    XRING_VCODEC_HW_BRIDGE_ACTIVE   = 3,
    XRING_VCODEC_HW_VDEC_RO_PROBE   = 4,
    XRING_VCODEC_HW_VDEC_VCMD_DMA   = 5,
    XRING_VCODEC_HW_VDEC_H264_IDR   = 6,
    XRING_VCODEC_HW_VDEC_HEVC8_IDR  = 7,
    XRING_VCODEC_HW_VDEC_HEVC10_IDR = 8
};

enum XringVcodecEngine {
    XRING_VCODEC_ENGINE_VENC = 0,
    XRING_VCODEC_ENGINE_VDEC = 1
};

enum XringVcodecSubmod {
    XRING_VCODEC_SUBMOD_VCMD   = 0,
    XRING_VCODEC_SUBMOD_SLICE  = 1,
    XRING_VCODEC_SUBMOD_MAIN   = 2,
    XRING_VCODEC_SUBMOD_EFBC   = 3,
    XRING_VCODEC_SUBMOD_AXIFE0 = 4
};

enum XringVcodecError {
    XRING_VCODEC_OK                = 0,
    XRING_VCODEC_ERR_INVAL         = -1,
    XRING_VCODEC_ERR_FORBIDDEN_SMC = -20,
    XRING_VCODEC_REG_OK            = 0,
    XRING_VCODEC_REG_ERR_INVAL     = -1,
    XRING_VCODEC_REG_ERR_UNPOWERED = -2,
    XRING_VCODEC_REG_ERR_ABSENT    = -3,
    XRING_VCODEC_REG_ERR_UNALIGNED = -4,
    XRING_VCODEC_REG_ERR_RANGE     = -5,
    XRING_VCODEC_REG_ERR_HW_ID     = -6,
    XRING_VCODEC_REG_ERR_DMA_FENCE = -8,
    XRING_VCODEC_PM_OK             = 0,
    XRING_VCODEC_PM_ERR_INVAL      = -1,
    XRING_VCODEC_PM_ERR_STATE      = -2,
    XRING_VCODEC_PM_ERR_VOTE       = -3,
    XRING_VCODEC_PM_ERR_CLK        = -4,
    XRING_VCODEC_PM_ERR_FLOWCTRL   = -5,
    XRING_VCODEC_PM_ERR_SMMU       = -6,
    XRING_VCODEC_PM_ERR_XSP        = -7,
    XRING_VCODEC_PM_ERR_DVS        = -8,
    XRING_VCODEC_PM_ERR_GPC        = -9,
    XRING_VCODEC_PM_ERR_AXIFE      = -10,
    XRING_VCODEC_PM_ERR_RATE       = -11,
    XRING_VCODEC_VCMD_OK           = 0,
    XRING_VCODEC_VCMD_ERR_INVAL    = -1,
    XRING_VCODEC_VCMD_ERR_OVERFLOW = -2,
    XRING_VCODEC_VCMD_ERR_ALIGN    = -3,
    XRING_VCODEC_VCMD_ERR_TERM     = -4,
    XRING_VCODEC_VCMD_ERR_OPCODE   = -5,
    XRING_VCODEC_VCMD_ERR_FULL     = -6,
    XRING_VCODEC_VCMD_ERR_EMPTY    = -7
};

/* ============================================================================
 * 2. Policy & Guarded FF-A Client
 * ============================================================================ */

struct XringVcodecPolicy {
    uint32_t hw_mode;
    bool is_qemu;
    bool allow_vdec_optin;
};

static inline void xring_vcodec_policy_init(struct XringVcodecPolicy *pol)
{
    if (!pol) return;
    xring_msmmu_memzero(pol, sizeof(*pol));
}

static inline void xring_vcodec_policy_apply(struct XringVcodecPolicy *pol,
                                             uint32_t hw_mode,
                                             uint32_t is_qemu,
                                             uint32_t allow_vdec_optin)
{
    if (!pol) return;
    pol->hw_mode = (hw_mode <= (uint32_t)XRING_VCODEC_HW_VDEC_HEVC10_IDR)
                       ? hw_mode
                       : (uint32_t)XRING_VCODEC_HW_OFF;
    pol->is_qemu = (is_qemu != 0u);
    pol->allow_vdec_optin = (allow_vdec_optin != 0u);
}

static inline bool xring_vcodec_policy_allows_live_hw(const struct XringVcodecPolicy *pol)
{
    if (!pol) return false;
    return (!pol->is_qemu) && (pol->hw_mode != (uint32_t)XRING_VCODEC_HW_OFF);
}

static inline bool xring_vcodec_smc_is_forbidden(uint64_t fid)
{
    return (fid == XRING_VCODEC_SMC_FORBIDDEN_FLOWCTRL);
}

typedef void (*xring_vcodec_smc_fn)(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                    uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                    uint64_t out[8], void *ctx);

struct XringVcodecFfaClient {
    xring_vcodec_smc_fn smc;
    void *ctx;
    uint32_t version;
    uint16_t sender_id;
    uint16_t dest_id;
    bool initialized;
    uint32_t forbidden_smc_blocked;
};

static inline int xring_vcodec_smc_guarded_call(struct XringVcodecFfaClient *cli,
                                                uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                                uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                                uint64_t out[8])
{
    if (!cli || !cli->smc || !out) {
        return XRING_VCODEC_ERR_INVAL;
    }
    xring_msmmu_memzero(out, sizeof(uint64_t) * 8u);
    if (xring_vcodec_smc_is_forbidden(a0)) {
        cli->forbidden_smc_blocked++;
        out[0] = ~0ULL;
        return XRING_VCODEC_ERR_FORBIDDEN_SMC;
    }
    cli->smc(a0, a1, a2, a3, a4, a5, a6, a7, out, cli->ctx);
    return XRING_VCODEC_OK;
}

static inline int xring_vcodec_ffa_init(struct XringVcodecFfaClient *cli,
                                        xring_vcodec_smc_fn smc,
                                        void *ctx)
{
    uint64_t out[8];
    uint32_t ver;

    if (!cli || !smc) {
        return -1;
    }
    xring_msmmu_memzero(cli, sizeof(*cli));
    cli->smc = smc;
    cli->ctx = ctx;
    cli->dest_id = XRING_VCODEC_FFA_XSP1_PART_ID;

    (void)xring_vcodec_smc_guarded_call(cli, XRING_VCODEC_FFA_VERSION_32,
                                        XRING_VCODEC_FFA_VERSION_1_0,
                                        0, 0, 0, 0, 0, 0, out);
    ver = (uint32_t)out[0];
    if (ver == 0xFFFFFFFFu || ver < (uint32_t)XRING_VCODEC_FFA_VERSION_1_0) {
        return -2;
    }
    cli->version = ver;

    (void)xring_vcodec_smc_guarded_call(cli, XRING_VCODEC_FFA_ID_GET_32,
                                        0, 0, 0, 0, 0, 0, 0, out);
    if ((uint32_t)out[0] != (uint32_t)XRING_VCODEC_FFA_SUCCESS_32) {
        return -3;
    }
    cli->sender_id = (uint16_t)(out[2] & 0xFFFFu);
    cli->initialized = true;
    return 0;
}

static inline int xring_vcodec_ffa_direct_req(struct XringVcodecFfaClient *cli,
                                              uint64_t fid,
                                              uint64_t d0,
                                              uint64_t d1,
                                              uint64_t *out_ret)
{
    uint64_t endpoints;
    uint64_t out[8];
    unsigned tries;

    if (!cli || !cli->initialized || !cli->smc) {
        return -1;
    }
    if (xring_vcodec_smc_is_forbidden(fid)) {
        cli->forbidden_smc_blocked++;
        return XRING_VCODEC_ERR_FORBIDDEN_SMC;
    }
    endpoints = ((uint64_t)cli->sender_id << 16) | (uint64_t)cli->dest_id;
    (void)xring_vcodec_smc_guarded_call(cli, XRING_VCODEC_FFA_DIRECT_REQ_64,
                                        endpoints, 0ULL, fid, d0, d1, 0ULL, 0ULL, out);
    for (tries = 0u; tries < 64u && (uint32_t)out[0] == (uint32_t)XRING_VCODEC_FFA_INTERRUPT_32; ++tries) {
        uint64_t target = out[1];
        (void)xring_vcodec_smc_guarded_call(cli, XRING_VCODEC_FFA_RUN_32, target,
                                            0, 0, 0, 0, 0, 0, out);
    }
    if (out[0] != XRING_VCODEC_FFA_DIRECT_RESP_64) {
        return -2;
    }
    if (out_ret) {
        *out_ret = out[3];
    }
    return (out[3] == 0ULL) ? 0 : -10;
}

static inline int xring_vcodec_ffa_regulator(struct XringVcodecFfaClient *cli,
                                             uint32_t reg_id,
                                             bool enable,
                                             uint64_t *out_ret)
{
    return xring_vcodec_ffa_direct_req(
        cli,
        enable ? XRING_VCODEC_FFA_FID_REG_ON : XRING_VCODEC_FFA_FID_REG_OFF,
        (uint64_t)reg_id, 0ULL, out_ret);
}

static inline int xring_vcodec_ffa_clk_dvfs(struct XringVcodecFfaClient *cli,
                                            uint64_t dvs_cfg_id,
                                            bool unbypass)
{
    return xring_vcodec_ffa_direct_req(
        cli, XRING_VCODEC_FFA_FID_CLK_DVFS, dvs_cfg_id,
        unbypass ? XRING_VCODEC_DVS_UNBYPASS : XRING_VCODEC_DVS_BYPASS, NULL);
}

/* ============================================================================
 * 3. Submodule Bounds & Hardware ID Decoders (VENC VC9000E + VDEC VC9000D)
 * ============================================================================ */

struct XringVcodecVcmdIdInfo {
    uint32_t raw;
    uint16_t product_id;
    bool valid;
};

struct XringVcodecVceHwIdInfo {
    uint32_t raw;
    uint16_t product_id;
    uint8_t major;
    uint8_t minor;
    uint8_t build;
    bool valid;
};

struct XringVcodecVcdHwIdInfo {
    uint32_t raw;
    uint16_t product_id;
    uint8_t major;
    uint8_t minor;
    bool valid;
};

static inline int xring_vcodec_decode_vcmd_hw_id(uint32_t raw, struct XringVcodecVcmdIdInfo *out)
{
    if (!out) return XRING_VCODEC_REG_ERR_INVAL;
    out->raw = raw;
    out->product_id = (uint16_t)(raw >> 16);
    out->valid = (out->product_id == XRING_VCODEC_VCMD_PRODUCT_ID) && (raw != 0xFFFFFFFFu);
    return out->valid ? XRING_VCODEC_REG_OK : XRING_VCODEC_REG_ERR_HW_ID;
}

static inline int xring_vcodec_decode_vce_hw_id(uint32_t raw, struct XringVcodecVceHwIdInfo *out)
{
    if (!out) return XRING_VCODEC_REG_ERR_INVAL;
    out->raw = raw;
    out->product_id = (uint16_t)(raw >> 16);
    out->major = (uint8_t)((raw >> 12) & 0x0Fu);
    out->minor = (uint8_t)((raw >> 4) & 0xFFu);
    out->build = (uint8_t)(raw & 0x0Fu);
    out->valid = (out->product_id == XRING_VCODEC_VCE_PRODUCT_ID) && (raw != 0xFFFFFFFFu);
    return out->valid ? XRING_VCODEC_REG_OK : XRING_VCODEC_REG_ERR_HW_ID;
}

static inline int xring_vcodec_decode_vcd_hw_id(uint32_t raw, struct XringVcodecVcdHwIdInfo *out)
{
    if (!out) return XRING_VCODEC_REG_ERR_INVAL;
    out->raw = raw;
    out->product_id = (uint16_t)(raw >> 16);
    out->major = (uint8_t)((raw >> 12) & 0x0Fu);
    out->minor = (uint8_t)((raw >> 4) & 0xFFu);
    out->valid = (out->product_id == XRING_VCODEC_VCD_PRODUCT_ID) && (raw != 0xFFFFFFFFu);
    return out->valid ? XRING_VCODEC_REG_OK : XRING_VCODEC_REG_ERR_HW_ID;
}

static inline uint32_t xring_vcodec_vce_fuse_swreg_idx(uint32_t slot)
{
    static const uint32_t kFuses[XRING_VCODEC_VCE_FUSE_COUNT] = {
        0u, 63u, 80u, 214u, 226u, 296u, 300u, 301u
    };
    return (slot < XRING_VCODEC_VCE_FUSE_COUNT) ? kFuses[slot] : 0u;
}

static inline int xring_vcodec_validate_submod_offset(enum XringVcodecEngine eng,
                                                      enum XringVcodecSubmod submod,
                                                      uint32_t reg_off,
                                                      uint32_t *out_win_off)
{
    uint32_t base = 0u, sz = 0u;
    if ((reg_off & 3u) != 0u) {
        return XRING_VCODEC_REG_ERR_UNALIGNED;
    }
    if (eng == XRING_VCODEC_ENGINE_VENC) {
        switch (submod) {
        case XRING_VCODEC_SUBMOD_VCMD:   base = XRING_VCODEC_VENC_OFF_VCMD;   sz = XRING_VCODEC_VENC_SIZE_VCMD;   break;
        case XRING_VCODEC_SUBMOD_SLICE:  base = XRING_VCODEC_VENC_OFF_SLICE;  sz = XRING_VCODEC_VENC_SIZE_SLICE;  break;
        case XRING_VCODEC_SUBMOD_MAIN:   base = XRING_VCODEC_VENC_OFF_MAIN;   sz = XRING_VCODEC_VENC_SIZE_MAIN;   break;
        case XRING_VCODEC_SUBMOD_EFBC:   base = XRING_VCODEC_VENC_OFF_EFBC;   sz = XRING_VCODEC_VENC_SIZE_EFBC;   break;
        case XRING_VCODEC_SUBMOD_AXIFE0: base = XRING_VCODEC_VENC_OFF_AXIFE0; sz = XRING_VCODEC_VENC_SIZE_AXIFE0; break;
        default: return XRING_VCODEC_REG_ERR_ABSENT;
        }
    } else {
        switch (submod) {
        case XRING_VCODEC_SUBMOD_VCMD:   base = XRING_VCODEC_VDEC_OFF_VCMD;   sz = XRING_VCODEC_VDEC_SIZE_VCMD;   break;
        case XRING_VCODEC_SUBMOD_AXIFE0: base = XRING_VCODEC_VDEC_OFF_AXIFE;  sz = XRING_VCODEC_VDEC_SIZE_AXIFE;  break;
        case XRING_VCODEC_SUBMOD_MAIN:   base = XRING_VCODEC_VDEC_OFF_MAIN;   sz = XRING_VCODEC_VDEC_SIZE_MAIN;   break;
        default: return XRING_VCODEC_REG_ERR_ABSENT;
        }
    }
    if (reg_off >= sz || (sz - reg_off) < 4u) {
        return XRING_VCODEC_REG_ERR_RANGE;
    }
    if (out_win_off) {
        *out_win_off = base + reg_off;
    }
    return XRING_VCODEC_REG_OK;
}

static inline int xring_vcodec_validate_dma_iova(uint64_t iova, uint64_t size, uint32_t align)
{
    if (size == 0ULL || align == 0u || (align & (align - 1u)) != 0u) {
        return XRING_VCODEC_REG_ERR_INVAL;
    }
    if ((iova & ((uint64_t)align - 1ULL)) != 0ULL) {
        return XRING_VCODEC_REG_ERR_UNALIGNED;
    }
    if (iova < XRING_MSMMU_IOVA_MIN || iova >= XRING_MSMMU_IOVA_MAX ||
        size > (XRING_MSMMU_IOVA_MAX - iova)) {
        return XRING_VCODEC_REG_ERR_DMA_FENCE;
    }
    return XRING_VCODEC_REG_OK;
}

/* ============================================================================
 * 4. VENC (Media2) Power FSM with Hard MMIO Fence & Reverse Rollback
 * ============================================================================ */

enum XringVcodecVencPmState {
    XRING_VCODEC_VENC_PM_OFF = 0,
    XRING_VCODEC_VENC_PM_MEDIA2_ON = 1,
    XRING_VCODEC_VENC_PM_CLK104_ON = 2,
    XRING_VCODEC_VENC_PM_SUBSYS_ON = 3,
    XRING_VCODEC_VENC_PM_RUNNING = 4,
    XRING_VCODEC_VENC_PM_FAULT = 5
};

struct XringVcodecVencPmOps {
    uint32_t (*vote_mng_rd32)(void *ctx, uint32_t off);
    void (*vote_mng_wr32)(void *ctx, uint32_t off, uint32_t val);
    int (*media2_bus_clk_ctrl)(void *ctx, uint32_t clk_id, bool enable, uint64_t rate_hz);
    int (*ns_flowctrl_cfg)(void *ctx, uint32_t reg_id); /* NS MMIO ONLY, NEVER SMC 0xC3000C00! */
    int (*smmu_tcu_ctrl)(void *ctx, bool power_on);
    int (*venc_clk_ctrl)(void *ctx, uint32_t clk_id, bool enable, uint64_t rate_hz);
    int (*venc_xsp_regulator)(void *ctx, uint16_t part_id, uint32_t reg_id, bool enable);
    int (*dvs_read_lowtemp)(void *ctx, bool *out_low_temp);
    int (*dvs_vote_rate)(void *ctx, uint32_t ch, uint32_t poll_id, uint64_t rate_hz);
    int (*smmu_tbu4_ctrl)(void *ctx, bool enable, uint32_t sid, uint32_t ssid, uint32_t ssidv);
    int (*axife_flush)(void *ctx);
    void (*udelay)(void *ctx, uint32_t us); /* Optional microsecond delay for real silicon polling */
};

struct XringVcodecVencPmFsm {
    struct XringVcodecVencPmOps ops;
    void *ctx;
    enum XringVcodecVencPmState state;
    uint64_t current_rate_hz;
    bool low_temp_clamped;
    bool tcu_linked;
    bool tbu4_linked;
    uint32_t vote_poll_limit;
    uint32_t fail_stage;
    uint32_t last_vote_ack;
    uint32_t last_vote_msg2;
    int last_error;
};

static inline int xring_vcodec_venc_pm_init(struct XringVcodecVencPmFsm *fsm,
                                            const struct XringVcodecVencPmOps *ops,
                                            void *ctx)
{
    if (!fsm || !ops || !ops->vote_mng_rd32 || !ops->vote_mng_wr32 ||
        !ops->media2_bus_clk_ctrl || !ops->ns_flowctrl_cfg ||
        !ops->smmu_tcu_ctrl || !ops->venc_clk_ctrl ||
        !ops->venc_xsp_regulator || !ops->dvs_read_lowtemp ||
        !ops->dvs_vote_rate || !ops->smmu_tbu4_ctrl || !ops->axife_flush) {
        return XRING_VCODEC_PM_ERR_INVAL;
    }
    xring_msmmu_memzero(fsm, sizeof(*fsm));
    fsm->ops = *ops;
    fsm->ctx = ctx;
    fsm->vote_poll_limit = XRING_VCODEC_VOTE_POLL_MAX;
    return XRING_VCODEC_PM_OK;
}

static inline bool xring_vcodec_venc_mmio_allowed(const struct XringVcodecVencPmFsm *fsm)
{
    return fsm && (fsm->state == XRING_VCODEC_VENC_PM_SUBSYS_ON ||
                   fsm->state == XRING_VCODEC_VENC_PM_RUNNING);
}

static inline bool xring_vcodec_venc_mmio_addr_allowed(const struct XringVcodecVencPmFsm *fsm,
                                                       uint64_t phys_addr)
{
    bool in_media2 =
        (phys_addr >= XRING_VCODEC_VENC0_BASE && phys_addr < XRING_VCODEC_VENC0_BASE + XRING_VCODEC_VENC0_SIZE) ||
        (phys_addr >= XRING_MSMMU_MEDIA2_BASE && phys_addr < XRING_MSMMU_MEDIA2_BASE + XRING_MSMMU_MEDIA2_SIZE) ||
        (phys_addr >= XRING_MSMMU_MEDIA2_TCU_BASE && phys_addr < XRING_MSMMU_MEDIA2_TCU_BASE + 0xA000ULL);
    return in_media2 && xring_vcodec_venc_mmio_allowed(fsm);
}

static inline int xring_vcodec_vote_domain(struct XringVcodecVencPmFsm *fsm,
                                           uint32_t reg_id,
                                           uint32_t pwr_cmd)
{
    uint32_t tries, limit = fsm->vote_poll_limit ? fsm->vote_poll_limit : XRING_VCODEC_VOTE_POLL_MAX;
    uint32_t ack = 0u, msg2 = XRING_VCODEC_VOTE_MSG_FILL;

    /* 1. Wait for Arbiter 2 channel idle (ACK & BIT(2) == 1) up to 200 ms */
    for (tries = 0u; tries < limit; ++tries) {
        ack = fsm->ops.vote_mng_rd32(fsm->ctx, XRING_VCODEC_VOTE_M1_ACK_OFF);
        if ((ack & XRING_VCODEC_VOTE_ARB2_BIT) != 0u) {
            break;
        }
        if (fsm->ops.udelay) {
            fsm->ops.udelay(fsm->ctx, 100u);
        }
    }
    fsm->last_vote_ack = ack;
    if (tries == limit) {
        fsm->fail_stage = (pwr_cmd == XRING_VCODEC_PWR_ON) ? 1u : 25u;
        return XRING_VCODEC_PM_ERR_VOTE;
    }

    /* 2. Write full 4-word vote_mng message {reg_id, pwr_cmd, 0xFF, 0xFF} + doorbell
     *    (exact match to xr_ip_regulator_core.c:510,557 & XringMaliCsf.cpp:998-1002) */
    fsm->ops.vote_mng_wr32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG0_OFF, reg_id);
    fsm->ops.vote_mng_wr32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG1_OFF, pwr_cmd);
    fsm->ops.vote_mng_wr32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG2_OFF, XRING_VCODEC_VOTE_MSG_FILL);
    fsm->ops.vote_mng_wr32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG3_OFF, XRING_VCODEC_VOTE_MSG_FILL);
    fsm->ops.vote_mng_wr32(fsm->ctx, XRING_VCODEC_VOTE_M1_EN_OFF, XRING_VCODEC_VOTE_ARB2_BIT);

    /* 3. PWR_OFF uses VOTE_MNG_MSG_ASYNC (xr_ip_regulator_core.c:576 & XringMaliCsf.cpp:2155):
     *    best-effort settle poll so LPcore finishes cleanly when possible, while never
     *    failing async power-off; the next PWR_ON pre-wait serializes on ACK & BIT(2). */
    if (pwr_cmd == XRING_VCODEC_PWR_OFF) {
        uint32_t settle_lim = (limit < XRING_VCODEC_VOTE_OFF_SETTLE_MAX) ? limit : XRING_VCODEC_VOTE_OFF_SETTLE_MAX;
        if (fsm->ops.udelay) {
            fsm->ops.udelay(fsm->ctx, 100u);
        }
        for (tries = 0u; tries < settle_lim; ++tries) {
            ack = fsm->ops.vote_mng_rd32(fsm->ctx, XRING_VCODEC_VOTE_M1_ACK_OFF);
            if ((ack & XRING_VCODEC_VOTE_ARB2_BIT) != 0u) {
                break;
            }
            if (fsm->ops.udelay) {
                fsm->ops.udelay(fsm->ctx, 100u);
            }
        }
        fsm->last_vote_ack = ack;
        fsm->last_vote_msg2 = fsm->ops.vote_mng_rd32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG2_OFF);
        return XRING_VCODEC_PM_OK;
    }

    /* 4. PWR_ON uses VOTE_MNG_MSG_SYNC (xr_ip_regulator_core.c:534 & XringMaliCsf.cpp:1935):
     *    wait for ACK & BIT(2) AND MSG2 != 0xFF (guards against pre-pickup stale ACK=1),
     *    then verify LPcore return status MSG2 == 0. */
    for (tries = 0u; tries < limit; ++tries) {
        ack = fsm->ops.vote_mng_rd32(fsm->ctx, XRING_VCODEC_VOTE_M1_ACK_OFF);
        if ((ack & XRING_VCODEC_VOTE_ARB2_BIT) != 0u) {
            msg2 = fsm->ops.vote_mng_rd32(fsm->ctx, XRING_VCODEC_VOTE_ARB2_MSG2_OFF);
            if (msg2 != XRING_VCODEC_VOTE_MSG_FILL || !fsm->ops.udelay) {
                break;
            }
        }
        if (fsm->ops.udelay) {
            fsm->ops.udelay(fsm->ctx, 100u);
        }
    }
    fsm->last_vote_ack = ack;
    fsm->last_vote_msg2 = msg2;
    if (tries == limit) {
        fsm->fail_stage = 2u;
        return XRING_VCODEC_PM_ERR_VOTE;
    }
    if (msg2 != 0u) {
        fsm->fail_stage = 3u;
        return XRING_VCODEC_PM_ERR_VOTE;
    }
    return XRING_VCODEC_PM_OK;
}

static inline int xring_vcodec_media2_bus_clks(struct XringVcodecVencPmFsm *fsm, bool enable)
{
    static const uint32_t ids[3] = {
        XRING_VCODEC_CLK_ACLK_MEDIA2_BUS,
        XRING_VCODEC_CLK_MEDIA2_NOC_DATA,
        XRING_VCODEC_CLK_PCLK_MEDIA2_CFG
    };
    static const uint64_t rates[3] = { 417792000ULL, 557056000ULL, 139264000ULL };
    uint32_t i;
    if (enable) {
        for (i = 0u; i < 3u; ++i) {
            if (fsm->ops.media2_bus_clk_ctrl(fsm->ctx, ids[i], true, rates[i]) != 0) {
                while (i > 0u) {
                    --i;
                    (void)fsm->ops.media2_bus_clk_ctrl(fsm->ctx, ids[i], false, 104448000ULL);
                }
                return XRING_VCODEC_PM_ERR_CLK;
            }
        }
        return XRING_VCODEC_PM_OK;
    }
    for (i = 3u; i > 0u; --i) {
        (void)fsm->ops.media2_bus_clk_ctrl(fsm->ctx, ids[i - 1u], false, 104448000ULL);
    }
    return XRING_VCODEC_PM_OK;
}

static inline int xring_vcodec_venc_pm_power_off(struct XringVcodecVencPmFsm *fsm)
{
    int first_err = XRING_VCODEC_PM_OK;
    if (!fsm) return XRING_VCODEC_PM_ERR_INVAL;
    if (fsm->state == XRING_VCODEC_VENC_PM_OFF) return XRING_VCODEC_PM_OK;

    if (fsm->state == XRING_VCODEC_VENC_PM_RUNNING) {
        if (fsm->ops.axife_flush(fsm->ctx) != 0 && first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_AXIFE;
            fsm->fail_stage = 20u;
        }
        (void)fsm->ops.venc_clk_ctrl(fsm->ctx, XRING_VCODEC_CLK_VENC_CORE, true, XRING_VCODEC_VENC_RATE_104M5_HZ);
        fsm->current_rate_hz = XRING_VCODEC_VENC_RATE_104M5_HZ;
        (void)fsm->ops.dvs_vote_rate(fsm->ctx, XRING_VCODEC_DVS_VENC_CH,
                                     XRING_VCODEC_DVS_VENC_POLL_ID, XRING_VCODEC_VENC_RATE_104M5_HZ);
        if (fsm->tbu4_linked) {
            if (fsm->ops.smmu_tbu4_ctrl(fsm->ctx, false, 4u, 8u, 0u) != 0 && first_err == XRING_VCODEC_PM_OK) {
                first_err = XRING_VCODEC_PM_ERR_SMMU;
                fsm->fail_stage = 21u;
            }
            fsm->tbu4_linked = false;
        }
        fsm->low_temp_clamped = false;
        fsm->state = XRING_VCODEC_VENC_PM_SUBSYS_ON;
    }
    if (fsm->state == XRING_VCODEC_VENC_PM_SUBSYS_ON) {
        if (fsm->ops.venc_xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                                        XRING_VCODEC_REG_VENC_SUBSYS, false) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_XSP;
            fsm->fail_stage = 22u;
        }
        fsm->state = XRING_VCODEC_VENC_PM_CLK104_ON;
    }
    if (fsm->state == XRING_VCODEC_VENC_PM_CLK104_ON) {
        if (fsm->ops.venc_clk_ctrl(fsm->ctx, XRING_VCODEC_CLK_VENC_CORE, false,
                                   XRING_VCODEC_VENC_RATE_104M5_HZ) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_CLK;
            fsm->fail_stage = 23u;
        }
        fsm->current_rate_hz = 0ULL;
        fsm->state = XRING_VCODEC_VENC_PM_MEDIA2_ON;
    }
    if (fsm->state == XRING_VCODEC_VENC_PM_MEDIA2_ON) {
        if (fsm->tcu_linked) {
            if (fsm->ops.smmu_tcu_ctrl(fsm->ctx, false) != 0 && first_err == XRING_VCODEC_PM_OK) {
                first_err = XRING_VCODEC_PM_ERR_SMMU;
                fsm->fail_stage = 24u;
            }
            fsm->tcu_linked = false;
        }
        (void)xring_vcodec_media2_bus_clks(fsm, false);
        if (xring_vcodec_vote_domain(fsm, XRING_VCODEC_REG_MEDIA2_SUBSYS, XRING_VCODEC_PWR_OFF) != XRING_VCODEC_PM_OK &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_VOTE;
        }
        fsm->state = (first_err == XRING_VCODEC_PM_OK) ? XRING_VCODEC_VENC_PM_OFF : XRING_VCODEC_VENC_PM_FAULT;
    }
    fsm->last_error = first_err;
    return first_err;
}

static inline int xring_vcodec_venc_pm_power_on(struct XringVcodecVencPmFsm *fsm, uint64_t target_rate_hz)
{
    bool low_temp = false;
    uint64_t eff_rate = target_rate_hz;
    int rc;

    if (!fsm) return XRING_VCODEC_PM_ERR_INVAL;
    if (target_rate_hz != XRING_VCODEC_VENC_RATE_334M2_HZ &&
        target_rate_hz != XRING_VCODEC_VENC_RATE_600M_HZ &&
        target_rate_hz != XRING_VCODEC_VENC_RATE_960M_HZ) {
        return XRING_VCODEC_PM_ERR_RATE;
    }
    if (fsm->state == XRING_VCODEC_VENC_PM_RUNNING) return XRING_VCODEC_PM_OK;
    if (fsm->state != XRING_VCODEC_VENC_PM_OFF) return XRING_VCODEC_PM_ERR_STATE;

    /* 1. Media2 subsys + bus clocks + NS flowctrl + TCU */
    fsm->fail_stage = 0u;
    rc = xring_vcodec_vote_domain(fsm, XRING_VCODEC_REG_MEDIA2_SUBSYS, XRING_VCODEC_PWR_ON);
    if (rc != XRING_VCODEC_PM_OK) goto fail;
    rc = xring_vcodec_media2_bus_clks(fsm, true);
    if (rc != XRING_VCODEC_PM_OK) {
        fsm->fail_stage = 4u;
        (void)xring_vcodec_vote_domain(fsm, XRING_VCODEC_REG_MEDIA2_SUBSYS, XRING_VCODEC_PWR_OFF);
        goto fail;
    }
    if (fsm->ops.ns_flowctrl_cfg(fsm->ctx, XRING_VCODEC_REG_MEDIA2_SUBSYS) != 0) {
        fsm->fail_stage = 5u;
        rc = XRING_VCODEC_PM_ERR_FLOWCTRL;
        (void)xring_vcodec_media2_bus_clks(fsm, false);
        (void)xring_vcodec_vote_domain(fsm, XRING_VCODEC_REG_MEDIA2_SUBSYS, XRING_VCODEC_PWR_OFF);
        goto fail;
    }
    if (fsm->ops.smmu_tcu_ctrl(fsm->ctx, true) != 0) {
        fsm->fail_stage = 6u;
        rc = XRING_VCODEC_PM_ERR_SMMU;
        (void)xring_vcodec_media2_bus_clks(fsm, false);
        (void)xring_vcodec_vote_domain(fsm, XRING_VCODEC_REG_MEDIA2_SUBSYS, XRING_VCODEC_PWR_OFF);
        goto fail;
    }
    fsm->tcu_linked = true;
    fsm->state = XRING_VCODEC_VENC_PM_MEDIA2_ON;

    /* 2. Mandatory 104.5 MHz clock BEFORE venc_subsys */
    if (fsm->ops.venc_clk_ctrl(fsm->ctx, XRING_VCODEC_CLK_VENC_CORE, true, XRING_VCODEC_VENC_RATE_104M5_HZ) != 0) {
        fsm->fail_stage = 7u;
        rc = XRING_VCODEC_PM_ERR_CLK;
        goto rollback;
    }
    fsm->current_rate_hz = XRING_VCODEC_VENC_RATE_104M5_HZ;
    fsm->state = XRING_VCODEC_VENC_PM_CLK104_ON;

    /* 3. venc_subsys (0x0F) via xsp1 FF-A + NS flowctrl */
    if (fsm->ops.venc_xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                                    XRING_VCODEC_REG_VENC_SUBSYS, true) != 0) {
        fsm->fail_stage = 8u;
        rc = XRING_VCODEC_PM_ERR_XSP;
        goto rollback;
    }
    if (fsm->ops.ns_flowctrl_cfg(fsm->ctx, XRING_VCODEC_REG_VENC_SUBSYS) != 0) {
        fsm->fail_stage = 9u;
        (void)fsm->ops.venc_xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                                          XRING_VCODEC_REG_VENC_SUBSYS, false);
        rc = XRING_VCODEC_PM_ERR_FLOWCTRL;
        goto rollback;
    }
    fsm->state = XRING_VCODEC_VENC_PM_SUBSYS_ON;

    /* 4. DVS low-temp clamp + work rate + TBU4 + SID=4/SSID=8/SSIDV=1 */
    if (fsm->ops.dvs_read_lowtemp(fsm->ctx, &low_temp) != 0) {
        fsm->fail_stage = 10u;
        rc = XRING_VCODEC_PM_ERR_DVS;
        goto rollback;
    }
    if (low_temp && eff_rate > XRING_VCODEC_VENC_RATE_600M_HZ) {
        eff_rate = XRING_VCODEC_VENC_RATE_600M_HZ;
        fsm->low_temp_clamped = true;
    }
    if (fsm->ops.dvs_vote_rate(fsm->ctx, XRING_VCODEC_DVS_VENC_CH,
                               XRING_VCODEC_DVS_VENC_POLL_ID, eff_rate) != 0) {
        fsm->fail_stage = 11u;
        rc = XRING_VCODEC_PM_ERR_DVS;
        goto rollback;
    }
    if (fsm->ops.venc_clk_ctrl(fsm->ctx, XRING_VCODEC_CLK_VENC_CORE, true, eff_rate) != 0) {
        fsm->fail_stage = 12u;
        rc = XRING_VCODEC_PM_ERR_CLK;
        goto rollback;
    }
    if (fsm->ops.smmu_tbu4_ctrl(fsm->ctx, true, 4u, 8u, 1u) != 0) {
        fsm->fail_stage = 13u;
        (void)fsm->ops.venc_clk_ctrl(fsm->ctx, XRING_VCODEC_CLK_VENC_CORE, true, XRING_VCODEC_VENC_RATE_104M5_HZ);
        (void)fsm->ops.dvs_vote_rate(fsm->ctx, XRING_VCODEC_DVS_VENC_CH,
                                     XRING_VCODEC_DVS_VENC_POLL_ID, XRING_VCODEC_VENC_RATE_104M5_HZ);
        fsm->current_rate_hz = XRING_VCODEC_VENC_RATE_104M5_HZ;
        rc = XRING_VCODEC_PM_ERR_SMMU;
        goto rollback;
    }
    fsm->current_rate_hz = eff_rate;
    fsm->tbu4_linked = true;
    fsm->state = XRING_VCODEC_VENC_PM_RUNNING;
    fsm->last_error = XRING_VCODEC_PM_OK;
    return XRING_VCODEC_PM_OK;

rollback:
    (void)xring_vcodec_venc_pm_power_off(fsm);
fail:
    fsm->last_error = rc;
    return rc;
}

/* ============================================================================
 * 5. VDEC (Media1 Display-Shared) Guarded Power FSM (Android-Exact Ordering)
 * ============================================================================ */

struct XringVcodecVdecPmOps {
    uint32_t (*media1_crg_rd32)(void *ctx, uint32_t off);
    void (*media1_crg_wr32)(void *ctx, uint32_t off, uint32_t val);
    int (*xsp_regulator)(void *ctx, uint16_t part_id, uint32_t reg_id, bool enable);
    int (*smmu_tbu0_ctrl)(void *ctx, bool enable, uint32_t sid, uint32_t ssid, uint32_t ssidv);
    /* Optional Android-exact hooks (NULL-safe for backward compatibility) */
    int (*smmu_tcu_ctrl)(void *ctx, bool enable);
    int (*smmu_hw_cfg)(void *ctx, bool enable);
    int (*dvs_ch_ctrl)(void *ctx, bool unbypass);
    int (*axife_ctrl)(void *ctx, bool enable);
    void (*udelay_fn)(void *ctx, uint32_t us);
};

struct XringVcodecVdecPmFsm {
    struct XringVcodecVdecPmOps ops;
    void *ctx;
    bool preserve_media1_display; /* MUST stay true when live DPU owns media1_subsys */
    bool vdec_subsys_on;
    uint32_t tcu_clks_we_enabled_mask;
    bool tcu_linked;
    bool smmu_configured;
    bool tbu0_linked;
    bool dvs_unbypassed;
    bool vdec_clks_enabled;
    bool dpu_dvfs_bypassed;
    bool gpc_was_already_on;
    bool vdec_gpc_on;
    bool vdec_core_on;
    bool axife_enabled;
    uint32_t gpc_poll_limit;
    uint32_t fail_stage;
    int32_t last_error;
};

static inline int xring_vcodec_vdec_pm_init(struct XringVcodecVdecPmFsm *fsm,
                                            const struct XringVcodecVdecPmOps *ops,
                                            void *ctx,
                                            bool preserve_media1_display)
{
    if (!fsm || !ops || !ops->media1_crg_rd32 || !ops->media1_crg_wr32 ||
        !ops->xsp_regulator || !ops->smmu_tbu0_ctrl) {
        return XRING_VCODEC_PM_ERR_INVAL;
    }
    xring_msmmu_memzero(fsm, sizeof(*fsm));
    fsm->ops = *ops;
    fsm->ctx = ctx;
    fsm->preserve_media1_display = preserve_media1_display;
    fsm->gpc_poll_limit = 1000u;
    return XRING_VCODEC_PM_OK;
}

static inline bool xring_vcodec_vdec_mmio_allowed(const struct XringVcodecVdecPmFsm *fsm)
{
    return fsm && fsm->vdec_subsys_on && fsm->vdec_core_on && fsm->tbu0_linked;
}

static inline int xring_vcodec_vdec_pm_power_off(struct XringVcodecVdecPmFsm *fsm)
{
    uint32_t i, limit;
    int first_err = XRING_VCODEC_PM_OK;
    uint32_t first_fail_stage = 0u;

    if (!fsm) return XRING_VCODEC_PM_ERR_INVAL;
    limit = fsm->gpc_poll_limit ? fsm->gpc_poll_limit : 1000u;

    /* Stage 61: Flush AXIFE before gating vdec_core */
    if (fsm->axife_enabled) {
        if (fsm->ops.axife_ctrl &&
            fsm->ops.axife_ctrl(fsm->ctx, false) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_AXIFE;
            first_fail_stage = 61u;
        }
        fsm->axife_enabled = false;
    }

    /* Stage 62: vdec_core GPC disable + poll PWR_OFF_DONE (NO xsp1 OFF on vdec_core 0x0C,
     * matching xr_ip_regulator_gpc.c vdec_core_power_off & Android 17 xring_vdec.ko) */
    if (fsm->vdec_gpc_on || fsm->vdec_core_on) {
        if (!fsm->gpc_was_already_on) {
            fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC,
                                     XRING_VCODEC_M1_GPC_HIMASK_DISABLE);
            for (i = 0u; i < limit; ++i) {
                if ((fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_INTR_PU_VDEC) &
                     XRING_VCODEC_M1_GPC_PWR_OFF_DONE_BIT) != 0u) {
                    break;
                }
                if (fsm->ops.udelay_fn) {
                    fsm->ops.udelay_fn(fsm->ctx, 10u);
                }
            }
            if (i == limit && first_err == XRING_VCODEC_PM_OK) {
                first_err = XRING_VCODEC_PM_ERR_GPC;
                first_fail_stage = 62u;
            }
        }
        fsm->vdec_gpc_on = false;
        fsm->vdec_core_on = false;
        fsm->gpc_was_already_on = false;
    }

    /* Release DPU DVFS block cleanly */
    if (fsm->dpu_dvfs_bypassed) {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_DPU_DVFS_BYPASS, 0x00010000u);
        fsm->dpu_dvfs_bypassed = false;
    }

    /* Gate 0 Fix (matching Android 17 xring_vdec.ko xring_vdec_power_off):
     * Unlink TBU0 -> disable media1_smmu -> unlink TCU STRICTLY BEFORE
     * gating aclk_vdec_axi / pclk_vdec_cfg (MEDIA1_CRG_CLKGT2_W1C = 0x5A),
     * otherwise TBU0 Q-channel lacks its AXI/CFG clock and QACCEPTN never clears! */
    /* Stage 63: Unlink media1_smmu_tbu0 */
    if (fsm->tbu0_linked) {
        if (fsm->ops.smmu_tbu0_ctrl(fsm->ctx, false, 2u, 3u, 0u) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_SMMU;
            first_fail_stage = 63u;
        }
        fsm->tbu0_linked = false;
    }
    /* Stage 64: Disable media1_smmu */
    if (fsm->smmu_configured) {
        if (fsm->ops.smmu_hw_cfg &&
            fsm->ops.smmu_hw_cfg(fsm->ctx, false) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_SMMU;
            first_fail_stage = 64u;
        }
        fsm->smmu_configured = false;
    }
    /* Stage 65: Unlink media1_smmu_tcu */
    if (fsm->tcu_linked) {
        if (fsm->ops.smmu_tcu_ctrl &&
            fsm->ops.smmu_tcu_ctrl(fsm->ctx, false) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_SMMU;
            first_fail_stage = 65u;
        }
        fsm->tcu_linked = false;
    }

    /* Now gate non-ALWAYS_ON VDEC clocks + restore DVS bypass + TCU clocks we enabled */
    if (fsm->vdec_clks_enabled) {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKGT2_W1C,
                                 XRING_VCODEC_M1_CLKGT2_VDEC_NON_AO_MASK);
        fsm->vdec_clks_enabled = false;
    }
    if (fsm->dvs_unbypassed) {
        if (fsm->ops.dvs_ch_ctrl) {
            (void)fsm->ops.dvs_ch_ctrl(fsm->ctx, false);
        }
        fsm->dvs_unbypassed = false;
    }
    if (fsm->tcu_clks_we_enabled_mask != 0u) {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKGT0_W1C,
                                 fsm->tcu_clks_we_enabled_mask);
        fsm->tcu_clks_we_enabled_mask = 0u;
    }

    /* Stage 66: Power off vdec_subsys (0x11); NEVER vote media1_subsys (0x08) OFF! */
    if (fsm->vdec_subsys_on) {
        if (fsm->ops.xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                                   XRING_VCODEC_REG_VDEC_SUBSYS, false) != 0 &&
            first_err == XRING_VCODEC_PM_OK) {
            first_err = XRING_VCODEC_PM_ERR_XSP;
            first_fail_stage = 66u;
        }
        fsm->vdec_subsys_on = false;
    }
    fsm->fail_stage = first_fail_stage;
    fsm->last_error = first_err;
    return first_err;
}

static inline int xring_vcodec_vdec_pm_power_on(struct XringVcodecVdecPmFsm *fsm)
{
    uint32_t i, limit, clkgt0_before, rst0, intr_pu;
    int rc;

    if (!fsm) return XRING_VCODEC_PM_ERR_INVAL;
    limit = fsm->gpc_poll_limit ? fsm->gpc_poll_limit : 1000u;
    fsm->fail_stage = 0u;
    fsm->last_error = XRING_VCODEC_PM_OK;

    /* Stage A1: Power ON vdec_subsys (0x11) via xsp1 (media1_subsys 0x08 is live) */
    if (fsm->ops.xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                               XRING_VCODEC_REG_VDEC_SUBSYS, true) != 0) {
        fsm->fail_stage = 41u;
        fsm->last_error = XRING_VCODEC_PM_ERR_XSP;
        return XRING_VCODEC_PM_ERR_XSP;
    }
    fsm->vdec_subsys_on = true;

    /* Stage A2: Enable MEDIA1_CRG TCU clocks & ensure TCU reset is deasserted */
    clkgt0_before = fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKGT0_RO);
    {
        uint32_t tcu_missing = XRING_VCODEC_M1_CLKGT0_TCU_MASK & ~clkgt0_before;
        if (tcu_missing != 0u) {
            fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKGT0_W1S, tcu_missing);
            fsm->tcu_clks_we_enabled_mask = tcu_missing;
        }
    }
    rst0 = fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_RST0_RO);
    if ((rst0 & XRING_VCODEC_M1_RST0_TCU_BIT) == 0u) {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_RST0_W1S,
                                 XRING_VCODEC_M1_RST0_TCU_BIT);
        if (fsm->ops.udelay_fn) {
            fsm->ops.udelay_fn(fsm->ctx, 10u);
        }
    }

    /* Stage A3 (vdec_subsys_hw_init): Link media1_smmu_tcu -> configure media1_smmu -> link tbu0 */
    if (fsm->ops.smmu_tcu_ctrl) {
        if (fsm->ops.smmu_tcu_ctrl(fsm->ctx, true) != 0) {
            fsm->fail_stage = 42u;
            rc = XRING_VCODEC_PM_ERR_SMMU;
            goto rollback;
        }
        fsm->tcu_linked = true;
    }
    if (fsm->ops.smmu_hw_cfg) {
        if (fsm->ops.smmu_hw_cfg(fsm->ctx, true) != 0) {
            fsm->fail_stage = 43u;
            rc = XRING_VCODEC_PM_ERR_SMMU;
            goto rollback;
        }
        fsm->smmu_configured = true;
    }
    if (fsm->ops.smmu_tbu0_ctrl(fsm->ctx, true, 2u, 3u, 1u) != 0) {
        fsm->fail_stage = 44u;
        rc = XRING_VCODEC_PM_ERR_SMMU;
        goto rollback;
    }
    fsm->tbu0_linked = true;

    /* Stage B1 (vdec_power_base.c:218-242): Unbypass VDEC DVS + enable clk_vdec_core BEFORE GPC! */
    if (fsm->ops.dvs_ch_ctrl) {
        if (fsm->ops.dvs_ch_ctrl(fsm->ctx, true) == 0) {
            fsm->dvs_unbypassed = true;
        }
    }
    fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKDIV2,
                             XRING_VCODEC_M1_CLKDIV2_SC_GT_VDEC_HIWORD);
    fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_CLKGT2_W1S,
                             XRING_VCODEC_M1_CLKGT2_VDEC_MASK);
    fsm->vdec_clks_enabled = true;

    /* Stage B2 (xr_ip_regulator_gpc.c:571-603): Check INTR_PU_VDEC, set DPU_DVFS_BYPASS,
     * enable GPC, poll PWR_ON_DONE, then xsp1 ON vdec_core (0x0C) */
    intr_pu = fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_INTR_PU_VDEC);
    if ((intr_pu & XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT) != 0u) {
        fsm->gpc_was_already_on = true;
        fsm->vdec_gpc_on = true;
    } else {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_DPU_DVFS_BYPASS, 0x00010001u);
        fsm->dpu_dvfs_bypassed = true;
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_GPC_PU_REQ_VDEC,
                                 XRING_VCODEC_M1_GPC_HIMASK_ENABLE);
        for (i = 0u; i < limit; ++i) {
            if ((fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_INTR_PU_VDEC) &
                 XRING_VCODEC_M1_GPC_PWR_ON_DONE_BIT) != 0u) {
                break;
            }
            if (fsm->ops.udelay_fn) {
                fsm->ops.udelay_fn(fsm->ctx, 10u);
            }
        }
        if (i == limit) {
            fsm->fail_stage = 45u;
            rc = XRING_VCODEC_PM_ERR_GPC;
            goto rollback;
        }
        fsm->vdec_gpc_on = true;
    }
    if (fsm->ops.xsp_regulator(fsm->ctx, XRING_VCODEC_FFA_XSP1_PART_ID,
                               XRING_VCODEC_REG_VDEC_CORE, true) != 0) {
        fsm->fail_stage = 46u;
        rc = XRING_VCODEC_PM_ERR_XSP;
        goto rollback;
    }
    fsm->vdec_core_on = true;

    /* Ensure all 5 VDEC resets in MEDIA1_CRG_RST0 are deasserted */
    rst0 = fsm->ops.media1_crg_rd32(fsm->ctx, XRING_VCODEC_M1_CRG_RST0_RO);
    if ((rst0 & XRING_VCODEC_M1_RST0_VDEC_MASK) != XRING_VCODEC_M1_RST0_VDEC_MASK) {
        fsm->ops.media1_crg_wr32(fsm->ctx, XRING_VCODEC_M1_CRG_RST0_W1S,
                                 XRING_VCODEC_M1_RST0_VDEC_MASK);
        if (fsm->ops.udelay_fn) {
            fsm->ops.udelay_fn(fsm->ctx, 10u);
        }
    }

    /* Stage B3: Enable AXIFE frontend (AXIFE +0x2C = 0 non-secure, +0x28 = 2 enable) */
    if (fsm->ops.axife_ctrl) {
        if (fsm->ops.axife_ctrl(fsm->ctx, true) != 0) {
            fsm->fail_stage = 47u;
            rc = XRING_VCODEC_PM_ERR_AXIFE;
            goto rollback;
        }
        fsm->axife_enabled = true;
    }

    return XRING_VCODEC_PM_OK;

rollback:
    {
        uint32_t orig_fail_stage = fsm->fail_stage;
        (void)xring_vcodec_vdec_pm_power_off(fsm);
        fsm->fail_stage = orig_fail_stage;
        fsm->last_error = rc;
    }
    return rc;
}

/* ============================================================================
 * 6. Dual-Codec VCMD 64-Bit Command Stream Emitter, Verifier & Ring Tracker
 * ============================================================================ */

struct XringVcodecVcmdBuilder {
    uint32_t *buf;
    uint32_t cap_words;
    uint32_t used_words;
    uint32_t jmp_word_off;
    bool terminated;
};

static inline uint32_t xring_vcodec_vcmd_decode_len(uint32_t op)
{
    uint32_t raw = (op >> 16) & 0x3FFu;
    return (((raw - 1u) & 0x3FFu) + 1u);
}

static inline int xring_vcodec_vcmd_init(struct XringVcodecVcmdBuilder *b,
                                         uint32_t *buf,
                                         uint32_t cap_bytes)
{
    if (!b || !buf) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (cap_bytes < 8u || (cap_bytes & 7u) != 0u || cap_bytes > XRING_VCODEC_VCMD_SLOT_MAX_BYTES) {
        return XRING_VCODEC_VCMD_ERR_ALIGN;
    }
    b->buf = buf;
    b->cap_words = cap_bytes / 4u;
    b->used_words = 0u;
    b->jmp_word_off = UINT32_MAX;
    b->terminated = false;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_wreg(struct XringVcodecVcmdBuilder *b,
                                         uint16_t reg_off,
                                         const uint32_t *vals,
                                         uint32_t count)
{
    uint32_t words, i;
    if (!b || !b->buf || !vals || count == 0u || count > 1024u) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if ((reg_off & 3u) != 0u) return XRING_VCODEC_VCMD_ERR_ALIGN;
    words = ((count + 2u) >> 1) << 1;
    if (words > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_WREG |
                              ((count & 0x3FFu) << 16) | (uint32_t)reg_off;
    for (i = 0u; i < count; ++i) b->buf[b->used_words++] = vals[i];
    if ((b->used_words & 1u) != 0u) b->buf[b->used_words++] = 0u;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_rreg(struct XringVcodecVcmdBuilder *b,
                                         uint16_t reg_off,
                                         uint32_t count,
                                         uint64_t dst_iova)
{
    if (!b || !b->buf || count == 0u || count > 1024u) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if ((reg_off & 3u) != 0u || (dst_iova & 3ULL) != 0ULL) return XRING_VCODEC_VCMD_ERR_ALIGN;
    if (4u > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_RREG | ((count & 0x3FFu) << 16) | (uint32_t)reg_off;
    b->buf[b->used_words++] = (uint32_t)(dst_iova & 0xFFFFFFFFULL);
    b->buf[b->used_words++] = (uint32_t)(dst_iova >> 32);
    b->buf[b->used_words++] = 0u;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_stall(struct XringVcodecVcmdBuilder *b, uint16_t irq_mask)
{
    if (!b || !b->buf) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if (2u > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_STALL | (uint32_t)irq_mask;
    b->buf[b->used_words++] = 0u;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_clrint(struct XringVcodecVcmdBuilder *b,
                                           uint8_t optype,
                                           uint16_t reg_off,
                                           uint32_t mask)
{
    if (!b || !b->buf || optype > 2u) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if ((reg_off & 3u) != 0u) return XRING_VCODEC_VCMD_ERR_ALIGN;
    if (2u > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_CLRINT | ((uint32_t)optype << 25) | (uint32_t)reg_off;
    b->buf[b->used_words++] = mask;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_end(struct XringVcodecVcmdBuilder *b)
{
    if (!b || !b->buf) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if (2u > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_END;
    b->buf[b->used_words++] = 0u;
    b->terminated = true;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_jmp(struct XringVcodecVcmdBuilder *b,
                                        bool ready,
                                        bool irq_en,
                                        uint64_t next_iova,
                                        uint32_t next_bytes,
                                        uint16_t next_id)
{
    uint32_t next_qw;
    if (!b || !b->buf) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (b->terminated) return XRING_VCODEC_VCMD_ERR_TERM;
    if ((next_iova & 7ULL) != 0ULL || (next_bytes & 7u) != 0u) return XRING_VCODEC_VCMD_ERR_ALIGN;
    next_qw = next_bytes / 8u;
    if (next_qw > 0xFFFFu || (ready && (next_iova == 0ULL || next_qw == 0u))) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (4u > (b->cap_words - b->used_words)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
    b->jmp_word_off = b->used_words;
    b->buf[b->used_words++] = XRING_VCODEC_VCMD_OP_JMP |
                              (ready ? XRING_VCODEC_VCMD_JMP_RDY_BIT : 0u) |
                              (irq_en ? XRING_VCODEC_VCMD_JMP_IE_BIT : 0u) |
                              (next_qw & 0xFFFFu);
    b->buf[b->used_words++] = (uint32_t)(next_iova & 0xFFFFFFFFULL);
    b->buf[b->used_words++] = (uint32_t)(next_iova >> 32);
    b->buf[b->used_words++] = (uint32_t)next_id;
    b->terminated = true;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_verify_stream(const uint32_t *words,
                                                  uint32_t word_count,
                                                  uint32_t *out_instrs)
{
    uint32_t off = 0u, instrs = 0u;
    bool term = false;
    if (!words || word_count < 2u || (word_count & 1u) != 0u) return XRING_VCODEC_VCMD_ERR_ALIGN;
    while (off < word_count) {
        uint32_t w = words[off];
        uint32_t op = w & XRING_VCODEC_VCMD_OP_MASK;
        uint32_t step = 0u;
        if (term) return XRING_VCODEC_VCMD_ERR_TERM;
        if (op == XRING_VCODEC_VCMD_OP_WREG) {
            uint32_t cnt = xring_vcodec_vcmd_decode_len(w);
            step = ((cnt + 2u) >> 1) << 1;
        } else if (op == XRING_VCODEC_VCMD_OP_RREG) {
            step = 4u;
        } else if (op == XRING_VCODEC_VCMD_OP_NOP ||
                   op == XRING_VCODEC_VCMD_OP_STALL ||
                   op == XRING_VCODEC_VCMD_OP_CLRINT) {
            step = 2u;
        } else if (op == XRING_VCODEC_VCMD_OP_END) {
            step = 2u;
            term = true;
        } else if (op == XRING_VCODEC_VCMD_OP_JMP) {
            step = 4u;
            term = true;
        } else {
            return XRING_VCODEC_VCMD_ERR_OPCODE;
        }
        if (step > (word_count - off)) return XRING_VCODEC_VCMD_ERR_OVERFLOW;
        off += step;
        instrs++;
    }
    if (!term) return XRING_VCODEC_VCMD_ERR_OPCODE;
    if (out_instrs) *out_instrs = instrs;
    return XRING_VCODEC_VCMD_OK;
}

struct XringVcodecVcmdSlot {
    uint16_t id;
    uint8_t state; /* 0=free, 1=reserved, 2=submitted, 3=done */
    uint8_t exe_err;
    uint32_t *cmd_va;
    uint64_t cmd_iova;
    uint32_t cmd_bytes;
    uint32_t jmp_word_off;
};

struct XringVcodecVcmdRing {
    struct XringVcodecVcmdSlot slots[XRING_VCODEC_VCMD_SLOT_NUM_MAX];
    uint16_t order[XRING_VCODEC_VCMD_SLOT_NUM_MAX];
    uint32_t slot_count;
    uint32_t alloc_cursor;
    uint32_t head;
    uint32_t tail;
    uint32_t in_flight;
    uint32_t last_hw_cnt;
    uint32_t completed_total;
};

static inline int xring_vcodec_vcmd_ring_init(struct XringVcodecVcmdRing *r, uint32_t slots)
{
    uint32_t i;
    if (!r || slots == 0u || slots > XRING_VCODEC_VCMD_SLOT_NUM_MAX) return XRING_VCODEC_VCMD_ERR_INVAL;
    xring_msmmu_memzero(r, sizeof(*r));
    r->slot_count = slots;
    for (i = 0u; i < slots; ++i) r->slots[i].id = (uint16_t)i;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_ring_reserve(struct XringVcodecVcmdRing *r, uint16_t *out_id)
{
    uint32_t i;
    if (!r || !out_id) return XRING_VCODEC_VCMD_ERR_INVAL;
    for (i = 0u; i < r->slot_count; ++i) {
        uint32_t idx = (r->alloc_cursor + i) % r->slot_count;
        if (r->slots[idx].state == 0u) {
            r->slots[idx].state = 1u;
            r->slots[idx].exe_err = 0u;
            r->alloc_cursor = (idx + 1u) % r->slot_count;
            *out_id = (uint16_t)idx;
            return XRING_VCODEC_VCMD_OK;
        }
    }
    return XRING_VCODEC_VCMD_ERR_FULL;
}

static inline int xring_vcodec_vcmd_ring_submit(struct XringVcodecVcmdRing *r,
                                                uint16_t id,
                                                uint32_t *va,
                                                uint64_t iova,
                                                uint32_t bytes,
                                                uint32_t jmp_off,
                                                uint32_t **out_patched_jmp_va)
{
    struct XringVcodecVcmdSlot *s;
    if (out_patched_jmp_va) *out_patched_jmp_va = NULL;
    if (!r || !va || id >= r->slot_count || r->slots[id].state != 1u) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (r->in_flight >= r->slot_count) return XRING_VCODEC_VCMD_ERR_FULL;

    if (r->in_flight > 0u) {
        uint32_t prev_pos = (r->tail + r->slot_count - 1u) % r->slot_count;
        struct XringVcodecVcmdSlot *prev = &r->slots[r->order[prev_pos]];
        if (prev->cmd_va && prev->jmp_word_off != UINT32_MAX) {
            uint32_t off = prev->jmp_word_off;
            uint32_t ie = prev->cmd_va[off] & XRING_VCODEC_VCMD_JMP_IE_BIT;
            /* Write next addr & id BEFORE flipping JMP_RDY=1 */
            prev->cmd_va[off + 1u] = (uint32_t)(iova & 0xFFFFFFFFULL);
            prev->cmd_va[off + 2u] = (uint32_t)(iova >> 32);
            prev->cmd_va[off + 3u] = (uint32_t)id;
            prev->cmd_va[off + 0u] = XRING_VCODEC_VCMD_OP_JMP | XRING_VCODEC_VCMD_JMP_RDY_BIT |
                                     ie | ((bytes / 8u) & 0xFFFFu);
            if (out_patched_jmp_va) *out_patched_jmp_va = &prev->cmd_va[off];
        }
    }

    s = &r->slots[id];
    s->cmd_va = va;
    s->cmd_iova = iova;
    s->cmd_bytes = bytes;
    s->jmp_word_off = jmp_off;
    s->state = 2u;
    r->order[r->tail] = id;
    r->tail = (r->tail + 1u) % r->slot_count;
    r->in_flight++;
    return XRING_VCODEC_VCMD_OK;
}

static inline int xring_vcodec_vcmd_ring_complete(struct XringVcodecVcmdRing *r,
                                                  uint32_t irq_status,
                                                  uint32_t hw_cnt,
                                                  uint32_t *out_done)
{
    uint32_t delta, done = 0u;
    uint8_t err = 0u;
    if (!r) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (r->in_flight == 0u) {
        if (out_done) *out_done = 0u;
        return XRING_VCODEC_VCMD_ERR_EMPTY;
    }
    if ((irq_status & (XRING_VCODEC_VCMD_IRQ_BUS_ERR | XRING_VCODEC_VCMD_IRQ_CMD_ERR |
                       XRING_VCODEC_VCMD_IRQ_TIMEOUT | XRING_VCODEC_VCMD_IRQ_ABORT)) != 0u) {
        err = 1u;
    }
    delta = hw_cnt - r->last_hw_cnt;
    if (err != 0u && delta == 0u) delta = 1u;
    if (delta > r->in_flight) delta = r->in_flight;
    while (done < delta) {
        uint16_t id = r->order[r->head];
        r->slots[id].state = 0u; /* immediately recycle completed slot */
        r->slots[id].exe_err = (done + 1u == delta) ? err : 0u;
        r->head = (r->head + 1u) % r->slot_count;
        r->in_flight--;
        r->completed_total++;
        done++;
    }
    r->last_hw_cnt = hw_cnt;
    if (out_done) *out_done = done;
    return XRING_VCODEC_VCMD_OK;
}

/* ============================================================================
 * 7. Preflight Probe 1, Controlled VENC Probe 2 & Active Hardware Bridge
 * ============================================================================ */

struct XringVcodecPreflightOps {
    uint32_t (*vote_mng_rd32)(void *ctx, uint32_t off);
    uint32_t (*dvs_media_rd32)(void *ctx, uint32_t off);
    xring_vcodec_smc_fn smc;
    void *smc_ctx;
    void *ctx;
};

struct XringVcodecPreflightResult {
    int status;
    uint32_t vote_en;
    uint32_t vote_ack;
    bool vote_arb2_idle;
    bool low_temp;
    uint32_t venc_ch3_volt;
    uint32_t vdec_ch1_volt;
    int ffa_rc;
    uint32_t ffa_version;
    bool xsp1_online;
    uint32_t protected_mmio_touches; /* Invariant: 0 */
};

static inline int xring_vcodec_run_preflight(const struct XringVcodecPreflightOps *ops,
                                             struct XringVcodecPreflightResult *out)
{
    struct XringVcodecFfaClient ffa;
    uint32_t lt_raw, rec_raw;

    if (!ops || !ops->vote_mng_rd32 || !ops->dvs_media_rd32 || !ops->smc || !out) {
        return -1;
    }
    xring_msmmu_memzero(out, sizeof(*out));
    out->vote_en = ops->vote_mng_rd32(ops->ctx, XRING_VCODEC_VOTE_M1_EN_OFF);
    out->vote_ack = ops->vote_mng_rd32(ops->ctx, XRING_VCODEC_VOTE_M1_ACK_OFF);
    out->vote_arb2_idle = (out->vote_ack != 0xFFFFFFFFu) &&
                          ((out->vote_ack & XRING_VCODEC_VOTE_ARB2_BIT) != 0u);

    lt_raw = ops->dvs_media_rd32(ops->ctx, XRING_VCODEC_DVS_LOWTEMP_OFF);
    rec_raw = ops->dvs_media_rd32(ops->ctx, XRING_VCODEC_DVS_RECORD_OFF);
    if (lt_raw != 0xFFFFFFFFu) {
        out->low_temp = (((lt_raw & XRING_VCODEC_DVS_LOWTEMP_MASK) >> XRING_VCODEC_DVS_LOWTEMP_SHIFT) != 0u);
    }
    if (rec_raw != 0xFFFFFFFFu) {
        out->venc_ch3_volt = (rec_raw & XRING_VCODEC_DVS_VENC_REC_MASK) >> XRING_VCODEC_DVS_VENC_REC_SHIFT;
        out->vdec_ch1_volt = (rec_raw & XRING_VCODEC_DVS_VDEC_REC_MASK) >> XRING_VCODEC_DVS_VDEC_REC_SHIFT;
    }

    out->ffa_rc = xring_vcodec_ffa_init(&ffa, ops->smc, ops->smc_ctx);
    out->ffa_version = ffa.version;
    out->xsp1_online = (out->ffa_rc == 0 && ffa.initialized);

    if (out->vote_ack == 0xFFFFFFFFu || lt_raw == 0xFFFFFFFFu) {
        out->status = -2;
    } else if (!out->xsp1_online) {
        out->status = -3;
    } else {
        out->status = 0;
    }
    return out->status;
}

struct XringVcodecVencProbeOps {
    struct XringVcodecPreflightOps preflight;
    struct XringVcodecVencPmOps pm_ops;
    void *pm_ctx;
    uint32_t (*media2_crg_rd32)(void *ctx, uint32_t off);
    uint32_t (*smmu_rd32)(void *ctx, uint32_t off);
    uint32_t (*venc_rd32)(void *ctx, uint32_t win_off);
    void *ro_ctx;
};

struct XringVcodecVencProbeResult {
    struct XringVcodecPreflightResult preflight;
    int status;
    int power_on_rc;
    int power_off_rc;
    bool powered_off_clean;
    uint32_t pm_fail_stage;
    uint32_t last_vote_ack;
    uint32_t last_vote_msg2;
    uint32_t crg_clkgt0_ro;
    uint32_t crg_rst0_ro;
    uint32_t smmu_idr0;
    uint32_t smmu_idr1;
    uint32_t smmu_idr3;
    uint32_t smmu_idr5;
    bool smmu_idr_exact_match;
    bool smmu_caps_valid;
    struct XringMsmmuCaps smmu_caps;
    struct XringVcodecVcmdIdInfo vcmd_id;
    struct XringVcodecVceHwIdInfo vce_id;
    uint32_t fuse_swregs[XRING_VCODEC_VCE_FUSE_COUNT];
    uint32_t axife_hwcfg;
};

static inline int xring_vcodec_run_venc_probe(const struct XringVcodecVencProbeOps *ops,
                                              struct XringVcodecVencProbeResult *out)
{
    struct XringVcodecVencPmFsm fsm;
    uint32_t i, win_off = 0u;
    int rc;

    if (!ops || !ops->media2_crg_rd32 || !ops->smmu_rd32 || !ops->venc_rd32 || !out) {
        return -1;
    }
    xring_msmmu_memzero(out, sizeof(*out));

    rc = xring_vcodec_run_preflight(&ops->preflight, &out->preflight);
    if (rc != 0) {
        out->status = -10;
        return out->status;
    }
    rc = xring_vcodec_venc_pm_init(&fsm, &ops->pm_ops, ops->pm_ctx);
    if (rc != XRING_VCODEC_PM_OK) {
        out->status = -11;
        return out->status;
    }

    out->power_on_rc = xring_vcodec_venc_pm_power_on(&fsm, XRING_VCODEC_VENC_RATE_334M2_HZ);
    out->pm_fail_stage = fsm.fail_stage;
    out->last_vote_ack = fsm.last_vote_ack;
    out->last_vote_msg2 = fsm.last_vote_msg2;
    if (out->power_on_rc != XRING_VCODEC_PM_OK || !xring_vcodec_venc_mmio_allowed(&fsm)) {
        out->powered_off_clean = (fsm.state == XRING_VCODEC_VENC_PM_OFF);
        out->status = -12;
        return out->status;
    }

    /* Strictly READ-ONLY fingerprint capture while powered */
    out->crg_clkgt0_ro = ops->media2_crg_rd32(ops->ro_ctx, XRING_VCODEC_M2_CRG_CLKGT0_RO);
    out->crg_rst0_ro = ops->media2_crg_rd32(ops->ro_ctx, XRING_VCODEC_M2_CRG_RST0_RO);

    out->smmu_idr0 = ops->smmu_rd32(ops->ro_ctx, XRING_MSMMU_REG_IDR0);
    out->smmu_idr1 = ops->smmu_rd32(ops->ro_ctx, XRING_MSMMU_REG_IDR1);
    out->smmu_idr3 = ops->smmu_rd32(ops->ro_ctx, XRING_MSMMU_REG_IDR3);
    out->smmu_idr5 = ops->smmu_rd32(ops->ro_ctx, XRING_MSMMU_REG_IDR5);
    out->smmu_idr_exact_match = (out->smmu_idr0 == XRING_MSMMU_IDR0_LIVE) &&
                                (out->smmu_idr1 == XRING_MSMMU_IDR1_LIVE) &&
                                (out->smmu_idr3 == XRING_MSMMU_IDR3_LIVE) &&
                                (out->smmu_idr5 == XRING_MSMMU_IDR5_LIVE ||
                                 out->smmu_idr5 == XRING_MSMMU_IDR5_SILICON);
    (void)xring_msmmu_decode_caps(out->smmu_idr0, out->smmu_idr1,
                                  out->smmu_idr3, out->smmu_idr5, &out->smmu_caps);
    out->smmu_caps_valid = (xring_msmmu_validate_caps(&out->smmu_caps, XRING_MSMMU_MEDIA2_VENC) == XRING_MSMMU_OK);

    (void)xring_vcodec_decode_vcmd_hw_id(
        ops->venc_rd32(ops->ro_ctx, XRING_VCODEC_VENC_OFF_VCMD + XRING_VCODEC_VCMD_REG_HW_ID),
        &out->vcmd_id);
    (void)xring_vcodec_decode_vce_hw_id(
        ops->venc_rd32(ops->ro_ctx, XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_HW_ID),
        &out->vce_id);
    for (i = 0u; i < XRING_VCODEC_VCE_FUSE_COUNT; ++i) {
        if (xring_vcodec_validate_submod_offset(
                XRING_VCODEC_ENGINE_VENC, XRING_VCODEC_SUBMOD_MAIN,
                xring_vcodec_vce_fuse_swreg_idx(i) * 4u, &win_off) == XRING_VCODEC_REG_OK) {
            out->fuse_swregs[i] = ops->venc_rd32(ops->ro_ctx, win_off);
        }
    }
    out->axife_hwcfg = ops->venc_rd32(ops->ro_ctx, XRING_VCODEC_VENC_OFF_AXIFE0 + XRING_VCODEC_AXIFE_REG_HWCFG);

    out->power_off_rc = xring_vcodec_venc_pm_power_off(&fsm);
    out->pm_fail_stage = fsm.fail_stage;
    out->last_vote_ack = fsm.last_vote_ack;
    out->last_vote_msg2 = fsm.last_vote_msg2;
    out->powered_off_clean = (out->power_off_rc == XRING_VCODEC_PM_OK) &&
                             (fsm.state == XRING_VCODEC_VENC_PM_OFF);

    if (!out->powered_off_clean) {
        out->status = -13;
    } else if (!out->vcmd_id.valid || !out->vce_id.valid || !out->smmu_caps_valid) {
        out->status = -14;
    } else {
        out->status = 0;
    }
    return out->status;
}

/* Unified Hardware Video Codec Bridge (SMMUv3 16K + Dual VCMD Ring) */
struct XringVcodecBridgeInitParams {
    enum XringVcodecEngine engine;
    struct XringMsmmuCtxInitParams smmu_params;
    uint32_t vcmd_slots;
};

struct XringVcodecBridge {
    bool initialized;
    enum XringVcodecEngine engine;
    struct XringMsmmuContext smmu;
    struct XringVcodecVcmdRing vcmd_ring;
    uint32_t jobs_submitted;
    uint32_t jobs_completed;
};

struct XringVcodecVencJob {
    uint64_t in_y_iova;
    uint64_t in_y_size;
    uint64_t in_uv_iova;
    uint64_t in_uv_size;
    uint64_t out_bs_iova;
    uint64_t out_bs_size;
    uint64_t status_iova;
    uint32_t *cmdbuf_va;
    uint64_t cmdbuf_iova;
    uint32_t cmdbuf_cap_bytes;
};

struct XringVcodecVdecJob {
    uint64_t in_bs_iova;
    uint64_t in_bs_size;
    uint64_t out_pic_iova;
    uint64_t out_pic_size;
    uint64_t status_iova;
    uint32_t *cmdbuf_va;
    uint64_t cmdbuf_iova;
    uint32_t cmdbuf_cap_bytes;
};

static inline int xring_vcodec_bridge_init(struct XringVcodecBridge *br,
                                           const struct XringVcodecBridgeInitParams *p)
{
    int rc;
    if (!br || !p) return -1;
    xring_msmmu_memzero(br, sizeof(*br));
    br->engine = p->engine;
    rc = xring_msmmu_ctx_init(&br->smmu, &p->smmu_params);
    if (rc != XRING_MSMMU_OK) return rc;
    rc = xring_vcodec_vcmd_ring_init(&br->vcmd_ring, p->vcmd_slots ? p->vcmd_slots : 16u);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;
    br->initialized = true;
    return 0;
}

static inline int xring_vcodec_bridge_submit_venc(struct XringVcodecBridge *br,
                                                  const struct XringVcodecVencJob *job,
                                                  uint16_t *out_id,
                                                  uint32_t *out_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint16_t id = 0u;
    uint32_t out_lo[1], out_hi[1], in_lo[3], in_hi[3];
    uint32_t instrs = 0u, used_bytes;
    uint32_t *patched_jmp = NULL;
    int rc;

    if (!br || !br->initialized || !job || !job->cmdbuf_va || !out_id) return -1;
    if ((rc = xring_vcodec_validate_dma_iova(job->in_y_iova, job->in_y_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->in_uv_iova, job->in_uv_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->out_bs_iova, job->out_bs_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->status_iova, 2048ULL, 16u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->cmdbuf_iova, job->cmdbuf_cap_bytes, 16u)) != 0) return rc;

    rc = xring_vcodec_vcmd_ring_reserve(&br->vcmd_ring, &id);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    rc = xring_vcodec_vcmd_init(&b, job->cmdbuf_va, job->cmdbuf_cap_bytes);
    if (rc != XRING_VCODEC_VCMD_OK) { br->vcmd_ring.slots[id].state = 0u; return rc; }

    out_lo[0] = (uint32_t)(job->out_bs_iova & 0xFFFFFFFFULL);
    out_hi[0] = (uint32_t)(job->out_bs_iova >> 32);
    in_lo[0] = (uint32_t)(job->in_y_iova & 0xFFFFFFFFULL);
    in_lo[1] = (uint32_t)(job->in_uv_iova & 0xFFFFFFFFULL);
    in_lo[2] = in_lo[1];
    in_hi[0] = (uint32_t)(job->in_y_iova >> 32);
    in_hi[1] = (uint32_t)(job->in_uv_iova >> 32);
    in_hi[2] = in_hi[1];

    rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_OUT_LSB * 4u), out_lo, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_OUT_MSB * 4u), out_hi, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_IN_Y_LSB * 4u), in_lo, 3u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_IN_Y_MSB * 4u), in_hi, 3u);
    if (rc == 0) rc = xring_vcodec_vcmd_stall(&b, XRING_VCODEC_VCMD_VCE_RDY_MASK);
    if (rc == 0) rc = xring_vcodec_vcmd_clrint(&b, XRING_VCODEC_VCMD_CLRINT_RW1C,
                                               (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_INTERRUPT), 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)XRING_VCODEC_VENC_OFF_MAIN, 64u, job->status_iova);
    if (rc == 0) rc = xring_vcodec_vcmd_jmp(&b, false, true, 0ULL, 0u, 0u);
    if (rc != 0 || xring_vcodec_vcmd_verify_stream(b.buf, b.used_words, &instrs) != 0) {
        br->vcmd_ring.slots[id].state = 0u;
        return rc ? rc : XRING_VCODEC_VCMD_ERR_OPCODE;
    }

    used_bytes = b.used_words * 4u;
    if (!br->smmu.cohacc && br->smmu.cache_clean) {
        br->smmu.cache_clean(br->smmu.cache_ctx, job->cmdbuf_va, used_bytes);
        br->smmu.cache_clean_ops++;
    }

    rc = xring_vcodec_vcmd_ring_submit(&br->vcmd_ring, id, job->cmdbuf_va,
                                       job->cmdbuf_iova, used_bytes, b.jmp_word_off, &patched_jmp);
    if (rc != 0) { br->vcmd_ring.slots[id].state = 0u; return rc; }

    if (patched_jmp && !br->smmu.cohacc && br->smmu.cache_clean) {
        br->smmu.cache_clean(br->smmu.cache_ctx, patched_jmp, 16u);
        br->smmu.cache_clean_ops++;
    }
    br->jobs_submitted++;
    *out_id = id;
    if (out_bytes) *out_bytes = used_bytes;
    return 0;
}

/* Build guaranteed-completing VENC VCMD DMA round-trip (WREG IOVAs + RREG status + END;
 * never sets enc_enable / STALL so live silicon exercises media2_smmu + VCMD + VC9000E
 * register DMA cleanly without stalling on unconfigured 512-SWREG CABAC state). */
static inline int xring_vcodec_build_venc_dma_roundtrip_cmdbuf(const struct XringVcodecVencJob *job,
                                                               uint32_t *out_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t out_lo[1], out_hi[1], in_lo[3], in_hi[3];
    uint32_t instrs = 0u;
    int rc;

    if (!job || !job->cmdbuf_va || !out_bytes) return -1;
    if ((rc = xring_vcodec_validate_dma_iova(job->in_y_iova, job->in_y_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->in_uv_iova, job->in_uv_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->out_bs_iova, job->out_bs_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->status_iova, 2048ULL, 16u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->cmdbuf_iova, job->cmdbuf_cap_bytes, 64u)) != 0) return rc;

    rc = xring_vcodec_vcmd_init(&b, job->cmdbuf_va, job->cmdbuf_cap_bytes);
    if (rc != 0) return rc;

    out_lo[0] = (uint32_t)(job->out_bs_iova & 0xFFFFFFFFULL);
    out_hi[0] = (uint32_t)(job->out_bs_iova >> 32);
    in_lo[0] = (uint32_t)(job->in_y_iova & 0xFFFFFFFFULL);
    in_lo[1] = (uint32_t)(job->in_uv_iova & 0xFFFFFFFFULL);
    in_lo[2] = in_lo[1];
    in_hi[0] = (uint32_t)(job->in_y_iova >> 32);
    in_hi[1] = (uint32_t)(job->in_uv_iova >> 32);
    in_hi[2] = in_hi[1];

    rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_OUT_LSB * 4u), out_lo, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_OUT_MSB * 4u), out_hi, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_IN_Y_LSB * 4u), in_lo, 3u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_SWREG_IN_Y_MSB * 4u), in_hi, 3u);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)XRING_VCODEC_VENC_OFF_MAIN, 64u, job->status_iova);
    if (rc == 0) rc = xring_vcodec_vcmd_end(&b);
    if (rc != 0 || xring_vcodec_vcmd_verify_stream(b.buf, b.used_words, &instrs) != 0) {
        return rc ? rc : XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_bytes = b.used_words * 4u;
    return 0;
}

/* Build strictly read-only 1-shot VENC VCMD RREG(VC9000E HW_ID) + END smoke
 * command buffer to verify end-to-end VCMD -> TBU4 -> media2_smmu -> DRAM DMA. */
static inline int xring_vcodec_build_venc_id_rreg_cmdbuf(uint32_t *cmdbuf_va,
                                                         uint64_t cmdbuf_iova,
                                                         uint32_t cmdbuf_cap_bytes,
                                                         uint64_t status_iova,
                                                         uint32_t *out_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t instrs = 0u;
    int rc;

    if (!cmdbuf_va || !out_bytes) return -1;
    if ((rc = xring_vcodec_validate_dma_iova(cmdbuf_iova, cmdbuf_cap_bytes, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(status_iova, 64ULL, 16u)) != 0) return rc;

    rc = xring_vcodec_vcmd_init(&b, cmdbuf_va, cmdbuf_cap_bytes);
    if (rc != 0) return rc;
    rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VENC_OFF_MAIN + XRING_VCODEC_VCE_REG_HW_ID),
                                1u, status_iova);
    if (rc == 0) rc = xring_vcodec_vcmd_end(&b);
    if (rc != 0 || xring_vcodec_vcmd_verify_stream(b.buf, b.used_words, &instrs) != 0 || instrs != 2u) {
        return rc ? rc : XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_bytes = b.used_words * 4u;
    return 0;
}

/* Build verified VDEC (VC9000D) VCMD command stream (Main +0x0800, VCD_FRAME_RDY=0x0100) */
static inline int xring_vcodec_build_vdec_cmdbuf(const struct XringVcodecVdecJob *job,
                                                 uint32_t *out_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t bs_pair[2], pic_pair[2];
    uint32_t instrs = 0u;
    int rc;

    if (!job || !job->cmdbuf_va || !out_bytes) return -1;
    if ((rc = xring_vcodec_validate_dma_iova(job->in_bs_iova, job->in_bs_size, 16u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->out_pic_iova, job->out_pic_size, 64u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->status_iova, 2048ULL, 16u)) != 0) return rc;
    if ((rc = xring_vcodec_validate_dma_iova(job->cmdbuf_iova, job->cmdbuf_cap_bytes, 16u)) != 0) return rc;

    rc = xring_vcodec_vcmd_init(&b, job->cmdbuf_va, job->cmdbuf_cap_bytes);
    if (rc != 0) return rc;

    bs_pair[0] = (uint32_t)(job->in_bs_iova >> 32);
    bs_pair[1] = (uint32_t)(job->in_bs_iova & 0xFFFFFFFFULL);
    pic_pair[0] = (uint32_t)(job->out_pic_iova >> 32);
    pic_pair[1] = (uint32_t)(job->out_pic_iova & 0xFFFFFFFFULL);

    rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_IN_BS_MSB * 4u), bs_pair, 2u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_SWREG_OUT_PIC_MSB * 4u), pic_pair, 2u);
    if (rc == 0) rc = xring_vcodec_vcmd_stall(&b, XRING_VCODEC_VCMD_VCD_RDY_MASK);
    if (rc == 0) rc = xring_vcodec_vcmd_clrint(&b, XRING_VCODEC_VCMD_CLRINT_RW1C,
                                               (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT), 0x100u);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)XRING_VCODEC_VDEC_OFF_MAIN, 64u, job->status_iova);
    if (rc == 0) rc = xring_vcodec_vcmd_jmp(&b, false, true, 0ULL, 0u, 0u);
    if (rc != 0 || xring_vcodec_vcmd_verify_stream(b.buf, b.used_words, &instrs) != 0) {
        return rc ? rc : XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_bytes = b.used_words * 4u;
    return 0;
}

static inline int xring_vcodec_bridge_complete(struct XringVcodecBridge *br,
                                               uint32_t irq_status,
                                               uint32_t hw_exe_count,
                                               void *status_va,
                                               size_t status_bytes,
                                               void *out_dma_va,
                                               size_t out_dma_bytes,
                                               uint32_t *out_done)
{
    uint32_t done = 0u;
    int rc;

    if (!br || !br->initialized) return -1;
    if (!br->smmu.cohacc && br->smmu.cache_inval) {
        if (status_va && status_bytes > 0u) {
            br->smmu.cache_inval(br->smmu.cache_ctx, status_va, status_bytes);
            br->smmu.cache_inval_ops++;
        }
        if (out_dma_va && out_dma_bytes > 0u) {
            br->smmu.cache_inval(br->smmu.cache_ctx, out_dma_va, out_dma_bytes);
            br->smmu.cache_inval_ops++;
        }
    }
    rc = xring_vcodec_vcmd_ring_complete(&br->vcmd_ring, irq_status, hw_exe_count, &done);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;
    br->jobs_completed += done;
    if (out_done) *out_done = done;
    return 0;
}

/* Clean-room VDEC VCMD 1-shot RREG probe builder: reads VCMD+0x00 (1 reg),
 * VC9000D main +0x0800 (64 regs: HW_ID 0x9001, CFG_STAT 23, SYNTH_CFG 50/54/56/60),
 * and VC9000D HW_BUILD_ID +0x0800+309*4 (2 regs) into dst_ba (+0x000/+0x100/+0x200),
 * then terminates with END (56 bytes = 7 x 64-bit words, works in both Stage-1 & Bypass). */
static inline int xring_vcodec_build_vdec_rreg_probe_cmdbuf(uint32_t *cmd_va,
                                                            uint32_t cap_bytes,
                                                            uint64_t dst_ba,
                                                            uint32_t *out_cmd_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t instrs = 0u, used_bytes;
    int rc;

    if (!cmd_va || !out_cmd_bytes || dst_ba == 0ULL || (dst_ba & 0x3FULL) != 0ULL) {
        return XRING_VCODEC_VCMD_ERR_INVAL;
    }
    if (dst_ba > ((1ULL << 40) - 0x208ULL)) {
        return XRING_VCODEC_REG_ERR_DMA_FENCE;
    }
    rc = xring_vcodec_vcmd_init(&b, cmd_va, cap_bytes);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    /* 1. RREG 1 reg from VCMD +0x0000 -> dst_ba + 0x0000 */
    rc = xring_vcodec_vcmd_rreg(&b, XRING_VCODEC_VDEC_OFF_VCMD, 1u, dst_ba + 0x0000ULL);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;
    /* 2. RREG 64 regs from VC9000D main +0x0800 -> dst_ba + 0x0100 */
    rc = xring_vcodec_vcmd_rreg(&b, XRING_VCODEC_VDEC_OFF_MAIN, 64u, dst_ba + 0x0100ULL);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;
    /* 3. RREG 2 regs from VC9000D HW_BUILD_ID (+0x0800 + 309*4) -> dst_ba + 0x0200 */
    rc = xring_vcodec_vcmd_rreg(&b,
                                (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN +
                                           XRING_VCODEC_VCD_SWREG_BUILD_ID * 4u),
                                2u, dst_ba + 0x0200ULL);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;
    /* 4. Terminate with END */
    rc = xring_vcodec_vcmd_end(&b);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    used_bytes = b.used_words * 4u;
    rc = xring_vcodec_vcmd_verify_stream(cmd_va, b.used_words, &instrs);
    if (rc != XRING_VCODEC_VCMD_OK || instrs != 4u) {
        return XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_cmd_bytes = used_bytes;
    return XRING_VCODEC_VCMD_OK;
}

/* ============================================================================
 * 8. Freestanding Single-Line diag.vcodec Formatter (Zero libc / Zero CRLF)
 * ============================================================================ */

struct XringVcodecDiagSnap {
    uint32_t hw_mode;
    bool is_qemu;
    bool selftest_ok;
    bool preflight_ok;
    bool venc_probe_ok;
    bool hw_bridge_ready;
    bool vdec_display_preserved;
    uint32_t smc_c00_blocked;
    uint32_t hw_mmio_touches;
    uint32_t smmu_idr0;
    uint32_t smmu_idr5;
    uint32_t vcmd_hw_id;
    uint32_t vce_hw_id;
    uint32_t jobs_submitted;
    uint32_t jobs_completed;
    uint32_t cache_clean_ops;
    uint32_t cache_inval_ops;
    bool dma_loopback_ok;
    uint32_t last_fail_stage;
    int32_t last_fail_rc;
    uint32_t last_smmu_cr0;
    uint32_t last_smmu_cons;
    uint32_t last_smmu_gerr;
    uint32_t last_vote_ack;
    uint32_t last_vote_msg2;
    uint32_t vcd_hw_id;
    uint32_t vcd_build_id;
    uint32_t vdec_dma_mode; /* 0=none, 1=stage1, 2=bypass */
    /* Slice 2A-1 (vcodec.hw=6): VC9000D H.264 IDR decode + NV12 CRC-32 */
    bool s2a1_ran;
    bool s2a1_pass;
    bool s2a1_crc_match;
    uint32_t s2a1_dec_swreg1;
    uint32_t s2a1_y_crc32;
    uint32_t s2a1_uv_crc32;
    uint32_t s2a1_nv12_crc32;
    uint32_t s2a1_dt_us;
    int32_t s2a1_err;
    /* Slice 2B (vcodec.hw=7 HEVC Main 8b / vcodec.hw=8 HEVC Main10 10b) */
    bool s2b_ran;
    uint8_t s2b_mode; /* 7 or 8 */
    bool s2b_pass;
    bool s2b_crc_match;
    uint32_t s2b_dec_swreg1;
    uint32_t s2b_y_crc32;
    uint32_t s2b_uv_crc32;
    uint32_t s2b_full_crc32;
    uint32_t s2b_dt_us;
    int32_t s2b_err;
};

static inline void xring_vcodec_fmt_str(char *dst, size_t cap, size_t *pos, const char *s)
{
    if (!dst || !pos || !s || cap == 0u) return;
    while (*s != '\0' && (*pos + 1u) < cap) {
        char c = *s++;
        if (c == '\r' || c == '\n') c = ' ';
        dst[(*pos)++] = c;
    }
}

static inline void xring_vcodec_fmt_u32(char *dst, size_t cap, size_t *pos, uint32_t v)
{
    char tmp[16];
    uint32_t n = 0u;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && (*pos + 1u) < cap) {
        dst[(*pos)++] = tmp[--n];
    }
}

static inline void xring_vcodec_fmt_i32(char *dst, size_t cap, size_t *pos, int32_t v)
{
    uint32_t mag;
    if (v < 0) {
        xring_vcodec_fmt_str(dst, cap, pos, "-");
        mag = (uint32_t)(-(v + 1)) + 1u;
    } else {
        mag = (uint32_t)v;
    }
    xring_vcodec_fmt_u32(dst, cap, pos, mag);
}

static inline void xring_vcodec_fmt_hex_n(char *dst, size_t cap, size_t *pos, uint32_t v, uint32_t nibbles)
{
    static const char kHex[16] = {
        '0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'
    };
    uint32_t i;
    for (i = 0u; i < nibbles; ++i) {
        uint32_t shift = (nibbles - 1u - i) * 4u;
        if ((*pos + 1u) >= cap) break;
        dst[(*pos)++] = kHex[(v >> shift) & 0xFu];
    }
}

static inline void xring_vcodec_fmt_hex32(char *dst, size_t cap, size_t *pos, uint32_t v)
{
    xring_vcodec_fmt_str(dst, cap, pos, "0x");
    xring_vcodec_fmt_hex_n(dst, cap, pos, v, 8u);
}

static inline size_t xring_vcodec_format_diag_line(const struct XringVcodecDiagSnap *s,
                                                   char *out,
                                                   size_t cap)
{
    size_t pos = 0u;
    if (!s || !out || cap == 0u) return 0u;

    xring_vcodec_fmt_str(out, cap, &pos, "vcodec.hw=");      xring_vcodec_fmt_u32(out, cap, &pos, s->hw_mode);
    xring_vcodec_fmt_str(out, cap, &pos, " qemu=");          xring_vcodec_fmt_u32(out, cap, &pos, s->is_qemu ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " st=");            xring_vcodec_fmt_u32(out, cap, &pos, s->selftest_ok ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " pf=");            xring_vcodec_fmt_u32(out, cap, &pos, s->preflight_ok ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " probe=");         xring_vcodec_fmt_u32(out, cap, &pos, s->venc_probe_ok ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " ready=");         xring_vcodec_fmt_u32(out, cap, &pos, s->hw_bridge_ready ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " m1disp=");        xring_vcodec_fmt_u32(out, cap, &pos, s->vdec_display_preserved ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " smcC00=");        xring_vcodec_fmt_u32(out, cap, &pos, s->smc_c00_blocked);
    xring_vcodec_fmt_str(out, cap, &pos, " mmio=");          xring_vcodec_fmt_u32(out, cap, &pos, s->hw_mmio_touches);
    xring_vcodec_fmt_str(out, cap, &pos, " idr0=");          xring_vcodec_fmt_hex32(out, cap, &pos, s->smmu_idr0);
    xring_vcodec_fmt_str(out, cap, &pos, " idr5=");          xring_vcodec_fmt_hex32(out, cap, &pos, s->smmu_idr5);
    xring_vcodec_fmt_str(out, cap, &pos, " vcmd=");          xring_vcodec_fmt_hex32(out, cap, &pos, s->vcmd_hw_id);
    xring_vcodec_fmt_str(out, cap, &pos, " vce=");           xring_vcodec_fmt_hex32(out, cap, &pos, s->vce_hw_id);
    xring_vcodec_fmt_str(out, cap, &pos, " jobs=");          xring_vcodec_fmt_u32(out, cap, &pos, s->jobs_submitted);
    xring_vcodec_fmt_str(out, cap, &pos, "/");               xring_vcodec_fmt_u32(out, cap, &pos, s->jobs_completed);
    xring_vcodec_fmt_str(out, cap, &pos, " coh0=");          xring_vcodec_fmt_u32(out, cap, &pos, s->cache_clean_ops);
    xring_vcodec_fmt_str(out, cap, &pos, "/");               xring_vcodec_fmt_u32(out, cap, &pos, s->cache_inval_ops);
    xring_vcodec_fmt_str(out, cap, &pos, " dma=");           xring_vcodec_fmt_u32(out, cap, &pos, s->dma_loopback_ok ? 1u : 0u);
    xring_vcodec_fmt_str(out, cap, &pos, " err=");           xring_vcodec_fmt_u32(out, cap, &pos, s->last_fail_stage);
    xring_vcodec_fmt_str(out, cap, &pos, ":");               xring_vcodec_fmt_i32(out, cap, &pos, s->last_fail_rc);
    xring_vcodec_fmt_str(out, cap, &pos, " cr0=0x");         xring_vcodec_fmt_hex_n(out, cap, &pos, s->last_smmu_cr0, 2u);
    xring_vcodec_fmt_str(out, cap, &pos, " cons=");          xring_vcodec_fmt_hex32(out, cap, &pos, s->last_smmu_cons);
    xring_vcodec_fmt_str(out, cap, &pos, " gerr=0x");        xring_vcodec_fmt_hex_n(out, cap, &pos, s->last_smmu_gerr, 4u);
    xring_vcodec_fmt_str(out, cap, &pos, " vack=0x");        xring_vcodec_fmt_hex_n(out, cap, &pos, s->last_vote_ack, 2u);
    xring_vcodec_fmt_str(out, cap, &pos, "/");               xring_vcodec_fmt_hex_n(out, cap, &pos, s->last_vote_msg2, 2u);
    if (s->vcd_hw_id != 0u || s->vdec_dma_mode != 0u) {
        xring_vcodec_fmt_str(out, cap, &pos, " vcd=");       xring_vcodec_fmt_hex32(out, cap, &pos, s->vcd_hw_id);
        xring_vcodec_fmt_str(out, cap, &pos, " vdb=");       xring_vcodec_fmt_hex32(out, cap, &pos, s->vcd_build_id);
        xring_vcodec_fmt_str(out, cap, &pos, " vdma=");      xring_vcodec_fmt_u32(out, cap, &pos, s->vdec_dma_mode);
    }
    if (s->s2a1_ran) {
        xring_vcodec_fmt_str(out, cap, &pos, " s2a1=");      xring_vcodec_fmt_str(out, cap, &pos, s->s2a1_pass ? "PASS" : "FAIL");
        xring_vcodec_fmt_str(out, cap, &pos, " sw1=");       xring_vcodec_fmt_hex32(out, cap, &pos, s->s2a1_dec_swreg1);
        xring_vcodec_fmt_str(out, cap, &pos, " y_crc=");     xring_vcodec_fmt_hex32(out, cap, &pos, s->s2a1_y_crc32);
        xring_vcodec_fmt_str(out, cap, &pos, " uv_crc=");    xring_vcodec_fmt_hex32(out, cap, &pos, s->s2a1_uv_crc32);
        xring_vcodec_fmt_str(out, cap, &pos, " match=");     xring_vcodec_fmt_u32(out, cap, &pos, s->s2a1_crc_match ? 1u : 0u);
        xring_vcodec_fmt_str(out, cap, &pos, " dt_us=");     xring_vcodec_fmt_u32(out, cap, &pos, s->s2a1_dt_us);
        xring_vcodec_fmt_str(out, cap, &pos, " s2err=");     xring_vcodec_fmt_i32(out, cap, &pos, s->s2a1_err);
    }
    if (s->s2b_ran) {
        xring_vcodec_fmt_str(out, cap, &pos, " s2b");        xring_vcodec_fmt_u32(out, cap, &pos, (uint32_t)s->s2b_mode);
        xring_vcodec_fmt_str(out, cap, &pos, "=");           xring_vcodec_fmt_str(out, cap, &pos, s->s2b_pass ? "PASS" : "FAIL");
        xring_vcodec_fmt_str(out, cap, &pos, " sw1=");       xring_vcodec_fmt_hex32(out, cap, &pos, s->s2b_dec_swreg1);
        xring_vcodec_fmt_str(out, cap, &pos, " full=");      xring_vcodec_fmt_hex32(out, cap, &pos, s->s2b_full_crc32);
        xring_vcodec_fmt_str(out, cap, &pos, " match=");     xring_vcodec_fmt_u32(out, cap, &pos, s->s2b_crc_match ? 1u : 0u);
        xring_vcodec_fmt_str(out, cap, &pos, " dt_us=");     xring_vcodec_fmt_u32(out, cap, &pos, s->s2b_dt_us);
        xring_vcodec_fmt_str(out, cap, &pos, " err=");       xring_vcodec_fmt_i32(out, cap, &pos, s->s2b_err);
    }
    out[pos] = '\0';
    return pos;
}

/* ============================================================================
 * 10. VideoToolbox Paravirt Encoder-Only Scope & Decode-Daemon Guard (v1.2)
 *
 * Wave 2.3 live silicon proved that publishing AppleVideoToolboxParavirtualizationDriver
 * to decode/playback daemons (mediaplaybackd, VTDecoderXPCService, WebKit.GPU) flips
 * _VTParavirtualizationIsRunningInGuest()=true across ALL VideoToolbox decode paths,
 * hijacking iPadOS's working 10-core software H.264/HEVC decoder (Safari/Bilibili black
 * screen + 0.00KB/s). Even when vtpv.enable=1 is explicitly enabled for encoder testing,
 * decode/browser processes MUST be rejected cleanly in newUserClient() (accounting for
 * XNU's 15-character MAXCOMLEN truncation in proc_selfname()).
 * ============================================================================ */

#define XRING_VCODEC_VTPV_ENC_GRANT_PROCS \
    "VTEncoderXPCService,mediaserverd,avconferenced,replayd,vt_enc_probe,unixnu-vt-enc-probe"

static inline bool xring_vcodec_str_contains(const char *haystack, const char *needle)
{
    size_t i, j;
    if (!haystack || !needle || needle[0] == '\0') {
        return false;
    }
    for (i = 0u; haystack[i] != '\0'; ++i) {
        for (j = 0u; needle[j] != '\0' && haystack[i + j] == needle[j]; ++j) {
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

static inline bool xring_vcodec_vtpv_client_is_decode_only(const char *proc_name)
{
    if (!proc_name || proc_name[0] == '\0') {
        return false;
    }
    /* Match both full names and XNU 15-char MAXCOMLEN p_comm truncations
     * (e.g., "VTDecoderXPCSer", "com.apple.WebKi", "mediaplaybackd"). */
    return xring_vcodec_str_contains(proc_name, "VTDecoderXPC") ||
           xring_vcodec_str_contains(proc_name, "mediaplaybackd") ||
           xring_vcodec_str_contains(proc_name, "com.apple.WebKi") ||
           xring_vcodec_str_contains(proc_name, "WebKit.GPU") ||
           xring_vcodec_str_contains(proc_name, "WebContent") ||
           xring_vcodec_str_contains(proc_name, "MobileSafari");
}

/* ============================================================================
 * 11. Android-Exact Two-Tier VC9000D/VCMD Fault Classification & Recovery (v2.4)
 *
 * Verified against stock Android xring_vdec.ko (abort_vcd @ 0xda8,
 * watchdog_stop_vcd @ 0xe3c, watchdog_stop_vcmd @ 0x1a6cc, xring_vdec_reset @
 * 0x1aa78, vcmd_reset_asic @ 0x4e98):
 *   - Case A (Soft VC9000D decode error, e.g. sw1=0x00010100 DEC_ERROR_INT with
 *     clean VCMD IRQ_END=1 and DEC_E=0): reset VCMD only (and clear any stray
 *     VC9000D IRQ bits). NEVER call AXIFEFlush, NEVER pulse MEDIA1_CRG RST0,
 *     NEVER unlink TBU0.
 *   - Case B (Hard VCMD timeout / BUS_ERR / CMD_ERR / ABORT, or VC9000D DEC_E
 *     stuck at 1, or VC9000D BUS/TIMEOUT error): stop VCMD, run abort_vcd() if
 *     DEC_E is still set, then execute a full ordered vdec_pm_power_off ->
 *     vdec_pm_power_on -> media1_smmu bypass -> TBU0 relink -> AXIFE enable ->
 *     VCMD reset cycle (NEVER pulsing RST0 while TBU0 is linked, and NEVER
 *     touching media1_subsys or DPU bits [22:6]).
 * ============================================================================ */

#define XRING_VCODEC_VCD_SW1_DEC_E           (1u << 0)
#define XRING_VCODEC_VCD_SW1_DEC_ABORT_E     (1u << 5)
#define XRING_VCODEC_VCD_SW1_DEC_IRQ         (1u << 8)
#define XRING_VCODEC_VCD_SW1_DEC_ABORT_INT   (1u << 11)
#define XRING_VCODEC_VCD_SW1_DEC_RDY_INT     (1u << 12)
#define XRING_VCODEC_VCD_SW1_DEC_BUS_INT     (1u << 13)
#define XRING_VCODEC_VCD_SW1_DEC_BUFFER_INT  (1u << 14)
#define XRING_VCODEC_VCD_SW1_DEC_ASO_INT     (1u << 15)
#define XRING_VCODEC_VCD_SW1_DEC_ERROR_INT   (1u << 16)
#define XRING_VCODEC_VCD_SW1_DEC_SLICE_INT   (1u << 17)
#define XRING_VCODEC_VCD_SW1_DEC_TIMEOUT_INT (1u << 18)
#define XRING_VCODEC_VCD_SW1_DEC_EXT_TO_INT  (1u << 21)
#define XRING_VCODEC_VCD_SW1_CLRINT_MASK     0x03FFFF00u
#define XRING_VCODEC_VCD_SW1_ANY_ERR_MASK \
    (XRING_VCODEC_VCD_SW1_DEC_ABORT_INT | XRING_VCODEC_VCD_SW1_DEC_BUS_INT | \
     XRING_VCODEC_VCD_SW1_DEC_BUFFER_INT | XRING_VCODEC_VCD_SW1_DEC_ASO_INT | \
     XRING_VCODEC_VCD_SW1_DEC_ERROR_INT | XRING_VCODEC_VCD_SW1_DEC_SLICE_INT | \
     XRING_VCODEC_VCD_SW1_DEC_TIMEOUT_INT | XRING_VCODEC_VCD_SW1_DEC_EXT_TO_INT)
#define XRING_VCODEC_VCD_SW1_HARD_ERR_MASK \
    (XRING_VCODEC_VCD_SW1_DEC_BUS_INT | XRING_VCODEC_VCD_SW1_DEC_TIMEOUT_INT | \
     XRING_VCODEC_VCD_SW1_DEC_EXT_TO_INT)
#define XRING_VCODEC_VCMD_IRQ_ERR_MASK \
    (XRING_VCODEC_VCMD_IRQ_BUS_ERR | XRING_VCODEC_VCMD_IRQ_CMD_ERR | \
     XRING_VCODEC_VCMD_IRQ_TIMEOUT | XRING_VCODEC_VCMD_IRQ_ABORT)
#define XRING_VCODEC_RREG_POISON_SENTINEL    0xDEADBEEFu

enum XringVcodecVdecFaultAction {
    XRING_VCODEC_FAULT_NONE             = 0,
    XRING_VCODEC_FAULT_SOFT_VCMD_RESET  = 1,
    XRING_VCODEC_FAULT_HARD_POWER_CYCLE = 2
};

struct XringVcodecVdecRecoverOps {
    int      (*vcmd_abort)(void *ctx); /* optional watchdog_stop_vcmd: VCMD+0x40=0x8, poll WORK_STATE==0; returns 0 if idle */
    void     (*vcmd_reset)(void *ctx); /* exact vcmd_reset_asic@0x4e98 (NO 0x70..0x74 VCARB clobber!) */
    uint32_t (*vcd_rd32)(void *ctx, uint32_t reg_off);
    void     (*vcd_wr32)(void *ctx, uint32_t reg_off, uint32_t val);
    int      (*smmu_enable_bypass)(void *ctx);
    void     (*udelay_fn)(void *ctx, uint32_t us);
    uint32_t abort_poll_limit; /* default 2000 x 10 us = 20 ms */
};

struct XringVcodecVdecRecoverResult {
    enum XringVcodecVdecFaultAction action;
    int      status;
    bool     vcmd_aborted;
    bool     vcmd_abort_idle;
    bool     vcd_aborted;
    bool     vcd_abort_cleared;
    bool     axife_flushed;
    int      axife_flush_rc;
    bool     power_cycled;
    int      power_off_rc;
    int      power_on_rc;
    int      smmu_bypass_rc;
    int      tbu0_relink_rc;
    int      axife_enable_rc;
    uint32_t vcmd_reset_count;
};

static inline enum XringVcodecVdecFaultAction xring_vcodec_vdec_classify_fault(
    uint32_t vcmd_irq, uint32_t rreg_sw1, uint32_t live_sw1)
{
    if ((vcmd_irq & XRING_VCODEC_VCMD_IRQ_END) == 0u ||
        (vcmd_irq & XRING_VCODEC_VCMD_IRQ_ERR_MASK) != 0u ||
        (live_sw1 & XRING_VCODEC_VCD_SW1_DEC_E) != 0u ||
        (rreg_sw1 & XRING_VCODEC_VCD_SW1_HARD_ERR_MASK) != 0u) {
        return XRING_VCODEC_FAULT_HARD_POWER_CYCLE;
    }
    if ((rreg_sw1 & XRING_VCODEC_VCD_SW1_DEC_RDY_INT) != 0u &&
        (rreg_sw1 & XRING_VCODEC_VCD_SW1_ANY_ERR_MASK) == 0u) {
        return XRING_VCODEC_FAULT_NONE;
    }
    return XRING_VCODEC_FAULT_SOFT_VCMD_RESET;
}

static inline int xring_vcodec_vdec_recover_fault(
    struct XringVcodecVdecPmFsm *fsm,
    const struct XringVcodecVdecRecoverOps *rops,
    void *rctx,
    uint32_t vcmd_irq,
    uint32_t rreg_sw1,
    uint32_t live_sw1,
    struct XringVcodecVdecRecoverResult *out)
{
    enum XringVcodecVdecFaultAction act;
    uint32_t i, limit;
    bool vcd_idle = true;
    bool rreg_valid;
    bool vcd_bus_err;

    if (!fsm || !rops || !rops->vcmd_reset || !rops->vcd_rd32 || !rops->vcd_wr32 ||
        !rops->smmu_enable_bypass || !out) {
        return -1;
    }
    xring_msmmu_memzero(out, sizeof(*out));
    act = xring_vcodec_vdec_classify_fault(vcmd_irq, rreg_sw1, live_sw1);
    out->action = act;
    rreg_valid = (rreg_sw1 != XRING_VCODEC_RREG_POISON_SENTINEL) &&
                 ((vcmd_irq & XRING_VCODEC_VCMD_IRQ_END) != 0u);
    vcd_bus_err = (rreg_valid && ((rreg_sw1 & XRING_VCODEC_VCD_SW1_DEC_BUS_INT) != 0u)) ||
                  ((live_sw1 & XRING_VCODEC_VCD_SW1_DEC_BUS_INT) != 0u);

    if (act == XRING_VCODEC_FAULT_NONE) {
        rops->vcmd_reset(rctx);
        out->vcmd_reset_count++;
        out->status = 0;
        return 0;
    }

    if (act == XRING_VCODEC_FAULT_SOFT_VCMD_RESET) {
        /* Case 1 (hantrovcmd_isr@0xd8d8): VCMD completed cleanly (IRQ_END=1) and
         * VC9000D is idle (DEC_E=0); clear any stray VCD IRQ and reset VCMD only.
         * NEVER touch AXIFEFlush, MEDIA1_CRG RST0, TBU0, or power domains. */
        if ((live_sw1 & XRING_VCODEC_VCD_SW1_CLRINT_MASK) != 0u) {
            rops->vcd_wr32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT,
                           live_sw1 & XRING_VCODEC_VCD_SW1_CLRINT_MASK);
        }
        rops->vcmd_reset(rctx);
        out->vcmd_reset_count++;
        out->status = 0;
        return 0;
    }

    /* Case 2 (True VCMD timeout / BUS_ERR / CMD_ERR / ABORT or stuck DEC_E):
     *   Step 2.1: watchdog_stop_vcmd (VCMD+0x40=0x8, poll WORK_STATE==0)
     *   Step 2.2: watchdog_stop_vcd  (MAIN+0x04 |= 0x20, poll DEC_E==0, write 0)
     *   Step 2.3: AXIFEFlush         (AXIFE+0x8C=1, poll +0x00[31])
     *   Step 2.4: If soft-idle & flush OK & no BUS_ERR -> vcmd_reset + AXIFEEnable;
     *             else full xring_vdec_reset@0x1aa78 ordered power-domain cycle
     *             (vdec_pm_power_off -> 100 us -> vdec_pm_power_on -> SMMU bypass ->
     *             TBU0 relink -> AXIFEEnable -> vcmd_reset). NEVER writes RST0_W1C! */
    if (rops->vcmd_abort) {
        out->vcmd_aborted = true;
        out->vcmd_abort_idle = (rops->vcmd_abort(rctx) == 0);
    } else {
        out->vcmd_abort_idle = true;
    }

    {
        uint32_t cur_sw1 = rops->vcd_rd32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT);
        if ((cur_sw1 & XRING_VCODEC_VCD_SW1_DEC_BUS_INT) != 0u) {
            vcd_bus_err = true;
        }
        if ((cur_sw1 & XRING_VCODEC_VCD_SW1_DEC_E) != 0u) {
            out->vcd_aborted = true;
            vcd_idle = false;
            rops->vcd_wr32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT,
                           cur_sw1 | XRING_VCODEC_VCD_SW1_DEC_ABORT_E);
            limit = rops->abort_poll_limit ? rops->abort_poll_limit : 2000u;
            for (i = 0u; i < limit; ++i) {
                uint32_t st = rops->vcd_rd32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT);
                if ((st & XRING_VCODEC_VCD_SW1_DEC_E) == 0u) {
                    out->vcd_abort_cleared = true;
                    vcd_idle = true;
                    break;
                }
                if (rops->udelay_fn) {
                    rops->udelay_fn(rctx, 10u);
                }
            }
            if (vcd_idle) {
                rops->vcd_wr32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT, 0u);
            }
        } else if ((cur_sw1 & XRING_VCODEC_VCD_SW1_CLRINT_MASK) != 0u) {
            rops->vcd_wr32(rctx, XRING_VCODEC_VCD_REG_INTERRUPT,
                           cur_sw1 & XRING_VCODEC_VCD_SW1_CLRINT_MASK);
        }
    }

    if (fsm->ops.axife_ctrl) {
        out->axife_flushed = true;
        out->axife_flush_rc = fsm->ops.axife_ctrl(fsm->ctx, false);
        fsm->axife_enabled = false;
    }

    /* Case 2A: Clean soft-idle recovery when VCMD & VCD aborted cleanly, AXIFE flushed,
     * and no VCMD/VCD BUS error occurred -> vcmd_reset + re-enable AXIFE without power cycle.
     * Note: ignore un-written 0xDEADBEEF RREG poison sentinel on VCMD timeout before RREG! */
    if (out->vcmd_abort_idle && vcd_idle && out->axife_flush_rc == 0 &&
        (vcmd_irq & XRING_VCODEC_VCMD_IRQ_BUS_ERR) == 0u &&
        !vcd_bus_err) {
        rops->vcmd_reset(rctx);
        out->vcmd_reset_count++;
        if (fsm->ops.axife_ctrl) {
            out->axife_enable_rc = fsm->ops.axife_ctrl(fsm->ctx, true);
            if (out->axife_enable_rc == 0) {
                fsm->axife_enabled = true;
                out->status = 0;
                return 0;
            }
        } else {
            out->status = 0;
            return 0;
        }
    }

    /* Case 2B: Full xring_vdec_reset@0x1aa78 ordered power-domain cycle */
    out->power_cycled = true;
    out->power_off_rc = xring_vcodec_vdec_pm_power_off(fsm);
    if (rops->udelay_fn) {
        rops->udelay_fn(rctx, 100u); /* xr_ip_regulator_gpc.c:97 GPC off-to-on margin */
    }
    out->power_on_rc  = xring_vcodec_vdec_pm_power_on(fsm);
    if (out->power_on_rc != XRING_VCODEC_PM_OK) {
        out->status = out->power_on_rc;
        return out->status;
    }

    /* Re-apply media1_smmu Global Bypass strictly with TBU0 unlinked, then relink TBU0 */
    if (fsm->tbu0_linked) {
        (void)fsm->ops.smmu_tbu0_ctrl(fsm->ctx, false, 2u, 3u, 0u);
        fsm->tbu0_linked = false;
    }
    out->smmu_bypass_rc = rops->smmu_enable_bypass(rctx);
    out->tbu0_relink_rc = (out->smmu_bypass_rc == XRING_MSMMU_OK)
                              ? fsm->ops.smmu_tbu0_ctrl(fsm->ctx, true, 2u, 3u, 1u)
                              : -1;
    if (out->tbu0_relink_rc == 0) {
        fsm->tbu0_linked = true;
    }
    if (out->smmu_bypass_rc != XRING_MSMMU_OK || out->tbu0_relink_rc != 0) {
        (void)xring_vcodec_vdec_pm_power_off(fsm);
        out->status = -5;
        return out->status;
    }

    if (fsm->ops.axife_ctrl) {
        out->axife_enable_rc = fsm->ops.axife_ctrl(fsm->ctx, true);
        if (out->axife_enable_rc != 0) {
            (void)xring_vcodec_vdec_pm_power_off(fsm);
            out->status = -6;
            return out->status;
        }
        fsm->axife_enabled = true;
    }

    rops->vcmd_reset(rctx);
    out->vcmd_reset_count++;
    out->status = 0;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_VCODEC_CORE_H */
