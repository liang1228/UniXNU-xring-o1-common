/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringVdecH264IdrCore.h — Clean-room pure C11 freestanding VC9000D (0x90011033,
 * bld=0x1FDE) H.264 High10-mode (DEC_MODE=0x0F) single IDR frame decoder &
 * PPU0 raster NV12 (420v) + IEEE CRC-32 verifier for XRING O1 (violin / O81A).
 *
 * Zero libc dependencies, -mgeneral-regs-only -mstrict-align safe.
 * All SWREG offsets, PPU0 channel-0 fields (crop_step_rshift=1, shaper_bypass=1),
 * and VCMD opcodes (WREG/STALL/RREG/CLRINT/END) are verified against XRING O1
 * silicon behavior (bld=0x1FDE, syn50=0x00510000 -> H264HIGH10 only).
 */
#ifndef XRING_VDEC_H264_IDR_CORE_H
#define XRING_VDEC_H264_IDR_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringVcodecCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. VC9000D (0x90011033, bld=0x1FDE) H264HIGH10 & PPU0 Register Constants
 * ============================================================================ */

#define XRING_VC9000D_SWREG_COUNT           768u
#define XRING_VC9000D_DEC_MODE_H264_HIGH10  0x0Fu /* syn50 bit 20 (H264HIGH10_E=1, legacy H264_E=0) */

/* VC9000D swreg[1] interrupt & status bits */
#define XRING_VC9000D_SW1_DEC_E             (1u << 0)
#define XRING_VC9000D_SW1_DEC_IRQ_DIS       (1u << 4)
#define XRING_VC9000D_SW1_DEC_IRQ           (1u << 8)
#define XRING_VC9000D_SW1_DEC_ABORT_INT     (1u << 11)
#define XRING_VC9000D_SW1_DEC_RDY_INT       (1u << 12)
#define XRING_VC9000D_SW1_DEC_BUS_INT       (1u << 13)
#define XRING_VC9000D_SW1_DEC_BUFFER_INT    (1u << 14)
#define XRING_VC9000D_SW1_DEC_ASO_INT       (1u << 15)
#define XRING_VC9000D_SW1_DEC_ERROR_INT     (1u << 16)
#define XRING_VC9000D_SW1_DEC_SLICE_INT     (1u << 17)
#define XRING_VC9000D_SW1_DEC_TIMEOUT_INT   (1u << 18)
#define XRING_VC9000D_SW1_DEC_EXT_TO_INT    (1u << 21)
#define XRING_VC9000D_SW1_ERR_MASK          \
    (XRING_VC9000D_SW1_DEC_ABORT_INT | XRING_VC9000D_SW1_DEC_BUS_INT | \
     XRING_VC9000D_SW1_DEC_BUFFER_INT | XRING_VC9000D_SW1_DEC_ASO_INT | \
     XRING_VC9000D_SW1_DEC_ERROR_INT | XRING_VC9000D_SW1_DEC_SLICE_INT | \
     XRING_VC9000D_SW1_DEC_TIMEOUT_INT | XRING_VC9000D_SW1_DEC_EXT_TO_INT)
#define XRING_VC9000D_SW1_CLRINT_MASK       0x03FFFF00u

/* VDEC AXIFE offsets relative to VDEC0 AXIFE base (+0x0400) */
#define XRING_VC9000D_AXIFE_NONSEC_CFG_OFF  0x74u /* reg 0x1d */
#define XRING_VC9000D_AXIFE_QOS_CFG_OFF     0x88u /* reg 0x22 */

/* VC9000D Slice 2A-1 VCMD cmdbuf geometry (fits inside 1x 4 KiB page):
 * 4x AXIFE WREG(1)=8w + WREG(766)=768w + WREG(2)=4w + STALL=2w + 6x RREG=24w + CLRINT=2w + END=2w = 810w */
#define XRING_VDEC_S2A1_VCMD_WORDS          810u
#define XRING_VDEC_S2A1_VCMD_BYTES          (XRING_VDEC_S2A1_VCMD_WORDS * 4u)
#define XRING_VDEC_S2A1_VCMD_INSTRS         15u
#define XRING_VDEC_S2A1_STATUS_WORDS        8u

/* Deterministic 64x64 Baseline CAVLC single IDR frame golden parameters */
#define XRING_VDEC_S2A1_WIDTH               64u
#define XRING_VDEC_S2A1_HEIGHT              64u
#define XRING_VDEC_S2A1_Y_SIZE              (XRING_VDEC_S2A1_WIDTH * XRING_VDEC_S2A1_HEIGHT)
#define XRING_VDEC_S2A1_UV_SIZE             (XRING_VDEC_S2A1_Y_SIZE / 2u)
#define XRING_VDEC_S2A1_NV12_SIZE           (XRING_VDEC_S2A1_Y_SIZE + XRING_VDEC_S2A1_UV_SIZE)
#define XRING_VDEC_S2A1_IDR_SLICE_LEN       1604u
#define XRING_VDEC_S2A1_EXPECTED_Y_CRC32    0x79b2afb3u
#define XRING_VDEC_S2A1_EXPECTED_UV_CRC32   0x2ddd891cu
#define XRING_VDEC_S2A1_EXPECTED_NV12_CRC32 0x0eeb3218u

/* ============================================================================
 * 2. Embedded 64x64 H.264 Baseline CAVLC IDR Slice Annex-B Bitstream
 *    SHA-256: fe60c39501ebde5354c2034d516d8f9ed1d4fa0aa3d0f6248bc2513d14d17571
 * ============================================================================ */

static const uint8_t kXringVdecS2a1IdrSliceAnnexB[XRING_VDEC_S2A1_IDR_SLICE_LEN] = {
    0x00u, 0x00u, 0x00u, 0x01u, 0x65u, 0x88u, 0x84u, 0x3Fu, 0xC4u, 0x22u, 0x2Bu, 0x06u,
    0x04u, 0x21u, 0xA7u, 0x01u, 0x0Au, 0x32u, 0x10u, 0x00u, 0x0Bu, 0x5Au, 0x81u, 0x46u,
    0x94u, 0x00u, 0x12u, 0x85u, 0xE9u, 0xC7u, 0xE5u, 0x3Au, 0x97u, 0xC7u, 0xACu, 0x57u,
    0xFFu, 0x82u, 0xD6u, 0x41u, 0xC4u, 0x01u, 0x00u, 0x66u, 0x5Fu, 0xC9u, 0xA0u, 0x94u,
    0xCAu, 0x54u, 0x57u, 0x40u, 0x4Fu, 0x22u, 0xF0u, 0xCFu, 0x88u, 0x6Cu, 0x5Du, 0x4Au,
    0xE0u, 0xC5u, 0x9Eu, 0xC8u, 0x91u, 0xF6u, 0x61u, 0x6Au, 0xBDu, 0x8Cu, 0x7Fu, 0xF4u,
    0x16u, 0x36u, 0xE8u, 0x76u, 0xB8u, 0x26u, 0x9Du, 0xFDu, 0xF7u, 0x70u, 0xD2u, 0x0Cu,
    0x22u, 0x16u, 0x93u, 0xD0u, 0x7Au, 0xBDu, 0x74u, 0x9Cu, 0x18u, 0x54u, 0x29u, 0x27u,
    0x79u, 0xEAu, 0xF5u, 0x01u, 0xD2u, 0x10u, 0x89u, 0x8Au, 0x07u, 0x4Du, 0x7Fu, 0x7Cu,
    0xD0u, 0x34u, 0x56u, 0xABu, 0x2Fu, 0x04u, 0x88u, 0x91u, 0x2Fu, 0x82u, 0x00u, 0x01u,
    0x00u, 0x40u, 0x00u, 0x30u, 0x1Cu, 0x6Cu, 0x0Eu, 0x00u, 0x07u, 0xC2u, 0x00u, 0x20u,
    0x00u, 0x37u, 0x63u, 0x71u, 0x22u, 0x50u, 0xA2u, 0x78u, 0x53u, 0x0Bu, 0x3Fu, 0xD2u,
    0xD9u, 0x00u, 0x1Du, 0x49u, 0x63u, 0x24u, 0x6Du, 0xC4u, 0x01u, 0xCAu, 0xDFu, 0xFFu,
    0xA3u, 0x00u, 0x57u, 0x10u, 0x4Au, 0x91u, 0xB5u, 0x30u, 0x02u, 0x34u, 0xDAu, 0x14u,
    0x24u, 0xCCu, 0xE1u, 0xB6u, 0x1Au, 0x09u, 0xAEu, 0xB6u, 0xC0u, 0x46u, 0xAEu, 0x5Au,
    0xC8u, 0xD9u, 0x25u, 0x98u, 0x00u, 0x41u, 0x24u, 0xCFu, 0xFFu, 0xDAu, 0x70u, 0x00u,
    0x59u, 0x45u, 0x26u, 0xE2u, 0x91u, 0xA5u, 0x11u, 0x50u, 0x11u, 0xFDu, 0xDAu, 0x9Fu,
    0x00u, 0x45u, 0x32u, 0x0Cu, 0x83u, 0x91u, 0x5Au, 0xBCu, 0xD4u, 0x86u, 0xCCu, 0xE6u,
    0xE5u, 0xAAu, 0xB9u, 0x83u, 0x0Fu, 0x00u, 0x07u, 0x8Bu, 0xC3u, 0x2Au, 0x31u, 0xA1u,
    0x50u, 0x2Fu, 0x91u, 0xFFu, 0xEBu, 0x86u, 0x90u, 0x61u, 0x10u, 0xB4u, 0x89u, 0xC1u,
    0xEAu, 0xF0u, 0x35u, 0x6Bu, 0x17u, 0x63u, 0xB1u, 0xC8u, 0x7Au, 0xBDu, 0x40u, 0x7Cu,
    0x84u, 0x22u, 0x62u, 0x80u, 0xA9u, 0x9Fu, 0xEFu, 0x8Eu, 0x10u, 0xC4u, 0x4Au, 0x93u,
    0xF4u, 0x83u, 0xA8u, 0x07u, 0xEBu, 0x3Cu, 0x59u, 0xA3u, 0xBCu, 0xFAu, 0xD1u, 0x6Fu,
    0x34u, 0x1Du, 0x0Cu, 0x7Bu, 0xB7u, 0xFAu, 0x80u, 0x43u, 0x17u, 0x91u, 0x29u, 0x85u,
    0x19u, 0x7Fu, 0x40u, 0xD3u, 0xA1u, 0x52u, 0x04u, 0xB7u, 0x5Fu, 0xF6u, 0xC1u, 0x16u,
    0x58u, 0x40u, 0x00u, 0x82u, 0x1Eu, 0x45u, 0xC6u, 0x87u, 0x62u, 0xB0u, 0x29u, 0x31u,
    0x7Du, 0x36u, 0x00u, 0xE9u, 0x78u, 0x1Cu, 0x4Cu, 0x81u, 0xECu, 0x12u, 0xC4u, 0xA9u,
    0x30u, 0xD1u, 0x12u, 0x9Fu, 0xDFu, 0x69u, 0x94u, 0x63u, 0xF5u, 0x0Fu, 0x3Eu, 0x72u,
    0x3Fu, 0x6Fu, 0x41u, 0x09u, 0xCFu, 0x9Cu, 0x62u, 0x7Cu, 0x4Eu, 0x5Fu, 0xD1u, 0xC1u,
    0xE2u, 0x17u, 0x2Fu, 0xAEu, 0xD0u, 0xDFu, 0x1Du, 0x96u, 0xFEu, 0x0Fu, 0x3Bu, 0x8Cu,
    0x7Fu, 0xFBu, 0x44u, 0x3Au, 0xC4u, 0x4Cu, 0xE3u, 0x5Eu, 0x5Au, 0x1Au, 0xFDu, 0x89u,
    0x80u, 0x8Au, 0x81u, 0x36u, 0xF6u, 0xF0u, 0x68u, 0x40u, 0x00u, 0x40u, 0x7Du, 0x97u,
    0xA3u, 0x16u, 0xC3u, 0x90u, 0x85u, 0xBBu, 0x5Fu, 0xB2u, 0xBFu, 0xFFu, 0xC0u, 0x54u,
    0x2Fu, 0x45u, 0x7Fu, 0x28u, 0x8Au, 0x6Fu, 0x09u, 0xDBu, 0x5Fu, 0xFEu, 0x81u, 0xC1u,
    0x0Cu, 0x14u, 0xCBu, 0xCCu, 0x92u, 0x0Cu, 0xC4u, 0x28u, 0xDAu, 0xD9u, 0xDFu, 0xC4u,
    0x03u, 0xDAu, 0x86u, 0x98u, 0xE0u, 0x46u, 0x3Du, 0x61u, 0x32u, 0x3Du, 0x5Eu, 0xE7u,
    0x61u, 0x21u, 0x72u, 0x30u, 0x7Cu, 0xE6u, 0xB1u, 0x9Fu, 0xFEu, 0xA0u, 0x07u, 0xC4u,
    0x62u, 0xBAu, 0x9Au, 0x1Fu, 0xBEu, 0xFFu, 0x7Cu, 0xA0u, 0x07u, 0x85u, 0x62u, 0xFAu,
    0xDAu, 0x1Du, 0xAEu, 0xFFu, 0x7Cu, 0xD8u, 0x7Cu, 0x28u, 0xE0u, 0x8Au, 0x53u, 0x1Au,
    0xBBu, 0xFEu, 0xB5u, 0x9Au, 0x61u, 0x29u, 0x0Eu, 0x41u, 0x4Au, 0x3Du, 0x5Eu, 0xB0u,
    0x6Fu, 0x90u, 0xCDu, 0x20u, 0x7Du, 0x36u, 0x7Fu, 0xBEu, 0x70u, 0x86u, 0x27u, 0xA9u,
    0x2Bu, 0x42u, 0x0Eu, 0xA0u, 0xA0u, 0x00u, 0x20u, 0x6Du, 0x40u, 0x00u, 0x40u, 0xF8u,
    0x30u, 0x00u, 0x2Eu, 0xEAu, 0x98u, 0x8Cu, 0x19u, 0x1Eu, 0x80u, 0x70u, 0xDAu, 0x98u,
    0x25u, 0xC4u, 0x35u, 0xD5u, 0xDBu, 0x14u, 0x11u, 0x03u, 0x30u, 0x00u, 0x05u, 0x05u,
    0xE3u, 0x86u, 0x5Au, 0x63u, 0x6Au, 0x78u, 0x12u, 0x72u, 0x39u, 0x33u, 0x02u, 0x64u,
    0x4Bu, 0x7Fu, 0x7Cu, 0xCEu, 0x35u, 0xC8u, 0x14u, 0x6Du, 0x4Cu, 0x07u, 0x65u, 0x07u,
    0x17u, 0x92u, 0x07u, 0x65u, 0x16u, 0xC0u, 0x00u, 0x24u, 0x51u, 0xCBu, 0xBAu, 0x1Bu,
    0x53u, 0xC0u, 0xD7u, 0x15u, 0x8Bu, 0xDCu, 0x17u, 0x66u, 0x19u, 0xFBu, 0xE8u, 0x88u,
    0x30u, 0x8Au, 0xABu, 0xE8u, 0x5Fu, 0xE0u, 0x21u, 0x08u, 0x64u, 0x1Du, 0xD5u, 0xAAu,
    0x02u, 0xC2u, 0xE7u, 0x3Au, 0x10u, 0x4Au, 0x4Eu, 0x41u, 0x6Du, 0x2Bu, 0x8Bu, 0xCCu,
    0xBEu, 0x35u, 0x43u, 0x66u, 0x53u, 0x72u, 0xAAu, 0xE6u, 0xFFu, 0xEEu, 0x22u, 0x78u,
    0x67u, 0x42u, 0x1Bu, 0x15u, 0x03u, 0xA4u, 0xAFu, 0xFFu, 0x00u, 0xFAu, 0xB3u, 0xC2u,
    0x42u, 0x42u, 0x95u, 0x85u, 0xDBu, 0x24u, 0x8Fu, 0x11u, 0x85u, 0xCEu, 0x4Au, 0x10u,
    0xFFu, 0xE7u, 0x04u, 0x31u, 0x79u, 0x09u, 0xE7u, 0x20u, 0xEAu, 0xC0u, 0x6Du, 0x52u,
    0x9Du, 0xACu, 0x0Du, 0xA6u, 0x4Fu, 0xBFu, 0x5Au, 0x8Du, 0x20u, 0xC3u, 0x21u, 0x69u,
    0x13u, 0x83u, 0xD5u, 0xEBu, 0x71u, 0x34u, 0x18u, 0x74u, 0x29u, 0x22u, 0x36u, 0x7Au,
    0xBDu, 0x20u, 0x03u, 0xC8u, 0x42u, 0x26u, 0x28u, 0x0Au, 0x97u, 0xF7u, 0xFEu, 0xD0u,
    0x1Eu, 0x29u, 0x0Au, 0x9Cu, 0xA0u, 0x22u, 0x13u, 0xFDu, 0xF0u, 0x1Cu, 0x00u, 0x09u,
    0x00u, 0x58u, 0x40u, 0x00u, 0x20u, 0x08u, 0x00u, 0x02u, 0x01u, 0x63u, 0x09u, 0xDAu,
    0xF0u, 0x4Du, 0x33u, 0xABu, 0x01u, 0x14u, 0x26u, 0x26u, 0x09u, 0x97u, 0x81u, 0x06u,
    0xD4u, 0xE8u, 0x36u, 0xC7u, 0x72u, 0xF4u, 0x07u, 0xC6u, 0x7Fu, 0xFBu, 0xF1u, 0x80u,
    0x00u, 0x20u, 0x76u, 0x08u, 0x76u, 0x58u, 0xDAu, 0x9Fu, 0x08u, 0x3Cu, 0x65u, 0x34u,
    0x60u, 0xECu, 0x34u, 0x47u, 0x24u, 0xC3u, 0x09u, 0x00u, 0x0Du, 0xD0u, 0xA0u, 0x02u,
    0x8Du, 0xA9u, 0xF0u, 0x17u, 0xF8u, 0x84u, 0xA8u, 0x70u, 0x8Bu, 0xE8u, 0xEBu, 0x60u,
    0x00u, 0x09u, 0x89u, 0xE5u, 0x89u, 0xACu, 0x86u, 0xD4u, 0xE0u, 0x00u, 0x1Au, 0x88u,
    0x42u, 0x03u, 0xB1u, 0xDDu, 0x01u, 0x23u, 0x45u, 0xFEu, 0x2Cu, 0x0Fu, 0x19u, 0xE0u,
    0x43u, 0x7Bu, 0x43u, 0x75u, 0xB3u, 0xEFu, 0x2Fu, 0xC2u, 0x98u, 0x0Cu, 0x00u, 0x18u,
    0x34u, 0x00u, 0x10u, 0x01u, 0xC4u, 0x66u, 0xC0u, 0x34u, 0xC4u, 0xA0u, 0x06u, 0xCFu,
    0x86u, 0x86u, 0x42u, 0x1Eu, 0xE3u, 0x20u, 0x1Du, 0x71u, 0x08u, 0x72u, 0x99u, 0x30u,
    0x51u, 0x57u, 0x81u, 0xADu, 0x66u, 0xCFu, 0x88u, 0x86u, 0x4Bu, 0x84u, 0x02u, 0x14u,
    0xEBu, 0x81u, 0x75u, 0x04u, 0x53u, 0xBCu, 0x91u, 0x00u, 0x3Bu, 0xF7u, 0xCFu, 0xFFu,
    0xFFu, 0xF1u, 0x02u, 0xC6u, 0x35u, 0xCBu, 0xB8u, 0x24u, 0x10u, 0xE4u, 0x04u, 0x40u,
    0x01u, 0xE3u, 0x97u, 0x64u, 0x2Au, 0x19u, 0x11u, 0x51u, 0x04u, 0xD5u, 0xF4u, 0xC8u,
    0x6Au, 0xA0u, 0x0Cu, 0x14u, 0x08u, 0x87u, 0x96u, 0xFAu, 0xF0u, 0x2Eu, 0xDDu, 0xD3u,
    0x43u, 0x45u, 0x76u, 0x8Cu, 0x46u, 0x43u, 0x0Fu, 0x0Du, 0x0Eu, 0xB7u, 0x24u, 0xC4u,
    0xB5u, 0xA9u, 0xF2u, 0xB2u, 0x43u, 0xADu, 0x5Cu, 0x7Cu, 0x6Fu, 0x99u, 0x91u, 0x95u,
    0x6Au, 0x07u, 0x79u, 0xE2u, 0xD7u, 0x09u, 0xE7u, 0x08u, 0xB3u, 0x00u, 0x01u, 0x00u,
    0x20u, 0x34u, 0x03u, 0x00u, 0x93u, 0xF1u, 0x8Du, 0x44u, 0x61u, 0xD4u, 0x62u, 0x45u,
    0x7Au, 0x01u, 0xF4u, 0x83u, 0x3Fu, 0xFEu, 0x43u, 0x55u, 0x49u, 0x7Au, 0xB8u, 0x8Fu,
    0x7Eu, 0xB9u, 0x00u, 0x33u, 0xC7u, 0x0Cu, 0x3Cu, 0x70u, 0xD4u, 0x50u, 0xFFu, 0xEDu,
    0xE4u, 0xC1u, 0xCDu, 0x37u, 0xD7u, 0x04u, 0xAFu, 0xD5u, 0x82u, 0xD4u, 0xEBu, 0x98u,
    0x42u, 0x09u, 0x0Au, 0x12u, 0x0Cu, 0x08u, 0x79u, 0x66u, 0x6Cu, 0x8Bu, 0x52u, 0xC9u,
    0x74u, 0xEFu, 0x2Eu, 0x92u, 0x37u, 0x09u, 0xF7u, 0xC4u, 0x11u, 0x9Au, 0x58u, 0x4Du,
    0x68u, 0x79u, 0xD9u, 0x77u, 0xABu, 0xC0u, 0xA1u, 0x77u, 0x96u, 0x67u, 0x61u, 0xD1u,
    0xEEu, 0xD0u, 0xC3u, 0x00u, 0xF8u, 0xC1u, 0x8Eu, 0xE0u, 0x0Du, 0xECu, 0x22u, 0x90u,
    0x95u, 0xABu, 0xF8u, 0x1Cu, 0x21u, 0xC2u, 0x99u, 0x4Bu, 0x03u, 0xC2u, 0x00u, 0xA2u,
    0x83u, 0x81u, 0x80u, 0x00u, 0x40u, 0x5Cu, 0x40u, 0x05u, 0x00u, 0xCAu, 0x6Du, 0x98u,
    0xA1u, 0xF8u, 0x35u, 0x0Eu, 0xE7u, 0x1Au, 0xBBu, 0xC2u, 0x22u, 0x25u, 0xC2u, 0xC2u,
    0x0Eu, 0xC0u, 0x01u, 0x09u, 0xA3u, 0x40u, 0xDDu, 0xBAu, 0x90u, 0x21u, 0xBFu, 0x24u,
    0xC4u, 0x70u, 0xDEu, 0x26u, 0x11u, 0x49u, 0xBAu, 0x44u, 0x00u, 0x02u, 0x0Eu, 0x36u,
    0xE1u, 0x60u, 0x08u, 0x0Cu, 0xC7u, 0x00u, 0x80u, 0x61u, 0xFAu, 0x1Fu, 0xF0u, 0x13u,
    0x04u, 0x22u, 0x8Eu, 0x45u, 0x6Au, 0xF7u, 0xBBu, 0xE1u, 0x00u, 0x01u, 0xD0u, 0x00u,
    0x10u, 0x10u, 0x05u, 0x01u, 0x50u, 0xC0u, 0x00u, 0x40u, 0x00u, 0x00u, 0xA1u, 0x51u,
    0x9Fu, 0x4Du, 0xC4u, 0x77u, 0xC4u, 0x4Cu, 0x29u, 0x64u, 0x08u, 0x60u, 0x01u, 0xAEu,
    0x7Cu, 0xB6u, 0x89u, 0x31u, 0xBBu, 0x88u, 0x8Cu, 0xF2u, 0x48u, 0x00u, 0x04u, 0x18u,
    0x6Cu, 0xB2u, 0x00u, 0x00u, 0x40u, 0x0Cu, 0x06u, 0x45u, 0xCEu, 0x42u, 0x01u, 0x80u,
    0x79u, 0x0Bu, 0x13u, 0x1Du, 0x01u, 0x0Cu, 0xE1u, 0x8Bu, 0x5Au, 0x8Du, 0xEBu, 0x73u,
    0x26u, 0x01u, 0x66u, 0x5Du, 0xF8u, 0x02u, 0x92u, 0xC3u, 0x1Fu, 0x8Cu, 0xADu, 0x40u,
    0x01u, 0x64u, 0xFFu, 0x39u, 0xDBu, 0xA4u, 0xCAu, 0x21u, 0x5Fu, 0xEFu, 0xA8u, 0x8Fu,
    0x4Eu, 0x9Du, 0x00u, 0x00u, 0x80u, 0x13u, 0xBFu, 0xFEu, 0x00u, 0xBDu, 0x0Eu, 0x96u,
    0xB6u, 0x5Au, 0xC2u, 0x62u, 0xB2u, 0xE9u, 0xDEu, 0x6Au, 0x67u, 0xCFu, 0xC1u, 0x00u,
    0x00u, 0x80u, 0x38u, 0x07u, 0x03u, 0x01u, 0xC0u, 0x80u, 0x04u, 0x10u, 0x8Bu, 0x05u,
    0x00u, 0x01u, 0x04u, 0x09u, 0xA0u, 0xD0u, 0x00u, 0xB6u, 0xB0u, 0x73u, 0xDDu, 0xC3u,
    0x09u, 0x82u, 0x2Fu, 0x92u, 0xC5u, 0x6Cu, 0x69u, 0x4Cu, 0xEFu, 0xACu, 0x10u, 0x68u,
    0xC4u, 0x87u, 0x4Cu, 0x02u, 0xE8u, 0x45u, 0x5Du, 0xDDu, 0x1Bu, 0xB2u, 0x3Au, 0x9Eu,
    0x78u, 0x13u, 0xB8u, 0x93u, 0x1Au, 0xCAu, 0xA8u, 0xB1u, 0x3Du, 0xEEu, 0x00u, 0x23u,
    0xC4u, 0xA1u, 0x55u, 0xF8u, 0xBCu, 0x3Eu, 0xD4u, 0x86u, 0x38u, 0xA4u, 0xECu, 0xB1u,
    0x81u, 0xB9u, 0xC9u, 0x8Bu, 0x56u, 0x4Eu, 0xD9u, 0x1Fu, 0xEFu, 0x69u, 0xC7u, 0x7Du,
    0x1Cu, 0x55u, 0x7Eu, 0xEBu, 0x17u, 0xADu, 0xAFu, 0xD8u, 0x46u, 0x69u, 0x29u, 0x52u,
    0xE0u, 0x6Du, 0x7Fu, 0x74u, 0x04u, 0xF0u, 0xA2u, 0xC4u, 0xA4u, 0x4Au, 0xD8u, 0x4Du,
    0xA0u, 0xA9u, 0x42u, 0xAAu, 0xEFu, 0x48u, 0xD7u, 0xCFu, 0x0Eu, 0x46u, 0x82u, 0x00u,
    0x03u, 0x02u, 0x02u, 0xCCu, 0x33u, 0x01u, 0x94u, 0x21u, 0xB5u, 0x3Cu, 0x1Bu, 0xE3u,
    0x4Cu, 0x10u, 0x75u, 0x73u, 0x36u, 0x26u, 0xDDu, 0x4Du, 0x15u, 0x9Cu, 0x5Eu, 0x49u,
    0xC9u, 0x80u, 0x0Bu, 0xE9u, 0x90u, 0x3Du, 0x04u, 0x25u, 0x33u, 0xC3u, 0x00u, 0x04u,
    0x10u, 0x5Cu, 0x68u, 0xD2u, 0x43u, 0xC4u, 0x39u, 0x40u, 0x85u, 0x61u, 0x2Bu, 0x15u,
    0x66u, 0xB1u, 0x80u, 0x03u, 0x08u, 0x33u, 0x78u, 0xCAu, 0x64u, 0x1Du, 0x08u, 0x29u,
    0xF7u, 0x61u, 0x4Eu, 0x00u, 0x80u, 0xBBu, 0xB3u, 0x3Bu, 0x9Au, 0x3Cu, 0x10u, 0x00u,
    0x15u, 0x04u, 0x28u, 0xD0u, 0x80u, 0x00u, 0xC8u, 0x10u, 0x43u, 0x3Eu, 0x0Eu, 0x00u,
    0x80u, 0x33u, 0x1Eu, 0x0Eu, 0x00u, 0x08u, 0x00u, 0x46u, 0x3Fu, 0xE1u, 0xFDu, 0x82u,
    0xA8u, 0x40u, 0x00u, 0x50u, 0x10u, 0xB3u, 0x42u, 0x00u, 0x03u, 0x00u, 0x41u, 0x6Cu,
    0xF0u, 0x70u, 0x08u, 0x02u, 0xB1u, 0xE0u, 0xE0u, 0x01u, 0x00u, 0x0Au, 0xC7u, 0xF2u,
    0x42u, 0xF0u, 0x1Du, 0x87u, 0x20u, 0x2Cu, 0x36u, 0x3Eu, 0x95u, 0x27u, 0x2Au, 0xBEu,
    0x5Fu, 0xFEu, 0xA1u, 0x59u, 0xE5u, 0xACu, 0x93u, 0xBCu, 0xEFu, 0x13u, 0x70u, 0x9Au,
    0x4Eu, 0x5Au, 0x4Du, 0x88u, 0x09u, 0x5Du, 0xA7u, 0x82u, 0xB7u, 0x3Eu, 0xF7u, 0x81u,
    0x9Eu, 0x00u, 0x04u, 0x38u, 0x40u, 0x00u, 0x70u, 0x05u, 0x16u, 0xC0u, 0x40u, 0x00u,
    0x20u, 0x0Cu, 0x00u, 0xE3u, 0x5Cu, 0x82u, 0x0Fu, 0x2Cu, 0xD2u, 0x9Du, 0x1Au, 0x22u,
    0x48u, 0x40u, 0xCDu, 0x72u, 0x04u, 0xC1u, 0xDAu, 0x8Eu, 0x91u, 0x81u, 0x73u, 0x25u,
    0xCFu, 0xE9u, 0x00u, 0x00u, 0x48u, 0x1Cu, 0x9Bu, 0x96u, 0x04u, 0x88u, 0xE3u, 0xFEu,
    0x1Bu, 0xDBu, 0xA5u, 0xD7u, 0xF2u, 0xFFu, 0x78u, 0xA3u, 0xF0u, 0x88u, 0x07u, 0x5Fu,
    0xD5u, 0xB5u, 0xCBu, 0x90u, 0x7Fu, 0x9Fu, 0x40u, 0xB7u, 0xFFu, 0x63u, 0xF5u, 0xE4u,
    0x08u, 0x35u, 0xA7u, 0x08u, 0x40u, 0x15u, 0xA1u, 0x00u, 0x08u, 0x00u, 0x08u, 0x04u,
    0x00u, 0x28u, 0x03u, 0x2Fu, 0x54u, 0x1Fu, 0xB9u, 0xEFu, 0x06u, 0x41u, 0x0Cu, 0xD7u,
    0x3Eu, 0x3Au, 0x9Au, 0xB4u, 0x00u, 0x80u, 0x16u, 0xE1u, 0x23u, 0x03u, 0x20u, 0x00u,
    0x04u, 0x00u, 0x80u, 0x00u, 0xA0u, 0x08u, 0xB9u, 0xC0u
};

/* ============================================================================
 * 3. Freestanding IEEE 802.3 CRC-32 (Zero Libc, Zero Lookup Table)
 * ============================================================================ */

static inline uint32_t xring_vdec_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    size_t i;
    uint32_t bit;
    if (!data && len > 0u) return crc;
    for (i = 0u; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (bit = 0u; bit < 8u; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

static inline uint32_t xring_vdec_crc32(const uint8_t *data, size_t len)
{
    return ~xring_vdec_crc32_update(0xFFFFFFFFu, data, len);
}

/* ============================================================================
 * 4. H.264 IDR Parameters, DMA Buffer Layout & Verification Structs
 * ============================================================================ */

struct XringVdecH264IdrParams {
    uint16_t width;
    uint16_t height;
    uint16_t pic_width_in_mbs;
    uint16_t pic_height_in_mbs;
    uint8_t max_num_ref_frames;
    uint8_t frame_num_len;
    uint16_t frame_num;
    uint16_t idr_pic_id;
    uint8_t pps_id;
    uint8_t pic_init_qp;
    int8_t chroma_qp_index_offset;
    int8_t second_chroma_qp_index_offset;
    uint8_t num_ref_idx_l0_active;
    uint8_t num_ref_idx_l1_active;
    uint8_t entropy_coding_mode_flag;
    uint8_t direct_8x8_inference_flag;
    uint8_t weighted_pred_flag;
    uint8_t weighted_bipred_idc;
    uint8_t deblocking_filter_control_present_flag;
    uint8_t constrained_intra_pred_flag;
    uint8_t redundant_pic_cnt_present_flag;
    uint8_t transform_8x8_mode_flag;
    uint8_t poc_length_hw;
    uint8_t refpic_mk_len;
    uint8_t start_code_e;
    uint8_t crop_step_rshift; /* 1 on XRING O1 VC9000D bld=0x1FDE */
    uint32_t stream_len;
    uint32_t stream_buf_len;
};

struct XringVdecH264IdrBuffers {
    uint64_t stream_pa;     /* 16-byte aligned H.264 IDR slice Annex-B PA */
    uint64_t qtable_pa;     /* 16-byte aligned 4 KiB zeroed QTABLE scratch PA */
    uint64_t dpb_y_pa;      /* 16-byte aligned main DPB Y scratch PA */
    uint64_t dpb_uv_pa;     /* 16-byte aligned main DPB UV scratch PA */
    uint64_t dpb_dmv_pa;    /* 16-byte aligned DIR_MV scratch PA */
    uint64_t ppu_y_pa;      /* 16-byte aligned PPU0 raster NV12 Y output PA */
    uint64_t ppu_uv_pa;     /* 16-byte aligned PPU0 raster NV12 UV output PA */
    uint64_t status_pa;     /* 16-byte aligned VCMD RREG status output PA */
};

struct XringVdecS2a1VerifyResult {
    bool status_ok;
    bool y_crc_match;
    bool uv_crc_match;
    bool nv12_crc_match;
    bool all_pass;
    uint32_t dec_swreg1;
    uint32_t vcmd_irq_status;
    uint32_t y_crc32;
    uint32_t uv_crc32;
    uint32_t nv12_crc32;
    int32_t err_code;
};

static inline struct XringVdecH264IdrParams xring_vdec_s2a1_default_params(void)
{
    struct XringVdecH264IdrParams p;
    xring_msmmu_memzero(&p, sizeof(p));
    p.width = XRING_VDEC_S2A1_WIDTH;
    p.height = XRING_VDEC_S2A1_HEIGHT;
    p.pic_width_in_mbs = 4u;
    p.pic_height_in_mbs = 4u;
    p.max_num_ref_frames = 0u;
    p.frame_num_len = 4u;
    p.frame_num = 0u;
    p.idr_pic_id = 0u;
    p.pps_id = 0u;
    p.pic_init_qp = 26u;
    p.chroma_qp_index_offset = -2;
    p.second_chroma_qp_index_offset = -2;
    p.num_ref_idx_l0_active = 1u;
    p.num_ref_idx_l1_active = 1u;
    p.entropy_coding_mode_flag = 0u;
    p.direct_8x8_inference_flag = 1u;
    p.weighted_pred_flag = 0u;
    p.weighted_bipred_idc = 0u;
    p.deblocking_filter_control_present_flag = 1u;
    p.constrained_intra_pred_flag = 0u;
    p.redundant_pic_cnt_present_flag = 0u;
    p.transform_8x8_mode_flag = 0u;
    p.poc_length_hw = 0u;
    p.refpic_mk_len = 2u;
    p.start_code_e = 1u;
    p.crop_step_rshift = 1u;
    p.stream_len = XRING_VDEC_S2A1_IDR_SLICE_LEN;
    p.stream_buf_len = 4096u;
    return p;
}

static inline bool xring_vdec_pa_valid_40b(uint64_t pa, uint64_t align_mask)
{
    return (pa != 0ULL) && ((pa & align_mask) == 0ULL) && (pa < (1ULL << 40));
}

/* ============================================================================
 * 5. Silicon-Exact VC9000D H264HIGH10 + PPU0 Register Image Builder
 * ============================================================================ */

static inline int xring_vdec_h264_idr_build_regs(const struct XringVdecH264IdrParams *p,
                                                 const struct XringVdecH264IdrBuffers *b,
                                                 uint32_t regs[XRING_VC9000D_SWREG_COUNT])
{
    uint32_t i;
    uint32_t dec_stride;
    uint32_t in_w_shifted, in_h_shifted;

    if (!p || !b || !regs) return -1;
    if (p->width < 16u || p->height < 16u || (p->width & 15u) != 0u || (p->height & 15u) != 0u) {
        return -2;
    }
    if (p->pic_width_in_mbs != (p->width / 16u) || p->pic_height_in_mbs != (p->height / 16u)) {
        return -3;
    }
    if (p->stream_len == 0u || p->stream_buf_len < p->stream_len || p->crop_step_rshift > 1u) {
        return -4;
    }
    if (!xring_vdec_pa_valid_40b(b->stream_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->qtable_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->dpb_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->dpb_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->dpb_dmv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->ppu_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->ppu_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->status_pa, 0xFULL)) {
        return -5;
    }

    xring_msmmu_memzero(regs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);

    /* swreg[1]: DEC_E=1, DEC_IRQ_DIS=0 (written LAST by VCMD after swreg[2..767]) */
    regs[1] = XRING_VC9000D_SW1_DEC_E;

    /* swreg[2]: STRM/PIC/DIRMV_SWAP=0 (libvpudec.so .bss), DEC_TAB_SWAP=3 (@12, dec_tab_swap=3
     * in libvpudec.so .data for H264HIGH10), DEC_CLK_GATE_E=1 (@10) -> 0x00003400 */
    regs[2] = (3u << 12) | (1u << 10);

    /* swreg[3]: DEC_MODE=0x0F (H264HIGH10), EC_BYPASS=1 (b8), APF_ONE_PID=1 (b7),
     * VCMD_ID<=0x434214ff flag (b6), REF_READ_DIS=1 (b5), L2_SHAPER_E=1 (b3) */
    regs[3] = ((uint32_t)XRING_VC9000D_DEC_MODE_H264_HIGH10 << 27) |
              (1u << 8) | (1u << 7) | (1u << 6) | (1u << 5) | (1u << 3);

    /* swreg[4]: PIC_WIDTH_IN_CBS (mbs<<1 @ 19), PIC_HEIGHT_IN_CBS (mbs<<1 @ 6), REF_FRAMES (@ 0) */
    regs[4] = ((((uint32_t)p->pic_width_in_mbs << 1) & 0x1FFFu) << 19) |
              ((((uint32_t)p->pic_height_in_mbs << 1) & 0x1FFFu) << 6) |
              ((uint32_t)p->max_num_ref_frames & 0x1Fu);

    /* swreg[5]: STRM_START_BIT=0, SCALING_LIST_E=0, CH_QP_OFFSET (@ 19), CH_QP_OFFSET2 (@ 14) */
    regs[5] = (((uint32_t)(int32_t)p->chroma_qp_index_offset & 0x1Fu) << 19) |
              (((uint32_t)(int32_t)p->second_chroma_qp_index_offset & 0x1Fu) << 14);

    /* swreg[6]: STREAM_LEN */
    regs[6] = p->stream_len;

    /* swreg[7]: CABAC_E (@31), DIR_8X8_INFER_E (@29), WEIGHT_PRED_E (@28),
     * WEIGHT_BIPR_IDC (@26), FRAMENUM_LEN (@16), FRAMENUM (@0) */
    regs[7] = (((uint32_t)p->entropy_coding_mode_flag & 1u) << 31) |
              (((uint32_t)p->direct_8x8_inference_flag & 1u) << 29) |
              (((uint32_t)p->weighted_pred_flag & 1u) << 28) |
              (((uint32_t)p->weighted_bipred_idc & 3u) << 26) |
              (((uint32_t)p->frame_num_len & 0x1Fu) << 16) |
              ((uint32_t)p->frame_num & 0xFFFFu);

    /* swreg[8]: CONST_INTRA_E (@31), FILT_CTRL_PRES (@30), RDPIC_CNT_PRES (@29),
     * 8X8TRANS_FLAG_E (@28), REFPIC_MK_LEN (@17), IDR_PIC_E=1 (@16),
     * BIT_DEPTH_Y/C_MINUS8=0, IDR_PIC_ID (@0) */
    regs[8] = (((uint32_t)p->constrained_intra_pred_flag & 1u) << 31) |
              (((uint32_t)p->deblocking_filter_control_present_flag & 1u) << 30) |
              (((uint32_t)p->redundant_pic_cnt_present_flag & 1u) << 29) |
              (((uint32_t)p->transform_8x8_mode_flag & 1u) << 28) |
              (((uint32_t)p->refpic_mk_len & 0x7FFu) << 17) |
              (1u << 16) |
              ((uint32_t)p->idr_pic_id & 0xFFFFu);

    /* swreg[9]: PPS_ID (@24), REFIDX1_ACTIVE (@19), REFIDX0_ACTIVE (@14), POC_LENGTH (@0) */
    regs[9] = (((uint32_t)p->pps_id & 0xFFu) << 24) |
              (((uint32_t)p->num_ref_idx_l1_active & 0x1Fu) << 19) |
              (((uint32_t)p->num_ref_idx_l0_active & 0x1Fu) << 14) |
              ((uint32_t)p->poc_length_hw & 0xFFu);

    /* swreg[12]: MIN_CB_SIZE=3 (@13), MAX_CB_SIZE=4 (@10) */
    regs[12] = (3u << 13) | (4u << 10);

    /* swreg[13]: START_CODE_E (@31), INIT_QP (@24) */
    regs[13] = (((uint32_t)p->start_code_e & 1u) << 31) |
               (((uint32_t)p->pic_init_qp & 0x7Fu) << 24);

    /* swreg[20]: PARTIAL_CTB_X/Y=0, PIC_WIDTH_4X4 (mbs<<2 @16), PIC_HEIGHT_4X4 (mbs<<2 @0) */
    regs[20] = ((((uint32_t)p->pic_width_in_mbs << 2) & 0xFFFu) << 16) |
               (((uint32_t)p->pic_height_in_mbs << 2) & 0xFFFu);

    /* swreg[38..39]: REFER_LTERM_E=0, REFER_VALID_E=0 */
    regs[38] = 0u;
    regs[39] = 0u;

    /* swreg[49]: H.264 6-tap interpolation filter taps (1, -5, 20) */
    regs[49] = (1u << 22) | (0x3FBu << 12) | (20u << 2);

    /* swreg[55]: APF_DISABLE=0, APF_THRESHOLD=1 */
    regs[55] = 1u;

    /* swreg[58]: AXI_RD_ID_E=1 (@14), AXI_WD_ID_E=1 (@13), BUSWIDTH=2 (128b @8), MAX_BURST=16 (@0) */
    regs[58] = (1u << 14) | (1u << 13) | (2u << 8) | 16u;

    /* swreg[60]: AXI WR/RD IDs = 0 */
    regs[60] = 0u;

    /* Main DPB output Y/C/D bases + point all 16 REF slots at safe valid DPB scratch PA */
    regs[64]  = (uint32_t)(b->dpb_y_pa >> 32);
    regs[65]  = (uint32_t)(b->dpb_y_pa & 0xFFFFFFFFULL);
    regs[98]  = (uint32_t)(b->dpb_uv_pa >> 32);
    regs[99]  = (uint32_t)(b->dpb_uv_pa & 0xFFFFFFFFULL);
    regs[132] = (uint32_t)(b->dpb_dmv_pa >> 32);
    regs[133] = (uint32_t)(b->dpb_dmv_pa & 0xFFFFFFFFULL);
    for (i = 0u; i < 16u; ++i) {
        regs[66u + i * 2u]  = (uint32_t)(b->dpb_y_pa >> 32);
        regs[67u + i * 2u]  = (uint32_t)(b->dpb_y_pa & 0xFFFFFFFFULL);
        regs[100u + i * 2u] = (uint32_t)(b->dpb_uv_pa >> 32);
        regs[101u + i * 2u] = (uint32_t)(b->dpb_uv_pa & 0xFFFFFFFFULL);
        regs[134u + i * 2u] = (uint32_t)(b->dpb_dmv_pa >> 32);
        regs[135u + i * 2u] = (uint32_t)(b->dpb_dmv_pa & 0xFFFFFFFFULL);
    }

    /* swreg[168..169]: 64-bit 16-byte-aligned STREAM_BASE */
    regs[168] = (uint32_t)(b->stream_pa >> 32);
    regs[169] = (uint32_t)(b->stream_pa & 0xFFFFFFFFULL);

    /* swreg[170..177]: VLC mode H264HIGH10 (verified in libvpudec.so H264AllocateAsicBuffers
     * @ 0xd7ee8, h264AllocateResources @ 0xd1738..0xd1784, H264RunAsic @ 0xd8878 & 0xda698..0xda6cc):
     *   swreg[170..171] = 0 (RLC_MBCTRL, unused when RLC_MODE_E=0)
     *   swreg[172..173] = 0 (RLC_MV, unused when RLC_MODE_E=0)
     *   swreg[174..175] = qtable_pa (DWL_MEM_USAGE_IN_CABAC_INIT: CABAC + POC + Scaling lists)
     *   swreg[176..177] = 0 (RLC_INTRA_PRED / HWIF_LG_STREAM_STATUS_BASE, MUST be 0 when low_latency=0) */
    regs[170] = 0u;
    regs[171] = 0u;
    regs[172] = 0u;
    regs[173] = 0u;
    regs[174] = (uint32_t)(b->qtable_pa >> 32);
    regs[175] = (uint32_t)(b->qtable_pa & 0xFFFFFFFFULL);
    regs[176] = 0u;
    regs[177] = 0u;

    /* swreg[258..259]: STRM_BUFFER_LEN, STRM_START_OFFSET=0 */
    regs[258] = p->stream_buf_len;
    regs[259] = 0u;

    /* swreg[265]: AXI_RD_OSTD_THRESHOLD=256 (@18), AXI_WR_OSTD_THRESHOLD=256 (@8)
     * (verified in XRING O1 libvpudec.so SetCommonConfigRegs @ 0x5ac40..0x5ac74) */
    regs[265] = (256u << 18) | (256u << 8);

    /* swreg[275]: TIMEOUT_OVERRIDE_E=1 (@31) | (0x05000000 - 64)
     * (verified in XRING O1 libvpudec.so SetCommonConfigRegs @ 0x5ac10..0x5ac38) */
    regs[275] = 0x84FFFFC0u;

    /* swreg[297]: XRING O1 DWLPrepareCmds default for H264HIGH10 (0x00402000) */
    regs[297] = 0x00402000u;

    /* swreg[314]: DEC_OUT_Y_STRIDE / C_STRIDE (4-row tile strip = 4 * width bytes) */
    dec_stride = (uint32_t)p->width * 4u;
    regs[314] = ((dec_stride & 0xFFFFu) << 16) | (dec_stride & 0xFFFFu);

    /* swreg[317]: XRING O1 DWLPrepareCmds single-core H264HIGH10 tuning (0x1812) */
    regs[317] = 0x00001812u;

    /* swreg[318..319]: EXT_TIMEOUT & INTERNAL_TIMEOUT overrides (0x05000000 cycles) */
    regs[318] = 0x85000000u;
    regs[319] = 0x85000000u;

    /* PPU0 (Channel 0) Raster-Scan NV12 (420v) Output Configuration */
    in_w_shifted = (uint32_t)p->width >> p->crop_step_rshift;
    in_h_shifted = (uint32_t)p->height >> p->crop_step_rshift;

    /* swreg[353]: PP_IN_FORMAT_U=1 (4:2:0 @27), PP_OUT_E_U channel mask=0x01 (ch0 @0) */
    regs[353] = (1u << 27) | 0x01u;
    /* swreg[384]: shaper_bypass=1 (@27), shaper_pad_e=1 (@2), out_format=0 (NV12),
     * tiled=0 (@3), cr_first=0 (@1), stride_align_idx=0 (@7 -> 1-byte unit) */
    regs[384] = (1u << 27) | (1u << 2);
    /* swreg[385..388]: PPU0 LU & CH 64-bit output bases */
    regs[385] = (uint32_t)(b->ppu_y_pa >> 32);
    regs[386] = (uint32_t)(b->ppu_y_pa & 0xFFFFFFFFULL);
    regs[387] = (uint32_t)(b->ppu_uv_pa >> 32);
    regs[388] = (uint32_t)(b->ppu_uv_pa & 0xFFFFFFFFULL);
    /* swreg[391]: PP_OUT_Y_STRIDE (@16), PP_OUT_C_STRIDE (@0) in 1-byte units */
    regs[391] = (((uint32_t)p->width & 0xFFFFu) << 16) | ((uint32_t)p->width & 0xFFFFu);
    /* swreg[392]: CROP2_E=0, CROP_STARTX=0, CROP_STARTY=0 */
    regs[392] = 0u;
    /* swreg[393]: PP_IN_WIDTH (@16), PP_IN_HEIGHT (@0) shifted by crop_step_rshift */
    regs[393] = ((in_w_shifted & 0xFFFFu) << 16) | (in_h_shifted & 0xFFFFu);
    /* swreg[395]: PP_OUT_WIDTH (@16), PP_OUT_HEIGHT (@0) unshifted */
    regs[395] = (((uint32_t)p->width & 0xFFFFu) << 16) | ((uint32_t)p->height & 0xFFFFu);
    /* swreg[397..398]: x_phase_num+1=1 (@24), y_phase_num+1=1 (@24), scale_mode=0 */
    regs[397] = (1u << 24);
    regs[398] = (1u << 24);
    /* swreg[414..415]: CROP2_START=0, CROP2_OUT shifted by crop_step_rshift */
    regs[414] = 0u;
    regs[415] = ((in_w_shifted & 0xFFFFu) << 16) | (in_h_shifted & 0xFFFFu);

    return 0;
}

/* ============================================================================
 * 6. Silicon-Exact VCMD Command Buffer Builder (AXIFE + WREG + STALL + RREG + CLRINT + END)
 * ============================================================================ */

static inline int xring_vdec_h264_idr_build_vcmd(const uint32_t regs[XRING_VC9000D_SWREG_COUNT],
                                                 uint64_t status_pa,
                                                 uint32_t *cmd_va,
                                                 uint32_t cmd_cap_bytes,
                                                 uint32_t *out_cmd_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t v_zero = 0u, v_qos = 0xFu, v_en = 2u;
    uint32_t instrs = 0u;
    int rc;

    if (!regs || !cmd_va || !out_cmd_bytes) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (!xring_vdec_pa_valid_40b(status_pa, 0xFULL)) return XRING_VCODEC_REG_ERR_DMA_FENCE;
    if (cmd_cap_bytes < XRING_VDEC_S2A1_VCMD_BYTES) return XRING_VCODEC_VCMD_ERR_OVERFLOW;

    rc = xring_vcodec_vcmd_init(&b, cmd_va, cmd_cap_bytes);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    /* 1-4. Configure VDEC AXIFE (+0x0400) identically to DWLConfigureCmdBufForAxiFe */
    rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VC9000D_AXIFE_NONSEC_CFG_OFF), &v_zero, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VC9000D_AXIFE_QOS_CFG_OFF), &v_qos, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_WORK_MODE), &v_zero, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_FRONTEND_EN), &v_en, 1u);

    /* 5. Write VC9000D config registers swreg[2..767] (766 regs at MAIN + 0x08) */
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 8u), &regs[2], 766u);

    /* 6. Write swreg[0..1] (DEC_E=1) LAST to kick VC9000D decode */
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)XRING_VCODEC_VDEC_OFF_MAIN, &regs[0], 2u);

    /* 7. STALL waiting for VC9000D MAIN IRQ (0x0100) */
    if (rc == 0) rc = xring_vcodec_vcmd_stall(&b, XRING_VCODEC_VCMD_VCD_RDY_MASK);

    /* 8-13. RREG status readback into status_pa[0..7] (exact DWLPrepareCmds set) */
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 0u * 4u), 1u, status_pa + 0x00ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 1u * 4u), 1u, status_pa + 0x04ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 261u * 4u), 1u, status_pa + 0x08ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 270u * 4u), 1u, status_pa + 0x0CULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 168u * 4u), 2u, status_pa + 0x10ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 62u * 4u), 2u, status_pa + 0x18ULL);

    /* 14. CLRINT (mode=1 RW1C, MAIN + 0x04, mask=0x03FFFF00) */
    if (rc == 0) rc = xring_vcodec_vcmd_clrint(&b, XRING_VCODEC_VCMD_CLRINT_VCD_RW1C,
                                               (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT),
                                               XRING_VC9000D_SW1_CLRINT_MASK);

    /* 15. END */
    if (rc == 0) rc = xring_vcodec_vcmd_end(&b);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    rc = xring_vcodec_vcmd_verify_stream(cmd_va, b.used_words, &instrs);
    if (rc != XRING_VCODEC_VCMD_OK || instrs != XRING_VDEC_S2A1_VCMD_INSTRS ||
        b.used_words != XRING_VDEC_S2A1_VCMD_WORDS) {
        return XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_cmd_bytes = b.used_words * 4u;
    return XRING_VCODEC_VCMD_OK;
}

/* ============================================================================
 * 7. Decode Status & NV12 CRC-32 Verifier
 * ============================================================================ */

static inline bool xring_vdec_h264_idr_status_ok(uint32_t dec_swreg1, uint32_t vcmd_irq_status)
{
    bool vcmd_ok = ((vcmd_irq_status & XRING_VCODEC_VCMD_IRQ_END) != 0u) &&
                   ((vcmd_irq_status & (XRING_VCODEC_VCMD_IRQ_BUS_ERR |
                                        XRING_VCODEC_VCMD_IRQ_TIMEOUT |
                                        XRING_VCODEC_VCMD_IRQ_CMD_ERR |
                                        XRING_VCODEC_VCMD_IRQ_ABORT)) == 0u);
    bool dec_ok = ((dec_swreg1 & XRING_VC9000D_SW1_DEC_RDY_INT) != 0u) &&
                  ((dec_swreg1 & XRING_VC9000D_SW1_ERR_MASK) == 0u);
    return vcmd_ok && dec_ok;
}

static inline int xring_vdec_s2a1_verify_output(uint32_t dec_swreg1,
                                                uint32_t vcmd_irq_status,
                                                const uint8_t *ppu_y,
                                                const uint8_t *ppu_uv,
                                                struct XringVdecS2a1VerifyResult *out)
{
    uint32_t full_crc;
    if (!out || !ppu_y || !ppu_uv) return -1;
    xring_msmmu_memzero(out, sizeof(*out));
    out->dec_swreg1 = dec_swreg1;
    out->vcmd_irq_status = vcmd_irq_status;
    out->status_ok = xring_vdec_h264_idr_status_ok(dec_swreg1, vcmd_irq_status);
    out->y_crc32 = xring_vdec_crc32(ppu_y, XRING_VDEC_S2A1_Y_SIZE);
    out->uv_crc32 = xring_vdec_crc32(ppu_uv, XRING_VDEC_S2A1_UV_SIZE);
    full_crc = xring_vdec_crc32_update(0xFFFFFFFFu, ppu_y, XRING_VDEC_S2A1_Y_SIZE);
    full_crc = xring_vdec_crc32_update(full_crc, ppu_uv, XRING_VDEC_S2A1_UV_SIZE);
    out->nv12_crc32 = ~full_crc;

    out->y_crc_match = (out->y_crc32 == XRING_VDEC_S2A1_EXPECTED_Y_CRC32);
    out->uv_crc_match = (out->uv_crc32 == XRING_VDEC_S2A1_EXPECTED_UV_CRC32);
    out->nv12_crc_match = (out->nv12_crc32 == XRING_VDEC_S2A1_EXPECTED_NV12_CRC32);
    out->all_pass = out->status_ok && out->y_crc_match && out->uv_crc_match && out->nv12_crc_match;

    if (!out->status_ok) {
        out->err_code = -10;
    } else if (!out->y_crc_match || !out->uv_crc_match || !out->nv12_crc_match) {
        out->err_code = -11;
    } else {
        out->err_code = 0;
    }
    return out->err_code;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_VDEC_H264_IDR_CORE_H */
