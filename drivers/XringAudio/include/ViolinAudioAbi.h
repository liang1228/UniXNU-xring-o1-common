/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinAudioAbi.h — Shared ABI between Kernel ViolinAudioService (IOService + IOUserClient)
 *                    and Userspace CoreAudio HAL Bundle ViolinAudioPlugIn.driver.
 *
 * Adapted for Xiaomi Pad 7S Pro (violin / XRING O1 / iPadOS 27.0.1 24A446 arm64e):
 *   - Hardware timer: 38.4 MHz CNTFRQ_EL0 -> exact 800 ticks/frame @ 48 kHz (Q32.32 = 800 << 32).
 *   - CoreAudio 24 MHz host-clock constant at 24A446 unslid VA 0x229a6f3d8 -> patched to 38.4 MHz.
 *   - Read-only / opt-in evaluation probes for AudioToolbox (0x1b20055d0) & AudioToolboxCore (0x19f044f70).
 *   - RED-7: Userspace plug-in MUST NEVER call AudioConvertHostTimeToNanos / AudioConvertNanosToHostTime.
 */
#ifndef VIOLIN_AUDIO_ABI_H
#define VIOLIN_AUDIO_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_AUDIO_SERVICE_CLASS       "ViolinAudioService"
#define VIOLIN_AUDIO_UC_CLASS            "ViolinAudioUserClient"
#define VIOLIN_AUDIO_MAGIC               0x564C4155u /* 'VLAU' */
#define VIOLIN_AUDIO_VERSION             1u
#define VIOLIN_AUDIO_RATE                48000u
#define VIOLIN_AUDIO_OUT_CHANNELS        2u
#define VIOLIN_AUDIO_IN_CHANNELS         1u
#define VIOLIN_AUDIO_PERIOD_FRAMES       480u   /* 10 ms @ 48 kHz */
#define VIOLIN_AUDIO_RING_FRAMES         65536u /* 1.365 s shared ring */
#define VIOLIN_AUDIO_DEFAULT_LEAD_FRAMES (4u * VIOLIN_AUDIO_PERIOD_FRAMES)

/* 24A446 dyld_shared_cache unslid VAs (verified in abi-24a446-offline-audit.md §2.1) */
#define VIOLIN_24A446_COREAUDIO_CONST_VA       0x229A6F3D8ULL
#define VIOLIN_24A446_AUDIOTOOLBOX_CONST_VA    0x1B20055D0ULL
#define VIOLIN_24A446_AUDIOTOOLBOXCORE_CONST_VA 0x19F044F70ULL

enum {
    ViolinAudioMemoryControl = 0,
    ViolinAudioMemoryOutput  = 1,
    ViolinAudioMemoryInput   = 2
};

enum {
    ViolinAudioStartOutput     = 0,
    ViolinAudioStopOutput      = 1,
    ViolinAudioStartInput      = 2,
    ViolinAudioStopInput       = 3,
    ViolinAudioSetHostClock    = 4, /* scalarIn[0] = slid VA of CoreAudio 24 MHz const */
    ViolinAudioProbeClockPools = 5  /* scalarIn[0..1] = slid VAs of AudioToolbox & AudioToolboxCore consts */
};

enum {
    ViolinAudioOutputRunning = 1u << 0,
    ViolinAudioInputRunning  = 1u << 1,
    ViolinAudioOutputReady   = 1u << 2,
    ViolinAudioInputReady    = 1u << 3,
    ViolinAudioHwActive      = 1u << 4,
    ViolinAudioLoopbackMode  = 1u << 5
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t rate;
    uint32_t out_channels;
    uint32_t in_channels;
    uint32_t period_frames;
    uint32_t ring_frames;
    uint32_t lead_frames;
    volatile uint32_t state;
    volatile uint32_t volume_gain_q24;
    uint64_t ticks_per_frame_q32;
    volatile uint64_t out_anchor_host;
    volatile uint64_t in_anchor_host;
    volatile uint64_t out_frames;
    volatile uint64_t in_frames;
    volatile uint32_t out_late;
    volatile uint32_t in_late;
    volatile uint32_t out_seq;
    volatile uint32_t in_seq;
    volatile uint64_t out_written;
    volatile uint64_t in_written;
    volatile uint64_t out_written_host;
    volatile uint32_t out_holes;
    volatile uint32_t effects_mode;
} ViolinAudioControl;

#define VIOLIN_AUDIO_DIAG_OFFSET         2048u
#define VIOLIN_AUDIO_DIAG_SLOTS          32u

typedef struct {
    volatile uint32_t count;
    volatile uint32_t loads;
    volatile uint32_t selector[VIOLIN_AUDIO_DIAG_SLOTS];
    volatile uint32_t where[VIOLIN_AUDIO_DIAG_SLOTS];
    volatile uint32_t volume_milli;
    volatile uint32_t volume_sets;
    volatile uint32_t mix_peak;
    volatile uint32_t in_misses;
    volatile int32_t  ahead_min;
    volatile int32_t  ahead_max;
    volatile int32_t  behind_min;
    volatile int32_t  behind_max;
    volatile uint32_t io_frames;
    volatile uint32_t writes;
    volatile uint32_t overlaps;
    volatile uint32_t overlap_max;
    volatile uint32_t frames_total;
    volatile uint32_t gaps;
    volatile uint32_t gap_frames;
    volatile uint32_t interval[6];
    volatile uint64_t last_end;
    volatile uint64_t last_host;
    volatile int32_t  skew_min;
    volatile int32_t  skew_max;
    volatile uint32_t host_clock;
    volatile int32_t  host_clock_result;
    /* 24A446 AudioToolbox & AudioToolboxCore independent constant-pool evaluation telemetry */
    volatile uint64_t at_const_va;
    volatile uint64_t at_const_bits;
    volatile uint64_t atc_const_va;
    volatile uint64_t atc_const_bits;
    volatile int32_t  at_pool_result;
    volatile uint32_t tb_numer;
    volatile uint32_t tb_denom;
    volatile uint32_t reserved1;
} ViolinAudioDiag;

#define VIOLIN_AUDIO_TRACE_OFFSET        2560u
#define VIOLIN_AUDIO_TRACE_SLOTS         128u

typedef struct {
    volatile uint32_t count;
    volatile uint32_t entry[VIOLIN_AUDIO_TRACE_SLOTS][2];
} ViolinAudioTrace;

#ifdef __cplusplus
static_assert(sizeof(ViolinAudioControl) <= VIOLIN_AUDIO_DIAG_OFFSET, "ViolinAudioControl fits before diag");
static_assert(VIOLIN_AUDIO_DIAG_OFFSET + sizeof(ViolinAudioDiag) <= VIOLIN_AUDIO_TRACE_OFFSET, "ViolinAudioDiag fits before trace");
static_assert(VIOLIN_AUDIO_TRACE_OFFSET + sizeof(ViolinAudioTrace) <= 4096u, "Control page fits in 4 KiB");
#else
_Static_assert(sizeof(ViolinAudioControl) <= VIOLIN_AUDIO_DIAG_OFFSET, "ViolinAudioControl fits before diag");
_Static_assert(VIOLIN_AUDIO_DIAG_OFFSET + sizeof(ViolinAudioDiag) <= VIOLIN_AUDIO_TRACE_OFFSET, "ViolinAudioDiag fits before trace");
_Static_assert(VIOLIN_AUDIO_TRACE_OFFSET + sizeof(ViolinAudioTrace) <= 4096u, "Control page fits in 4 KiB");
#endif

/* Multi-client stream ownership refcounter (adapted from ShengAudioClient.h) */
typedef struct {
    uint32_t users[2];
} ViolinAudioUsers;

typedef struct {
    uint32_t directions;
    uint32_t closed;
} ViolinAudioClient;

typedef int (*ViolinAudioRequestFn)(uint32_t selector);

static inline int violin_audio_client_request(ViolinAudioUsers *users,
                                              ViolinAudioClient *client,
                                              uint32_t selector,
                                              ViolinAudioRequestFn req_fn)
{
    if (!users || !client || !req_fn || client->closed || selector > ViolinAudioStopInput) {
        return -1;
    }
    const unsigned dir = selector >> 1;
    const uint32_t bit = 1u << dir;
    if ((selector & 1u) == 0u) {
        if ((client->directions & bit) != 0u) {
            return 0;
        }
        if (users->users[dir] == UINT32_MAX) {
            return -1;
        }
        if (users->users[dir] == 0u && req_fn(selector) != 0) {
            return -1;
        }
        users->users[dir]++;
        client->directions |= bit;
    } else {
        if ((client->directions & bit) == 0u) {
            return 0;
        }
        if (users->users[dir] == 0u) {
            return -1;
        }
        if (users->users[dir] == 1u && req_fn(selector) != 0) {
            return -1;
        }
        users->users[dir]--;
        client->directions &= ~bit;
    }
    return 0;
}

static inline void violin_audio_client_close(ViolinAudioUsers *users,
                                             ViolinAudioClient *client,
                                             ViolinAudioRequestFn req_fn)
{
    if (!users || !client || !req_fn || client->closed) {
        return;
    }
    client->closed = 1u;
    for (unsigned dir = 0u; dir < 2u; ++dir) {
        if ((client->directions & (1u << dir)) == 0u) {
            continue;
        }
        if (users->users[dir] > 0u && --users->users[dir] == 0u) {
            (void)req_fn(dir ? ViolinAudioStopInput : ViolinAudioStopOutput);
        }
    }
    client->directions = 0u;
}

/* Pure-C helper to derive slid AudioToolbox / AudioToolboxCore 24 MHz constant VAs from CoreAudio slid VA */
static inline int violin_audio_derive_24a446_secondary_vas(uint64_t slid_coreaudio_va,
                                                           uint64_t *out_at_va,
                                                           uint64_t *out_atc_va)
{
    if (!out_at_va || !out_atc_va) {
        return -1;
    }
    if (slid_coreaudio_va < VIOLIN_24A446_COREAUDIO_CONST_VA) {
        return -2;
    }
    uint64_t slide = slid_coreaudio_va - VIOLIN_24A446_COREAUDIO_CONST_VA;
    if ((slide & 0xFFFULL) != 0ULL) {
        return -3; /* Not a 4 KiB page-aligned dyld shared-cache slide */
    }
    uint64_t at_va  = VIOLIN_24A446_AUDIOTOOLBOX_CONST_VA + slide;
    uint64_t atc_va = VIOLIN_24A446_AUDIOTOOLBOXCORE_CONST_VA + slide;
    if (at_va < 0x180000000ULL || at_va >= 0x400000000ULL ||
        atc_va < 0x180000000ULL || atc_va >= 0x400000000ULL) {
        return -4;
    }
    *out_at_va = at_va;
    *out_atc_va = atc_va;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_AUDIO_ABI_H */
