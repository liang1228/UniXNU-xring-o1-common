/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * XringUsbTxPaceCore.h
 *
 * perf-120hz v2 (Wave 2.4) — freestanding pure-C11 USB mirror transmit pacing
 * for the polled DWC3 CDC thread (`cdcPollThread` in XringDwc3CdcUnified.cpp).
 *
 * Wave 2.3 live evidence + full-read root cause:
 *   - While a GSC2 frame is streaming (`frameActive`), the thread busy-spins
 *     `IODelay(10)` x 80 then sleeps 200 us: ~80-90 % of one CPU spent polling
 *     GEVNTCOUNT for a single in-flight Bulk-IN TRB (<= 4095 B, ~100 us on USB2
 *     HS). A full-screen change is ~2.2 MB of RGB565 tiles (~55 ms of USB time),
 *     so during scrolling with the mirror open the spin runs almost continuously.
 *     Live heartbeats: kernel_task 4.9 % at 0 FPS -> 10.7 % at a steady 10 FPS
 *     (+0.58 % per frame/s) -> 17-35 % during active scrolling (HB#025..HB#040),
 *     with thermal cap dropping to 85 % at 80 C (HB#035).
 *   - With the stream open but the screen static, the idle path still wakes
 *     every 500 us with SYS_CRITICAL zero leeway (2000 wakeups/s) just to emit
 *     an empty GSC2 frame every 16.7 ms.
 *
 * Fix (live knob `perf120.usb_tx_pace`, 0 = byte-identical legacy loop):
 *   1. TRB-flight-aware wake prediction: after a TRB is submitted the thread
 *      sleeps (zero-leeway hrtimer) until ~7/8 of the predicted flight time, then
 *      spin-polls in 5 us steps for at most 40 us; a host stall (> 40 us past the
 *      prediction) backs off with 100 us sleeps instead of spinning.
 *   2. The flight cost (ns/byte) is learned per TRB: accurate measurement when
 *      the completion is caught while spinning (EWMA 1/4), multiplicative
 *      decrease (-1/8) when the TRB was already complete at wake (overslept),
 *      additive increase (+1/8) on the first 40 us spin-cap hit of a TRB, and a
 *      stalled TRB is never used as an EWMA sample.
 *   3. Static stream: after >= 15 consecutive unchanged captures (~250 ms) and no
 *      host->device traffic for 250 ms, the stream idle sleep relaxes
 *      500 us -> 2000 us (first host input restores 500 us immediately).
 */
#ifndef VIOLIN_XRING_USB_TX_PACE_CORE_H
#define VIOLIN_XRING_USB_TX_PACE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XR_USB_TXP_SELFTEST_COUNT        6u

#define XR_USB_TXP_MIN_SLEEP_US          20u     /* below this a sleep costs more than it saves */
#define XR_USB_TXP_MAX_SLEEP_US          250u    /* never oversleep a TRB by more than this */
#define XR_USB_TXP_SPIN_STEP_US          5u
#define XR_USB_TXP_MAX_SPIN_US           40u
#define XR_USB_TXP_STALL_SLEEP_US        100u    /* first backoff; doubles per backoff up to 1 ms */
#define XR_USB_TXP_BACKOFF_MAX_US        1000u
#define XR_USB_TXP_OUTLIER_FACTOR        4u      /* flight > 4x prediction (+50 us) = preempted/stalled sample */
#define XR_USB_TXP_INIT_NSPB_Q8          (25u << 8)    /* 25 ns/B ~= 40 MB/s USB2 HS bulk */
#define XR_USB_TXP_MIN_NSPB_Q8           (8u << 8)     /* 125 MB/s ceiling */
#define XR_USB_TXP_MAX_NSPB_Q8           (2000u << 8)  /* 0.5 MB/s floor (USB FS 64 B MPS) */

#define XR_USB_TXP_STREAM_IDLE_US        500u    /* legacy XR_DWC3_SLEEP_STREAM_US */
#define XR_USB_TXP_STATIC_IDLE_US        2000u
#define XR_USB_TXP_STATIC_MIN_SKIPS      15u
#define XR_USB_TXP_RX_QUIET_US           250000ULL

enum {
    XR_USB_TXP_ACT_SPIN  = 0,
    XR_USB_TXP_ACT_SLEEP = 1,
};

typedef struct xr_usb_tx_pace_decision {
    uint32_t action;
    uint32_t us;
} xr_usb_tx_pace_decision_t;

typedef struct xr_usb_tx_pace {
    uint32_t nspb_q8;           /* learned Bulk-IN flight cost, Q8 ns/byte */
    uint32_t inflight_bytes;
    uint32_t base_tx_packets;   /* cdc.tx_packets at submit (completion = counter moves) */
    uint64_t submit_us;
    uint32_t spun_us;
    uint32_t idle_spun_us;      /* spin accumulated with NO TRB in flight */
    uint32_t backoff_us;        /* next escalating backoff sleep (0 = first = 100 us) */
    bool     tracking;
    bool     slept;
    bool     stalled;
    /* telemetry */
    uint64_t trbs;
    uint64_t sleeps;
    uint64_t spin_steps;
    uint64_t late_wakes;
    uint64_t stall_backoffs;
    uint64_t idle_backoffs;
    uint64_t outliers;
    uint64_t learned;
} xr_usb_tx_pace_t;

static inline void xr_usb_tx_pace_init(xr_usb_tx_pace_t *p)
{
    if (p == NULL) {
        return;
    }
    p->nspb_q8 = XR_USB_TXP_INIT_NSPB_Q8;
    p->inflight_bytes = 0u;
    p->base_tx_packets = 0u;
    p->submit_us = 0ULL;
    p->spun_us = 0u;
    p->idle_spun_us = 0u;
    p->backoff_us = 0u;
    p->tracking = false;
    p->slept = false;
    p->stalled = false;
    p->trbs = 0ULL;
    p->sleeps = 0ULL;
    p->spin_steps = 0ULL;
    p->late_wakes = 0ULL;
    p->stall_backoffs = 0ULL;
    p->idle_backoffs = 0ULL;
    p->outliers = 0ULL;
    p->learned = 0ULL;
}

static inline uint32_t xr_usb_tx_pace_clamp_nspb(uint64_t v)
{
    if (v < (uint64_t)XR_USB_TXP_MIN_NSPB_Q8) {
        return XR_USB_TXP_MIN_NSPB_Q8;
    }
    if (v > (uint64_t)XR_USB_TXP_MAX_NSPB_Q8) {
        return XR_USB_TXP_MAX_NSPB_Q8;
    }
    return (uint32_t)v;
}

/* Predicted flight time (us) of `bytes` at the learned cost. */
static inline uint32_t xr_usb_tx_pace_flight_us(const xr_usb_tx_pace_t *p, uint32_t bytes)
{
    const uint64_t ns = ((uint64_t)bytes * (uint64_t)p->nspb_q8) >> 8;
    const uint64_t us = ns / 1000ULL;
    return (us > 1000000ULL) ? 1000000u : (uint32_t)us;
}

/* Escalating backoff: 100 -> 200 -> 400 -> 800 -> 1000 us (reset by the next submitted TRB). */
static inline uint32_t xr_usb_tx_pace_next_backoff(xr_usb_tx_pace_t *p)
{
    const uint32_t s = (p->backoff_us == 0u) ? XR_USB_TXP_STALL_SLEEP_US : p->backoff_us;
    p->backoff_us = (s >= (XR_USB_TXP_BACKOFF_MAX_US / 2u)) ? XR_USB_TXP_BACKOFF_MAX_US : (s * 2u);
    return s;
}

/* Call once per poll iteration AFTER event processing + pumpTx + prepack. */
static inline void xr_usb_tx_pace_observe(xr_usb_tx_pace_t *p, uint64_t now_us,
                                          bool bulk_in_busy, uint32_t tx_packets,
                                          uint32_t pending_len)
{
    if (p == NULL) {
        return;
    }
    if (p->tracking && tx_packets != p->base_tx_packets) {
        const uint64_t flight = (now_us > p->submit_us) ? (now_us - p->submit_us) : 1ULL;
        if (!p->stalled && p->inflight_bytes > 0u) {
            const uint64_t est = (uint64_t)xr_usb_tx_pace_flight_us(p, p->inflight_bytes);
            if (p->spun_us > 0u && flight > est * XR_USB_TXP_OUTLIER_FACTOR + 50ULL) {
                /* Thread preempted / NAK burst inside a spin step: never learn from it */
                p->outliers++;
            } else if (p->spun_us > 0u) {
                /* Caught within one 5 us spin step: accurate sample, EWMA 1/4 */
                const uint64_t actual = (flight * 1000ULL * 256ULL) / (uint64_t)p->inflight_bytes;
                p->nspb_q8 = xr_usb_tx_pace_clamp_nspb(((uint64_t)p->nspb_q8 * 3ULL + actual) / 4ULL);
                p->learned++;
            } else if (p->slept) {
                /* Already complete at wake: overslept -> wake 1/8 earlier next time */
                p->late_wakes++;
                p->nspb_q8 = xr_usb_tx_pace_clamp_nspb((uint64_t)p->nspb_q8 - ((uint64_t)p->nspb_q8 >> 3));
            }
        }
        p->tracking = false;
        p->trbs++;
    }
    if (!p->tracking && bulk_in_busy && pending_len > 0u) {
        p->tracking = true;
        p->submit_us = now_us;
        p->inflight_bytes = pending_len;
        p->base_tx_packets = tx_packets;
        p->spun_us = 0u;
        p->idle_spun_us = 0u;
        p->backoff_us = 0u;
        p->slept = false;
        p->stalled = false;
    }
}

/* Decide how to wait before the next poll iteration while a frame is streaming. */
static inline xr_usb_tx_pace_decision_t xr_usb_tx_pace_decide(xr_usb_tx_pace_t *p, uint64_t now_us,
                                                              bool bulk_in_busy)
{
    xr_usb_tx_pace_decision_t d;
    d.action = XR_USB_TXP_ACT_SPIN;
    d.us = XR_USB_TXP_SPIN_STEP_US;
    if (p == NULL) {
        return d;
    }
    if (!bulk_in_busy || !p->tracking) {
        /* Nothing in flight (next TRB packing, EP STALL, DTR dropped mid-frame): short poll
         * steps for up to 40 us, then escalating 100 us .. 1 ms backoff (never an unbounded spin). */
        if (p->idle_spun_us >= XR_USB_TXP_MAX_SPIN_US) {
            d.action = XR_USB_TXP_ACT_SLEEP;
            d.us = xr_usb_tx_pace_next_backoff(p);
            p->idle_spun_us = 0u;
            p->sleeps++;
            p->idle_backoffs++;
            return d;
        }
        p->idle_spun_us += XR_USB_TXP_SPIN_STEP_US;
        p->spin_steps++;
        return d;
    }
    const uint32_t est = xr_usb_tx_pace_flight_us(p, p->inflight_bytes);
    const uint32_t margin = (est >> 3) + 2u;
    const uint64_t target = p->submit_us + (uint64_t)((est > margin) ? (est - margin) : 0u);
    if (now_us < target && (target - now_us) >= (uint64_t)XR_USB_TXP_MIN_SLEEP_US) {
        uint64_t s = target - now_us;
        if (s > (uint64_t)XR_USB_TXP_MAX_SLEEP_US) {
            s = XR_USB_TXP_MAX_SLEEP_US;
        }
        d.action = XR_USB_TXP_ACT_SLEEP;
        d.us = (uint32_t)s;
        p->slept = true;
        p->sleeps++;
        return d;
    }
    if (p->spun_us >= XR_USB_TXP_MAX_SPIN_US) {
        /* Prediction too short or host stall / NAK storm: back off instead of burning
         * the core. First cap hit per TRB grows the cost estimate by 1/8 (additive
         * increase); the stalled TRB is never used as an EWMA sample. */
        if (!p->stalled) {
            p->nspb_q8 = xr_usb_tx_pace_clamp_nspb((uint64_t)p->nspb_q8 + ((uint64_t)p->nspb_q8 >> 3));
        }
        d.action = XR_USB_TXP_ACT_SLEEP;
        d.us = xr_usb_tx_pace_next_backoff(p);
        p->slept = true;
        p->stalled = true;
        p->spun_us = 0u;
        p->sleeps++;
        p->stall_backoffs++;
        return d;
    }
    p->spun_us += XR_USB_TXP_SPIN_STEP_US;
    p->spin_steps++;
    return d;
}

/* Stream-open idle sleep (no frame in flight). */
static inline uint32_t xr_usb_tx_pace_stream_idle_us(bool knob_on, uint32_t consecutive_unchanged,
                                                     uint64_t now_us, uint64_t last_rx_us)
{
    if (!knob_on || consecutive_unchanged < XR_USB_TXP_STATIC_MIN_SKIPS) {
        return XR_USB_TXP_STREAM_IDLE_US;
    }
    if (last_rx_us != 0ULL && now_us >= last_rx_us && (now_us - last_rx_us) < XR_USB_TXP_RX_QUIET_US) {
        return XR_USB_TXP_STREAM_IDLE_US;
    }
    return XR_USB_TXP_STATIC_IDLE_US;
}

static inline int xr_usb_tx_pace_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Nothing in flight: 5 us poll steps for 40 us, then escalating 100/200/400/800/1000 us backoff */
    {
        xr_usb_tx_pace_t p;
        xr_usb_tx_pace_init(&p);
        xr_usb_tx_pace_decision_t d0 = xr_usb_tx_pace_decide(&p, 1000ULL, false);
        xr_usb_tx_pace_decision_t d1 = xr_usb_tx_pace_decide(&p, 1000ULL, true);
        uint32_t spins = 2u;
        uint32_t backoffs[6] = {0u, 0u, 0u, 0u, 0u, 0u};
        uint32_t nb = 0u;
        for (uint32_t i = 0u; i < 64u && nb < 6u; ++i) {
            xr_usb_tx_pace_decision_t d = xr_usb_tx_pace_decide(&p, 1000ULL, false);
            if (d.action == XR_USB_TXP_ACT_SLEEP) {
                backoffs[nb++] = d.us;
            } else {
                spins++;
            }
        }
        const bool esc = backoffs[0] == 100u && backoffs[1] == 200u && backoffs[2] == 400u &&
                         backoffs[3] == 800u && backoffs[4] == 1000u && backoffs[5] == 1000u;
        /* A new TRB resets the backoff ladder */
        xr_usb_tx_pace_observe(&p, 2000ULL, true, 0u, 4095u);
        const bool reset = (p.backoff_us == 0u && p.idle_spun_us == 0u && p.tracking);
        if (d0.action == XR_USB_TXP_ACT_SPIN && d0.us == XR_USB_TXP_SPIN_STEP_US &&
            d1.action == XR_USB_TXP_ACT_SPIN && esc && reset && p.idle_backoffs == 6ULL &&
            spins == 2u + 6u * (XR_USB_TXP_MAX_SPIN_US / XR_USB_TXP_SPIN_STEP_US) - 2u) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. 4095 B TRB at 25 ns/B (~102 us): sleep ~88 us, then spin near completion */
    {
        xr_usb_tx_pace_t p;
        xr_usb_tx_pace_init(&p);
        xr_usb_tx_pace_observe(&p, 10000ULL, true, 7u, 4095u);
        xr_usb_tx_pace_decision_t s = xr_usb_tx_pace_decide(&p, 10003ULL, true);
        xr_usb_tx_pace_decision_t k = xr_usb_tx_pace_decide(&p, 10003ULL + s.us, true);
        if (p.tracking && xr_usb_tx_pace_flight_us(&p, 4095u) == 102u &&
            s.action == XR_USB_TXP_ACT_SLEEP && s.us >= 80u && s.us <= 90u &&
            k.action == XR_USB_TXP_ACT_SPIN && p.spun_us == XR_USB_TXP_SPIN_STEP_US) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. Learning: spin-caught completion moves toward truth; overslept completion wakes earlier */
    {
        xr_usb_tx_pace_t p;
        xr_usb_tx_pace_init(&p);
        /* True link 30 ns/B -> 4095 B = 122 us; completion caught after spinning */
        xr_usb_tx_pace_observe(&p, 0ULL, true, 0u, 4095u);
        (void)xr_usb_tx_pace_decide(&p, 1ULL, true);      /* sleep */
        (void)xr_usb_tx_pace_decide(&p, 90ULL, true);     /* spin */
        xr_usb_tx_pace_observe(&p, 122ULL, false, 1u, 0u);
        const uint32_t after_spin = p.nspb_q8;
        /* Overslept: completion already done at wake */
        xr_usb_tx_pace_observe(&p, 200ULL, true, 1u, 4095u);
        (void)xr_usb_tx_pace_decide(&p, 201ULL, true);    /* sleep */
        xr_usb_tx_pace_observe(&p, 400ULL, false, 2u, 0u);
        const uint32_t after_late = p.nspb_q8;
        if (after_spin > XR_USB_TXP_INIT_NSPB_Q8 && after_late < after_spin &&
            p.late_wakes == 1ULL && p.learned == 1ULL && p.trbs == 2ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Host stall: spin capped at 40 us then 100 us backoff sleeps; stalled TRB never pollutes learning */
    {
        xr_usb_tx_pace_t p;
        xr_usb_tx_pace_init(&p);
        xr_usb_tx_pace_observe(&p, 0ULL, true, 0u, 4095u);
        uint64_t t = 1ULL;
        xr_usb_tx_pace_decision_t d = xr_usb_tx_pace_decide(&p, t, true);
        t += d.us;
        uint32_t spins = 0u;
        bool backoff = false;
        for (uint32_t i = 0u; i < 20u && !backoff; ++i) {
            d = xr_usb_tx_pace_decide(&p, t, true);
            if (d.action == XR_USB_TXP_ACT_SPIN) {
                spins++;
                t += d.us;
            } else if (d.us == XR_USB_TXP_STALL_SLEEP_US) {
                backoff = true;
                t += d.us;
            }
        }
        const uint32_t before = p.nspb_q8;
        xr_usb_tx_pace_observe(&p, t + 3000ULL, false, 1u, 0u);
        const uint32_t grown = XR_USB_TXP_INIT_NSPB_Q8 + (XR_USB_TXP_INIT_NSPB_Q8 >> 3);
        /* Preempted spin sample (flight >> 4x prediction) is rejected, not learned */
        xr_usb_tx_pace_t q;
        xr_usb_tx_pace_init(&q);
        xr_usb_tx_pace_observe(&q, 0ULL, true, 0u, 4095u);
        (void)xr_usb_tx_pace_decide(&q, 1ULL, true);     /* sleep */
        (void)xr_usb_tx_pace_decide(&q, 90ULL, true);    /* spin */
        xr_usb_tx_pace_observe(&q, 5000ULL, false, 1u, 0u);
        if (backoff && spins == (XR_USB_TXP_MAX_SPIN_US / XR_USB_TXP_SPIN_STEP_US) &&
            p.stall_backoffs == 1ULL && before == grown && p.nspb_q8 == before && p.trbs == 1ULL &&
            q.outliers == 1ULL && q.learned == 0ULL && q.nspb_q8 == XR_USB_TXP_INIT_NSPB_Q8) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Static stream idle: 500 us until 15 unchanged captures and 250 ms RX quiet; knob 0 = legacy */
    {
        const bool ok =
            xr_usb_tx_pace_stream_idle_us(true, 14u, 1000000ULL, 0ULL) == XR_USB_TXP_STREAM_IDLE_US &&
            xr_usb_tx_pace_stream_idle_us(true, 15u, 1000000ULL, 0ULL) == XR_USB_TXP_STATIC_IDLE_US &&
            xr_usb_tx_pace_stream_idle_us(true, 99u, 1000000ULL, 900000ULL) == XR_USB_TXP_STREAM_IDLE_US &&
            xr_usb_tx_pace_stream_idle_us(true, 99u, 1300000ULL, 1000000ULL) == XR_USB_TXP_STATIC_IDLE_US &&
            xr_usb_tx_pace_stream_idle_us(false, 99u, 1000000ULL, 0ULL) == XR_USB_TXP_STREAM_IDLE_US;
        if (ok) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Convergence: 64 TRBs on a 33 ns/B link -> prediction lands within [80 %, 100 %] of true flight */
    {
        xr_usb_tx_pace_t p;
        xr_usb_tx_pace_init(&p);
        uint64_t t = 0ULL;
        uint32_t pk = 0u;
        const uint32_t bytes = 4095u;
        const uint64_t truth = ((uint64_t)bytes * 33ULL) / 1000ULL; /* 135 us */
        for (uint32_t i = 0u; i < 64u; ++i) {
            xr_usb_tx_pace_observe(&p, t, true, pk, bytes);
            const uint64_t end = t + truth;
            for (uint32_t guard = 0u; guard < 64u; ++guard) {
                xr_usb_tx_pace_decision_t d = xr_usb_tx_pace_decide(&p, t, true);
                t += d.us;
                if (t >= end) {
                    break;
                }
            }
            pk++;
            xr_usb_tx_pace_observe(&p, t, false, pk, 0u);
            t += 3ULL;
        }
        const uint32_t est = xr_usb_tx_pace_flight_us(&p, bytes);
        const uint32_t wake = est - ((est >> 3) + 2u);
        if (wake * 100u >= (uint32_t)truth * 80u && wake <= (uint32_t)truth && p.trbs == 64ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    if (passed_out) {
        *passed_out = pass;
    }
    return (pass == XR_USB_TXP_SELFTEST_COUNT) ? 0 : -100;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_XRING_USB_TX_PACE_CORE_H */
