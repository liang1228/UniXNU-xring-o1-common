/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringVdecH264Core.h — Clean-room freestanding H.264 Baseline/Main/High
 * (8-bit 4:2:0, I + P frames, CAVLC + CABAC, 8x8 transform, scaling lists,
 * crop rect, 16-slot DPB + POC + RefPicList0) parser & VC9000D H264HIGH10
 * (DEC_MODE=0x0F, bld=0x1FDE) + PPU0 raster NV12 register/QTABLE builder.
 *
 * Register bitfields, QTABLE layout (0x000 CABAC + 0xE60 POC + 0xEF0 Scaling for H264HIGH10),
 * swreg[174..175] = qtable_pa (CABAC_INIT), PPU0 crop_step_rshift=1, and REF_VALID/LTERM/PINIT_RLIST
 * encodings verified directly against XRING O1 silicon and libvpudec.so
 * (hw_dec_reg_spec, H264SetupVlcRegs, H264InitRefPicList, H264RunAsic,
 * H264AllocateAsicBuffers, h264AllocateResources).
 *
 * Pure freestanding C11/C++17 (no libc, no floating-point, no heap, no UB).
 */
#ifndef XRING_VDEC_H264_CORE_H
#define XRING_VDEC_H264_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringVdecH264IdrCore.h"
#include "XringH264CabacTable.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Constants & Limits
 * ============================================================================ */

#define XRING_H264_MAX_SPS              32u
#define XRING_H264_MAX_PPS              64u
#define XRING_H264_MAX_DPB_REFS         16u
#define XRING_H264_MAX_DPB_POOL         17u /* 16 active refs + 1 current output */
#define XRING_H264_MAX_CODED_W          3840u
#define XRING_H264_MAX_CODED_H          2176u
#define XRING_H264_RBSP_SCRATCH_BYTES   512u
#define XRING_H264_MAX_MMCO_OPS         16u
#define XRING_H264_MAX_RPLM_OPS         16u

#define XRING_H264_QTABLE_TOTAL_BYTES   0xFD0u /* 4048 B: 0xE60 CABAC + 0x90 POC(aligned) + 0xE0 Scale */
#define XRING_H264_QTABLE_POC_OFFSET    0xE60u /* 32 ref field POCs + 2 curr POCs + 8 B H264HIGH10 pad */
#define XRING_H264_QTABLE_SCALE_OFFSET  0xEF0u /* H264HIGH10 (DEC_MODE=0x0F): 6*16 + 2*64 = 224 B (H264RunAsic @ 0xda45c) */

#define XRING_H264_NAL_SLICE_NON_IDR    1u
#define XRING_H264_NAL_SLICE_IDR        5u
#define XRING_H264_NAL_SEI              6u
#define XRING_H264_NAL_SPS              7u
#define XRING_H264_NAL_PPS              8u
#define XRING_H264_NAL_AUD              9u
#define XRING_H264_NAL_FILLER           12u

#define XRING_H264_SLICE_P              0u
#define XRING_H264_SLICE_B              1u
#define XRING_H264_SLICE_I              2u

/* ============================================================================
 * 2. Freestanding BitReader & EBSP -> RBSP Unescaper
 * ============================================================================ */

struct XringH264BitReader {
    const uint8_t *buf;
    size_t         size_bytes;
    size_t         bitpos;
    bool           overflow;
};

static inline void xring_h264_br_init(struct XringH264BitReader *br,
                                      const uint8_t *buf,
                                      size_t size_bytes)
{
    br->buf = buf;
    br->size_bytes = size_bytes;
    br->bitpos = 0u;
    br->overflow = (buf == NULL);
}

static inline size_t xring_h264_br_bits_left(const struct XringH264BitReader *br)
{
    size_t total = br->size_bytes * 8u;
    if (br->overflow || br->bitpos >= total) return 0u;
    return total - br->bitpos;
}

static inline uint32_t xring_h264_br_read_bits(struct XringH264BitReader *br, uint32_t n)
{
    uint32_t v = 0u;
    uint32_t i;
    if (n == 0u) return 0u;
    if (n > 32u || xring_h264_br_bits_left(br) < (size_t)n) {
        br->overflow = true;
        return 0u;
    }
    for (i = 0u; i < n; ++i) {
        size_t byte_idx = br->bitpos >> 3;
        uint32_t shift = 7u - (uint32_t)(br->bitpos & 7u);
        uint32_t bit = ((uint32_t)br->buf[byte_idx] >> shift) & 1u;
        v = (v << 1) | bit;
        br->bitpos++;
    }
    return v;
}

static inline uint32_t xring_h264_br_read_u1(struct XringH264BitReader *br)
{
    return xring_h264_br_read_bits(br, 1u);
}

static inline uint32_t xring_h264_br_read_ue(struct XringH264BitReader *br)
{
    uint32_t zeros = 0u;
    while (!br->overflow && xring_h264_br_bits_left(br) > 0u) {
        if (xring_h264_br_read_u1(br) != 0u) break;
        zeros++;
        if (zeros > 31u) {
            br->overflow = true;
            return 0u;
        }
    }
    if (br->overflow) return 0u;
    if (zeros == 0u) return 0u;
    if (zeros == 31u) {
        br->overflow = true;
        return 0u;
    }
    {
        uint32_t rest = xring_h264_br_read_bits(br, zeros);
        if (br->overflow) return 0u;
        return ((1u << zeros) - 1u) + rest;
    }
}

static inline int32_t xring_h264_br_read_se(struct XringH264BitReader *br)
{
    uint32_t code = xring_h264_br_read_ue(br);
    if (br->overflow) return 0;
    if ((code & 1u) != 0u) {
        return (int32_t)((code + 1u) >> 1);
    }
    return -(int32_t)(code >> 1);
}

/* Check ITU-T H.264 more_rbsp_data(): true if there are payload bits before rbsp_trailing_bits */
static inline bool xring_h264_br_more_rbsp_data(const struct XringH264BitReader *br)
{
    size_t last_byte;
    uint8_t b;
    size_t stop_bit_pos;
    uint32_t trail_zeros = 0u;

    if (br->overflow || br->size_bytes == 0u) return false;
    last_byte = br->size_bytes;
    while (last_byte > 0u && br->buf[last_byte - 1u] == 0u) {
        last_byte--;
    }
    if (last_byte == 0u) return false;
    b = br->buf[last_byte - 1u];
    while (((b >> trail_zeros) & 1u) == 0u && trail_zeros < 7u) {
        trail_zeros++;
    }
    stop_bit_pos = (last_byte - 1u) * 8u + (size_t)(7u - trail_zeros);
    return br->bitpos < stop_bit_pos;
}

/* Unescape EBSP (excluding 1-byte NAL header) into RBSP (00 00 03 -> 00 00). */
static inline size_t xring_h264_ebsp_to_rbsp(const uint8_t *ebsp,
                                             size_t ebsp_len,
                                             uint8_t *rbsp,
                                             size_t rbsp_cap)
{
    size_t i = 0u, o = 0u;
    if (!ebsp || !rbsp || rbsp_cap == 0u) return 0u;
    while (i < ebsp_len && o < rbsp_cap) {
        if (i + 2u < ebsp_len && ebsp[i] == 0u && ebsp[i + 1u] == 0u && ebsp[i + 2u] == 3u) {
            if (o + 2u > rbsp_cap) break;
            rbsp[o++] = 0u;
            rbsp[o++] = 0u;
            i += 3u;
        } else {
            rbsp[o++] = ebsp[i++];
        }
    }
    return o;
}

/* ============================================================================
 * 3. Parsed H.264 SPS, PPS, and Slice Header Structures
 * ============================================================================ */

struct XringH264ScalingLists {
    bool    present;
    uint8_t list4x4[6][16]; /* raster order */
    uint8_t list8x8[2][64]; /* raster order */
};

struct XringH264Sps {
    bool     valid;
    uint8_t  sps_id;
    uint8_t  profile_idc;
    uint8_t  level_idc;
    uint8_t  chroma_format_idc;
    uint8_t  bit_depth_luma_minus8;
    uint8_t  bit_depth_chroma_minus8;
    uint8_t  log2_max_frame_num_minus4;
    uint8_t  pic_order_cnt_type;
    uint8_t  log2_max_pic_order_cnt_lsb_minus4;
    uint8_t  delta_pic_order_always_zero_flag;
    int32_t  offset_for_non_ref_pic;
    int32_t  offset_for_top_to_bottom_field;
    uint8_t  num_ref_frames_in_pic_order_cnt_cycle;
    int32_t  expected_delta_per_poc_cycle;
    uint8_t  max_num_ref_frames;
    uint16_t pic_width_in_mbs;
    uint16_t pic_height_in_mbs;
    uint16_t coded_width;
    uint16_t coded_height;
    uint8_t  frame_mbs_only_flag;
    uint8_t  direct_8x8_inference_flag;
    uint16_t crop_left;
    uint16_t crop_right;
    uint16_t crop_top;
    uint16_t crop_bottom;
    uint16_t display_width;
    uint16_t display_height;
    struct XringH264ScalingLists scaling;
};

struct XringH264Pps {
    bool     valid;
    uint8_t  pps_id;
    uint8_t  sps_id;
    uint8_t  entropy_coding_mode_flag;
    uint8_t  bottom_field_pic_order_in_frame_present_flag;
    uint8_t  num_ref_idx_l0_default_active_minus1;
    uint8_t  num_ref_idx_l1_default_active_minus1;
    uint8_t  weighted_pred_flag;
    uint8_t  weighted_bipred_idc;
    int8_t   pic_init_qp_minus26;
    int8_t   chroma_qp_index_offset;
    int8_t   second_chroma_qp_index_offset;
    uint8_t  deblocking_filter_control_present_flag;
    uint8_t  constrained_intra_pred_flag;
    uint8_t  redundant_pic_cnt_present_flag;
    uint8_t  transform_8x8_mode_flag;
    struct XringH264ScalingLists scaling;
};

struct XringH264MmcoOp {
    uint8_t  op;     /* 1..6 */
    uint32_t arg1;
    uint32_t arg2;
};

struct XringH264SliceHeader {
    bool     valid;
    uint8_t  nal_ref_idc;
    uint8_t  nal_unit_type;
    bool     is_idr;
    uint32_t first_mb_in_slice;
    uint8_t  slice_type_raw;
    uint8_t  slice_type; /* 0=P, 1=B, 2=I */
    uint8_t  pps_id;
    uint16_t frame_num;
    uint16_t idr_pic_id;
    uint32_t pic_order_cnt_lsb;
    int32_t  delta_pic_order_cnt_bottom;
    int32_t  delta_pic_order_cnt[2];
    uint8_t  num_ref_idx_l0_active; /* 1..32 */
    uint8_t  num_ref_idx_l1_active; /* 1..32 */
    uint8_t  direct_spatial_mv_pred_flag; /* B-slice only */
    uint8_t  cabac_init_idc;
    int32_t  slice_qp_delta;
    uint8_t  no_output_of_prior_pics_flag;
    uint8_t  long_term_reference_flag;
    uint8_t  adaptive_ref_pic_marking_mode_flag;
    uint8_t  mmco_count;
    struct XringH264MmcoOp mmco[XRING_H264_MAX_MMCO_OPS];
    uint16_t refpic_mk_len; /* exact RBSP bits of dec_ref_pic_marking() */
    uint8_t  poc_length_hw; /* exact RBSP bits of POC fields in slice header */
};

/* ============================================================================
 * 4. Scaling List Helper (ITU-T H.264 7.3.2.1.1.1)
 * ============================================================================ */

static inline void xring_h264_fill_flat_scaling(struct XringH264ScalingLists *sl)
{
    uint32_t i, j;
    sl->present = false;
    for (i = 0u; i < 6u; ++i) {
        for (j = 0u; j < 16u; ++j) sl->list4x4[i][j] = 16u;
    }
    for (i = 0u; i < 2u; ++i) {
        for (j = 0u; j < 64u; ++j) sl->list8x8[i][j] = 16u;
    }
}

static inline void xring_h264_copy_u8(uint8_t *dst, const uint8_t *src, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) dst[i] = src[i];
}

static inline void xring_h264_read_scaling_list(struct XringH264BitReader *br,
                                                uint8_t *dst_raster,
                                                uint32_t size,
                                                const uint8_t *zigzag,
                                                bool *use_default)
{
    int32_t last_scale = 8;
    int32_t next_scale = 8;
    uint32_t j;
    *use_default = false;
    for (j = 0u; j < size; ++j) {
        if (next_scale != 0) {
            int32_t delta = xring_h264_br_read_se(br);
            if (br->overflow) return;
            next_scale = (last_scale + delta + 256) & 0xFF;
            if (j == 0u && next_scale == 0) {
                *use_default = true;
            }
        }
        dst_raster[zigzag[j]] = (uint8_t)((next_scale == 0) ? last_scale : next_scale);
        last_scale = (int32_t)dst_raster[zigzag[j]];
    }
}

static inline void xring_h264_parse_scaling_matrix(struct XringH264BitReader *br,
                                                   struct XringH264ScalingLists *out,
                                                   const struct XringH264ScalingLists *sps_fallback,
                                                   bool parse_8x8)
{
    uint32_t i;
    xring_h264_fill_flat_scaling(out);
    out->present = true;

    for (i = 0u; i < 6u; ++i) {
        uint32_t list_present = xring_h264_br_read_u1(br);
        if (br->overflow) return;
        if (list_present != 0u) {
            bool use_def = false;
            xring_h264_read_scaling_list(br, out->list4x4[i], 16u, kXringH264ZigZag4x4, &use_def);
            if (br->overflow) return;
            if (use_def) {
                xring_h264_copy_u8(out->list4x4[i],
                                   (i < 3u) ? kXringH264Default4x4Intra : kXringH264Default4x4Inter,
                                   16u);
            }
        } else {
            /* ITU-T H.264 Table 7-2 fallback rule A (SPS) or B (PPS) */
            if (i == 0u) {
                if (sps_fallback && sps_fallback->present) {
                    xring_h264_copy_u8(out->list4x4[0], sps_fallback->list4x4[0], 16u);
                } else {
                    xring_h264_copy_u8(out->list4x4[0], kXringH264Default4x4Intra, 16u);
                }
            } else if (i == 3u) {
                if (sps_fallback && sps_fallback->present) {
                    xring_h264_copy_u8(out->list4x4[3], sps_fallback->list4x4[3], 16u);
                } else {
                    xring_h264_copy_u8(out->list4x4[3], kXringH264Default4x4Inter, 16u);
                }
            } else {
                xring_h264_copy_u8(out->list4x4[i], out->list4x4[i - 1u], 16u);
            }
        }
    }

    if (parse_8x8) {
        for (i = 0u; i < 2u; ++i) {
            uint32_t list_present = xring_h264_br_read_u1(br);
            if (br->overflow) return;
            if (list_present != 0u) {
                bool use_def = false;
                xring_h264_read_scaling_list(br, out->list8x8[i], 64u, kXringH264ZigZag8x8, &use_def);
                if (br->overflow) return;
                if (use_def) {
                    xring_h264_copy_u8(out->list8x8[i],
                                       (i == 0u) ? kXringH264Default8x8Intra : kXringH264Default8x8Inter,
                                       64u);
                }
            } else if (sps_fallback && sps_fallback->present) {
                xring_h264_copy_u8(out->list8x8[i], sps_fallback->list8x8[i], 64u);
            } else {
                xring_h264_copy_u8(out->list8x8[i],
                                   (i == 0u) ? kXringH264Default8x8Intra : kXringH264Default8x8Inter,
                                   64u);
            }
        }
    } else if (sps_fallback && sps_fallback->present) {
        xring_h264_copy_u8(out->list8x8[0], sps_fallback->list8x8[0], 64u);
        xring_h264_copy_u8(out->list8x8[1], sps_fallback->list8x8[1], 64u);
    }
}

/* ============================================================================
 * 5. SPS / PPS / Slice Header Parsers
 * ============================================================================ */

static inline bool xring_h264_is_high_profile(uint8_t profile_idc)
{
    return (profile_idc == 100u || profile_idc == 110u || profile_idc == 122u ||
            profile_idc == 244u || profile_idc == 44u  || profile_idc == 83u  ||
            profile_idc == 86u  || profile_idc == 118u || profile_idc == 128u ||
            profile_idc == 138u || profile_idc == 139u || profile_idc == 134u);
}

static inline int xring_h264_parse_sps(const uint8_t *nal_payload,
                                       size_t nal_payload_len,
                                       uint8_t *rbsp_scratch,
                                       size_t rbsp_cap,
                                       struct XringH264Sps *sps)
{
    struct XringH264BitReader br;
    size_t rbsp_len;
    uint32_t sps_id, log2_fn, poc_type, max_ref, w_mbs_m1, h_mbs_m1;

    if (!nal_payload || !rbsp_scratch || !sps || nal_payload_len < 4u) return -1;
    xring_msmmu_memzero(sps, sizeof(*sps));
    xring_h264_fill_flat_scaling(&sps->scaling);

    rbsp_len = xring_h264_ebsp_to_rbsp(nal_payload, nal_payload_len, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 3u) return -2;
    xring_h264_br_init(&br, rbsp_scratch, rbsp_len);

    sps->profile_idc = (uint8_t)xring_h264_br_read_bits(&br, 8u);
    (void)xring_h264_br_read_bits(&br, 8u); /* constraint flags */
    sps->level_idc = (uint8_t)xring_h264_br_read_bits(&br, 8u);
    sps_id = xring_h264_br_read_ue(&br);
    if (br.overflow || sps_id >= XRING_H264_MAX_SPS) return -3;
    sps->sps_id = (uint8_t)sps_id;

    sps->chroma_format_idc = 1u; /* default 4:2:0 */
    if (xring_h264_is_high_profile(sps->profile_idc)) {
        uint32_t cf = xring_h264_br_read_ue(&br);
        uint32_t bdl, bdc, seq_sc;
        if (br.overflow || cf != 1u) return -4; /* Slice 2A-2: 4:2:0 only */
        sps->chroma_format_idc = (uint8_t)cf;
        bdl = xring_h264_br_read_ue(&br);
        bdc = xring_h264_br_read_ue(&br);
        if (br.overflow || bdl != 0u || bdc != 0u) return -5; /* Slice 2A-2: 8-bit only */
        (void)xring_h264_br_read_u1(&br); /* qpprime_y_zero_transform_bypass_flag */
        seq_sc = xring_h264_br_read_u1(&br);
        if (br.overflow) return -6;
        if (seq_sc != 0u) {
            xring_h264_parse_scaling_matrix(&br, &sps->scaling, NULL, true);
            if (br.overflow) return -7;
        }
    }

    log2_fn = xring_h264_br_read_ue(&br);
    if (br.overflow || log2_fn > 12u) return -8;
    sps->log2_max_frame_num_minus4 = (uint8_t)log2_fn;

    poc_type = xring_h264_br_read_ue(&br);
    if (br.overflow || poc_type > 2u) return -9;
    sps->pic_order_cnt_type = (uint8_t)poc_type;
    if (poc_type == 0u) {
        uint32_t l2poc = xring_h264_br_read_ue(&br);
        if (br.overflow || l2poc > 12u) return -10;
        sps->log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)l2poc;
    } else if (poc_type == 1u) {
        uint32_t ncyc, i;
        int32_t acc = 0;
        sps->delta_pic_order_always_zero_flag = (uint8_t)xring_h264_br_read_u1(&br);
        sps->offset_for_non_ref_pic = xring_h264_br_read_se(&br);
        sps->offset_for_top_to_bottom_field = xring_h264_br_read_se(&br);
        ncyc = xring_h264_br_read_ue(&br);
        if (br.overflow || ncyc > 255u) return -11;
        sps->num_ref_frames_in_pic_order_cnt_cycle = (uint8_t)ncyc;
        for (i = 0u; i < ncyc; ++i) {
            acc += xring_h264_br_read_se(&br);
            if (br.overflow) return -11;
        }
        sps->expected_delta_per_poc_cycle = acc;
    }

    max_ref = xring_h264_br_read_ue(&br);
    if (br.overflow || max_ref > XRING_H264_MAX_DPB_REFS) return -12;
    sps->max_num_ref_frames = (uint8_t)max_ref;
    (void)xring_h264_br_read_u1(&br); /* gaps_in_frame_num_value_allowed_flag */

    w_mbs_m1 = xring_h264_br_read_ue(&br);
    h_mbs_m1 = xring_h264_br_read_ue(&br);
    if (br.overflow || w_mbs_m1 >= 240u || h_mbs_m1 >= 136u) return -13;
    sps->pic_width_in_mbs = (uint16_t)(w_mbs_m1 + 1u);
    sps->pic_height_in_mbs = (uint16_t)(h_mbs_m1 + 1u);
    sps->coded_width = (uint16_t)(sps->pic_width_in_mbs * 16u);
    sps->coded_height = (uint16_t)(sps->pic_height_in_mbs * 16u);
    if (sps->coded_width > XRING_H264_MAX_CODED_W || sps->coded_height > XRING_H264_MAX_CODED_H) {
        return -14;
    }

    sps->frame_mbs_only_flag = (uint8_t)xring_h264_br_read_u1(&br);
    if (br.overflow || sps->frame_mbs_only_flag == 0u) return -15; /* progressive only */
    sps->direct_8x8_inference_flag = (uint8_t)xring_h264_br_read_u1(&br);

    {
        uint32_t crop_flag = xring_h264_br_read_u1(&br);
        if (br.overflow) return -16;
        if (crop_flag != 0u) {
            uint32_t cl = xring_h264_br_read_ue(&br);
            uint32_t cr = xring_h264_br_read_ue(&br);
            uint32_t ct = xring_h264_br_read_ue(&br);
            uint32_t cb = xring_h264_br_read_ue(&br);
            if (br.overflow) return -17;
            if (cl > 512u || cr > 512u || ct > 512u || cb > 512u) return -17;
            /* 4:2:0 progressive: CropUnitX = 2, CropUnitY = 2 */
            sps->crop_left = (uint16_t)(cl * 2u);
            sps->crop_right = (uint16_t)(cr * 2u);
            sps->crop_top = (uint16_t)(ct * 2u);
            sps->crop_bottom = (uint16_t)(cb * 2u);
        }
    }
    if ((uint32_t)sps->crop_left + (uint32_t)sps->crop_right >= (uint32_t)sps->coded_width ||
        (uint32_t)sps->crop_top + (uint32_t)sps->crop_bottom >= (uint32_t)sps->coded_height) {
        return -18;
    }
    sps->display_width = (uint16_t)(sps->coded_width - sps->crop_left - sps->crop_right);
    sps->display_height = (uint16_t)(sps->coded_height - sps->crop_top - sps->crop_bottom);
    sps->valid = true;
    return 0;
}

static inline int xring_h264_parse_pps(const uint8_t *nal_payload,
                                       size_t nal_payload_len,
                                       const struct XringH264Sps *sps_table,
                                       uint8_t *rbsp_scratch,
                                       size_t rbsp_cap,
                                       struct XringH264Pps *pps)
{
    struct XringH264BitReader br;
    size_t rbsp_len;
    uint32_t pps_id, sps_id, nsg, l0, l1, wbp;
    int32_t qp26, cqp;
    const struct XringH264Sps *ref_sps = NULL;

    if (!nal_payload || !rbsp_scratch || !pps || nal_payload_len < 2u) return -1;
    xring_msmmu_memzero(pps, sizeof(*pps));
    xring_h264_fill_flat_scaling(&pps->scaling);

    rbsp_len = xring_h264_ebsp_to_rbsp(nal_payload, nal_payload_len, rbsp_scratch, rbsp_cap);
    if (rbsp_len < 1u) return -2;
    xring_h264_br_init(&br, rbsp_scratch, rbsp_len);

    pps_id = xring_h264_br_read_ue(&br);
    sps_id = xring_h264_br_read_ue(&br);
    if (br.overflow || pps_id >= XRING_H264_MAX_PPS || sps_id >= XRING_H264_MAX_SPS) return -3;
    pps->pps_id = (uint8_t)pps_id;
    pps->sps_id = (uint8_t)sps_id;
    if (sps_table && sps_table[sps_id].valid) {
        ref_sps = &sps_table[sps_id];
    }

    pps->entropy_coding_mode_flag = (uint8_t)xring_h264_br_read_u1(&br);
    pps->bottom_field_pic_order_in_frame_present_flag = (uint8_t)xring_h264_br_read_u1(&br);
    nsg = xring_h264_br_read_ue(&br);
    if (br.overflow || nsg != 0u) return -4; /* no FMO slice groups */

    l0 = xring_h264_br_read_ue(&br);
    l1 = xring_h264_br_read_ue(&br);
    if (br.overflow || l0 > 31u || l1 > 31u) return -5;
    pps->num_ref_idx_l0_default_active_minus1 = (uint8_t)l0;
    pps->num_ref_idx_l1_default_active_minus1 = (uint8_t)l1;

    pps->weighted_pred_flag = (uint8_t)xring_h264_br_read_u1(&br);
    wbp = xring_h264_br_read_bits(&br, 2u);
    if (br.overflow || wbp > 2u) return -6;
    pps->weighted_bipred_idc = (uint8_t)wbp;

    qp26 = xring_h264_br_read_se(&br);
    (void)xring_h264_br_read_se(&br); /* pic_init_qs_minus26 */
    cqp = xring_h264_br_read_se(&br);
    if (br.overflow || qp26 < -26 || qp26 > 25 || cqp < -12 || cqp > 12) return -7;
    pps->pic_init_qp_minus26 = (int8_t)qp26;
    pps->chroma_qp_index_offset = (int8_t)cqp;
    pps->second_chroma_qp_index_offset = (int8_t)cqp;

    pps->deblocking_filter_control_present_flag = (uint8_t)xring_h264_br_read_u1(&br);
    pps->constrained_intra_pred_flag = (uint8_t)xring_h264_br_read_u1(&br);
    pps->redundant_pic_cnt_present_flag = (uint8_t)xring_h264_br_read_u1(&br);
    if (br.overflow) return -8;

    /* High profile extensions (ITU-T H.264 7.3.2.2) */
    if (xring_h264_br_more_rbsp_data(&br)) {
        uint32_t t8, psm;
        int32_t cqp2;
        t8 = xring_h264_br_read_u1(&br);
        psm = xring_h264_br_read_u1(&br);
        if (br.overflow) return -9;
        pps->transform_8x8_mode_flag = (uint8_t)t8;
        if (psm != 0u) {
            xring_h264_parse_scaling_matrix(&br, &pps->scaling,
                                            ref_sps ? &ref_sps->scaling : NULL,
                                            t8 != 0u);
            if (br.overflow) return -10;
        }
        cqp2 = xring_h264_br_read_se(&br);
        if (br.overflow || cqp2 < -12 || cqp2 > 12) return -11;
        pps->second_chroma_qp_index_offset = (int8_t)cqp2;
    }

    pps->valid = true;
    return 0;
}

static inline int xring_h264_parse_slice_header(uint8_t nal_hdr,
                                                const uint8_t *nal_payload,
                                                size_t nal_payload_len,
                                                const struct XringH264Sps *sps_table,
                                                const struct XringH264Pps *pps_table,
                                                uint8_t *rbsp_scratch,
                                                size_t rbsp_cap,
                                                struct XringH264SliceHeader *sh)
{
    struct XringH264BitReader br;
    size_t rbsp_len;
    uint32_t first_mb, st_raw, pps_id, fn_bits;
    const struct XringH264Pps *pps;
    const struct XringH264Sps *sps;
    size_t poc_start, mk_start;

    if (!nal_payload || !sps_table || !pps_table || !rbsp_scratch || !sh || nal_payload_len < 2u) {
        return -1;
    }
    xring_msmmu_memzero(sh, sizeof(*sh));
    sh->nal_ref_idc = (uint8_t)((nal_hdr >> 5) & 3u);
    sh->nal_unit_type = (uint8_t)(nal_hdr & 0x1Fu);
    if (sh->nal_unit_type != XRING_H264_NAL_SLICE_NON_IDR &&
        sh->nal_unit_type != XRING_H264_NAL_SLICE_IDR) {
        return -2;
    }
    sh->is_idr = (sh->nal_unit_type == XRING_H264_NAL_SLICE_IDR);

    /* Only need first <= 256 bytes of slice NALU to parse complete slice header */
    {
        size_t take = (nal_payload_len > rbsp_cap) ? rbsp_cap : nal_payload_len;
        rbsp_len = xring_h264_ebsp_to_rbsp(nal_payload, take, rbsp_scratch, rbsp_cap);
    }
    if (rbsp_len < 2u) return -3;
    xring_h264_br_init(&br, rbsp_scratch, rbsp_len);

    first_mb = xring_h264_br_read_ue(&br);
    st_raw = xring_h264_br_read_ue(&br);
    pps_id = xring_h264_br_read_ue(&br);
    if (br.overflow || st_raw > 9u || pps_id >= XRING_H264_MAX_PPS) return -4;
    if (!pps_table[pps_id].valid) return -5;
    pps = &pps_table[pps_id];
    if (pps->sps_id >= XRING_H264_MAX_SPS || !sps_table[pps->sps_id].valid) return -6;
    sps = &sps_table[pps->sps_id];

    sh->first_mb_in_slice = first_mb;
    sh->slice_type_raw = (uint8_t)st_raw;
    sh->slice_type = (uint8_t)(st_raw % 5u);
    sh->pps_id = (uint8_t)pps_id;

    /* Support I (2/7), P (0/5), and B (1/6) slices cleanly (reject SP/SI with -19) */
    if (sh->slice_type != XRING_H264_SLICE_I &&
        sh->slice_type != XRING_H264_SLICE_P &&
        sh->slice_type != XRING_H264_SLICE_B) {
        return -19;
    }

    fn_bits = (uint32_t)sps->log2_max_frame_num_minus4 + 4u;
    sh->frame_num = (uint16_t)xring_h264_br_read_bits(&br, fn_bits);
    if (br.overflow) return -7;

    if (sh->is_idr) {
        uint32_t idr_id = xring_h264_br_read_ue(&br);
        if (br.overflow || idr_id > 65535u) return -8;
        sh->idr_pic_id = (uint16_t)idr_id;
    }

    /* POC fields + exact bit length for VC9000D swreg[9][7:0] */
    poc_start = br.bitpos;
    if (sps->pic_order_cnt_type == 0u) {
        uint32_t poc_bits = (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4u;
        sh->pic_order_cnt_lsb = xring_h264_br_read_bits(&br, poc_bits);
        if (pps->bottom_field_pic_order_in_frame_present_flag != 0u) {
            sh->delta_pic_order_cnt_bottom = xring_h264_br_read_se(&br);
        }
    } else if (sps->pic_order_cnt_type == 1u && sps->delta_pic_order_always_zero_flag == 0u) {
        sh->delta_pic_order_cnt[0] = xring_h264_br_read_se(&br);
        if (pps->bottom_field_pic_order_in_frame_present_flag != 0u) {
            sh->delta_pic_order_cnt[1] = xring_h264_br_read_se(&br);
        }
    }
    if (br.overflow || (br.bitpos - poc_start) > 255u) return -9;
    sh->poc_length_hw = (uint8_t)(br.bitpos - poc_start);

    if (pps->redundant_pic_cnt_present_flag != 0u) {
        (void)xring_h264_br_read_ue(&br);
    }

    /* ITU-T H.264 7.3.3 & libvpudec.so h264bsdDecodeSliceHeader@0xc6824:
     * direct_spatial_mv_pred_flag precedes num_ref_idx_active_override_flag on B-slices. */
    if (sh->slice_type == XRING_H264_SLICE_B) {
        sh->direct_spatial_mv_pred_flag = (uint8_t)xring_h264_br_read_u1(&br);
        if (br.overflow) return -10;
    }

    sh->num_ref_idx_l0_active = (uint8_t)(pps->num_ref_idx_l0_default_active_minus1 + 1u);
    sh->num_ref_idx_l1_active = (uint8_t)(pps->num_ref_idx_l1_default_active_minus1 + 1u);
    if (sh->slice_type == XRING_H264_SLICE_P || sh->slice_type == XRING_H264_SLICE_B) {
        uint32_t ovr = xring_h264_br_read_u1(&br);
        if (br.overflow) return -10;
        if (ovr != 0u) {
            uint32_t l0m1 = xring_h264_br_read_ue(&br);
            if (br.overflow || l0m1 > 31u) return -10;
            sh->num_ref_idx_l0_active = (uint8_t)(l0m1 + 1u);
            if (sh->slice_type == XRING_H264_SLICE_B) {
                uint32_t l1m1 = xring_h264_br_read_ue(&br);
                if (br.overflow || l1m1 > 31u) return -10;
                sh->num_ref_idx_l1_active = (uint8_t)(l1m1 + 1u);
            }
        }
    }

    /* ref_pic_list_modification() for P (L0) and B (L0 + L1) slices */
    if (sh->slice_type == XRING_H264_SLICE_P || sh->slice_type == XRING_H264_SLICE_B) {
        uint32_t mod_l0 = xring_h264_br_read_u1(&br);
        if (br.overflow) return -11;
        if (mod_l0 != 0u) {
            uint32_t guard = 0u;
            while (!br.overflow && guard < XRING_H264_MAX_RPLM_OPS) {
                uint32_t idc = xring_h264_br_read_ue(&br);
                if (br.overflow) return -11;
                if (idc == 3u) break;
                if (idc > 2u) return -11;
                (void)xring_h264_br_read_ue(&br); /* abs_diff_pic_num_minus1 or long_term_pic_num */
                guard++;
            }
        }
        if (sh->slice_type == XRING_H264_SLICE_B) {
            uint32_t mod_l1 = xring_h264_br_read_u1(&br);
            if (br.overflow) return -11;
            if (mod_l1 != 0u) {
                uint32_t guard = 0u;
                while (!br.overflow && guard < XRING_H264_MAX_RPLM_OPS) {
                    uint32_t idc = xring_h264_br_read_ue(&br);
                    if (br.overflow) return -11;
                    if (idc == 3u) break;
                    if (idc > 2u) return -11;
                    (void)xring_h264_br_read_ue(&br);
                    guard++;
                }
            }
        }
    }

    /* pred_weight_table() for P (weighted_pred_flag==1) and B (weighted_bipred_idc==1) */
    if ((sh->slice_type == XRING_H264_SLICE_P && pps->weighted_pred_flag != 0u) ||
        (sh->slice_type == XRING_H264_SLICE_B && pps->weighted_bipred_idc == 1u)) {
        uint32_t i;
        (void)xring_h264_br_read_ue(&br); /* luma_log2_weight_denom */
        (void)xring_h264_br_read_ue(&br); /* chroma_log2_weight_denom (4:2:0) */
        for (i = 0u; i < (uint32_t)sh->num_ref_idx_l0_active; ++i) {
            if (xring_h264_br_read_u1(&br) != 0u) {
                (void)xring_h264_br_read_se(&br);
                (void)xring_h264_br_read_se(&br);
            }
            if (xring_h264_br_read_u1(&br) != 0u) {
                (void)xring_h264_br_read_se(&br);
                (void)xring_h264_br_read_se(&br);
                (void)xring_h264_br_read_se(&br);
                (void)xring_h264_br_read_se(&br);
            }
            if (br.overflow) return -12;
        }
        if (sh->slice_type == XRING_H264_SLICE_B) {
            for (i = 0u; i < (uint32_t)sh->num_ref_idx_l1_active; ++i) {
                if (xring_h264_br_read_u1(&br) != 0u) {
                    (void)xring_h264_br_read_se(&br);
                    (void)xring_h264_br_read_se(&br);
                }
                if (xring_h264_br_read_u1(&br) != 0u) {
                    (void)xring_h264_br_read_se(&br);
                    (void)xring_h264_br_read_se(&br);
                    (void)xring_h264_br_read_se(&br);
                    (void)xring_h264_br_read_se(&br);
                }
                if (br.overflow) return -12;
            }
        }
    }

    /* dec_ref_pic_marking() + exact RBSP bit length for VC9000D swreg[8][27:17] */
    if (sh->nal_ref_idc != 0u) {
        mk_start = br.bitpos;
        if (sh->is_idr) {
            sh->no_output_of_prior_pics_flag = (uint8_t)xring_h264_br_read_u1(&br);
            sh->long_term_reference_flag = (uint8_t)xring_h264_br_read_u1(&br);
        } else {
            sh->adaptive_ref_pic_marking_mode_flag = (uint8_t)xring_h264_br_read_u1(&br);
            if (sh->adaptive_ref_pic_marking_mode_flag != 0u) {
                while (!br.overflow) {
                    uint32_t op = xring_h264_br_read_ue(&br);
                    if (br.overflow) return -13;
                    if (op == 0u) break;
                    if (op > 6u || sh->mmco_count >= XRING_H264_MAX_MMCO_OPS) return -13;
                    {
                        struct XringH264MmcoOp *m = &sh->mmco[sh->mmco_count++];
                        m->op = (uint8_t)op;
                        m->arg1 = 0u;
                        m->arg2 = 0u;
                        if (op == 1u || op == 3u) m->arg1 = xring_h264_br_read_ue(&br);
                        if (op == 2u) m->arg1 = xring_h264_br_read_ue(&br);
                        if (op == 3u || op == 6u) m->arg2 = xring_h264_br_read_ue(&br);
                        if (op == 4u) m->arg1 = xring_h264_br_read_ue(&br);
                    }
                }
            }
        }
        if (br.overflow || (br.bitpos - mk_start) > 2047u) return -14;
        sh->refpic_mk_len = (uint16_t)(br.bitpos - mk_start);
    }

    if (pps->entropy_coding_mode_flag != 0u && sh->slice_type != XRING_H264_SLICE_I) {
        uint32_t cidc = xring_h264_br_read_ue(&br);
        if (br.overflow || cidc > 2u) return -15;
        sh->cabac_init_idc = (uint8_t)cidc;
    }

    sh->slice_qp_delta = xring_h264_br_read_se(&br);
    if (br.overflow) return -16;

    sh->valid = true;
    return 0;
}

/* ============================================================================
 * 6. 16-Slot DPB + POC (Type 0/1/2) + Initial P-Slice RefPicList0 Engine
 * ============================================================================ */

struct XringH264DpbSlot {
    bool     in_use;
    bool     is_long_term;
    uint8_t  pool_idx;           /* index into physical DPB buffer pool (0..16) */
    uint16_t frame_num;
    int32_t  pic_num;            /* wrapped frame_num_wrap for sorting */
    uint16_t long_term_frame_idx;
    int32_t  poc;
};

struct XringH264Dpb {
    struct XringH264DpbSlot refs[XRING_H264_MAX_DPB_REFS];
    uint32_t max_num_ref_frames;
    uint32_t pool_size;
    /* POC Type 0 state */
    int32_t  prev_poc_msb;
    uint32_t prev_poc_lsb;
    /* POC Type 1/2 state */
    uint32_t prev_frame_num;
    uint32_t prev_frame_num_offset;
    uint32_t frame_counter;
    /* Current picture POC (set by xring_h264_compute_poc for B-slice L0/L1 sorting) */
    int32_t  last_poc;
};

static inline void xring_h264_dpb_reset(struct XringH264Dpb *dpb,
                                        uint32_t max_num_ref_frames,
                                        uint32_t pool_size)
{
    xring_msmmu_memzero(dpb, sizeof(*dpb));
    dpb->max_num_ref_frames = (max_num_ref_frames > XRING_H264_MAX_DPB_REFS)
                                  ? XRING_H264_MAX_DPB_REFS : max_num_ref_frames;
    if (pool_size < 2u) pool_size = 2u;
    if (pool_size > XRING_H264_MAX_DPB_POOL) pool_size = XRING_H264_MAX_DPB_POOL;
    dpb->pool_size = pool_size;
}

/* Pick a physical DPB pool buffer index (0..pool_size-1) NOT used by any active ref */
static inline uint8_t xring_h264_dpb_pick_free_pool_idx(const struct XringH264Dpb *dpb)
{
    uint32_t used_mask = 0u;
    uint32_t i;
    for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (dpb->refs[i].in_use && dpb->refs[i].pool_idx < XRING_H264_MAX_DPB_POOL) {
            used_mask |= (1u << dpb->refs[i].pool_idx);
        }
    }
    for (i = 0u; i < dpb->pool_size; ++i) {
        if ((used_mask & (1u << i)) == 0u) return (uint8_t)i;
    }
    return 0u;
}

/* Compute ITU-T H.264 Picture Order Count (Type 0 / 1 / 2) for progressive frames */
static inline int32_t xring_h264_compute_poc(struct XringH264Dpb *dpb,
                                             const struct XringH264Sps *sps,
                                             const struct XringH264SliceHeader *sh)
{
    uint32_t max_fn = 1u << ((uint32_t)sps->log2_max_frame_num_minus4 + 4u);
    if (sps->pic_order_cnt_type == 0u) {
        uint32_t max_lsb = 1u << ((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4u);
        int32_t poc_msb;
        if (sh->is_idr) {
            poc_msb = 0;
        } else if ((sh->pic_order_cnt_lsb < dpb->prev_poc_lsb) &&
                   ((dpb->prev_poc_lsb - sh->pic_order_cnt_lsb) >= (max_lsb >> 1))) {
            poc_msb = dpb->prev_poc_msb + (int32_t)max_lsb;
        } else if ((sh->pic_order_cnt_lsb > dpb->prev_poc_lsb) &&
                   ((sh->pic_order_cnt_lsb - dpb->prev_poc_lsb) > (max_lsb >> 1))) {
            poc_msb = dpb->prev_poc_msb - (int32_t)max_lsb;
        } else {
            poc_msb = dpb->prev_poc_msb;
        }
        if (sh->nal_ref_idc != 0u) {
            dpb->prev_poc_msb = poc_msb;
            dpb->prev_poc_lsb = sh->pic_order_cnt_lsb;
        }
        dpb->last_poc = poc_msb + (int32_t)sh->pic_order_cnt_lsb;
        return dpb->last_poc;
    } else {
        /* POC Type 2 (and simplified Type 1) */
        uint32_t fn_off = 0u;
        int32_t poc;
        if (!sh->is_idr) {
            fn_off = (dpb->prev_frame_num > (uint32_t)sh->frame_num)
                         ? (dpb->prev_frame_num_offset + max_fn)
                         : dpb->prev_frame_num_offset;
        }
        if (sh->is_idr) {
            poc = 0;
        } else if (sh->nal_ref_idc == 0u) {
            poc = (int32_t)(2u * (fn_off + (uint32_t)sh->frame_num)) - 1;
        } else {
            poc = (int32_t)(2u * (fn_off + (uint32_t)sh->frame_num));
        }
        dpb->prev_frame_num = (uint32_t)sh->frame_num;
        dpb->prev_frame_num_offset = fn_off;
        dpb->last_poc = poc;
        return poc;
    }
}

/* Build VC9000D P-slice initial RefPicList0 (16 x 5-bit DPB ref slot indices) */
static inline void xring_h264_build_p_init_reflist(struct XringH264Dpb *dpb,
                                                   const struct XringH264Sps *sps,
                                                   uint16_t cur_frame_num,
                                                   uint8_t pinit_rlist_f[XRING_H264_MAX_DPB_REFS])
{
    uint32_t max_fn = 1u << ((uint32_t)sps->log2_max_frame_num_minus4 + 4u);
    uint8_t st_slots[XRING_H264_MAX_DPB_REFS];
    uint8_t lt_slots[XRING_H264_MAX_DPB_REFS];
    uint32_t n_st = 0u, n_lt = 0u, i, j, out_n = 0u;

    /* Update wrapped pic_num for every active short-term ref */
    for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (!dpb->refs[i].in_use) continue;
        if (dpb->refs[i].is_long_term) {
            lt_slots[n_lt++] = (uint8_t)i;
        } else {
            int32_t fn = (int32_t)dpb->refs[i].frame_num;
            if (dpb->refs[i].frame_num > cur_frame_num) {
                fn -= (int32_t)max_fn;
            }
            dpb->refs[i].pic_num = fn;
            st_slots[n_st++] = (uint8_t)i;
        }
    }

    /* Sort short-term refs descending by pic_num (insertion sort, <=16 items) */
    for (i = 1u; i < n_st; ++i) {
        uint8_t key = st_slots[i];
        int32_t key_pn = dpb->refs[key].pic_num;
        j = i;
        while (j > 0u && dpb->refs[st_slots[j - 1u]].pic_num < key_pn) {
            st_slots[j] = st_slots[j - 1u];
            j--;
        }
        st_slots[j] = key;
    }

    /* Sort long-term refs ascending by long_term_frame_idx */
    for (i = 1u; i < n_lt; ++i) {
        uint8_t key = lt_slots[i];
        uint16_t key_lt = dpb->refs[key].long_term_frame_idx;
        j = i;
        while (j > 0u && dpb->refs[lt_slots[j - 1u]].long_term_frame_idx > key_lt) {
            lt_slots[j] = lt_slots[j - 1u];
            j--;
        }
        lt_slots[j] = key;
    }

    for (i = 0u; i < n_st && out_n < XRING_H264_MAX_DPB_REFS; ++i) {
        pinit_rlist_f[out_n++] = st_slots[i];
    }
    for (i = 0u; i < n_lt && out_n < XRING_H264_MAX_DPB_REFS; ++i) {
        pinit_rlist_f[out_n++] = lt_slots[i];
    }
    while (out_n < XRING_H264_MAX_DPB_REFS) {
        pinit_rlist_f[out_n] = (out_n > 0u) ? pinit_rlist_f[0] : (uint8_t)out_n;
        out_n++;
    }
}

/* Build VC9000D B-slice initial RefPicList0 (BINIT_RLIST_F0..15) & RefPicList1
 * (BINIT_RLIST_B0..15) per ITU-T H.264 8.2.4.2.3-4 and libvpudec.so
 * H264InitRefPicList1@0xdc130..0xdc494 + ComparePicturesB@0xe8058. */
static inline void xring_h264_build_b_init_reflists(const struct XringH264Dpb *dpb,
                                                    int32_t cur_poc,
                                                    uint8_t binit_l0[XRING_H264_MAX_DPB_REFS],
                                                    uint8_t binit_l1[XRING_H264_MAX_DPB_REFS])
{
    uint8_t st_lt[XRING_H264_MAX_DPB_REFS];
    uint8_t st_ge[XRING_H264_MAX_DPB_REFS];
    uint8_t lt[XRING_H264_MAX_DPB_REFS];
    uint8_t unused[XRING_H264_MAX_DPB_REFS];
    uint32_t n_st_lt = 0u, n_st_ge = 0u, n_lt = 0u, n_unused = 0u;
    uint32_t i, j, n_act = 0u, n0 = 0u, n1 = 0u;

    for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (!dpb->refs[i].in_use) {
            unused[n_unused++] = (uint8_t)i;
        } else if (dpb->refs[i].is_long_term) {
            lt[n_lt++] = (uint8_t)i;
        } else if (dpb->refs[i].poc < cur_poc) {
            st_lt[n_st_lt++] = (uint8_t)i;
        } else {
            st_ge[n_st_ge++] = (uint8_t)i;
        }
    }

    /* Short-term POC < cur_poc: sort DESCENDING by POC */
    for (i = 1u; i < n_st_lt; ++i) {
        uint8_t key = st_lt[i];
        int32_t kp = dpb->refs[key].poc;
        j = i;
        while (j > 0u && dpb->refs[st_lt[j - 1u]].poc < kp) {
            st_lt[j] = st_lt[j - 1u];
            j--;
        }
        st_lt[j] = key;
    }

    /* Short-term POC >= cur_poc: sort ASCENDING by POC */
    for (i = 1u; i < n_st_ge; ++i) {
        uint8_t key = st_ge[i];
        int32_t kp = dpb->refs[key].poc;
        j = i;
        while (j > 0u && dpb->refs[st_ge[j - 1u]].poc > kp) {
            st_ge[j] = st_ge[j - 1u];
            j--;
        }
        st_ge[j] = key;
    }

    /* Long-term refs: sort ASCENDING by long_term_frame_idx */
    for (i = 1u; i < n_lt; ++i) {
        uint8_t key = lt[i];
        uint16_t klt = dpb->refs[key].long_term_frame_idx;
        j = i;
        while (j > 0u && dpb->refs[lt[j - 1u]].long_term_frame_idx > klt) {
            lt[j] = lt[j - 1u];
            j--;
        }
        lt[j] = key;
    }

    /* L0 (forward): st_lt (desc) -> st_ge (asc) -> lt (asc) */
    for (i = 0u; i < n_st_lt; ++i) binit_l0[n0++] = st_lt[i];
    for (i = 0u; i < n_st_ge; ++i) binit_l0[n0++] = st_ge[i];
    for (i = 0u; i < n_lt;    ++i) binit_l0[n0++] = lt[i];

    /* L1 (backward): st_ge (asc) -> st_lt (desc) -> lt (asc) */
    for (i = 0u; i < n_st_ge; ++i) binit_l1[n1++] = st_ge[i];
    for (i = 0u; i < n_st_lt; ++i) binit_l1[n1++] = st_lt[i];
    for (i = 0u; i < n_lt;    ++i) binit_l1[n1++] = lt[i];

    n_act = n0;
    /* ITU-T H.264 8.2.4.2.4 & libvpudec.so @ 0xdc320..0xdc494:
     * If active list count >= 2 and initial L1 == L0, swap L1[0] and L1[1]. */
    if (n_act >= 2u) {
        bool identical = true;
        for (i = 0u; i < n_act; ++i) {
            if (binit_l0[i] != binit_l1[i]) {
                identical = false;
                break;
            }
        }
        if (identical) {
            uint8_t tmp = binit_l1[0];
            binit_l1[0] = binit_l1[1];
            binit_l1[1] = tmp;
        }
    }

    /* Pad remaining unused slots with inactive slot indices (valid permutation of 0..15) */
    for (i = 0u; i < n_unused && n0 < XRING_H264_MAX_DPB_REFS; ++i) {
        binit_l0[n0++] = unused[i];
        binit_l1[n1++] = unused[i];
    }
    while (n0 < XRING_H264_MAX_DPB_REFS) {
        binit_l0[n0] = (uint8_t)n0;
        binit_l1[n0] = (uint8_t)n0;
        n0++;
    }
}

/* Update DPB reference slots AFTER decoding current picture into `cur_pool_idx` */
static inline void xring_h264_dpb_mark_after_decode(struct XringH264Dpb *dpb,
                                                    const struct XringH264Sps *sps,
                                                    const struct XringH264SliceHeader *sh,
                                                    uint8_t cur_pool_idx,
                                                    int32_t cur_poc)
{
    uint32_t i;
    uint32_t max_fn = 1u << ((uint32_t)sps->log2_max_frame_num_minus4 + 4u);
    bool cur_marked_lt = false;
    uint16_t cur_lt_idx = 0u;

    dpb->frame_counter++;
    if (sh->nal_ref_idc == 0u) return; /* non-reference picture */

    if (sh->is_idr) {
        for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
            dpb->refs[i].in_use = false;
        }
        if (dpb->max_num_ref_frames > 0u) {
            dpb->refs[0].in_use = true;
            dpb->refs[0].is_long_term = (sh->long_term_reference_flag != 0u);
            dpb->refs[0].pool_idx = cur_pool_idx;
            dpb->refs[0].frame_num = sh->frame_num;
            dpb->refs[0].pic_num = (int32_t)sh->frame_num;
            dpb->refs[0].long_term_frame_idx = 0u;
            dpb->refs[0].poc = cur_poc;
        }
        return;
    }

    if (sh->adaptive_ref_pic_marking_mode_flag != 0u) {
        uint8_t m;
        for (m = 0u; m < sh->mmco_count; ++m) {
            uint8_t op = sh->mmco[m].op;
            if (op == 1u) {
                /* Unmark short-term pic with picNum = cur - (diff + 1) */
                int32_t tgt = (int32_t)sh->frame_num - (int32_t)(sh->mmco[m].arg1 + 1u);
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && !dpb->refs[i].is_long_term) {
                        int32_t fn = (int32_t)dpb->refs[i].frame_num;
                        if (dpb->refs[i].frame_num > sh->frame_num) fn -= (int32_t)max_fn;
                        if (fn == tgt) dpb->refs[i].in_use = false;
                    }
                }
            } else if (op == 2u) {
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && dpb->refs[i].is_long_term &&
                        dpb->refs[i].long_term_frame_idx == (uint16_t)sh->mmco[m].arg1) {
                        dpb->refs[i].in_use = false;
                    }
                }
            } else if (op == 3u) {
                int32_t tgt = (int32_t)sh->frame_num - (int32_t)(sh->mmco[m].arg1 + 1u);
                uint16_t lt = (uint16_t)sh->mmco[m].arg2;
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && dpb->refs[i].is_long_term &&
                        dpb->refs[i].long_term_frame_idx == lt) {
                        dpb->refs[i].in_use = false;
                    }
                }
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && !dpb->refs[i].is_long_term) {
                        int32_t fn = (int32_t)dpb->refs[i].frame_num;
                        if (dpb->refs[i].frame_num > sh->frame_num) fn -= (int32_t)max_fn;
                        if (fn == tgt) {
                            dpb->refs[i].is_long_term = true;
                            dpb->refs[i].long_term_frame_idx = lt;
                        }
                    }
                }
            } else if (op == 4u) {
                uint32_t max_lt_p1 = sh->mmco[m].arg1;
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && dpb->refs[i].is_long_term &&
                        (max_lt_p1 == 0u || (uint32_t)dpb->refs[i].long_term_frame_idx >= max_lt_p1)) {
                        dpb->refs[i].in_use = false;
                    }
                }
            } else if (op == 5u) {
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) dpb->refs[i].in_use = false;
                dpb->prev_poc_msb = 0;
                dpb->prev_poc_lsb = 0u;
                dpb->prev_frame_num = 0u;
                dpb->prev_frame_num_offset = 0u;
            } else if (op == 6u) {
                cur_marked_lt = true;
                cur_lt_idx = (uint16_t)sh->mmco[m].arg2;
                for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
                    if (dpb->refs[i].in_use && dpb->refs[i].is_long_term &&
                        dpb->refs[i].long_term_frame_idx == cur_lt_idx) {
                        dpb->refs[i].in_use = false;
                    }
                }
            }
        }
    } else {
        /* Sliding-window reference picture marking (ITU-T H.264 8.2.5.3) */
        uint32_t active = 0u;
        uint32_t oldest_idx = XRING_H264_MAX_DPB_REFS;
        int32_t oldest_pn = 0x7FFFFFFF;
        for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
            if (!dpb->refs[i].in_use) continue;
            active++;
            if (!dpb->refs[i].is_long_term) {
                int32_t fn = (int32_t)dpb->refs[i].frame_num;
                if (dpb->refs[i].frame_num > sh->frame_num) fn -= (int32_t)max_fn;
                if (fn < oldest_pn) {
                    oldest_pn = fn;
                    oldest_idx = i;
                }
            }
        }
        if (active >= dpb->max_num_ref_frames && oldest_idx < XRING_H264_MAX_DPB_REFS) {
            dpb->refs[oldest_idx].in_use = false;
        }
    }

    if (dpb->max_num_ref_frames == 0u) return;

    /* Insert current frame into first free DPB ref slot */
    for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        if (!dpb->refs[i].in_use) {
            dpb->refs[i].in_use = true;
            dpb->refs[i].is_long_term = cur_marked_lt;
            dpb->refs[i].pool_idx = cur_pool_idx;
            dpb->refs[i].frame_num = sh->frame_num;
            dpb->refs[i].pic_num = (int32_t)sh->frame_num;
            dpb->refs[i].long_term_frame_idx = cur_lt_idx;
            dpb->refs[i].poc = cur_poc;
            return;
        }
    }
}

/* ============================================================================
 * 7. VC9000D QTABLE (CABAC + POC + Scaling Lists) & Full SWREG Builder
 * ============================================================================ */

static inline uint32_t xring_h264_pack_be32_4u8(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
}

/*
 * Populate the 4,048-byte (0xFD0) VC9000D H264HIGH10 QTABLE buffer (swreg[174..175]):
 *   +0x000..0xE5F: ITU-T H.264 CABAC init values (920 u32 words, DEC_TAB_SWAP=3)
 *   +0xE60..0xEEF: 16 DPB slots {top_poc, bot_poc} + current {cur_poc, 0} + 8 B H264HIGH10 pad
 *   +0xEF0..0xFCF: 6x 4x4 + 2x 8x8 scaling lists (DEC_TAB_SWAP=3, H264RunAsic @ 0xda45c)
 */
static inline int xring_vdec_h264_build_qtable(const struct XringH264Dpb *dpb,
                                               const struct XringH264Sps *sps,
                                               const struct XringH264Pps *pps,
                                               int32_t cur_poc,
                                               uint8_t *qtable_va,
                                               size_t qtable_cap)
{
    uint32_t *w;
    uint32_t i, j;
    const struct XringH264ScalingLists *sl;

    if (!dpb || !sps || !pps || !qtable_va || qtable_cap < XRING_H264_QTABLE_TOTAL_BYTES) {
        return -1;
    }
    xring_msmmu_memzero(qtable_va, XRING_H264_QTABLE_TOTAL_BYTES);
    w = (uint32_t *)qtable_va;

    /* 1. CABAC init values: 920 u32 words (0x000..0xE5F) */
    for (i = 0u; i < XRING_H264_CABAC_TABLE_WORDS; ++i) {
        w[i] = kXringH264CabacInitWords[i];
    }

    /* 2. POC table at +0xE60 (word 920..953): 32 ref field POCs + progressive {cur_poc, 0}
     *    (exact match to libvpudec.so H264SetupVlcRegs @ 0xdc080..0xdc0b4); +0xEE8..0xEEF = 0 */
    {
        uint32_t poc_w = XRING_H264_QTABLE_POC_OFFSET / 4u;
        for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
            int32_t p = dpb->refs[i].in_use ? dpb->refs[i].poc : 0;
            w[poc_w + i * 2u]      = (uint32_t)p;
            w[poc_w + i * 2u + 1u] = (uint32_t)p;
        }
        w[poc_w + 32u] = (uint32_t)cur_poc;
        w[poc_w + 33u] = 0u;
    }

    /* 3. Scaling lists at +0xEF0 (word 956..1011): 6x16 + 2x64 = 224 bytes (H264HIGH10 DEC_MODE=0x0F) */
    sl = pps->scaling.present ? &pps->scaling : &sps->scaling;
    {
        uint32_t sc_w = XRING_H264_QTABLE_SCALE_OFFSET / 4u;
        for (i = 0u; i < 6u; ++i) {
            for (j = 0u; j < 16u; j += 4u) {
                w[sc_w++] = xring_h264_pack_be32_4u8(
                    sl->list4x4[i][j], sl->list4x4[i][j + 1u],
                    sl->list4x4[i][j + 2u], sl->list4x4[i][j + 3u]);
            }
        }
        for (i = 0u; i < 2u; ++i) {
            for (j = 0u; j < 64u; j += 4u) {
                w[sc_w++] = xring_h264_pack_be32_4u8(
                    sl->list8x8[i][j], sl->list8x8[i][j + 1u],
                    sl->list8x8[i][j + 2u], sl->list8x8[i][j + 3u]);
            }
        }
    }
    return 0;
}

/* Full multi-frame buffer descriptors for VC9000D H264HIGH10 + PPU0 */
struct XringVdecH264FrameBuffers {
    uint64_t stream_pa;       /* 16-byte aligned Annex-B slice stream */
    uint32_t stream_len;
    uint32_t stream_buf_len;
    uint64_t qtable_pa;       /* 4048 B: CABAC + POC + Scaling lists (swreg[174..175]) */
    uint64_t vert_mv_pa;      /* Optional scratch (unused in H.264 VLC mode; swreg[172..173]=0) */
    uint64_t aux_edge_pa;     /* Optional scratch (unused in H.264 VLC mode) */
    uint64_t vert_filt_pa;    /* Optional scratch (unused in H.264 VLC mode; swreg[176..177]=0) */
    uint64_t cur_dpb_y_pa;
    uint64_t cur_dpb_uv_pa;
    uint64_t cur_dpb_dmv_pa;
    uint64_t pool_y_pa[XRING_H264_MAX_DPB_POOL];
    uint64_t pool_uv_pa[XRING_H264_MAX_DPB_POOL];
    uint64_t pool_dmv_pa[XRING_H264_MAX_DPB_POOL];
    uint64_t ppu_y_pa;        /* PPU0 raster NV12 Y output */
    uint64_t ppu_uv_pa;       /* PPU0 raster NV12 UV output */
    uint32_t ppu_y_stride;    /* 1-byte units (>= coded_width) */
    uint32_t ppu_uv_stride;   /* 1-byte units (>= coded_width) */
    uint64_t status_pa;       /* VCMD RREG status readback buffer */
};

static inline void xring_h264_set_pinit_rlist(uint32_t regs[XRING_VC9000D_SWREG_COUNT],
                                              const uint8_t pinit[XRING_H264_MAX_DPB_REFS])
{
    /* Verified from libvpudec.so tbl_3f1a4:
     *   0..3  -> swreg[47][14:10], [19:15], [24:20], [29:25]
     *   4..9  -> swreg[10][4:0], [9:5], [14:10], [19:15], [24:20], [29:25]
     *   10..15-> swreg[11][4:0], [9:5], [14:10], [19:15], [24:20], [29:25] */
    regs[47] = (regs[47] & 0xC00003FFu) |
               (((uint32_t)pinit[0] & 0x1Fu) << 10) |
               (((uint32_t)pinit[1] & 0x1Fu) << 15) |
               (((uint32_t)pinit[2] & 0x1Fu) << 20) |
               (((uint32_t)pinit[3] & 0x1Fu) << 25);
    regs[10] = (((uint32_t)pinit[4] & 0x1Fu) << 0)  |
               (((uint32_t)pinit[5] & 0x1Fu) << 5)  |
               (((uint32_t)pinit[6] & 0x1Fu) << 10) |
               (((uint32_t)pinit[7] & 0x1Fu) << 15) |
               (((uint32_t)pinit[8] & 0x1Fu) << 20) |
               (((uint32_t)pinit[9] & 0x1Fu) << 25);
    regs[11] = (((uint32_t)pinit[10] & 0x1Fu) << 0)  |
               (((uint32_t)pinit[11] & 0x1Fu) << 5)  |
               (((uint32_t)pinit[12] & 0x1Fu) << 10) |
               (((uint32_t)pinit[13] & 0x1Fu) << 15) |
               (((uint32_t)pinit[14] & 0x1Fu) << 20) |
               (((uint32_t)pinit[15] & 0x1Fu) << 25);
}

static inline void xring_h264_set_binit_rlist(uint32_t regs[XRING_VC9000D_SWREG_COUNT],
                                              const uint8_t binit_l0[XRING_H264_MAX_DPB_REFS],
                                              const uint8_t binit_l1[XRING_H264_MAX_DPB_REFS])
{
    /* Verified from libvpudec.so tbl_3f0a4 (F=L0) / tbl_3f0e4 (B=L1) + legacy mirrors
     * tbl_3f124 / tbl_3f164:
     *   3 (L0,L1) pairs per reg in swreg[14..18] (entries 0..14) + swreg[19] (entry 15),
     *   mirrored identically in swreg[42..46] + swreg[47][9:0]. */
    uint32_t i;
    for (i = 0u; i < 5u; ++i) {
        uint32_t f0 = (uint32_t)binit_l0[i * 3u] & 0x1Fu;
        uint32_t b0 = (uint32_t)binit_l1[i * 3u] & 0x1Fu;
        uint32_t f1 = (uint32_t)binit_l0[i * 3u + 1u] & 0x1Fu;
        uint32_t b1 = (uint32_t)binit_l1[i * 3u + 1u] & 0x1Fu;
        uint32_t f2 = (uint32_t)binit_l0[i * 3u + 2u] & 0x1Fu;
        uint32_t b2 = (uint32_t)binit_l1[i * 3u + 2u] & 0x1Fu;
        uint32_t v = (f0 << 0) | (b0 << 5) | (f1 << 10) | (b1 << 15) | (f2 << 20) | (b2 << 25);
        regs[14u + i] = v;
        regs[42u + i] = v;
    }
    {
        uint32_t f15 = (uint32_t)binit_l0[15] & 0x1Fu;
        uint32_t b15 = (uint32_t)binit_l1[15] & 0x1Fu;
        uint32_t v15 = (f15 << 0) | (b15 << 5);
        regs[19] = v15;
        regs[47] = (regs[47] & 0xFFFFFC00u) | v15;
    }
}

/* Build complete 768-word VC9000D H264HIGH10 + PPU0 register image for I, P, or B frames */
static inline int xring_vdec_h264_build_regs(const struct XringH264Sps *sps,
                                             const struct XringH264Pps *pps,
                                             const struct XringH264SliceHeader *sh,
                                             struct XringH264Dpb *dpb,
                                             const struct XringVdecH264FrameBuffers *b,
                                             uint8_t crop_step_rshift,
                                             uint32_t regs[XRING_VC9000D_SWREG_COUNT])
{
    uint32_t i;
    uint32_t valid_mask = 0u;
    uint32_t lterm_mask = 0u;
    uint32_t dec_stride;
    uint32_t in_w_sh, in_h_sh;
    uint32_t ref_read_dis;
    uint32_t write_mvs_e;
    uint32_t scaling_list_e;
    uint32_t poc_e;
    int32_t init_qp;
    uint8_t pinit[XRING_H264_MAX_DPB_REFS];
    uint8_t binit_l0[XRING_H264_MAX_DPB_REFS];
    uint8_t binit_l1[XRING_H264_MAX_DPB_REFS];

    if (!sps || !pps || !sh || !dpb || !b || !regs) return -1;
    if (!sps->valid || !pps->valid || !sh->valid) return -2;
    if (crop_step_rshift > 1u || b->stream_len == 0u || b->stream_buf_len < b->stream_len) {
        return -3;
    }
    if (b->ppu_y_stride < sps->coded_width || b->ppu_uv_stride < sps->coded_width) {
        return -4;
    }
    if (!xring_vdec_pa_valid_40b(b->stream_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->qtable_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->vert_mv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->aux_edge_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->vert_filt_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->cur_dpb_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->cur_dpb_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->cur_dpb_dmv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->ppu_y_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->ppu_uv_pa, 0xFULL) ||
        !xring_vdec_pa_valid_40b(b->status_pa, 0xFULL)) {
        return -5;
    }

    xring_msmmu_memzero(regs, sizeof(uint32_t) * XRING_VC9000D_SWREG_COUNT);

    /* Compute REF_VALID_E / REFER_LTERM_E masks (bit 31-i verified in libvpudec.so @ 0xdbea4) */
    if (!sh->is_idr) {
        for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
            if (dpb->refs[i].in_use) {
                valid_mask |= (1u << (31u - i));
                if (dpb->refs[i].is_long_term) {
                    lterm_mask |= (1u << (31u - i));
                }
            }
        }
    }

    ref_read_dis = (sh->is_idr || valid_mask == 0u) ? 1u : 0u;
    write_mvs_e = (sh->nal_ref_idc != 0u && sps->max_num_ref_frames > 0u) ? 1u : 0u;
    scaling_list_e = (sps->scaling.present || pps->scaling.present) ? 1u : 0u;
    poc_e = (sps->pic_order_cnt_type != 2u || !sh->is_idr) ? 1u : 0u;

    /* swreg[1]: DEC_E=1 (written LAST by VCMD) */
    regs[1] = XRING_VC9000D_SW1_DEC_E;

    /* swreg[2]: DEC_TAB_SWAP=3 (@12), DEC_CLK_GATE_E=1 (@10) */
    regs[2] = (3u << 12) | (1u << 10);

    /* swreg[3]: DEC_MODE=0x0F (H264HIGH10), PIC_TOPFIELD_E=1 (b19, progressive),
     * WRITE_MVS_E (b12), POC_E (b9), DEC_OUT_EC_BYPASS=1 (b8), fid=61=1 (b3), fid=62=1 (b2).
     * Verified in libvpudec.so H264DecInit@0xcbb3c..0xcbef0, H264SetupVlcRegs@0xdbb00..0xdc028,
     * H264RunAsic@0xd9af4..0xda088 (b7/b6 are low-latency/older-VCMD only; b5 is SKIP_MODE only
     * when DEC_OUT_DIS=1; DEC_OUT_DIS b15=0 so DPB writes out). */
    (void)ref_read_dis;
    regs[3] = ((uint32_t)XRING_VC9000D_DEC_MODE_H264_HIGH10 << 27) |
              (1u << 19) |
              (write_mvs_e << 12) |
              (poc_e << 9) |
              (1u << 8) |
              (1u << 3) |
              (1u << 2);

    /* swreg[4]: PIC_WIDTH_IN_CBS (mbs<<1 @19), PIC_HEIGHT_IN_CBS (mbs<<1 @6), REF_FRAMES (@0) */
    regs[4] = ((((uint32_t)sps->pic_width_in_mbs << 1) & 0x1FFFu) << 19) |
              ((((uint32_t)sps->pic_height_in_mbs << 1) & 0x1FFFu) << 6) |
              ((uint32_t)sps->max_num_ref_frames & 0x1Fu);

    /* swreg[5]: SCALING_LIST_E (@24), CH_QP_OFFSET (@19), CH_QP_OFFSET2 (@14) */
    regs[5] = (scaling_list_e << 24) |
              (((uint32_t)(int32_t)pps->chroma_qp_index_offset & 0x1Fu) << 19) |
              (((uint32_t)(int32_t)pps->second_chroma_qp_index_offset & 0x1Fu) << 14);

    /* swreg[6]: STREAM_LEN */
    regs[6] = b->stream_len;

    /* swreg[7]: CABAC_E (@31), DIR_8X8_INFER_E (@29), WEIGHT_PRED_E (@28),
     * WEIGHT_BIPR_IDC (@26), FRAMENUM_LEN (@16), FRAMENUM (@0) */
    regs[7] = (((uint32_t)pps->entropy_coding_mode_flag & 1u) << 31) |
              (((uint32_t)sps->direct_8x8_inference_flag & 1u) << 29) |
              (((uint32_t)pps->weighted_pred_flag & 1u) << 28) |
              (((uint32_t)pps->weighted_bipred_idc & 3u) << 26) |
              ((((uint32_t)sps->log2_max_frame_num_minus4 + 4u) & 0x1Fu) << 16) |
              ((uint32_t)sh->frame_num & 0xFFFFu);

    /* swreg[8]: CONST_INTRA_E (@31), FILT_CTRL_PRES (@30), RDPIC_CNT_PRES (@29),
     * 8X8TRANS_FLAG_E (@28), REFPIC_MK_LEN (@17), IDR_PIC_E (@16),
     * BIT_DEPTH_Y_MINUS8 (@6, fid=227), BIT_DEPTH_C_MINUS8 (@4, fid=228).
     * Note: in H264HIGH10 (DEC_MODE=0x0F), IDR_PIC_ID moved to swreg[12][31:16] (fid=323,
     * H264SetupVlcRegs@0xdbcc8..0xdbce8) so swreg[8][15:0] MUST NOT hold idr_pic_id! */
    regs[8] = (((uint32_t)pps->constrained_intra_pred_flag & 1u) << 31) |
              (((uint32_t)pps->deblocking_filter_control_present_flag & 1u) << 30) |
              (((uint32_t)pps->redundant_pic_cnt_present_flag & 1u) << 29) |
              (((uint32_t)pps->transform_8x8_mode_flag & 1u) << 28) |
              (((uint32_t)sh->refpic_mk_len & 0x7FFu) << 17) |
              ((sh->is_idr ? 1u : 0u) << 16) |
              (((uint32_t)sps->bit_depth_luma_minus8 & 3u) << 6) |
              (((uint32_t)sps->bit_depth_chroma_minus8 & 3u) << 4);

    /* swreg[9]: PPS_ID (@24), REFIDX1_ACTIVE (@19), REFIDX0_ACTIVE (@14), POC_LENGTH (@0) */
    regs[9] = (((uint32_t)pps->pps_id & 0xFFu) << 24) |
              ((((uint32_t)pps->num_ref_idx_l1_default_active_minus1 + 1u) & 0x1Fu) << 19) |
              ((((uint32_t)pps->num_ref_idx_l0_default_active_minus1 + 1u) & 0x1Fu) << 14) |
              ((uint32_t)sh->poc_length_hw & 0xFFu);

    /* swreg[12]: IDR_PIC_ID (@16, fid=323 in H264HIGH10), MIN_CB_SIZE=3 (@13), MAX_CB_SIZE=4 (@10) */
    regs[12] = (((uint32_t)sh->idr_pic_id & 0xFFFFu) << 16) |
               (3u << 13) | (4u << 10);

    /* swreg[13]: START_CODE_E=1 (@31), INIT_QP (@24) */
    init_qp = 26 + (int32_t)pps->pic_init_qp_minus26;
    if (init_qp < 0) init_qp = 0;
    if (init_qp > 51) init_qp = 51;
    regs[13] = (1u << 31) | (((uint32_t)init_qp & 0x7Fu) << 24);

    /* swreg[20]: PIC_WIDTH_4X4 (@16), PIC_HEIGHT_4X4 (@0) */
    regs[20] = ((((uint32_t)sps->pic_width_in_mbs << 2) & 0xFFFu) << 16) |
               (((uint32_t)sps->pic_height_in_mbs << 2) & 0xFFFu);

    /* swreg[30..37]: REFER0..15_NBR (frame_num or long_term_frame_idx, 2 per reg) */
    for (i = 0u; i < 8u; ++i) {
        uint32_t lo = 0u, hi = 0u;
        if (!sh->is_idr && dpb->refs[i * 2u].in_use) {
            lo = dpb->refs[i * 2u].is_long_term
                     ? (uint32_t)dpb->refs[i * 2u].long_term_frame_idx
                     : (uint32_t)dpb->refs[i * 2u].frame_num;
        }
        if (!sh->is_idr && dpb->refs[i * 2u + 1u].in_use) {
            hi = dpb->refs[i * 2u + 1u].is_long_term
                     ? (uint32_t)dpb->refs[i * 2u + 1u].long_term_frame_idx
                     : (uint32_t)dpb->refs[i * 2u + 1u].frame_num;
        }
        regs[30u + i] = (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16);
    }

    /* swreg[38..39]: REFER_LTERM_E & REFER_VALID_E */
    regs[38] = lterm_mask;
    regs[39] = valid_mask;

    /* Initial P-slice RefPicList0 (swreg[47, 10, 11]) + B-slice L0/L1 (swreg[14..19, 42..47]) */
    if (sh->is_idr) {
        for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
            pinit[i] = (uint8_t)i;
            binit_l0[i] = (uint8_t)i;
            binit_l1[i] = (uint8_t)i;
        }
    } else {
        xring_h264_build_p_init_reflist(dpb, sps, sh->frame_num, pinit);
        xring_h264_build_b_init_reflists(dpb, dpb->last_poc, binit_l0, binit_l1);
    }
    xring_h264_set_binit_rlist(regs, binit_l0, binit_l1);
    xring_h264_set_pinit_rlist(regs, pinit);

    /* swreg[49, 55, 58, 60]: H.264 6-tap filter (1, -5, 20), APF, AXI burst=16 / 128b */
    regs[49] = (1u << 22) | (0x3FBu << 12) | (20u << 2);
    regs[55] = 1u;
    regs[58] = (1u << 14) | (1u << 13) | (2u << 8) | 16u;
    regs[60] = 0u;

    /* swreg[64..165]: Current + 16 Ref DPB Y/UV/DMV 64-bit PAs (zero NULL-PA refs) */
    regs[64]  = (uint32_t)(b->cur_dpb_y_pa >> 32);
    regs[65]  = (uint32_t)(b->cur_dpb_y_pa & 0xFFFFFFFFULL);
    regs[98]  = (uint32_t)(b->cur_dpb_uv_pa >> 32);
    regs[99]  = (uint32_t)(b->cur_dpb_uv_pa & 0xFFFFFFFFULL);
    regs[132] = (uint32_t)(b->cur_dpb_dmv_pa >> 32);
    regs[133] = (uint32_t)(b->cur_dpb_dmv_pa & 0xFFFFFFFFULL);

    for (i = 0u; i < XRING_H264_MAX_DPB_REFS; ++i) {
        uint64_t ry = b->cur_dpb_y_pa;
        uint64_t ruv = b->cur_dpb_uv_pa;
        uint64_t rdmv = b->cur_dpb_dmv_pa;
        if (!sh->is_idr && dpb->refs[i].in_use && dpb->refs[i].pool_idx < dpb->pool_size) {
            uint8_t pi = dpb->refs[i].pool_idx;
            if (xring_vdec_pa_valid_40b(b->pool_y_pa[pi], 0xFULL) &&
                xring_vdec_pa_valid_40b(b->pool_uv_pa[pi], 0xFULL) &&
                xring_vdec_pa_valid_40b(b->pool_dmv_pa[pi], 0xFULL)) {
                ry = b->pool_y_pa[pi];
                ruv = b->pool_uv_pa[pi];
                rdmv = b->pool_dmv_pa[pi];
            }
        }
        regs[66u + i * 2u]  = (uint32_t)(ry >> 32);
        regs[67u + i * 2u]  = (uint32_t)(ry & 0xFFFFFFFFULL);
        regs[100u + i * 2u] = (uint32_t)(ruv >> 32);
        regs[101u + i * 2u] = (uint32_t)(ruv & 0xFFFFFFFFULL);
        regs[134u + i * 2u] = (uint32_t)(rdmv >> 32);
        regs[135u + i * 2u] = (uint32_t)(rdmv & 0xFFFFFFFFULL);
    }

    /* swreg[168..177]: Stream + H264HIGH10 VLC QTABLE at swreg[174..175]
     * (verified in libvpudec.so H264RunAsic @ 0xda698..0xda6cc fid=1239/1241:
     *   swreg[170..171] = 0 (RLC_MBCTRL only, skipped when RLC_MODE_E=0 @ 0xd9b28)
     *   swreg[172..173] = 0 (RLC_MV only, 0 in VLC mode @ H264AllocateAsicBuffers 0xd7ee8)
     *   swreg[174..175] = qtable_pa (DWL_MEM_USAGE_IN_CABAC_INIT: CABAC + POC + Scaling lists!)
     *   swreg[176..177] = 0 (RLC_INTRA_PRED / HWIF_LG_STREAM_STATUS_BASE, MUST be 0 when low_latency=0)) */
    regs[168] = (uint32_t)(b->stream_pa >> 32);
    regs[169] = (uint32_t)(b->stream_pa & 0xFFFFFFFFULL);
    regs[170] = 0u;
    regs[171] = 0u;
    regs[172] = 0u;
    regs[173] = 0u;
    regs[174] = (uint32_t)(b->qtable_pa >> 32);
    regs[175] = (uint32_t)(b->qtable_pa & 0xFFFFFFFFULL);
    regs[176] = 0u;
    regs[177] = 0u;

    /* swreg[258..259, 265, 275, 297, 314, 317..319]: XRING O1 silicon-exact tuning */
    regs[258] = b->stream_buf_len;
    regs[259] = 0u;
    regs[265] = (256u << 18) | (256u << 8);
    regs[275] = 0x84FFFFC0u;
    /* swreg[297]: DWLPrepareCmds@0x57ea8..0x57f2c writes 0x00406000 for H264HIGH10 (0x0F) on VCMD 0x43421500 */
    regs[297] = 0x00406000u;
    dec_stride = (uint32_t)sps->coded_width * 4u;
    regs[314] = ((dec_stride & 0xFFFFu) << 16) | (dec_stride & 0xFFFFu);
    regs[317] = 0x00001812u;
    regs[318] = 0x85000000u;
    regs[319] = 0x85000000u;

    /* PPU0 (Channel 0) Raster-Scan NV12 Output */
    in_w_sh = (uint32_t)sps->coded_width >> crop_step_rshift;
    in_h_sh = (uint32_t)sps->coded_height >> crop_step_rshift;
    regs[353] = (1u << 27) | 0x01u;
    regs[384] = (1u << 27) | (1u << 2);
    regs[385] = (uint32_t)(b->ppu_y_pa >> 32);
    regs[386] = (uint32_t)(b->ppu_y_pa & 0xFFFFFFFFULL);
    regs[387] = (uint32_t)(b->ppu_uv_pa >> 32);
    regs[388] = (uint32_t)(b->ppu_uv_pa & 0xFFFFFFFFULL);
    regs[391] = ((b->ppu_y_stride & 0xFFFFu) << 16) | (b->ppu_uv_stride & 0xFFFFu);
    regs[392] = 0u;
    regs[393] = ((in_w_sh & 0xFFFFu) << 16) | (in_h_sh & 0xFFFFu);
    regs[395] = (((uint32_t)sps->coded_width & 0xFFFFu) << 16) |
                ((uint32_t)sps->coded_height & 0xFFFFu);
    regs[397] = (1u << 24);
    regs[398] = (1u << 24);
    regs[414] = 0u;
    regs[415] = ((in_w_sh & 0xFFFFu) << 16) | (in_h_sh & 0xFFFFu);

    return 0;
}

/* ============================================================================
 * 8. Access-Unit Annex-B Scanner (Updates SPS/PPS & Locates First VCL Slice)
 * ============================================================================ */

struct XringH264AuScanResult {
    bool     has_vcl_slice;
    uint8_t  slice_nal_hdr;
    size_t   slice_sc_offset;      /* offset of 00 00 (00) 01 before first VCL slice */
    size_t   slice_payload_offset; /* offset right after 1-byte NAL header */
    size_t   slice_payload_len;    /* bytes from payload to end of this NALU */
    size_t   vcl_stream_len;       /* bytes from slice_sc_offset to end of AU */
    uint32_t sps_updated;
    uint32_t pps_updated;
    uint32_t nals_seen;
};

static inline void xring_h264_copy_bytes_freestanding(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t k;
    for (k = 0u; k < n; ++k) {
        d[k] = s[k];
    }
}

/*
 * Scan an Annex-B Access Unit, parse any inline SPS/PPS into `sps_table`/`pps_table`,
 * and locate the first VCL slice (NAL type 1 or 5) for VC9000D submission.
 */
static inline int xring_h264_scan_annexb_au(const uint8_t *au,
                                            size_t au_len,
                                            struct XringH264Sps sps_table[XRING_H264_MAX_SPS],
                                            struct XringH264Pps pps_table[XRING_H264_MAX_PPS],
                                            uint8_t rbsp_scratch[XRING_H264_RBSP_SCRATCH_BYTES],
                                            struct XringH264AuScanResult *res)
{
    size_t i = 0u;
    if (!au || !sps_table || !pps_table || !rbsp_scratch || !res || au_len < 4u) return -1;
    xring_msmmu_memzero(res, sizeof(*res));

    while (i + 3u < au_len) {
        size_t sc_off, sc_len, nal_start, nal_end;
        uint8_t nal_hdr, nal_type;

        /* Find next Annex-B start code */
        if (i + 4u <= au_len && au[i] == 0u && au[i + 1u] == 0u && au[i + 2u] == 0u && au[i + 3u] == 1u) {
            sc_off = i;
            sc_len = 4u;
        } else if (au[i] == 0u && au[i + 1u] == 0u && au[i + 2u] == 1u) {
            sc_off = i;
            sc_len = 3u;
        } else {
            i++;
            continue;
        }

        nal_start = sc_off + sc_len;
        if (nal_start >= au_len) break;

        /* Find end of this NALU (start of next 00 00 01 or 00 00 00 01, or au_len) */
        nal_end = nal_start + 1u;
        while (nal_end + 2u < au_len) {
            if (au[nal_end] == 0u && au[nal_end + 1u] == 0u &&
                (au[nal_end + 2u] == 1u || (nal_end + 3u < au_len && au[nal_end + 2u] == 0u && au[nal_end + 3u] == 1u))) {
                break;
            }
            nal_end++;
        }
        if (nal_end + 2u >= au_len) nal_end = au_len;

        nal_hdr = au[nal_start];
        nal_type = (uint8_t)(nal_hdr & 0x1Fu);
        res->nals_seen++;

        if (nal_type == XRING_H264_NAL_SPS && nal_end > nal_start + 1u) {
            struct XringH264Sps tmp_sps;
            if (xring_h264_parse_sps(au + nal_start + 1u, nal_end - (nal_start + 1u),
                                     rbsp_scratch, XRING_H264_RBSP_SCRATCH_BYTES, &tmp_sps) == 0) {
                xring_h264_copy_bytes_freestanding(&sps_table[tmp_sps.sps_id], &tmp_sps, sizeof(tmp_sps));
                res->sps_updated++;
            }
        } else if (nal_type == XRING_H264_NAL_PPS && nal_end > nal_start + 1u) {
            struct XringH264Pps tmp_pps;
            if (xring_h264_parse_pps(au + nal_start + 1u, nal_end - (nal_start + 1u),
                                     sps_table, rbsp_scratch, XRING_H264_RBSP_SCRATCH_BYTES, &tmp_pps) == 0) {
                xring_h264_copy_bytes_freestanding(&pps_table[tmp_pps.pps_id], &tmp_pps, sizeof(tmp_pps));
                res->pps_updated++;
            }
        } else if ((nal_type == XRING_H264_NAL_SLICE_NON_IDR || nal_type == XRING_H264_NAL_SLICE_IDR) &&
                   !res->has_vcl_slice && nal_end > nal_start + 1u) {
            res->has_vcl_slice = true;
            res->slice_nal_hdr = nal_hdr;
            res->slice_sc_offset = sc_off;
            res->slice_payload_offset = nal_start + 1u;
            res->slice_payload_len = nal_end - (nal_start + 1u);
            res->vcl_stream_len = au_len - sc_off;
        }

        i = nal_end;
    }

    return res->has_vcl_slice ? 0 : -2;
}

/* ============================================================================
 * 9. Safe Monotonic Duration Helper (Fixes v1.4 Mode 6 dt_us Counter Wrap)
 * ============================================================================ */

static inline uint32_t xring_vcodec_safe_dt_us(uint64_t t0,
                                               uint64_t t1,
                                               uint64_t freq_hz,
                                               uint32_t fallback_us)
{
    uint64_t delta;
    if (freq_hz == 0u || t1 < t0) {
        return fallback_us;
    }
    delta = t1 - t0;
    /* Guard against cross-core skew / bogus huge delta (> 60s) or 64-bit mul overflow */
    if (delta > (freq_hz * 60ULL) || delta > (0xFFFFFFFFFFFFFFFFULL / 1000000ULL)) {
        return fallback_us;
    }
    return (uint32_t)((delta * 1000000ULL) / freq_hz);
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_VDEC_H264_CORE_H */
