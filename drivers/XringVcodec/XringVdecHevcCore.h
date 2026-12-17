/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringVdecHevcCore.h — Clean-room freestanding ITU-T H.265 / HEVC Main (8-bit)
 * and Main10 (10-bit P010LE) bitstream parser (VPS/SPS/PPS/RPS/SliceHeader),
 * 16-slot DPB & RefPicList0/1 manager, silicon-verified XRING O1 VC9000D
 * (0x90011033, bld=0x1FDE, DEC_MODE=0x0C) 768-SWREG builder, tile-info/scaling-
 * list DMA packager, PPU0 8-bit NV12 / 10-bit P010LE configurator, and
 * VCMD v1.5.0 (0x43421500) command stream builder.
 *
 * Every register bitfield, tile-info word, scaling-list transpose, swreg[9]
 * hw_skip_bits, swreg[14..19] RefPicList0/1, swreg[38] long-term mask,
 * swreg[46..49] POC diffs, swreg[314] 8b/10b stride, and swreg[384] PPU0
 * NV12/P010LE format was audited directly against XRING O1 libvpudec.so
 * (HevcSetRegs, HevcInitRefPicList, HevcRunAsic, HevcAllocateResources,
 * HevcDecodeSeqParamSet, HevcDecodePicParamSet, HevcDecodeSliceHeader,
 * DWLPrepareCmds, PPSetOneChannelRegs, UpdateOnePpunitOutFmat).
 *
 * Pure freestanding C11/C++17 (no libc, no floating-point, no heap, no UB).
 */
#ifndef XRING_VDEC_HEVC_CORE_H
#define XRING_VDEC_HEVC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringVdecH264IdrCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. VC9000D HEVC (DEC_MODE=0x0C) & VCMD v1.5.0 Verified Hardware Constants
 * ============================================================================ */

#define XRING_VC9000D_DEC_MODE_HEVC           0x0Cu
#define XRING_VC9000D_SW2_HEVC_SWAP           0x00000400u /* DEC_TAB_SWAP=0, CLK_GATE_E=1 */
#define XRING_VC9000D_SW58_HEVC               0x00006210u /* Single-core XRING O1: AXI_RD/WR_ID_E, 128b, burst=16, b30:29=0 */
#define XRING_VC9000D_SW265_HEVC_OSTD         ((256u << 18) | (256u << 8))
#define XRING_VC9000D_SW275_HEVC_TIMEOUT      0x84FFFFC0u
#define XRING_VC9000D_SW297_HEVC              0x00406000u /* 0x00402000 | 0x00404000 */
#define XRING_VC9000D_SW317_HEVC              0x00001812u /* DWLPrepareCmds single-core (swreg[58][30]==0) */
#define XRING_VC9000D_SW318_HEVC_TIMEOUT      0x85000000u
#define XRING_VC9000D_SW319_HEVC_TIMEOUT      0x85000000u

#define XRING_HEVC_PPU0_OUT_NV12_8BIT         0u
#define XRING_HEVC_PPU0_OUT_P010_10BIT        1u
#define XRING_HEVC_PPU0_SW384_NV12_8BIT       ((1u << 27) | (1u << 2))
#define XRING_HEVC_PPU0_SW384_P010_10BIT      ((1u << 27) | (1u << 18) | (1u << 2)) /* fid=1434=1, fid=1436=0 (P010LE MSB-aligned) */

/* VCMD v1.5.0 (> 0x434214ff) core interrupt gate (DWLPrepareCmds @ 0x57fcc) */
#define XRING_HEVC_VCMD_REG25_MASK            0xFEFFFFFFu
#define XRING_HEVC_VCMD_EXPECTED_INSTRS       16u
#define XRING_HEVC_VCMD_EXPECTED_WORDS        812u
#define XRING_HEVC_VCMD_EXPECTED_BYTES        3248u

/* ITU-T H.265 NALU types */
#define XRING_HEVC_NAL_TRAIL_N                0u
#define XRING_HEVC_NAL_TRAIL_R                1u
#define XRING_HEVC_NAL_TSA_N                  2u
#define XRING_HEVC_NAL_TSA_R                  3u
#define XRING_HEVC_NAL_STSA_N                 4u
#define XRING_HEVC_NAL_STSA_R                 5u
#define XRING_HEVC_NAL_RADL_N                 6u
#define XRING_HEVC_NAL_RADL_R                 7u
#define XRING_HEVC_NAL_RASL_N                 8u
#define XRING_HEVC_NAL_RASL_R                 9u
#define XRING_HEVC_NAL_BLA_W_LP               16u
#define XRING_HEVC_NAL_BLA_W_RADL             17u
#define XRING_HEVC_NAL_BLA_N_LP               18u
#define XRING_HEVC_NAL_IDR_W_RADL             19u
#define XRING_HEVC_NAL_IDR_N_LP               20u
#define XRING_HEVC_NAL_CRA_NUT                21u
#define XRING_HEVC_NAL_VPS                    32u
#define XRING_HEVC_NAL_SPS                    33u
#define XRING_HEVC_NAL_PPS                    34u

#define XRING_HEVC_SLICE_B                    0u
#define XRING_HEVC_SLICE_P                    1u
#define XRING_HEVC_SLICE_I                    2u

#define XRING_HEVC_MAX_VPS                    16u
#define XRING_HEVC_MAX_SPS                    16u
#define XRING_HEVC_MAX_PPS                    64u
#define XRING_HEVC_MAX_ST_RPS                 64u
#define XRING_HEVC_MAX_LT_SPS                 32u
#define XRING_HEVC_MAX_REFS                   16u
#define XRING_HEVC_MAX_DPB_POOL               18u
#define XRING_HEVC_MAX_TILE_COLS              20u
#define XRING_HEVC_MAX_TILE_ROWS              22u
#define XRING_HEVC_MAX_CODED_W                3840u
#define XRING_HEVC_MAX_CODED_H                2176u
#define XRING_HEVC_RBSP_SCRATCH_BYTES         4096u
#define XRING_HEVC_SCALING_LIST_DMA_BYTES     1024u

/* ============================================================================
 * 2. Freestanding Memory Helpers (Volatile Byte Copy -> Zero Clang memcpy)
 * ============================================================================ */

static inline void xring_hevc_memzero(void *dst, size_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    size_t i;
    for (i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static inline void xring_hevc_memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static inline uint32_t xring_hevc_ceil_log2(uint32_t v)
{
    uint32_t bits = 0u;
    if (v <= 1u) return 0u;
    v -= 1u;
    while (v > 0u) {
        bits++;
        v >>= 1;
    }
    return bits;
}

static inline bool xring_hevc_nal_is_irap(uint8_t nal_type)
{
    return (nal_type >= XRING_HEVC_NAL_BLA_W_LP && nal_type <= XRING_HEVC_NAL_CRA_NUT);
}

static inline bool xring_hevc_nal_is_idr(uint8_t nal_type)
{
    return (nal_type == XRING_HEVC_NAL_IDR_W_RADL || nal_type == XRING_HEVC_NAL_IDR_N_LP);
}

/* ============================================================================
 * 3. EBSP->RBSP & Exp-Golomb Bitstream Reader
 * ============================================================================ */

struct XringHevcBitReader {
    const uint8_t *buf;
    size_t         len;
    size_t         bitpos;
    bool           overrun;
};

static inline size_t xring_hevc_ebsp_to_rbsp(const uint8_t *ebsp,
                                             size_t ebsp_len,
                                             uint8_t *rbsp,
                                             size_t rbsp_cap)
{
    size_t i = 0u;
    size_t out = 0u;
    uint32_t zeros = 0u;
    if (!ebsp || !rbsp || rbsp_cap == 0u) return 0u;
    while (i < ebsp_len && out < rbsp_cap) {
        uint8_t b = ebsp[i++];
        if (zeros >= 2u && b == 0x03u) {
            zeros = 0u;
            continue;
        }
        rbsp[out++] = b;
        zeros = (b == 0u) ? (zeros + 1u) : 0u;
    }
    return out;
}

static inline void xring_hevc_br_init(struct XringHevcBitReader *br, const uint8_t *buf, size_t len)
{
    br->buf = buf;
    br->len = len;
    br->bitpos = 0u;
    br->overrun = false;
}

static inline uint32_t xring_hevc_br_u1(struct XringHevcBitReader *br)
{
    size_t byte_i = br->bitpos >> 3;
    uint32_t bit_i = 7u - (uint32_t)(br->bitpos & 7u);
    if (byte_i >= br->len) {
        br->overrun = true;
        return 0u;
    }
    br->bitpos++;
    return (uint32_t)((br->buf[byte_i] >> bit_i) & 1u);
}

static inline uint32_t xring_hevc_br_u(struct XringHevcBitReader *br, uint32_t n)
{
    uint32_t v = 0u;
    uint32_t i;
    if (n > 32u) {
        br->overrun = true;
        return 0u;
    }
    for (i = 0u; i < n; ++i) {
        v = (v << 1) | xring_hevc_br_u1(br);
    }
    return v;
}

static inline void xring_hevc_br_skip(struct XringHevcBitReader *br, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        (void)xring_hevc_br_u1(br);
    }
}

static inline uint32_t xring_hevc_br_ue(struct XringHevcBitReader *br)
{
    uint32_t zeros = 0u;
    while (!br->overrun && zeros < 31u && xring_hevc_br_u1(br) == 0u) {
        zeros++;
    }
    if (br->overrun || zeros >= 31u) {
        br->overrun = true;
        return 0u;
    }
    if (zeros == 0u) return 0u;
    return ((1u << zeros) - 1u) + xring_hevc_br_u(br, zeros);
}

static inline int32_t xring_hevc_br_se(struct XringHevcBitReader *br)
{
    uint32_t code = xring_hevc_br_ue(br);
    if ((code & 1u) != 0u) {
        return (int32_t)((code + 1u) >> 1);
    }
    return -(int32_t)(code >> 1);
}

/* ============================================================================
 * 4. ITU-T H.265 Scaling Lists, Short-Term RPS, VPS, SPS, PPS, Slice Header
 * ============================================================================ */

struct XringHevcScalingList {
    uint8_t dc[8];          /* [0..5] 16x16 DC, [6..7] 32x32 DC (default 16) */
    uint8_t sl4x4[6][16];   /* raster scan 4x4 */
    uint8_t sl8x8[6][64];   /* raster scan 8x8 */
    uint8_t sl16x16[6][64]; /* raster scan 8x8 (upsampled 16x16) */
    uint8_t sl32x32[2][64]; /* raster scan 8x8 (upsampled 32x32) */
};

struct XringHevcStRps {
    uint8_t  num_neg_pics;
    uint8_t  num_pos_pics;
    uint8_t  num_delta_pocs;
    int32_t  delta_poc_s0[XRING_HEVC_MAX_REFS]; /* negative deltas (< 0) */
    int32_t  delta_poc_s1[XRING_HEVC_MAX_REFS]; /* positive deltas (> 0) */
    uint8_t  used_s0[XRING_HEVC_MAX_REFS];
    uint8_t  used_s1[XRING_HEVC_MAX_REFS];
};

struct XringHevcVps {
    bool     valid;
    uint8_t  vps_id;
    uint8_t  max_sub_layers_minus1;
    uint8_t  profile_idc;
    uint8_t  tier_flag;
    uint8_t  level_idc;
};

struct XringHevcSps {
    bool     valid;
    uint8_t  vps_id;
    uint8_t  sps_id;
    uint8_t  max_sub_layers_minus1;
    uint8_t  profile_idc;
    uint8_t  tier_flag;
    uint8_t  level_idc;
    uint8_t  chroma_format_idc;
    uint8_t  separate_colour_plane_flag;
    uint16_t pic_width;
    uint16_t pic_height;
    uint16_t crop_left;
    uint16_t crop_right;
    uint16_t crop_top;
    uint16_t crop_bottom;
    uint16_t display_width;
    uint16_t display_height;
    uint8_t  bit_depth_luma;
    uint8_t  bit_depth_chroma;
    uint8_t  log2_max_poc_lsb;
    uint8_t  max_dec_pic_buffering;
    uint8_t  log2_min_cb_size;
    uint8_t  log2_max_cb_size;
    uint8_t  log2_min_tb_size;
    uint8_t  log2_max_tb_size;
    uint8_t  max_tb_depth_inter;
    uint8_t  max_tb_depth_intra;
    uint8_t  scaling_list_enabled;
    uint8_t  sps_scaling_list_data_present;
    struct XringHevcScalingList scaling;
    uint8_t  amp_enabled;
    uint8_t  sao_enabled;
    uint8_t  pcm_enabled;
    uint8_t  pcm_sample_bit_depth_luma;
    uint8_t  pcm_sample_bit_depth_chroma;
    uint8_t  log2_min_pcm_cb_size;
    uint8_t  log2_max_pcm_cb_size;
    uint8_t  pcm_loop_filter_disabled;
    uint8_t  num_st_rps;
    struct XringHevcStRps st_rps[XRING_HEVC_MAX_ST_RPS];
    uint8_t  long_term_ref_pics_present;
    uint8_t  num_lt_ref_pics_sps;
    uint16_t lt_ref_pic_poc_lsb_sps[XRING_HEVC_MAX_LT_SPS];
    uint8_t  used_by_curr_pic_lt_sps[XRING_HEVC_MAX_LT_SPS];
    uint8_t  temporal_mvp_enabled;
    uint8_t  strong_intra_smoothing;
};

struct XringHevcPps {
    bool     valid;
    uint8_t  pps_id;
    uint8_t  sps_id;
    uint8_t  dependent_slice_segments_enabled;
    uint8_t  output_flag_present;
    uint8_t  num_extra_slice_header_bits;
    uint8_t  sign_data_hiding_enabled;
    uint8_t  cabac_init_present;
    uint8_t  num_ref_idx_l0_default_active; /* minus1 + 1 (1..15) */
    uint8_t  num_ref_idx_l1_default_active; /* minus1 + 1 (1..15) */
    uint8_t  init_qp;                       /* init_qp_minus26 + 26 */
    uint8_t  constrained_intra_pred;
    uint8_t  transform_skip_enabled;
    uint8_t  cu_qp_delta_enabled;
    uint8_t  diff_cu_qp_delta_depth;
    int8_t   cb_qp_offset;
    int8_t   cr_qp_offset;
    uint8_t  slice_chroma_qp_offsets_present;
    uint8_t  weighted_pred;
    uint8_t  weighted_bipred;
    uint8_t  transquant_bypass_enabled;
    uint8_t  tiles_enabled;
    uint8_t  entropy_coding_sync_enabled;
    uint8_t  num_tile_columns;              /* >= 1 */
    uint8_t  num_tile_rows;                 /* >= 1 */
    uint8_t  uniform_spacing_flag;
    uint16_t col_width[XRING_HEVC_MAX_TILE_COLS];
    uint16_t row_height[XRING_HEVC_MAX_TILE_ROWS];
    uint8_t  loop_filter_across_tiles_enabled;
    uint8_t  loop_filter_across_slices_enabled;
    uint8_t  deblocking_filter_control_present;
    uint8_t  deblocking_filter_override_enabled;
    uint8_t  pps_deblocking_filter_disabled;
    int8_t   beta_offset_div2;
    int8_t   tc_offset_div2;
    uint8_t  pps_scaling_list_data_present;
    struct XringHevcScalingList scaling;
    uint8_t  lists_modification_present;
    uint8_t  log2_parallel_merge_level;     /* minus2 + 2 (>= 2) */
    uint8_t  slice_segment_header_extension_present;
};

struct XringHevcSliceHeader {
    uint8_t  nal_unit_type;
    uint8_t  nuh_temporal_id_plus1;
    uint8_t  first_slice_segment_in_pic;
    uint8_t  no_output_of_prior_pics;
    uint8_t  pps_id;
    uint8_t  dependent_slice_segment;
    uint8_t  slice_type;                    /* 0=B, 1=P, 2=I */
    uint8_t  pic_output_flag;
    uint16_t slice_poc_lsb;
    uint16_t hw_skip_bits;                  /* EXACT swreg[9][13:0] (HevcDecodeSliceHeader #832) */
    bool     is_irap;
    bool     is_idr;
    struct XringHevcStRps active_st_rps;
    uint8_t  num_lt_sps;
    uint8_t  num_lt_total;
    int32_t  lt_poc_lsb[XRING_HEVC_MAX_REFS];
    uint8_t  lt_used[XRING_HEVC_MAX_REFS];
    uint8_t  lt_delta_msb_present[XRING_HEVC_MAX_REFS];
    uint32_t lt_delta_msb_cycle[XRING_HEVC_MAX_REFS];
};

/* ITU-T H.265 Table 7-5 & 7-6 Default Scaling Lists */
static inline void xring_hevc_fill_default_scaling_list(struct XringHevcScalingList *sl)
{
    static const uint8_t kDef8x8Intra[64] = {
        16,16,16,16,17,18,21,24, 16,16,16,16,17,19,22,25,
        16,16,17,18,20,22,25,29, 16,16,18,21,24,27,31,36,
        17,17,20,24,30,35,41,48, 18,19,22,27,35,44,54,65,
        21,22,25,31,41,54,70,88, 24,25,29,36,48,65,88,115
    };
    static const uint8_t kDef8x8Inter[64] = {
        16,16,16,16,17,18,20,24, 16,16,16,17,18,20,24,25,
        16,16,17,18,20,24,25,28, 16,17,18,20,24,25,28,33,
        17,18,20,24,25,28,33,41, 18,20,24,25,28,33,41,54,
        20,24,25,28,33,41,54,71, 24,25,28,33,41,54,71,91
    };
    uint32_t m, i;
    if (!sl) return;
    for (i = 0u; i < 8u; ++i) sl->dc[i] = 16u;
    for (m = 0u; m < 6u; ++m) {
        for (i = 0u; i < 16u; ++i) sl->sl4x4[m][i] = 16u;
        xring_hevc_memcpy(sl->sl8x8[m], (m < 3u) ? kDef8x8Intra : kDef8x8Inter, 64u);
        xring_hevc_memcpy(sl->sl16x16[m], (m < 3u) ? kDef8x8Intra : kDef8x8Inter, 64u);
    }
    xring_hevc_memcpy(sl->sl32x32[0], kDef8x8Intra, 64u);
    xring_hevc_memcpy(sl->sl32x32[1], kDef8x8Inter, 64u);
}

/* Pack HEVC scaling list into VC9000D DMA buffer (HevcRunAsic @ 0xa7c48..0xa7df0) */
static inline void xring_hevc_pack_scaling_list_dma(const struct XringHevcScalingList *sl,
                                                    uint8_t *dma_out,
                                                    size_t dma_cap)
{
    uint32_t m, r, c;
    size_t off;
    if (!sl || !dma_out || dma_cap < XRING_HEVC_SCALING_LIST_DMA_BYTES) return;
    xring_hevc_memzero(dma_out, XRING_HEVC_SCALING_LIST_DMA_BYTES);
    /* Bytes 0..7: 8 DC coefficients (16x16[0..5], 32x32[0..1]); 8..15 zero pad */
    xring_hevc_memcpy(dma_out, sl->dc, 8u);
    off = 16u;
    /* Bytes 16..111: 6 x 4x4 matrices transposed */
    for (m = 0u; m < 6u; ++m) {
        for (c = 0u; c < 4u; ++c) {
            for (r = 0u; r < 4u; ++r) {
                dma_out[off++] = sl->sl4x4[m][r * 4u + c];
            }
        }
    }
    /* Bytes 112..1007: 6x8x8 + 6x16x16 + 2x32x32 matrices transposed */
    for (m = 0u; m < 6u; ++m) {
        for (c = 0u; c < 8u; ++c) {
            for (r = 0u; r < 8u; ++r) {
                dma_out[off++] = sl->sl8x8[m][r * 8u + c];
            }
        }
    }
    for (m = 0u; m < 6u; ++m) {
        for (c = 0u; c < 8u; ++c) {
            for (r = 0u; r < 8u; ++r) {
                dma_out[off++] = sl->sl16x16[m][r * 8u + c];
            }
        }
    }
    for (m = 0u; m < 2u; ++m) {
        for (c = 0u; c < 8u; ++c) {
            for (r = 0u; r < 8u; ++r) {
                dma_out[off++] = sl->sl32x32[m][r * 8u + c];
            }
        }
    }
}

/* Parse ITU-T H.265 §7.3.4 scaling_list_data() */
static inline int xring_hevc_parse_scaling_list_data(struct XringHevcBitReader *br,
                                                     struct XringHevcScalingList *sl)
{
    /* ITU-T H.265 upright diagonal scan orders for 4x4 and 8x8 */
    static const uint8_t kDiag4x4[16] = {
         0, 4, 1, 8, 5, 2,12, 9, 6, 3,13,10, 7,14,11,15
    };
    static const uint8_t kDiag8x8[64] = {
         0, 8, 1,16, 9, 2,24,17, 10, 3,32,25,18,11, 4,40,
        33,26,19,12, 5,48,41,34, 27,20,13, 6,56,49,42,35,
        28,21,14, 7,57,50,43,36, 29,22,15,58,51,44,37,30,
        23,59,52,45,38,31,60,53, 46,39,61,54,47,62,55,63
    };
    uint32_t size_id, matrix_id;
    xring_hevc_fill_default_scaling_list(sl);

    for (size_id = 0u; size_id < 4u; ++size_id) {
        uint32_t step = (size_id == 3u) ? 3u : 1u;
        for (matrix_id = 0u; matrix_id < 6u; matrix_id += step) {
            uint32_t m_idx = (size_id == 3u) ? (matrix_id / 3u) : matrix_id;
            uint8_t *dst = (size_id == 0u) ? sl->sl4x4[m_idx] :
                           (size_id == 1u) ? sl->sl8x8[m_idx] :
                           (size_id == 2u) ? sl->sl16x16[m_idx] : sl->sl32x32[m_idx];
            uint32_t coef_num = (size_id == 0u) ? 16u : 64u;
            uint32_t pred_mode_flag = xring_hevc_br_u1(br);
            if (!pred_mode_flag) {
                uint32_t delta = xring_hevc_br_ue(br);
                if (delta > 0u) {
                    uint32_t ref_mid = matrix_id - delta * step;
                    uint32_t ref_idx = (size_id == 3u) ? (ref_mid / 3u) : ref_mid;
                    if (ref_mid >= matrix_id || ref_idx >= ((size_id == 3u) ? 2u : 6u)) {
                        return -1;
                    }
                    const uint8_t *src = (size_id == 0u) ? sl->sl4x4[ref_idx] :
                                         (size_id == 1u) ? sl->sl8x8[ref_idx] :
                                         (size_id == 2u) ? sl->sl16x16[ref_idx] : sl->sl32x32[ref_idx];
                    xring_hevc_memcpy(dst, src, coef_num);
                    if (size_id == 2u) sl->dc[m_idx] = sl->dc[ref_idx];
                    else if (size_id == 3u) sl->dc[6u + m_idx] = sl->dc[6u + ref_idx];
                }
                /* delta == 0 keeps default scaling list already filled */
            } else {
                int32_t next_coef = 8;
                uint32_t i;
                if (size_id > 1u) {
                    int32_t dc_m8 = xring_hevc_br_se(br);
                    next_coef = dc_m8 + 8;
                    if (next_coef < 1 || next_coef > 255) return -2;
                    if (size_id == 2u) sl->dc[m_idx] = (uint8_t)next_coef;
                    else sl->dc[6u + m_idx] = (uint8_t)next_coef;
                }
                for (i = 0u; i < coef_num; ++i) {
                    int32_t d = xring_hevc_br_se(br);
                    next_coef = (next_coef + d + 256) & 0xFF;
                    dst[(size_id == 0u) ? kDiag4x4[i] : kDiag8x8[i]] = (uint8_t)next_coef;
                }
            }
            if (br->overrun) return -3;
        }
    }
    return 0;
}

/* Parse ITU-T H.265 §7.3.3 profile_tier_level() */
static inline int xring_hevc_parse_ptl(struct XringHevcBitReader *br,
                                       bool profile_present,
                                       uint8_t max_sub_layers_minus1,
                                       uint8_t *out_profile,
                                       uint8_t *out_tier,
                                       uint8_t *out_level)
{
    uint8_t sub_prof[8];
    uint8_t sub_lvl[8];
    uint32_t i;

    if (max_sub_layers_minus1 >= 8u) return -1;
    if (profile_present) {
        (void)xring_hevc_br_u(br, 2u); /* general_profile_space */
        uint32_t tier = xring_hevc_br_u1(br);
        uint32_t prof = xring_hevc_br_u(br, 5u);
        if (out_tier) *out_tier = (uint8_t)tier;
        if (out_profile) *out_profile = (uint8_t)prof;
        xring_hevc_br_skip(br, 32u); /* general_profile_compatibility_flag[32] */
        xring_hevc_br_skip(br, 48u); /* progressive/interlaced/constraint flags */
    }
    {
        uint32_t lvl = xring_hevc_br_u(br, 8u);
        if (out_level) *out_level = (uint8_t)lvl;
    }
    for (i = 0u; i < max_sub_layers_minus1; ++i) {
        sub_prof[i] = (uint8_t)xring_hevc_br_u1(br);
        sub_lvl[i]  = (uint8_t)xring_hevc_br_u1(br);
    }
    if (max_sub_layers_minus1 > 0u) {
        for (i = max_sub_layers_minus1; i < 8u; ++i) {
            xring_hevc_br_skip(br, 2u);
        }
    }
    for (i = 0u; i < max_sub_layers_minus1; ++i) {
        if (sub_prof[i]) {
            xring_hevc_br_skip(br, 88u);
        }
        if (sub_lvl[i]) {
            xring_hevc_br_skip(br, 8u);
        }
    }
    return br->overrun ? -2 : 0;
}

/* Parse ITU-T H.265 §7.3.7 st_ref_pic_set(stRpsIdx) */
static inline int xring_hevc_parse_st_rps(struct XringHevcBitReader *br,
                                          const struct XringHevcStRps *sps_rps,
                                          uint8_t num_sps_rps,
                                          uint8_t st_rps_idx,
                                          struct XringHevcStRps *out)
{
    uint32_t inter_pred = 0u;
    xring_hevc_memzero(out, sizeof(*out));

    if (st_rps_idx != 0u) {
        inter_pred = xring_hevc_br_u1(br);
    }
    if (inter_pred != 0u) {
        uint32_t delta_idx_minus1 = 0u;
        uint32_t ref_idx;
        const struct XringHevcStRps *ref;
        uint32_t delta_rps_sign, abs_delta_rps_minus1;
        int32_t delta_rps;
        uint8_t used_flag[XRING_HEVC_MAX_REFS + 1u];
        uint8_t use_delta[XRING_HEVC_MAX_REFS + 1u];
        uint32_t j, n_ref_tot;
        uint32_t neg_cnt = 0u, pos_cnt = 0u;

        if (st_rps_idx == num_sps_rps) {
            delta_idx_minus1 = xring_hevc_br_ue(br);
        }
        if (delta_idx_minus1 + 1u > st_rps_idx) return -1;
        ref_idx = st_rps_idx - (delta_idx_minus1 + 1u);
        if (ref_idx >= num_sps_rps) return -2;
        ref = &sps_rps[ref_idx];

        delta_rps_sign = xring_hevc_br_u1(br);
        abs_delta_rps_minus1 = xring_hevc_br_ue(br);
        delta_rps = (delta_rps_sign ? -1 : 1) * (int32_t)(abs_delta_rps_minus1 + 1u);

        n_ref_tot = ref->num_delta_pocs;
        if (n_ref_tot > XRING_HEVC_MAX_REFS) return -3;
        for (j = 0u; j <= n_ref_tot; ++j) {
            used_flag[j] = (uint8_t)xring_hevc_br_u1(br);
            if (!used_flag[j]) {
                use_delta[j] = (uint8_t)xring_hevc_br_u1(br);
            } else {
                use_delta[j] = 1u;
            }
        }
        if (br->overrun) return -4;

        /* Build S0 (negative deltas) */
        for (int32_t k = (int32_t)ref->num_pos_pics - 1; k >= 0; --k) {
            uint32_t idx = (uint32_t)ref->num_neg_pics + (uint32_t)k;
            int32_t dpoc = ref->delta_poc_s1[k] + delta_rps;
            if (dpoc < 0 && use_delta[idx]) {
                if (neg_cnt >= XRING_HEVC_MAX_REFS) return -5;
                out->delta_poc_s0[neg_cnt] = dpoc;
                out->used_s0[neg_cnt] = used_flag[idx];
                neg_cnt++;
            }
        }
        if (delta_rps < 0 && use_delta[n_ref_tot]) {
            if (neg_cnt >= XRING_HEVC_MAX_REFS) return -5;
            out->delta_poc_s0[neg_cnt] = delta_rps;
            out->used_s0[neg_cnt] = used_flag[n_ref_tot];
            neg_cnt++;
        }
        for (j = 0u; j < ref->num_neg_pics; ++j) {
            int32_t dpoc = ref->delta_poc_s0[j] + delta_rps;
            if (dpoc < 0 && use_delta[j]) {
                if (neg_cnt >= XRING_HEVC_MAX_REFS) return -5;
                out->delta_poc_s0[neg_cnt] = dpoc;
                out->used_s0[neg_cnt] = used_flag[j];
                neg_cnt++;
            }
        }
        /* Build S1 (positive deltas) */
        for (int32_t k = (int32_t)ref->num_neg_pics - 1; k >= 0; --k) {
            int32_t dpoc = ref->delta_poc_s0[k] + delta_rps;
            if (dpoc > 0 && use_delta[k]) {
                if (pos_cnt >= XRING_HEVC_MAX_REFS) return -6;
                out->delta_poc_s1[pos_cnt] = dpoc;
                out->used_s1[pos_cnt] = used_flag[k];
                pos_cnt++;
            }
        }
        if (delta_rps > 0 && use_delta[n_ref_tot]) {
            if (pos_cnt >= XRING_HEVC_MAX_REFS) return -6;
            out->delta_poc_s1[pos_cnt] = delta_rps;
            out->used_s1[pos_cnt] = used_flag[n_ref_tot];
            pos_cnt++;
        }
        for (j = 0u; j < ref->num_pos_pics; ++j) {
            uint32_t idx = (uint32_t)ref->num_neg_pics + j;
            int32_t dpoc = ref->delta_poc_s1[j] + delta_rps;
            if (dpoc > 0 && use_delta[idx]) {
                if (pos_cnt >= XRING_HEVC_MAX_REFS) return -6;
                out->delta_poc_s1[pos_cnt] = dpoc;
                out->used_s1[pos_cnt] = used_flag[idx];
                pos_cnt++;
            }
        }
        out->num_neg_pics = (uint8_t)neg_cnt;
        out->num_pos_pics = (uint8_t)pos_cnt;
        out->num_delta_pocs = (uint8_t)(neg_cnt + pos_cnt);
    } else {
        uint32_t nneg = xring_hevc_br_ue(br);
        uint32_t npos = xring_hevc_br_ue(br);
        uint32_t i;
        int32_t prev = 0;
        if (nneg > XRING_HEVC_MAX_REFS || npos > XRING_HEVC_MAX_REFS ||
            nneg + npos > XRING_HEVC_MAX_REFS) {
            return -7;
        }
        out->num_neg_pics = (uint8_t)nneg;
        out->num_pos_pics = (uint8_t)npos;
        out->num_delta_pocs = (uint8_t)(nneg + npos);
        for (i = 0u; i < nneg; ++i) {
            uint32_t d = xring_hevc_br_ue(br) + 1u;
            prev -= (int32_t)d;
            out->delta_poc_s0[i] = prev;
            out->used_s0[i] = (uint8_t)xring_hevc_br_u1(br);
        }
        prev = 0;
        for (i = 0u; i < npos; ++i) {
            uint32_t d = xring_hevc_br_ue(br) + 1u;
            prev += (int32_t)d;
            out->delta_poc_s1[i] = prev;
            out->used_s1[i] = (uint8_t)xring_hevc_br_u1(br);
        }
    }
    return br->overrun ? -8 : 0;
}

/* Parse HEVC VPS (NAL type 32; payload starts AFTER 2-byte NALU header) */
static inline int xring_hevc_parse_vps(const uint8_t *ebsp,
                                       size_t ebsp_len,
                                       uint8_t *rbsp_scratch,
                                       size_t rbsp_cap,
                                       struct XringHevcVps *vps_out)
{
    struct XringHevcBitReader br;
    size_t rbsp_len;
    if (!ebsp || !rbsp_scratch || !vps_out || ebsp_len < 4u) return -1;
    rbsp_len = xring_hevc_ebsp_to_rbsp(ebsp, ebsp_len, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 4u) return -2;

    xring_hevc_memzero(vps_out, sizeof(*vps_out));
    xring_hevc_br_init(&br, rbsp_scratch, rbsp_len);
    vps_out->vps_id = (uint8_t)xring_hevc_br_u(&br, 4u);
    xring_hevc_br_skip(&br, 2u); /* base_layer_internal/available */
    xring_hevc_br_skip(&br, 6u); /* max_layers_minus1 */
    vps_out->max_sub_layers_minus1 = (uint8_t)xring_hevc_br_u(&br, 3u);
    xring_hevc_br_skip(&br, 1u); /* temporal_id_nesting */
    xring_hevc_br_skip(&br, 16u); /* reserved_0xffff_16bits */
    if (xring_hevc_parse_ptl(&br, true, vps_out->max_sub_layers_minus1,
                             &vps_out->profile_idc, &vps_out->tier_flag, &vps_out->level_idc) != 0) {
        return -3;
    }
    vps_out->valid = true;
    return 0;
}

/* Parse HEVC SPS (NAL type 33; payload starts AFTER 2-byte NALU header) */
static inline int xring_hevc_parse_sps(const uint8_t *ebsp,
                                       size_t ebsp_len,
                                       uint8_t *rbsp_scratch,
                                       size_t rbsp_cap,
                                       struct XringHevcSps *sps_out)
{
    struct XringHevcBitReader br;
    size_t rbsp_len;
    uint32_t sps_id, chroma, w, h, bdl, bdc, poc_m4, sub_ord, i;
    uint32_t min_cb_m3, diff_max_min_cb, min_tb_m2, diff_max_min_tb;

    if (!ebsp || !rbsp_scratch || !sps_out || ebsp_len < 8u) return -1;
    rbsp_len = xring_hevc_ebsp_to_rbsp(ebsp, ebsp_len, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 8u) return -2;

    xring_hevc_memzero(sps_out, sizeof(*sps_out));
    xring_hevc_fill_default_scaling_list(&sps_out->scaling);
    xring_hevc_br_init(&br, rbsp_scratch, rbsp_len);

    sps_out->vps_id = (uint8_t)xring_hevc_br_u(&br, 4u);
    sps_out->max_sub_layers_minus1 = (uint8_t)xring_hevc_br_u(&br, 3u);
    (void)xring_hevc_br_u1(&br); /* sps_temporal_id_nesting_flag */
    if (xring_hevc_parse_ptl(&br, true, sps_out->max_sub_layers_minus1,
                             &sps_out->profile_idc, &sps_out->tier_flag, &sps_out->level_idc) != 0) {
        return -3;
    }

    sps_id = xring_hevc_br_ue(&br);
    if (sps_id >= XRING_HEVC_MAX_SPS) return -4;
    sps_out->sps_id = (uint8_t)sps_id;

    chroma = xring_hevc_br_ue(&br);
    if (chroma != 1u) return -5; /* 4:2:0 only */
    sps_out->chroma_format_idc = (uint8_t)chroma;
    if (chroma == 3u) {
        sps_out->separate_colour_plane_flag = (uint8_t)xring_hevc_br_u1(&br);
    }

    w = xring_hevc_br_ue(&br);
    h = xring_hevc_br_ue(&br);
    if (w < 16u || h < 16u || w > XRING_HEVC_MAX_CODED_W || h > XRING_HEVC_MAX_CODED_H ||
        (w & 7u) != 0u || (h & 7u) != 0u) {
        return -6;
    }
    sps_out->pic_width = (uint16_t)w;
    sps_out->pic_height = (uint16_t)h;

    if (xring_hevc_br_u1(&br) != 0u) { /* conformance_window_flag */
        uint32_t cl = xring_hevc_br_ue(&br) * 2u;
        uint32_t cr = xring_hevc_br_ue(&br) * 2u;
        uint32_t ct = xring_hevc_br_ue(&br) * 2u;
        uint32_t cb = xring_hevc_br_ue(&br) * 2u;
        if (cl + cr >= w || ct + cb >= h) return -7;
        sps_out->crop_left = (uint16_t)cl;
        sps_out->crop_right = (uint16_t)cr;
        sps_out->crop_top = (uint16_t)ct;
        sps_out->crop_bottom = (uint16_t)cb;
    }
    sps_out->display_width  = (uint16_t)(w - sps_out->crop_left - sps_out->crop_right);
    sps_out->display_height = (uint16_t)(h - sps_out->crop_top - sps_out->crop_bottom);

    bdl = xring_hevc_br_ue(&br) + 8u;
    bdc = xring_hevc_br_ue(&br) + 8u;
    if ((bdl != 8u && bdl != 10u) || (bdc != 8u && bdc != 10u)) return -8;
    sps_out->bit_depth_luma = (uint8_t)bdl;
    sps_out->bit_depth_chroma = (uint8_t)bdc;

    poc_m4 = xring_hevc_br_ue(&br);
    if (poc_m4 > 12u) return -9;
    sps_out->log2_max_poc_lsb = (uint8_t)(poc_m4 + 4u);

    sub_ord = xring_hevc_br_u1(&br);
    {
        uint32_t start = sub_ord ? 0u : sps_out->max_sub_layers_minus1;
        uint32_t max_dpb = 1u;
        for (i = start; i <= sps_out->max_sub_layers_minus1; ++i) {
            uint32_t buf_m1 = xring_hevc_br_ue(&br);
            (void)xring_hevc_br_ue(&br); /* max_num_reorder_pics */
            (void)xring_hevc_br_ue(&br); /* max_latency_increase_plus1 */
            if (buf_m1 + 1u > max_dpb) max_dpb = buf_m1 + 1u;
        }
        if (max_dpb > XRING_HEVC_MAX_REFS) max_dpb = XRING_HEVC_MAX_REFS;
        sps_out->max_dec_pic_buffering = (uint8_t)max_dpb;
    }

    min_cb_m3 = xring_hevc_br_ue(&br);
    diff_max_min_cb = xring_hevc_br_ue(&br);
    min_tb_m2 = xring_hevc_br_ue(&br);
    diff_max_min_tb = xring_hevc_br_ue(&br);
    sps_out->log2_min_cb_size = (uint8_t)(min_cb_m3 + 3u);
    sps_out->log2_max_cb_size = (uint8_t)(sps_out->log2_min_cb_size + diff_max_min_cb);
    sps_out->log2_min_tb_size = (uint8_t)(min_tb_m2 + 2u);
    sps_out->log2_max_tb_size = (uint8_t)(sps_out->log2_min_tb_size + diff_max_min_tb);
    if (sps_out->log2_min_cb_size < 3u || sps_out->log2_max_cb_size > 6u ||
        sps_out->log2_min_tb_size < 2u || sps_out->log2_max_tb_size > 5u ||
        sps_out->log2_max_tb_size > sps_out->log2_max_cb_size) {
        return -10;
    }

    sps_out->max_tb_depth_inter = (uint8_t)xring_hevc_br_ue(&br);
    sps_out->max_tb_depth_intra = (uint8_t)xring_hevc_br_ue(&br);
    sps_out->scaling_list_enabled = (uint8_t)xring_hevc_br_u1(&br);
    if (sps_out->scaling_list_enabled) {
        sps_out->sps_scaling_list_data_present = (uint8_t)xring_hevc_br_u1(&br);
        if (sps_out->sps_scaling_list_data_present) {
            if (xring_hevc_parse_scaling_list_data(&br, &sps_out->scaling) != 0) return -11;
        }
    }
    sps_out->amp_enabled = (uint8_t)xring_hevc_br_u1(&br);
    sps_out->sao_enabled = (uint8_t)xring_hevc_br_u1(&br);
    sps_out->pcm_enabled = (uint8_t)xring_hevc_br_u1(&br);
    if (sps_out->pcm_enabled) {
        sps_out->pcm_sample_bit_depth_luma   = (uint8_t)(xring_hevc_br_u(&br, 4u) + 1u);
        sps_out->pcm_sample_bit_depth_chroma = (uint8_t)(xring_hevc_br_u(&br, 4u) + 1u);
        sps_out->log2_min_pcm_cb_size        = (uint8_t)(xring_hevc_br_ue(&br) + 3u);
        sps_out->log2_max_pcm_cb_size        = (uint8_t)(sps_out->log2_min_pcm_cb_size + xring_hevc_br_ue(&br));
        sps_out->pcm_loop_filter_disabled    = (uint8_t)xring_hevc_br_u1(&br);
    }

    {
        uint32_t n_st = xring_hevc_br_ue(&br);
        if (n_st > XRING_HEVC_MAX_ST_RPS) return -12;
        sps_out->num_st_rps = (uint8_t)n_st;
        for (i = 0u; i < n_st; ++i) {
            if (xring_hevc_parse_st_rps(&br, sps_out->st_rps, (uint8_t)n_st,
                                        (uint8_t)i, &sps_out->st_rps[i]) != 0) {
                return -13;
            }
        }
    }

    sps_out->long_term_ref_pics_present = (uint8_t)xring_hevc_br_u1(&br);
    if (sps_out->long_term_ref_pics_present) {
        uint32_t n_lt = xring_hevc_br_ue(&br);
        if (n_lt > XRING_HEVC_MAX_LT_SPS) return -14;
        sps_out->num_lt_ref_pics_sps = (uint8_t)n_lt;
        for (i = 0u; i < n_lt; ++i) {
            sps_out->lt_ref_pic_poc_lsb_sps[i]  = (uint16_t)xring_hevc_br_u(&br, sps_out->log2_max_poc_lsb);
            sps_out->used_by_curr_pic_lt_sps[i] = (uint8_t)xring_hevc_br_u1(&br);
        }
    }

    sps_out->temporal_mvp_enabled   = (uint8_t)xring_hevc_br_u1(&br);
    sps_out->strong_intra_smoothing = (uint8_t)xring_hevc_br_u1(&br);

    if (br.overrun) return -15;
    sps_out->valid = true;
    return 0;
}

/* Parse HEVC PPS (NAL type 34; payload starts AFTER 2-byte NALU header) */
static inline int xring_hevc_parse_pps(const uint8_t *ebsp,
                                       size_t ebsp_len,
                                       uint8_t *rbsp_scratch,
                                       size_t rbsp_cap,
                                       struct XringHevcPps *pps_out)
{
    struct XringHevcBitReader br;
    size_t rbsp_len;
    uint32_t pps_id, sps_id, l0_m1, l1_m1, pm_m2, i;
    int32_t init_qp_m26, cb_off, cr_off;

    if (!ebsp || !rbsp_scratch || !pps_out || ebsp_len < 3u) return -1;
    rbsp_len = xring_hevc_ebsp_to_rbsp(ebsp, ebsp_len, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 3u) return -2;

    xring_hevc_memzero(pps_out, sizeof(*pps_out));
    xring_hevc_fill_default_scaling_list(&pps_out->scaling);
    pps_out->num_tile_columns = 1u;
    pps_out->num_tile_rows = 1u;
    pps_out->uniform_spacing_flag = 1u;
    pps_out->loop_filter_across_tiles_enabled = 1u;
    xring_hevc_br_init(&br, rbsp_scratch, rbsp_len);

    pps_id = xring_hevc_br_ue(&br);
    sps_id = xring_hevc_br_ue(&br);
    if (pps_id >= XRING_HEVC_MAX_PPS || sps_id >= XRING_HEVC_MAX_SPS) return -3;
    pps_out->pps_id = (uint8_t)pps_id;
    pps_out->sps_id = (uint8_t)sps_id;

    pps_out->dependent_slice_segments_enabled = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->output_flag_present              = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->num_extra_slice_header_bits      = (uint8_t)xring_hevc_br_u(&br, 3u);
    pps_out->sign_data_hiding_enabled         = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->cabac_init_present               = (uint8_t)xring_hevc_br_u1(&br);

    l0_m1 = xring_hevc_br_ue(&br);
    l1_m1 = xring_hevc_br_ue(&br);
    if (l0_m1 > 14u || l1_m1 > 14u) return -4;
    pps_out->num_ref_idx_l0_default_active = (uint8_t)(l0_m1 + 1u);
    pps_out->num_ref_idx_l1_default_active = (uint8_t)(l1_m1 + 1u);

    init_qp_m26 = xring_hevc_br_se(&br);
    if (init_qp_m26 < -38 || init_qp_m26 > 25) return -5;
    pps_out->init_qp = (uint8_t)(init_qp_m26 + 26);

    pps_out->constrained_intra_pred = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->transform_skip_enabled = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->cu_qp_delta_enabled    = (uint8_t)xring_hevc_br_u1(&br);
    if (pps_out->cu_qp_delta_enabled) {
        pps_out->diff_cu_qp_delta_depth = (uint8_t)xring_hevc_br_ue(&br);
    }

    cb_off = xring_hevc_br_se(&br);
    cr_off = xring_hevc_br_se(&br);
    if (cb_off < -12 || cb_off > 12 || cr_off < -12 || cr_off > 12) return -6;
    pps_out->cb_qp_offset = (int8_t)cb_off;
    pps_out->cr_qp_offset = (int8_t)cr_off;

    pps_out->slice_chroma_qp_offsets_present = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->weighted_pred                   = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->weighted_bipred                 = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->transquant_bypass_enabled       = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->tiles_enabled                   = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->entropy_coding_sync_enabled     = (uint8_t)xring_hevc_br_u1(&br);

    if (pps_out->tiles_enabled) {
        uint32_t ncols = xring_hevc_br_ue(&br) + 1u;
        uint32_t nrows = xring_hevc_br_ue(&br) + 1u;
        if (ncols == 0u || nrows == 0u ||
            ncols > XRING_HEVC_MAX_TILE_COLS || nrows > XRING_HEVC_MAX_TILE_ROWS) {
            return -7;
        }
        pps_out->num_tile_columns = (uint8_t)ncols;
        pps_out->num_tile_rows = (uint8_t)nrows;
        pps_out->uniform_spacing_flag = (uint8_t)xring_hevc_br_u1(&br);
        if (!pps_out->uniform_spacing_flag) {
            for (i = 0u; i + 1u < ncols; ++i) {
                pps_out->col_width[i] = (uint16_t)(xring_hevc_br_ue(&br) + 1u);
            }
            for (i = 0u; i + 1u < nrows; ++i) {
                pps_out->row_height[i] = (uint16_t)(xring_hevc_br_ue(&br) + 1u);
            }
        }
        pps_out->loop_filter_across_tiles_enabled = (uint8_t)xring_hevc_br_u1(&br);
    }

    pps_out->loop_filter_across_slices_enabled = (uint8_t)xring_hevc_br_u1(&br);
    pps_out->deblocking_filter_control_present = (uint8_t)xring_hevc_br_u1(&br);
    if (pps_out->deblocking_filter_control_present) {
        pps_out->deblocking_filter_override_enabled = (uint8_t)xring_hevc_br_u1(&br);
        pps_out->pps_deblocking_filter_disabled     = (uint8_t)xring_hevc_br_u1(&br);
        if (!pps_out->pps_deblocking_filter_disabled) {
            pps_out->beta_offset_div2 = (int8_t)xring_hevc_br_se(&br);
            pps_out->tc_offset_div2   = (int8_t)xring_hevc_br_se(&br);
        }
    }

    pps_out->pps_scaling_list_data_present = (uint8_t)xring_hevc_br_u1(&br);
    if (pps_out->pps_scaling_list_data_present) {
        if (xring_hevc_parse_scaling_list_data(&br, &pps_out->scaling) != 0) return -8;
    }

    pps_out->lists_modification_present = (uint8_t)xring_hevc_br_u1(&br);
    pm_m2 = xring_hevc_br_ue(&br);
    if (pm_m2 > 6u) return -9;
    pps_out->log2_parallel_merge_level = (uint8_t)(pm_m2 + 2u);
    pps_out->slice_segment_header_extension_present = (uint8_t)xring_hevc_br_u1(&br);

    if (br.overrun) return -10;
    pps_out->valid = true;
    return 0;
}

/* ============================================================================
 * 5. HEVC Annex-B AU Scanner & Slice Segment Header Parser (w/ hw_skip_bits)
 * ============================================================================ */

struct XringHevcAuScanResult {
    uint32_t vps_updated;
    uint32_t sps_updated;
    uint32_t pps_updated;
    bool     has_vcl;
    uint8_t  slice_nal_hdr0;
    uint8_t  slice_nal_hdr1;
    size_t   slice_sc_offset;
    size_t   slice_payload_offset;
    size_t   slice_payload_len;
    size_t   vcl_stream_len;
};

struct XringHevcScanScratch {
    uint8_t             rbsp[XRING_HEVC_RBSP_SCRATCH_BYTES];
    struct XringHevcVps tmp_vps;
    struct XringHevcSps tmp_sps;
    struct XringHevcPps tmp_pps;
};

static inline int xring_hevc_scan_annexb_au(const uint8_t *annexb,
                                            size_t annexb_len,
                                            struct XringHevcVps vps_tbl[XRING_HEVC_MAX_VPS],
                                            struct XringHevcSps sps_tbl[XRING_HEVC_MAX_SPS],
                                            struct XringHevcPps pps_tbl[XRING_HEVC_MAX_PPS],
                                            struct XringHevcScanScratch *scratch,
                                            struct XringHevcAuScanResult *out)
{
    size_t pos = 0u;
    if (!annexb || !vps_tbl || !sps_tbl || !pps_tbl || !scratch || !out || annexb_len < 5u) {
        return -1;
    }
    xring_hevc_memzero(out, sizeof(*out));

    while (pos + 3u < annexb_len) {
        size_t sc_len = 0u;
        size_t sc_off = pos;
        if (annexb[pos] == 0u && annexb[pos + 1u] == 0u && annexb[pos + 2u] == 1u) {
            sc_len = 3u;
        } else if (pos + 4u <= annexb_len && annexb[pos] == 0u && annexb[pos + 1u] == 0u &&
                   annexb[pos + 2u] == 0u && annexb[pos + 3u] == 1u) {
            sc_len = 4u;
        } else {
            pos++;
            continue;
        }

        size_t nal_start = sc_off + sc_len;
        size_t j = nal_start;
        while (j + 2u < annexb_len) {
            if (annexb[j] == 0u && annexb[j + 1u] == 0u &&
                (annexb[j + 2u] == 1u ||
                 (j + 3u < annexb_len && annexb[j + 2u] == 0u && annexb[j + 3u] == 1u))) {
                break;
            }
            j++;
        }
        if (j + 2u >= annexb_len) j = annexb_len;

        if (j >= nal_start + 2u) {
            uint8_t hdr0 = annexb[nal_start];
            uint8_t hdr1 = annexb[nal_start + 1u];
            uint8_t nal_type = (uint8_t)((hdr0 >> 1) & 0x3Fu);
            const uint8_t *body = annexb + nal_start + 2u;
            size_t body_len = j - (nal_start + 2u);

            if (nal_type == XRING_HEVC_NAL_VPS) {
                if (xring_hevc_parse_vps(body, body_len, scratch->rbsp,
                                         XRING_HEVC_RBSP_SCRATCH_BYTES, &scratch->tmp_vps) == 0) {
                    xring_hevc_memcpy(&vps_tbl[scratch->tmp_vps.vps_id], &scratch->tmp_vps, sizeof(scratch->tmp_vps));
                    out->vps_updated++;
                }
            } else if (nal_type == XRING_HEVC_NAL_SPS) {
                if (xring_hevc_parse_sps(body, body_len, scratch->rbsp,
                                         XRING_HEVC_RBSP_SCRATCH_BYTES, &scratch->tmp_sps) == 0) {
                    xring_hevc_memcpy(&sps_tbl[scratch->tmp_sps.sps_id], &scratch->tmp_sps, sizeof(scratch->tmp_sps));
                    out->sps_updated++;
                }
            } else if (nal_type == XRING_HEVC_NAL_PPS) {
                if (xring_hevc_parse_pps(body, body_len, scratch->rbsp,
                                         XRING_HEVC_RBSP_SCRATCH_BYTES, &scratch->tmp_pps) == 0) {
                    xring_hevc_memcpy(&pps_tbl[scratch->tmp_pps.pps_id], &scratch->tmp_pps, sizeof(scratch->tmp_pps));
                    out->pps_updated++;
                }
            } else if (nal_type < 32u && !out->has_vcl) {
                out->has_vcl = true;
                out->slice_nal_hdr0 = hdr0;
                out->slice_nal_hdr1 = hdr1;
                out->slice_sc_offset = sc_off;
                out->slice_payload_offset = nal_start + 2u;
                out->slice_payload_len = body_len;
                out->vcl_stream_len = annexb_len - sc_off;
            }
        }
        pos = j;
    }

    return out->has_vcl ? 0 : -2;
}

/* Parse HEVC Slice Segment Header & measure EXACT swreg[9][13:0] hw_skip_bits
 * (matches HevcDecodeSliceHeader @ 0xbdef4..0xbe2b4 bit-for-bit!) */
static inline int xring_hevc_parse_slice_header(uint8_t nal_hdr0,
                                                uint8_t nal_hdr1,
                                                const uint8_t *ebsp,
                                                size_t ebsp_len,
                                                const struct XringHevcSps sps_tbl[XRING_HEVC_MAX_SPS],
                                                const struct XringHevcPps pps_tbl[XRING_HEVC_MAX_PPS],
                                                uint8_t *rbsp_scratch,
                                                size_t rbsp_cap,
                                                struct XringHevcSliceHeader *out)
{
    struct XringHevcBitReader br;
    size_t parse_ebsp = (ebsp_len > 512u) ? 512u : ebsp_len;
    size_t rbsp_len;
    uint32_t pps_id, stype;
    const struct XringHevcPps *pps;
    const struct XringHevcSps *sps;
    size_t skip_start_bit;

    if (!ebsp || !sps_tbl || !pps_tbl || !rbsp_scratch || !out || ebsp_len < 1u) return -1;
    rbsp_len = xring_hevc_ebsp_to_rbsp(ebsp, parse_ebsp, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 1u) return -2;

    xring_hevc_memzero(out, sizeof(*out));
    out->nal_unit_type = (uint8_t)((nal_hdr0 >> 1) & 0x3Fu);
    out->nuh_temporal_id_plus1 = (uint8_t)(nal_hdr1 & 0x07u);
    out->is_irap = xring_hevc_nal_is_irap(out->nal_unit_type);
    out->is_idr  = xring_hevc_nal_is_idr(out->nal_unit_type);
    out->pic_output_flag = 1u;

    xring_hevc_br_init(&br, rbsp_scratch, rbsp_len);
    out->first_slice_segment_in_pic = (uint8_t)xring_hevc_br_u1(&br);
    if (out->is_irap) {
        out->no_output_of_prior_pics = (uint8_t)xring_hevc_br_u1(&br);
    }

    pps_id = xring_hevc_br_ue(&br);
    if (pps_id >= XRING_HEVC_MAX_PPS || !pps_tbl[pps_id].valid) return -3;
    pps = &pps_tbl[pps_id];
    if (pps->sps_id >= XRING_HEVC_MAX_SPS || !sps_tbl[pps->sps_id].valid) return -4;
    sps = &sps_tbl[pps->sps_id];
    out->pps_id = (uint8_t)pps_id;

    if (!out->first_slice_segment_in_pic) {
        uint32_t ctb_sz = 1u << sps->log2_max_cb_size;
        uint32_t pic_w_ctbs = ((uint32_t)sps->pic_width + ctb_sz - 1u) / ctb_sz;
        uint32_t pic_h_ctbs = ((uint32_t)sps->pic_height + ctb_sz - 1u) / ctb_sz;
        uint32_t addr_bits = xring_hevc_ceil_log2(pic_w_ctbs * pic_h_ctbs);
        if (pps->dependent_slice_segments_enabled) {
            out->dependent_slice_segment = (uint8_t)xring_hevc_br_u1(&br);
        }
        xring_hevc_br_skip(&br, addr_bits);
    }

    if (out->dependent_slice_segment) return -5;

    if (pps->num_extra_slice_header_bits > 0u) {
        xring_hevc_br_skip(&br, pps->num_extra_slice_header_bits);
    }

    stype = xring_hevc_br_ue(&br);
    if (stype > XRING_HEVC_SLICE_I) return -6;
    out->slice_type = (uint8_t)stype;

    /* Snapshot RBSP bitpos right after slice_type (HevcDecodeSliceHeader @ 0xbdefc) */
    skip_start_bit = br.bitpos;

    if (pps->output_flag_present) {
        out->pic_output_flag = (uint8_t)xring_hevc_br_u1(&br);
    }
    if (sps->separate_colour_plane_flag) {
        xring_hevc_br_skip(&br, 2u);
    }

    if (!out->is_idr) {
        uint32_t st_rps_sps_flag;
        out->slice_poc_lsb = (uint16_t)xring_hevc_br_u(&br, sps->log2_max_poc_lsb);
        st_rps_sps_flag = xring_hevc_br_u1(&br);
        if (!st_rps_sps_flag) {
            if (xring_hevc_parse_st_rps(&br, sps->st_rps, sps->num_st_rps,
                                        sps->num_st_rps, &out->active_st_rps) != 0) {
                return -7;
            }
        } else {
            uint32_t rps_idx = 0u;
            if (sps->num_st_rps > 1u) {
                rps_idx = xring_hevc_br_u(&br, xring_hevc_ceil_log2(sps->num_st_rps));
            }
            if (rps_idx >= sps->num_st_rps) return -8;
            xring_hevc_memcpy(&out->active_st_rps, &sps->st_rps[rps_idx], sizeof(out->active_st_rps));
        }

        if (sps->long_term_ref_pics_present) {
            uint32_t n_lt_sps = 0u;
            uint32_t n_lt_pics, n_tot, i;
            if (sps->num_lt_ref_pics_sps > 0u) {
                n_lt_sps = xring_hevc_br_ue(&br);
            }
            n_lt_pics = xring_hevc_br_ue(&br);
            n_tot = n_lt_sps + n_lt_pics;
            if (n_tot > XRING_HEVC_MAX_REFS) return -9;
            out->num_lt_sps = (uint8_t)n_lt_sps;
            out->num_lt_total = (uint8_t)n_tot;
            for (i = 0u; i < n_tot; ++i) {
                if (i < n_lt_sps) {
                    uint32_t idx = (sps->num_lt_ref_pics_sps > 1u)
                                       ? xring_hevc_br_u(&br, xring_hevc_ceil_log2(sps->num_lt_ref_pics_sps))
                                       : 0u;
                    if (idx >= sps->num_lt_ref_pics_sps) return -10;
                    out->lt_poc_lsb[i] = (int32_t)sps->lt_ref_pic_poc_lsb_sps[idx];
                    out->lt_used[i]    = sps->used_by_curr_pic_lt_sps[idx];
                } else {
                    out->lt_poc_lsb[i] = (int32_t)xring_hevc_br_u(&br, sps->log2_max_poc_lsb);
                    out->lt_used[i]    = (uint8_t)xring_hevc_br_u1(&br);
                }
                out->lt_delta_msb_present[i] = (uint8_t)xring_hevc_br_u1(&br);
                if (out->lt_delta_msb_present[i]) {
                    out->lt_delta_msb_cycle[i] = xring_hevc_br_ue(&br);
                }
            }
        }
    }

    if (br.overrun) return -11;
    out->hw_skip_bits = (uint16_t)(br.bitpos - skip_start_bit);
    return 0;
}

/* ============================================================================
 * 6. 16-Slot HEVC DPB, POC Calculation & RefPicList0/1 Builder
 * ============================================================================ */

struct XringHevcDpbEntry {
    bool    in_use;
    bool    is_long_term;
    uint8_t pool_idx;
    int32_t poc;
};

struct XringHevcDpb {
    struct XringHevcDpbEntry slots[XRING_HEVC_MAX_REFS];
    uint32_t pool_count;
    int32_t  prev_tid0_poc_msb;
    int32_t  prev_tid0_poc_lsb;
    bool     has_prev_tid0;
    /* Per-picture active reference state built before VC9000D kick */
    uint8_t  ref_count;          /* Total surviving DPB slots (StCurr+LtCurr+StFoll+LtFoll) */
    uint8_t  num_poc_total_curr; /* Active refs only (StCurrBefore+StCurrAfter+LtCurr -> swreg[4][4:0]) */
    uint8_t  ref_pool_idx[XRING_HEVC_MAX_REFS];
    int8_t   ref_poc_diff[XRING_HEVC_MAX_REFS];
    uint32_t ref_lterm_mask;
    uint8_t  ref_pic_list0[XRING_HEVC_MAX_REFS];
    uint8_t  ref_pic_list1[XRING_HEVC_MAX_REFS];
};

static inline void xring_hevc_dpb_reset(struct XringHevcDpb *dpb, uint32_t pool_count)
{
    if (!dpb) return;
    xring_hevc_memzero(dpb, sizeof(*dpb));
    dpb->pool_count = (pool_count <= XRING_HEVC_MAX_DPB_POOL) ? pool_count : XRING_HEVC_MAX_DPB_POOL;
}

static inline int32_t xring_hevc_compute_poc(struct XringHevcDpb *dpb,
                                             const struct XringHevcSps *sps,
                                             const struct XringHevcSliceHeader *sh)
{
    int32_t max_lsb, poc_lsb, poc_msb;
    if (!dpb || !sps || !sh) return 0;
    if (sh->is_idr) {
        dpb->prev_tid0_poc_msb = 0;
        dpb->prev_tid0_poc_lsb = 0;
        dpb->has_prev_tid0 = true;
        return 0;
    }
    max_lsb = 1 << sps->log2_max_poc_lsb;
    poc_lsb = (int32_t)sh->slice_poc_lsb;
    if (!dpb->has_prev_tid0 ||
        (sh->nal_unit_type >= 16u && sh->nal_unit_type <= 18u)) {
        /* First picture or BLA (16..18): NoRaslOutputFlag == 1 -> poc_msb = 0 */
        poc_msb = 0;
    } else if ((poc_lsb < dpb->prev_tid0_poc_lsb) &&
               ((dpb->prev_tid0_poc_lsb - poc_lsb) >= (max_lsb / 2))) {
        poc_msb = dpb->prev_tid0_poc_msb + max_lsb;
    } else if ((poc_lsb > dpb->prev_tid0_poc_lsb) &&
               ((poc_lsb - dpb->prev_tid0_poc_lsb) > (max_lsb / 2))) {
        poc_msb = dpb->prev_tid0_poc_msb - max_lsb;
    } else {
        poc_msb = dpb->prev_tid0_poc_msb;
    }
    if (sh->nuh_temporal_id_plus1 == 1u &&
        sh->nal_unit_type != XRING_HEVC_NAL_RADL_N &&
        sh->nal_unit_type != 7u /* RADL_R */ &&
        sh->nal_unit_type != XRING_HEVC_NAL_RASL_N &&
        sh->nal_unit_type != 9u /* RASL_R */ &&
        sh->nal_unit_type != XRING_HEVC_NAL_TRAIL_N &&
        sh->nal_unit_type != XRING_HEVC_NAL_TSA_N &&
        sh->nal_unit_type != XRING_HEVC_NAL_STSA_N) {
        dpb->prev_tid0_poc_msb = poc_msb;
        dpb->prev_tid0_poc_lsb = poc_lsb;
        dpb->has_prev_tid0 = true;
    }
    return poc_msb + poc_lsb;
}

static inline int xring_hevc_dpb_find_poc(const struct XringHevcDpb *dpb, int32_t target_poc)
{
    uint32_t i;
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        if (dpb->slots[i].in_use && dpb->slots[i].poc == target_poc) {
            return (int)i;
        }
    }
    return -1;
}

/* Prepare active RPS, evict unreferenced slots, compute swreg[14..19]/[38]/[46..49] */
static inline void xring_hevc_dpb_prepare_refs(struct XringHevcDpb *dpb,
                                               const struct XringHevcSps *sps,
                                               const struct XringHevcSliceHeader *sh,
                                               int32_t cur_poc)
{
    uint8_t keep[XRING_HEVC_MAX_REFS];
    uint8_t st_curr_bef[XRING_HEVC_MAX_REFS];
    uint8_t st_curr_aft[XRING_HEVC_MAX_REFS];
    uint8_t lt_curr[XRING_HEVC_MAX_REFS];
    uint32_t n_bef = 0u, n_aft = 0u, n_lt = 0u;
    uint32_t i, k;
    int32_t max_lsb = 1 << sps->log2_max_poc_lsb;
    int32_t prev_msb_cycle = 0;

    xring_hevc_memzero(keep, sizeof(keep));
    dpb->ref_count = 0u;
    dpb->num_poc_total_curr = 0u;
    dpb->ref_lterm_mask = 0u;
    xring_hevc_memzero(dpb->ref_pool_idx, sizeof(dpb->ref_pool_idx));
    xring_hevc_memzero(dpb->ref_poc_diff, sizeof(dpb->ref_poc_diff));
    xring_hevc_memzero(dpb->ref_pic_list0, sizeof(dpb->ref_pic_list0));
    xring_hevc_memzero(dpb->ref_pic_list1, sizeof(dpb->ref_pic_list1));

    if (sh->is_idr || (sh->nal_unit_type >= 16u && sh->nal_unit_type <= 18u)) {
        for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
            dpb->slots[i].in_use = false;
        }
        return;
    }

    /* Short-term S0 (before) */
    for (i = 0u; i < sh->active_st_rps.num_neg_pics; ++i) {
        int32_t rp = cur_poc + sh->active_st_rps.delta_poc_s0[i];
        int idx = xring_hevc_dpb_find_poc(dpb, rp);
        if (idx >= 0) {
            keep[idx] = 1u;
            dpb->slots[idx].is_long_term = false;
            if (sh->active_st_rps.used_s0[i] && n_bef < XRING_HEVC_MAX_REFS) {
                st_curr_bef[n_bef++] = (uint8_t)idx;
            }
        }
    }
    /* Short-term S1 (after) */
    for (i = 0u; i < sh->active_st_rps.num_pos_pics; ++i) {
        int32_t rp = cur_poc + sh->active_st_rps.delta_poc_s1[i];
        int idx = xring_hevc_dpb_find_poc(dpb, rp);
        if (idx >= 0) {
            keep[idx] = 1u;
            dpb->slots[idx].is_long_term = false;
            if (sh->active_st_rps.used_s1[i] && n_aft < XRING_HEVC_MAX_REFS) {
                st_curr_aft[n_aft++] = (uint8_t)idx;
            }
        }
    }
    /* Long-term refs (reset prev_msb_cycle at i == 0 and i == num_lt_sps per H.265 7.4.7.1) */
    for (i = 0u; i < sh->num_lt_total; ++i) {
        int idx = -1;
        if (i == 0u || i == (uint32_t)sh->num_lt_sps) {
            prev_msb_cycle = 0;
        }
        if (sh->lt_delta_msb_present[i]) {
            int32_t cycle = prev_msb_cycle + (int32_t)sh->lt_delta_msb_cycle[i];
            int32_t lt_poc = (cur_poc - cycle * max_lsb) - (cur_poc & (max_lsb - 1)) + sh->lt_poc_lsb[i];
            prev_msb_cycle = cycle;
            idx = xring_hevc_dpb_find_poc(dpb, lt_poc);
        } else {
            for (k = 0u; k < XRING_HEVC_MAX_REFS; ++k) {
                if (dpb->slots[k].in_use && (dpb->slots[k].poc & (max_lsb - 1)) == sh->lt_poc_lsb[i]) {
                    idx = (int)k;
                    break;
                }
            }
        }
        if (idx >= 0) {
            keep[idx] = 1u;
            dpb->slots[idx].is_long_term = true;
            if (sh->lt_used[i] && n_lt < XRING_HEVC_MAX_REFS) {
                lt_curr[n_lt++] = (uint8_t)idx;
            }
        }
    }

    /* Record NumPocTotalCurr = StCurrBefore + StCurrAfter + LtCurr (excludes StFoll/LtFoll;
     * HevcSetRegs@0xa8bfc..0xa8c24 writes max(NumPocTotalCurr, 1) to swreg[4][4:0] fid=69!) */
    dpb->num_poc_total_curr = (uint8_t)(n_bef + n_aft + n_lt);

    /* Evict unreferenced slots from DPB */
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        if (dpb->slots[i].in_use && !keep[i]) {
            dpb->slots[i].in_use = false;
        }
    }

    /* Pack compact hardware reference array [0..ref_count-1] & map dpb slot -> hw ref index */
    {
        uint8_t slot_to_hw[XRING_HEVC_MAX_REFS];
        for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) slot_to_hw[i] = 0u;
        for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
            if (dpb->slots[i].in_use && dpb->ref_count < XRING_HEVC_MAX_REFS) {
                uint8_t r = dpb->ref_count++;
                int32_t diff = cur_poc - dpb->slots[i].poc;
                if (diff > 127) diff = 127;
                if (diff < -128) diff = -128;
                slot_to_hw[i] = r;
                dpb->ref_pool_idx[r] = dpb->slots[i].pool_idx;
                dpb->ref_poc_diff[r] = (int8_t)diff;
                if (dpb->slots[i].is_long_term) {
                    /* HevcRunAsic @ 0xa75e8: eor w8, w24, #0xf -> bit (15 - r) */
                    dpb->ref_lterm_mask |= (1u << (15u - r));
                }
            }
        }

        /* Build RefPicList0 = [StCurrBefore, StCurrAfter, LtCurr] repeated to 16 entries */
        {
            uint8_t tmp0[XRING_HEVC_MAX_REFS];
            uint32_t n0 = 0u;
            for (i = 0u; i < n_bef && n0 < XRING_HEVC_MAX_REFS; ++i) tmp0[n0++] = slot_to_hw[st_curr_bef[i]];
            for (i = 0u; i < n_aft && n0 < XRING_HEVC_MAX_REFS; ++i) tmp0[n0++] = slot_to_hw[st_curr_aft[i]];
            for (i = 0u; i < n_lt  && n0 < XRING_HEVC_MAX_REFS; ++i) tmp0[n0++] = slot_to_hw[lt_curr[i]];
            if (n0 > 0u) {
                for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
                    dpb->ref_pic_list0[i] = tmp0[i % n0];
                }
            }
        }
        /* Build RefPicList1 = [StCurrAfter, StCurrBefore, LtCurr] repeated to 16 entries */
        {
            uint8_t tmp1[XRING_HEVC_MAX_REFS];
            uint32_t n1 = 0u;
            for (i = 0u; i < n_aft && n1 < XRING_HEVC_MAX_REFS; ++i) tmp1[n1++] = slot_to_hw[st_curr_aft[i]];
            for (i = 0u; i < n_bef && n1 < XRING_HEVC_MAX_REFS; ++i) tmp1[n1++] = slot_to_hw[st_curr_bef[i]];
            for (i = 0u; i < n_lt  && n1 < XRING_HEVC_MAX_REFS; ++i) tmp1[n1++] = slot_to_hw[lt_curr[i]];
            if (n1 > 0u) {
                for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
                    dpb->ref_pic_list1[i] = tmp1[i % n1];
                }
            }
        }
    }
}

static inline uint8_t xring_hevc_dpb_pick_free_pool_idx(const struct XringHevcDpb *dpb)
{
    uint32_t p, i;
    if (!dpb || dpb->pool_count == 0u) return 0u;
    for (p = 0u; p < dpb->pool_count; ++p) {
        bool used = false;
        for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
            if (dpb->slots[i].in_use && dpb->slots[i].pool_idx == p) {
                used = true;
                break;
            }
        }
        if (!used) return (uint8_t)p;
    }
    return 0u;
}

static inline void xring_hevc_dpb_insert_current(struct XringHevcDpb *dpb,
                                                 uint8_t pool_idx,
                                                 int32_t cur_poc)
{
    uint32_t i;
    if (!dpb) return;
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        if (!dpb->slots[i].in_use) {
            dpb->slots[i].in_use = true;
            dpb->slots[i].is_long_term = false;
            dpb->slots[i].pool_idx = pool_idx;
            dpb->slots[i].poc = cur_poc;
            return;
        }
    }
    /* Fallback: overwrite slot 0 */
    dpb->slots[0].in_use = true;
    dpb->slots[0].is_long_term = false;
    dpb->slots[0].pool_idx = pool_idx;
    dpb->slots[0].poc = cur_poc;
}

/* ============================================================================
 * 7. VC9000D HEVC Stride, Tile-Info Builder, 768-SWREG Builder & VCMD v1.5.0
 * ============================================================================ */

static inline uint32_t xring_vdec_hevc_dec_stride(uint16_t coded_w, uint8_t bit_depth)
{
    /* HevcSetRegs @ 0xa8f64..0xa8fb8: 4-row tile strip aligned to 16 B */
    uint32_t bits = (uint32_t)coded_w * 4u * (uint32_t)bit_depth;
    uint32_t bytes = (bits + 7u) / 8u;
    return (bytes + 15u) & ~15u;
}

/* Build tile_info DMA table (HevcRunAsic @ 0xa7168..0xa720c & 0xa7b48..0xa7be8):
 * EVEN when tiles_enabled==0, VC9000D reads uint16_t[2] = { pic_w_ctbs, pic_h_ctbs }! */
static inline int xring_vdec_hevc_build_tile_info(const struct XringHevcSps *sps,
                                                  const struct XringHevcPps *pps,
                                                  uint16_t *tile_buf,
                                                  size_t tile_cap_bytes)
{
    uint32_t ctb_sz, pic_w_ctbs, pic_h_ctbs;
    uint32_t ncols, nrows, r, c;
    uint16_t col_w[XRING_HEVC_MAX_TILE_COLS];
    uint16_t row_h[XRING_HEVC_MAX_TILE_ROWS];
    size_t pos = 0u;

    if (!sps || !pps || !tile_buf || tile_cap_bytes < 16u) return -1;
    ctb_sz = 1u << sps->log2_max_cb_size;
    pic_w_ctbs = ((uint32_t)sps->pic_width + ctb_sz - 1u) / ctb_sz;
    pic_h_ctbs = ((uint32_t)sps->pic_height + ctb_sz - 1u) / ctb_sz;
    if (pic_w_ctbs == 0u || pic_h_ctbs == 0u) return -2;

    if (!pps->tiles_enabled) {
        tile_buf[0] = (uint16_t)pic_w_ctbs;
        tile_buf[1] = (uint16_t)pic_h_ctbs;
        return 0;
    }

    ncols = pps->num_tile_columns;
    nrows = pps->num_tile_rows;
    if (ncols == 0u || nrows == 0u || (size_t)(ncols * nrows) * 4u > tile_cap_bytes) return -3;

    if (pps->uniform_spacing_flag) {
        uint32_t prev = 0u;
        for (c = 0u; c < ncols; ++c) {
            uint32_t cur = ((c + 1u) * pic_w_ctbs) / ncols;
            col_w[c] = (uint16_t)(cur - prev);
            prev = cur;
        }
        prev = 0u;
        for (r = 0u; r < nrows; ++r) {
            uint32_t cur = ((r + 1u) * pic_h_ctbs) / nrows;
            row_h[r] = (uint16_t)(cur - prev);
            prev = cur;
        }
    } else {
        uint32_t sum = 0u;
        for (c = 0u; c + 1u < ncols; ++c) {
            col_w[c] = pps->col_width[c];
            sum += col_w[c];
        }
        if (sum >= pic_w_ctbs) return -4;
        col_w[ncols - 1u] = (uint16_t)(pic_w_ctbs - sum);
        sum = 0u;
        for (r = 0u; r + 1u < nrows; ++r) {
            row_h[r] = pps->row_height[r];
            sum += row_h[r];
        }
        if (sum >= pic_h_ctbs) return -5;
        row_h[nrows - 1u] = (uint16_t)(pic_h_ctbs - sum);
    }

    for (r = 0u; r < nrows; ++r) {
        for (c = 0u; c < ncols; ++c) {
            tile_buf[pos++] = col_w[c];
            tile_buf[pos++] = row_h[r];
        }
    }
    return 0;
}

struct XringVdecHevcFrameBuffers {
    uint64_t stream_pa;
    uint32_t stream_len;
    uint32_t stream_buf_len;
    uint64_t tile_info_pa;   /* swreg[166..167] */
    uint64_t scale_list_pa;  /* swreg[170..171] */
    uint64_t vert_filt_pa;   /* swreg[178..179] */
    uint64_t sao_filt_pa;    /* swreg[180..181] */
    uint64_t bsd_ctrl_pa;    /* swreg[182..183] */
    uint64_t vert_mv_pa;     /* swreg[271..272] */
    uint64_t aux_edge_pa;    /* swreg[273..274] (+ safe scratch for 176..177 & 268..269) */
    uint64_t pool_y_pa[XRING_HEVC_MAX_DPB_POOL];
    uint64_t pool_uv_pa[XRING_HEVC_MAX_DPB_POOL];
    uint64_t pool_dmv_pa[XRING_HEVC_MAX_DPB_POOL];
    uint64_t cur_dpb_y_pa;
    uint64_t cur_dpb_uv_pa;
    uint64_t cur_dpb_dmv_pa;
    uint64_t ppu_y_pa;
    uint64_t ppu_uv_pa;
    uint8_t  ppu_out_mode;   /* XRING_HEVC_PPU0_OUT_NV12_8BIT or P010_10BIT */
    uint64_t status_pa;
};

static inline int xring_vdec_hevc_build_regs(const struct XringHevcSps *sps,
                                             const struct XringHevcPps *pps,
                                             const struct XringHevcSliceHeader *sh,
                                             const struct XringHevcDpb *dpb,
                                             const struct XringVdecHevcFrameBuffers *fb,
                                             uint8_t crop_step_rshift,
                                             uint32_t regs[XRING_VC9000D_SWREG_COUNT])
{
    uint32_t i;
    uint32_t pic_w_cbs, pic_h_cbs, pic_w_4x4, pic_h_4x4;
    uint32_t ctb_mask, partial_x, partial_y;
    uint32_t bd_y_m8, bd_c_m8;
    uint32_t ref_frames, dec_stride, ppu_stride;
    uint32_t tile_cols, tile_rows;
    uint64_t aligned_strm_pa;
    uint32_t strm_start_bit, adj_strm_len;

    if (!sps || !pps || !sh || !dpb || !fb || !regs) return -1;
    if (!sps->valid || !pps->valid || crop_step_rshift > 1u) return -2;
    if (fb->stream_len == 0u || fb->stream_buf_len < fb->stream_len) return -3;
    if (fb->ppu_out_mode > XRING_HEVC_PPU0_OUT_P010_10BIT) return -4;

    aligned_strm_pa = fb->stream_pa & ~0xFULL;
    strm_start_bit = (uint32_t)(fb->stream_pa & 0xFULL) * 8u;
    adj_strm_len = fb->stream_len + (uint32_t)(fb->stream_pa & 0xFULL);

    if (!xring_vdec_pa_valid_40b(aligned_strm_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->tile_info_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->scale_list_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->vert_filt_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->sao_filt_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->bsd_ctrl_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->vert_mv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->aux_edge_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->cur_dpb_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->cur_dpb_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->cur_dpb_dmv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->ppu_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->ppu_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(fb->status_pa, 0xFULL)) {
        return -5;
    }

    xring_hevc_memzero(regs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);

    bd_y_m8 = (uint32_t)(sps->bit_depth_luma - 8u);
    bd_c_m8 = (uint32_t)(sps->bit_depth_chroma - 8u);
    pic_w_cbs = (uint32_t)sps->pic_width >> sps->log2_min_cb_size;
    pic_h_cbs = (uint32_t)sps->pic_height >> sps->log2_min_cb_size;
    pic_w_4x4 = (uint32_t)sps->pic_width >> 2;
    pic_h_4x4 = (uint32_t)sps->pic_height >> 2;
    ctb_mask  = (1u << sps->log2_max_cb_size) - 1u;
    partial_x = (((uint32_t)sps->pic_width  & ctb_mask) != 0u) ? 1u : 0u;
    partial_y = (((uint32_t)sps->pic_height & ctb_mask) != 0u) ? 1u : 0u;

    /* swreg[1]: DEC_E=1 (written LAST by VCMD) */
    regs[1] = XRING_VC9000D_SW1_DEC_E;

    /* swreg[2]: DEC_TAB_SWAP=0, DEC_CLK_GATE_E=1 (SetCommonConfigRegs @ 0x5aa88) */
    regs[2] = XRING_VC9000D_SW2_HEVC_SWAP;

    /* swreg[3]: DEC_MODE=0x0C (HEVC), DEC_OUT_DIS=0 (@15), FILTERING_DIS (@14),
     * WRITE_MVS_E=1 (@12), DEC_OUT_EC_BYPASS=1 (@8, RFC off @ HevcSetRegs 0xa8d24),
     * fid=57=0 (@7, normal non-low-latency), fid=59=0 (@5, non-skip DPB write),
     * CHROMA_422 (@4), fid=61=1 (@3, SetCommonConfigRegs 0x5acac),
     * fid=62=1 (@2, HevcDecInit 0xa9b7c), fid=63=0 (@1, ext stream status off),
     * fid=64=0 (@0). */
    regs[3] = ((uint32_t)XRING_VC9000D_DEC_MODE_HEVC << 27) |
              (((uint32_t)pps->pps_deblocking_filter_disabled & 1u) << 14) |
              (1u << 12) | (1u << 8) |
              (((sps->chroma_format_idc == 2u) ? 1u : 0u) << 4) |
              (1u << 3) | (1u << 2);

    /* swreg[4]: PIC_WIDTH_IN_CBS (@19), PIC_HEIGHT_IN_CBS (@6),
     * REF_FRAMES=max(NumPocTotalCurr,1) (@0, fid=69, HevcSetRegs@0xa8bfc..0xa8c24;
     * MUST exclude StFoll/LtFoll so hardware ref_pic_lists_modification bit-width matches!) */
    ref_frames = (dpb->num_poc_total_curr > 1u) ? (uint32_t)dpb->num_poc_total_curr : 1u;
    regs[4] = ((pic_w_cbs & 0x1FFFu) << 19) |
              ((pic_h_cbs & 0x1FFFu) << 6) |
              (ref_frames & 0x1Fu);

    /* swreg[5]: STRM_START_BIT (@25), SCALING_LIST_E (@24), CB_QP_OFF (@19), CR_QP_OFF (@14),
     * SIGN_DATA_HIDING_E (@12), TEMPO_MVP_E (@11, HevcSetRegs 0xa886c),
     * DIFF_CU_QP_DELTA_DEPTH (@5), CU_QP_DELTA_E (@4) */
    regs[5] = ((strm_start_bit & 0x7Fu) << 25) |
              (((uint32_t)sps->scaling_list_enabled & 1u) << 24) |
              (((uint32_t)(int32_t)pps->cb_qp_offset & 0x1Fu) << 19) |
              (((uint32_t)(int32_t)pps->cr_qp_offset & 0x1Fu) << 14) |
              (((uint32_t)pps->sign_data_hiding_enabled & 1u) << 12) |
              (((sps->temporal_mvp_enabled && !sh->is_idr) ? 1u : 0u) << 11) |
              (((uint32_t)pps->diff_cu_qp_delta_depth & 0x3Fu) << 5) |
              (((uint32_t)pps->cu_qp_delta_enabled & 1u) << 4);

    /* swreg[6]: STREAM_LEN */
    regs[6] = adj_strm_len;

    /* swreg[7]: 100%-verified HevcSetRegs bit layout (libvpudec.so @ 0xa8730..0xa8d34) */
    regs[7] = (((uint32_t)pps->cabac_init_present & 1u) << 31) |
              (((sps->chroma_format_idc == 0u) ? 1u : 0u) << 30) |
              (((uint32_t)pps->weighted_pred & 1u) << 28) |
              (((uint32_t)pps->weighted_bipred & 0x3u) << 26) |
              (((uint32_t)pps->loop_filter_across_slices_enabled & 1u) << 25) |
              (((uint32_t)pps->loop_filter_across_tiles_enabled & 1u) << 24) |
              (((uint32_t)sps->amp_enabled & 1u) << 23) |
              (((uint32_t)sps->sao_enabled & 1u) << 22) |
              (((uint32_t)sps->pcm_loop_filter_disabled & 1u) << 21) |
              (((uint32_t)pps->slice_chroma_qp_offsets_present & 1u) << 20) |
              (((uint32_t)pps->dependent_slice_segments_enabled & 1u) << 19) |
              (((uint32_t)pps->deblocking_filter_override_enabled & 1u) << 18) |
              (((uint32_t)sps->strong_intra_smoothing & 1u) << 17) |
              (((uint32_t)(int32_t)pps->beta_offset_div2 & 0x1Fu) << 12) |
              (((uint32_t)(int32_t)pps->tc_offset_div2 & 0x1Fu) << 7) |
              (((uint32_t)pps->slice_segment_header_extension_present & 1u) << 6) |
              (((uint32_t)pps->num_extra_slice_header_bits & 0x7u) << 3);

    /* swreg[8]: CONSTRAINED_INTRA (@31), DEBLOCK_CTRL_PRES (@30), IDR_PIC_E (@16),
     * PCM_BITDEPTH_Y (@15:12), PCM_BITDEPTH_C (@11:8), BIT_DEPTH_Y_M8 (@7:6), BIT_DEPTH_C_M8 (@5:4) */
    regs[8] = (((uint32_t)pps->constrained_intra_pred & 1u) << 31) |
              (((uint32_t)pps->deblocking_filter_control_present & 1u) << 30) |
              ((sh->is_irap ? 1u : 0u) << 16) |
              ((sps->pcm_enabled ? ((uint32_t)sps->pcm_sample_bit_depth_luma & 0xFu) : 0u) << 12) |
              ((sps->pcm_enabled ? ((uint32_t)sps->pcm_sample_bit_depth_chroma & 0xFu) : 0u) << 8) |
              ((bd_y_m8 & 3u) << 6) |
              ((bd_c_m8 & 3u) << 4);

    /* swreg[9]: PPS_ID (@24), REFIDX1_ACTIVE (@19), REFIDX0_ACTIVE (@14), HW_SKIP_BITS (@13:0) */
    regs[9] = (((uint32_t)pps->pps_id & 0xFFu) << 24) |
              (((uint32_t)pps->num_ref_idx_l1_default_active & 0x1Fu) << 19) |
              (((uint32_t)pps->num_ref_idx_l0_default_active & 0x1Fu) << 14) |
              ((uint32_t)sh->hw_skip_bits & 0x3FFFu);

    /* swreg[10]: TILE_COLS (@23:17), TILE_ROWS (@16:12), TILE_ENABLE (@1), WPP_ENABLE (@0) */
    tile_cols = pps->tiles_enabled ? (uint32_t)pps->num_tile_columns : 1u;
    tile_rows = pps->tiles_enabled ? (uint32_t)pps->num_tile_rows : 1u;
    regs[10] = ((tile_cols & 0x7Fu) << 17) |
               ((tile_rows & 0x1Fu) << 12) |
               (((uint32_t)pps->tiles_enabled & 1u) << 1) |
               ((uint32_t)pps->entropy_coding_sync_enabled & 1u);

    /* swreg[12]: MIN_CB_SIZE (@15:13), MAX_CB_SIZE (@12:10), MIN_PCM_SIZE (@9:7), MAX_PCM_SIZE (@6:4),
     * PCM_E (@3), TRANSFORM_SKIP_E (@2), TRANSQUANT_BYPASS_E (@1), LISTS_MOD_PRES (@0) */
    regs[12] = (((uint32_t)sps->log2_min_cb_size & 7u) << 13) |
               (((uint32_t)sps->log2_max_cb_size & 7u) << 10) |
               ((sps->pcm_enabled ? ((uint32_t)sps->log2_min_pcm_cb_size & 7u) : 0u) << 7) |
               ((sps->pcm_enabled ? ((uint32_t)sps->log2_max_pcm_cb_size & 7u) : 0u) << 4) |
               (((uint32_t)sps->pcm_enabled & 1u) << 3) |
               (((uint32_t)pps->transform_skip_enabled & 1u) << 2) |
               (((uint32_t)pps->transquant_bypass_enabled & 1u) << 1) |
               ((uint32_t)pps->lists_modification_present & 1u);

    /* swreg[13]: START_CODE_E=1 (@31), INIT_QP (@30:24), MIN_TRB_SIZE (@15:13),
     * MAX_TRB_SIZE (@12:10), MAX_TRB_DEPTH_INTRA (@9:7), MAX_TRB_DEPTH_INTER (@6:4),
     * LOG2_PARALLEL_MERGE_LEVEL (@3:0) */
    regs[13] = (1u << 31) |
               (((uint32_t)pps->init_qp & 0x7Fu) << 24) |
               (((uint32_t)sps->log2_min_tb_size & 7u) << 13) |
               (((uint32_t)sps->log2_max_tb_size & 7u) << 10) |
               (((uint32_t)sps->max_tb_depth_intra & 7u) << 7) |
               (((uint32_t)sps->max_tb_depth_inter & 7u) << 4) |
               ((uint32_t)pps->log2_parallel_merge_level & 0xFu);

    /* swreg[14..19]: ref_pic_list0[0..15] & ref_pic_list1[0..15] (HevcInitRefPicList @ 0xa941c) */
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        uint32_t reg_idx = 14u + (i / 3u);
        uint32_t shift = (i % 3u) * 10u;
        regs[reg_idx] |= (((uint32_t)dpb->ref_pic_list0[i] & 0x1Fu) << shift) |
                         (((uint32_t)dpb->ref_pic_list1[i] & 0x1Fu) << (shift + 5u));
    }

    /* swreg[20]: PARTIAL_CTB_X (@31), PARTIAL_CTB_Y (@30), PIC_WIDTH_4X4 (@27:16), PIC_HEIGHT_4X4 (@11:0) */
    regs[20] = (partial_x << 31) | (partial_y << 30) |
               ((pic_w_4x4 & 0xFFFu) << 16) | (pic_h_4x4 & 0xFFFu);

    /* swreg[38]: REFER_LTERM_E bitmask (HevcRunAsic @ 0xa75e8) */
    regs[38] = dpb->ref_lterm_mask;

    /* swreg[46..49]: ref_poc_diff[0..15] (4 signed bytes/reg, MSB-first, HevcSetRegs @ 0xa8fcc) */
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        uint32_t reg_idx = 46u + (i >> 2);
        uint32_t shift = (3u - (i & 3u)) * 8u;
        regs[reg_idx] |= ((uint32_t)(uint8_t)dpb->ref_poc_diff[i]) << shift;
    }

    regs[55] = 1u;
    regs[58] = XRING_VC9000D_SW58_HEVC;
    regs[60] = 0u;

    /* Current DPB output Y/UV/DMV bases */
    regs[64]  = (uint32_t)(fb->cur_dpb_y_pa >> 32);
    regs[65]  = (uint32_t)(fb->cur_dpb_y_pa & 0xFFFFFFFFULL);
    regs[98]  = (uint32_t)(fb->cur_dpb_uv_pa >> 32);
    regs[99]  = (uint32_t)(fb->cur_dpb_uv_pa & 0xFFFFFFFFULL);
    regs[132] = (uint32_t)(fb->cur_dpb_dmv_pa >> 32);
    regs[133] = (uint32_t)(fb->cur_dpb_dmv_pa & 0xFFFFFFFFULL);

    /* Reference picture slots 0..15 (unused slots point at current DPB PA -> never PA=0) */
    for (i = 0u; i < XRING_HEVC_MAX_REFS; ++i) {
        uint64_t ry = fb->cur_dpb_y_pa;
        uint64_t rc = fb->cur_dpb_uv_pa;
        uint64_t rd = fb->cur_dpb_dmv_pa;
        if (i < dpb->ref_count) {
            uint8_t pidx = dpb->ref_pool_idx[i];
            if (pidx < XRING_HEVC_MAX_DPB_POOL &&
                fb->pool_y_pa[pidx] != 0ULL &&
                fb->pool_uv_pa[pidx] != 0ULL &&
                fb->pool_dmv_pa[pidx] != 0ULL) {
                ry = fb->pool_y_pa[pidx];
                rc = fb->pool_uv_pa[pidx];
                rd = fb->pool_dmv_pa[pidx];
            }
        }
        regs[66u + i * 2u]  = (uint32_t)(ry >> 32);
        regs[67u + i * 2u]  = (uint32_t)(ry & 0xFFFFFFFFULL);
        regs[100u + i * 2u] = (uint32_t)(rc >> 32);
        regs[101u + i * 2u] = (uint32_t)(rc & 0xFFFFFFFFULL);
        regs[134u + i * 2u] = (uint32_t)(rd >> 32);
        regs[135u + i * 2u] = (uint32_t)(rd & 0xFFFFFFFFULL);
    }

    /* HEVC Auxiliary DMA bases (HevcRunAsic @ 0xa6df4..0xa7c44) */
    regs[166] = (uint32_t)(fb->tile_info_pa >> 32);
    regs[167] = (uint32_t)(fb->tile_info_pa & 0xFFFFFFFFULL);
    regs[168] = (uint32_t)(aligned_strm_pa >> 32);
    regs[169] = (uint32_t)(aligned_strm_pa & 0xFFFFFFFFULL);
    regs[170] = (uint32_t)(fb->scale_list_pa >> 32);
    regs[171] = (uint32_t)(fb->scale_list_pa & 0xFFFFFFFFULL);
    /* swreg[176..177] = HWIF_LG_STREAM_STATUS_BASE: MUST be 0 when low_latency==0 (HevcRunAsic 0xa6de8) */
    regs[176] = 0u;
    regs[177] = 0u;
    regs[178] = (uint32_t)(fb->vert_filt_pa >> 32);
    regs[179] = (uint32_t)(fb->vert_filt_pa & 0xFFFFFFFFULL);
    regs[180] = (uint32_t)(fb->sao_filt_pa >> 32);
    regs[181] = (uint32_t)(fb->sao_filt_pa & 0xFFFFFFFFULL);
    regs[182] = (uint32_t)(fb->bsd_ctrl_pa >> 32);
    regs[183] = (uint32_t)(fb->bsd_ctrl_pa & 0xFFFFFFFFULL);

    regs[258] = fb->stream_buf_len;
    regs[259] = 0u;
    regs[265] = XRING_VC9000D_SW265_HEVC_OSTD;
    /* swreg[268..269] unused when swreg[267][31]==0 (HevcRunAsic 0xa7228) */
    regs[268] = 0u;
    regs[269] = 0u;
    regs[271] = (uint32_t)(fb->vert_mv_pa >> 32);
    regs[272] = (uint32_t)(fb->vert_mv_pa & 0xFFFFFFFFULL);
    regs[273] = (uint32_t)(fb->aux_edge_pa >> 32);
    regs[274] = (uint32_t)(fb->aux_edge_pa & 0xFFFFFFFFULL);
    regs[275] = XRING_VC9000D_SW275_HEVC_TIMEOUT;
    regs[297] = XRING_VC9000D_SW297_HEVC;

    dec_stride = xring_vdec_hevc_dec_stride(sps->pic_width, sps->bit_depth_luma);
    regs[314] = ((dec_stride & 0xFFFFu) << 16) | (dec_stride & 0xFFFFu);
    regs[317] = XRING_VC9000D_SW317_HEVC;
    regs[318] = XRING_VC9000D_SW318_HEVC_TIMEOUT;
    regs[319] = XRING_VC9000D_SW319_HEVC_TIMEOUT;

    /* PPU0 (Channel 0) Raster-Scan 8-bit NV12 or 10-bit P010LE Configuration */
    ppu_stride = (fb->ppu_out_mode == XRING_HEVC_PPU0_OUT_P010_10BIT)
                     ? ((uint32_t)sps->pic_width * 2u)
                     : (uint32_t)sps->pic_width;
    regs[353] = (1u << 27) | 0x01u;
    regs[384] = (fb->ppu_out_mode == XRING_HEVC_PPU0_OUT_P010_10BIT)
                    ? XRING_HEVC_PPU0_SW384_P010_10BIT
                    : XRING_HEVC_PPU0_SW384_NV12_8BIT;
    regs[385] = (uint32_t)(fb->ppu_y_pa >> 32);
    regs[386] = (uint32_t)(fb->ppu_y_pa & 0xFFFFFFFFULL);
    regs[387] = (uint32_t)(fb->ppu_uv_pa >> 32);
    regs[388] = (uint32_t)(fb->ppu_uv_pa & 0xFFFFFFFFULL);
    regs[391] = ((ppu_stride & 0xFFFFu) << 16) | (ppu_stride & 0xFFFFu);
    regs[392] = 0u;
    regs[393] = (((uint32_t)sps->pic_width >> crop_step_rshift) << 16) |
                ((uint32_t)sps->pic_height >> crop_step_rshift);
    regs[395] = ((uint32_t)sps->pic_width << 16) | (uint32_t)sps->pic_height;
    regs[397] = (1u << 24);
    regs[398] = (1u << 24);
    regs[414] = 0u;
    regs[415] = regs[393];
    return 0;
}

/* Silicon-Exact VCMD v1.5.0 (0x43421500) Command Stream Builder using verified XringVcodecVcmdBuilder */
static inline int xring_vdec_hevc_build_vcmd(const uint32_t regs[XRING_VC9000D_SWREG_COUNT],
                                             uint64_t status_pa,
                                             uint32_t *cmd_buf,
                                             uint32_t cmd_cap_bytes,
                                             uint32_t *out_cmd_bytes)
{
    struct XringVcodecVcmdBuilder b;
    uint32_t v_reg25 = XRING_HEVC_VCMD_REG25_MASK;
    uint32_t v_zero = 0u, v_qos = 0xFu, v_en = 2u;
    uint32_t instrs = 0u;
    int rc;

    if (!regs || !cmd_buf || !out_cmd_bytes) return XRING_VCODEC_VCMD_ERR_INVAL;
    if (!xring_vdec_pa_valid_40b(status_pa, 0xFULL)) return XRING_VCODEC_REG_ERR_DMA_FENCE;
    if (cmd_cap_bytes < XRING_HEVC_VCMD_EXPECTED_BYTES) return XRING_VCODEC_VCMD_ERR_OVERFLOW;

    rc = xring_vcodec_vcmd_init(&b, cmd_buf, cmd_cap_bytes);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    /* 1. VCMD v1.5.0 (> 0x434214ff) reg 25 core interrupt gate (DWLPrepareCmds @ 0x57fcc) */
    rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)XRING_VCODEC_VCMD_REG_EXT_INT_GATE, &v_reg25, 1u);
    /* 2-5. VDEC AXIFE (+0x0400) identically to DWLConfigureCmdBufForAxiFe */
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VC9000D_AXIFE_NONSEC_CFG_OFF), &v_zero, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VC9000D_AXIFE_QOS_CFG_OFF), &v_qos, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_WORK_MODE), &v_zero, 1u);
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_AXIFE + XRING_VCODEC_AXIFE_REG_FRONTEND_EN), &v_en, 1u);
    /* 6. Write VC9000D swreg[2..767] (766 regs at MAIN + 0x08) */
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 8u), &regs[2], 766u);
    /* 7. Write swreg[0..1] (DEC_E=1) LAST to kick VC9000D HEVC decode */
    if (rc == 0) rc = xring_vcodec_vcmd_wreg(&b, (uint16_t)XRING_VCODEC_VDEC_OFF_MAIN, &regs[0], 2u);
    /* 8. STALL waiting for VC9000D MAIN IRQ (0x0100) */
    if (rc == 0) rc = xring_vcodec_vcmd_stall(&b, XRING_VCODEC_VCMD_VCD_RDY_MASK);
    /* 9-14. RREG status readback (exact 6 DWLPrepareCmds RREGs -> 8 u32 words) */
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 0u * 4u), 1u, status_pa + 0x00ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 1u * 4u), 1u, status_pa + 0x04ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 261u * 4u), 1u, status_pa + 0x08ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 270u * 4u), 1u, status_pa + 0x0CULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 168u * 4u), 2u, status_pa + 0x10ULL);
    if (rc == 0) rc = xring_vcodec_vcmd_rreg(&b, (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + 62u * 4u), 2u, status_pa + 0x18ULL);
    /* 15. CLRINT (mode=1 RW1C, MAIN + 0x04, mask=0x03FFFF00) */
    if (rc == 0) rc = xring_vcodec_vcmd_clrint(&b, XRING_VCODEC_VCMD_CLRINT_VCD_RW1C,
                                               (uint16_t)(XRING_VCODEC_VDEC_OFF_MAIN + XRING_VCODEC_VCD_REG_INTERRUPT),
                                               XRING_VC9000D_SW1_CLRINT_MASK);
    /* 16. END */
    if (rc == 0) rc = xring_vcodec_vcmd_end(&b);
    if (rc != XRING_VCODEC_VCMD_OK) return rc;

    rc = xring_vcodec_vcmd_verify_stream(cmd_buf, b.used_words, &instrs);
    if (rc != XRING_VCODEC_VCMD_OK || instrs != XRING_HEVC_VCMD_EXPECTED_INSTRS ||
        b.used_words != XRING_HEVC_VCMD_EXPECTED_WORDS) {
        return XRING_VCODEC_VCMD_ERR_OPCODE;
    }
    *out_cmd_bytes = b.used_words * 4u;
    return XRING_VCODEC_VCMD_OK;
}

/* Mode 7 (HEVC Main 8-bit NV12) & Mode 8 (HEVC Main10 10-bit P010LE) output verifier */
struct XringVdecS2bVerifyResult {
    bool     status_ok;
    bool     y_crc_match;
    bool     uv_crc_match;
    bool     full_crc_match;
    bool     all_pass;
    uint32_t dec_swreg1;
    uint32_t vcmd_irq_status;
    uint32_t y_crc32;
    uint32_t uv_crc32;
    uint32_t full_crc32;
    int32_t  err_code;
};

static inline int xring_vdec_hevc_verify_s2b_output(uint32_t dec_swreg1,
                                                    uint32_t vcmd_irq_status,
                                                    const uint8_t *y_buf,
                                                    size_t y_bytes,
                                                    const uint8_t *uv_buf,
                                                    size_t uv_bytes,
                                                    uint32_t exp_y_crc,
                                                    uint32_t exp_uv_crc,
                                                    uint32_t exp_full_crc,
                                                    struct XringVdecS2bVerifyResult *out)
{
    uint32_t full_acc;
    if (!y_buf || !uv_buf || !out || y_bytes == 0u || uv_bytes == 0u) return -1;
    xring_hevc_memzero(out, sizeof(*out));
    out->dec_swreg1 = dec_swreg1;
    out->vcmd_irq_status = vcmd_irq_status;

    out->y_crc32  = xring_vdec_crc32(y_buf, y_bytes);
    out->uv_crc32 = xring_vdec_crc32(uv_buf, uv_bytes);
    full_acc = xring_vdec_crc32_update(0xFFFFFFFFu, y_buf, y_bytes);
    full_acc = xring_vdec_crc32_update(full_acc, uv_buf, uv_bytes);
    out->full_crc32 = ~full_acc;

    out->y_crc_match    = (out->y_crc32 == exp_y_crc);
    out->uv_crc_match   = (out->uv_crc32 == exp_uv_crc);
    out->full_crc_match = (out->full_crc32 == exp_full_crc);

    out->status_ok = ((vcmd_irq_status & 0x01u) != 0u) &&
                     ((vcmd_irq_status & 0x1Eu) == 0u) &&
                     ((dec_swreg1 & XRING_VC9000D_SW1_DEC_RDY_INT) != 0u) &&
                     ((dec_swreg1 & XRING_VC9000D_SW1_ERR_MASK) == 0u);
    out->all_pass = out->status_ok && out->y_crc_match && out->uv_crc_match && out->full_crc_match;
    if (!out->status_ok) {
        out->err_code = -10;
        return -10;
    }
    if (!out->all_pass) {
        out->err_code = -11;
        return -11;
    }
    out->err_code = 0;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_VDEC_HEVC_CORE_H */
