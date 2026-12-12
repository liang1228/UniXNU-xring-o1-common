/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringCoreAudioClockCore.h — Pure C11 Freestanding XRING O1 38.4 MHz CNTFRQ_EL0 vs
 *                             iPadOS CoreAudio 24 MHz Host Clock Compensation Math,
 *                             IEEE-754 Binary64 Bit-Pattern Encoder, AArch64 adrp+ldr d0
 *                             Decoder, and 128-bit Zero-Timestamp Anchor Progression.
 *
 * Verified verbatim against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§3.3, §4.3, §5.3)
 *   - scratch/audit-sources/audio/sheng-main/package/ShengAudioService.cpp (lines 30-70)
 *   - scratch/audit-sources/audio/sheng-main/hal/ShengAudioPlugIn.c (lines 80-110, 596-610)
 *   - source/UniXNU-xring-o1-common/dts/xring-o1.dtsi (CNTFRQ_EL0 = 38,400,000 Hz)
 *
 * Zero floating-point instructions required: 100% pure integer / 128-bit fixed-point C11
 * safe for EL1 kernel freestanding builds (-ffreestanding, no VFP/NEON register clobber).
 */
#ifndef XRING_COREAUDIO_CLOCK_CORE_H
#define XRING_COREAUDIO_CLOCK_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Verified Host Clock Constants ---- */
#define XRING_APPLE_HOST_CLOCK_HZ        24000000ULL
#define XRING_O1_CNTFRQ_HZ               38400000ULL
#define XRING_SHENG_CNTFRQ_HZ            19200000ULL
#define XRING_AUDIO_SAMPLE_RATE_48KHZ    48000ULL

/* Exact IEEE-754 binary64 bit patterns */
#define XRING_F64_BITS_24MHZ             0x4176E36000000000ULL /* 24000000.0 */
#define XRING_F64_BITS_38_4MHZ           0x41824F8000000000ULL /* 38400000.0 */
#define XRING_F64_BITS_19_2MHZ           0x41724F8000000000ULL /* 19200000.0 */

/* Exact compensated tick rate on XRING O1: 38,400,000 / 48,000 = 800 ticks/frame (0 remainder!) */
#define XRING_O1_TICKS_PER_FRAME_48K     800ULL
#define XRING_O1_TICKS_PER_FRAME_Q32_48K (800ULL << 32) /* 0x0000032000000000ULL */

/* Dyld shared-cache VA fence from ShengAudioService.cpp:36 */
#define XRING_DYLD_SHARED_VA_MIN         0x180000000ULL
#define XRING_DYLD_SHARED_VA_MAX         0x400000000ULL

/* 24-hour reference frame count at 48 kHz: 86,400 * 48,000 = 4,147,200,000 frames */
#define XRING_AUDIO_FRAMES_24H_48K       4147200000ULL

typedef enum {
    XRING_CLK_OK = 0,
    XRING_CLK_ERR_ARG = -1,
    XRING_CLK_ERR_INSN = -2,
    XRING_CLK_ERR_VA_FENCE = -3,
    XRING_CLK_ERR_VALUE_MISMATCH = -4,
    XRING_CLK_ERR_SEQ_BUSY = -5
} xring_clk_status_t;

typedef struct {
    uint64_t expected_cycle_ns;          /* e.g. 21,333,333 ns for 1024 frames @ 48 kHz */
    uint64_t uncomp_coreaudio_ticks;     /* e.g. 512,000 ticks (1024 * 24e6 / 48e3) */
    uint64_t actual_uncomp_cycle_ns;     /* e.g. 13,333,333 ns on 38.4 MHz (-37.5%) */
    uint64_t comp_cycle_ticks;           /* e.g. 819,200 ticks (1024 * 800) */
    uint64_t actual_comp_cycle_ns;       /* e.g. 21,333,333 ns (0% error!) */
    uint32_t ratio_milli;                /* apple_hz * 1000 / hw_hz -> 625 (0.625) */
    int32_t  duration_delta_permille;    /* (ratio_milli - 1000) -> -375 (-37.5%) */
    uint32_t effective_rate_milli;       /* hw_hz * 1000 / apple_hz -> 1600 (1.6x) */
} xring_clk_distortion_t;

typedef struct {
    uint64_t sample_time_frames;
    uint64_t host_time_ticks;
    uint64_t wraps;
    uint64_t seed;
} xring_zero_timestamp_t;

/*
 * Pure-integer unsigned 64-bit -> IEEE-754 binary64 bit-pattern converter
 * (no FPU instructions; exact for all positive integers up to 2^53).
 * Generalizes ShengAudioService.cpp:56-57 cleanly for any non-zero <= 2^53 integer.
 */
static inline xring_clk_status_t xring_clk_u64_to_f64_bits(uint64_t val, uint64_t *out_bits)
{
    if (out_bits == NULL) {
        return XRING_CLK_ERR_ARG;
    }
    if (val == 0ULL) {
        *out_bits = 0ULL;
        return XRING_CLK_OK;
    }
    if (val > (1ULL << 53)) {
        return XRING_CLK_ERR_ARG; /* Refuse precision-losing >53-bit inputs */
    }
    uint32_t top = 63u - (uint32_t)__builtin_clzll(val);
    uint64_t exp = (uint64_t)(1023u + top);
    uint64_t frac = (top <= 52u)
                  ? ((val << (52u - top)) & ((1ULL << 52) - 1ULL))
                  : ((val >> (top - 52u)) & ((1ULL << 52) - 1ULL));
    *out_bits = (exp << 52) | frac;
    return XRING_CLK_OK;
}

/*
 * Freestanding 128-bit unsigned division (q = num / den) without emitting __udivti3,
 * ensuring zero compiler-rt / libgcc dependencies in baremetal or XNU kernel builds.
 */
static inline __uint128_t xring_clk_u128_div(__uint128_t num, __uint128_t den)
{
    if (den == 0u || num < den) {
        return 0u;
    }
    if (num <= (__uint128_t)UINT64_MAX && den <= (__uint128_t)UINT64_MAX) {
        return (__uint128_t)((uint64_t)num / (uint64_t)den);
    }
    __uint128_t q = 0u;
    __uint128_t r = 0u;
    for (int bit = 127; bit >= 0; --bit) {
        r = (r << 1) | ((num >> (unsigned)bit) & 1u);
        if (r >= den) {
            r -= den;
            q |= ((__uint128_t)1u << (unsigned)bit);
        }
    }
    return q;
}

/* Exact Q32.32 ticks-per-frame calculation + integer-divisibility check */
static inline xring_clk_status_t xring_clk_ticks_per_frame_q32(uint64_t cntfrq_hz,
                                                               uint64_t sample_rate_hz,
                                                               uint64_t *out_q32,
                                                               bool *out_exact_integer)
{
    if (cntfrq_hz == 0ULL || sample_rate_hz == 0ULL || out_q32 == NULL) {
        return XRING_CLK_ERR_ARG;
    }
    __uint128_t num = ((__uint128_t)cntfrq_hz) << 32;
    __uint128_t q = xring_clk_u128_div(num, (__uint128_t)sample_rate_hz);
    if (q > (__uint128_t)UINT64_MAX) {
        return XRING_CLK_ERR_ARG;
    }
    *out_q32 = (uint64_t)q;
    if (out_exact_integer != NULL) {
        *out_exact_integer = ((cntfrq_hz % sample_rate_hz) == 0ULL);
    }
    return XRING_CLK_OK;
}

/* Compute exact drift in host ticks after `frames` audio frames using Q32.32 fixed-point */
static inline uint64_t xring_clk_q32_frames_to_ticks(uint64_t frames, uint64_t ticks_per_frame_q32)
{
    __uint128_t prod = (__uint128_t)frames * (__uint128_t)ticks_per_frame_q32;
    return (uint64_t)(prod >> 32);
}

/* Quantify uncompensated 24 MHz CoreAudio assumption vs actual hardware CNTFRQ_EL0 */
static inline xring_clk_status_t xring_clk_analyze_distortion(uint64_t hw_cntfrq_hz,
                                                              uint64_t apple_assumed_hz,
                                                              uint64_t sample_rate_hz,
                                                              uint64_t io_cycle_frames,
                                                              xring_clk_distortion_t *out)
{
    if (hw_cntfrq_hz == 0ULL || apple_assumed_hz == 0ULL || sample_rate_hz == 0ULL ||
        io_cycle_frames == 0ULL || out == NULL) {
        return XRING_CLK_ERR_ARG;
    }
    out->expected_cycle_ns      = (uint64_t)xring_clk_u128_div((__uint128_t)io_cycle_frames * 1000000000ULL, (__uint128_t)sample_rate_hz);
    out->uncomp_coreaudio_ticks = (uint64_t)xring_clk_u128_div((__uint128_t)io_cycle_frames * (__uint128_t)apple_assumed_hz, (__uint128_t)sample_rate_hz);
    out->actual_uncomp_cycle_ns = (uint64_t)xring_clk_u128_div((__uint128_t)out->uncomp_coreaudio_ticks * 1000000000ULL, (__uint128_t)hw_cntfrq_hz);
    out->comp_cycle_ticks       = (uint64_t)xring_clk_u128_div((__uint128_t)io_cycle_frames * (__uint128_t)hw_cntfrq_hz, (__uint128_t)sample_rate_hz);
    out->actual_comp_cycle_ns   = (uint64_t)xring_clk_u128_div((__uint128_t)out->comp_cycle_ticks * 1000000000ULL, (__uint128_t)hw_cntfrq_hz);
    out->ratio_milli            = (uint32_t)((apple_assumed_hz * 1000ULL) / hw_cntfrq_hz);
    out->duration_delta_permille = (int32_t)out->ratio_milli - 1000;
    out->effective_rate_milli   = (uint32_t)((hw_cntfrq_hz * 1000ULL) / apple_assumed_hz);
    return XRING_CLK_OK;
}

/*
 * Decode AArch64 `adrp Xd, #page ; ldr d0, [Xd, #imm12*8]` from AudioGetHostClockFrequency
 * (ShengAudioPlugIn.c:99-106). Validates matching base register and signed 21-bit page delta.
 */
static inline xring_clk_status_t xring_clk_decode_adrp_ldr_d0(uint64_t func_pc,
                                                              uint32_t adrp_insn,
                                                              uint32_t ldr_insn,
                                                              uint64_t *out_const_va)
{
    if (out_const_va == NULL || (func_pc & 0x3ULL) != 0ULL) {
        return XRING_CLK_ERR_ARG;
    }
    /* adrp: op=1 (bit 31), bits[28:24]=10000 -> mask 0x9F000000 == 0x90000000 */
    if ((adrp_insn & 0x9F000000u) != 0x90000000u) {
        return XRING_CLK_ERR_INSN;
    }
    /* ldr Dt, [Xn, #pimm]: bits[31:22]=1111110101 -> mask 0xFFC00000 == 0xFD400000, Rt == d0 (0) */
    if ((ldr_insn & 0xFFC00000u) != 0xFD400000u || (ldr_insn & 0x1Fu) != 0u) {
        return XRING_CLK_ERR_INSN;
    }
    uint32_t rd = adrp_insn & 0x1Fu;
    uint32_t rn = (ldr_insn >> 5) & 0x1Fu;
    if (rd != rn || rd == 31u) {
        return XRING_CLK_ERR_INSN;
    }

    int64_t imm21 = (int64_t)((((adrp_insn >> 5) & 0x7FFFFu) << 2) | ((adrp_insn >> 29) & 0x3u));
    if ((imm21 & (1LL << 20)) != 0LL) {
        imm21 -= (1LL << 21);
    }
    uint64_t page_base = (func_pc & ~0xFFFULL) + (uint64_t)(imm21 * 4096LL);
    uint64_t imm_off = (uint64_t)((ldr_insn >> 10) & 0xFFFu) * 8ULL;
    *out_const_va = page_base + imm_off;
    return XRING_CLK_OK;
}

/* Kernel-side dyld shared-cache host-clock patch safety fence (ShengAudioService.cpp:31-65) */
static inline xring_clk_status_t xring_clk_validate_patch_target(uint64_t target_va,
                                                                 uint64_t seen_bits,
                                                                 uint64_t target_hz,
                                                                 uint64_t *out_new_bits)
{
    if (out_new_bits == NULL || target_hz == 0ULL) {
        return XRING_CLK_ERR_ARG;
    }
    if ((target_va & 0x7ULL) != 0ULL ||
        target_va < XRING_DYLD_SHARED_VA_MIN ||
        target_va >= XRING_DYLD_SHARED_VA_MAX) {
        return XRING_CLK_ERR_VA_FENCE;
    }
    uint64_t new_bits = 0ULL;
    xring_clk_status_t st = xring_clk_u64_to_f64_bits(target_hz, &new_bits);
    if (st != XRING_CLK_OK) {
        return st;
    }
    /* Only overwrite untouched Apple 24 MHz literal or idempotently re-confirm already-patched value */
    if (seen_bits != XRING_F64_BITS_24MHZ && seen_bits != new_bits) {
        return XRING_CLK_ERR_VALUE_MISMATCH;
    }
    *out_new_bits = new_bits;
    return XRING_CLK_OK;
}

/*
 * Pure 128-bit integer CoreAudio GetZeroTimeStamp anchor progression
 * (ShengAudioPlugIn.c:596-610). Guarantees zero fractional drift over 24+ hours at 38.4 MHz / 48 kHz.
 */
static inline xring_clk_status_t xring_clk_get_zero_timestamp(uint64_t anchor_host,
                                                              uint64_t zero_origin_frames,
                                                              uint64_t zero_period_frames,
                                                              uint64_t ticks_per_frame_q32,
                                                              uint64_t now_host,
                                                              uint32_t seq,
                                                              uint64_t zero_seed,
                                                              xring_zero_timestamp_t *out_ts)
{
    if (out_ts == NULL || zero_period_frames == 0ULL || ticks_per_frame_q32 == 0ULL) {
        return XRING_CLK_ERR_ARG;
    }
    if ((seq & 1u) != 0u) {
        return XRING_CLK_ERR_SEQ_BUSY; /* Anchor update in progress */
    }

    uint64_t origin_ticks = xring_clk_q32_frames_to_ticks(zero_origin_frames, ticks_per_frame_q32);
    uint64_t origin_host = anchor_host + origin_ticks;
    __uint128_t period_ticks_q32 = (__uint128_t)zero_period_frames * (__uint128_t)ticks_per_frame_q32;

    uint64_t wraps = 0ULL;
    if (now_host > origin_host) {
        if ((ticks_per_frame_q32 & 0xFFFFFFFFULL) == 0ULL) {
            uint64_t period_ticks = zero_period_frames * (ticks_per_frame_q32 >> 32);
            wraps = (period_ticks != 0ULL) ? ((now_host - origin_host) / period_ticks) : 0ULL;
        } else {
            __uint128_t elapsed_q32 = ((__uint128_t)(now_host - origin_host)) << 32;
            wraps = (uint64_t)xring_clk_u128_div(elapsed_q32, period_ticks_q32);
        }
    }

    out_ts->wraps = wraps;
    out_ts->sample_time_frames = zero_origin_frames + (wraps * zero_period_frames);
    out_ts->host_time_ticks = origin_host + (uint64_t)(((__uint128_t)wraps * period_ticks_q32) >> 32);
    out_ts->seed = 1ULL + (uint64_t)(seq / 2u) + zero_seed;
    return XRING_CLK_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_COREAUDIO_CLOCK_CORE_H */
