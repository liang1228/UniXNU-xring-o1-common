/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ViolinAudioHalStatsCore.h — audio-hw v1.6 shared HAL callback telemetry ABI
 * (Xiaomi Pad 7S Pro violin / XRING O1 / iPadOS 27.0.1 24A446 arm64e).
 *
 * Preserves 100% binary layout compatibility with v1.5 (392 B at control-page offset 1024):
 *     0    .. 127   ViolinAudioControl      (ViolinAudioAbi.h, unchanged)
 *     1024 .. 2047  ViolinAudioHalStats     (this header, 0x188 B, unchanged offsets)
 *     2048 .. 2559  ViolinAudioDiag         (ViolinAudioAbi.h, unchanged)
 *     2560 .. 3587  ViolinAudioTrace        (ViolinAudioAbi.h, unchanged)
 *
 * v1.6 Layer-1 Fix (#207):
 *   - Permanently locks kAudioDevicePropertyTransportType to Thunderbolt ('thun')
 *     matching UniXNU-sheng (sheng.md:1007, dby-w09.md:516). Switching to 'bltn' poisoned
 *     audiomxd routing in #193/#205.
 *   - vah_transport_clamp() always returns 0u ('thun') and vah_transport_fourcc() always
 *     returns VAH_TRANSPORT_THUNDERBOLT ('thun'), keeping the audio.transport knob ABI-safe
 *     while preventing accidental 'bltn' switches.
 *   - vah_attach() stamps transport_cur = VAH_TRANSPORT_THUNDERBOLT so diag.audio.hal
 *     reports tp=0/0/thun(...) cleanly without any background HAL dispatch timer.
 *
 * Pure C11, freestanding (no libc, no FP, no allocation); EL1-safe: only 32/64-bit naturally
 * aligned fields, byte-wise text emission, no halfword accesses.
 */
#ifndef VIOLIN_AUDIO_HAL_STATS_CORE_H
#define VIOLIN_AUDIO_HAL_STATS_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "ViolinAudioAbi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VAH_STATS_OFFSET          1024u
#define VAH_STATS_MAGIC           0x48535431u /* 'HST1' */
#define VAH_STATS_ABI             1u
#define VAH_HAL_VERSION           0x00010006u /* 1.6 */
#define VAH_OP_COUNT              11u         /* 10 documented IO operations + "other" */
#define VAH_OP_OTHER              10u
#define VAH_BUNDLE_LEN            32u

#define VAH_TRANSPORT_THUNDERBOLT 0x7468756Eu /* 'thun' (permanently locked in v1.6) */
#define VAH_TRANSPORT_BUILTIN     0x626C746Eu /* 'bltn' (retired in v1.6) */
#define VAH_TRANSPORT_REQ_MAX     0u          /* Locked to 0 ('thun') */

#define VAH_FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8) | (uint32_t)(uint8_t)(d))

/* AudioServerPlugIn IO operation IDs (AudioServerPlugIn.h; four-char codes) */
#define VAH_IOOP_THREAD          VAH_FOURCC('t', 'h', 'r', 'd')
#define VAH_IOOP_CYCLE           VAH_FOURCC('c', 'y', 'c', 'l')
#define VAH_IOOP_READ_INPUT      VAH_FOURCC('r', 'e', 'a', 'd')
#define VAH_IOOP_CONVERT_INPUT   VAH_FOURCC('c', 'i', 'n', 'p')
#define VAH_IOOP_PROCESS_INPUT   VAH_FOURCC('p', 'i', 'n', 'p')
#define VAH_IOOP_PROCESS_OUTPUT  VAH_FOURCC('p', 'o', 'u', 't')
#define VAH_IOOP_MIX_OUTPUT      VAH_FOURCC('m', 'i', 'x', 'o')
#define VAH_IOOP_PROCESS_MIX     VAH_FOURCC('p', 'm', 'i', 'x')
#define VAH_IOOP_CONVERT_MIX     VAH_FOURCC('c', 'm', 'i', 'x')
#define VAH_IOOP_WRITE_MIX       VAH_FOURCC('r', 'i', 't', 'e')

typedef struct {
    /* 0x000: header (HAL-owned) */
    volatile uint32_t magic;
    volatile uint32_t abi;
    volatile uint32_t loads;
    volatile uint32_t hal_version;
    /* 0x010: kernel-owned request words (HAL never writes these) */
    volatile uint32_t transport_req;
    volatile uint32_t kernel_seq;
    /* 0x018: transport state (HAL-owned, locked to 'thun' in v1.6) */
    volatile uint32_t transport_cur;
    volatile uint32_t transport_changes;
    volatile int32_t  transport_notify_rc;
    volatile uint32_t transport_polls;
    /* 0x028: GetZeroTimeStamp */
    volatile uint32_t zts_calls;
    volatile uint32_t zts_err;
    volatile uint64_t zts_last_sample;
    volatile uint64_t zts_last_host;
    volatile uint64_t zts_last_now;
    /* 0x048: StartIO / StopIO */
    volatile uint32_t start_calls;
    volatile uint32_t start_err;
    volatile uint32_t stop_calls;
    volatile uint32_t io_users;
    volatile uint32_t last_start_client;
    volatile uint32_t last_stop_client;
    volatile int32_t  last_start_rc;
    volatile uint32_t reserved0;
    /* 0x068: Add/RemoveDeviceClient + configuration changes */
    volatile uint32_t add_calls;
    volatile uint32_t remove_calls;
    volatile int32_t  last_add_pid;
    volatile int32_t  last_remove_pid;
    volatile uint32_t last_add_client;
    volatile uint32_t last_remove_client;
    volatile uint32_t cfg_change_calls;
    volatile uint32_t cfg_abort_calls;
    /* 0x088: WillDoIOOperation */
    volatile uint32_t will_calls;
    volatile uint32_t will_mask;      /* bit i = op index i was queried */
    volatile uint32_t will_yes_mask;  /* bit i = we answered outWillDo=true */
    volatile uint32_t unknown_op_last;
    /* 0x098: Begin/Do/EndIOOperation per op index */
    volatile uint32_t begin[VAH_OP_COUNT];
    volatile uint32_t doio[VAH_OP_COUNT];
    volatile uint32_t end[VAH_OP_COUNT];
    /* 0x11C: DoIOOperation stream breakdown */
    volatile uint32_t do_out_stream;
    volatile uint32_t do_in_stream;
    volatile uint32_t do_other_stream;
    volatile uint32_t last_other_stream;
    volatile uint32_t last_do_op;
    volatile uint32_t last_do_stream;
    volatile uint32_t last_do_frames;
    volatile uint32_t last_begin_frames;
    volatile uint32_t do_null_buf;
    /* 0x140: cycle timing (host ticks) and last cycle-info sample times (frames) */
    volatile uint64_t first_cycle_host;
    volatile uint64_t last_cycle_host;
    volatile int64_t  last_cur_sample;
    volatile int64_t  last_out_sample;
    volatile int64_t  last_in_sample;
    /* 0x168: last AddDeviceClient bundle ID tail (NUL-terminated) */
    volatile char     last_add_bundle[VAH_BUNDLE_LEN];
    /* 0x188: StartIO caller backtrace (unslid CoreAudio offsets) + pid (sandbox-free) */
    volatile int32_t  start_pid;
    volatile uint32_t start_bt_count;
    volatile uint32_t start_bt_off[6];
} ViolinAudioHalStats;

#ifdef __cplusplus
#define VAH_STATIC_ASSERT(c, m) static_assert(c, m)
#else
#define VAH_STATIC_ASSERT(c, m) _Static_assert(c, m)
#endif

VAH_STATIC_ASSERT(VAH_STATS_OFFSET >= sizeof(ViolinAudioControl), "HalStats after ViolinAudioControl");
VAH_STATIC_ASSERT(VAH_STATS_OFFSET + sizeof(ViolinAudioHalStats) <= VIOLIN_AUDIO_DIAG_OFFSET, "HalStats before Diag");
VAH_STATIC_ASSERT((VAH_STATS_OFFSET % 64u) == 0u, "HalStats cache-line aligned");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, transport_req) == 0x10u, "transport_req offset");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, zts_last_sample) % 8u == 0u, "u64 alignment");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, first_cycle_host) % 8u == 0u, "u64 alignment");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, last_in_sample) % 8u == 0u, "u64 alignment");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, begin) == 0x98u, "begin offset");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, first_cycle_host) == 0x140u, "cycle offset");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, last_add_bundle) == 0x168u, "bundle offset");
VAH_STATIC_ASSERT(offsetof(ViolinAudioHalStats, start_pid) == 0x188u, "start_pid offset");
VAH_STATIC_ASSERT(sizeof(ViolinAudioHalStats) == 0x1A8u, "HalStats size");

/* ------------------------------------------------------------------ helpers */

static inline ViolinAudioHalStats *vah_stats_from_page(void *ctrl_page)
{
    return ctrl_page ? (ViolinAudioHalStats *)((uint8_t *)ctrl_page + VAH_STATS_OFFSET) : (ViolinAudioHalStats *)0;
}

static inline const ViolinAudioHalStats *vah_stats_from_page_c(const void *ctrl_page)
{
    return ctrl_page ? (const ViolinAudioHalStats *)((const uint8_t *)ctrl_page + VAH_STATS_OFFSET)
                     : (const ViolinAudioHalStats *)0;
}

static inline uint32_t vah_op_index(uint32_t op)
{
    switch (op) {
    case VAH_IOOP_THREAD:         return 0u;
    case VAH_IOOP_CYCLE:          return 1u;
    case VAH_IOOP_READ_INPUT:     return 2u;
    case VAH_IOOP_CONVERT_INPUT:  return 3u;
    case VAH_IOOP_PROCESS_INPUT:  return 4u;
    case VAH_IOOP_PROCESS_OUTPUT: return 5u;
    case VAH_IOOP_MIX_OUTPUT:     return 6u;
    case VAH_IOOP_PROCESS_MIX:    return 7u;
    case VAH_IOOP_CONVERT_MIX:    return 8u;
    case VAH_IOOP_WRITE_MIX:      return 9u;
    default:                      return VAH_OP_OTHER;
    }
}

/* v1.6: transport is permanently locked to 0 ('thun') */
static inline uint32_t vah_transport_clamp(uint32_t req)
{
    (void)req;
    return 0u;
}

static inline uint32_t vah_transport_fourcc(uint32_t req)
{
    (void)req;
    return VAH_TRANSPORT_THUNDERBOLT;
}

static inline void vah_inc(volatile uint32_t *p)
{
    __atomic_fetch_add(p, 1u, __ATOMIC_RELAXED);
}

static inline void vah_st32(volatile uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void vah_sti32(volatile int32_t *p, int32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void vah_st64(volatile uint64_t *p, uint64_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void vah_sti64(volatile int64_t *p, int64_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline void vah_or32(volatile uint32_t *p, uint32_t bits)
{
    __atomic_fetch_or(p, bits, __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------- HAL recorders */

/* Stamp the region on every (re)connect; counters are cumulative across audiomxd restarts. */
static inline void vah_attach(ViolinAudioHalStats *s, uint32_t hal_version)
{
    if (!s) return;
    vah_st32(&s->abi, VAH_STATS_ABI);
    vah_st32(&s->hal_version, hal_version);
    vah_st32(&s->transport_cur, VAH_TRANSPORT_THUNDERBOLT);
    vah_inc(&s->loads);
    __atomic_store_n(&s->magic, VAH_STATS_MAGIC, __ATOMIC_RELEASE);
}

static inline void vah_record_zts(ViolinAudioHalStats *s, int32_t rc, uint64_t sample, uint64_t host, uint64_t now)
{
    if (!s) return;
    vah_inc(&s->zts_calls);
    if (rc != 0) {
        vah_inc(&s->zts_err);
        return;
    }
    vah_st64(&s->zts_last_sample, sample);
    vah_st64(&s->zts_last_host, host);
    vah_st64(&s->zts_last_now, now);
}

static inline void vah_record_start(ViolinAudioHalStats *s, uint32_t client, int32_t rc, uint32_t io_users)
{
    if (!s) return;
    vah_inc(&s->start_calls);
    if (rc != 0) vah_inc(&s->start_err);
    vah_st32(&s->last_start_client, client);
    vah_sti32(&s->last_start_rc, rc);
    vah_st32(&s->io_users, io_users);
}

static inline void vah_record_stop(ViolinAudioHalStats *s, uint32_t client, uint32_t io_users)
{
    if (!s) return;
    vah_inc(&s->stop_calls);
    vah_st32(&s->last_stop_client, client);
    vah_st32(&s->io_users, io_users);
}

/* tail-copy (keeps the most specific end of long reverse-DNS IDs); src may be NULL */
static inline void vah_copy_bundle_tail(volatile char *dst, const char *src)
{
    size_t n = 0u;
    if (src) {
        while (src[n] != '\0' && n < 4096u) n++;
    }
    size_t start = (n > (VAH_BUNDLE_LEN - 1u)) ? (n - (VAH_BUNDLE_LEN - 1u)) : 0u;
    size_t i = 0u;
    for (; start + i < n && i < VAH_BUNDLE_LEN - 1u; ++i) {
        char c = src[start + i];
        dst[i] = (c >= 0x20 && c <= 0x7e && c != ' ') ? c : '_';
    }
    for (; i < VAH_BUNDLE_LEN; ++i) {
        dst[i] = '\0';
    }
}

static inline void vah_record_client(ViolinAudioHalStats *s, int add, uint32_t client, int32_t pid, const char *bundle)
{
    if (!s) return;
    if (add) {
        vah_inc(&s->add_calls);
        vah_st32(&s->last_add_client, client);
        vah_sti32(&s->last_add_pid, pid);
        vah_copy_bundle_tail(s->last_add_bundle, bundle);
    } else {
        vah_inc(&s->remove_calls);
        vah_st32(&s->last_remove_client, client);
        vah_sti32(&s->last_remove_pid, pid);
    }
}

static inline void vah_record_cfg(ViolinAudioHalStats *s, int abort_change)
{
    if (!s) return;
    vah_inc(abort_change ? &s->cfg_abort_calls : &s->cfg_change_calls);
}

static inline void vah_record_will(ViolinAudioHalStats *s, uint32_t op, int will)
{
    if (!s) return;
    const uint32_t idx = vah_op_index(op);
    vah_inc(&s->will_calls);
    vah_or32(&s->will_mask, 1u << idx);
    if (will) vah_or32(&s->will_yes_mask, 1u << idx);
    if (idx == VAH_OP_OTHER) vah_st32(&s->unknown_op_last, op);
}

static inline void vah_record_begin(ViolinAudioHalStats *s, uint32_t op, uint32_t frames, uint64_t now)
{
    if (!s) return;
    const uint32_t idx = vah_op_index(op);
    vah_inc(&s->begin[idx]);
    if (idx == VAH_OP_OTHER) vah_st32(&s->unknown_op_last, op);
    vah_st32(&s->last_begin_frames, frames);
    if (idx == 1u /* cycle */ || idx == 0u /* thread */) {
        uint64_t zero = 0u;
        (void)__atomic_compare_exchange_n(&s->first_cycle_host, &zero, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        vah_st64(&s->last_cycle_host, now);
    }
}

static inline void vah_record_end(ViolinAudioHalStats *s, uint32_t op)
{
    if (!s) return;
    vah_inc(&s->end[vah_op_index(op)]);
}

static inline void vah_record_do(ViolinAudioHalStats *s, uint32_t op, uint32_t stream, uint32_t frames,
                                 uint32_t out_stream_id, uint32_t in_stream_id, int null_buf,
                                 int has_times, int64_t cur_sample, int64_t out_sample, int64_t in_sample)
{
    if (!s) return;
    const uint32_t idx = vah_op_index(op);
    vah_inc(&s->doio[idx]);
    if (idx == VAH_OP_OTHER) vah_st32(&s->unknown_op_last, op);
    if (stream == out_stream_id) {
        vah_inc(&s->do_out_stream);
    } else if (stream == in_stream_id) {
        vah_inc(&s->do_in_stream);
    } else {
        vah_inc(&s->do_other_stream);
        vah_st32(&s->last_other_stream, stream);
    }
    if (null_buf) vah_inc(&s->do_null_buf);
    vah_st32(&s->last_do_op, op);
    vah_st32(&s->last_do_stream, stream);
    vah_st32(&s->last_do_frames, frames);
    if (has_times) {
        vah_sti64(&s->last_cur_sample, cur_sample);
        vah_sti64(&s->last_out_sample, out_sample);
        vah_sti64(&s->last_in_sample, in_sample);
    }
}

/*
 * v1.6: transport is permanently locked to 'thun'; never fires a live 'bltn' change.
 */
static inline uint32_t vah_transport_poll(ViolinAudioHalStats *s, uint32_t *changed_out)
{
    if (changed_out) *changed_out = 0u;
    if (!s) return VAH_TRANSPORT_THUNDERBOLT;
    vah_st32(&s->transport_cur, VAH_TRANSPORT_THUNDERBOLT);
    return VAH_TRANSPORT_THUNDERBOLT;
}

/* Kernel side: always stores 0u ('thun') so audio.transport remains ABI-safe and locked. */
static inline uint32_t vah_kernel_set_transport(ViolinAudioHalStats *s, uint32_t knob)
{
    const uint32_t req = vah_transport_clamp(knob);
    if (!s) return req;
    __atomic_store_n(&s->transport_req, req, __ATOMIC_RELEASE);
    vah_inc(&s->kernel_seq);
    return req;
}

/* --------------------------------------------------- freestanding text emitter */

typedef struct {
    char    *p;
    size_t   cap;
    size_t   len;
    uint32_t trunc;
} vah_buf_t;

static inline void vah_buf_init(vah_buf_t *b, char *out, size_t cap)
{
    b->p = out;
    b->cap = out ? cap : 0u;
    b->len = 0u;
    b->trunc = 0u;
    if (b->p && b->cap > 0u) b->p[0] = '\0';
}

static inline void vah_putc(vah_buf_t *b, char c)
{
    if (b->p && b->len + 1u < b->cap) {
        b->p[b->len] = c;
        b->len++;
        b->p[b->len] = '\0';
    } else {
        b->trunc = 1u;
    }
}

static inline void vah_puts(vah_buf_t *b, const char *s)
{
    if (!s) return;
    for (size_t i = 0u; s[i] != '\0'; ++i) vah_putc(b, s[i]);
}

static inline void vah_putu64(vah_buf_t *b, uint64_t v)
{
    char tmp[20];
    uint32_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (uint32_t)(v % 10u));
        v /= 10u;
    } while (v != 0u && n < 20u);
    while (n > 0u) vah_putc(b, tmp[--n]);
}

static inline void vah_puti64(vah_buf_t *b, int64_t v)
{
    if (v < 0) {
        vah_putc(b, '-');
        vah_putu64(b, (uint64_t)0 - (uint64_t)v);
    } else {
        vah_putu64(b, (uint64_t)v);
    }
}

static inline void vah_puthex(vah_buf_t *b, uint64_t v, uint32_t min_digits)
{
    static const char kHex[16] = { '0', '1', '2', '3', '4', '5', '6', '7',
                                   '8', '9', 'a', 'b', 'c', 'd', 'e', 'f' };
    char tmp[16];
    uint32_t n = 0u;
    do {
        tmp[n++] = kHex[v & 0xFu];
        v >>= 4;
    } while ((v != 0u || n < min_digits) && n < 16u);
    vah_putc(b, '0');
    vah_putc(b, 'x');
    while (n > 0u) vah_putc(b, tmp[--n]);
}

static inline int vah_fourcc_printable(uint32_t v)
{
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint32_t c = (v >> (24u - 8u * i)) & 0xFFu;
        if (c < 0x21u || c > 0x7Eu || c == ',' || c == '@' || c == '=') return 0;
    }
    return 1;
}

static inline void vah_putfourcc(vah_buf_t *b, uint32_t v)
{
    if (vah_fourcc_printable(v)) {
        for (uint32_t i = 0u; i < 4u; ++i) vah_putc(b, (char)((v >> (24u - 8u * i)) & 0xFFu));
    } else {
        vah_puthex(b, v, 1u);
    }
}

static inline void vah_putkv(vah_buf_t *b, const char *key, uint64_t v)
{
    vah_puts(b, key);
    vah_putu64(b, v);
}

static inline void vah_put_scope(vah_buf_t *b, uint32_t c)
{
    c &= 0xFFu;
    vah_putc(b, (c >= 0x61u && c <= 0x7Au) ? (char)c : '?');
}

static inline void vah_put_array(vah_buf_t *b, const char *key, const volatile uint32_t *a, uint32_t n)
{
    vah_puts(b, key);
    vah_putc(b, '[');
    for (uint32_t i = 0u; i < n; ++i) {
        if (i) vah_putc(b, ',');
        vah_putu64(b, a[i]);
    }
    vah_putc(b, ']');
}

static inline size_t vah_buf_finish(vah_buf_t *b)
{
    if (b->trunc && b->p && b->cap >= 2u) {
        /* mark truncation with a trailing '+' (overwrite last char if full) */
        if (b->len + 1u >= b->cap) b->len = b->cap - 2u;
        b->p[b->len] = '+';
        b->len++;
        b->p[b->len] = '\0';
    }
    return b->len;
}

/* -------------------------------------------------------------- diag formatters */

/* diag.audio.hal : callback summary (one line, <= cap-1 chars) */
static inline size_t vah_format_hal(const ViolinAudioHalStats *s, uint32_t kernel_knob, char *out, size_t cap)
{
    vah_buf_t b;
    vah_buf_init(&b, out, cap);
    vah_puts(&b, "audio_hal v=1.6");
    if (!s) {
        vah_puts(&b, " ctrl=0");
        return vah_buf_finish(&b);
    }
    const uint32_t mg = (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) == VAH_STATS_MAGIC) ? 1u : 0u;
    vah_putkv(&b, " mg=", mg);
    vah_putkv(&b, " abi=", s->abi);
    vah_putkv(&b, " ld=", s->loads);
    vah_puts(&b, " hv=");
    vah_puthex(&b, s->hal_version, 1u);
    vah_putkv(&b, " tp=", vah_transport_clamp(kernel_knob));
    vah_putc(&b, '/');
    vah_putkv(&b, "", s->transport_req);
    vah_putc(&b, '/');
    if (s->transport_cur) vah_putfourcc(&b, s->transport_cur); else vah_putc(&b, '-');
    vah_putkv(&b, "(chg=", s->transport_changes);
    vah_puts(&b, ",rc=");
    vah_puti64(&b, s->transport_notify_rc);
    vah_putkv(&b, ",poll=", s->transport_polls);
    vah_putkv(&b, ",ks=", s->kernel_seq);
    vah_putc(&b, ')');
    vah_putkv(&b, " zts=", s->zts_calls);
    vah_putkv(&b, "/", s->zts_err);
    vah_putkv(&b, "(s=", s->zts_last_sample);
    vah_putkv(&b, ",h=", s->zts_last_host);
    vah_putkv(&b, ",n=", s->zts_last_now);
    vah_putc(&b, ')');
    vah_putkv(&b, " st=", s->start_calls);
    vah_putkv(&b, "/", s->start_err);
    vah_putkv(&b, "/", s->stop_calls);
    vah_putkv(&b, "(u=", s->io_users);
    vah_putkv(&b, ",c=", s->last_start_client);
    vah_putkv(&b, "/", s->last_stop_client);
    vah_puts(&b, ",rc=");
    vah_puti64(&b, s->last_start_rc);
    vah_putc(&b, ')');
    vah_putkv(&b, " cl=", s->add_calls);
    vah_putkv(&b, "/", s->remove_calls);
    vah_puts(&b, "(pid=");
    vah_puti64(&b, s->last_add_pid);
    vah_putc(&b, '/');
    vah_puti64(&b, s->last_remove_pid);
    vah_putkv(&b, ",id=", s->last_add_client);
    vah_putkv(&b, "/", s->last_remove_client);
    vah_puts(&b, ",b=");
    {
        uint32_t any = 0u;
        for (uint32_t i = 0u; i < VAH_BUNDLE_LEN && s->last_add_bundle[i] != '\0'; ++i) {
            vah_putc(&b, s->last_add_bundle[i]);
            any = 1u;
        }
        if (!any) vah_putc(&b, '-');
    }
    vah_putc(&b, ')');
    vah_putkv(&b, " cfg=", s->cfg_change_calls);
    vah_putkv(&b, "/", s->cfg_abort_calls);
    vah_putkv(&b, " will=", s->will_calls);
    vah_puts(&b, "(m=");
    vah_puthex(&b, s->will_mask, 1u);
    vah_puts(&b, ",y=");
    vah_puthex(&b, s->will_yes_mask, 1u);
    vah_putc(&b, ')');
    vah_putkv(&b, " cyc=", s->begin[1]);
    vah_putkv(&b, " rite=", s->doio[9]);
    vah_putkv(&b, "/", s->do_out_stream);
    vah_putkv(&b, " rd=", s->doio[2]);
    vah_putkv(&b, "/", s->do_in_stream);
    vah_putkv(&b, " xs=", s->do_other_stream);
    if (s->start_bt_count > 0u || s->start_pid != 0) {
        uint32_t nbt = s->start_bt_count < 6u ? s->start_bt_count : 6u;
        vah_puts(&b, " bt=");
        vah_puti64(&b, s->start_pid);
        vah_puts(&b, ":(");
        for (uint32_t i = 0u; i < nbt; ++i) {
            if (i > 0u) vah_putc(&b, ',');
            vah_puthex(&b, s->start_bt_off[i], 1u);
        }
        vah_putc(&b, ')');
    }
    return vah_buf_finish(&b);
}

/* diag.audio.halio : per-op Begin/Do/End arrays + stream breakdown + cycle timing */
static inline size_t vah_format_halio(const ViolinAudioHalStats *s, char *out, size_t cap)
{
    vah_buf_t b;
    vah_buf_init(&b, out, cap);
    vah_puts(&b, "audio_halio");
    if (!s) {
        vah_puts(&b, " ctrl=0");
        return vah_buf_finish(&b);
    }
    vah_put_array(&b, " beg=", s->begin, VAH_OP_COUNT);
    vah_put_array(&b, " do=", s->doio, VAH_OP_COUNT);
    vah_put_array(&b, " end=", s->end, VAH_OP_COUNT);
    vah_putkv(&b, " ds=(o=", s->do_out_stream);
    vah_putkv(&b, ",i=", s->do_in_stream);
    vah_putkv(&b, ",x=", s->do_other_stream);
    vah_putkv(&b, ",lx=", s->last_other_stream);
    vah_putkv(&b, ",nb=", s->do_null_buf);
    vah_puts(&b, ") last=(op=");
    if (s->last_do_op) vah_putfourcc(&b, s->last_do_op); else vah_putc(&b, '-');
    vah_putkv(&b, ",st=", s->last_do_stream);
    vah_putkv(&b, ",fr=", s->last_do_frames);
    vah_putkv(&b, ",bf=", s->last_begin_frames);
    vah_puts(&b, ",uop=");
    if (s->unknown_op_last) vah_putfourcc(&b, s->unknown_op_last); else vah_putc(&b, '-');
    vah_putkv(&b, ") cyc=(f=", s->first_cycle_host);
    vah_putkv(&b, ",l=", s->last_cycle_host);
    vah_puts(&b, ") ts=(c=");
    vah_puti64(&b, s->last_cur_sample);
    vah_puts(&b, ",o=");
    vah_puti64(&b, s->last_out_sample);
    vah_puts(&b, ",i=");
    vah_puti64(&b, s->last_in_sample);
    vah_putc(&b, ')');
    return vah_buf_finish(&b);
}

/* diag.audio.props : unknown-property table already collected by the HAL (ViolinAudioDiag) */
static inline size_t vah_format_props(const ViolinAudioDiag *d, char *out, size_t cap)
{
    vah_buf_t b;
    vah_buf_init(&b, out, cap);
    vah_puts(&b, "audio_props");
    if (!d) {
        vah_puts(&b, " ctrl=0");
        return vah_buf_finish(&b);
    }
    uint32_t n = d->count;
    vah_putkv(&b, " n=", n);
    vah_putkv(&b, " ld=", d->loads);
    if (n > VIOLIN_AUDIO_DIAG_SLOTS) n = VIOLIN_AUDIO_DIAG_SLOTS;
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t w = d->where[i];
        vah_putc(&b, ' ');
        vah_putfourcc(&b, d->selector[i]);
        vah_putc(&b, '@');
        vah_putu64(&b, (w >> 24) & 0xFFu);
        vah_put_scope(&b, w);
    }
    return vah_buf_finish(&b);
}

#define VAH_TRACE_PER_PAGE 22u

static inline uint32_t vah_trace_pages(const ViolinAudioTrace *t)
{
    uint32_t n = t ? t->count : 0u;
    if (n > VIOLIN_AUDIO_TRACE_SLOTS) n = VIOLIN_AUDIO_TRACE_SLOTS;
    const uint32_t pages = (n + VAH_TRACE_PER_PAGE - 1u) / VAH_TRACE_PER_PAGE;
    return pages ? pages : 1u;
}

/* diag.audio.trace : one page (22 entries) of the HAL property trace */
static inline size_t vah_format_trace_page(const ViolinAudioTrace *t, uint32_t page, char *out, size_t cap)
{
    vah_buf_t b;
    vah_buf_init(&b, out, cap);
    vah_puts(&b, "audio_trace");
    if (!t) {
        vah_puts(&b, " ctrl=0");
        return vah_buf_finish(&b);
    }
    uint32_t n = t->count;
    if (n > VIOLIN_AUDIO_TRACE_SLOTS) n = VIOLIN_AUDIO_TRACE_SLOTS;
    const uint32_t pages = vah_trace_pages(t);
    page %= pages;
    vah_putkv(&b, " p=", page + 1u);
    vah_putkv(&b, "/", pages);
    vah_putkv(&b, " n=", n);
    const uint32_t first = page * VAH_TRACE_PER_PAGE;
    for (uint32_t i = first; i < n && i < first + VAH_TRACE_PER_PAGE; ++i) {
        const uint32_t sel = t->entry[i][0];
        const uint32_t info = t->entry[i][1];
        vah_putc(&b, ' ');
        vah_putfourcc(&b, sel);
        vah_putc(&b, '@');
        vah_putu64(&b, (info >> 24) & 0xFFu);
        vah_put_scope(&b, info >> 16);
        vah_putc(&b, (info & 1u) ? 'S' : 'G');
        if (info & 2u) vah_putc(&b, '!');
    }
    return vah_buf_finish(&b);
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_AUDIO_HAL_STATS_CORE_H */
