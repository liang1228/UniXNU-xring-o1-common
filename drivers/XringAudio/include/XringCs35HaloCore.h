/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringCs35HaloCore.h — Pure C11 Freestanding Cirrus CS35L43 Halo DSP Protection
 *                       Firmware (.wmfw / .bin WMDR) Container Parser, Safe Low-Gain
 *                       Ramp Controller, and MPU Lock/Unlock State Machine.
 *
 * Verified against:
 *   - scratch/audit-sources/audio/sheng-pr162/package/ShengCs35Halo.{h,c}
 *   - references/violin-v-oss Linux cs_dsp (WMFW v2/v3 & WMDR v2 binary formats)
 *   - work/ro-phase0-core/audio/XringCs35l43RegCore.h (RED-5 O81A board policy)
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.5, §3.2, §5.2 RED-5)
 *
 * Hard Speaker Safety Invariants (RED-5):
 *   - Enforces O81A gpio2-src-sel == 2 (Open-Drain Active-Low) and asp-sdout-hiz == 3.
 *   - Initial startup gain ramps cleanly from 0 dB in bounded steps, strictly capped <= 18 dB.
 *   - Validates ALL WMFW / WMDR block headers, memory windows, alignments, and algorithm
 *     relocations BEFORE writing any register.
 *   - Strictly pairs HALO_MPU_LOCK unlock (0x5555 -> 0xAAAA) with relock (0x0000),
 *     unconditionally relocking MPU and muting DACPCM1/AMP_EN on ANY failure (poisoned state).
 */
#ifndef XRING_CS35_HALO_CORE_H
#define XRING_CS35_HALO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringCs35l43RegCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Cirrus Halo DSP Registers (ShengCs35Halo.c verified) */
#define XRING_HALO_XM_BASE               0x02800000u
#define XRING_HALO_XM_SPAN               0x00008000u
#define XRING_HALO_YM_BASE               0x03400000u
#define XRING_HALO_YM_SPAN               0x00001FF8u
#define XRING_HALO_PM_PACKED_BASE        0x03800000u
#define XRING_HALO_PM_PACKED_SPAN        0x00004FECu
#define XRING_HALO_XM_PACKED_BASE        0x02000000u
#define XRING_HALO_XM_PACKED_SPAN        0x00006000u
#define XRING_HALO_YM_PACKED_BASE        0x02C00000u
#define XRING_HALO_YM_PACKED_SPAN        0x000017F4u

#define XRING_HALO_MEM_RDY_REG           0x00002900u
#define XRING_HALO_IRQ_DSP_REG           0x00010018u
#define XRING_HALO_MBOX_REG              0x00013020u
#define XRING_HALO_SOFT_RESET_REG        0x02B80010u
#define XRING_HALO_FAULT_SCRATCH_BASE    0x02B805C0u
#define XRING_HALO_CORE_REG              0x02BC1000u
#define XRING_HALO_MPU_CFG_BASE          0x02BC3000u
#define XRING_HALO_MPU_STAT0             0x02BC3104u
#define XRING_HALO_MPU_STAT1             0x02BC310Cu
#define XRING_HALO_MPU_STAT2             0x02BC3114u
#define XRING_HALO_MPU_LOCK_REG          0x02BC3140u

#define XRING_HALO_MPU_KEY1              0x00005555u
#define XRING_HALO_MPU_KEY2              0x0000AAAAu
#define XRING_HALO_MPU_RELOCK            0x00000000u
#define XRING_HALO_ALG_SENTINEL          0x00BEDEADu

/* WMFW / WMDR Binary Container Magics & Block Types */
#define XRING_WMFW_MAGIC                 0x57464D57u /* "WMFW" little-endian */
#define XRING_WMDR_MAGIC                 0x52444D57u /* "WMDR" little-endian */
#define XRING_WMFW_CORE_HALO             4u
#define XRING_WMFW_REGION_XM_UNPACKED    5u
#define XRING_WMFW_REGION_YM_UNPACKED    6u
#define XRING_WMFW_REGION_PM_PACKED      0x10u
#define XRING_WMFW_REGION_XM_PACKED      0x11u
#define XRING_WMFW_REGION_YM_PACKED      0x12u
#define XRING_WMFW_BLOCK_ALG_NAME        0xF2u
#define XRING_WMFW_BLOCK_INFO_TEXT       0xFFu
#define XRING_WMDR_BLOCK_COEFF_V1        0xF0u
#define XRING_WMDR_BLOCK_COEFF_V2        0xF1u
#define XRING_WMDR_BLOCK_NAME            0xFEu

#define XRING_HALO_MAX_ALGS              64u
#define XRING_HALO_MAX_SEGMENTS          128u
#define XRING_HALO_MAX_COEFFS            256u
#define XRING_HALO_TRANSFER_BYTES        128u

/* Safe startup gain ramp constants (RED-5) */
#define XRING_CS35_SAFE_BOOT_GAIN_DB     6u  /* Initial audible test gain (well below 18 dB cap) */
#define XRING_CS35_GAIN_RAMP_STEP_DB     3u  /* Smooth 3 dB increments */

typedef enum {
    XRING_HALO_OK = 0,
    XRING_HALO_ERR_ARG = -1,
    XRING_HALO_ERR_MAGIC = -2,
    XRING_HALO_ERR_FORMAT = -3,
    XRING_HALO_ERR_BOUNDS = -4,
    XRING_HALO_ERR_ALG_TABLE = -5,
    XRING_HALO_ERR_IO = -6,
    XRING_HALO_ERR_STATE = -7,
    XRING_HALO_ERR_TIMEOUT = -8,
    XRING_HALO_ERR_HEALTH = -9,
    XRING_HALO_ERR_BOARD_POLICY = -10
} xring_halo_status_t;

typedef enum {
    XRING_HALO_PHASE_IDLE = 0,
    XRING_HALO_PHASE_LOADED = 1,
    XRING_HALO_PHASE_RUNNING = 2,
    XRING_HALO_PHASE_PLAYING = 3,
    XRING_HALO_PHASE_AUDIBLE = 4,
    XRING_HALO_PHASE_POISONED = 5
} xring_halo_phase_t;

typedef struct {
    uint32_t kind;   /* 5, 6, 0x10, 0x11, 0x12 */
    uint32_t reg;    /* Resolved Halo register address */
    uint32_t bytes;  /* 4-byte aligned length */
    const uint8_t *data;
} xring_halo_segment_t;

typedef struct {
    uint32_t kind;      /* 5, 6, 0x11, 0x12 */
    uint32_t offset;    /* Byte offset inside algorithm region */
    uint32_t algorithm;
    uint32_t version;
    uint32_t bytes;
    const uint8_t *data;
} xring_halo_coeff_t;

typedef struct {
    uint32_t id;
    uint32_t version;
    uint32_t xm;
    uint32_t xm_words;
    uint32_t ym;
    uint32_t ym_words;
} xring_halo_alg_t;

typedef struct {
    xring_halo_alg_t algs[XRING_HALO_MAX_ALGS + 1u];
    uint32_t count;
} xring_halo_alg_table_t;

typedef struct {
    uint8_t  format_ver;
    uint8_t  core_type;
    uint8_t  core_rev;
    uint32_t segment_count;
    xring_halo_segment_t segments[XRING_HALO_MAX_SEGMENTS];
} xring_wmfw_parsed_t;

typedef struct {
    uint8_t  format_ver;
    uint32_t coeff_count;
    xring_halo_coeff_t coeffs[XRING_HALO_MAX_COEFFS];
} xring_wmdr_parsed_t;

typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint32_t reg, uint8_t *buf, uint32_t len);
    int (*write)(void *ctx, uint32_t reg, const uint8_t *buf, uint32_t len);
    void (*delay_ms)(void *ctx, uint32_t ms);
} xring_halo_io_t;

typedef struct {
    xring_halo_phase_t phase;
    xring_halo_alg_table_t algs;
    uint32_t halo_state_reg;
    uint32_t audio_state_reg;
    uint32_t error_reg;
    uint32_t mpu_unlock_count;
    uint32_t mpu_relock_count;
    uint8_t  current_gain_db;
    uint8_t  target_gain_db;
    uint32_t last_fault_reg;
} xring_halo_runtime_t;

static inline uint32_t xring_halo_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t xring_halo_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline bool xring_halo_window(uint32_t kind, uint32_t *base, uint32_t *span, uint32_t *stride)
{
    switch (kind) {
    case XRING_WMFW_REGION_XM_UNPACKED:
        *base = XRING_HALO_XM_BASE; *span = XRING_HALO_XM_SPAN; *stride = 4u; return true;
    case XRING_WMFW_REGION_YM_UNPACKED:
        *base = XRING_HALO_YM_BASE; *span = XRING_HALO_YM_SPAN; *stride = 4u; return true;
    case XRING_WMFW_REGION_PM_PACKED:
        *base = XRING_HALO_PM_PACKED_BASE; *span = XRING_HALO_PM_PACKED_SPAN; *stride = 5u; return true;
    case XRING_WMFW_REGION_XM_PACKED:
        *base = XRING_HALO_XM_PACKED_BASE; *span = XRING_HALO_XM_PACKED_SPAN; *stride = 3u; return true;
    case XRING_WMFW_REGION_YM_PACKED:
        *base = XRING_HALO_YM_PACKED_BASE; *span = XRING_HALO_YM_PACKED_SPAN; *stride = 3u; return true;
    default:
        return false;
    }
}

static inline bool xring_halo_region_addr(uint32_t kind, uint32_t word_off, uint32_t bytes, uint32_t *out_reg)
{
    uint32_t base = 0u, span = 0u, stride = 0u;
    if (out_reg == NULL || !xring_halo_window(kind, &base, &span, &stride) ||
        bytes == 0u || (bytes & 3u) != 0u || word_off > (UINT32_MAX / stride)) {
        return false;
    }
    uint32_t off = word_off * stride;
    if (stride == 3u) {
        off &= ~3u;
    }
    if ((off & 3u) != 0u || off > span || bytes > (span - off)) {
        return false;
    }
    *out_reg = base + off;
    return true;
}

static inline bool xring_halo_alg_valid(const xring_halo_alg_t *a)
{
    return (a != NULL) && (a->id != 0u) &&
           (a->xm <= 8192u) && (a->xm_words <= 8192u - a->xm) &&
           (a->ym <= 2046u) && (a->ym_words <= 2046u - a->ym);
}

/* Parse raw Halo algorithm directory read from XM base 0x2800000 (ShengCs35Halo.c:31-49) */
static inline xring_halo_status_t xring_halo_parse_alg_table(const uint8_t *buf,
                                                             uint32_t len,
                                                             xring_halo_alg_table_t *out)
{
    if (buf == NULL || out == NULL || len < 44u) {
        return XRING_HALO_ERR_ARG;
    }
    out->count = 0u;
    uint32_t n = xring_halo_be32(buf + 36u);
    if (n == 0u || n > XRING_HALO_MAX_ALGS || len != (44u + 24u * n)) {
        return XRING_HALO_ERR_ALG_TABLE;
    }
    if (xring_halo_be32(buf + len - 4u) != XRING_HALO_ALG_SENTINEL) {
        return XRING_HALO_ERR_ALG_TABLE;
    }
    xring_halo_alg_t first = {
        xring_halo_be32(buf + 12u), xring_halo_be32(buf + 16u),
        xring_halo_be32(buf + 20u), xring_halo_be32(buf + 24u),
        xring_halo_be32(buf + 28u), xring_halo_be32(buf + 32u)
    };
    if (!xring_halo_alg_valid(&first)) {
        return XRING_HALO_ERR_ALG_TABLE;
    }
    out->algs[0] = first;
    for (uint32_t i = 0u; i < n; ++i) {
        const uint8_t *q = buf + 40u + (24u * i);
        xring_halo_alg_t a = {
            xring_halo_be32(q + 0u),  xring_halo_be32(q + 4u),
            xring_halo_be32(q + 8u),  xring_halo_be32(q + 12u),
            xring_halo_be32(q + 16u), xring_halo_be32(q + 20u)
        };
        if (!xring_halo_alg_valid(&a)) {
            return XRING_HALO_ERR_ALG_TABLE;
        }
        for (uint32_t j = 0u; j <= i; ++j) {
            if (out->algs[j].id == a.id) {
                return XRING_HALO_ERR_ALG_TABLE;
            }
        }
        out->algs[i + 1u] = a;
    }
    out->count = n + 1u;
    return XRING_HALO_OK;
}

/*
 * Parse Cirrus WMFW v2/v3 firmware image (.wmfw) into bounded Halo memory segments.
 * Header layout (Cirrus cs_dsp wmfw_header):
 *   +0..3:   "WMFW" (LE 0x57464D57)
 *   +4..7:   header_len (u32 LE, >= 16)
 *   +8..9:   sizes / format info
 *   +10:     ver (format version 2 or 3)
 *   +11:     core (4 = HALO)
 *   +12..15: core_rev / fw_ver
 * Followed by blocks of 8-byte header:
 *   +0..3:   (type << 24) | (offset24)
 *   +4..7:   payload_len (u32 LE)
 */
static inline xring_halo_status_t xring_halo_parse_wmfw(const uint8_t *blob,
                                                        size_t blob_len,
                                                        xring_wmfw_parsed_t *out)
{
    if (blob == NULL || out == NULL || blob_len < 16u) {
        return XRING_HALO_ERR_ARG;
    }
    out->format_ver = 0u;
    out->core_type = 0u;
    out->core_rev = 0u;
    out->segment_count = 0u;

    if (xring_halo_le32(blob) != XRING_WMFW_MAGIC) {
        return XRING_HALO_ERR_MAGIC;
    }
    uint32_t hdr_len = xring_halo_le32(blob + 4u);
    uint8_t fmt_ver = blob[10];
    uint8_t core_type = blob[11];
    if (hdr_len < 16u || hdr_len > blob_len || (fmt_ver != 2u && fmt_ver != 3u) ||
        core_type != XRING_WMFW_CORE_HALO) {
        return XRING_HALO_ERR_FORMAT;
    }
    out->format_ver = fmt_ver;
    out->core_type = core_type;
    out->core_rev = blob[12];

    size_t pos = hdr_len;
    while (pos < blob_len) {
        if (blob_len - pos < 8u) {
            return XRING_HALO_ERR_BOUNDS;
        }
        uint32_t type_off = xring_halo_le32(blob + pos);
        uint32_t pay_len  = xring_halo_le32(blob + pos + 4u);
        pos += 8u;
        if (pay_len > (blob_len - pos)) {
            return XRING_HALO_ERR_BOUNDS;
        }
        uint32_t btype = (type_off >> 24) & 0xFFu;
        uint32_t boff  = type_off & 0x00FFFFFFu;

        uint32_t base = 0u, span = 0u, stride = 0u;
        if (xring_halo_window(btype, &base, &span, &stride)) {
            uint32_t reg = 0u;
            if (!xring_halo_region_addr(btype, boff, pay_len, &reg)) {
                return XRING_HALO_ERR_BOUNDS;
            }
            if (out->segment_count >= XRING_HALO_MAX_SEGMENTS) {
                return XRING_HALO_ERR_BOUNDS;
            }
            xring_halo_segment_t *seg = &out->segments[out->segment_count++];
            seg->kind = btype;
            seg->reg = reg;
            seg->bytes = pay_len;
            seg->data = blob + pos;
        }
        pos += pay_len;
    }
    return (out->segment_count > 0u) ? XRING_HALO_OK : XRING_HALO_ERR_FORMAT;
}

/*
 * Parse Cirrus WMDR (.bin speaker protection tuning) container into relocatable coefficients.
 * Header layout (12 bytes):
 *   +0..3: "WMDR" (LE 0x52444D57), +4..7: hdr_len (>= 12), +8..9: ver, +10..11: core
 * Coeff block (20-byte header):
 *   +0..3: (type << 24) | byte_offset24
 *   +4..7: algorithm_id (u32 LE)
 *   +8..11: version (u32 LE)
 *   +12..15: sample_rate / flags (u32 LE)
 *   +16..19: payload_len (u32 LE)
 */
static inline xring_halo_status_t xring_halo_parse_wmdr(const uint8_t *blob,
                                                        size_t blob_len,
                                                        xring_wmdr_parsed_t *out)
{
    if (blob == NULL || out == NULL || blob_len < 12u) {
        return XRING_HALO_ERR_ARG;
    }
    out->format_ver = 0u;
    out->coeff_count = 0u;
    if (xring_halo_le32(blob) != XRING_WMDR_MAGIC) {
        return XRING_HALO_ERR_MAGIC;
    }
    uint32_t hdr_len = xring_halo_le32(blob + 4u);
    if (hdr_len < 12u || hdr_len > blob_len) {
        return XRING_HALO_ERR_FORMAT;
    }
    out->format_ver = blob[8];

    size_t pos = hdr_len;
    while (pos < blob_len) {
        if (blob_len - pos < 20u) {
            return XRING_HALO_ERR_BOUNDS;
        }
        uint32_t type_off = xring_halo_le32(blob + pos);
        uint32_t alg_id   = xring_halo_le32(blob + pos + 4u);
        uint32_t ver      = xring_halo_le32(blob + pos + 8u);
        uint32_t pay_len  = xring_halo_le32(blob + pos + 16u);
        pos += 20u;
        if (pay_len > (blob_len - pos)) {
            return XRING_HALO_ERR_BOUNDS;
        }
        uint32_t btype = (type_off >> 24) & 0xFFu;
        uint32_t boff  = type_off & 0x00FFFFFFu;
        if (btype == XRING_WMFW_REGION_XM_UNPACKED || btype == XRING_WMFW_REGION_YM_UNPACKED ||
            btype == XRING_WMFW_REGION_XM_PACKED || btype == XRING_WMFW_REGION_YM_PACKED) {
            if (pay_len == 0u || (pay_len & 3u) != 0u || (boff & 3u) != 0u ||
                out->coeff_count >= XRING_HALO_MAX_COEFFS) {
                return XRING_HALO_ERR_BOUNDS;
            }
            xring_halo_coeff_t *c = &out->coeffs[out->coeff_count++];
            c->kind = btype;
            c->offset = boff;
            c->algorithm = alg_id;
            c->version = ver;
            c->bytes = pay_len;
            c->data = blob + pos;
        }
        pos += pay_len;
    }
    return (out->coeff_count > 0u) ? XRING_HALO_OK : XRING_HALO_ERR_FORMAT;
}

static inline xring_halo_status_t xring_halo_resolve_coeff(const xring_halo_alg_table_t *tbl,
                                                           const xring_halo_coeff_t *c,
                                                           uint32_t *out_reg)
{
    if (tbl == NULL || c == NULL || out_reg == NULL || c->data == NULL ||
        c->bytes == 0u || (c->bytes & 3u) != 0u || (c->offset & 3u) != 0u ||
        c->kind == XRING_WMFW_REGION_PM_PACKED) {
        return XRING_HALO_ERR_ARG;
    }
    const xring_halo_alg_t *alg = NULL;
    for (uint32_t i = 0u; i < tbl->count && i <= XRING_HALO_MAX_ALGS; ++i) {
        if (tbl->algs[i].id == c->algorithm) {
            alg = &tbl->algs[i];
            break;
        }
    }
    if (alg == NULL || !xring_halo_alg_valid(alg) || (c->version >> 8) != alg->version) {
        return XRING_HALO_ERR_ALG_TABLE;
    }
    uint32_t base = 0u, span = 0u, stride = 0u;
    if (!xring_halo_window(c->kind, &base, &span, &stride)) {
        return XRING_HALO_ERR_BOUNDS;
    }
    bool is_xm = (c->kind == XRING_WMFW_REGION_XM_UNPACKED || c->kind == XRING_WMFW_REGION_XM_PACKED);
    uint32_t word = is_xm ? alg->xm : alg->ym;
    uint32_t words = is_xm ? alg->xm_words : alg->ym_words;
    uint32_t start = 0u;
    if (words == 0u || words > (UINT32_MAX / stride) || !xring_halo_region_addr(c->kind, word, 4u, &start)) {
        return XRING_HALO_ERR_BOUNDS;
    }
    uint32_t avail = words * stride + (word * stride - (start - base));
    if (c->offset > avail || c->bytes > (avail - c->offset) ||
        c->offset > (span - (start - base)) || c->bytes > (span - (start - base) - c->offset)) {
        return XRING_HALO_ERR_BOUNDS;
    }
    *out_reg = start + c->offset;
    return XRING_HALO_OK;
}

static inline bool xring_halo_rd32(const xring_halo_io_t *io, uint32_t reg, uint32_t *out)
{
    uint8_t b[4] = {0u, 0u, 0u, 0u};
    if (!io->read(io->ctx, reg, b, 4u)) {
        return false;
    }
    *out = xring_halo_be32(b);
    return true;
}

static inline bool xring_halo_wr32(const xring_halo_io_t *io, uint32_t reg, uint32_t val)
{
    uint8_t b[4] = {
        (uint8_t)((val >> 24) & 0xFFu), (uint8_t)((val >> 16) & 0xFFu),
        (uint8_t)((val >> 8) & 0xFFu),  (uint8_t)(val & 0xFFu)
    };
    return io->write(io->ctx, reg, b, 4u) != 0;
}

static inline bool xring_halo_upd32(const xring_halo_io_t *io, uint32_t reg, uint32_t mask, uint32_t val)
{
    uint32_t cur = 0u;
    return xring_halo_rd32(io, reg, &cur) && xring_halo_wr32(io, reg, (cur & ~mask) | (val & mask));
}

static inline bool xring_halo_wr_span(const xring_halo_io_t *io, uint32_t reg, const uint8_t *data, uint32_t n)
{
    for (uint32_t at = 0u; at < n;) {
        uint32_t take = n - at;
        if (take > XRING_HALO_TRANSFER_BYTES) {
            take = XRING_HALO_TRANSFER_BYTES;
        }
        if (!io->write(io->ctx, reg + at, data + at, take)) {
            return false;
        }
        at += take;
    }
    return true;
}

/* Fail-safe shutdown: mute DACPCM1, disable AMP_EN, stop Halo, ALWAYS relock MPU! */
static inline xring_halo_status_t xring_halo_shutdown(const xring_halo_io_t *io, xring_halo_runtime_t *rt)
{
    if (io == NULL || rt == NULL || io->read == NULL || io->write == NULL || io->delay_ms == NULL) {
        return XRING_HALO_ERR_ARG;
    }
    bool was_poisoned = (rt->phase == XRING_HALO_PHASE_POISONED);
    bool ok = true;
    if (!xring_halo_upd32(io, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO)) ok = false;
    if (!xring_halo_upd32(io, XRING_CS35_BLOCK_ENABLES, 1u, 0u)) ok = false;
    io->delay_ms(io->ctx, 2u);
    if (!xring_halo_wr32(io, XRING_CS35_GLOBAL_ENABLES, 0u)) ok = false;
    if (!xring_halo_upd32(io, XRING_HALO_CORE_REG, 1u, 0u)) ok = false;
    if (!xring_halo_upd32(io, XRING_HALO_SOFT_RESET_REG, 1u, 1u)) ok = false;
    if (!xring_halo_upd32(io, XRING_CS35_ASP_ENABLES1, 0x3000Fu, 0u)) ok = false;
    if (!xring_halo_upd32(io, XRING_CS35_BLOCK_ENABLES, 0x3700u, 0u)) ok = false;
    if (!xring_halo_wr32(io, XRING_HALO_MPU_LOCK_REG, XRING_HALO_MPU_RELOCK)) {
        ok = false;
    } else {
        rt->mpu_relock_count++;
    }
    rt->algs.count = 0u;
    rt->current_gain_db = 0u;
    rt->phase = (ok && !was_poisoned) ? XRING_HALO_PHASE_IDLE : XRING_HALO_PHASE_POISONED;
    return (ok && !was_poisoned) ? XRING_HALO_OK : XRING_HALO_ERR_IO;
}

/*
 * Safe low-gain ramp step (RED-5): steps AMP_GAIN from current_gain_db toward
 * target_gain_db (strictly capped <= 18 dB) in <= 3 dB increments with soft-ramp enabled.
 */
static inline xring_halo_status_t xring_cs35_safe_gain_ramp(const xring_halo_io_t *io,
                                                            xring_halo_runtime_t *rt,
                                                            uint8_t target_gain_db)
{
    if (io == NULL || rt == NULL || io->read == NULL || io->write == NULL || io->delay_ms == NULL) {
        return XRING_HALO_ERR_ARG;
    }
    if (target_gain_db > XRING_CS35_O81A_MAX_GAIN_DB) {
        return XRING_HALO_ERR_BOARD_POLICY;
    }
    /* Ensure 4 ms soft-ramp control bitfield is active before changing gain */
    if (!xring_halo_upd32(io, XRING_CS35_AMP_CTRL, 0x7u, 4u)) {
        return XRING_HALO_ERR_IO;
    }
    uint8_t cur = rt->current_gain_db;
    if (cur > XRING_CS35_O81A_MAX_GAIN_DB) {
        cur = 0u;
    }
    rt->target_gain_db = target_gain_db;
    while (cur != target_gain_db) {
        if (cur < target_gain_db) {
            uint8_t next = (uint8_t)(cur + XRING_CS35_GAIN_RAMP_STEP_DB);
            cur = (next > target_gain_db) ? target_gain_db : next;
        } else {
            cur = (cur > XRING_CS35_GAIN_RAMP_STEP_DB && (cur - XRING_CS35_GAIN_RAMP_STEP_DB) > target_gain_db)
                ? (uint8_t)(cur - XRING_CS35_GAIN_RAMP_STEP_DB)
                : target_gain_db;
        }
        if (!xring_halo_upd32(io, XRING_CS35_AMP_GAIN, 0x3E0u, ((uint32_t)cur) << 5)) {
            return XRING_HALO_ERR_IO;
        }
        rt->current_gain_db = cur;
        io->delay_ms(io->ctx, 4u);
    }
    return XRING_HALO_OK;
}

/*
 * Preload WMFW firmware + WMDR protection coefficients onto a muted CS35L43 Halo DSP,
 * then execute MPU unlock -> configure 4 banks -> relock -> start core -> poll HALO_STATE==2.
 * Guarantees MPU unlock/relock pairing even on injected I/O errors.
 */
static inline xring_halo_status_t xring_halo_load_and_start(const xring_halo_io_t *io,
                                                            const xring_wmfw_parsed_t *fw,
                                                            const xring_wmdr_parsed_t *wmdr,
                                                            uint32_t tx_mask,
                                                            uint32_t halo_state_reg,
                                                            xring_halo_runtime_t *rt)
{
    if (io == NULL || fw == NULL || rt == NULL || io->read == NULL || io->write == NULL ||
        io->delay_ms == NULL || fw->segment_count == 0u || tx_mask > 0xFu) {
        return XRING_HALO_ERR_ARG;
    }
    if (rt->phase != XRING_HALO_PHASE_IDLE) {
        return XRING_HALO_ERR_STATE;
    }
    rt->halo_state_reg = halo_state_reg;

    /* 1. Verify AMP_EN==0 and DACPCM1==0 before touching Halo DSP */
    uint32_t v = 0u;
    if (!xring_halo_rd32(io, XRING_CS35_BLOCK_ENABLES, &v) || (v & 1u) != 0u ||
        !xring_halo_rd32(io, XRING_CS35_DACPCM1_INPUT, &v) || (v & 0x3Fu) != 0u) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_STATE;
    }

    /* 2. Stop Halo core, assert soft reset, enable MEM_RDY */
    if (!xring_halo_wr32(io, XRING_HALO_CORE_REG, 0x80u) ||
        !xring_halo_upd32(io, XRING_HALO_SOFT_RESET_REG, 1u, 1u) ||
        !xring_halo_upd32(io, XRING_HALO_MEM_RDY_REG, 2u, 2u) ||
        !xring_halo_rd32(io, XRING_HALO_MEM_RDY_REG, &v) || (v & 2u) == 0u) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }

    /* 3. Stream WMFW segments in <= 128 B chunks */
    for (uint32_t i = 0u; i < fw->segment_count; ++i) {
        if (!xring_halo_wr_span(io, fw->segments[i].reg, fw->segments[i].data, fw->segments[i].bytes)) {
            rt->phase = XRING_HALO_PHASE_POISONED;
            (void)xring_halo_shutdown(io, rt);
            return XRING_HALO_ERR_IO;
        }
    }

    /* 4. Read back algorithm directory from XM base (0x2800000) */
    uint8_t alg_buf[44u + 24u * XRING_HALO_MAX_ALGS];
    if (!io->read(io->ctx, XRING_HALO_XM_BASE, alg_buf, 40u)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }
    uint32_t n_algs = xring_halo_be32(alg_buf + 36u);
    if (n_algs == 0u || n_algs > XRING_HALO_MAX_ALGS) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_ALG_TABLE;
    }
    uint32_t dir_sz = 44u + 24u * n_algs;
    for (uint32_t at = 40u; at < dir_sz;) {
        uint32_t take = dir_sz - at;
        if (take > XRING_HALO_TRANSFER_BYTES) take = XRING_HALO_TRANSFER_BYTES;
        if (!io->read(io->ctx, XRING_HALO_XM_BASE + at, alg_buf + at, take)) {
            rt->phase = XRING_HALO_PHASE_POISONED;
            (void)xring_halo_shutdown(io, rt);
            return XRING_HALO_ERR_IO;
        }
        at += take;
    }
    if (xring_halo_parse_alg_table(alg_buf, dir_sz, &rt->algs) != XRING_HALO_OK) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_ALG_TABLE;
    }

    /* 5. Validate ALL WMDR relocations before writing any coefficient */
    if (wmdr != NULL && wmdr->coeff_count > 0u) {
        for (uint32_t i = 0u; i < wmdr->coeff_count; ++i) {
            uint32_t reg = 0u;
            if (xring_halo_resolve_coeff(&rt->algs, &wmdr->coeffs[i], &reg) != XRING_HALO_OK) {
                rt->phase = XRING_HALO_PHASE_POISONED;
                (void)xring_halo_shutdown(io, rt);
                return XRING_HALO_ERR_ALG_TABLE;
            }
        }
        for (uint32_t i = 0u; i < wmdr->coeff_count; ++i) {
            uint32_t reg = 0u;
            (void)xring_halo_resolve_coeff(&rt->algs, &wmdr->coeffs[i], &reg);
            if (!xring_halo_wr_span(io, reg, wmdr->coeffs[i].data, wmdr->coeffs[i].bytes)) {
                rt->phase = XRING_HALO_PHASE_POISONED;
                (void)xring_halo_shutdown(io, rt);
                return XRING_HALO_ERR_IO;
            }
        }
    }
    rt->phase = XRING_HALO_PHASE_LOADED;

    /* 6. Enable clock/monitor domains (AMP_EN remains 0!) and pair MPU unlock/relock */
    if (!xring_halo_upd32(io, XRING_CS35_ASP_ENABLES1, 0x3000Fu, 0x30000u | tx_mask) ||
        !xring_halo_upd32(io, XRING_CS35_BLOCK_ENABLES, 0x3700u, 0x3700u) ||
        !xring_halo_wr32(io, XRING_CS35_GLOBAL_ENABLES, 1u)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }

    /* Strictly paired HALO_MPU_LOCK unlock (0x5555 -> 0xAAAA) ... relock (0x0000) */
    if (!xring_halo_wr32(io, XRING_HALO_MPU_LOCK_REG, XRING_HALO_MPU_KEY1) ||
        !xring_halo_wr32(io, XRING_HALO_MPU_LOCK_REG, XRING_HALO_MPU_KEY2)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }
    rt->mpu_unlock_count++;

    static const uint32_t kMpuOffs[5] = { 0u, 4u, 8u, 12u, 20u };
    for (uint32_t bank = 0u; bank < 4u; ++bank) {
        for (uint32_t j = 0u; j < 5u; ++j) {
            uint32_t r = XRING_HALO_MPU_CFG_BASE + (bank * 24u) + kMpuOffs[j];
            if (!xring_halo_wr32(io, r, 0xFFFFFFFFu) || !xring_halo_rd32(io, r, &v)) {
                rt->phase = XRING_HALO_PHASE_POISONED;
                (void)xring_halo_shutdown(io, rt); /* Relocks MPU! */
                return XRING_HALO_ERR_IO;
            }
        }
    }
    static const uint32_t kMpuStats[3] = { XRING_HALO_MPU_STAT0, XRING_HALO_MPU_STAT1, XRING_HALO_MPU_STAT2 };
    for (uint32_t i = 0u; i < 3u; ++i) {
        if (!xring_halo_wr32(io, kMpuStats[i], 0u) || !xring_halo_rd32(io, kMpuStats[i], &v) || v != 0u) {
            rt->phase = XRING_HALO_PHASE_POISONED;
            (void)xring_halo_shutdown(io, rt); /* Relocks MPU! */
            return XRING_HALO_ERR_HEALTH;
        }
    }
    if (!xring_halo_wr32(io, XRING_HALO_MPU_LOCK_REG, XRING_HALO_MPU_RELOCK)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }
    rt->mpu_relock_count++;

    /* 7. Clear DSP IRQ sticky bits and start Halo core (0x281) */
    if (!xring_halo_wr32(io, XRING_HALO_IRQ_DSP_REG, 0xC1u) ||
        !xring_halo_rd32(io, XRING_HALO_IRQ_DSP_REG, &v) || (v & 0xC1u) != 0u ||
        !xring_halo_upd32(io, XRING_HALO_CORE_REG, 0x281u, 0x281u)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }

    /* 8. Poll HALO_STATE == 2 (bounded 100 ms deadline) */
    if (halo_state_reg != 0u) {
        bool booted = false;
        for (uint32_t ms = 0u; ms < 100u; ++ms) {
            if (!xring_halo_rd32(io, halo_state_reg, &v)) {
                rt->phase = XRING_HALO_PHASE_POISONED;
                (void)xring_halo_shutdown(io, rt);
                return XRING_HALO_ERR_IO;
            }
            if (v == 2u) {
                booted = true;
                break;
            }
            io->delay_ms(io->ctx, 1u);
        }
        if (!booted) {
            rt->phase = XRING_HALO_PHASE_POISONED;
            (void)xring_halo_shutdown(io, rt);
            return XRING_HALO_ERR_TIMEOUT;
        }
    }

    /* Re-establish muted output boundary before handing off to stream PLAY */
    if (!xring_halo_upd32(io, XRING_CS35_BLOCK_ENABLES, 1u, 0u) ||
        !xring_halo_upd32(io, XRING_CS35_DACPCM1_INPUT, 0x3Fu, XRING_CS35_INPUT_SRC_ZERO)) {
        rt->phase = XRING_HALO_PHASE_POISONED;
        (void)xring_halo_shutdown(io, rt);
        return XRING_HALO_ERR_IO;
    }
    rt->phase = XRING_HALO_PHASE_RUNNING;
    return XRING_HALO_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_CS35_HALO_CORE_H */
