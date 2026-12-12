/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room freestanding C11 HOT1/HOTR binary wire protocol, 16-way TCP tunnel
 * framing ABI, 16-case kernel selftest, and zero-heap diag.hotd formatter.
 * Zero external library dependencies (nm -u == empty under -ffreestanding -mgeneral-regs-only).
 */
#ifndef XRING_HOTD_PROTO_CORE_H
#define XRING_HOTD_PROTO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XringDualCdcCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Wire Protocol Constants (compatible with HOT1/HOTR + OP_OS_LOG=18) ---- */
#define XR_HOTD_HDR_BYTES         20u
#define XR_HOTD_MAX_PAYLOAD       (512u * 1024u)
#define XR_HOTD_MAX_TUNNELS       16u
#define XR_HOTD_TUN_TX_CAP        65536u
#define XR_HOTD_TUN_XFER_HDR_SIZE 80u
#define XR_HOTD_PULL_DEFAULT_CHUNK 32736u
#define XR_HOTD_PULL_MIN_CHUNK    4096u
#define XR_HOTD_PULL_MAX_CHUNK    262144u
#define XR_HOTD_SELFTEST_EXPECTED 16u

#define XR_HOTD_OP_PING        1u
#define XR_HOTD_OP_PUT_BEGIN   2u
#define XR_HOTD_OP_PUT_CHUNK   3u
#define XR_HOTD_OP_PUT_FINISH  4u
#define XR_HOTD_OP_GET_FILE    5u
#define XR_HOTD_OP_SYSCTL      6u
#define XR_HOTD_OP_RESPRING    7u
#define XR_HOTD_OP_REVERT      8u
#define XR_HOTD_OP_PS          9u
#define XR_HOTD_OP_RUN         10u
#define XR_HOTD_OP_BENCH_RX    11u
#define XR_HOTD_OP_BENCH_TX    12u
#define XR_HOTD_OP_STAT        13u
#define XR_HOTD_OP_TUN_OPEN    14u
#define XR_HOTD_OP_TUN_CLOSE   15u
#define XR_HOTD_OP_TUN_XFER    16u
#define XR_HOTD_OP_TUN_RESET   17u
#define XR_HOTD_OP_OS_LOG      18u

enum XringHotdDecResult {
    XR_HOTD_DEC_NEED_MORE = 0,
    XR_HOTD_DEC_OK        = 1,
    XR_HOTD_DEC_CRC_ERR   = -1,
    XR_HOTD_DEC_TOO_LARGE = -2
};

typedef struct {
    bool     expect_req; /* true: "HOT1", false: "HOTR" */
    uint8_t  state;      /* 0=magic, 1=hdr_rest, 2=payload */
    uint8_t  magic_pos;
    uint8_t  hdr_pos;
    uint8_t  hdr_bytes[16];
    uint32_t op_or_status;
    uint32_t seq;
    uint32_t payload_len;
    uint32_t payload_crc;
    uint32_t payload_pos;
    uint8_t *payload_buf;
    size_t   payload_cap;
} XringHotdFrameDecoder;

typedef struct {
    uint32_t active_mask;
    uint32_t eof_mask;
    uint32_t rx_count;
    uint32_t reserved;
    uint32_t tx_free[XR_HOTD_MAX_TUNNELS];
} XringHotdTunXferRepHdr;

typedef struct {
    uint32_t dual_cdc_knob;
    uint32_t dual_cdc_active;
    uint32_t devfs_ready;
    uint32_t data_ready;
    uint32_t open_count;
    uint32_t generation;
    uint32_t rx_pending;
    uint32_t tx_free;
    uint32_t selftest_ok;
    uint32_t clear_stalls;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t tx_zlp;
    uint64_t rx_errors;
    uint64_t tx_errors;
} XringHotdDiagSnapshot;

/* ---- Little-Endian Helpers ---- */
static inline void xr_hotd_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static inline uint32_t xr_hotd_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

/* ---- Compact Tableless IEEE 802.3 CRC-32 (zero BSS / zero stack table) ---- */
static inline uint32_t xr_hotd_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

static inline uint32_t xr_hotd_crc32(const uint8_t *data, size_t len)
{
    if (data == NULL && len > 0u) {
        return 0u;
    }
    return ~xr_hotd_crc32_update(0xFFFFFFFFu, data, len);
}

/* ---- Wave-29 Safe Pull Chunk Math (avoids exact 512B USB-HS reply multiple) ---- */
static inline uint32_t xr_hotd_choose_safe_pull_chunk(uint32_t requested)
{
    uint32_t n = requested;
    if (n < XR_HOTD_PULL_MIN_CHUNK) n = XR_HOTD_PULL_MIN_CHUNK;
    if (n > XR_HOTD_PULL_MAX_CHUNK) n = XR_HOTD_PULL_MAX_CHUNK;
    if (((28u + n) % 512u) == 0u) {
        n = (n > XR_HOTD_PULL_MIN_CHUNK + 4u) ? (n - 4u) : XR_HOTD_PULL_MIN_CHUNK;
    }
    return n;
}

/* ---- HOT1/HOTR Frame Encoder & Streaming Decoder ---- */
static inline size_t xr_hotd_encode_frame(uint8_t *out, size_t cap, bool is_req,
                                          uint32_t op_or_status, uint32_t seq,
                                          const uint8_t *payload, uint32_t payload_len)
{
    if (out == NULL || payload_len > XR_HOTD_MAX_PAYLOAD) {
        return 0u;
    }
    if (cap < XR_HOTD_HDR_BYTES + (size_t)payload_len) {
        return 0u;
    }
    out[0] = (uint8_t)'H';
    out[1] = (uint8_t)'O';
    out[2] = (uint8_t)'T';
    out[3] = is_req ? (uint8_t)'1' : (uint8_t)'R';
    xr_hotd_put_le32(out + 4u, op_or_status);
    xr_hotd_put_le32(out + 8u, seq);
    xr_hotd_put_le32(out + 12u, payload_len);
    xr_hotd_put_le32(out + 16u, (payload_len > 0u && payload != NULL) ? xr_hotd_crc32(payload, payload_len) : 0u);
    if (payload_len > 0u && payload != NULL) {
        xr_dcdc_memcpy(out + XR_HOTD_HDR_BYTES, payload, payload_len);
    }
    return XR_HOTD_HDR_BYTES + (size_t)payload_len;
}

static inline void xr_hotd_decoder_init(XringHotdFrameDecoder *d, bool expect_req,
                                        uint8_t *payload_buf, size_t payload_cap)
{
    if (d == NULL) {
        return;
    }
    xr_dcdc_memzero(d, sizeof(*d));
    d->expect_req = expect_req;
    d->payload_buf = payload_buf;
    d->payload_cap = payload_cap;
}

static inline int xr_hotd_decoder_feed(XringHotdFrameDecoder *d, const uint8_t *in, size_t len)
{
    if (d == NULL || (in == NULL && len > 0u)) {
        return XR_HOTD_DEC_TOO_LARGE;
    }
    const uint8_t m3 = d->expect_req ? (uint8_t)'1' : (uint8_t)'R';
    const uint8_t magic[4] = {(uint8_t)'H', (uint8_t)'O', (uint8_t)'T', m3};

    for (size_t i = 0u; i < len; i++) {
        uint8_t b = in[i];
        if (d->state == 0u) {
            if (b == magic[d->magic_pos]) {
                d->magic_pos++;
                if (d->magic_pos == 4u) {
                    d->state = 1u;
                    d->hdr_pos = 0u;
                }
            } else {
                d->magic_pos = (b == magic[0]) ? 1u : 0u;
            }
        } else if (d->state == 1u) {
            d->hdr_bytes[d->hdr_pos++] = b;
            if (d->hdr_pos == 16u) {
                d->op_or_status = xr_hotd_get_le32(d->hdr_bytes + 0u);
                d->seq = xr_hotd_get_le32(d->hdr_bytes + 4u);
                d->payload_len = xr_hotd_get_le32(d->hdr_bytes + 8u);
                d->payload_crc = xr_hotd_get_le32(d->hdr_bytes + 12u);
                if (d->payload_len > XR_HOTD_MAX_PAYLOAD || d->payload_len > d->payload_cap) {
                    d->state = 0u;
                    d->magic_pos = 0u;
                    return XR_HOTD_DEC_TOO_LARGE;
                }
                if (d->payload_len == 0u) {
                    d->state = 0u;
                    d->magic_pos = 0u;
                    return (d->payload_crc == 0u) ? XR_HOTD_DEC_OK : XR_HOTD_DEC_CRC_ERR;
                }
                d->payload_pos = 0u;
                d->state = 2u;
            }
        } else {
            if (d->payload_buf != NULL) {
                d->payload_buf[d->payload_pos] = b;
            }
            d->payload_pos++;
            if (d->payload_pos == d->payload_len) {
                d->state = 0u;
                d->magic_pos = 0u;
                uint32_t got = xr_hotd_crc32(d->payload_buf, d->payload_len);
                return (got == d->payload_crc) ? XR_HOTD_DEC_OK : XR_HOTD_DEC_CRC_ERR;
            }
        }
    }
    return XR_HOTD_DEC_NEED_MORE;
}

/* ---- 16-Way TCP Tunnel Reply Header Codec (80 B ABI) ---- */
static inline size_t xr_hotd_tun_hdr_encode(uint8_t out[XR_HOTD_TUN_XFER_HDR_SIZE],
                                            const XringHotdTunXferRepHdr *h)
{
    if (out == NULL || h == NULL) {
        return 0u;
    }
    xr_hotd_put_le32(out + 0u, h->active_mask);
    xr_hotd_put_le32(out + 4u, h->eof_mask);
    xr_hotd_put_le32(out + 8u, h->rx_count);
    xr_hotd_put_le32(out + 12u, h->reserved);
    for (uint32_t i = 0u; i < XR_HOTD_MAX_TUNNELS; i++) {
        xr_hotd_put_le32(out + 16u + i * 4u, h->tx_free[i]);
    }
    return XR_HOTD_TUN_XFER_HDR_SIZE;
}

static inline bool xr_hotd_tun_hdr_decode(const uint8_t in[XR_HOTD_TUN_XFER_HDR_SIZE],
                                          XringHotdTunXferRepHdr *h)
{
    if (in == NULL || h == NULL) {
        return false;
    }
    h->active_mask = xr_hotd_get_le32(in + 0u);
    h->eof_mask = xr_hotd_get_le32(in + 4u);
    h->rx_count = xr_hotd_get_le32(in + 8u);
    h->reserved = xr_hotd_get_le32(in + 12u);
    for (uint32_t i = 0u; i < XR_HOTD_MAX_TUNNELS; i++) {
        h->tx_free[i] = xr_hotd_get_le32(in + 16u + i * 4u);
    }
    return true;
}

/* ---- Zero-Heap Single-Line diag.hotd Formatter (<= 512 B) ---- */
static inline void xr_hotd_fmt_str(char *out, size_t cap, size_t *pos, const char *s)
{
    if (out == NULL || cap == 0u || pos == NULL || s == NULL) {
        return;
    }
    while (*s != '\0' && (*pos + 1u) < cap) {
        out[(*pos)++] = *s++;
    }
    out[*pos] = '\0';
}

static inline void xr_hotd_fmt_u64(char *out, size_t cap, size_t *pos, uint64_t v)
{
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && (*pos + 1u) < cap) {
        out[(*pos)++] = tmp[--n];
    }
    if (cap > 0u) {
        out[*pos] = '\0';
    }
}

static inline size_t xr_hotd_format_diag_line(char *out, size_t cap, const XringHotdDiagSnapshot *s)
{
    if (out == NULL || cap < 8u || s == NULL) {
        return 0u;
    }
    size_t pos = 0u;
    out[0] = '\0';
    xr_hotd_fmt_str(out, cap, &pos, "[XRING_HOTD] dual=");
    xr_hotd_fmt_u64(out, cap, &pos, s->dual_cdc_knob);
    xr_hotd_fmt_str(out, cap, &pos, "/");
    xr_hotd_fmt_u64(out, cap, &pos, s->dual_cdc_active);
    xr_hotd_fmt_str(out, cap, &pos, " devfs=");
    xr_hotd_fmt_u64(out, cap, &pos, s->devfs_ready);
    xr_hotd_fmt_str(out, cap, &pos, " rdy=");
    xr_hotd_fmt_u64(out, cap, &pos, s->data_ready);
    xr_hotd_fmt_str(out, cap, &pos, " open=");
    xr_hotd_fmt_u64(out, cap, &pos, s->open_count);
    xr_hotd_fmt_str(out, cap, &pos, " gen=");
    xr_hotd_fmt_u64(out, cap, &pos, s->generation);
    xr_hotd_fmt_str(out, cap, &pos, " rx=");
    xr_hotd_fmt_u64(out, cap, &pos, s->rx_bytes);
    xr_hotd_fmt_str(out, cap, &pos, " tx=");
    xr_hotd_fmt_u64(out, cap, &pos, s->tx_bytes);
    xr_hotd_fmt_str(out, cap, &pos, " zlp=");
    xr_hotd_fmt_u64(out, cap, &pos, s->tx_zlp);
    xr_hotd_fmt_str(out, cap, &pos, " pend=");
    xr_hotd_fmt_u64(out, cap, &pos, s->rx_pending);
    xr_hotd_fmt_str(out, cap, &pos, " txf=");
    xr_hotd_fmt_u64(out, cap, &pos, s->tx_free);
    xr_hotd_fmt_str(out, cap, &pos, " cs=");
    xr_hotd_fmt_u64(out, cap, &pos, s->clear_stalls);
    xr_hotd_fmt_str(out, cap, &pos, " err=");
    xr_hotd_fmt_u64(out, cap, &pos, s->rx_errors);
    xr_hotd_fmt_str(out, cap, &pos, "/");
    xr_hotd_fmt_u64(out, cap, &pos, s->tx_errors);
    xr_hotd_fmt_str(out, cap, &pos, " st=");
    xr_hotd_fmt_u64(out, cap, &pos, s->selftest_ok);
    return pos;
}

/* ---- Deterministic 16-Case In-Kernel Selftest (small stack < 1 KiB, zero heap) ---- */
static inline bool xr_hotd_st_descriptors(void)
{
    uint8_t dev_s[18], dev_d[18], cfg[160];
    xr_dcdc_build_device_desc(dev_s, false);
    xr_dcdc_build_device_desc(dev_d, true);
    if (dev_s[10] != 0x4Cu || dev_d[10] != 0x4Du || dev_d[13] != 0x02u) return false;
    size_t n1 = xr_dcdc_build_config_desc(cfg, sizeof(cfg), false, false, false);
    if (n1 != 75u || cfg[4] != 2u) return false;
    size_t n2 = xr_dcdc_build_config_desc(cfg, sizeof(cfg), true, false, false);
    if (n2 != 141u || cfg[4] != 4u || cfg[75] != 8u || cfg[76] != 0x0Bu) return false;
    return (cfg[75 + 38] == 0x83u && cfg[75 + 54] == 0x04u && cfg[75 + 61] == 0x84u);
}

static inline bool xr_hotd_st_frame_codec(void)
{
    const uint8_t msg[12] = {'V', 'I', 'O', 'L', 'I', 'N', '_', 'H', 'O', 'T', 'D', '!'};
    uint8_t wire[64], out[32];
    size_t wlen = xr_hotd_encode_frame(wire, sizeof(wire), true, XR_HOTD_OP_PING, 7u, msg, 12u);
    if (wlen != 32u) return false;
    XringHotdFrameDecoder dec;
    xr_hotd_decoder_init(&dec, true, out, sizeof(out));
    const uint8_t junk[3] = {0x00u, (uint8_t)'H', 0xFFu};
    if (xr_hotd_decoder_feed(&dec, junk, 3u) != XR_HOTD_DEC_NEED_MORE) return false;
    if (xr_hotd_decoder_feed(&dec, wire, wlen) != XR_HOTD_DEC_OK) return false;
    if (dec.op_or_status != XR_HOTD_OP_PING || dec.seq != 7u || dec.payload_len != 12u) return false;
    for (size_t i = 0u; i < 12u; i++) {
        if (out[i] != msg[i]) return false;
    }
    wire[25] ^= 0x80u;
    xr_hotd_decoder_init(&dec, true, out, sizeof(out));
    return xr_hotd_decoder_feed(&dec, wire, wlen) == XR_HOTD_DEC_CRC_ERR;
}

static inline bool xr_hotd_st_tun_hdr(void)
{
    XringHotdTunXferRepHdr a, b;
    uint8_t raw[XR_HOTD_TUN_XFER_HDR_SIZE];
    xr_dcdc_memzero(&a, sizeof(a));
    xr_dcdc_memzero(&b, sizeof(b));
    a.active_mask = 0xA55Au;
    a.eof_mask = 0x0004u;
    a.rx_count = 3u;
    for (uint32_t i = 0u; i < XR_HOTD_MAX_TUNNELS; i++) {
        a.tx_free[i] = XR_HOTD_TUN_TX_CAP - i * 1024u;
    }
    if (xr_hotd_tun_hdr_encode(raw, &a) != 80u) return false;
    if (!xr_hotd_tun_hdr_decode(raw, &b)) return false;
    if (b.active_mask != a.active_mask || b.eof_mask != a.eof_mask || b.rx_count != 3u) return false;
    return b.tx_free[15] == (XR_HOTD_TUN_TX_CAP - 15u * 1024u);
}

static inline int xring_hotd_core_selftest(uint32_t *passed_out)
{
    uint32_t pass = 0u;

    /* 1. Single & Dual-CDC composite descriptors (75 B vs 141 B, PID 564C vs 564D) */
    if (xr_hotd_st_descriptors()) pass++;
    /* 2. Full-speed & other-speed descriptor MPS patching */
    {
        uint8_t cfg[160];
        size_t n = xr_dcdc_build_config_desc(cfg, sizeof(cfg), true, true, true);
        if (n == 141u && cfg[1] == 7u && cfg[75 + 56] == 64u && cfg[75 + 57] == 0u) pass++;
    }
    /* 3. String descriptor UTF-16LE builder */
    {
        uint8_t sbuf[32];
        size_t sn = xr_dcdc_build_string_desc(sbuf, sizeof(sbuf), "hotd");
        if (sn == 10u && sbuf[0] == 10u && sbuf[1] == 3u && sbuf[2] == 'h' && sbuf[3] == 0u) pass++;
    }
    /* 4. XRING O1 factory GTXFIFOSIZ1..4 non-overlap validator */
    if (xr_dcdc_validate_txfifo_map(0x00238109u, 0x012C8109u, 0x02358109u, 0x033E8109u)) pass++;
    /* 5. Overlapping TxFIFO rejection */
    if (!xr_dcdc_validate_txfifo_map(0x00238109u, 0x00308109u, 0x02358109u, 0x033E8109u)) pass++;
    /* 6. Zero-depth TxFIFO rejection */
    if (!xr_dcdc_validate_txfifo_map(0x00238109u, 0x012C8109u, 0x02350000u, 0x033E8109u)) pass++;
    /* 7. Valid 128 KiB 64B-aligned non-coherent WC DMA pool acceptance */
    {
        uint64_t dummy = 0u;
        uintptr_t aligned = ((uintptr_t)&dummy + 63u) & ~(uintptr_t)63u;
        if (xr_dcdc_validate_dma_pool((const void *)aligned, 0x80100000ULL,
                                      XR_DCDC_P1_DMA_BYTES, XR_DCDC_P1_DMA_BYTES)) {
            pass++;
        }
    }
    /* 8. Misaligned / undersized / wraparound DMA pool rejection */
    {
        uint64_t dummy = 0u;
        uintptr_t aligned = ((uintptr_t)&dummy + 63u) & ~(uintptr_t)63u;
        if (!xr_dcdc_validate_dma_pool((const void *)(aligned + 1u), 0x80100000ULL,
                                       XR_DCDC_P1_DMA_BYTES, XR_DCDC_P1_DMA_BYTES) &&
            !xr_dcdc_validate_dma_pool((const void *)aligned, 0x80100040ULL,
                                       65536u, XR_DCDC_P1_DMA_BYTES) &&
            !xr_dcdc_validate_dma_pool((const void *)aligned, UINT64_MAX - 63ULL,
                                       XR_DCDC_P1_DMA_BYTES, XR_DCDC_P1_DMA_BYTES)) {
            pass++;
        }
    }
    /* 9. DALEPENA mask invariant (Single=0x3B, Dual=0x3BB, non-overlapping bits) */
    if (XR_DCDC_DALEPENA_SINGLE == 0x3Bu && XR_DCDC_DALEPENA_DUAL == 0x3BBu &&
        ((XR_DCDC_DALEPENA_DUAL & ~XR_DCDC_DALEPENA_SINGLE) == ((1u << 7u) | (1u << 8u) | (1u << 9u)))) {
        pass++;
    }
    /* 10. IEEE 802.3 CRC-32 standard check vector */
    {
        static const uint8_t vec[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
        if (xr_hotd_crc32(vec, 9u) == 0xCBF43926u) pass++;
    }
    /* 11. HOT1/HOTR frame encode + junk-resync decode + CRC error rejection */
    if (xr_hotd_st_frame_codec()) pass++;
    /* 12. Oversized payload sanity cap rejection */
    {
        uint8_t bad[20] = {'H', 'O', 'T', '1', 1, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0x00, 0, 0, 0, 0};
        uint8_t out[16];
        XringHotdFrameDecoder dec;
        xr_hotd_decoder_init(&dec, true, out, sizeof(out));
        if (xr_hotd_decoder_feed(&dec, bad, sizeof(bad)) == XR_HOTD_DEC_TOO_LARGE) pass++;
    }
    /* 13. Wave-29 safe pull chunk anti-512B alignment */
    if (xr_hotd_choose_safe_pull_chunk(32736u) == 32736u &&
        xr_hotd_choose_safe_pull_chunk(32740u) == 32736u &&
        xr_hotd_choose_safe_pull_chunk(100u) == XR_HOTD_PULL_MIN_CHUNK &&
        xr_hotd_choose_safe_pull_chunk(500000u) == XR_HOTD_PULL_MAX_CHUNK) {
        pass++;
    }
    /* 14. Atomic wait-skip race guards for /dev/violin-usb read & write */
    if (!xr_hotd_read_should_skip_wait(5u, 5u, 0u, 1) &&
        xr_hotd_read_should_skip_wait(6u, 5u, 0u, 1) &&
        xr_hotd_read_should_skip_wait(5u, 5u, 1u, 1) &&
        !xr_hotd_write_should_skip_wait(5u, 5u, 0u, 1, 1) &&
        xr_hotd_write_should_skip_wait(5u, 5u, 1u, 1, 1) &&
        xr_hotd_write_should_skip_wait(5u, 5u, 0u, 0, 1)) {
        pass++;
    }
    /* 15. 16-way TCP tunnel 80-byte reply header ABI */
    if (xr_hotd_st_tun_hdr()) pass++;
    /* 16. Zero-heap single-line diag.hotd formatter */
    {
        XringHotdDiagSnapshot snap;
        xr_dcdc_memzero(&snap, sizeof(snap));
        snap.dual_cdc_knob = 1u;
        snap.devfs_ready = 1u;
        snap.selftest_ok = 1u;
        char buf[256];
        size_t len = xr_hotd_format_diag_line(buf, sizeof(buf), &snap);
        if (len > 32u && len < sizeof(buf) && buf[0] == '[' && buf[len] == '\0') pass++;
    }

    if (passed_out != NULL) {
        *passed_out = pass;
    }
    return (pass == XR_HOTD_SELFTEST_EXPECTED) ? 0 : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_HOTD_PROTO_CORE_H */
