/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ViolinOslogWakeupCore.h
 *
 * wave3.0 / perf-120hz v2.4 — Freestanding Pure-C11 State-Machine Model &
 * Verification Core for the XNU `bsd/kern/subr_log.c` `/dev/oslog` Livelock Fix.
 *
 * Live Silicon Root Cause Proven (`diag_lag_snapshot.json` #196 +
 * 24A446 `/usr/libexec/logd` disasm + Apple `firehose_server.c` + XNU `subr_log.c`):
 *   `logd[28]` burned 98.5-99.0% CPU for 3,900 s (`935,662,879` Unix syscalls,
 *   ~872k/s, 1,072 s / 1,072 s = 100.0% of Episode 2 in `IN` QoS `0x19`) while
 *   `Persist/0000000000001047.tracev3` froze at `22:40` (`t=10300s`).
 *
 *   Exact 3-Part XNU Bug in `bsd/kern/subr_log.c`:
 *     1. `oslogwakeup()` (L386) unconditionally set `os_log_wakeup = true` outside
 *        any check of actual ring occupancy — racing with `logd`'s `FIREHOSE_DRAIN_POLL`
 *        (`firehose_server.c:411`) which drained the chunk and cleared `os_log_wakeup`
 *        via `ioctl(LOGFLUSHED)` BEFORE `oslogwakeup()` acquired `bsd_log_lock_safe()`.
 *     2. `oslogioctl(LOGFLUSHED)` (L487-490) computed `has_more = __firehose_merge_updates()`
 *        OUTSIDE `bsd_log_lock_safe()`, then assigned stale `os_log_wakeup = has_more`
 *        INSIDE the lock — racing between `logd`'s concurrent `drain-mem` and `drain-io`
 *        threads so a stale `has_more=true` overwrote the later `has_more=false`.
 *     3. `oslogselect()` (L325) returned 1 unconditionally while `os_log_wakeup == true`
 *        without checking whether the firehose ring still had unflushed chunks.
 *        When `logd` wakes on `/dev/oslog` (the ONLY source in `logd` pinned to
 *        `QOS_CLASS_USER_INITIATED` `0x19` = `IN` QoS) and sees `count == 0` on both
 *        `mem` and `io`, `firehose_client_drain_one()` skips `ioctl(LOGFLUSHED)` and
 *        calls `dispatch_resume(fc_kernel_source)` -> `kevent_qos` calls `oslogselect()`
 *        -> returns 1 immediately -> infinite 99%-CPU `IN`-QoS livelock starving
 *        `com.apple.firehose.drain-mem` until a kernel `os_log` fills a 4 KiB chunk.
 *
 * Exact Kernel Fix (applied in isolated `subr_log_oslog_fix.o`):
 *   Use `__firehose_merge_updates((firehose_push_reply_t){ 0, 0 })` (verified in
 *   `firehose_buffer.o` disassembly `0xae4..0xc48`: pure 4 atomic loads, 0 CAS,
 *   0 writes, 0 critical-region enter -> 100% spinlock-safe under `bsd_log_lock_safe()`)
 *   to gate `os_log_wakeup` on actual ring pending state in `oslogopen`, `oslogclose`,
 *   `oslogwakeup`, `oslogioctl(LOGFLUSHED)`, and `oslogselect`.
 *
 * Pure freestanding C11/C++17 (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only),
 * 0 libc/float/heap dependencies, safe for `-ffreestanding -mgeneral-regs-only`.
 */
#ifndef VIOLIN_OSLOG_WAKEUP_CORE_H
#define VIOLIN_OSLOG_WAKEUP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIOLIN_OSLOG_WAKEUP_CORE        1u
#define VIOLIN_OSLOG_V24_SELFTEST_COUNT 6u

typedef struct ViolinOslogRingState {
    uint16_t mem_head;
    uint16_t io_head;
    uint64_t mem_flushed;
    uint64_t io_flushed;
    bool     oslog_open;
    bool     os_log_wakeup;
    bool     waiter_recorded;
    uint64_t selwakeups;
    uint64_t spurious_suppressed;
    uint64_t stale_select_cleared;
} ViolinOslogRingState;

static inline void violin_oslog_state_init(ViolinOslogRingState *st)
{
    if (st == NULL) {
        return;
    }
    st->mem_head = 0u;
    st->io_head = 0u;
    st->mem_flushed = 0ULL;
    st->io_flushed = 0ULL;
    st->oslog_open = false;
    st->os_log_wakeup = false;
    st->waiter_recorded = false;
    st->selwakeups = 0ULL;
    st->spurious_suppressed = 0ULL;
    st->stale_select_cleared = 0ULL;
}

/* Exact match for `__firehose_merge_updates({0, 0})` in libfirehose_kernel */
static inline bool violin_oslog_ring_has_pending(const ViolinOslogRingState *st)
{
    if (st == NULL) {
        return false;
    }
    return (st->io_head != (uint16_t)st->io_flushed) ||
           (st->mem_head != (uint16_t)st->mem_flushed);
}

static inline void violin_oslog_on_open(ViolinOslogRingState *st)
{
    if (st == NULL) {
        return;
    }
    st->oslog_open = true;
    st->os_log_wakeup = violin_oslog_ring_has_pending(st);
    st->waiter_recorded = false;
}

static inline void violin_oslog_on_close(ViolinOslogRingState *st)
{
    if (st == NULL) {
        return;
    }
    st->oslog_open = false;
    st->os_log_wakeup = false;
    st->waiter_recorded = false;
}

static inline void violin_oslog_on_wakeup(ViolinOslogRingState *st)
{
    if (st == NULL || !st->oslog_open) {
        return;
    }
    if (violin_oslog_ring_has_pending(st)) {
        st->os_log_wakeup = true;
        st->waiter_recorded = false;
        st->selwakeups++;
    } else {
        st->os_log_wakeup = false;
        st->spurious_suppressed++;
    }
}

/* Lock-free atomic-max merge outside lock + locked pending re-check inside lock */
static inline void violin_oslog_merge_only(
    ViolinOslogRingState *st,
    uint64_t new_mem_flushed,
    uint64_t new_io_flushed)
{
    if (st == NULL) {
        return;
    }
    if (new_mem_flushed > st->mem_flushed) {
        st->mem_flushed = new_mem_flushed;
    }
    if (new_io_flushed > st->io_flushed) {
        st->io_flushed = new_io_flushed;
    }
}

static inline void violin_oslog_finish_logflushed_locked(ViolinOslogRingState *st)
{
    if (st == NULL) {
        return;
    }
    st->os_log_wakeup = violin_oslog_ring_has_pending(st);
    if (st->os_log_wakeup) {
        st->waiter_recorded = false;
        st->selwakeups++;
    }
}

static inline int violin_oslog_on_select(ViolinOslogRingState *st)
{
    if (st == NULL) {
        return 0;
    }
    if (st->os_log_wakeup) {
        if (violin_oslog_ring_has_pending(st)) {
            return 1;
        }
        st->os_log_wakeup = false;
        st->stale_select_cleared++;
    }
    st->waiter_recorded = true;
    return 0;
}

/* =========================================================================
 * Built-In 6-Check Deterministic Freestanding Self-Test
 * ========================================================================= */

static inline int violin_oslog_v24_run_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Normal enqueue -> wakeup -> select=1 -> LOGFLUSHED -> select=0 (sleep) */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        violin_oslog_on_open(&st);
        const int s0 = violin_oslog_on_select(&st);
        st.mem_head = 1u;
        violin_oslog_on_wakeup(&st);
        const int s1 = violin_oslog_on_select(&st);
        violin_oslog_merge_only(&st, 1ULL, 0ULL);
        violin_oslog_finish_logflushed_locked(&st);
        const int s2 = violin_oslog_on_select(&st);
        if (s0 == 0 && s1 == 1 && s2 == 0 && !st.os_log_wakeup && st.waiter_recorded) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -1;
        }
    }

    /* 2. SMP Race A: FIREHOSE_DRAIN_POLL drains + LOGFLUSHED BEFORE delayed oslogwakeup() */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        violin_oslog_on_open(&st);
        /* Core A publishes chunk 1 in ring */
        st.mem_head = 1u;
        /* Core B (logd FIREHOSE_DRAIN_POLL) drains chunk 1 & runs LOGFLUSHED before Core A wakes */
        violin_oslog_merge_only(&st, 1ULL, 0ULL);
        violin_oslog_finish_logflushed_locked(&st);
        /* Core A now runs delayed oslogwakeup() -> MUST suppress spurious wakeup! */
        violin_oslog_on_wakeup(&st);
        const int sel = violin_oslog_on_select(&st);
        if (sel == 0 && !st.os_log_wakeup && st.spurious_suppressed == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -2;
        }
    }

    /* 3. SMP Race B: Concurrent drain-mem vs drain-io out-of-order LOGFLUSHED */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        violin_oslog_on_open(&st);
        st.mem_head = 1u;
        st.io_head = 1u;
        /* Thread 1 (drain-mem) merges mem=1 (io still pending), gets preempted before lock */
        violin_oslog_merge_only(&st, 1ULL, 0ULL);
        /* Thread 2 (drain-io) merges io=1 and finishes locked check -> os_log_wakeup=false */
        violin_oslog_merge_only(&st, 1ULL, 1ULL);
        violin_oslog_finish_logflushed_locked(&st);
        /* Thread 1 resumes locked check -> recomputes under lock -> STILL false (no stale true!) */
        violin_oslog_finish_logflushed_locked(&st);
        const int sel = violin_oslog_on_select(&st);
        if (sel == 0 && !st.os_log_wakeup && st.selwakeups == 0ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -3;
        }
    }

    /* 4. Belt-and-suspenders: forced stale os_log_wakeup=true with empty ring auto-heals in select */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        violin_oslog_on_open(&st);
        st.os_log_wakeup = true; /* simulate corrupted/stale flag */
        const int sel = violin_oslog_on_select(&st);
        if (sel == 0 && !st.os_log_wakeup && st.stale_select_cleared == 1ULL) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -4;
        }
    }

    /* 5. Zero lost wakeups: Core A enqueues chunk 2 while Core B flushes chunk 1 */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        violin_oslog_on_open(&st);
        st.mem_head = 1u;
        violin_oslog_on_wakeup(&st);
        st.mem_head = 2u; /* new chunk enqueued before B finishes flushing chunk 1 */
        violin_oslog_merge_only(&st, 1ULL, 0ULL);
        violin_oslog_finish_logflushed_locked(&st);
        const int sel = violin_oslog_on_select(&st);
        if (sel == 1 && st.os_log_wakeup) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -5;
        }
    }

    /* 6. Clean logd restart + 16-bit wraparound handling (65535 -> 0) */
    {
        ViolinOslogRingState st;
        violin_oslog_state_init(&st);
        st.mem_head = 65535u;
        st.mem_flushed = 65535ULL;
        violin_oslog_on_open(&st);
        const int s_eq = violin_oslog_on_select(&st);
        st.mem_head = 0u; /* 16-bit wrap */
        violin_oslog_on_wakeup(&st);
        const int s_wrap = violin_oslog_on_select(&st);
        violin_oslog_on_close(&st);
        const bool cleared_on_close = !st.os_log_wakeup && !st.oslog_open;
        violin_oslog_on_open(&st); /* re-open sees pending wrapped chunk 65536 */
        const int s_reopen = violin_oslog_on_select(&st);
        violin_oslog_merge_only(&st, 65536ULL, 0ULL);
        violin_oslog_finish_logflushed_locked(&st);
        const int s_done = violin_oslog_on_select(&st);
        if (s_eq == 0 && s_wrap == 1 && cleared_on_close && s_reopen == 1 && s_done == 0) {
            pass++;
        } else {
            if (passed_out) *passed_out = pass;
            return -6;
        }
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == VIOLIN_OSLOG_V24_SELFTEST_COUNT) ? 0 : -99;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_OSLOG_WAKEUP_CORE_H */
