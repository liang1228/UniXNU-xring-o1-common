/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringAudioRingCore.h — Pure C11 Freestanding Lock-Free Single-Producer /
 *                        Single-Consumer (SPSC) Period PCM Ring Buffer for
 *                        XRING O1 48 kHz / 4-Channel Playback & Capture.
 *
 * Verified against:
 *   - outputs/ro-prep-audio-pwrkey-venc-pm-20261204/01-audio-audit.md (§2.5, §3.1, §4.4, §5.3)
 *   - scratch/audit-sources/audio/sheng-main/package/ShengAudioAbi.h
 *   - scratch/audit-sources/audio/android/xring-modules/drivers/audio/asoc/fk-dai-be.h (S16_LE / S24_LE / S32_LE)
 *
 * Properties:
 *   - Zero libc calls (no memcpy/memset/malloc); compiles under -ffreestanding aarch64-none-elf.
 *   - Lock-free SPSC acquire/release atomic 64-bit monotonic frame cursors (no full/empty ambiguity).
 *   - Exact 4-byte & frame-size alignment guards.
 *   - Playback underrun zero-fill mute (eliminates stale ring replay / pop).
 *   - Capture overrun drop accounting (preserves SPSC invariant write_pos - read_pos <= capacity).
 */
#ifndef XRING_AUDIO_RING_CORE_H
#define XRING_AUDIO_RING_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XRING_AUDIO_RING_RATE_48KHZ      48000u
#define XRING_AUDIO_RING_CHANNELS_4CH    4u
#define XRING_AUDIO_RING_PERIOD_10MS     480u   /* 10 ms @ 48 kHz */
#define XRING_AUDIO_RING_COREAUDIO_CAP   65536u /* ShengAudioAbi.h default ring */

typedef enum {
    XRING_PCM_FMT_S16_LE  = 0, /* 2 bytes/sample (e.g. XR_TDM9_TX 4ch = 8 B/frame) */
    XRING_PCM_FMT_S24_LE  = 1, /* 24-bit in 4-byte container (4ch = 16 B/frame) */
    XRING_PCM_FMT_S32_LE  = 2, /* 32-bit container (4ch = 16 B/frame) */
    XRING_PCM_FMT_S24_3LE = 3  /* Packed 24-bit 3 bytes/sample (4ch = 12 B/frame) */
} xring_pcm_fmt_t;

typedef enum {
    XRING_RING_OK = 0,
    XRING_RING_UNDERRUN = 1, /* Playback read completed with zero-filled silence tail */
    XRING_RING_OVERRUN = 2,  /* Producer dropped tail frames due to full ring */
    XRING_RING_ERR_ARG = -1,
    XRING_RING_ERR_ALIGN = -2,
    XRING_RING_ERR_OVERFLOW = -3,
    XRING_RING_ERR_FULL = -4,
    XRING_RING_ERR_EMPTY = -5
} xring_ring_status_t;

typedef struct {
    uint8_t *buf;
    size_t   buf_bytes;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t sample_bytes;
    uint32_t frame_bytes;
    uint32_t period_frames;
    uint32_t period_count;
    uint32_t capacity_frames;
    uint64_t write_frames;    /* Monotonic producer cursor (atomic release/acquire) */
    uint64_t read_frames;     /* Monotonic consumer cursor (atomic release/acquire) */
    uint64_t underrun_events;
    uint64_t underrun_frames;
    uint64_t overrun_events;
    uint64_t overrun_frames;
} xring_audio_ring_t;

static inline uint32_t xring_pcm_fmt_container_bytes(xring_pcm_fmt_t fmt)
{
    switch (fmt) {
    case XRING_PCM_FMT_S16_LE:  return 2u;
    case XRING_PCM_FMT_S24_LE:  return 4u;
    case XRING_PCM_FMT_S32_LE:  return 4u;
    case XRING_PCM_FMT_S24_3LE: return 3u;
    default:                    return 0u;
    }
}

static inline void xring_ring_copy(uint8_t *dst, const uint8_t *src, size_t len)
{
    for (size_t i = 0u; i < len; ++i) {
        dst[i] = src[i];
    }
}

static inline void xring_ring_zero(uint8_t *dst, size_t len)
{
    for (size_t i = 0u; i < len; ++i) {
        dst[i] = 0u;
    }
}

/*
 * Initialize an SPSC period ring buffer over caller-supplied memory.
 * Enforces 4-byte buffer alignment, 4-byte frame alignment, and exact capacity bounds.
 */
static inline xring_ring_status_t xring_audio_ring_init(xring_audio_ring_t *r,
                                                        void *buf,
                                                        size_t buf_bytes,
                                                        uint32_t sample_rate,
                                                        uint32_t channels,
                                                        xring_pcm_fmt_t fmt,
                                                        uint32_t period_frames,
                                                        uint32_t period_count)
{
    if (r == NULL || buf == NULL || sample_rate == 0u || channels == 0u ||
        channels > 16u || period_frames == 0u || period_count == 0u) {
        return XRING_RING_ERR_ARG;
    }
    uint32_t sbytes = xring_pcm_fmt_container_bytes(fmt);
    if (sbytes == 0u) {
        return XRING_RING_ERR_ARG;
    }
    if ((((uintptr_t)buf) & 0x3u) != 0u) {
        return XRING_RING_ERR_ALIGN;
    }

    uint32_t fbytes = channels * sbytes;
    if ((fbytes & 0x3u) != 0u) {
        return XRING_RING_ERR_ALIGN;
    }
    if (period_frames > (UINT32_MAX / period_count)) {
        return XRING_RING_ERR_OVERFLOW;
    }
    uint32_t cap_frames = period_frames * period_count;
    if ((uint64_t)cap_frames > (SIZE_MAX / (uint64_t)fbytes)) {
        return XRING_RING_ERR_OVERFLOW;
    }
    size_t req_bytes = (size_t)cap_frames * (size_t)fbytes;
    if (buf_bytes < req_bytes || (buf_bytes % (size_t)fbytes) != 0u) {
        return XRING_RING_ERR_ALIGN;
    }

    r->buf = (uint8_t *)buf;
    r->buf_bytes = req_bytes;
    r->sample_rate = sample_rate;
    r->channels = channels;
    r->sample_bytes = sbytes;
    r->frame_bytes = fbytes;
    r->period_frames = period_frames;
    r->period_count = period_count;
    r->capacity_frames = cap_frames;
    __atomic_store_n(&r->write_frames, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&r->read_frames, 0ULL, __ATOMIC_RELAXED);
    r->underrun_events = 0ULL;
    r->underrun_frames = 0ULL;
    r->overrun_events = 0ULL;
    r->overrun_frames = 0ULL;
    xring_ring_zero(r->buf, req_bytes);
    return XRING_RING_OK;
}

static inline xring_ring_status_t xring_audio_ring_validate_xfer(const xring_audio_ring_t *r,
                                                                 const void *ptr,
                                                                 size_t byte_len,
                                                                 uint32_t *out_frames)
{
    if (r == NULL || r->buf == NULL || r->frame_bytes == 0u || ptr == NULL) {
        return XRING_RING_ERR_ARG;
    }
    if ((((uintptr_t)ptr) & 0x3u) != 0u) {
        return XRING_RING_ERR_ALIGN;
    }
    if ((byte_len & 0x3u) != 0u || (byte_len % (size_t)r->frame_bytes) != 0u) {
        return XRING_RING_ERR_ALIGN;
    }
    size_t frames = byte_len / (size_t)r->frame_bytes;
    if (frames > UINT32_MAX) {
        return XRING_RING_ERR_OVERFLOW;
    }
    if (out_frames != NULL) {
        *out_frames = (uint32_t)frames;
    }
    return XRING_RING_OK;
}

static inline uint32_t xring_audio_ring_available_frames(const xring_audio_ring_t *r)
{
    if (r == NULL || r->capacity_frames == 0u) {
        return 0u;
    }
    uint64_t w = __atomic_load_n(&r->write_frames, __ATOMIC_ACQUIRE);
    uint64_t rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
    if (w <= rd) {
        return 0u;
    }
    uint64_t diff = w - rd;
    return (diff > (uint64_t)r->capacity_frames) ? r->capacity_frames : (uint32_t)diff;
}

static inline uint32_t xring_audio_ring_free_frames(const xring_audio_ring_t *r)
{
    if (r == NULL || r->capacity_frames == 0u) {
        return 0u;
    }
    uint32_t avail = xring_audio_ring_available_frames(r);
    return r->capacity_frames - avail;
}

static inline void xring_audio_ring_reset(xring_audio_ring_t *r)
{
    if (r == NULL || r->buf == NULL) {
        return;
    }
    __atomic_store_n(&r->write_frames, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&r->read_frames, 0ULL, __ATOMIC_RELEASE);
    xring_ring_zero(r->buf, r->buf_bytes);
}

/*
 * Producer write (lock-free SPSC):
 *   - Copies up to free_frames across ring wrap-around.
 *   - If req_frames > free_frames:
 *       * drop_on_overrun == true: writes free_frames, drops remainder, accounts overrun_events & overrun_frames,
 *         returns XRING_RING_OVERRUN.
 *       * drop_on_overrun == false: if free_frames == 0 returns XRING_RING_ERR_FULL without modifying ring;
 *         else writes free_frames and returns XRING_RING_OVERRUN with dropped remainder accounted.
 */
static inline xring_ring_status_t xring_audio_ring_write(xring_audio_ring_t *r,
                                                         const void *src,
                                                         size_t src_bytes,
                                                         bool drop_on_overrun,
                                                         uint32_t *out_written_frames)
{
    uint32_t req_frames = 0u;
    xring_ring_status_t vst = xring_audio_ring_validate_xfer(r, src, src_bytes, &req_frames);
    if (vst != XRING_RING_OK) {
        return vst;
    }
    if (out_written_frames != NULL) {
        *out_written_frames = 0u;
    }
    if (req_frames == 0u) {
        return XRING_RING_OK;
    }

    uint64_t w = __atomic_load_n(&r->write_frames, __ATOMIC_RELAXED);
    uint64_t rd = __atomic_load_n(&r->read_frames, __ATOMIC_ACQUIRE);
    uint64_t used = (w >= rd) ? (w - rd) : 0ULL;
    uint32_t free_f = (used >= (uint64_t)r->capacity_frames)
                    ? 0u
                    : (uint32_t)((uint64_t)r->capacity_frames - used);

    if (free_f == 0u && !drop_on_overrun) {
        r->overrun_events++;
        r->overrun_frames += req_frames;
        return XRING_RING_ERR_FULL;
    }

    uint32_t to_write = (req_frames <= free_f) ? req_frames : free_f;
    uint32_t dropped = req_frames - to_write;

    if (to_write > 0u) {
        uint32_t pos = (uint32_t)(w % (uint64_t)r->capacity_frames);
        uint32_t first = r->capacity_frames - pos;
        if (first > to_write) {
            first = to_write;
        }
        uint32_t second = to_write - first;

        const uint8_t *s = (const uint8_t *)src;
        size_t first_bytes = (size_t)first * (size_t)r->frame_bytes;
        xring_ring_copy(r->buf + ((size_t)pos * (size_t)r->frame_bytes), s, first_bytes);
        if (second > 0u) {
            xring_ring_copy(r->buf, s + first_bytes, (size_t)second * (size_t)r->frame_bytes);
        }

        __atomic_store_n(&r->write_frames, w + (uint64_t)to_write, __ATOMIC_RELEASE);
    }

    if (out_written_frames != NULL) {
        *out_written_frames = to_write;
    }
    if (dropped > 0u) {
        r->overrun_events++;
        r->overrun_frames += (uint64_t)dropped;
        return XRING_RING_OVERRUN;
    }
    return XRING_RING_OK;
}

/*
 * Consumer read (lock-free SPSC):
 *   - Copies up to available_frames across ring wrap-around.
 *   - If available < req_frames:
 *       * zero_fill_underrun == true (playback): copies available frames, zero-fills remaining
 *         (req_frames - avail) frames to silence, increments underrun_events & underrun_frames,
 *         returns XRING_RING_UNDERRUN.
 *       * zero_fill_underrun == false (capture): copies available frames; returns XRING_RING_ERR_EMPTY
 *         if available == 0, else XRING_RING_OK.
 */
static inline xring_ring_status_t xring_audio_ring_read(xring_audio_ring_t *r,
                                                        void *dst,
                                                        size_t dst_bytes,
                                                        bool zero_fill_underrun,
                                                        uint32_t *out_valid_frames)
{
    uint32_t req_frames = 0u;
    xring_ring_status_t vst = xring_audio_ring_validate_xfer(r, dst, dst_bytes, &req_frames);
    if (vst != XRING_RING_OK) {
        return vst;
    }
    if (out_valid_frames != NULL) {
        *out_valid_frames = 0u;
    }
    if (req_frames == 0u) {
        return XRING_RING_OK;
    }

    uint64_t rd = __atomic_load_n(&r->read_frames, __ATOMIC_RELAXED);
    uint64_t w = __atomic_load_n(&r->write_frames, __ATOMIC_ACQUIRE);
    uint64_t avail64 = (w > rd) ? (w - rd) : 0ULL;
    uint32_t avail = (avail64 > (uint64_t)r->capacity_frames) ? r->capacity_frames : (uint32_t)avail64;

    if (avail == 0u && !zero_fill_underrun) {
        return XRING_RING_ERR_EMPTY;
    }

    uint32_t to_read = (req_frames <= avail) ? req_frames : avail;
    uint32_t missing = req_frames - to_read;
    uint8_t *d = (uint8_t *)dst;

    if (to_read > 0u) {
        uint32_t pos = (uint32_t)(rd % (uint64_t)r->capacity_frames);
        uint32_t first = r->capacity_frames - pos;
        if (first > to_read) {
            first = to_read;
        }
        uint32_t second = to_read - first;

        size_t first_bytes = (size_t)first * (size_t)r->frame_bytes;
        xring_ring_copy(d, r->buf + ((size_t)pos * (size_t)r->frame_bytes), first_bytes);
        if (second > 0u) {
            xring_ring_copy(d + first_bytes, r->buf, (size_t)second * (size_t)r->frame_bytes);
        }

        __atomic_store_n(&r->read_frames, rd + (uint64_t)to_read, __ATOMIC_RELEASE);
    }

    if (out_valid_frames != NULL) {
        *out_valid_frames = to_read;
    }

    if (missing > 0u && zero_fill_underrun) {
        size_t valid_bytes = (size_t)to_read * (size_t)r->frame_bytes;
        size_t zero_bytes = (size_t)missing * (size_t)r->frame_bytes;
        xring_ring_zero(d + valid_bytes, zero_bytes);
        r->underrun_events++;
        r->underrun_frames += (uint64_t)missing;
        return XRING_RING_UNDERRUN;
    }
    return XRING_RING_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_AUDIO_RING_CORE_H */
