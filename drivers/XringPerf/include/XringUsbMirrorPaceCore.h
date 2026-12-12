/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * XringUsbMirrorPaceCore.h
 *
 * Freestanding pure-C11 fix for the Wave 2.2 `kernel_task 36.8%` stuck USB
 * mirror capture loop in `XringDwc3CdcUnified.cpp` (lines 622, 658, 2715-2724).
 *
 * Root Cause Proven in Wave 2.2 Live Log (`t=820s..1470s`) & Source Code:
 *   1. When FastFB mirror captured generation `N-1` while DPU frontGen stopped
 *      at `N`, line 622 set `frontGen = readyGen` (`N-1`), so `lastCapturedGen`
 *      became `N-1` while display sat frozen at `N`.
 *   2. On the next 60 Hz tick, `frontGen (N) != lastCapturedGen (N-1)`, so
 *      `cdcPollThread` fell back to single-threaded 27.3 MB BGRA->RGB565 CPU
 *      capture (`xr_gsc_capture_bgra_to_rgb565_ex`) on Cortex-X925.
 *   3. Because frame `N` matched `N-1` in RGB565 (`dirty == 0u`), line 658 set
 *      `frameSwapOnDone = false`, and line 2715 gated `lastCapturedGen = frameCapGen`
 *      behind `if (u->frameSwapOnDone)`. Thus `lastCapturedGen` NEVER advanced
 *      to `N`, locking `cdcPollThread` into a permanent 60 FPS x 27.3 MB/frame
 *      (1.64 GB/s) DRAM read storm at complete idle (`kernel_task 4.6% -> 36.8%`!).
 *
 * Fix:
 *   1. Always advance `lastCapturedGen = frameCapGen` on non-snapshot GSC2 frame
 *      completion even when `dirty == 0` (`frameSwapOnDone == false`).
 *   2. Never regress `cap_gen` below `lastCapturedGen` when FastFB delivers an
 *      older `readyGen`.
 *   3. Defer `poll == 1` (armed/paced during 120 Hz burst or async worker actively
 *      capturing) for up to 40 ms (`XR_USB_MIRROR_FASTFB_DEFER_MAX_US`) BEFORE
 *      calling `disarmFastFbMirror()` / CPU fallback — eliminating the 16.6 ms
 *      vs 32 ms burst-pacing mismatch that would otherwise cancel `gMirrorState`
 *      and trigger 27.3 MB un-flushed TBU fallback reads on Cortex-X925.
 *   4. Pace repeated CPU fallback captures gently (`<= 33.3 ms`) via
 *      `xr_usb_mirror_fallback_interval_us()` whenever FastFB is unavailable.
 */
#ifndef VIOLIN_XRING_USB_MIRROR_PACE_CORE_H
#define VIOLIN_XRING_USB_MIRROR_PACE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XR_USB_MIRROR_PACE_SELFTEST_COUNT 6u
#define XR_USB_MIRROR_FALLBACK_MAX_US     33333ULL
#define XR_USB_MIRROR_FASTFB_DEFER_MAX_US 40000ULL

typedef enum xr_usb_mirror_fastfb_action {
    XR_USB_MIRROR_FASTFB_DISARM_FALLBACK = 0, /* Snapshot/keyframe/mismatch/timeout: call disarmFastFbMirror() */
    XR_USB_MIRROR_FASTFB_CONSUME_READY   = 1, /* poll == 2 (st==3 reset to 0): consume fastFbRgb565 directly */
    XR_USB_MIRROR_FASTFB_DEFER_TICK      = 2, /* poll == 1 (paced/in-flight) within 40 ms: defer without cancel */
    XR_USB_MIRROR_FASTFB_CLEAR_UNARMED   = 3, /* poll == 0 (st==0): clear fastFbArmed and fall back cleanly */
} xr_usb_mirror_fastfb_action_t;

static inline xr_usb_mirror_fastfb_action_t xr_usb_mirror_eval_fastfb_poll(
    bool is_snapshot,
    bool want_keyframe,
    bool dims_match,
    int poll_state,
    uint64_t now_us,
    uint64_t last_capture_us)
{
    if (is_snapshot || want_keyframe || !dims_match) {
        return XR_USB_MIRROR_FASTFB_DISARM_FALLBACK;
    }
    if (poll_state == 2) {
        return XR_USB_MIRROR_FASTFB_CONSUME_READY;
    }
    if (poll_state == 1) {
        if (last_capture_us != 0ULL && now_us >= last_capture_us &&
            (now_us - last_capture_us) < XR_USB_MIRROR_FASTFB_DEFER_MAX_US) {
            return XR_USB_MIRROR_FASTFB_DEFER_TICK;
        }
        return XR_USB_MIRROR_FASTFB_DISARM_FALLBACK;
    }
    if (poll_state == 0) {
        return XR_USB_MIRROR_FASTFB_CLEAR_UNARMED;
    }
    return XR_USB_MIRROR_FASTFB_DISARM_FALLBACK;
}

static inline bool xr_usb_mirror_should_fast_skip(
    bool want_keyframe,
    uint32_t front_gen,
    uint32_t last_captured_gen)
{
    return !want_keyframe && front_gen != 0u && front_gen == last_captured_gen;
}

/* Unsigned wrap-safe monotonicity helper: true if a >= b in mod-2^32 sequence space */
static inline bool xr_usb_mirror_gen_ge(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) >= 0;
}

static inline uint32_t xr_usb_mirror_resolve_cap_gen(
    uint32_t front_gen,
    uint32_t last_captured_gen,
    bool got_fastfb,
    uint32_t ready_gen)
{
    if (got_fastfb && ready_gen != 0u) {
        if (last_captured_gen == 0u || xr_usb_mirror_gen_ge(ready_gen, last_captured_gen)) {
            return ready_gen;
        }
        /* Reject stale ready_gen that would regress below last_captured_gen */
        return front_gen;
    }
    return front_gen;
}

static inline uint32_t xr_usb_mirror_next_captured_gen(
    uint32_t frame_proto,
    bool is_snapshot,
    uint32_t frame_cap_gen,
    uint32_t last_captured_gen)
{
    if (frame_proto < 2u || is_snapshot || frame_cap_gen == 0u) {
        return last_captured_gen;
    }
    if (last_captured_gen == 0u || xr_usb_mirror_gen_ge(frame_cap_gen, last_captured_gen)) {
        return frame_cap_gen;
    }
    return last_captured_gen;
}

static inline uint64_t xr_usb_mirror_fallback_interval_us(
    uint64_t base_interval_us,
    uint32_t consecutive_fallbacks)
{
    if (base_interval_us == 0ULL) {
        return 16667ULL;
    }
    if (consecutive_fallbacks < 2u) {
        return base_interval_us;
    }
    uint64_t paced = base_interval_us * 2ULL;
    if (paced > XR_USB_MIRROR_FALLBACK_MAX_US) {
        paced = XR_USB_MIRROR_FALLBACK_MAX_US;
    }
    if (paced < base_interval_us) {
        paced = base_interval_us;
    }
    return paced;
}

static inline int xr_usb_mirror_pace_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Exact Wave 2.2 regression: dirty==0 (frameSwapOnDone=false) MUST still advance lastCapturedGen */
    {
        uint32_t last_gen = 6764u;
        const uint32_t front_gen = 6765u;
        /* Tick 1: front_gen != last_gen -> captures once, dirty=0, completes without buffer swap */
        bool skip1 = xr_usb_mirror_should_fast_skip(false, front_gen, last_gen);
        uint32_t cap_gen = xr_usb_mirror_resolve_cap_gen(front_gen, last_gen, false, 0u);
        last_gen = xr_usb_mirror_next_captured_gen(2u, false, cap_gen, last_gen);
        /* Tick 2: MUST fast-skip (0 DRAM reads, 0% CPU!) */
        bool skip2 = xr_usb_mirror_should_fast_skip(false, front_gen, last_gen);
        if (!skip1 && cap_gen == 6765u && last_gen == 6765u && skip2) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Stale FastFB readyGen (< lastCapturedGen) NEVER regresses generation */
    {
        uint32_t g1 = xr_usb_mirror_resolve_cap_gen(6765u, 6764u, true, 6763u);
        uint32_t g2 = xr_usb_mirror_resolve_cap_gen(6765u, 6764u, true, 6765u);
        uint32_t g3 = xr_usb_mirror_next_captured_gen(2u, false, 6763u, 6764u);
        if (g1 == 6765u && g2 == 6765u && g3 == 6764u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Snapshot & GSC1 & zero-gen frames leave lastCapturedGen untouched */
    {
        uint32_t s1 = xr_usb_mirror_next_captured_gen(2u, true, 7000u, 6765u);
        uint32_t s2 = xr_usb_mirror_next_captured_gen(1u, false, 7000u, 6765u);
        uint32_t s3 = xr_usb_mirror_next_captured_gen(2u, false, 0u, 6765u);
        if (s1 == 6765u && s2 == 6765u && s3 == 6765u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Repeated CPU fallback pacing caps at 33.3 ms while FastFB hits stay unthrottled */
    {
        uint64_t i0 = xr_usb_mirror_fallback_interval_us(16667ULL, 0u);
        uint64_t i1 = xr_usb_mirror_fallback_interval_us(16667ULL, 1u);
        uint64_t i2 = xr_usb_mirror_fallback_interval_us(16667ULL, 2u);
        uint64_t iSlow = xr_usb_mirror_fallback_interval_us(50000ULL, 5u);
        if (i0 == 16667ULL && i1 == 16667ULL && i2 == 33333ULL && iSlow == 50000ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. 120 Hz burst-defer state machine (32 ms burst pace vs 16.6 ms USB poll) */
    {
        xr_usb_mirror_fastfb_action_t a_defer1 = xr_usb_mirror_eval_fastfb_poll(false, false, true, 1, 116667ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t a_defer2 = xr_usb_mirror_eval_fastfb_poll(false, false, true, 1, 133500ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t a_ready  = xr_usb_mirror_eval_fastfb_poll(false, false, true, 2, 135000ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t a_to     = xr_usb_mirror_eval_fastfb_poll(false, false, true, 1, 140000ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t a_clr    = xr_usb_mirror_eval_fastfb_poll(false, false, true, 0, 116667ULL, 100000ULL);
        if (a_defer1 == XR_USB_MIRROR_FASTFB_DEFER_TICK &&
            a_defer2 == XR_USB_MIRROR_FASTFB_DEFER_TICK &&
            a_ready  == XR_USB_MIRROR_FASTFB_CONSUME_READY &&
            a_to     == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK &&
            a_clr    == XR_USB_MIRROR_FASTFB_CLEAR_UNARMED) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Snapshots, keyframes, dims mismatches, first-frame (last==0), clock rewind NEVER defer */
    {
        xr_usb_mirror_fastfb_action_t s1 = xr_usb_mirror_eval_fastfb_poll(true,  false, true,  1, 116667ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t s2 = xr_usb_mirror_eval_fastfb_poll(false, true,  true,  1, 116667ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t s3 = xr_usb_mirror_eval_fastfb_poll(false, false, false, 1, 116667ULL, 100000ULL);
        xr_usb_mirror_fastfb_action_t s4 = xr_usb_mirror_eval_fastfb_poll(false, false, true,  1, 116667ULL, 0ULL);
        xr_usb_mirror_fastfb_action_t s5 = xr_usb_mirror_eval_fastfb_poll(false, false, true,  1, 90000ULL,  100000ULL);
        if (s1 == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK &&
            s2 == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK &&
            s3 == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK &&
            s4 == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK &&
            s5 == XR_USB_MIRROR_FASTFB_DISARM_FALLBACK) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == XR_USB_MIRROR_PACE_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_XRING_USB_MIRROR_PACE_CORE_H */
