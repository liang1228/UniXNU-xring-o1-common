/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinFrameDeadlineCoreV2.h
 *
 * perf-120hz v2 (Wave 2.4) — freestanding pure-C11 per-frame GPU deadline
 * telemetry shared between the Display fast-path worker (producer) and the
 * XringPm v9 governor (consumer).
 *
 * Live Wave 2.3 evidence (source/UniXNU-usb-mirror/out/live-mirror/usb-live.log,
 * 231 steady copy_timing samples):
 *   - `w` (= offer -> Mali scanout-read-wait completion, i.e. the GPU work still
 *     outstanding when backboardd submits the swap) p50=3488 us, avg=4968 us,
 *     max=32848 us, while c=0..3 us and f=7..216 us. The fast path is therefore
 *     GPU-completion bound, not copy/flip bound.
 *   - V8's scroll-burst detector keys on frame RATE, which is itself suppressed
 *     when the GPU is too slow (chicken-and-egg). The per-frame `w` is a direct,
 *     rate-independent deadline-pressure signal.
 *
 * Contract:
 *   - Producer (display worker, once per committed frame):
 *       violin_v2_publish_wait_max(&violin_perf120_gpu_wait_max_us, w_us)
 *   - Consumer (PM governor, once per 16 ms window):
 *       level = violin_v2_deadline_level(violin_v2_consume_wait_max(&slot))
 *   - Lock-free, wait-free for the consumer; bounded CAS for the producer.
 */
#ifndef VIOLIN_FRAME_DEADLINE_CORE_V2_H
#define VIOLIN_FRAME_DEADLINE_CORE_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_V2_FRAME_BUDGET_US          8333u    /* one 120 Hz refresh */
#define VIOLIN_V2_LATE_WAIT_US             4000u    /* GPU still busy ~half a refresh after swap */
#define VIOLIN_V2_MISS_WAIT_US             8333u    /* GPU still busy a whole refresh after swap */
#define VIOLIN_V2_WAIT_CLAMP_US            1000000u /* clamp absurd values (1 s) */
#define VIOLIN_V2_DEFAULT_CNTFRQ_HZ        38400000ULL
#define VIOLIN_V2_DEADLINE_SELFTEST_COUNT  4u

/* Convert generic-timer ticks to microseconds without overflow, clamped to 1 s. */
static inline uint32_t violin_v2_ticks_to_us(uint64_t ticks, uint64_t freq_hz)
{
    if (freq_hz == 0ULL) {
        freq_hz = VIOLIN_V2_DEFAULT_CNTFRQ_HZ;
    }
    uint64_t us;
    if (ticks > (UINT64_MAX / 1000000ULL)) {
        us = (ticks / freq_hz) * 1000000ULL;
    } else {
        us = (ticks * 1000000ULL) / freq_hz;
    }
    return (us > (uint64_t)VIOLIN_V2_WAIT_CLAMP_US) ? VIOLIN_V2_WAIT_CLAMP_US : (uint32_t)us;
}

/* 0 = on time, 1 = late (>= 4 ms GPU tail), 2 = missed a refresh (>= 8.333 ms GPU tail). */
static inline uint32_t violin_v2_deadline_level(uint32_t wait_us)
{
    if (wait_us >= VIOLIN_V2_MISS_WAIT_US) {
        return 2u;
    }
    if (wait_us >= VIOLIN_V2_LATE_WAIT_US) {
        return 1u;
    }
    return 0u;
}

/* Producer: monotonic max publish (bounded CAS; never lowers the slot). */
static inline void violin_v2_publish_wait_max(volatile uint32_t *slot, uint32_t wait_us)
{
    if (slot == NULL) {
        return;
    }
    if (wait_us > VIOLIN_V2_WAIT_CLAMP_US) {
        wait_us = VIOLIN_V2_WAIT_CLAMP_US;
    }
    uint32_t cur = __atomic_load_n(slot, __ATOMIC_RELAXED);
    for (uint32_t tries = 0u; tries < 64u && wait_us > cur; ++tries) {
        if (__atomic_compare_exchange_n(slot, &cur, wait_us, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            break;
        }
    }
}

/* Consumer: read-and-clear (one window's worst GPU tail). */
static inline uint32_t violin_v2_consume_wait_max(volatile uint32_t *slot)
{
    if (slot == NULL) {
        return 0u;
    }
    return __atomic_exchange_n(slot, 0u, __ATOMIC_ACQ_REL);
}

static inline int violin_v2_deadline_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Tick conversion: 38.4 MHz, default freq, overflow-safe clamp */
    {
        const uint32_t a = violin_v2_ticks_to_us(38400ULL, 38400000ULL);       /* 1 ms */
        const uint32_t b = violin_v2_ticks_to_us(153600ULL, 0ULL);            /* 4 ms default freq */
        const uint32_t c = violin_v2_ticks_to_us(UINT64_MAX, 38400000ULL);    /* clamp */
        if (a == 1000u && b == 4000u && c == VIOLIN_V2_WAIT_CLAMP_US) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. Level thresholds */
    {
        if (violin_v2_deadline_level(0u) == 0u &&
            violin_v2_deadline_level(3999u) == 0u &&
            violin_v2_deadline_level(4000u) == 1u &&
            violin_v2_deadline_level(8332u) == 1u &&
            violin_v2_deadline_level(8333u) == 2u &&
            violin_v2_deadline_level(32848u) == 2u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Monotonic max publish never lowers the slot */
    {
        volatile uint32_t slot = 0u;
        violin_v2_publish_wait_max(&slot, 3000u);
        violin_v2_publish_wait_max(&slot, 1200u);
        violin_v2_publish_wait_max(&slot, 5000u);
        violin_v2_publish_wait_max(&slot, 4999u);
        violin_v2_publish_wait_max(NULL, 9999u);
        if (slot == 5000u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Consume is read-and-clear (one window = one worst tail) */
    {
        volatile uint32_t slot = 0u;
        violin_v2_publish_wait_max(&slot, 8400u);
        const uint32_t first = violin_v2_consume_wait_max(&slot);
        const uint32_t second = violin_v2_consume_wait_max(&slot);
        if (first == 8400u && second == 0u && violin_v2_consume_wait_max(NULL) == 0u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_V2_DEADLINE_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_FRAME_DEADLINE_CORE_V2_H */
