/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinAudioHalCore.h — Pure C11 CoreAudio HAL DSP, Volume Curve, Slew, TPDF Dither,
 *                        and Microphone Capture Helpers for Xiaomi Pad 7S Pro (violin / 24A446).
 *
 * Clean-room adaptation of verified upstream UniXNU-sheng#162 HAL improvements:
 *   1. 16-step speaker volume curve (-72 dB mute floor, -51..0 dB across steps 1..16, exact mute at 0)
 *      with finite-value validation and exact dB <-> scalar inversion.
 *   2. 480-frame (10 ms @ 48 kHz) linear gain slew to eliminate volume-drag zipper noise.
 *   3. Stateless deterministic TPDF 16-bit quantizer with exact-zero silence passthrough.
 *   4. Independent microphone input volume (-36..+12 dB, default 0.75 = 0 dB), decoupled
 *      input latency (20 ms) / safety offset (40 ms), and InputReady-gated saturating capture.
 */
#ifndef VIOLIN_AUDIO_HAL_CORE_H
#define VIOLIN_AUDIO_HAL_CORE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_HAL_VOL_STEPS          16.0f
#define VIOLIN_HAL_VOL_MIN_DB        -72.0f
#define VIOLIN_HAL_VOL_STEP1_DB      -51.0f
#define VIOLIN_HAL_VOL_FLOOR_SPAN_DB  21.0f /* -72 dB -> -51 dB across [0, 1/16] */
#define VIOLIN_HAL_VOL_UPPER_SPAN_DB  51.0f /* -51 dB ->   0 dB across [1/16, 1] */
#define VIOLIN_HAL_SLEW_FRAMES        480u  /* 10 ms @ 48 kHz */

#define VIOLIN_HAL_MIC_MIN_DB        -36.0f
#define VIOLIN_HAL_MIC_MAX_DB         12.0f
#define VIOLIN_HAL_MIC_SPAN_DB        48.0f
#define VIOLIN_HAL_MIC_DEFAULT_SCALAR 0.75f /* 0 dB unity */

#define VIOLIN_HAL_IN_LATENCY_FRAMES  960u  /* 2 x 480 = 20 ms decoupled from output lead */
#define VIOLIN_HAL_IN_SAFETY_FRAMES   1920u /* 4 x 480 = 40 ms */

static inline bool
violin_hal_validate_scalar(float v, float *out_clamped)
{
    if (!isfinite(v)) {
        return false;
    }
    if (out_clamped != NULL) {
        *out_clamped = (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
    }
    return true;
}

static inline float
violin_hal_vol_scalar_to_db(float scalar)
{
    if (!isfinite(scalar) || scalar <= 0.0f) {
        return VIOLIN_HAL_VOL_MIN_DB;
    }
    if (scalar >= 1.0f) {
        return 0.0f;
    }
    const float s = scalar * VIOLIN_HAL_VOL_STEPS;
    if (s <= 1.0f) {
        return VIOLIN_HAL_VOL_MIN_DB + s * VIOLIN_HAL_VOL_FLOOR_SPAN_DB;
    }
    return VIOLIN_HAL_VOL_STEP1_DB + (s - 1.0f) * (VIOLIN_HAL_VOL_UPPER_SPAN_DB / (VIOLIN_HAL_VOL_STEPS - 1.0f));
}

static inline float
violin_hal_vol_db_to_scalar(float db)
{
    if (!isfinite(db) || db <= VIOLIN_HAL_VOL_MIN_DB) {
        return 0.0f;
    }
    if (db >= 0.0f) {
        return 1.0f;
    }
    if (db <= VIOLIN_HAL_VOL_STEP1_DB) {
        const float frac = (db - VIOLIN_HAL_VOL_MIN_DB) / VIOLIN_HAL_VOL_FLOOR_SPAN_DB;
        return frac / VIOLIN_HAL_VOL_STEPS;
    }
    const float step_above = (db - VIOLIN_HAL_VOL_STEP1_DB) * ((VIOLIN_HAL_VOL_STEPS - 1.0f) / VIOLIN_HAL_VOL_UPPER_SPAN_DB);
    return (1.0f + step_above) / VIOLIN_HAL_VOL_STEPS;
}

static inline float
violin_hal_vol_linear_gain(float scalar)
{
    if (!isfinite(scalar) || scalar <= 0.0f) {
        return 0.0f;
    }
    if (scalar >= 1.0f) {
        return 1.0f;
    }
    return powf(10.0f, violin_hal_vol_scalar_to_db(scalar) / 20.0f);
}

static inline float
violin_hal_slew_gain(float start_gain, float target_gain, uint32_t frame_idx, uint32_t slew_frames)
{
    if (slew_frames == 0u || frame_idx + 1u >= slew_frames) {
        return target_gain;
    }
    const float alpha = (float)(frame_idx + 1u) / (float)slew_frames;
    return start_gain + (target_gain - start_gain) * alpha;
}

static inline uint32_t
violin_hal_splitmix32(uint32_t x)
{
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

/* Deterministic stateless TPDF 16-bit quantizer with exact-zero silence passthrough */
static inline int16_t
violin_hal_quantize_s16(float sample, uint64_t frame_pos, uint32_t channel)
{
    if (!isfinite(sample) || sample == 0.0f) {
        return 0;
    }
    if (sample >= 1.0f) {
        return 32767;
    }
    if (sample <= -1.0f) {
        return -32768;
    }
    const uint32_t seed = (uint32_t)frame_pos
                        ^ ((uint32_t)(frame_pos >> 32) * 0x9E3779B9u)
                        ^ (channel * 0x85EBCA6Bu);
    const uint32_t h = violin_hal_splitmix32(seed);
    const float u1 = (float)(h & 0xFFFFu) * (1.0f / 65536.0f);
    const float u2 = (float)(h >> 16) * (1.0f / 65536.0f);
    const float tpdf = u1 - u2; /* (-1, +1) LSB triangular PDF */
    const float scaled = sample * 32767.0f + tpdf;
    const int32_t q = (int32_t)((scaled >= 0.0f) ? (scaled + 0.5f) : (scaled - 0.5f));
    if (q > 32767) return 32767;
    if (q < -32768) return -32768;
    return (int16_t)q;
}

/* ---- Independent Microphone Input Volume (-36..+12 dB, 0.75 = 0 dB) ---- */

static inline float
violin_hal_mic_scalar_to_db(float scalar)
{
    if (!isfinite(scalar) || scalar <= 0.0f) {
        return VIOLIN_HAL_MIC_MIN_DB;
    }
    if (scalar >= 1.0f) {
        return VIOLIN_HAL_MIC_MAX_DB;
    }
    return VIOLIN_HAL_MIC_MIN_DB + scalar * VIOLIN_HAL_MIC_SPAN_DB;
}

static inline float
violin_hal_mic_db_to_scalar(float db)
{
    if (!isfinite(db) || db <= VIOLIN_HAL_MIC_MIN_DB) {
        return 0.0f;
    }
    if (db >= VIOLIN_HAL_MIC_MAX_DB) {
        return 1.0f;
    }
    return (db - VIOLIN_HAL_MIC_MIN_DB) / VIOLIN_HAL_MIC_SPAN_DB;
}

static inline float
violin_hal_mic_linear_gain(float scalar)
{
    if (!isfinite(scalar) || scalar <= 0.0f) {
        return 0.0f;
    }
    if (scalar >= 1.0f) {
        return powf(10.0f, VIOLIN_HAL_MIC_MAX_DB / 20.0f);
    }
    return powf(10.0f, violin_hal_mic_scalar_to_db(scalar) / 20.0f);
}

static inline bool
violin_hal_mic_read_frames(uint32_t ctrl_state,
                           uint32_t input_ready_bit,
                           const int16_t *ring,
                           uint32_t ring_frames,
                           uint64_t written,
                           uint64_t sample_time,
                           float gain,
                           float *dst,
                           uint32_t frames,
                           uint32_t *out_misses)
{
    if (dst == NULL || frames == 0u) {
        return false;
    }
    if ((ctrl_state & input_ready_bit) == 0u || ring == NULL || ring_frames == 0u) {
        for (uint32_t i = 0u; i < frames; ++i) {
            dst[i] = 0.0f;
        }
        if (out_misses != NULL) {
            (*out_misses)++;
        }
        return false;
    }
    if (!isfinite(gain) || gain < 0.0f) {
        gain = 0.0f;
    }
    const bool missed = (sample_time > written) || ((written - sample_time) < (uint64_t)frames);
    if (missed && out_misses != NULL) {
        (*out_misses)++;
    }
    const float scale = gain * (1.0f / 32768.0f);
    for (uint32_t i = 0u; i < frames; ++i) {
        const uint64_t t = sample_time + (uint64_t)i;
        if (t < written) {
            float v = (float)ring[t % (uint64_t)ring_frames] * scale;
            if (v > 1.0f) v = 1.0f;
            else if (v < -1.0f) v = -1.0f;
            dst[i] = v;
        } else {
            dst[i] = 0.0f;
        }
    }
    return !missed;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_AUDIO_HAL_CORE_H */
