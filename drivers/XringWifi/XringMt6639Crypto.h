// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringMt6639Crypto.h — Pure C11 WPA2-PSK (IEEE 802.11i) Cryptography & 4-Way Handshake
 *
 * Zero external dependencies, zero heap allocations, 100% host-testable (ASan+UBSan):
 *   - SHA-1 (FIPS 180-4) & HMAC-SHA1 (RFC 2104)
 *   - PBKDF2-HMAC-SHA1 (RFC 2898 / 4096 iterations -> 32B PMK) + 64-hex PMK parser
 *   - IEEE 802.11i PRF-384 ("Pairwise key expansion" -> 16B KCK + 16B KEK + 16B TK)
 *   - AES-128 block decrypt (FIPS 197) & RFC 3394 AES Key Unwrap (for GTK KDE in M3)
 *   - EAPOL-Key M1 parser, M2 builder, M3 verifier/GTK extractor, M4 builder
 */
#ifndef XRING_MT6639_CRYPTO_H
#define XRING_MT6639_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint16_t mt6639_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8u) | (uint16_t)p[1]);
}

#ifndef XRING_MT6639_CORE_H
static inline uint32_t mt6639_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24u) | ((uint32_t)p[1] << 16u) |
           ((uint32_t)p[2] << 8u)  | (uint32_t)p[3];
}
#endif

static inline void mt6639_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8u);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void mt6639_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24u);
    p[1] = (uint8_t)((v >> 16u) & 0xFFu);
    p[2] = (uint8_t)((v >> 8u) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* =========================================================================
 * 1. SHA-1 & HMAC-SHA1
 * ========================================================================= */
typedef struct {
    uint32_t h[5];
    uint64_t total_bits;
    uint8_t  buf[64];
    size_t   buf_len;
} Mt6639Sha1Ctx;

static inline uint32_t mt6639_rol32(uint32_t x, uint32_t n)
{
    return (x << n) | (x >> (32u - n));
}

static inline void mt6639_sha1_block(Mt6639Sha1Ctx *c, const uint8_t *blk)
{
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = mt6639_be32(blk + (size_t)i * 4u);
    }
    for (int i = 16; i < 80; ++i) {
        w[i] = mt6639_rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
    }
    uint32_t a = c->h[0], b = c->h[1], d0 = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & d0) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ d0 ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & d0) | (b & d) | (d0 & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ d0 ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t tmp = mt6639_rol32(a, 5u) + f + e + k + w[i];
        e = d;
        d = d0;
        d0 = mt6639_rol32(b, 30u);
        b = a;
        a = tmp;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += d0;
    c->h[3] += d;
    c->h[4] += e;
}

static inline void mt6639_sha1_init(Mt6639Sha1Ctx *c)
{
    c->h[0] = 0x67452301u;
    c->h[1] = 0xEFCDAB89u;
    c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u;
    c->h[4] = 0xC3D2E1F0u;
    c->total_bits = 0ULL;
    c->buf_len = 0u;
}

static inline void mt6639_sha1_update(Mt6639Sha1Ctx *c, const uint8_t *data, size_t len)
{
    if (!data || len == 0u) return;
    c->total_bits += (uint64_t)len * 8ULL;
    size_t i = 0u;
    if (c->buf_len > 0u) {
        while (i < len && c->buf_len < 64u) {
            c->buf[c->buf_len++] = data[i++];
        }
        if (c->buf_len == 64u) {
            mt6639_sha1_block(c, c->buf);
            c->buf_len = 0u;
        }
    }
    while (i + 64u <= len) {
        mt6639_sha1_block(c, data + i);
        i += 64u;
    }
    while (i < len) {
        c->buf[c->buf_len++] = data[i++];
    }
}

static inline void mt6639_sha1_final(Mt6639Sha1Ctx *c, uint8_t out[20])
{
    c->buf[c->buf_len++] = 0x80u;
    if (c->buf_len > 56u) {
        while (c->buf_len < 64u) c->buf[c->buf_len++] = 0u;
        mt6639_sha1_block(c, c->buf);
        c->buf_len = 0u;
    }
    while (c->buf_len < 56u) c->buf[c->buf_len++] = 0u;
    mt6639_put_be32(c->buf + 56u, (uint32_t)(c->total_bits >> 32u));
    mt6639_put_be32(c->buf + 60u, (uint32_t)(c->total_bits & 0xFFFFFFFFu));
    mt6639_sha1_block(c, c->buf);
    for (int i = 0; i < 5; ++i) {
        mt6639_put_be32(out + (size_t)i * 4u, c->h[i]);
    }
}

static inline void mt6639_hmac_sha1_vec(
    const uint8_t *key, size_t key_len,
    const uint8_t *const *msgs, const size_t *lens, size_t count,
    uint8_t out[20])
{
    uint8_t kblk[64];
    memset(kblk, 0, sizeof(kblk));
    if (key_len > 64u) {
        Mt6639Sha1Ctx kc;
        mt6639_sha1_init(&kc);
        mt6639_sha1_update(&kc, key, key_len);
        mt6639_sha1_final(&kc, kblk);
    } else if (key_len > 0u) {
        memcpy(kblk, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (size_t i = 0u; i < 64u; ++i) {
        ipad[i] = kblk[i] ^ 0x36u;
        opad[i] = kblk[i] ^ 0x5Cu;
    }
    Mt6639Sha1Ctx ic;
    mt6639_sha1_init(&ic);
    mt6639_sha1_update(&ic, ipad, 64u);
    for (size_t i = 0u; i < count; ++i) {
        if (msgs[i] && lens[i] > 0u) {
            mt6639_sha1_update(&ic, msgs[i], lens[i]);
        }
    }
    uint8_t inner[20];
    mt6639_sha1_final(&ic, inner);

    Mt6639Sha1Ctx oc;
    mt6639_sha1_init(&oc);
    mt6639_sha1_update(&oc, opad, 64u);
    mt6639_sha1_update(&oc, inner, 20u);
    mt6639_sha1_final(&oc, out);
}

static inline void mt6639_hmac_sha1(
    const uint8_t *key, size_t key_len,
    const uint8_t *msg, size_t msg_len, uint8_t out[20])
{
    const uint8_t *m[1] = { msg };
    const size_t l[1] = { msg_len };
    mt6639_hmac_sha1_vec(key, key_len, m, l, 1u, out);
}

static inline void mt6639_pbkdf2_sha1(
    const uint8_t *pass, size_t pass_len,
    const uint8_t *salt, size_t salt_len,
    uint32_t iterations, uint8_t *dk, size_t dk_len)
{
    uint32_t blk_idx = 1u;
    size_t pos = 0u;
    while (pos < dk_len) {
        uint8_t cnt[4];
        mt6639_put_be32(cnt, blk_idx++);
        const uint8_t *v[2] = { salt, cnt };
        const size_t vl[2] = { salt_len, 4u };
        uint8_t u[20], t[20];
        mt6639_hmac_sha1_vec(pass, pass_len, v, vl, 2u, u);
        memcpy(t, u, 20u);
        for (uint32_t it = 1u; it < iterations; ++it) {
            mt6639_hmac_sha1(pass, pass_len, u, 20u, u);
            for (size_t j = 0u; j < 20u; ++j) {
                t[j] ^= u[j];
            }
        }
        size_t take = (dk_len - pos < 20u) ? (dk_len - pos) : 20u;
        memcpy(dk + pos, t, take);
        pos += take;
    }
}

static inline bool mt6639_parse_pmk_hex(const char *hex, size_t len, uint8_t out_pmk[32])
{
    if (!hex || len != 64u || !out_pmk) return false;
    for (size_t i = 0u; i < 32u; ++i) {
        uint8_t hi = 0u, lo = 0u;
        for (int n = 0; n < 2; ++n) {
            char c = hex[i * 2u + (size_t)n];
            uint8_t d;
            if (c >= '0' && c <= '9') d = (uint8_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (uint8_t)(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') d = (uint8_t)(10 + c - 'A');
            else return false;
            if (n == 0) hi = d; else lo = d;
        }
        out_pmk[i] = (uint8_t)((hi << 4u) | lo);
    }
    return true;
}

static inline bool mt6639_derive_wpa2_pmk(
    const uint8_t *ssid, size_t ssid_len,
    const char *pass, size_t pass_len, uint8_t out_pmk[32])
{
    if (!pass || pass_len == 0u || !out_pmk) return false;
    if (pass_len == 64u && mt6639_parse_pmk_hex(pass, pass_len, out_pmk)) {
        return true;
    }
    if (!ssid || ssid_len == 0u || ssid_len > 32u || pass_len < 8u || pass_len > 63u) {
        return false;
    }
    mt6639_pbkdf2_sha1((const uint8_t *)pass, pass_len, ssid, ssid_len, 4096u, out_pmk, 32u);
    return true;
}

/* IEEE 802.11i PRF-384 -> 48 bytes PTK (KCK[0..15], KEK[16..31], TK[32..47]) */
static inline void mt6639_derive_ptk_384(
    const uint8_t pmk[32],
    const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t anonce[32], const uint8_t snonce[32],
    uint8_t ptk[48])
{
    static const uint8_t kLabel[23] = "Pairwise key expansion"; /* includes NUL */
    uint8_t data[76];
    if (memcmp(aa, spa, 6u) < 0) {
        memcpy(data + 0u, aa, 6u);
        memcpy(data + 6u, spa, 6u);
    } else {
        memcpy(data + 0u, spa, 6u);
        memcpy(data + 6u, aa, 6u);
    }
    if (memcmp(anonce, snonce, 32u) < 0) {
        memcpy(data + 12u, anonce, 32u);
        memcpy(data + 44u, snonce, 32u);
    } else {
        memcpy(data + 12u, snonce, 32u);
        memcpy(data + 44u, anonce, 32u);
    }

    uint8_t out60[60];
    for (uint8_t ctr = 0u; ctr < 3u; ++ctr) {
        const uint8_t *v[3] = { kLabel, data, &ctr };
        const size_t vl[3] = { 23u, 76u, 1u };
        mt6639_hmac_sha1_vec(pmk, 32u, v, vl, 3u, out60 + (size_t)ctr * 20u);
    }
    memcpy(ptk, out60, 48u);
}

/* =========================================================================
 * 2. AES-128 Block Decrypt & RFC 3394 AES Key Unwrap
 * ========================================================================= */
static inline uint8_t mt6639_gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0u;
    for (int i = 0; i < 8; ++i) {
        if (b & 1u) p ^= a;
        uint8_t hi = a & 0x80u;
        a = (uint8_t)(a << 1u);
        if (hi) a ^= 0x1Bu;
        b >>= 1u;
    }
    return p;
}

static inline uint8_t mt6639_aes_sbox(uint8_t x)
{
    /* Compact GF(2^8) inverse + affine transform (zero 256B static table!) */
    uint8_t inv = 0u;
    if (x != 0u) {
        uint8_t p = x;
        for (int i = 0; i < 253; ++i) p = mt6639_gf_mul(p, x);
        inv = p;
    }
    uint8_t s = inv;
    for (int i = 1; i <= 4; ++i) {
        s ^= (uint8_t)((inv << i) | (inv >> (8 - i)));
    }
    return (uint8_t)(s ^ 0x63u);
}

static inline uint8_t mt6639_aes_inv_sbox(uint8_t x)
{
    uint8_t s = (uint8_t)(((x << 1u) | (x >> 7u)) ^
                          ((x << 3u) | (x >> 5u)) ^
                          ((x << 6u) | (x >> 2u)) ^ 0x05u);
    if (s == 0u) return 0u;
    uint8_t p = s;
    for (int i = 0; i < 253; ++i) p = mt6639_gf_mul(p, s);
    return p;
}

static inline void mt6639_aes128_expand_key(const uint8_t key[16], uint8_t rk[176])
{
    static const uint8_t kRcon[10] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36 };
    memcpy(rk, key, 16u);
    for (int i = 4; i < 44; ++i) {
        uint8_t t[4];
        memcpy(t, rk + (i - 1) * 4, 4u);
        if ((i % 4) == 0) {
            uint8_t tmp = t[0];
            t[0] = mt6639_aes_sbox(t[1]) ^ kRcon[i / 4 - 1];
            t[1] = mt6639_aes_sbox(t[2]);
            t[2] = mt6639_aes_sbox(t[3]);
            t[3] = mt6639_aes_sbox(tmp);
        }
        for (int j = 0; j < 4; ++j) {
            rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
        }
    }
}

static inline void mt6639_aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    memcpy(s, in, 16u);
    for (int i = 0; i < 16; ++i) s[i] ^= rk[160 + i];

    for (int r = 9; r >= 0; --r) {
        /* InvShiftRows */
        uint8_t t = s[13]; s[13] = s[9];  s[9]  = s[5];  s[5]  = s[1];  s[1]  = t;
        t = s[2];  s[2]  = s[10]; s[10] = t;
        t = s[6];  s[6]  = s[14]; s[14] = t;
        t = s[3];  s[3]  = s[7];  s[7]  = s[11]; s[11] = s[15]; s[15] = t;

        /* InvSubBytes + AddRoundKey */
        for (int i = 0; i < 16; ++i) s[i] = mt6639_aes_inv_sbox(s[i]) ^ rk[r * 16 + i];

        /* InvMixColumns (rounds 9..1) */
        if (r > 0) {
            for (int c = 0; c < 4; ++c) {
                uint8_t a0 = s[c * 4 + 0], a1 = s[c * 4 + 1], a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
                s[c * 4 + 0] = mt6639_gf_mul(a0, 0x0Eu) ^ mt6639_gf_mul(a1, 0x0Bu) ^ mt6639_gf_mul(a2, 0x0Du) ^ mt6639_gf_mul(a3, 0x09u);
                s[c * 4 + 1] = mt6639_gf_mul(a0, 0x09u) ^ mt6639_gf_mul(a1, 0x0Eu) ^ mt6639_gf_mul(a2, 0x0Bu) ^ mt6639_gf_mul(a3, 0x0Du);
                s[c * 4 + 2] = mt6639_gf_mul(a0, 0x0Du) ^ mt6639_gf_mul(a1, 0x09u) ^ mt6639_gf_mul(a2, 0x0Eu) ^ mt6639_gf_mul(a3, 0x0Bu);
                s[c * 4 + 3] = mt6639_gf_mul(a0, 0x0Bu) ^ mt6639_gf_mul(a1, 0x0Du) ^ mt6639_gf_mul(a2, 0x09u) ^ mt6639_gf_mul(a3, 0x0Eu);
            }
        }
    }
    memcpy(out, s, 16u);
}

/* RFC 3394 AES-128 Key Unwrap: in_len = (n+1)*8 >= 16, writes n*8 bytes to out */
static inline bool mt6639_aes_key_unwrap(
    const uint8_t kek[16], const uint8_t *in, size_t in_len,
    uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!kek || !in || !out || in_len < 16u || (in_len & 7u) != 0u) return false;
    size_t n = (in_len / 8u) - 1u;
    if (n * 8u > out_cap || n > 64u) return false;

    uint8_t rk[176];
    mt6639_aes128_expand_key(kek, rk);

    uint8_t a[8];
    memcpy(a, in, 8u);
    memcpy(out, in + 8u, n * 8u);

    for (int j = 5; j >= 0; --j) {
        for (size_t i = n; i >= 1u; --i) {
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            uint8_t blk[16], dec[16];
            memcpy(blk, a, 8u);
            for (int k = 0; k < 8; ++k) {
                blk[7 - k] ^= (uint8_t)((t >> (k * 8)) & 0xFFu);
            }
            memcpy(blk + 8u, out + (i - 1u) * 8u, 8u);
            mt6639_aes128_decrypt_block(rk, blk, dec);
            memcpy(a, dec, 8u);
            memcpy(out + (i - 1u) * 8u, dec + 8u, 8u);
        }
    }

    static const uint8_t kIv[8] = { 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6 };
    if (memcmp(a, kIv, 8u) != 0) {
        return false;
    }
    if (out_len) *out_len = n * 8u;
    return true;
}

/* =========================================================================
 * 3. IEEE 802.11i EAPOL-Key (WPA2-PSK CCMP / HMAC-SHA1-128)
 * ========================================================================= */
#define MT6639_EAPOL_KEY_DESC_RSN     2u
#define MT6639_KEY_INFO_VER_MASK      0x0007u
#define MT6639_KEY_INFO_VER_AES_SHA1  0x0002u
#define MT6639_KEY_INFO_PAIRWISE      (1u << 3)
#define MT6639_KEY_INFO_INSTALL       (1u << 6)
#define MT6639_KEY_INFO_ACK           (1u << 7)
#define MT6639_KEY_INFO_MIC           (1u << 8)
#define MT6639_KEY_INFO_SECURE        (1u << 9)
#define MT6639_KEY_INFO_ENC_DATA      (1u << 12)

/* Standard WPA2-PSK AES-CCMP RSN IE (22 bytes total: tag 0x30, len 20) */
static const uint8_t kMt6639Wpa2RsnIe[22] = {
    0x30, 0x14,             /* Element ID=RSN(48), len=20 */
    0x01, 0x00,             /* Version=1 */
    0x00, 0x0F, 0xAC, 0x04, /* Group cipher = CCMP-128 */
    0x01, 0x00,             /* Pairwise cipher count = 1 */
    0x00, 0x0F, 0xAC, 0x04, /* Pairwise cipher = CCMP-128 */
    0x01, 0x00,             /* AKM count = 1 */
    0x00, 0x0F, 0xAC, 0x02, /* AKM = PSK (WPA2-PSK) */
    0x00, 0x00,             /* RSN Capabilities = 0 (MFPC=0, MFPR=0) */
};

typedef struct {
    uint16_t key_info;
    uint16_t key_len;
    uint8_t  replay_cnt[8];
    uint8_t  nonce[32];
    uint8_t  rsc[8];
    uint8_t  mic[16];
    uint16_t data_len;
    const uint8_t *data;
    uint16_t eapol_total_len;
} Mt6639EapolKeyParsed;

static inline bool mt6639_eapol_parse(const uint8_t *eapol, size_t len, Mt6639EapolKeyParsed *out)
{
    if (!eapol || !out || len < 99u) return false;
    if (eapol[1] != 0x03u) return false; /* Type = EAPOL-Key (3) */
    uint16_t body_len = mt6639_be16(eapol + 2u);
    if ((size_t)body_len + 4u > len || body_len < 95u) return false;
    if (eapol[4] != MT6639_EAPOL_KEY_DESC_RSN) return false;

    memset(out, 0, sizeof(*out));
    out->key_info = mt6639_be16(eapol + 5u);
    out->key_len  = mt6639_be16(eapol + 7u);
    memcpy(out->replay_cnt, eapol + 9u, 8u);
    memcpy(out->nonce, eapol + 17u, 32u);
    memcpy(out->rsc, eapol + 65u, 8u);
    memcpy(out->mic, eapol + 81u, 16u);
    out->data_len = mt6639_be16(eapol + 97u);
    if (99u + (size_t)out->data_len > (size_t)body_len + 4u) return false;
    out->data = eapol + 99u;
    out->eapol_total_len = (uint16_t)(body_len + 4u);
    return true;
}

static inline bool mt6639_eapol_verify_mic(
    const uint8_t kck[16], const uint8_t *eapol, size_t eapol_len)
{
    if (!kck || !eapol || eapol_len < 99u || eapol_len > 512u) return false;
    uint8_t copy[512];
    memcpy(copy, eapol, eapol_len);
    memset(copy + 81u, 0, 16u);
    uint8_t digest[20];
    mt6639_hmac_sha1(kck, 16u, copy, eapol_len, digest);
    return memcmp(digest, eapol + 81u, 16u) == 0;
}

static inline size_t mt6639_eapol_build_m2(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8],
    const uint8_t snonce[32], const uint8_t *rsn_ie, size_t rsn_ie_len)
{
    size_t total = 99u + rsn_ie_len;
    if (!out || total > cap || total > 512u) return 0u;
    memset(out, 0, total);
    out[0] = 0x01u; /* EAPOL v1 */
    out[1] = 0x03u; /* EAPOL-Key */
    mt6639_put_be16(out + 2u, (uint16_t)(total - 4u));
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)(MT6639_KEY_INFO_VER_AES_SHA1 | MT6639_KEY_INFO_PAIRWISE | MT6639_KEY_INFO_MIC));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    memcpy(out + 17u, snonce, 32u);
    mt6639_put_be16(out + 97u, (uint16_t)rsn_ie_len);
    if (rsn_ie && rsn_ie_len > 0u) {
        memcpy(out + 99u, rsn_ie, rsn_ie_len);
    }
    uint8_t digest[20];
    mt6639_hmac_sha1(kck, 16u, out, total, digest);
    memcpy(out + 81u, digest, 16u);
    return total;
}

static inline size_t mt6639_eapol_build_m4(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8])
{
    const size_t total = 99u;
    if (!out || total > cap) return 0u;
    memset(out, 0, total);
    out[0] = 0x01u;
    out[1] = 0x03u;
    mt6639_put_be16(out + 2u, 95u);
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)(MT6639_KEY_INFO_VER_AES_SHA1 | MT6639_KEY_INFO_PAIRWISE | MT6639_KEY_INFO_MIC | MT6639_KEY_INFO_SECURE));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    uint8_t digest[20];
    mt6639_hmac_sha1(kck, 16u, out, total, digest);
    memcpy(out + 81u, digest, 16u);
    return total;
}

static inline size_t mt6639_eapol_build_group_m2(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8])
{
    const size_t total = 99u;
    if (!out || total > cap) return 0u;
    memset(out, 0, total);
    out[0] = 0x01u;
    out[1] = 0x03u;
    mt6639_put_be16(out + 2u, 95u);
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)(MT6639_KEY_INFO_VER_AES_SHA1 | MT6639_KEY_INFO_MIC | MT6639_KEY_INFO_SECURE));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    uint8_t digest[20];
    mt6639_hmac_sha1(kck, 16u, out, total, digest);
    memcpy(out + 81u, digest, 16u);
    return total;
}

/* Extract GTK KDE (0xDD, len, 00:0F:AC, 0x01, key_id|tx, 0x00, GTK[16..32]) from unwrapped M3 key data */
static inline bool mt6639_eapol_extract_gtk(
    const uint8_t *kde_buf, size_t kde_len,
    uint8_t out_gtk[32], uint8_t *out_gtk_len, uint8_t *out_key_id)
{
    if (!kde_buf || !out_gtk || !out_gtk_len || !out_key_id) return false;
    size_t pos = 0u;
    while (pos + 2u <= kde_len) {
        uint8_t tag = kde_buf[pos];
        uint8_t len = kde_buf[pos + 1u];
        if (tag == 0xDDu && len == 0u) break; /* padding */
        if (pos + 2u + (size_t)len > kde_len) break;
        if (tag == 0xDDu && len >= 6u &&
            kde_buf[pos + 2u] == 0x00u && kde_buf[pos + 3u] == 0x0Fu &&
            kde_buf[pos + 4u] == 0xACu && kde_buf[pos + 5u] == 0x01u) {
            size_t klen = (size_t)len - 6u;
            if (klen >= 16u && klen <= 32u) {
                *out_key_id = (uint8_t)(kde_buf[pos + 6u] & 0x03u);
                *out_gtk_len = (uint8_t)klen;
                memset(out_gtk, 0, 32u);
                memcpy(out_gtk, kde_buf + pos + 8u, klen);
                return true;
            }
        }
        pos += 2u + (size_t)len;
    }
    return false;
}

/* Extract IGTK KDE (0xDD, len=28, 00:0F:AC, 0x09, KeyID(LE16), IPN[6], IGTK[16]) from unwrapped M3/Group key data */
static inline bool mt6639_eapol_extract_igtk(
    const uint8_t *kde_buf, size_t kde_len,
    uint8_t out_igtk[16], uint8_t out_ipn[6], uint8_t *out_key_id)
{
    if (!kde_buf || !out_igtk || !out_ipn || !out_key_id) return false;
    size_t pos = 0u;
    while (pos + 2u <= kde_len) {
        uint8_t tag = kde_buf[pos];
        uint8_t len = kde_buf[pos + 1u];
        if (tag == 0xDDu && len == 0u) break;
        if (pos + 2u + (size_t)len > kde_len) break;
        if (tag == 0xDDu && len >= 28u &&
            kde_buf[pos + 2u] == 0x00u && kde_buf[pos + 3u] == 0x0Fu &&
            kde_buf[pos + 4u] == 0xACu && kde_buf[pos + 5u] == 0x09u) {
            uint16_t kid = (uint16_t)((uint16_t)kde_buf[pos + 6u] | ((uint16_t)kde_buf[pos + 7u] << 8u));
            if (kid == 4u || kid == 5u) {
                *out_key_id = (uint8_t)kid;
                memcpy(out_ipn, kde_buf + pos + 8u, 6u);
                memcpy(out_igtk, kde_buf + pos + 14u, 16u);
                return true;
            }
        }
        pos += 2u + (size_t)len;
    }
    return false;
}

/* =========================================================================
 * 4. SHA-256 (FIPS 180-4), HMAC-SHA256, HKDF-SHA256 & IEEE 802.11 KDF-SHA256
 * ========================================================================= */
typedef struct {
    uint32_t h[8];
    uint64_t total_bits;
    uint8_t  buf[64];
    size_t   buf_len;
} Mt6639Sha256Ctx;

static inline uint32_t mt6639_ror32(uint32_t x, uint32_t n)
{
    return (x >> n) | (x << (32u - n));
}

static inline void mt6639_sha256_block(Mt6639Sha256Ctx *c, const uint8_t *blk)
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = mt6639_be32(blk + (size_t)i * 4u);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = mt6639_ror32(w[i - 15], 7u) ^ mt6639_ror32(w[i - 15], 18u) ^ (w[i - 15] >> 3u);
        uint32_t s1 = mt6639_ror32(w[i - 2], 17u) ^ mt6639_ror32(w[i - 2], 19u) ^ (w[i - 2] >> 10u);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], c0 = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = mt6639_ror32(e, 6u) ^ mt6639_ror32(e, 11u) ^ mt6639_ror32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = mt6639_ror32(a, 2u) ^ mt6639_ror32(a, 13u) ^ mt6639_ror32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c0) ^ (b & c0);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c0; c0 = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += c0; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g;  c->h[7] += h;
}

static inline void mt6639_sha256_init(Mt6639Sha256Ctx *c)
{
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u;
    c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu;
    c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->total_bits = 0ULL;
    c->buf_len = 0u;
}

static inline void mt6639_sha256_update(Mt6639Sha256Ctx *c, const uint8_t *data, size_t len)
{
    if (!data || len == 0u) return;
    c->total_bits += (uint64_t)len * 8ULL;
    size_t i = 0u;
    if (c->buf_len > 0u) {
        while (i < len && c->buf_len < 64u) c->buf[c->buf_len++] = data[i++];
        if (c->buf_len == 64u) {
            mt6639_sha256_block(c, c->buf);
            c->buf_len = 0u;
        }
    }
    while (i + 64u <= len) {
        mt6639_sha256_block(c, data + i);
        i += 64u;
    }
    while (i < len) c->buf[c->buf_len++] = data[i++];
}

static inline void mt6639_sha256_final(Mt6639Sha256Ctx *c, uint8_t out[32])
{
    c->buf[c->buf_len++] = 0x80u;
    if (c->buf_len > 56u) {
        while (c->buf_len < 64u) c->buf[c->buf_len++] = 0u;
        mt6639_sha256_block(c, c->buf);
        c->buf_len = 0u;
    }
    while (c->buf_len < 56u) c->buf[c->buf_len++] = 0u;
    mt6639_put_be32(c->buf + 56u, (uint32_t)(c->total_bits >> 32u));
    mt6639_put_be32(c->buf + 60u, (uint32_t)(c->total_bits & 0xFFFFFFFFu));
    mt6639_sha256_block(c, c->buf);
    for (int i = 0; i < 8; ++i) {
        mt6639_put_be32(out + (size_t)i * 4u, c->h[i]);
    }
}

static inline void mt6639_hmac_sha256_vec(
    const uint8_t *key, size_t key_len,
    const uint8_t *const *msgs, const size_t *lens, size_t count,
    uint8_t out[32])
{
    uint8_t kblk[64];
    memset(kblk, 0, sizeof(kblk));
    if (key && key_len > 64u) {
        Mt6639Sha256Ctx kc;
        mt6639_sha256_init(&kc);
        mt6639_sha256_update(&kc, key, key_len);
        mt6639_sha256_final(&kc, kblk);
    } else if (key && key_len > 0u) {
        memcpy(kblk, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (size_t i = 0u; i < 64u; ++i) {
        ipad[i] = kblk[i] ^ 0x36u;
        opad[i] = kblk[i] ^ 0x5Cu;
    }
    Mt6639Sha256Ctx ic;
    mt6639_sha256_init(&ic);
    mt6639_sha256_update(&ic, ipad, 64u);
    for (size_t i = 0u; i < count; ++i) {
        if (msgs[i] && lens[i] > 0u) mt6639_sha256_update(&ic, msgs[i], lens[i]);
    }
    uint8_t inner[32];
    mt6639_sha256_final(&ic, inner);

    Mt6639Sha256Ctx oc;
    mt6639_sha256_init(&oc);
    mt6639_sha256_update(&oc, opad, 64u);
    mt6639_sha256_update(&oc, inner, 32u);
    mt6639_sha256_final(&oc, out);
}

static inline void mt6639_hmac_sha256(
    const uint8_t *key, size_t key_len,
    const uint8_t *msg, size_t msg_len, uint8_t out[32])
{
    const uint8_t *m[1] = { msg };
    const size_t l[1] = { msg_len };
    mt6639_hmac_sha256_vec(key, key_len, m, l, 1u, out);
}

static inline void mt6639_hkdf_expand_sha256(
    const uint8_t prk[32], const uint8_t *info, size_t info_len,
    uint8_t *okm, size_t okm_len)
{
    uint8_t prev[32];
    size_t pos = 0u;
    uint8_t ctr = 1u;
    while (pos < okm_len) {
        const uint8_t *v[3];
        size_t vl[3];
        size_t n = 0u;
        if (ctr > 1u) { v[n] = prev; vl[n] = 32u; n++; }
        if (info && info_len > 0u) { v[n] = info; vl[n] = info_len; n++; }
        v[n] = &ctr; vl[n] = 1u; n++;
        mt6639_hmac_sha256_vec(prk, 32u, v, vl, n, prev);
        size_t take = (okm_len - pos < 32u) ? (okm_len - pos) : 32u;
        memcpy(okm + pos, prev, take);
        pos += take;
        ctr++;
    }
}

/* IEEE 802.11-2020 §12.7.1.7.2 KDF-SHA256-Length (counter & length are 16-bit LE; label has NO NUL) */
static inline void mt6639_kdf_sha256(
    const uint8_t *key, size_t key_len,
    const char *label, const uint8_t *ctx, size_t ctx_len,
    uint8_t *out, size_t out_len)
{
    size_t label_len = strlen(label);
    uint16_t bits = (uint16_t)(out_len * 8u);
    uint8_t len_le[2] = { (uint8_t)(bits & 0xFFu), (uint8_t)(bits >> 8u) };
    size_t pos = 0u;
    uint16_t iter = 1u;
    while (pos < out_len) {
        uint8_t iter_le[2] = { (uint8_t)(iter & 0xFFu), (uint8_t)(iter >> 8u) };
        const uint8_t *v[4] = { iter_le, (const uint8_t *)label, ctx, len_le };
        const size_t vl[4]  = { 2u, label_len, ctx_len, 2u };
        uint8_t digest[32];
        mt6639_hmac_sha256_vec(key, key_len, v, vl, 4u, digest);
        size_t take = (out_len - pos < 32u) ? (out_len - pos) : 32u;
        memcpy(out + pos, digest, take);
        pos += take;
        iter++;
    }
}

/* IEEE 802.11-2020 WPA3-SAE (AKM 00-0F-AC:08) PTK-384 via KDF-SHA256-384 */
static inline void mt6639_derive_ptk_sha256_384(
    const uint8_t pmk[32],
    const uint8_t aa[6], const uint8_t spa[6],
    const uint8_t anonce[32], const uint8_t snonce[32],
    uint8_t ptk[48])
{
    uint8_t data[76];
    if (memcmp(aa, spa, 6u) < 0) {
        memcpy(data + 0u, aa, 6u);
        memcpy(data + 6u, spa, 6u);
    } else {
        memcpy(data + 0u, spa, 6u);
        memcpy(data + 6u, aa, 6u);
    }
    if (memcmp(anonce, snonce, 32u) < 0) {
        memcpy(data + 12u, anonce, 32u);
        memcpy(data + 44u, snonce, 32u);
    } else {
        memcpy(data + 12u, snonce, 32u);
        memcpy(data + 44u, anonce, 32u);
    }
    mt6639_kdf_sha256(pmk, 32u, "Pairwise key expansion", data, sizeof(data), ptk, 48u);
}

/* =========================================================================
 * 5. AES-128 Block Encrypt & RFC 4493 AES-128-CMAC (for WPA3 EAPOL-Key MIC)
 * ========================================================================= */
static inline void mt6639_aes128_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    memcpy(s, in, 16u);
    for (int i = 0; i < 16; ++i) s[i] ^= rk[i];

    for (int r = 1; r <= 10; ++r) {
        for (int i = 0; i < 16; ++i) s[i] = mt6639_aes_sbox(s[i]);
        /* ShiftRows */
        uint8_t t = s[1]; s[1] = s[5];  s[5]  = s[9];  s[9]  = s[13]; s[13] = t;
        t = s[2];  s[2]  = s[10]; s[10] = t;
        t = s[6];  s[6]  = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7];  s[7]  = s[3];  s[3]  = t;
        /* MixColumns (rounds 1..9) */
        if (r < 10) {
            for (int c = 0; c < 4; ++c) {
                uint8_t a0 = s[c * 4 + 0], a1 = s[c * 4 + 1], a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
                s[c * 4 + 0] = mt6639_gf_mul(a0, 2u) ^ mt6639_gf_mul(a1, 3u) ^ a2 ^ a3;
                s[c * 4 + 1] = a0 ^ mt6639_gf_mul(a1, 2u) ^ mt6639_gf_mul(a2, 3u) ^ a3;
                s[c * 4 + 2] = a0 ^ a1 ^ mt6639_gf_mul(a2, 2u) ^ mt6639_gf_mul(a3, 3u);
                s[c * 4 + 3] = mt6639_gf_mul(a0, 3u) ^ a1 ^ a2 ^ mt6639_gf_mul(a3, 2u);
            }
        }
        for (int i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16u);
}

static inline void mt6639_cmac_leftshift1(const uint8_t in[16], uint8_t out[16])
{
    uint8_t carry = 0u;
    for (int i = 15; i >= 0; --i) {
        uint8_t next_carry = (uint8_t)((in[i] & 0x80u) ? 1u : 0u);
        out[i] = (uint8_t)((in[i] << 1u) | carry);
        carry = next_carry;
    }
}

static inline void mt6639_aes128_cmac(
    const uint8_t key[16], const uint8_t *msg, size_t msg_len, uint8_t mac[16])
{
    uint8_t rk[176];
    mt6639_aes128_expand_key(key, rk);

    uint8_t zero[16], l[16], k1[16], k2[16];
    memset(zero, 0, sizeof(zero));
    mt6639_aes128_encrypt_block(rk, zero, l);

    mt6639_cmac_leftshift1(l, k1);
    if (l[0] & 0x80u) k1[15] ^= 0x87u;
    mt6639_cmac_leftshift1(k1, k2);
    if (k1[0] & 0x80u) k2[15] ^= 0x87u;

    size_t n = (msg_len + 15u) / 16u;
    bool complete = (msg_len > 0u) && ((msg_len % 16u) == 0u);
    if (n == 0u) { n = 1u; complete = false; }

    uint8_t last[16];
    if (complete) {
        for (size_t i = 0u; i < 16u; ++i) last[i] = msg[(n - 1u) * 16u + i] ^ k1[i];
    } else {
        size_t rem = msg_len - (n - 1u) * 16u;
        memset(last, 0, sizeof(last));
        if (rem > 0u && msg) memcpy(last, msg + (n - 1u) * 16u, rem);
        last[rem] = 0x80u;
        for (size_t i = 0u; i < 16u; ++i) last[i] ^= k2[i];
    }

    uint8_t x[16], y[16];
    memset(x, 0, sizeof(x));
    for (size_t b = 0u; b + 1u < n; ++b) {
        for (size_t i = 0u; i < 16u; ++i) y[i] = x[i] ^ msg[b * 16u + i];
        mt6639_aes128_encrypt_block(rk, y, x);
    }
    for (size_t i = 0u; i < 16u; ++i) y[i] = x[i] ^ last[i];
    mt6639_aes128_encrypt_block(rk, y, mac);
}

/* Extended EAPOL-Key MIC / builders supporting both WPA2 (DescVer=2, HMAC-SHA1)
 * and WPA3-SAE (DescVer=0, AES-128-CMAC). */
#define MT6639_KEY_INFO_VER_AKM_DEFINED 0x0000u

static inline void mt6639_eapol_compute_mic_ex(
    const uint8_t kck[16], const uint8_t *eapol, size_t eapol_len,
    bool use_cmac, uint8_t out_mic[16])
{
    if (use_cmac) {
        mt6639_aes128_cmac(kck, eapol, eapol_len, out_mic);
    } else {
        uint8_t digest[20];
        mt6639_hmac_sha1(kck, 16u, eapol, eapol_len, digest);
        memcpy(out_mic, digest, 16u);
    }
}

static inline bool mt6639_eapol_verify_mic_ex(
    const uint8_t kck[16], const uint8_t *eapol, size_t eapol_len, bool use_cmac)
{
    if (!kck || !eapol || eapol_len < 99u || eapol_len > 512u) return false;
    uint8_t copy[512];
    memcpy(copy, eapol, eapol_len);
    memset(copy + 81u, 0, 16u);
    uint8_t mic[16];
    mt6639_eapol_compute_mic_ex(kck, copy, eapol_len, use_cmac, mic);
    return memcmp(mic, eapol + 81u, 16u) == 0;
}

static inline size_t mt6639_eapol_build_m2_ex(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8],
    const uint8_t snonce[32], const uint8_t *rsn_ie, size_t rsn_ie_len,
    uint16_t desc_ver, bool use_cmac)
{
    size_t total = 99u + rsn_ie_len;
    if (!out || total > cap || total > 512u) return 0u;
    memset(out, 0, total);
    out[0] = use_cmac ? 0x02u : 0x01u;
    out[1] = 0x03u;
    mt6639_put_be16(out + 2u, (uint16_t)(total - 4u));
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)((desc_ver & 7u) | MT6639_KEY_INFO_PAIRWISE | MT6639_KEY_INFO_MIC));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    memcpy(out + 17u, snonce, 32u);
    mt6639_put_be16(out + 97u, (uint16_t)rsn_ie_len);
    if (rsn_ie && rsn_ie_len > 0u) memcpy(out + 99u, rsn_ie, rsn_ie_len);
    uint8_t mic[16];
    mt6639_eapol_compute_mic_ex(kck, out, total, use_cmac, mic);
    memcpy(out + 81u, mic, 16u);
    return total;
}

static inline size_t mt6639_eapol_build_m4_ex(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8],
    uint16_t desc_ver, bool use_cmac)
{
    const size_t total = 99u;
    if (!out || total > cap) return 0u;
    memset(out, 0, total);
    out[0] = use_cmac ? 0x02u : 0x01u;
    out[1] = 0x03u;
    mt6639_put_be16(out + 2u, 95u);
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)((desc_ver & 7u) | MT6639_KEY_INFO_PAIRWISE | MT6639_KEY_INFO_MIC | MT6639_KEY_INFO_SECURE));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    uint8_t mic[16];
    mt6639_eapol_compute_mic_ex(kck, out, total, use_cmac, mic);
    memcpy(out + 81u, mic, 16u);
    return total;
}

static inline size_t mt6639_eapol_build_group_m2_ex(
    uint8_t *out, size_t cap,
    const uint8_t kck[16], const uint8_t replay_cnt[8],
    uint16_t desc_ver, bool use_cmac)
{
    const size_t total = 99u;
    if (!out || total > cap) return 0u;
    memset(out, 0, total);
    out[0] = use_cmac ? 0x02u : 0x01u;
    out[1] = 0x03u;
    mt6639_put_be16(out + 2u, 95u);
    out[4] = MT6639_EAPOL_KEY_DESC_RSN;
    mt6639_put_be16(out + 5u, (uint16_t)((desc_ver & 7u) | MT6639_KEY_INFO_MIC | MT6639_KEY_INFO_SECURE));
    mt6639_put_be16(out + 7u, 0u);
    memcpy(out + 9u, replay_cnt, 8u);
    uint8_t mic[16];
    mt6639_eapol_compute_mic_ex(kck, out, total, use_cmac, mic);
    memcpy(out + 81u, mic, 16u);
    return total;
}

/* =========================================================================
 * 6. Pure C11 NIST P-256 (secp256r1 / IANA Group 19) & WPA3-SAE (H2E + H&P)
 * ========================================================================= */
typedef struct { uint32_t w[8]; } Mt6639U256; /* Little-endian 32-bit limbs: w[0]=LSW, w[7]=MSW */

typedef struct {
    Mt6639U256 x;
    Mt6639U256 y;
    bool       inf;
} Mt6639P256Point;

typedef struct {
    Mt6639U256 x;
    Mt6639U256 y;
    Mt6639U256 z;
    bool       inf;
} Mt6639P256Jac;

/* NIST P-256 domain constants (LSW first) */
static const Mt6639U256 kMt6639P256P = {{
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
}};
static const Mt6639U256 kMt6639P256A = {{
    0xFFFFFFFCu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
}};
static const Mt6639U256 kMt6639P256B = {{
    0x27D2604Bu, 0x3BCE3C3Eu, 0xCC53B0F6u, 0x651D06B0u,
    0x769886BCu, 0xB3EBBD55u, 0xAA3A93E7u, 0x5AC635D8u
}};
static const Mt6639U256 kMt6639P256Q = {{
    0xFC632551u, 0xF3B9CAC2u, 0xA7179E84u, 0xBCE6FAADu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu
}};
static const Mt6639U256 kMt6639P256Z = {{ /* z = -10 mod p = p - 10 (IEEE 802.11 Table 12-1) */
    0xFFFFFFF5u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
}};

static inline void mt6639_u256_zero(Mt6639U256 *a) { memset(a, 0, sizeof(*a)); }
static inline void mt6639_u256_set_u32(Mt6639U256 *a, uint32_t v) { memset(a, 0, sizeof(*a)); a->w[0] = v; }

static inline bool mt6639_u256_is_zero(const Mt6639U256 *a)
{
    uint32_t acc = 0u;
    for (int i = 0; i < 8; ++i) acc |= a->w[i];
    return acc == 0u;
}

static inline int mt6639_u256_cmp(const Mt6639U256 *a, const Mt6639U256 *b)
{
    for (int i = 7; i >= 0; --i) {
        if (a->w[i] < b->w[i]) return -1;
        if (a->w[i] > b->w[i]) return 1;
    }
    return 0;
}

static inline void mt6639_u256_from_be(Mt6639U256 *out, const uint8_t be[32])
{
    for (int i = 0; i < 8; ++i) {
        out->w[7 - i] = mt6639_be32(be + (size_t)i * 4u);
    }
}

static inline void mt6639_u256_to_be(const Mt6639U256 *a, uint8_t be[32])
{
    for (int i = 0; i < 8; ++i) {
        mt6639_put_be32(be + (size_t)i * 4u, a->w[7 - i]);
    }
}

static inline uint32_t mt6639_u256_add_raw(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b)
{
    uint64_t carry = 0ULL;
    for (int i = 0; i < 8; ++i) {
        uint64_t s = (uint64_t)a->w[i] + (uint64_t)b->w[i] + carry;
        r->w[i] = (uint32_t)s;
        carry = s >> 32u;
    }
    return (uint32_t)carry;
}

static inline uint32_t mt6639_u256_sub_raw(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b)
{
    uint64_t borrow = 0ULL;
    for (int i = 0; i < 8; ++i) {
        uint64_t av = (uint64_t)a->w[i];
        uint64_t bv = (uint64_t)b->w[i] + borrow;
        r->w[i] = (uint32_t)(av - bv);
        borrow = (av < bv) ? 1ULL : 0ULL;
    }
    return (uint32_t)borrow;
}

static inline void mt6639_mod_add(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b, const Mt6639U256 *m)
{
    Mt6639U256 tmp;
    uint32_t c = mt6639_u256_add_raw(&tmp, a, b);
    if (c != 0u || mt6639_u256_cmp(&tmp, m) >= 0) {
        (void)mt6639_u256_sub_raw(r, &tmp, m);
    } else {
        *r = tmp;
    }
}

static inline void mt6639_mod_sub(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b, const Mt6639U256 *m)
{
    Mt6639U256 tmp;
    uint32_t br = mt6639_u256_sub_raw(&tmp, a, b);
    if (br != 0u) {
        (void)mt6639_u256_add_raw(r, &tmp, m);
    } else {
        *r = tmp;
    }
}

/* Reduce big-endian arbitrary-length integer (up to 64B) modulo m via bit-by-bit doubling */
static inline void mt6639_be_mod(Mt6639U256 *r, const uint8_t *be, size_t len, const Mt6639U256 *m)
{
    mt6639_u256_zero(r);
    for (size_t i = 0u; i < len; ++i) {
        uint8_t byte = be[i];
        for (int b = 7; b >= 0; --b) {
            uint32_t bit = (uint32_t)((byte >> b) & 1u);
            uint32_t c = (r->w[7] >> 31u);
            for (int k = 7; k >= 1; --k) r->w[k] = (r->w[k] << 1u) | (r->w[k - 1] >> 31u);
            r->w[0] = (r->w[0] << 1u) | bit;
            if (c != 0u || mt6639_u256_cmp(r, m) >= 0) {
                (void)mt6639_u256_sub_raw(r, r, m);
            }
        }
    }
}

/* Fast Solinas NIST P-256 reduction of 512-bit product t[0..15] modulo p */
static inline void mt6639_p256_mul(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b)
{
    uint32_t t[16];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 8; ++i) {
        uint64_t carry = 0ULL;
        for (int j = 0; j < 8; ++j) {
            uint64_t uv = (uint64_t)t[i + j] + (uint64_t)a->w[i] * (uint64_t)b->w[j] + carry;
            t[i + j] = (uint32_t)uv;
            carry = uv >> 32u;
        }
        t[i + 8] = (uint32_t)carry;
    }

    /* NIST FIPS 186-4 §D.2.3 fast reduction for P-256:
     * s = (t0..7) + 2*s1 + 2*s2 + s3 + s4 - s5 - s6 - s7 - s8 (mod p) */
    int64_t acc[8];
    const int64_t c8 = (int64_t)t[8],   c9 = (int64_t)t[9],   c10 = (int64_t)t[10], c11 = (int64_t)t[11];
    const int64_t c12 = (int64_t)t[12], c13 = (int64_t)t[13], c14 = (int64_t)t[14], c15 = (int64_t)t[15];

    acc[0] = (int64_t)t[0] + c8  + c9  - c11 - c12 - c13 - c14;
    acc[1] = (int64_t)t[1] + c9  + c10 - c12 - c13 - c14 - c15;
    acc[2] = (int64_t)t[2] + c10 + c11 - c13 - c14 - c15;
    acc[3] = (int64_t)t[3] + 2*c11 + 2*c12 + c13 - c15 - c8 - c9;
    acc[4] = (int64_t)t[4] + 2*c12 + 2*c13 + c14 - c9  - c10;
    acc[5] = (int64_t)t[5] + 2*c13 + 2*c14 + c15 - c10 - c11;
    acc[6] = (int64_t)t[6] + 2*c14 + 2*c15 + c13 + c14 - c8 - c9;
    acc[7] = (int64_t)t[7] + 2*c15 + c15 + c8  - c10 - c11 - c12 - c13;

    /* Propagate signed carries across the 8 limbs into top carry k in [-6..+6] */
    int64_t carry = 0;
    for (int i = 0; i < 8; ++i) {
        int64_t v = acc[i] + carry;
        acc[i] = v & 0xFFFFFFFFLL;
        carry = v >> 32;
    }

    /* Fold top carry k * 2^256 == k * (2^224 - 2^192 - 2^96 + 1) (mod p) */
    while (carry != 0) {
        int64_t k = carry;
        acc[0] += k;
        acc[3] -= k;
        acc[6] -= k;
        acc[7] += k;
        carry = 0;
        for (int i = 0; i < 8; ++i) {
            int64_t v = acc[i] + carry;
            acc[i] = v & 0xFFFFFFFFLL;
            carry = v >> 32;
        }
    }

    for (int i = 0; i < 8; ++i) r->w[i] = (uint32_t)acc[i];
    if (mt6639_u256_cmp(r, &kMt6639P256P) >= 0) {
        (void)mt6639_u256_sub_raw(r, r, &kMt6639P256P);
    }
}

static inline void mt6639_p256_sqr(Mt6639U256 *r, const Mt6639U256 *a)
{
    mt6639_p256_mul(r, a, a);
}

static inline void mt6639_p256_add(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b)
{
    mt6639_mod_add(r, a, b, &kMt6639P256P);
}

static inline void mt6639_p256_sub(Mt6639U256 *r, const Mt6639U256 *a, const Mt6639U256 *b)
{
    mt6639_mod_sub(r, a, b, &kMt6639P256P);
}

static inline void mt6639_p256_pow(Mt6639U256 *r, const Mt6639U256 *base, const Mt6639U256 *exp)
{
    Mt6639U256 acc, b = *base;
    mt6639_u256_set_u32(&acc, 1u);
    for (int i = 7; i >= 0; --i) {
        uint32_t word = exp->w[i];
        for (int bit = 31; bit >= 0; --bit) {
            mt6639_p256_sqr(&acc, &acc);
            if ((word >> bit) & 1u) {
                mt6639_p256_mul(&acc, &acc, &b);
            }
        }
    }
    *r = acc;
}

/* Fermat inverse: a^(p-2) mod p (returns 0 if a == 0, matching SSWU requirement!) */
static inline void mt6639_p256_inv(Mt6639U256 *r, const Mt6639U256 *a)
{
    static const Mt6639U256 kPm2 = {{
        0xFFFFFFFDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
        0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
    }};
    mt6639_p256_pow(r, a, &kPm2);
}

/* Square root mod p: a^((p+1)/4) mod p (since p == 3 mod 4) */
static inline void mt6639_p256_sqrt(Mt6639U256 *r, const Mt6639U256 *a)
{
    static const Mt6639U256 kPp1d4 = {{
        0x00000000u, 0x00000000u, 0x40000000u, 0x00000000u,
        0x00000000u, 0x40000000u, 0xC0000000u, 0x3FFFFFFFu
    }};
    mt6639_p256_pow(r, a, &kPp1d4);
}

/* Legendre test: returns true if a is 0 or a quadratic residue mod p */
static inline bool mt6639_p256_is_qr_or_zero(const Mt6639U256 *a)
{
    if (mt6639_u256_is_zero(a)) return true;
    Mt6639U256 s, s2;
    mt6639_p256_sqrt(&s, a);
    mt6639_p256_sqr(&s2, &s);
    return mt6639_u256_cmp(&s2, a) == 0;
}

/* Evaluate y^2 = x^3 + a*x + b (mod p) */
static inline void mt6639_p256_rhs(Mt6639U256 *y2, const Mt6639U256 *x)
{
    Mt6639U256 x2, x3, ax;
    mt6639_p256_sqr(&x2, x);
    mt6639_p256_mul(&x3, &x2, x);
    mt6639_p256_mul(&ax, &kMt6639P256A, x);
    mt6639_p256_add(y2, &x3, &ax);
    mt6639_p256_add(y2, y2, &kMt6639P256B);
}

static inline bool mt6639_p256_on_curve(const Mt6639P256Point *pt)
{
    if (!pt || pt->inf) return false;
    if (mt6639_u256_cmp(&pt->x, &kMt6639P256P) >= 0) return false;
    if (mt6639_u256_cmp(&pt->y, &kMt6639P256P) >= 0) return false;
    Mt6639U256 lhs, rhs;
    mt6639_p256_sqr(&lhs, &pt->y);
    mt6639_p256_rhs(&rhs, &pt->x);
    return mt6639_u256_cmp(&lhs, &rhs) == 0;
}

/* Jacobian point doubling for a = -3 (P-256) */
static inline void mt6639_p256_jac_double(Mt6639P256Jac *r, const Mt6639P256Jac *p)
{
    if (p->inf || mt6639_u256_is_zero(&p->y)) {
        r->inf = true;
        return;
    }
    Mt6639U256 delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
    mt6639_p256_sqr(&delta, &p->z);               /* delta = Z^2 */
    mt6639_p256_sqr(&gamma, &p->y);               /* gamma = Y^2 */
    mt6639_p256_mul(&beta, &p->x, &gamma);        /* beta = X*Y^2 */
    mt6639_p256_sub(&t1, &p->x, &delta);          /* X - Z^2 */
    mt6639_p256_add(&t2, &p->x, &delta);          /* X + Z^2 */
    mt6639_p256_mul(&alpha, &t1, &t2);            /* X^2 - Z^4 */
    mt6639_p256_add(&t1, &alpha, &alpha);
    mt6639_p256_add(&alpha, &t1, &alpha);         /* alpha = 3*(X - Z^2)*(X + Z^2) */

    mt6639_p256_sqr(&x3, &alpha);                 /* alpha^2 */
    mt6639_p256_add(&t1, &beta, &beta);           /* 2*beta */
    mt6639_p256_add(&t1, &t1, &t1);               /* 4*beta */
    mt6639_p256_add(&t2, &t1, &t1);               /* 8*beta */
    mt6639_p256_sub(&x3, &x3, &t2);               /* X3 = alpha^2 - 8*beta */

    mt6639_p256_add(&z3, &p->y, &p->z);           /* Y + Z */
    mt6639_p256_sqr(&z3, &z3);
    mt6639_p256_sub(&z3, &z3, &gamma);
    mt6639_p256_sub(&z3, &z3, &delta);            /* Z3 = 2*Y*Z */

    mt6639_p256_sub(&t1, &t1, &x3);               /* 4*beta - X3 */
    mt6639_p256_mul(&y3, &alpha, &t1);            /* alpha*(4*beta - X3) */
    mt6639_p256_sqr(&t2, &gamma);                 /* Y^4 */
    mt6639_p256_add(&t2, &t2, &t2);               /* 2*Y^4 */
    mt6639_p256_add(&t2, &t2, &t2);               /* 4*Y^4 */
    mt6639_p256_add(&t2, &t2, &t2);               /* 8*Y^4 */
    mt6639_p256_sub(&y3, &y3, &t2);               /* Y3 = alpha*(4*beta - X3) - 8*Y^4 */

    r->x = x3; r->y = y3; r->z = z3; r->inf = false;
}

/* Jacobian + Affine mixed addition */
static inline void mt6639_p256_jac_add_affine(Mt6639P256Jac *r, const Mt6639P256Jac *p, const Mt6639P256Point *q)
{
    if (q->inf) { *r = *p; return; }
    if (p->inf) {
        r->x = q->x; r->y = q->y; mt6639_u256_set_u32(&r->z, 1u); r->inf = false;
        return;
    }
    Mt6639U256 z1z1, u2, s2, h, hh, i, j, r_val, v, x3, y3, z3, t1;
    mt6639_p256_sqr(&z1z1, &p->z);
    mt6639_p256_mul(&u2, &q->x, &z1z1);
    mt6639_p256_mul(&s2, &q->y, &p->z);
    mt6639_p256_mul(&s2, &s2, &z1z1);
    mt6639_p256_sub(&h, &u2, &p->x);
    mt6639_p256_sub(&r_val, &s2, &p->y);
    if (mt6639_u256_is_zero(&h)) {
        if (mt6639_u256_is_zero(&r_val)) {
            mt6639_p256_jac_double(r, p);
        } else {
            r->inf = true;
        }
        return;
    }
    mt6639_p256_sqr(&hh, &h);
    mt6639_p256_add(&i, &hh, &hh);
    mt6639_p256_add(&i, &i, &i);                   /* I = 4*H^2 */
    mt6639_p256_mul(&j, &h, &i);                   /* J = H*I */
    mt6639_p256_add(&r_val, &r_val, &r_val);       /* r = 2*(S2 - Y1) */
    mt6639_p256_mul(&v, &p->x, &i);                /* V = X1*I */

    mt6639_p256_sqr(&x3, &r_val);
    mt6639_p256_sub(&x3, &x3, &j);
    mt6639_p256_add(&t1, &v, &v);
    mt6639_p256_sub(&x3, &x3, &t1);                /* X3 = r^2 - J - 2*V */

    mt6639_p256_sub(&t1, &v, &x3);
    mt6639_p256_mul(&y3, &r_val, &t1);
    mt6639_p256_mul(&t1, &p->y, &j);
    mt6639_p256_add(&t1, &t1, &t1);
    mt6639_p256_sub(&y3, &y3, &t1);                /* Y3 = r*(V - X3) - 2*Y1*J */

    mt6639_p256_add(&z3, &p->z, &h);
    mt6639_p256_sqr(&z3, &z3);
    mt6639_p256_sub(&z3, &z3, &z1z1);
    mt6639_p256_sub(&z3, &z3, &hh);                /* Z3 = (Z1 + H)^2 - Z1^2 - H^2 */

    r->x = x3; r->y = y3; r->z = z3; r->inf = false;
}

static inline void mt6639_p256_jac_to_affine(Mt6639P256Point *out, const Mt6639P256Jac *p)
{
    if (p->inf || mt6639_u256_is_zero(&p->z)) {
        memset(out, 0, sizeof(*out));
        out->inf = true;
        return;
    }
    Mt6639U256 zi, zi2, zi3;
    mt6639_p256_inv(&zi, &p->z);
    mt6639_p256_sqr(&zi2, &zi);
    mt6639_p256_mul(&zi3, &zi2, &zi);
    mt6639_p256_mul(&out->x, &p->x, &zi2);
    mt6639_p256_mul(&out->y, &p->y, &zi3);
    out->inf = false;
}

static inline void mt6639_p256_point_add(Mt6639P256Point *r, const Mt6639P256Point *a, const Mt6639P256Point *b)
{
    if (a->inf) { *r = *b; return; }
    if (b->inf) { *r = *a; return; }
    Mt6639P256Jac ja, jr;
    ja.x = a->x; ja.y = a->y; mt6639_u256_set_u32(&ja.z, 1u); ja.inf = false;
    mt6639_p256_jac_add_affine(&jr, &ja, b);
    mt6639_p256_jac_to_affine(r, &jr);
}

static inline void mt6639_p256_point_neg(Mt6639P256Point *r, const Mt6639P256Point *a)
{
    *r = *a;
    if (!r->inf && !mt6639_u256_is_zero(&r->y)) {
        (void)mt6639_u256_sub_raw(&r->y, &kMt6639P256P, &r->y);
    }
}

static inline void mt6639_p256_scalar_mul(Mt6639P256Point *r, const Mt6639U256 *k, const Mt6639P256Point *p)
{
    Mt6639P256Jac acc;
    memset(&acc, 0, sizeof(acc));
    acc.inf = true;
    if (p->inf || mt6639_u256_is_zero(k)) {
        memset(r, 0, sizeof(*r));
        r->inf = true;
        return;
    }
    for (int i = 7; i >= 0; --i) {
        uint32_t word = k->w[i];
        for (int bit = 31; bit >= 0; --bit) {
            if (!acc.inf) mt6639_p256_jac_double(&acc, &acc);
            if ((word >> bit) & 1u) {
                mt6639_p256_jac_add_affine(&acc, &acc, p);
            }
        }
    }
    mt6639_p256_jac_to_affine(r, &acc);
}

/* SSWU map_to_curve for P-256 (IEEE 802.11-2020 §12.4.4.2.3, matching hostap sswu()) */
static inline void mt6639_p256_sswu(Mt6639P256Point *out, const Mt6639U256 *u)
{
    Mt6639U256 u2, zu2, m, t, za, za_inv, x1a, neg_b, a_inv, one, one_p_t, x1b, x1, x2, gx1, gx2, v, y;
    mt6639_u256_set_u32(&one, 1u);

    mt6639_p256_sqr(&u2, u);
    mt6639_p256_mul(&zu2, &kMt6639P256Z, &u2);
    mt6639_p256_sqr(&m, &zu2);
    mt6639_p256_add(&m, &m, &zu2);                  /* m = (z*u^2)^2 + z*u^2 */

    mt6639_p256_inv(&t, &m);                        /* t = m^(p-2) mod p (0 if m == 0) */

    mt6639_p256_mul(&za, &kMt6639P256Z, &kMt6639P256A);
    mt6639_p256_inv(&za_inv, &za);
    mt6639_p256_mul(&x1a, &kMt6639P256B, &za_inv);  /* x1a = b / (z * a) */

    (void)mt6639_u256_sub_raw(&neg_b, &kMt6639P256P, &kMt6639P256B);
    mt6639_p256_inv(&a_inv, &kMt6639P256A);
    mt6639_p256_mul(&x1b, &neg_b, &a_inv);          /* -b / a */
    mt6639_p256_add(&one_p_t, &one, &t);            /* 1 + t */
    mt6639_p256_mul(&x1b, &x1b, &one_p_t);          /* x1b = (-b/a) * (1 + t) */

    x1 = mt6639_u256_is_zero(&m) ? x1a : x1b;
    mt6639_p256_rhs(&gx1, &x1);
    mt6639_p256_mul(&x2, &zu2, &x1);
    mt6639_p256_rhs(&gx2, &x2);

    if (mt6639_p256_is_qr_or_zero(&gx1)) {
        out->x = x1;
        v = gx1;
    } else {
        out->x = x2;
        v = gx2;
    }
    mt6639_p256_sqrt(&y, &v);
    if ((u->w[0] & 1u) != (y.w[0] & 1u)) {
        if (!mt6639_u256_is_zero(&y)) {
            (void)mt6639_u256_sub_raw(&y, &kMt6639P256P, &y);
        }
    }
    out->y = y;
    out->inf = false;
}

static inline void mt6639_sae_max_min_addrs(const uint8_t a1[6], const uint8_t a2[6], uint8_t out[12])
{
    if (memcmp(a1, a2, 6u) > 0) {
        memcpy(out + 0u, a1, 6u);
        memcpy(out + 6u, a2, 6u);
    } else {
        memcpy(out + 0u, a2, 6u);
        memcpy(out + 6u, a1, 6u);
    }
}

/* Derive PWE using H2E (IEEE 802.11-2020 §12.4.4.2.3) */
static inline bool mt6639_sae_derive_pwe_h2e(
    const uint8_t *ssid, size_t ssid_len,
    const char *pass, size_t pass_len,
    const uint8_t mac1[6], const uint8_t mac2[6],
    Mt6639P256Point *out_pwe)
{
    if (!ssid || ssid_len == 0u || !pass || pass_len == 0u || !mac1 || !mac2 || !out_pwe) return false;
    uint8_t pwd_seed[32], pwd_val[48];
    /* pwd-seed = HKDF-Extract(ssid, password) */
    mt6639_hmac_sha256(ssid, ssid_len, (const uint8_t *)pass, pass_len, pwd_seed);

    /* P1 = SSWU(HKDF-Expand(pwd-seed, "SAE Hash to Element u1 P1", 48) mod p) */
    static const char kL1[] = "SAE Hash to Element u1 P1";
    mt6639_hkdf_expand_sha256(pwd_seed, (const uint8_t *)kL1, sizeof(kL1) - 1u, pwd_val, 48u);
    Mt6639U256 u1;
    mt6639_be_mod(&u1, pwd_val, 48u, &kMt6639P256P);
    Mt6639P256Point p1;
    mt6639_p256_sswu(&p1, &u1);

    /* P2 = SSWU(HKDF-Expand(pwd-seed, "SAE Hash to Element u2 P2", 48) mod p) */
    static const char kL2[] = "SAE Hash to Element u2 P2";
    mt6639_hkdf_expand_sha256(pwd_seed, (const uint8_t *)kL2, sizeof(kL2) - 1u, pwd_val, 48u);
    Mt6639U256 u2;
    mt6639_be_mod(&u2, pwd_val, 48u, &kMt6639P256P);
    Mt6639P256Point p2;
    mt6639_p256_sswu(&p2, &u2);

    /* PT = P1 + P2 */
    Mt6639P256Point pt;
    mt6639_p256_point_add(&pt, &p1, &p2);
    if (pt.inf) return false;

    /* val = (HMAC-SHA256(0^32, MAX(A1,A2)||MIN(A1,A2)) mod (q - 1)) + 1; PWE = val * PT */
    uint8_t zero32[32], addrs[12], val_hash[32];
    memset(zero32, 0, sizeof(zero32));
    mt6639_sae_max_min_addrs(mac1, mac2, addrs);
    mt6639_hmac_sha256(zero32, 32u, addrs, 12u, val_hash);

    Mt6639U256 one, qm1, val;
    mt6639_u256_set_u32(&one, 1u);
    (void)mt6639_u256_sub_raw(&qm1, &kMt6639P256Q, &one);
    mt6639_be_mod(&val, val_hash, 32u, &qm1);
    (void)mt6639_u256_add_raw(&val, &val, &one);

    mt6639_p256_scalar_mul(out_pwe, &val, &pt);
    return mt6639_p256_on_curve(out_pwe);
}

/* Derive PWE using Hunting-and-Pecking (IEEE 802.11-2020 §12.4.4.2.2) */
static inline bool mt6639_sae_derive_pwe_hnp(
    const char *pass, size_t pass_len,
    const uint8_t mac1[6], const uint8_t mac2[6],
    Mt6639P256Point *out_pwe)
{
    if (!pass || pass_len == 0u || !mac1 || !mac2 || !out_pwe) return false;
    uint8_t addrs[12], p_be[32];
    mt6639_sae_max_min_addrs(mac1, mac2, addrs);
    mt6639_u256_to_be(&kMt6639P256P, p_be);

    for (uint8_t ctr = 1u; ctr <= 200u; ++ctr) {
        uint8_t pwd_seed[32], pwd_val[32];
        const uint8_t *v[2] = { (const uint8_t *)pass, &ctr };
        const size_t vl[2]  = { pass_len, 1u };
        mt6639_hmac_sha256_vec(addrs, 12u, v, vl, 2u, pwd_seed);
        mt6639_kdf_sha256(pwd_seed, 32u, "SAE Hunting and Pecking", p_be, 32u, pwd_val, 32u);

        Mt6639U256 x, y2, y;
        mt6639_u256_from_be(&x, pwd_val);
        if (mt6639_u256_cmp(&x, &kMt6639P256P) >= 0) continue;
        mt6639_p256_rhs(&y2, &x);
        if (!mt6639_p256_is_qr_or_zero(&y2)) continue;

        mt6639_p256_sqrt(&y, &y2);
        if ((pwd_seed[31] & 1u) != (y.w[0] & 1u)) {
            if (!mt6639_u256_is_zero(&y)) {
                (void)mt6639_u256_sub_raw(&y, &kMt6639P256P, &y);
            }
        }
        out_pwe->x = x;
        out_pwe->y = y;
        out_pwe->inf = false;
        return mt6639_p256_on_curve(out_pwe);
    }
    return false;
}

typedef struct {
    bool            use_h2e;
    Mt6639P256Point pwe;
    Mt6639U256      sae_rand;
    Mt6639U256      own_scalar;
    Mt6639P256Point own_element;
    uint8_t         own_scalar_be[32];
    uint8_t         own_element_be[64];
    Mt6639U256      peer_scalar;
    Mt6639P256Point peer_element;
    uint8_t         peer_scalar_be[32];
    uint8_t         peer_element_be[64];
    uint16_t        send_confirm;
    uint8_t         kck[32];
    uint8_t         pmk[32];
    uint8_t         pmkid[16];
} Mt6639SaeCtx;

static inline bool mt6639_sae_prepare_commit(
    Mt6639SaeCtx *ctx, bool use_h2e,
    const uint8_t *ssid, size_t ssid_len,
    const char *pass, size_t pass_len,
    const uint8_t own_mac[6], const uint8_t peer_mac[6],
    const uint8_t seed32[32])
{
    if (!ctx || !pass || pass_len == 0u || !own_mac || !peer_mac || !seed32) return false;
    memset(ctx, 0, sizeof(*ctx));
    ctx->use_h2e = use_h2e;
    bool ok = use_h2e
        ? mt6639_sae_derive_pwe_h2e(ssid, ssid_len, pass, pass_len, own_mac, peer_mac, &ctx->pwe)
        : mt6639_sae_derive_pwe_hnp(pass, pass_len, own_mac, peer_mac, &ctx->pwe);
    if (!ok) return false;

    /* Derive rand, mask in [2..q-1] with commit_scalar = (rand + mask) mod q in [2..q-1] */
    Mt6639U256 two, qm2;
    mt6639_u256_set_u32(&two, 2u);
    (void)mt6639_u256_sub_raw(&qm2, &kMt6639P256Q, &two);

    for (uint8_t attempt = 0u; attempt < 16u; ++attempt) {
        uint8_t r_bytes[32], m_bytes[32];
        uint8_t tag_r[2] = { 0x52u, attempt };
        uint8_t tag_m[2] = { 0x4Du, attempt };
        mt6639_hmac_sha256(seed32, 32u, tag_r, 2u, r_bytes);
        mt6639_hmac_sha256(seed32, 32u, tag_m, 2u, m_bytes);

        Mt6639U256 r_v, m_v, sc;
        mt6639_be_mod(&r_v, r_bytes, 32u, &qm2);
        (void)mt6639_u256_add_raw(&r_v, &r_v, &two);
        mt6639_be_mod(&m_v, m_bytes, 32u, &qm2);
        (void)mt6639_u256_add_raw(&m_v, &m_v, &two);

        mt6639_mod_add(&sc, &r_v, &m_v, &kMt6639P256Q);
        if (mt6639_u256_cmp(&sc, &two) < 0) continue;

        Mt6639P256Point m_pwe;
        mt6639_p256_scalar_mul(&m_pwe, &m_v, &ctx->pwe);
        if (m_pwe.inf) continue;
        mt6639_p256_point_neg(&ctx->own_element, &m_pwe);
        if (!mt6639_p256_on_curve(&ctx->own_element)) continue;

        ctx->sae_rand = r_v;
        ctx->own_scalar = sc;
        mt6639_u256_to_be(&ctx->own_scalar, ctx->own_scalar_be);
        mt6639_u256_to_be(&ctx->own_element.x, ctx->own_element_be);
        mt6639_u256_to_be(&ctx->own_element.y, ctx->own_element_be + 32u);
        return true;
    }
    return false;
}

static inline bool mt6639_sae_process_peer_commit(
    Mt6639SaeCtx *ctx, const uint8_t peer_scalar_be[32], const uint8_t peer_elem_be[64])
{
    if (!ctx || !peer_scalar_be || !peer_elem_be) return false;
    Mt6639U256 ps, one;
    mt6639_u256_set_u32(&one, 1u);
    mt6639_u256_from_be(&ps, peer_scalar_be);
    if (mt6639_u256_cmp(&ps, &one) < 0 || mt6639_u256_cmp(&ps, &kMt6639P256Q) >= 0) return false;

    Mt6639P256Point pe;
    mt6639_u256_from_be(&pe.x, peer_elem_be);
    mt6639_u256_from_be(&pe.y, peer_elem_be + 32u);
    pe.inf = false;
    if (!mt6639_p256_on_curve(&pe)) return false;

    /* Reject reflection attack (identical scalar + element) */
    if (memcmp(peer_scalar_be, ctx->own_scalar_be, 32u) == 0 &&
        memcmp(peer_elem_be, ctx->own_element_be, 64u) == 0) {
        return false;
    }

    ctx->peer_scalar = ps;
    ctx->peer_element = pe;
    memcpy(ctx->peer_scalar_be, peer_scalar_be, 32u);
    memcpy(ctx->peer_element_be, peer_elem_be, 64u);

    /* K = rand * (peer_scalar * PWE + peer_element) */
    Mt6639P256Point t1, t2, k_pt;
    mt6639_p256_scalar_mul(&t1, &ps, &ctx->pwe);
    mt6639_p256_point_add(&t2, &t1, &pe);
    mt6639_p256_scalar_mul(&k_pt, &ctx->sae_rand, &t2);
    if (k_pt.inf || !mt6639_p256_on_curve(&k_pt)) return false;

    uint8_t k_be[32], zero32[32], keyseed[32], sum_be[32], keys[64];
    mt6639_u256_to_be(&k_pt.x, k_be);
    memset(zero32, 0, sizeof(zero32));
    mt6639_hmac_sha256(zero32, 32u, k_be, 32u, keyseed);

    Mt6639U256 sum;
    mt6639_mod_add(&sum, &ctx->own_scalar, &ctx->peer_scalar, &kMt6639P256Q);
    mt6639_u256_to_be(&sum, sum_be);
    mt6639_kdf_sha256(keyseed, 32u, "SAE KCK and PMK", sum_be, 32u, keys, 64u);

    memcpy(ctx->kck, keys, 32u);
    memcpy(ctx->pmk, keys + 32u, 32u);
    memcpy(ctx->pmkid, sum_be, 16u);
    return true;
}

static inline void mt6639_sae_compute_confirm(
    const Mt6639SaeCtx *ctx, uint16_t send_confirm, bool for_peer, uint8_t out_confirm[32])
{
    uint8_t sc_le[2] = { (uint8_t)(send_confirm & 0xFFu), (uint8_t)(send_confirm >> 8u) };
    const uint8_t *v[5];
    const size_t vl[5] = { 2u, 32u, 64u, 32u, 64u };
    v[0] = sc_le;
    if (!for_peer) {
        v[1] = ctx->own_scalar_be;  v[2] = ctx->own_element_be;
        v[3] = ctx->peer_scalar_be; v[4] = ctx->peer_element_be;
    } else {
        v[1] = ctx->peer_scalar_be; v[2] = ctx->peer_element_be;
        v[3] = ctx->own_scalar_be;  v[4] = ctx->own_element_be;
    }
    mt6639_hmac_sha256_vec(ctx->kck, 32u, v, vl, 5u, out_confirm);
}

static inline bool mt6639_sae_verify_peer_confirm(
    const Mt6639SaeCtx *ctx, uint16_t peer_send_confirm, const uint8_t peer_confirm[32])
{
    if (!ctx || !peer_confirm) return false;
    uint8_t expected[32];
    mt6639_sae_compute_confirm(ctx, peer_send_confirm, true, expected);
    return memcmp(expected, peer_confirm, 32u) == 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MT6639_CRYPTO_H */
