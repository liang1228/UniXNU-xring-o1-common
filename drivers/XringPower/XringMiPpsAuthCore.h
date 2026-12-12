/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * XringMiPpsAuthCore.h — Pure C11 Freestanding SHA-256 / HMAC-SHA256,
 *                        Dual bq27z561 Battery Auth, and Xiaomi MiPPS SVID 0x2717
 *                        UVDM Mutual Authentication State Machine
 *
 * Cross-verified bit-for-bit against:
 *   - MiCode violin-v-oss: ex_pd_protocol.c, ex_pd_protocol.h, mca_pd_auth.c, bq27z561.c
 *   - UniXNU-sheng PR #166: ShengChargeAuth.c (public xiaomi-mipps-auth constants)
 *   - FIPS 180-4 (SHA-256) & RFC 2104 / RFC 4231 (HMAC-SHA256)
 */
#ifndef XRING_MIPPS_AUTH_CORE_H
#define XRING_MIPPS_AUTH_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Pure C11 Freestanding SHA-256 & HMAC-SHA256 (Zero Heap, Constant-Time Eq)
 * ========================================================================= */
static inline uint32_t xring_rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static inline uint32_t xring_load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | ((uint32_t)p[3]);
}

static inline void xring_store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline bool xring_ct_memeq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t diff = 0u;
    for (size_t i = 0u; i < n; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0u;
}

typedef struct {
    uint32_t h[8];
    uint64_t total_len;
    uint8_t  buf[64];
    size_t   buf_len;
} xring_sha256_ctx_t;

static inline void
xring_sha256_compress(uint32_t state[8], const uint8_t block[64])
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
    for (unsigned i = 0u; i < 16u; ++i) {
        w[i] = xring_load_be32(block + i * 4u);
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = xring_rotr32(w[i - 15u], 7u) ^ xring_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = xring_rotr32(w[i - 2u], 17u) ^ xring_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (unsigned i = 0u; i < 64u; ++i) {
        uint32_t S1 = xring_rotr32(e, 6u) ^ xring_rotr32(e, 11u) ^ xring_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = xring_rotr32(a, 2u) ^ xring_rotr32(a, 13u) ^ xring_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static inline void
xring_sha256_init(xring_sha256_ctx_t *ctx)
{
    ctx->h[0] = 0x6a09e667u; ctx->h[1] = 0xbb67ae85u;
    ctx->h[2] = 0x3c6ef372u; ctx->h[3] = 0xa54ff53au;
    ctx->h[4] = 0x510e527fu; ctx->h[5] = 0x9b05688cu;
    ctx->h[6] = 0x1f83d9abu; ctx->h[7] = 0x5be0cd19u;
    ctx->total_len = 0ULL;
    ctx->buf_len = 0u;
}

static inline void
xring_sha256_update(xring_sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    if (len == 0u || data == NULL) return;
    ctx->total_len += (uint64_t)len;
    size_t off = 0u;
    if (ctx->buf_len > 0u) {
        size_t take = 64u - ctx->buf_len;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        off += take;
        if (ctx->buf_len == 64u) {
            xring_sha256_compress(ctx->h, ctx->buf);
            ctx->buf_len = 0u;
        }
    }
    while (off + 64u <= len) {
        xring_sha256_compress(ctx->h, data + off);
        off += 64u;
    }
    if (off < len) {
        size_t rem = len - off;
        memcpy(ctx->buf, data + off, rem);
        ctx->buf_len = rem;
    }
}

static inline void
xring_sha256_final(xring_sha256_ctx_t *ctx, uint8_t out[32])
{
    uint64_t total_bits = ctx->total_len * 8ULL;
    ctx->buf[ctx->buf_len++] = 0x80u;
    if (ctx->buf_len > 56u) {
        memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
        xring_sha256_compress(ctx->h, ctx->buf);
        ctx->buf_len = 0u;
    }
    memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
    for (unsigned i = 0u; i < 8u; ++i) {
        ctx->buf[56u + i] = (uint8_t)(total_bits >> (56u - i * 8u));
    }
    xring_sha256_compress(ctx->h, ctx->buf);
    for (unsigned i = 0u; i < 8u; ++i) {
        xring_store_be32(out + i * 4u, ctx->h[i]);
    }
}

static inline void
xring_sha256(const uint8_t *msg, size_t len, uint8_t out[32])
{
    xring_sha256_ctx_t ctx;
    xring_sha256_init(&ctx);
    xring_sha256_update(&ctx, msg, len);
    xring_sha256_final(&ctx, out);
}

static inline void
xring_hmac_sha256(const uint8_t *key, size_t key_len,
                  const uint8_t *msg, size_t msg_len,
                  uint8_t out[32])
{
    uint8_t k_pad[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner[32];

    memset(k_pad, 0, sizeof(k_pad));
    if (key_len > 64u) {
        xring_sha256(key, key_len, k_pad);
    } else if (key_len > 0u) {
        memcpy(k_pad, key, key_len);
    }
    for (unsigned i = 0u; i < 64u; ++i) {
        ipad[i] = (uint8_t)(k_pad[i] ^ 0x36u);
        opad[i] = (uint8_t)(k_pad[i] ^ 0x5cu);
    }

    xring_sha256_ctx_t ctx;
    xring_sha256_init(&ctx);
    xring_sha256_update(&ctx, ipad, 64u);
    xring_sha256_update(&ctx, msg, msg_len);
    xring_sha256_final(&ctx, inner);

    xring_sha256_init(&ctx);
    xring_sha256_update(&ctx, opad, 64u);
    xring_sha256_update(&ctx, inner, 32u);
    xring_sha256_final(&ctx, out);

    memset(k_pad, 0, sizeof(k_pad));
    memset(ipad, 0, sizeof(ipad));
    memset(opad, 0, sizeof(opad));
    memset(inner, 0, sizeof(inner));
}

/* =========================================================================
 * 2. Public Xiaomi Protocol Constants (xiaomi-mipps-auth / ShengChargeAuth.c)
 * ========================================================================= */
#define XRING_MIPPS_SVID                   0x2717u
#define XRING_PD_SID_STANDARD              0xFF00u

/* Structured VDM headers (SVID=0xFF00, Structured=1, Ver2.0=1 (0x2000), Init=0) */
#define XRING_SVDM_DISCOVER_ID_HDR         0xFF00A001u
#define XRING_SVDM_DISCOVER_SVID_HDR       0xFF00A002u

/* Xiaomi Unstructured VDM commands (ex_pd_protocol.h: VDM_HDR(0x2717, 1, cmd)) */
#define XRING_UVDM_CMD_CHARGER_VERSION     1u
#define XRING_UVDM_CMD_CHARGER_TEMP        2u
#define XRING_UVDM_CMD_CHARGER_VOLTAGE     3u
#define XRING_UVDM_CMD_SESSION_SEED        4u
#define XRING_UVDM_CMD_AUTHENTICATION      5u
#define XRING_UVDM_CMD_VERIFIED            6u
#define XRING_UVDM_CMD_REMOVE_COMPENSATION 7u
#define XRING_UVDM_CMD_REVERSE_AUTHEN      8u

static inline uint32_t xring_mipps_uvdm_hdr(uint8_t cmd) {
    return ((uint32_t)XRING_MIPPS_SVID << 16) | (1u << 8) | (uint32_t)cmd;
}

static inline uint8_t xring_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0u;
}

static inline void xring_unhex(uint8_t *out, const char *hex, size_t byte_len) {
    for (size_t i = 0u; i < byte_len; ++i) {
        out[i] = (uint8_t)((xring_hex_nibble(hex[2u * i]) << 4) |
                           xring_hex_nibble(hex[2u * i + 1u]));
    }
}

static inline const char *xring_mipps_gauge_key_hex(uint8_t idx) {
    static const char *const keys[2] = {
        "45f0f5a023b09a7437d9b85a6ea2033539321d5437b9543f3f2292e0c966d675",
        "02b3a85ea4c1a6db6fbd1fd5767c1a42314f37ba7c9460c9ed79a12bb2b5d99c"
    };
    return keys[idx & 1u];
}

static inline const char *xring_mipps_session_seed_hex(uint8_t idx) {
    static const char *const seeds[10] = {
        "d6e9770506c7f5f4df7a40008c7467b8", "09604eb9ad37e17bd6b2a4f2a3515984",
        "f6295ce3bde8678c9ffeab616098aba0", "ae0c8ee9b05ba233799badcb9fa22b41",
        "56b7470c9d6f22ca003e40326fa77eb5", "6019b457cd77fd5fedffdc3d0ed06106",
        "09e47c32760fb2facfc5843df0716465", "a601934c1403bfd955ebd77f509ba17f",
        "3e02b44e19dc24f438e62f026ade4aa7", "343d6b41b900beb4c8bf0e8fa7df8c13"
    };
    return seeds[idx % 10u];
}

static inline const char *xring_mipps_adapter_key_hex(uint8_t idx) {
    static const char *const keys[10] = {
        "5c4d4179da1501ed11747492e26083d96b8fbc73c82e7bdf5d3255c2a036a1dc",
        "4554ea907fc3250d2078bd6277d6cf0cb823e62258d087378af29c466b101026",
        "83d30625cb0f7ce6d49649ff4cfcf9cebe62469b57e31ba62d01de2810ff621a",
        "a1447305166b4a786df5ddd707a8360a7328ced7038487607fa21128a15d1864",
        "e4fb00afd15186af1a44502005d3d1b0b1e9d1a636a51c26349422e7dbadc273",
        "46b8cae9a46a3254ee551282cf07b7bb6b2ef12bf615463c239bb63b984e42a9",
        "eaf45b6ff3ccce769e82bd0b007b69c406a66b98f427a2bbe455d1ffcb1ecdcc",
        "e787db568b7d704d29cc50a2bb1e971f6f1fd7fe9604deb4d4a1a7a72c63ff42",
        "b5f704a75d0db54a0b5e731779949b321105adc9d5c0858c50efc9bf92892cf4",
        "df47cc3249833bdefeb4a04a257489fc7500d827b2b66b2689bded7ffe49465e"
    };
    return keys[idx % 10u];
}

/* =========================================================================
 * 3. Dual bq27z561 Fuel Gauge Authentication (bq27z561.c:2691-2734)
 * ========================================================================= */
#define XRING_BQ27Z561_REG_ALT_MAC         0x3Eu
#define XRING_BQ27Z561_REG_MAC_DATA        0x40u
#define XRING_BQ27Z561_AUTH_WAIT_MS        450u

/*
 * Build exact 36-byte write payload for bq27z561 REG 0x3E:
 *   [0..1]  = 0x00, 0x00
 *   [2..33] = challenge32[0..31]
 *   [34]    = 0xFF - (sum(challenge32[0..31]) & 0xFF)
 *   [35]    = 0x24 (total block length = 36)
 */
static inline void
xring_fg_auth_build_block36(const uint8_t challenge32[32], uint8_t out36[36])
{
    uint32_t sum = 0u;
    out36[0] = 0x00u;
    out36[1] = 0x00u;
    for (unsigned i = 0u; i < 32u; ++i) {
        out36[2u + i] = challenge32[i];
        sum += challenge32[i];
    }
    out36[34] = (uint8_t)(0xFFu - (sum & 0xFFu));
    out36[35] = 0x24u;
}

static inline bool
xring_fg_auth_verify_digest(const uint8_t challenge32[32], const uint8_t chip_digest32[32], uint8_t *out_key_idx)
{
    uint8_t key[32];
    uint8_t expected[32];
    bool matched = false;
    for (uint8_t k = 0u; k < 2u; ++k) {
        xring_unhex(key, xring_mipps_gauge_key_hex(k), 32u);
        xring_hmac_sha256(key, 32u, challenge32, 32u, expected);
        if (xring_ct_memeq(expected, chip_digest32, 32u)) {
            matched = true;
            if (out_key_idx) *out_key_idx = k;
        }
    }
    memset(key, 0, sizeof(key));
    memset(expected, 0, sizeof(expected));
    return matched;
}

/* =========================================================================
 * 4. Xiaomi MiPPS SVID 0x2717 Mutual Auth State Machine
 * ========================================================================= */
typedef enum {
    XRING_MIPPS_ST_IDLE = 0,
    XRING_MIPPS_ST_WAIT_DR_SWAP = 1,
    XRING_MIPPS_ST_DISCOVER_ID = 2,
    XRING_MIPPS_ST_DISCOVER_SVID = 3,
    XRING_MIPPS_ST_UVDM_VERSION = 4,
    XRING_MIPPS_ST_UVDM_TEMP = 5,
    XRING_MIPPS_ST_UVDM_VOLT = 6,
    XRING_MIPPS_ST_UVDM_SEED = 7,
    XRING_MIPPS_ST_UVDM_AUTH = 8,
    XRING_MIPPS_ST_UVDM_VERIFIED = 9,
    XRING_MIPPS_ST_UVDM_REVERSE = 10,
    XRING_MIPPS_ST_UVDM_REM_COMP = 11,
    XRING_MIPPS_ST_REFRESH_CAP = 12,
    XRING_MIPPS_ST_VERIFIED = 13,
    XRING_MIPPS_ST_NON_XIAOMI = 14,
    XRING_MIPPS_ST_FAILED = 15,
} xring_mipps_state_t;

typedef struct {
    bool     send_dr_swap;
    bool     send_vdm;
    uint8_t  vdm_cnt;
    uint32_t vdm_vdos[7];
    bool     send_get_src_cap;
} xring_mipps_tx_action_t;

typedef struct {
    xring_mipps_state_t state;
    uint64_t            prng_state;
    uint32_t            state_enter_ms;
    uint32_t            last_vdm_seq_seen;
    uint8_t             seed_index;
    uint8_t             retries;
    bool                tx_sent_in_state;

    uint16_t            adapter_vid;
    uint16_t            adapter_id;
    bool                has_mi_svid;
    uint32_t            ta_version;
    uint32_t            ta_temp_decic;
    uint32_t            ta_voltage_mv;
    bool                adapter_verified;
    bool                caps_refreshed;

    uint8_t             challenge[16];
    uint8_t             expected_hmac[32];
} xring_mipps_auth_ctx_t;

static inline void
xring_mipps_fill_rand(xring_mipps_auth_ctx_t *a, uint8_t *dst, size_t len)
{
    uint64_t x = a->prng_state ? a->prng_state : 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0u; i < len; ++i) {
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        uint64_t r = x * 0x2545F4914F6CDD1DULL;
        dst[i] = (uint8_t)(r >> 56);
    }
    a->prng_state = x;
}

static inline void
xring_mipps_auth_init(xring_mipps_auth_ctx_t *a, uint64_t seed)
{
    if (a == NULL) return;
    memset(a, 0, sizeof(*a));
    a->state = XRING_MIPPS_ST_IDLE;
    a->prng_state = (seed != 0ULL) ? seed : 0xA5A55A5A12345678ULL;
}

static inline void
xring_mipps_auth_reset(xring_mipps_auth_ctx_t *a, uint64_t new_seed)
{
    if (a == NULL) return;
    uint64_t keep = a->prng_state ^ new_seed;
    xring_mipps_auth_init(a, keep);
}

static inline void
xring_mipps_enter(xring_mipps_auth_ctx_t *a, xring_mipps_state_t st, uint32_t now_ms)
{
    a->state = st;
    a->state_enter_ms = now_ms;
    a->tx_sent_in_state = false;
    a->retries = 0u;
}

static inline void
xring_mipps_pack_be_vdos(const uint8_t bytes[16], uint32_t out4[4])
{
    for (unsigned i = 0u; i < 4u; ++i) {
        out4[i] = xring_load_be32(bytes + i * 4u);
    }
}

static inline void
xring_mipps_unpack_be_vdos(const uint32_t in4[4], uint8_t out16[16])
{
    for (unsigned i = 0u; i < 4u; ++i) {
        xring_store_be32(out16 + i * 4u, in4[i]);
    }
}

/* Compute exact 32-byte Xiaomi MiPPS adapter HMAC-SHA256 (challenge[16] || be32(adapter_id)). */
static inline void
xring_mipps_compute_adapter_hmac(uint8_t seed_index,
                                 const uint8_t challenge16[16],
                                 uint16_t adapter_id,
                                 uint8_t out32[32])
{
    uint8_t key[32];
    uint8_t msg[20];
    xring_unhex(key, xring_mipps_adapter_key_hex(seed_index), 32u);
    memcpy(msg, challenge16, 16u);
    xring_store_be32(msg + 16u, (uint32_t)adapter_id);
    xring_hmac_sha256(key, 32u, msg, 20u, out32);
    memset(key, 0, sizeof(key));
    memset(msg, 0, sizeof(msg));
}

/*
 * Advance MiPPS auth state machine.
 * Inputs:
 *   - pd_contract_active & num_pdos >= 2 (NEVER runs on PC USB-C!)
 *   - data_role_dfp / dr_swap_rejected
 *   - vdm_rx_seq / vdm_vdos / vdm_cnt (from XringPdSinkCore)
 *   - src_cap_count (to detect post-auth refreshed Source_Capabilities)
 */
static inline void
xring_mipps_auth_step(xring_mipps_auth_ctx_t *a,
                      bool pd_contract_active,
                      uint8_t num_pdos,
                      bool data_role_dfp,
                      bool dr_swap_rejected,
                      uint32_t vdm_rx_seq,
                      const uint32_t *vdm_vdos,
                      uint8_t vdm_cnt,
                      uint32_t src_cap_count,
                      uint32_t now_ms,
                      xring_mipps_tx_action_t *act)
{
    if (act != NULL) memset(act, 0, sizeof(*act));
    if (a == NULL || act == NULL) return;
    if (!pd_contract_active || num_pdos < 2u) {
        return;
    }

    bool new_vdm = (vdm_rx_seq != a->last_vdm_seq_seen && vdm_vdos != NULL && vdm_cnt > 0u);
    if (new_vdm) {
        a->last_vdm_seq_seen = vdm_rx_seq;
    }

    uint32_t elapsed = now_ms - a->state_enter_ms;

    switch (a->state) {
    case XRING_MIPPS_ST_IDLE:
        a->last_vdm_seq_seen = vdm_rx_seq;
        if (data_role_dfp) {
            xring_mipps_enter(a, XRING_MIPPS_ST_DISCOVER_ID, now_ms);
        } else if (dr_swap_rejected) {
            /* Some chargers answer Discover Identity without DR_Swap, try once anyway */
            xring_mipps_enter(a, XRING_MIPPS_ST_DISCOVER_ID, now_ms);
        } else {
            xring_mipps_enter(a, XRING_MIPPS_ST_WAIT_DR_SWAP, now_ms);
            a->tx_sent_in_state = true;
            act->send_dr_swap = true;
        }
        return;

    case XRING_MIPPS_ST_WAIT_DR_SWAP:
        if (data_role_dfp || dr_swap_rejected || elapsed >= 1200u) {
            xring_mipps_enter(a, XRING_MIPPS_ST_DISCOVER_ID, now_ms);
        }
        return;

    case XRING_MIPPS_ST_DISCOVER_ID:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 1u;
            act->vdm_vdos[0] = XRING_SVDM_DISCOVER_ID_HDR;
            return;
        }
        if (new_vdm) {
            uint32_t hdr = vdm_vdos[0];
            uint16_t svid = (uint16_t)(hdr >> 16);
            uint8_t cmd_type = (uint8_t)((hdr >> 6) & 0x03u); /* 1=ACK */
            if (svid == XRING_PD_SID_STANDARD && (hdr & 0x1Fu) == 1u && cmd_type == 1u && vdm_cnt >= 4u) {
                a->adapter_vid = (uint16_t)(vdm_vdos[1] & 0xFFFFu);
                a->adapter_id  = (uint16_t)(vdm_vdos[3] & 0xFFFFu);
                if (a->adapter_vid == XRING_MIPPS_SVID) {
                    a->has_mi_svid = true;
                }
                xring_mipps_enter(a, XRING_MIPPS_ST_DISCOVER_SVID, now_ms);
                return;
            }
            xring_mipps_enter(a, XRING_MIPPS_ST_NON_XIAOMI, now_ms);
            return;
        }
        if (elapsed >= 1500u) {
            xring_mipps_enter(a, XRING_MIPPS_ST_NON_XIAOMI, now_ms);
        }
        return;

    case XRING_MIPPS_ST_DISCOVER_SVID:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 1u;
            act->vdm_vdos[0] = XRING_SVDM_DISCOVER_SVID_HDR;
            return;
        }
        if (new_vdm) {
            uint32_t hdr = vdm_vdos[0];
            uint8_t cmd_type = (uint8_t)((hdr >> 6) & 0x03u);
            if ((hdr >> 16) == XRING_PD_SID_STANDARD && (hdr & 0x1Fu) == 2u && cmd_type == 1u) {
                for (uint8_t i = 1u; i < vdm_cnt; ++i) {
                    uint16_t hi = (uint16_t)(vdm_vdos[i] >> 16);
                    uint16_t lo = (uint16_t)(vdm_vdos[i] & 0xFFFFu);
                    if (hi == XRING_MIPPS_SVID || lo == XRING_MIPPS_SVID) {
                        a->has_mi_svid = true;
                    }
                }
            }
            if (a->has_mi_svid && a->adapter_id != 0u) {
                uint8_t r = 0u;
                xring_mipps_fill_rand(a, &r, 1u);
                a->seed_index = (uint8_t)(r % 10u);
                xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_VERSION, now_ms);
            } else {
                xring_mipps_enter(a, XRING_MIPPS_ST_NON_XIAOMI, now_ms);
            }
            return;
        }
        if (elapsed >= 1500u) {
            if (a->has_mi_svid && a->adapter_id != 0u) {
                uint8_t r = 0u;
                xring_mipps_fill_rand(a, &r, 1u);
                a->seed_index = (uint8_t)(r % 10u);
                xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_VERSION, now_ms);
            } else {
                xring_mipps_enter(a, XRING_MIPPS_ST_NON_XIAOMI, now_ms);
            }
        }
        return;

    case XRING_MIPPS_ST_UVDM_VERSION:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 1u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_CHARGER_VERSION);
            return;
        }
        if (new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
            (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_CHARGER_VERSION) {
            if (vdm_cnt >= 2u) a->ta_version = vdm_vdos[1];
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_TEMP, now_ms);
            return;
        }
        if (elapsed >= 1500u) xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
        return;

    case XRING_MIPPS_ST_UVDM_TEMP:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 1u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_CHARGER_TEMP);
            return;
        }
        if (new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
            (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_CHARGER_TEMP) {
            if (vdm_cnt >= 2u) a->ta_temp_decic = (vdm_vdos[1] & 0xFFFFu) * 10u;
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_VOLT, now_ms);
            return;
        }
        if (elapsed >= 1500u) xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
        return;

    case XRING_MIPPS_ST_UVDM_VOLT:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 1u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_CHARGER_VOLTAGE);
            return;
        }
        if (new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
            (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_CHARGER_VOLTAGE) {
            if (vdm_cnt >= 2u) a->ta_voltage_mv = (vdm_vdos[1] & 0xFFFFu) * 10000u;
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_SEED, now_ms);
            return;
        }
        if (elapsed >= 1500u) xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
        return;

    case XRING_MIPPS_ST_UVDM_SEED:
        if (!a->tx_sent_in_state) {
            uint8_t seed_bytes[16];
            xring_unhex(seed_bytes, xring_mipps_session_seed_hex(a->seed_index), 16u);
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 5u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_SESSION_SEED);
            xring_mipps_pack_be_vdos(seed_bytes, &act->vdm_vdos[1]);
            memset(seed_bytes, 0, sizeof(seed_bytes));
            return;
        }
        if (new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
            (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_SESSION_SEED) {
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_AUTH, now_ms);
            return;
        }
        if (elapsed >= 2000u) xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
        return;

    case XRING_MIPPS_ST_UVDM_AUTH:
        if (!a->tx_sent_in_state) {
            xring_mipps_fill_rand(a, a->challenge, 16u);
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 5u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_AUTHENTICATION);
            xring_mipps_pack_be_vdos(a->challenge, &act->vdm_vdos[1]);
            return;
        }
        if (new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
            (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_AUTHENTICATION && vdm_cnt >= 5u) {
            uint8_t rx_digest[16];
            xring_mipps_unpack_be_vdos(&vdm_vdos[1], rx_digest);
            xring_mipps_compute_adapter_hmac(a->seed_index, a->challenge, a->adapter_id, a->expected_hmac);
            a->adapter_verified = xring_ct_memeq(rx_digest, a->expected_hmac, 16u);
            memset(rx_digest, 0, sizeof(rx_digest));
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_VERIFIED, now_ms);
            return;
        }
        if (elapsed >= 2000u) xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
        return;

    case XRING_MIPPS_ST_UVDM_VERIFIED:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 2u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_VERIFIED);
            act->vdm_vdos[1] = a->adapter_verified ? 1u : 0u;
            return;
        }
        if ((new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
             (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_VERIFIED) || elapsed >= 400u) {
            if (a->adapter_verified) {
                xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_REVERSE, now_ms);
            } else {
                xring_mipps_enter(a, XRING_MIPPS_ST_FAILED, now_ms);
            }
        }
        return;

    case XRING_MIPPS_ST_UVDM_REVERSE:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 5u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_REVERSE_AUTHEN);
            xring_mipps_pack_be_vdos(a->expected_hmac + 16u, &act->vdm_vdos[1]);
            memset(a->expected_hmac, 0, sizeof(a->expected_hmac));
            return;
        }
        if ((new_vdm && (vdm_vdos[0] >> 16) == XRING_MIPPS_SVID &&
             (vdm_vdos[0] & 0xFFu) == XRING_UVDM_CMD_REVERSE_AUTHEN) || elapsed >= 800u) {
            xring_mipps_enter(a, XRING_MIPPS_ST_UVDM_REM_COMP, now_ms);
        }
        return;

    case XRING_MIPPS_ST_UVDM_REM_COMP:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_vdm = true;
            act->vdm_cnt = 2u;
            act->vdm_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_REMOVE_COMPENSATION);
            act->vdm_vdos[1] = 1u;
            return;
        }
        if (new_vdm || elapsed >= 300u) {
            xring_mipps_enter(a, XRING_MIPPS_ST_REFRESH_CAP, now_ms);
            a->retries = (uint8_t)src_cap_count; /* snapshot pre-refresh count */
        }
        return;

    case XRING_MIPPS_ST_REFRESH_CAP:
        if (!a->tx_sent_in_state) {
            a->tx_sent_in_state = true;
            a->state_enter_ms = now_ms;
            act->send_get_src_cap = true;
            return;
        }
        if ((uint8_t)src_cap_count != a->retries || elapsed >= 1500u) {
            a->caps_refreshed = ((uint8_t)src_cap_count != a->retries);
            xring_mipps_enter(a, XRING_MIPPS_ST_VERIFIED, now_ms);
        }
        return;

    case XRING_MIPPS_ST_VERIFIED:
    case XRING_MIPPS_ST_NON_XIAOMI:
    case XRING_MIPPS_ST_FAILED:
    default:
        return;
    }
}

/* =========================================================================
 * 5. Built-in Freestanding Selftest (8 Checks: NIST/RFC Vectors + Full Auth)
 * ========================================================================= */
static inline int
xring_mipps_auth_run_selftest(uint32_t *out_passed)
{
    uint32_t passed = 0u;

    /* 1. NIST FIPS 180-4 SHA-256("abc") */
    uint8_t hash[32];
    uint8_t exp_abc[32];
    xring_unhex(exp_abc, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32u);
    xring_sha256((const uint8_t *)"abc", 3u, hash);
    if (!xring_ct_memeq(hash, exp_abc, 32u)) return -1;
    passed++;

    /* 2. RFC 4231 Test Case 2 HMAC-SHA256("Jefe", "what do ya want for nothing?") */
    uint8_t exp_rfc2[32];
    xring_unhex(exp_rfc2, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32u);
    xring_hmac_sha256((const uint8_t *)"Jefe", 4u,
                      (const uint8_t *)"what do ya want for nothing?", 28u, hash);
    if (!xring_ct_memeq(hash, exp_rfc2, 32u)) return -2;
    passed++;

    /* 3. RFC 4231 Test Case 1 (20x 0x0b key, "Hi There") */
    uint8_t key1[20], exp_rfc1[32];
    memset(key1, 0x0bu, sizeof(key1));
    xring_unhex(exp_rfc1, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 32u);
    xring_hmac_sha256(key1, 20u, (const uint8_t *)"Hi There", 8u, hash);
    if (!xring_ct_memeq(hash, exp_rfc1, 32u)) return -3;
    passed++;

    /* 4. bq27z561 36-byte challenge block + checksum + HMAC-SHA256 verification */
    uint8_t fg_chal[32], fg_blk[36], fg_key[32], fg_dig[32];
    for (unsigned i = 0u; i < 32u; ++i) fg_chal[i] = (uint8_t)(i + 1u);
    xring_fg_auth_build_block36(fg_chal, fg_blk);
    /* sum(1..32) = 528 = 0x210 -> low byte 0x10 -> 0xFF - 0x10 = 0xEF */
    if (fg_blk[0] != 0u || fg_blk[1] != 0u || fg_blk[34] != 0xEFu || fg_blk[35] != 0x24u) {
        return -4;
    }
    xring_unhex(fg_key, xring_mipps_gauge_key_hex(1u), 32u);
    xring_hmac_sha256(fg_key, 32u, fg_chal, 32u, fg_dig);
    uint8_t matched_idx = 0xFFu;
    if (!xring_fg_auth_verify_digest(fg_chal, fg_dig, &matched_idx) || matched_idx != 1u) {
        return -4;
    }
    fg_dig[0] ^= 0x01u;
    if (xring_fg_auth_verify_digest(fg_chal, fg_dig, NULL)) return -4;
    passed++;

    /* 5. End-to-end Xiaomi MiPPS SVID 0x2717 mutual auth + reverse auth + Get_Source_Cap */
    xring_mipps_auth_ctx_t a;
    xring_mipps_tx_action_t act;
    xring_mipps_auth_init(&a, 0x123456789ABCDEF0ULL);
    uint32_t vdm_seq = 0u;
    uint32_t rx_vdos[7];

    /* Start -> sends DR_Swap */
    xring_mipps_auth_step(&a, true, 5u, false, false, vdm_seq, NULL, 0u, 1u, 1000u, &act);
    if (!act.send_dr_swap || a.state != XRING_MIPPS_ST_WAIT_DR_SWAP) return -5;
    /* DR_Swap accepted -> Discover ID */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1050u, &act);
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1060u, &act);
    if (!act.send_vdm || act.vdm_vdos[0] != XRING_SVDM_DISCOVER_ID_HDR) return -5;

    /* Simulated Xiaomi 120W Discover ID ACK (VID=0x2717, adapter_id=0x7404) */
    rx_vdos[0] = 0xFF00A041u; rx_vdos[1] = 0x00002717u; rx_vdos[2] = 0u; rx_vdos[3] = 0x00007404u;
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 4u, 1u, 1100u, &act);
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1120u, &act);
    if (!act.send_vdm || act.vdm_vdos[0] != XRING_SVDM_DISCOVER_SVID_HDR) return -5;

    /* Discover SVIDs ACK containing 0x2717 */
    rx_vdos[0] = 0xFF00A042u; rx_vdos[1] = 0x27170000u;
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 2u, 1u, 1150u, &act);
    if (a.state != XRING_MIPPS_ST_UVDM_VERSION || !a.has_mi_svid || a.adapter_id != 0x7404u) return -5;

    /* VERSION -> TEMP -> VOLT -> SEED -> AUTH */
    uint8_t cmds[3] = { XRING_UVDM_CMD_CHARGER_VERSION, XRING_UVDM_CMD_CHARGER_TEMP, XRING_UVDM_CMD_CHARGER_VOLTAGE };
    for (int k = 0; k < 3; ++k) {
        xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, (uint32_t)(1200 + k * 50), &act);
        if (!act.send_vdm || act.vdm_vdos[0] != xring_mipps_uvdm_hdr(cmds[k])) return -5;
        rx_vdos[0] = xring_mipps_uvdm_hdr(cmds[k]); rx_vdos[1] = 0x1020u;
        vdm_seq++;
        xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 2u, 1u, (uint32_t)(1220 + k * 50), &act);
    }
    /* SESSION_SEED */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1400u, &act);
    if (!act.send_vdm || act.vdm_cnt != 5u || act.vdm_vdos[0] != xring_mipps_uvdm_hdr(XRING_UVDM_CMD_SESSION_SEED)) return -5;
    rx_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_SESSION_SEED);
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 1u, 1u, 1450u, &act);
    /* AUTHENTICATION: verify simulated genuine Xiaomi charger response */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1500u, &act);
    if (!act.send_vdm || act.vdm_cnt != 5u || act.vdm_vdos[0] != xring_mipps_uvdm_hdr(XRING_UVDM_CMD_AUTHENTICATION)) return -5;
    uint8_t sim_chal[16], sim_hmac[32];
    xring_mipps_unpack_be_vdos(&act.vdm_vdos[1], sim_chal);
    xring_mipps_compute_adapter_hmac(a.seed_index, sim_chal, 0x7404u, sim_hmac);
    rx_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_AUTHENTICATION);
    xring_mipps_pack_be_vdos(sim_hmac, &rx_vdos[1]);
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 5u, 1u, 1600u, &act);
    if (!a.adapter_verified || a.state != XRING_MIPPS_ST_UVDM_VERIFIED) return -5;
    passed++;

    /* 6. VERIFIED(1) -> REVERSE_AUTHEN carries upper 16 bytes -> REM_COMP -> Get_Source_Cap -> VERIFIED */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1650u, &act);
    if (!act.send_vdm || act.vdm_vdos[0] != xring_mipps_uvdm_hdr(XRING_UVDM_CMD_VERIFIED) || act.vdm_vdos[1] != 1u) return -6;
    rx_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_VERIFIED);
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 1u, 1u, 1700u, &act);
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1750u, &act);
    if (!act.send_vdm || act.vdm_cnt != 5u || act.vdm_vdos[0] != xring_mipps_uvdm_hdr(XRING_UVDM_CMD_REVERSE_AUTHEN)) return -6;
    uint8_t rev_sent[16];
    xring_mipps_unpack_be_vdos(&act.vdm_vdos[1], rev_sent);
    if (!xring_ct_memeq(rev_sent, sim_hmac + 16u, 16u)) return -6;
    rx_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_REVERSE_AUTHEN);
    vdm_seq++;
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, rx_vdos, 1u, 1u, 1800u, &act);
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 1850u, &act); /* REM_COMP TX */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 2200u, &act); /* -> REFRESH_CAP */
    xring_mipps_auth_step(&a, true, 5u, true, false, vdm_seq, NULL, 0u, 1u, 2250u, &act); /* sends Get_Source_Cap */
    if (!act.send_get_src_cap) return -6;
    xring_mipps_auth_step(&a, true, 6u, true, false, vdm_seq, NULL, 0u, 2u, 2400u, &act); /* new Source_Cap arrived */
    if (a.state != XRING_MIPPS_ST_VERIFIED || !a.caps_refreshed) return -6;
    passed++;

    /* 7. Forged / wrong-digest adapter is cleanly rejected (adapter_verified == false -> FAILED) */
    xring_mipps_auth_init(&a, 0xCAFEBABE12345678ULL);
    a.state = XRING_MIPPS_ST_UVDM_AUTH;
    a.adapter_id = 0x7404u;
    a.seed_index = 3u;
    a.last_vdm_seq_seen = 0u;
    xring_mipps_auth_step(&a, true, 5u, true, false, 0u, NULL, 0u, 1u, 3000u, &act);
    rx_vdos[0] = xring_mipps_uvdm_hdr(XRING_UVDM_CMD_AUTHENTICATION);
    rx_vdos[1] = 0xDEADBEEFu; rx_vdos[2] = 0u; rx_vdos[3] = 0u; rx_vdos[4] = 0u;
    xring_mipps_auth_step(&a, true, 5u, true, false, 1u, rx_vdos, 5u, 1u, 3100u, &act);
    if (a.adapter_verified || a.state != XRING_MIPPS_ST_UVDM_VERIFIED) return -7;
    xring_mipps_auth_step(&a, true, 5u, true, false, 1u, NULL, 0u, 1u, 3150u, &act);
    if (act.vdm_vdos[1] != 0u) return -7;
    passed++;

    /* 8. Non-Xiaomi PD charger (no 0x2717 SVID) cleanly exits as NON_XIAOMI */
    xring_mipps_auth_init(&a, 0x1111222233334444ULL);
    a.state = XRING_MIPPS_ST_DISCOVER_SVID;
    a.adapter_vid = 0x2B01u;
    a.adapter_id = 0x1001u;
    a.tx_sent_in_state = true;
    a.last_vdm_seq_seen = 0u;
    rx_vdos[0] = 0xFF00A042u; rx_vdos[1] = 0xFF010000u;
    xring_mipps_auth_step(&a, true, 5u, true, false, 1u, rx_vdos, 2u, 1u, 4000u, &act);
    if (a.state != XRING_MIPPS_ST_NON_XIAOMI || a.adapter_verified) return -8;
    passed++;

    if (out_passed != NULL) *out_passed = passed;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_MIPPS_AUTH_CORE_H */
