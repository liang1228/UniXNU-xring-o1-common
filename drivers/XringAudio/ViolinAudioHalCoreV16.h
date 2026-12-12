/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinAudioHalCoreV16.h — Layer 1 UniXNU-sheng#162 Aligned HAL Mix/Slew Helpers (v1.6)
 *
 * Clean-room fixes aligned with UniXNU-sheng/hal/ShengAudioPlugIn.c:732-763:
 *   1. Lazy per-thread sPrevGain initialization (< 0 -> targetGain) eliminates any
 *      full-scale 0 dB first-cycle transient when the user sets volume < 1.0 before StartIO.
 *   2. Exact 480-frame (10 ms @ 48 kHz) gain slew continuity across both short (< 480)
 *      and long (> 480) IO buffer sizes.
 *   3. Exact-silence passthrough during multi-context ring mixing: when a silent IO
 *      context (src == 0 or gain == 0) overlaps an active context's ring frames, existing
 *      samples are preserved untouched without re-quantization or extra TPDF noise.
 */
#ifndef VIOLIN_AUDIO_HAL_CORE_V16_H
#define VIOLIN_AUDIO_HAL_CORE_V16_H

#include "ViolinAudioHalCore.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline void
violin_hal_v16_mix_write_frames(int16_t *ring_stereo,
                                uint32_t ring_frames,
                                const float *src_stereo,
                                uint64_t start_sample_time,
                                uint32_t frames,
                                float target_gain,
                                float *io_prev_gain)
{
    if (ring_stereo == NULL || src_stereo == NULL || ring_frames == 0u || frames == 0u) {
        return;
    }
    if (!isfinite(target_gain) || target_gain < 0.0f) {
        target_gain = 0.0f;
    }
    float start_gain = target_gain;
    if (io_prev_gain != NULL) {
        if (!isfinite(*io_prev_gain) || *io_prev_gain < 0.0f) {
            *io_prev_gain = target_gain;
        }
        start_gain = *io_prev_gain;
    }

    const float inv_slew = 1.0f / (float)VIOLIN_HAL_SLEW_FRAMES;
    uint64_t t = start_sample_time;
    for (uint32_t i = 0u; i < frames; ++i, ++t) {
        float g = target_gain;
        if (start_gain != target_gain) {
            const float ramp = (float)(i + 1u) * inv_slew;
            g = (ramp >= 1.0f) ? target_gain : (start_gain + (target_gain - start_gain) * ramp);
        }
        int16_t *dst = ring_stereo + 2u * (t % (uint64_t)ring_frames);
        const float sl = src_stereo[2u * i + 0u];
        const float sr = src_stereo[2u * i + 1u];
        if (sl != 0.0f && g > 0.0f) {
            const float l = (float)dst[0] * (1.0f / 32767.0f) + sl * g;
            dst[0] = violin_hal_quantize_s16(l, t, 0u);
        }
        if (sr != 0.0f && g > 0.0f) {
            const float r = (float)dst[1] * (1.0f / 32767.0f) + sr * g;
            dst[1] = violin_hal_quantize_s16(r, t, 1u);
        }
    }

    if (io_prev_gain != NULL) {
        if (frames >= VIOLIN_HAL_SLEW_FRAMES || start_gain == target_gain) {
            *io_prev_gain = target_gain;
        } else {
            *io_prev_gain = start_gain + (target_gain - start_gain) * ((float)frames * inv_slew);
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_AUDIO_HAL_CORE_V16_H */
