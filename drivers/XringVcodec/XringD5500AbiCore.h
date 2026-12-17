/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringD5500AbiCore.h — Clean-room freestanding AppleD5500UserClient ABI &
 * H.264 Access-Unit framing core for iPadOS 27.0.1 (24A446) H264H8.videodecoder.
 *
 * All struct sizes, selector numbers, and field offsets verified directly
 * against 24A446 /System/Library/VideoDecoders/H264H8.videodecoder (0x2bd61a000).
 *
 * Pure freestanding C11/C++17 (no libc, no floating-point, no heap, no UB).
 */
#ifndef XRING_D5500_ABI_CORE_H
#define XRING_D5500_ABI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Binary-Verified 24A446 AppleD5500UserClient Selectors & Sizes
 * ============================================================================ */

#define XRING_D5500_SEL_CREATE_DECODER         0u
#define XRING_D5500_SEL_DESTROY_DECODER        1u
#define XRING_D5500_SEL_DECODE_FRAME           2u
#define XRING_D5500_SEL_MAP_PIXEL_BUFFER       3u
#define XRING_D5500_SEL_UNMAP_PIXEL_BUFFER     4u
#define XRING_D5500_SEL_SET_CRYPT_SESSION      5u
#define XRING_D5500_SEL_RESERVED_6             6u
#define XRING_D5500_SEL_SET_CALLBACK_ASYNC     7u
#define XRING_D5500_SEL_COUNT                  8u

#define XRING_D5500_CREATE_IN_SIZE             0x110u /* 272 B */
#define XRING_D5500_CREATE_OUT_SIZE            0x48u  /*  72 B */
#define XRING_D5500_DESTROY_IN_SIZE            0x04u  /*   4 B */
#define XRING_D5500_DESTROY_OUT_SIZE           0x84u  /* 132 B */
#define XRING_D5500_DECODE_IN_SIZE             0x858u /* 2136 B */
#define XRING_D5500_DECODE_OUT_SIZE            0x410u /* 1040 B */
#define XRING_D5500_RESULT_REC_SIZE            0x410u /* 1040 B */
#define XRING_D5500_MAP_IN_SIZE                0x08u  /*   8 B */
#define XRING_D5500_UNMAP_IN_SIZE              0x04u  /*   4 B */
#define XRING_D5500_CRYPT_IN_SIZE              0x18u  /*  24 B */
#define XRING_D5500_CALLBACK_IN_SIZE           0x10u  /*  16 B */
#define XRING_D5500_STATUS_OUT_SIZE            0x04u  /*   4 B */

#define XRING_D5500_CODEC_H264                 2u
#define XRING_D5500_CODEC_HEVC                 3u
#define XRING_D5500_MAX_WIDTH                  3840u
#define XRING_D5500_MAX_HEIGHT                 2176u

/* 24A446 IOSurface 4CCs (8-bit NV12 & 10-bit MSB-aligned P010LE) */
#define XRING_D5500_FOURCC_420V                0x34323076u /* '420v' 8-bit video range */
#define XRING_D5500_FOURCC_420F                0x34323066u /* '420f' 8-bit full range */
#define XRING_D5500_FOURCC_X420                0x78343230u /* 'x420' 10-bit P010LE video range */
#define XRING_D5500_FOURCC_XF20                0x78663230u /* 'xf20' 10-bit P010LE full range */
#define XRING_D5500_FOURCC_P420                0x70343230u /* 'p420' 10-bit P010LE video alt */
#define XRING_D5500_FOURCC_PF20                0x70663230u /* 'pf20' 10-bit P010LE full alt */
#define XRING_D5500_MIN_WIDTH                  16u
#define XRING_D5500_MIN_HEIGHT                 16u
#define XRING_D5500_DEFAULT_DPB_SIZE           16u
#define XRING_D5500_DEFAULT_MAX_IN_FLIGHT      4u
#define XRING_D5500_DEFAULT_RESULT_SLOTS       62u /* 62 * 0x410 = 0xFA60 <= 0x10000 */
#define XRING_D5500_RING_BUF_INDEX             0x80u
#define XRING_D5500_INVALID_BUF_INDEX          0xFFFFFFFFu
#define XRING_D5500_MAX_NALS_PER_FRAME         256u
#define XRING_D5500_MAX_RELEASED_TOKENS        64u
#define XRING_D5500_RING_ALLOC_PAD             0x10u

/* Binary-verified 24A446 H264H8.videodecoder CreateOut.info_words[] indices
 * (copied to H264:[x19,#6464..6515] / HEVC:[x19,#5680..5731] via GetProperty(10)) */
#define XRING_D5500_INFO_CODED_W_MBS           0u  /* +0x10: (coded_w + 15) / 16 -> H264H8 lsl #4 */
#define XRING_D5500_INFO_CODED_H_MBS           1u  /* +0x14: (coded_h + 15) / 16 -> H264H8 lsl #4 */
#define XRING_D5500_INFO_FULL_RANGE            7u  /* +0x2C: 0='420v'/'x420', 1='420f'/'xf20' */
#define XRING_D5500_INFO_CHROMA_FORMAT_IDC     8u  /* +0x30: 1=4:2:0 (0 selects 'L008') */
#define XRING_D5500_INFO_BIT_DEPTH_LUMA_M8     9u  /* +0x34: 0=8-bit, 2=10-bit */
#define XRING_D5500_INFO_BIT_DEPTH_CHROMA_M8   10u /* +0x38: 0=8-bit, 2=10-bit (must equal luma) */
#define XRING_D5500_INFO_DISPLAY_WIDTH         11u /* +0x3C: visible display width in pixels */
#define XRING_D5500_INFO_DISPLAY_HEIGHT        12u /* +0x40: visible display height in pixels */

/* Selector 0: CreateDecoder input (0x110 bytes, base sp+0x60 @ 0x2bd632154..0x2bd6321d8) */
struct XringD5500CreateIn {
    uint32_t width;              /* +0x00: coded/display width (w2) */
    uint32_t height;             /* +0x04: height_aligned16 (w3) */
    uint32_t extradata_packed;   /* +0x08: low24=extradata_len @ ring+0, high8=naluLenSize (w5) */
    uint32_t nalu_length_size;   /* +0x0C: NALU length prefix bytes (1/2/4) ([x19,#3596]) */
    uint8_t  codec;              /* +0x10: 2=H.264, 3=HEVC (w1) */
    uint8_t  profile_flag;       /* +0x11: [x0,#3152] */
    uint8_t  pad12[2];           /* +0x12 */
    uint32_t flags_14;           /* +0x14: [x0,#3156] */
    uint32_t flags_18;           /* +0x18: [x0,#3224] */
    uint32_t crypt_present;      /* +0x1C: 1 if encrypted ([sp,#124]) */
    uint32_t crypt_info;         /* +0x20: [x19,#3408] */
    uint32_t ring_mode_flag;     /* +0x24: [sp,#132] */
    uint8_t  reserved_28[0x78];  /* +0x28..0x9F */
    uint32_t ring_surface_id;    /* +0xA0: IOSurfaceID of bitstream+result ring ([x0,#3104] -> [sp,#256]) */
    uint8_t  reserved_a4[0x6C];  /* +0xA4..0x10F (incl. crypto params @ +0xA8..+0x10F) */
};

/* Selector 0: CreateDecoder output (0x48 bytes, base sp+0x10 @ 0x2bd632214..0x2bd632260) */
struct XringD5500CreateOut {
    uint32_t dpb_size;           /* +0x00: read @ 0x2bd632240 -> [x19,#2144]; pool=min(dpb,17)+3 */
    uint32_t status;             /* +0x04: 0 on success */
    uint32_t max_in_flight;      /* +0x08: read @ 0x2bd632214 -> [x19,#3032] */
    uint32_t capabilities;       /* +0x0C */
    uint32_t info_words[14];     /* +0x10..0x47: metadata copied to [x19,#3168..3216] */
};

/* Selector 1: DestroyDecoder input (0x04 bytes, one session per UserClient connection) */
struct XringD5500DestroyIn {
    uint32_t flags;              /* +0x00 */
};

/* Selector 1: DestroyDecoder output (0x84 bytes, base sp+0x10 @ 0x2bd6322f0) */
struct XringD5500DestroyOut {
    uint16_t status;             /* +0x00 */
    uint16_t released_count;     /* +0x02: read @ 0x2bd6322f0 */
    uint16_t released_buf_indices[XRING_D5500_MAX_RELEASED_TOKENS]; /* +0x04..0x83 */
};

/* Selector 2: DecodeFrameInternal input (0x858 bytes, base sp+0x470 @ 0x2bd6323a4..0x2bd6324f8) */
struct XringD5500DecodeIn {
    uint32_t bitstream_size;     /* +0x00: bytes of bitstream in ring (w24=x2 -> [sp,#1136]) */
    uint32_t frame_num;          /* +0x04: monotonic frame number (w19=x3 -> [sp,#1140]) */
    uint32_t output_buf_index;   /* +0x08: pool buffer_index 0..N-1 from Sel 3 (w23=x4 -> [sp,#1144]) */
    uint32_t aux_buf_index;      /* +0x0C: aux buffer_index or 0xFFFFFFFF unused (w22=x5 -> [sp,#1148]) */
    uint32_t ring_offset;        /* +0x10: start byte offset in ring IOSurface ([sp,#1152]) */
    uint32_t result_ring_offset; /* +0x14: base offset of 0x410-byte result ring ([sp,#1156]) */
    uint32_t extra_field_1;      /* +0x18: [x20,#3348] -> [sp,#1160] */
    uint8_t  flags0;             /* +0x1C: [x20,#3224] -> [sp,#1164] */
    uint8_t  flags1;             /* +0x1D */
    uint8_t  flags2;             /* +0x1E: [x20,#3356] -> [sp,#1166] */
    uint8_t  pad1f;              /* +0x1F */
    uint64_t timestamp_or_tag;   /* +0x20: [x20,#3360] -> [sp,#1168] */
    uint8_t  flags3;             /* +0x28: [x20,#2116] -> [sp,#1176] */
    uint8_t  pad29[3];           /* +0x29 */
    uint32_t extra_field_2;      /* +0x2C: [x20,#3344] -> [sp,#1180] */
    uint64_t a30;                /* +0x30: [x20,#3600] -> [sp,#1184] */
    uint64_t a38;                /* +0x38: [x20,#3608] -> [sp,#1192] */
    uint32_t nal_offsets[XRING_D5500_MAX_NALS_PER_FRAME]; /* +0x40..0x43F */
    uint32_t nal_sizes[XRING_D5500_MAX_NALS_PER_FRAME];   /* +0x440..0x83F */
    uint32_t nal_count;          /* +0x840: [sp,#3248] */
    uint8_t  reserved_844[12];   /* +0x844..0x84F */
    uint8_t  drop_output_flag;   /* +0x850: if non-zero, H264H8 skips FrameDeliver ([sp,#3264]) */
    uint8_t  reserved_851[3];    /* +0x851..0x853 */
    uint32_t extra_tail;         /* +0x854: [sp,#3268] */
};

/* Selector 2 sync out AND async ring result record (0x410 bytes, base sp+0x80 @ 0x2bd625eb0..0x2bd625fb0) */
struct XringD5500ResultRec {
    uint32_t reserved_00;        /* +0x00 */
    uint16_t flags;              /* +0x04 */
    uint16_t released_count;     /* +0x06: H264H8 @ 0x2bd625f24 ([sp,#134]) */
    uint16_t released_buf_indices[XRING_D5500_MAX_RELEASED_TOKENS]; /* +0x08..0x87 */
    uint32_t decode_err;         /* +0x88: H264H8 @ 0x2bd632508 / 0x2bd625eb0 ([sp,#264]) */
    uint32_t decrypt_err;        /* +0x8C: H264H8 @ 0x2bd632528 / 0x2bd625ee8 ([sp,#268]) */
    uint32_t frame_num;          /* +0x90 */
    uint32_t display_buf_index;  /* +0x94: H264H8 @ 0x2bd625f70 ([sp,#276]) -> FrameDeliver pool token */
    uint32_t output_flags;       /* +0x98 */
    uint32_t ring_release_offset;/* +0x9C: H264H8 @ 0x2bd625f74 ([sp,#284]) -> RingRelease ptr */
    uint32_t ring_release_size;  /* +0xA0: H264H8 @ 0x2bd625f68 ([sp,#288], +0x10 -> RingRelease len) */
    uint32_t reserved_a4;        /* +0xA4 */
    uint8_t  stats[0x360];       /* +0xA8..0x407: copied to [x19,#0x878] */
    uint32_t tail_pad[2];        /* +0x408..0x40F */
};

/* Selector 3: MapPixelBuffer input (0x08 bytes, 0x2bd6325ac: stp w1, w2, [sp,#24]) */
struct XringD5500MapIn {
    uint32_t buffer_index;       /* +0x00: pool index 0..N-1, or 0x80 for ring IOSurface */
    uint32_t surface_id;         /* +0x04: IOSurfaceID to map into buffer_index */
};

/* Selector 4: UnmapPixelBuffer input (0x04 bytes, 0x2bd632628: str w1, [sp,#24]) */
struct XringD5500UnmapIn {
    uint32_t buffer_index;       /* +0x00: pool index 0..N-1 (or 0x80) to unmap */
};

/* Selector 5: SetCryptSession input (0x18 bytes) */
struct XringD5500CryptIn {
    uint32_t session_flags;      /* +0x00 */
    uint32_t crypt_type;         /* +0x04 */
    uint64_t key_id;             /* +0x08 */
    uint64_t flags;              /* +0x10 */
};

/* Selector 7: SetCallback async input (0x10 bytes) */
struct XringD5500CallbackIn {
    uint64_t callback_fn;        /* +0x00 */
    uint64_t refcon;             /* +0x08 */
};

/* Generic 4-byte status output (Selectors 3, 4, 5, 7) */
struct XringD5500StatusOut {
    uint32_t status;             /* +0x00 */
};

/* Compile-time ABI exactness assertions (verified against 24A446 H264H8.videodecoder) */
#ifdef __cplusplus
static_assert(sizeof(struct XringD5500CreateIn)   == XRING_D5500_CREATE_IN_SIZE,   "CreateIn size");
static_assert(sizeof(struct XringD5500CreateOut)  == XRING_D5500_CREATE_OUT_SIZE,  "CreateOut size");
static_assert(sizeof(struct XringD5500DestroyIn)  == XRING_D5500_DESTROY_IN_SIZE,  "DestroyIn size");
static_assert(sizeof(struct XringD5500DestroyOut) == XRING_D5500_DESTROY_OUT_SIZE, "DestroyOut size");
static_assert(sizeof(struct XringD5500DecodeIn)   == XRING_D5500_DECODE_IN_SIZE,   "DecodeIn size");
static_assert(sizeof(struct XringD5500ResultRec)  == XRING_D5500_RESULT_REC_SIZE,  "ResultRec size");
static_assert(sizeof(struct XringD5500MapIn)      == XRING_D5500_MAP_IN_SIZE,      "MapIn size");
static_assert(sizeof(struct XringD5500UnmapIn)    == XRING_D5500_UNMAP_IN_SIZE,    "UnmapIn size");
static_assert(sizeof(struct XringD5500CryptIn)    == XRING_D5500_CRYPT_IN_SIZE,    "CryptIn size");
static_assert(sizeof(struct XringD5500CallbackIn) == XRING_D5500_CALLBACK_IN_SIZE, "CallbackIn size");
static_assert(sizeof(struct XringD5500StatusOut)  == XRING_D5500_STATUS_OUT_SIZE,  "StatusOut size");
static_assert(offsetof(struct XringD5500CreateIn, extradata_packed) == 0x08u, "CreateIn extradata_packed");
static_assert(offsetof(struct XringD5500CreateIn, nalu_length_size) == 0x0Cu, "CreateIn nalu_length_size");
static_assert(offsetof(struct XringD5500CreateIn, codec) == 0x10u, "CreateIn codec");
static_assert(offsetof(struct XringD5500CreateIn, ring_surface_id) == 0xA0u, "CreateIn ring_surface_id");
static_assert(offsetof(struct XringD5500CreateOut, dpb_size) == 0x00u, "CreateOut dpb_size");
static_assert(offsetof(struct XringD5500CreateOut, max_in_flight) == 0x08u, "CreateOut max_in_flight");
static_assert(offsetof(struct XringD5500DestroyOut, released_count) == 0x02u, "DestroyOut released_count");
static_assert(offsetof(struct XringD5500DecodeIn, bitstream_size) == 0x00u, "DecodeIn bitstream_size");
static_assert(offsetof(struct XringD5500DecodeIn, frame_num) == 0x04u, "DecodeIn frame_num");
static_assert(offsetof(struct XringD5500DecodeIn, output_buf_index) == 0x08u, "DecodeIn output_buf_index");
static_assert(offsetof(struct XringD5500DecodeIn, aux_buf_index) == 0x0Cu, "DecodeIn aux_buf_index");
static_assert(offsetof(struct XringD5500DecodeIn, ring_offset) == 0x10u, "DecodeIn ring_offset");
static_assert(offsetof(struct XringD5500DecodeIn, result_ring_offset) == 0x14u, "DecodeIn result_ring_offset");
static_assert(offsetof(struct XringD5500DecodeIn, nal_offsets) == 0x40u, "DecodeIn nal_offsets");
static_assert(offsetof(struct XringD5500DecodeIn, nal_sizes) == 0x440u, "DecodeIn nal_sizes");
static_assert(offsetof(struct XringD5500DecodeIn, nal_count) == 0x840u, "DecodeIn nal_count");
static_assert(offsetof(struct XringD5500DecodeIn, drop_output_flag) == 0x850u, "DecodeIn drop_output_flag");
static_assert(offsetof(struct XringD5500MapIn, buffer_index) == 0x00u, "MapIn buffer_index");
static_assert(offsetof(struct XringD5500MapIn, surface_id) == 0x04u, "MapIn surface_id");
static_assert(offsetof(struct XringD5500ResultRec, released_count) == 0x06u, "ResultRec released_count");
static_assert(offsetof(struct XringD5500ResultRec, decode_err) == 0x88u, "ResultRec decode_err");
static_assert(offsetof(struct XringD5500ResultRec, decrypt_err) == 0x8Cu, "ResultRec decrypt_err");
static_assert(offsetof(struct XringD5500ResultRec, display_buf_index) == 0x94u, "ResultRec display_buf_index");
static_assert(offsetof(struct XringD5500ResultRec, ring_release_offset) == 0x9Cu, "ResultRec ring_release_offset");
static_assert(offsetof(struct XringD5500ResultRec, ring_release_size) == 0xA0u, "ResultRec ring_release_size");
static_assert(offsetof(struct XringD5500ResultRec, stats) == 0xA8u, "ResultRec stats");
#else
_Static_assert(sizeof(struct XringD5500CreateIn)   == XRING_D5500_CREATE_IN_SIZE,   "CreateIn size");
_Static_assert(sizeof(struct XringD5500CreateOut)  == XRING_D5500_CREATE_OUT_SIZE,  "CreateOut size");
_Static_assert(sizeof(struct XringD5500DestroyIn)  == XRING_D5500_DESTROY_IN_SIZE,  "DestroyIn size");
_Static_assert(sizeof(struct XringD5500DestroyOut) == XRING_D5500_DESTROY_OUT_SIZE, "DestroyOut size");
_Static_assert(sizeof(struct XringD5500DecodeIn)   == XRING_D5500_DECODE_IN_SIZE,   "DecodeIn size");
_Static_assert(sizeof(struct XringD5500ResultRec)  == XRING_D5500_RESULT_REC_SIZE,  "ResultRec size");
_Static_assert(sizeof(struct XringD5500MapIn)      == XRING_D5500_MAP_IN_SIZE,      "MapIn size");
_Static_assert(sizeof(struct XringD5500UnmapIn)    == XRING_D5500_UNMAP_IN_SIZE,    "UnmapIn size");
_Static_assert(sizeof(struct XringD5500CryptIn)    == XRING_D5500_CRYPT_IN_SIZE,    "CryptIn size");
_Static_assert(sizeof(struct XringD5500CallbackIn) == XRING_D5500_CALLBACK_IN_SIZE, "CallbackIn size");
_Static_assert(sizeof(struct XringD5500StatusOut)  == XRING_D5500_STATUS_OUT_SIZE,  "StatusOut size");
_Static_assert(offsetof(struct XringD5500CreateIn, extradata_packed) == 0x08u, "CreateIn extradata_packed");
_Static_assert(offsetof(struct XringD5500CreateIn, nalu_length_size) == 0x0Cu, "CreateIn nalu_length_size");
_Static_assert(offsetof(struct XringD5500CreateIn, codec) == 0x10u, "CreateIn codec");
_Static_assert(offsetof(struct XringD5500CreateIn, ring_surface_id) == 0xA0u, "CreateIn ring_surface_id");
_Static_assert(offsetof(struct XringD5500CreateOut, dpb_size) == 0x00u, "CreateOut dpb_size");
_Static_assert(offsetof(struct XringD5500CreateOut, max_in_flight) == 0x08u, "CreateOut max_in_flight");
_Static_assert(offsetof(struct XringD5500DestroyOut, released_count) == 0x02u, "DestroyOut released_count");
_Static_assert(offsetof(struct XringD5500DecodeIn, bitstream_size) == 0x00u, "DecodeIn bitstream_size");
_Static_assert(offsetof(struct XringD5500DecodeIn, frame_num) == 0x04u, "DecodeIn frame_num");
_Static_assert(offsetof(struct XringD5500DecodeIn, output_buf_index) == 0x08u, "DecodeIn output_buf_index");
_Static_assert(offsetof(struct XringD5500DecodeIn, aux_buf_index) == 0x0Cu, "DecodeIn aux_buf_index");
_Static_assert(offsetof(struct XringD5500DecodeIn, ring_offset) == 0x10u, "DecodeIn ring_offset");
_Static_assert(offsetof(struct XringD5500DecodeIn, result_ring_offset) == 0x14u, "DecodeIn result_ring_offset");
_Static_assert(offsetof(struct XringD5500DecodeIn, nal_offsets) == 0x40u, "DecodeIn nal_offsets");
_Static_assert(offsetof(struct XringD5500DecodeIn, nal_sizes) == 0x440u, "DecodeIn nal_sizes");
_Static_assert(offsetof(struct XringD5500DecodeIn, nal_count) == 0x840u, "DecodeIn nal_count");
_Static_assert(offsetof(struct XringD5500DecodeIn, drop_output_flag) == 0x850u, "DecodeIn drop_output_flag");
_Static_assert(offsetof(struct XringD5500MapIn, buffer_index) == 0x00u, "MapIn buffer_index");
_Static_assert(offsetof(struct XringD5500MapIn, surface_id) == 0x04u, "MapIn surface_id");
_Static_assert(offsetof(struct XringD5500ResultRec, released_count) == 0x06u, "ResultRec released_count");
_Static_assert(offsetof(struct XringD5500ResultRec, decode_err) == 0x88u, "ResultRec decode_err");
_Static_assert(offsetof(struct XringD5500ResultRec, decrypt_err) == 0x8Cu, "ResultRec decrypt_err");
_Static_assert(offsetof(struct XringD5500ResultRec, display_buf_index) == 0x94u, "ResultRec display_buf_index");
_Static_assert(offsetof(struct XringD5500ResultRec, ring_release_offset) == 0x9Cu, "ResultRec ring_release_offset");
_Static_assert(offsetof(struct XringD5500ResultRec, ring_release_size) == 0xA0u, "ResultRec ring_release_size");
_Static_assert(offsetof(struct XringD5500ResultRec, stats) == 0xA8u, "ResultRec stats");
#endif

/* ============================================================================
 * 2. Freestanding Helpers (Zero Libc Dependencies)
 * ============================================================================ */

static inline void xring_d5500_memzero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    size_t i;
    for (i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static inline void xring_d5500_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

/* ============================================================================
 * 3. Validation, Ring Copy, and Result Record Builders
 * ============================================================================ */

static inline int xring_d5500_validate_create(const struct XringD5500CreateIn *in)
{
    if (!in) return -1;
    if (in->width < XRING_D5500_MIN_WIDTH || in->width > XRING_D5500_MAX_WIDTH) return -2;
    if (in->height < XRING_D5500_MIN_HEIGHT || in->height > XRING_D5500_MAX_HEIGHT) return -3;
    /* Slice 2B/2C supports H.264 (codec=2) and HEVC Main/Main10 (codec=3; allow 0 for direct probe). */
    if (in->codec != 0u && in->codec != XRING_D5500_CODEC_H264 && in->codec != XRING_D5500_CODEC_HEVC) {
        return -4;
    }
    return 0;
}

/* Safe boot-default policy (wave3.0 / vcodec@2.6):
 *   - QEMU (is_qemu != 0): ALWAYS 0 (zero IOReg publication, zero MMIO).
 *   - Real silicon (is_qemu == 0): default-ON (1) when boot-arg `vcodec-d5500` is absent;
 *     explicit `vcodec-d5500=0` boot-arg disables it cleanly as an escape hatch. */
static inline uint32_t xring_d5500_boot_default_enable(bool has_boot_arg,
                                                       uint32_t boot_arg_val,
                                                       uint32_t is_qemu)
{
    if (is_qemu != 0u) return 0u;
    if (!has_boot_arg) return 1u;
    return (boot_arg_val != 0u) ? 1u : 0u;
}

static inline bool xring_d5500_fourcc_is_10bit_p010(uint32_t fourcc)
{
    /* 'x420'/'xf20' are 16-bit MSB-aligned P010LE (2B/px); 'p420'/'pf20' are Apple packed
     * 10-bit (5B/4px, 24A446 H264H8!0x2bd6273c8) and must NOT use 2B/px P010 copy. */
    return (fourcc == XRING_D5500_FOURCC_X420 ||
            fourcc == XRING_D5500_FOURCC_XF20);
}

static inline bool xring_d5500_fourcc_is_10bit_packed(uint32_t fourcc)
{
    return (fourcc == XRING_D5500_FOURCC_P420 ||
            fourcc == XRING_D5500_FOURCC_PF20);
}

static inline uint32_t xring_d5500_create_extradata_len(const struct XringD5500CreateIn *in)
{
    return in ? (in->extradata_packed & 0x00FFFFFFu) : 0u;
}

static inline uint8_t xring_d5500_create_nalu_len_size(const struct XringD5500CreateIn *in)
{
    uint32_t n;
    if (!in) return 4u;
    n = in->nalu_length_size;
    if (n == 1u || n == 2u || n == 4u) return (uint8_t)n;
    n = (in->extradata_packed >> 24) & 0xFFu;
    if (n == 1u || n == 2u || n == 4u) return (uint8_t)n;
    return 4u;
}

static inline void xring_d5500_fill_create_out_info(struct XringD5500CreateOut *out,
                                                    uint32_t dpb_size,
                                                    uint32_t max_in_flight,
                                                    uint32_t coded_w,
                                                    uint32_t coded_h,
                                                    uint32_t display_w,
                                                    uint32_t display_h,
                                                    uint32_t chroma_format_idc,
                                                    uint32_t bit_depth_luma_minus8,
                                                    uint32_t bit_depth_chroma_minus8,
                                                    uint32_t full_range_flag)
{
    uint32_t bdl, bdc;
    if (!out) return;
    xring_d5500_memzero(out, sizeof(*out));
    out->dpb_size = (dpb_size != 0u) ? dpb_size : XRING_D5500_DEFAULT_DPB_SIZE;
    out->status = 0u;
    out->max_in_flight = (max_in_flight != 0u) ? max_in_flight : XRING_D5500_DEFAULT_MAX_IN_FLIGHT;
    out->capabilities = 0x00000003u; /* bit0=H.264, bit1=HEVC Main/Main10 clear decode */
    if (coded_w == 0u) coded_w = display_w;
    if (coded_h == 0u) coded_h = display_h;
    if (display_w == 0u) display_w = coded_w;
    if (display_h == 0u) display_h = coded_h;
    bdl = (bit_depth_luma_minus8 == 2u) ? 2u : 0u;
    bdc = (bit_depth_chroma_minus8 == 2u) ? 2u : bdl;
    if (bdc != bdl) bdc = bdl;
    out->info_words[XRING_D5500_INFO_CODED_W_MBS] = (coded_w + 15u) >> 4;
    out->info_words[XRING_D5500_INFO_CODED_H_MBS] = (coded_h + 15u) >> 4;
    out->info_words[XRING_D5500_INFO_FULL_RANGE] = (full_range_flag != 0u) ? 1u : 0u;
    out->info_words[XRING_D5500_INFO_CHROMA_FORMAT_IDC] = (chroma_format_idc != 0u) ? chroma_format_idc : 1u;
    out->info_words[XRING_D5500_INFO_BIT_DEPTH_LUMA_M8] = bdl;
    out->info_words[XRING_D5500_INFO_BIT_DEPTH_CHROMA_M8] = bdc;
    out->info_words[XRING_D5500_INFO_DISPLAY_WIDTH] = display_w;
    out->info_words[XRING_D5500_INFO_DISPLAY_HEIGHT] = display_h;
}

static inline void xring_d5500_fill_create_out(struct XringD5500CreateOut *out,
                                               uint32_t dpb_size,
                                               uint32_t max_in_flight)
{
    if (!out) return;
    xring_d5500_memzero(out, sizeof(*out));
    out->dpb_size = (dpb_size != 0u) ? dpb_size : XRING_D5500_DEFAULT_DPB_SIZE;
    out->status = 0u;
    out->max_in_flight = (max_in_flight != 0u) ? max_in_flight : XRING_D5500_DEFAULT_MAX_IN_FLIGHT;
    out->capabilities = 0x00000003u; /* bit0=H.264, bit1=HEVC Main/Main10 clear decode */
}

static inline void xring_d5500_fill_result_rec(struct XringD5500ResultRec *rec,
                                               uint32_t frame_num,
                                               uint32_t display_buf_index,
                                               uint32_t ring_offset,
                                               uint32_t bitstream_size,
                                               uint32_t decode_err,
                                               uint32_t decrypt_err)
{
    if (!rec) return;
    xring_d5500_memzero(rec, sizeof(*rec));
    rec->reserved_00 = 0u;
    rec->flags = 0u;
    rec->released_count = 0u;
    rec->decode_err = decode_err;
    rec->decrypt_err = decrypt_err;
    rec->frame_num = frame_num;
    rec->display_buf_index = display_buf_index;
    rec->output_flags = 0u;
    rec->ring_release_offset = ring_offset;
    rec->ring_release_size = bitstream_size;
}

/* Append a pool buffer token to async ResultRec.released_buf_indices[] so H264H8's
 * BufferPool (which initializes slot refCount += 2 in getBuffer) drops 2 -> 1 in
 * DecodeFrameResponse and 1 -> 0 in FrameDeliver without exhausting the pool. */
static inline void xring_d5500_result_rec_add_release(struct XringD5500ResultRec *rec,
                                                      uint32_t buf_index)
{
    if (!rec || buf_index >= 0xFFFFu) return;
    if (rec->released_count >= XRING_D5500_MAX_RELEASED_TOKENS) return;
    rec->released_buf_indices[rec->released_count] = (uint16_t)buf_index;
    rec->released_count++;
}

/* Build an async ResultRec matching 24A446 H264H8!0x2bd625940 BufferPool refCount contract:
 *   - decode_err == 0: DecodeFrameResponse releases released_buf_indices[] (2 -> 1) and
 *     AppleD5500DisplayCallback releases display_buf_index once (1 -> 0).
 *   - decode_err != 0: AppleD5500DisplayCallback (0x2bd625c7c + 0x2bd625cc4 "releasing again!")
 *     releases display_buf_index TWICE (2 -> 1 -> 0); omit it from released_buf_indices[]
 *     to prevent a 3rd release / refCount underflow. */
static inline void xring_d5500_build_async_result_rec(struct XringD5500ResultRec *rec,
                                                      uint32_t frame_num,
                                                      uint32_t display_buf_index,
                                                      uint32_t ring_offset,
                                                      uint32_t bitstream_size,
                                                      uint32_t decode_err,
                                                      uint32_t decrypt_err)
{
    xring_d5500_fill_result_rec(rec, frame_num, display_buf_index,
                                ring_offset, bitstream_size, decode_err, decrypt_err);
    if (decode_err == 0u && display_buf_index != XRING_D5500_INVALID_BUF_INDEX) {
        xring_d5500_result_rec_add_release(rec, display_buf_index);
    }
}

/* Compute exact byte offset of async result slot in ring surface, with bounds check */
static inline int xring_d5500_result_slot_offset(uint32_t result_ring_offset,
                                                 uint32_t slot_index,
                                                 size_t ring_surface_size,
                                                 size_t *out_offset)
{
    uint64_t off;
    if (!out_offset) return -1;
    off = (uint64_t)result_ring_offset + (uint64_t)slot_index * (uint64_t)XRING_D5500_RESULT_REC_SIZE;
    if (off > (uint64_t)ring_surface_size ||
        (uint64_t)XRING_D5500_RESULT_REC_SIZE > ((uint64_t)ring_surface_size - off)) {
        return -2;
    }
    *out_offset = (size_t)off;
    return 0;
}

/* Copy `copy_len` bytes starting at `ring_offset` from `ring_base` (modulo `ring_data_size`). */
static inline int xring_d5500_ring_copy(const uint8_t *ring_base,
                                        size_t ring_data_size,
                                        uint32_t ring_offset,
                                        uint32_t copy_len,
                                        uint8_t *dst,
                                        size_t dst_cap)
{
    size_t first;
    if (!ring_base || !dst || ring_data_size == 0u) return -1;
    if (copy_len == 0u || (size_t)copy_len > dst_cap || (size_t)copy_len > ring_data_size) return -2;
    if ((size_t)ring_offset >= ring_data_size) return -3;

    first = ring_data_size - (size_t)ring_offset;
    if (first >= (size_t)copy_len) {
        xring_d5500_memcpy(dst, ring_base + ring_offset, (size_t)copy_len);
    } else {
        xring_d5500_memcpy(dst, ring_base + ring_offset, first);
        xring_d5500_memcpy(dst + first, ring_base, (size_t)copy_len - first);
    }
    return 0;
}

/* ============================================================================
 * 4. avcC Extradata Parser & Universal H.264 Access-Unit Annex-B Normalizer
 * ============================================================================ */

struct XringD5500AvccInfo {
    uint8_t  nal_length_size;    /* 1, 2, or 4 */
    uint8_t  profile_idc;
    uint8_t  level_idc;
    uint8_t  sps_count;
    uint8_t  pps_count;
    uint32_t annexb_len;         /* total Annex-B SPS+PPS bytes written */
};

/* Parse ISO/IEC 14496-15 avcC into Annex-B (00 00 00 01 <NAL>) parameter sets */
static inline int xring_d5500_parse_avcc(const uint8_t *avcc,
                                         size_t avcc_len,
                                         uint8_t *out_annexb,
                                         size_t out_cap,
                                         struct XringD5500AvccInfo *info)
{
    size_t pos = 0u;
    size_t wpos = 0u;
    uint8_t n_sps, n_pps, i;

    if (!avcc || !out_annexb || !info || avcc_len < 7u) return -1;
    if (avcc[0] != 1u) return -2; /* configurationVersion must be 1 */

    xring_d5500_memzero(info, sizeof(*info));
    info->profile_idc = avcc[1];
    info->level_idc = avcc[3];
    info->nal_length_size = (uint8_t)((avcc[4] & 0x03u) + 1u);
    if (info->nal_length_size == 3u) return -3;

    n_sps = (uint8_t)(avcc[5] & 0x1Fu);
    pos = 6u;
    for (i = 0u; i < n_sps; ++i) {
        uint16_t nlen;
        if (pos + 2u > avcc_len) return -4;
        nlen = (uint16_t)(((uint16_t)avcc[pos] << 8) | (uint16_t)avcc[pos + 1u]);
        pos += 2u;
        if (nlen == 0u || pos + (size_t)nlen > avcc_len) return -5;
        if (wpos + 4u + (size_t)nlen > out_cap) return -6;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 1u;
        xring_d5500_memcpy(out_annexb + wpos, avcc + pos, (size_t)nlen);
        wpos += (size_t)nlen;
        pos += (size_t)nlen;
        info->sps_count++;
    }

    if (pos + 1u > avcc_len) return -7;
    n_pps = avcc[pos++];
    for (i = 0u; i < n_pps; ++i) {
        uint16_t nlen;
        if (pos + 2u > avcc_len) return -8;
        nlen = (uint16_t)(((uint16_t)avcc[pos] << 8) | (uint16_t)avcc[pos + 1u]);
        pos += 2u;
        if (nlen == 0u || pos + (size_t)nlen > avcc_len) return -9;
        if (wpos + 4u + (size_t)nlen > out_cap) return -10;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 0u;
        out_annexb[wpos++] = 1u;
        xring_d5500_memcpy(out_annexb + wpos, avcc + pos, (size_t)nlen);
        wpos += (size_t)nlen;
        pos += (size_t)nlen;
        info->pps_count++;
    }

    info->annexb_len = (uint32_t)wpos;
    return 0;
}

struct XringD5500HvccInfo {
    uint8_t  nal_length_size;    /* 1, 2, or 4 */
    uint8_t  profile_idc;
    uint8_t  level_idc;
    uint8_t  bit_depth_luma;     /* 8 or 10 */
    uint8_t  bit_depth_chroma;   /* 8 or 10 */
    uint8_t  vps_count;
    uint8_t  sps_count;
    uint8_t  pps_count;
    uint32_t annexb_len;         /* total Annex-B VPS+SPS+PPS bytes written */
};

/* Parse ISO/IEC 14496-15 hvcC into Annex-B (00 00 00 01 <NAL>) parameter sets */
static inline int xring_d5500_parse_hvcc(const uint8_t *hvcc,
                                         size_t hvcc_len,
                                         uint8_t *out_annexb,
                                         size_t out_cap,
                                         struct XringD5500HvccInfo *info)
{
    size_t pos = 0u;
    size_t wpos = 0u;
    uint8_t num_arrays, a;

    if (!hvcc || !out_annexb || !info || hvcc_len < 23u) return -1;
    if (hvcc[0] != 1u) return -2; /* configurationVersion must be 1 */

    xring_d5500_memzero(info, sizeof(*info));
    info->profile_idc      = (uint8_t)(hvcc[1] & 0x1Fu);
    info->level_idc        = hvcc[12];
    info->bit_depth_luma   = (uint8_t)((hvcc[17] & 0x07u) + 8u);
    info->bit_depth_chroma = (uint8_t)((hvcc[18] & 0x07u) + 8u);
    info->nal_length_size  = (uint8_t)((hvcc[21] & 0x03u) + 1u);
    if (info->nal_length_size == 3u) return -3;

    num_arrays = hvcc[22];
    pos = 23u;
    for (a = 0u; a < num_arrays; ++a) {
        uint8_t nal_type;
        uint16_t num_nalus, n;
        if (pos + 3u > hvcc_len) return -4;
        nal_type = (uint8_t)(hvcc[pos] & 0x3Fu);
        num_nalus = (uint16_t)(((uint16_t)hvcc[pos + 1u] << 8) | (uint16_t)hvcc[pos + 2u]);
        pos += 3u;
        for (n = 0u; n < num_nalus; ++n) {
            uint16_t nlen;
            if (pos + 2u > hvcc_len) return -5;
            nlen = (uint16_t)(((uint16_t)hvcc[pos] << 8) | (uint16_t)hvcc[pos + 1u]);
            pos += 2u;
            if (nlen < 2u || pos + (size_t)nlen > hvcc_len) return -6;
            if (wpos + 4u + (size_t)nlen > out_cap) return -7;
            out_annexb[wpos++] = 0u;
            out_annexb[wpos++] = 0u;
            out_annexb[wpos++] = 0u;
            out_annexb[wpos++] = 1u;
            xring_d5500_memcpy(out_annexb + wpos, hvcc + pos, (size_t)nlen);
            wpos += (size_t)nlen;
            pos += (size_t)nlen;
            if (nal_type == 32u) info->vps_count++;
            else if (nal_type == 33u) info->sps_count++;
            else if (nal_type == 34u) info->pps_count++;
        }
    }
    if (wpos == 0u) return -8;
    info->annexb_len = (uint32_t)wpos;
    return 0;
}

static inline bool xring_d5500_starts_with_annexb(const uint8_t *buf, size_t len)
{
    if (!buf || len < 3u) return false;
    if (buf[0] == 0u && buf[1] == 0u && buf[2] == 1u) return true;
    if (len >= 4u && buf[0] == 0u && buf[1] == 0u && buf[2] == 0u && buf[3] == 1u) return true;
    return false;
}

static inline uint32_t xring_d5500_read_be_len(const uint8_t *p, uint8_t len_bytes)
{
    if (len_bytes == 1u) return (uint32_t)p[0];
    if (len_bytes == 2u) return ((uint32_t)p[0] << 8) | (uint32_t)p[1];
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline int xring_d5500_try_normalize_avcc(const uint8_t *src,
                                                 size_t src_len,
                                                 uint8_t lb,
                                                 uint8_t *dst,
                                                 size_t dst_cap,
                                                 size_t *out_len)
{
    size_t pos = 0u;
    size_t wpos = 0u;
    uint32_t avcc_nals = 0u;

    /* Pass 1: Strict full-AU structural walk (exact byte sum + forbidden_zero_bit == 0) */
    while (pos < src_len) {
        uint32_t nlen;
        if (src_len - pos <= (size_t)lb) {
            return -1;
        }
        nlen = xring_d5500_read_be_len(src + pos, lb);
        pos += (size_t)lb;
        if (nlen == 0u || (uint64_t)nlen > (uint64_t)(src_len - pos)) {
            return -1;
        }
        /* ISO/IEC 14496-10 §7.3.1 & ISO/IEC 23008-2 §7.3.1.2: forbidden_zero_bit must be 0 */
        if ((src[pos] & 0x80u) != 0u) {
            return -1;
        }
        /* Guard 4-byte Annex-B start code 00 00 00 01 <hdr> against nlen==1 misparse
         * (only 1-byte H.264 EOSEQ=10 / EOSTREAM=11 are valid 1-byte NALUs). */
        if (lb == 4u && nlen == 1u) {
            uint8_t h264_nt = (uint8_t)(src[pos] & 0x1Fu);
            if (h264_nt != 10u && h264_nt != 11u) {
                return -1;
            }
        }
        pos += (size_t)nlen;
        avcc_nals++;
    }
    if (avcc_nals == 0u || pos != src_len) {
        return -1;
    }

    /* Pass 2: Emit clean 4-byte Annex-B (00 00 00 01 <NAL>) for every validated NALU */
    pos = 0u;
    while (pos < src_len) {
        uint32_t nlen = xring_d5500_read_be_len(src + pos, lb);
        pos += (size_t)lb;
        if (wpos + 4u + (size_t)nlen > dst_cap) {
            return -4;
        }
        dst[wpos++] = 0u;
        dst[wpos++] = 0u;
        dst[wpos++] = 0u;
        dst[wpos++] = 1u;
        xring_d5500_memcpy(dst + wpos, src + pos, (size_t)nlen);
        wpos += (size_t)nlen;
        pos += (size_t)nlen;
    }
    *out_len = wpos;
    return 0;
}

static inline int xring_d5500_try_normalize_annexb(const uint8_t *src,
                                                   size_t src_len,
                                                   uint8_t *dst,
                                                   size_t dst_cap,
                                                   size_t *out_len)
{
    size_t scan = 0u;
    while (scan < src_len && scan < 16u && src[scan] == 0u) {
        scan++;
    }
    if (scan >= 2u && scan < src_len && src[scan] == 1u) {
        if (src_len > dst_cap) {
            return -4;
        }
        xring_d5500_memcpy(dst, src, src_len);
        *out_len = src_len;
        return 0;
    }
    return -1;
}

/*
 * Normalize any H.264 or HEVC Access Unit (explicit nal_offsets/nal_sizes,
 * length-prefixed AVCC/HVCC, or Annex-B) into clean Annex-B (00 00 00 01 <NAL>).
 *
 * CRITICAL ORDERING (vcodec@2.5): When avcc_len_bytes is 1/2/4, strict AVCC/HVCC
 * validation MUST precede Annex-B detection because any 4-byte BE NALU length in
 * [256..511] encodes as `00 00 01 XX`, which otherwise collides with the 3-byte
 * Annex-B start code `00 00 01`!
 *
 * Returns 0 on success and sets *out_len to total Annex-B bytes written.
 */
static inline int xring_d5500_normalize_au_to_annexb(const uint8_t *src,
                                                     size_t src_len,
                                                     const uint32_t *nal_offsets,
                                                     const uint32_t *nal_sizes,
                                                     uint32_t nal_count,
                                                     uint8_t avcc_len_bytes,
                                                     uint8_t *dst,
                                                     size_t dst_cap,
                                                     size_t *out_len)
{
    size_t wpos = 0u;
    if (!src || !dst || !out_len || src_len == 0u) return -1;
    *out_len = 0u;

    /* Path A: explicit NALU table from H264H8 DecodeFrameInternal (+0x40/+0x440/+0x840) */
    if (nal_count > 0u && nal_offsets != NULL && nal_sizes != NULL) {
        uint32_t i;
        if (nal_count > XRING_D5500_MAX_NALS_PER_FRAME) return -2;
        for (i = 0u; i < nal_count; ++i) {
            uint32_t noff = nal_offsets[i];
            uint32_t nsz = nal_sizes[i];
            const uint8_t *np;
            if (nsz == 0u) continue;
            if ((uint64_t)noff + (uint64_t)nsz > (uint64_t)src_len) return -3;
            np = src + noff;
            /* Check 4-byte AVCC/HVCC length prefix BEFORE Annex-B so 00 00 01 XX strips cleanly */
            if (avcc_len_bytes == 4u && nsz > 4u &&
                xring_d5500_read_be_len(np, 4u) == (nsz - 4u) &&
                (np[4] & 0x80u) == 0u) {
                uint32_t plen = nsz - 4u;
                if (wpos + 4u + (size_t)plen > dst_cap) return -4;
                dst[wpos++] = 0u;
                dst[wpos++] = 0u;
                dst[wpos++] = 0u;
                dst[wpos++] = 1u;
                xring_d5500_memcpy(dst + wpos, np + 4u, (size_t)plen);
                wpos += (size_t)plen;
            } else if (xring_d5500_starts_with_annexb(np, (size_t)nsz)) {
                if (wpos + (size_t)nsz > dst_cap) return -4;
                xring_d5500_memcpy(dst + wpos, np, (size_t)nsz);
                wpos += (size_t)nsz;
            } else {
                if (wpos + 4u + (size_t)nsz > dst_cap) return -4;
                dst[wpos++] = 0u;
                dst[wpos++] = 0u;
                dst[wpos++] = 0u;
                dst[wpos++] = 1u;
                xring_d5500_memcpy(dst + wpos, np, (size_t)nsz);
                wpos += (size_t)nsz;
            }
        }
        if (wpos == 0u) return -5;
        *out_len = wpos;
        return 0;
    }

    /* Path B: Strict AVCC/HVCC length-prefixed framing (default 4-byte BE length) BEFORE Annex-B.
     * Path C: Fallback to Annex-B (00 00 01 or 00 00 00 01, or leading-zero-padded Annex-B). */
    {
        uint8_t lb = (avcc_len_bytes == 1u || avcc_len_bytes == 2u || avcc_len_bytes == 4u)
                         ? avcc_len_bytes : 4u;
        int rc = xring_d5500_try_normalize_avcc(src, src_len, lb, dst, dst_cap, out_len);
        if (rc == 0 || rc == -4) return rc;
        rc = xring_d5500_try_normalize_annexb(src, src_len, dst, dst_cap, out_len);
        if (rc == 0 || rc == -4) return rc;
        return -7;
    }
}

/* Safe cropped NV12 plane copy from PPU0 staging buffer to client IOSurface VA */
static inline int xring_d5500_copy_nv12_cropped(const uint8_t *src_y,
                                                uint32_t src_y_stride,
                                                const uint8_t *src_uv,
                                                uint32_t src_uv_stride,
                                                uint8_t *dst_y,
                                                uint32_t dst_y_stride,
                                                uint8_t *dst_uv,
                                                uint32_t dst_uv_stride,
                                                uint32_t crop_left,
                                                uint32_t crop_top,
                                                uint32_t vis_w,
                                                uint32_t vis_h)
{
    uint32_t r;
    uint32_t uv_h;
    if (!src_y || !src_uv || !dst_y || !dst_uv) return -1;
    if (vis_w == 0u || vis_h == 0u || (vis_w & 1u) != 0u || (vis_h & 1u) != 0u) return -2;
    if ((crop_left & 1u) != 0u || (crop_top & 1u) != 0u) return -3;
    if (crop_left + vis_w > src_y_stride || vis_w > dst_y_stride) return -4;
    if (crop_left + vis_w > src_uv_stride || vis_w > dst_uv_stride) return -5;

    for (r = 0u; r < vis_h; ++r) {
        xring_d5500_memcpy(dst_y + (size_t)r * (size_t)dst_y_stride,
                           src_y + (size_t)(crop_top + r) * (size_t)src_y_stride + (size_t)crop_left,
                           (size_t)vis_w);
    }
    uv_h = vis_h >> 1;
    for (r = 0u; r < uv_h; ++r) {
        xring_d5500_memcpy(dst_uv + (size_t)r * (size_t)dst_uv_stride,
                           src_uv + (size_t)((crop_top >> 1) + r) * (size_t)src_uv_stride + (size_t)crop_left,
                           (size_t)vis_w);
    }
    return 0;
}

/* Safe cropped 10-bit P010LE plane copy (2 bytes/sample; matches 'x420'/'xf20' IOSurface) */
static inline int xring_d5500_copy_p010_cropped(const uint8_t *src_y,
                                                uint32_t src_y_stride,
                                                const uint8_t *src_uv,
                                                uint32_t src_uv_stride,
                                                uint8_t *dst_y,
                                                uint32_t dst_y_stride,
                                                uint8_t *dst_uv,
                                                uint32_t dst_uv_stride,
                                                uint32_t crop_left,
                                                uint32_t crop_top,
                                                uint32_t vis_w,
                                                uint32_t vis_h)
{
    uint32_t r, uv_h;
    size_t row_bytes, crop_x_bytes;
    if (!src_y || !src_uv || !dst_y || !dst_uv) return -1;
    if (vis_w == 0u || vis_h == 0u || (vis_w & 1u) != 0u || (vis_h & 1u) != 0u) return -2;
    if ((crop_left & 1u) != 0u || (crop_top & 1u) != 0u) return -3;
    row_bytes = (size_t)vis_w * 2u;
    crop_x_bytes = (size_t)crop_left * 2u;
    if (crop_x_bytes + row_bytes > (size_t)src_y_stride || row_bytes > (size_t)dst_y_stride) return -4;
    if (crop_x_bytes + row_bytes > (size_t)src_uv_stride || row_bytes > (size_t)dst_uv_stride) return -5;

    for (r = 0u; r < vis_h; ++r) {
        xring_d5500_memcpy(dst_y + (size_t)r * (size_t)dst_y_stride,
                           src_y + (size_t)(crop_top + r) * (size_t)src_y_stride + crop_x_bytes,
                           row_bytes);
    }
    uv_h = vis_h >> 1;
    for (r = 0u; r < uv_h; ++r) {
        xring_d5500_memcpy(dst_uv + (size_t)r * (size_t)dst_uv_stride,
                           src_uv + (size_t)((crop_top >> 1) + r) * (size_t)src_uv_stride + crop_x_bytes,
                           row_bytes);
    }
    return 0;
}

/* Safe cropped 10-bit P010LE -> 8-bit NV12 top-8-bit copy (for 10-bit stream -> '420v' client surface) */
static inline int xring_d5500_copy_p010_to_nv12_cropped(const uint8_t *src_y,
                                                        uint32_t src_y_stride,
                                                        const uint8_t *src_uv,
                                                        uint32_t src_uv_stride,
                                                        uint8_t *dst_y,
                                                        uint32_t dst_y_stride,
                                                        uint8_t *dst_uv,
                                                        uint32_t dst_uv_stride,
                                                        uint32_t crop_left,
                                                        uint32_t crop_top,
                                                        uint32_t vis_w,
                                                        uint32_t vis_h)
{
    uint32_t r, x, uv_h;
    size_t crop_x_bytes;
    if (!src_y || !src_uv || !dst_y || !dst_uv) return -1;
    if (vis_w == 0u || vis_h == 0u || (vis_w & 1u) != 0u || (vis_h & 1u) != 0u) return -2;
    if ((crop_left & 1u) != 0u || (crop_top & 1u) != 0u) return -3;
    crop_x_bytes = (size_t)crop_left * 2u;
    if (crop_x_bytes + (size_t)vis_w * 2u > (size_t)src_y_stride || vis_w > dst_y_stride) return -4;
    if (crop_x_bytes + (size_t)vis_w * 2u > (size_t)src_uv_stride || vis_w > dst_uv_stride) return -5;

    for (r = 0u; r < vis_h; ++r) {
        const uint8_t *srow = src_y + (size_t)(crop_top + r) * (size_t)src_y_stride + crop_x_bytes;
        uint8_t *drow = dst_y + (size_t)r * (size_t)dst_y_stride;
        for (x = 0u; x < vis_w; ++x) {
            drow[x] = srow[x * 2u + 1u]; /* MSB byte of little-endian 16-bit P010LE sample */
        }
    }
    uv_h = vis_h >> 1;
    for (r = 0u; r < uv_h; ++r) {
        const uint8_t *srow = src_uv + (size_t)((crop_top >> 1) + r) * (size_t)src_uv_stride + crop_x_bytes;
        uint8_t *drow = dst_uv + (size_t)r * (size_t)dst_uv_stride;
        for (x = 0u; x < vis_w; ++x) {
            drow[x] = srow[x * 2u + 1u];
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_D5500_ABI_CORE_H */
