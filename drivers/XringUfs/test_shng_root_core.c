/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ShngRootCore.h"

/* Minimal standalone SHA-256 (FIPS 180-4) for host unit tests */
static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void test_sha256_block(uint32_t h[8], const uint8_t b[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
    }
    h[0] += a; h[1] += bb; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static int host_sha256(const void *data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off + 64u <= len) {
        test_sha256_block(h, p + off);
        off += 64u;
    }
    uint8_t pad[128];
    memset(pad, 0, sizeof(pad));
    size_t rem = len - off;
    if (rem) memcpy(pad, p + off, rem);
    pad[rem] = 0x80u;
    size_t pad_len = (rem < 56u) ? 64u : 128u;
    uint64_t bits = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) pad[pad_len - 1 - i] = (uint8_t)(bits >> (i * 8));
    for (size_t i = 0; i < pad_len; i += 64u) test_sha256_block(h, pad + i);
    for (int i = 0; i < 8; i++) {
        out[i * 4 + 0] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(h[i]);
    }
    return 0;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v); p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v); put_le32(p + 4, (uint32_t)(v >> 32));
}

static void set_gpt_entry(uint8_t *ent, const char *ascii_name, uint64_t first_lba, uint64_t last_lba)
{
    memset(ent, 0, 128);
    ent[0] = 0xa2; ent[1] = 0xa0; ent[2] = 0xd0; ent[3] = 0xeb; /* non-zero type GUID */
    ent[16] = 0x11; /* non-zero part GUID */
    put_le64(ent + 32, first_lba);
    put_le64(ent + 40, last_lba);
    for (size_t i = 0; ascii_name[i] && i < 35; i++) {
        ent[56 + i * 2] = (uint8_t)ascii_name[i];
        ent[56 + i * 2 + 1] = 0;
    }
}

static void build_violin_d1_gpt(uint8_t hdr[4096], uint8_t entries[128 * 80], uint64_t userdata_last_lba)
{
    memset(hdr, 0, 4096);
    memset(entries, 0, 128 * 80);
    set_gpt_entry(entries + 0 * 128, "bl2_a", 8ULL, 1031ULL);
    set_gpt_entry(entries + 16 * 128, "boot_a", 52104ULL, 76679ULL);
    set_gpt_entry(entries + 79 * 128, "userdata", 3138056ULL, userdata_last_lba);

    memcpy(hdr, "EFI PART", 8);
    put_le32(hdr + 8, 0x00010000u);
    put_le32(hdr + 12, 92u);
    put_le64(hdr + 24, 1ULL);
    put_le64(hdr + 32, 129089535ULL);
    put_le64(hdr + 40, 8ULL);
    put_le64(hdr + 48, 129089527ULL);
    put_le64(hdr + 72, 2ULL);
    put_le32(hdr + 80, 80u);
    put_le32(hdr + 84, 128u);
    put_le32(hdr + 88, shng_crc32(entries, 128u * 80u));
    put_le32(hdr + 16, shng_crc32(hdr, 92u));
}

static void build_valid_manifest(uint8_t m[4096], uint64_t os_sz, uint64_t sys_sz, uint64_t osv_sz, uint64_t sysv_sz)
{
    memset(m, 0, 4096);
    uint64_t off_os = 0x100000ULL;
    uint64_t off_sys = off_os + ((os_sz + 0xFFFFFULL) & ~0xFFFFFULL);
    uint64_t off_osv = off_sys + ((sys_sz + 0xFFFFFULL) & ~0xFFFFFULL);
    uint64_t off_sysv = off_osv + ((osv_sz + 0xFFFFFULL) & ~0xFFFFFULL);
    uint64_t total = off_sysv + ((sysv_sz + 0xFFFFFULL) & ~0xFFFFFULL);

    memcpy(m, "SHNGROOT", 8);
    put_le32(m + 8, 2u);
    put_le32(m + 12, 4u);
    put_le64(m + 16, total);

    const char *names[4] = {"OS", "SystemOS", "OS.vroot", "SystemOS.vroot"};
    uint64_t offs[4] = {off_os, off_sys, off_osv, off_sysv};
    uint64_t szs[4] = {os_sz, sys_sz, osv_sz, sysv_sz};
    uint32_t blks[4] = {512u, 512u, 4096u, 4096u};
    uint32_t flgs[4] = {SHNG_FLAG_WINDOW_RO, SHNG_FLAG_WINDOW_RO, SHNG_FLAG_OBJECT_RO, SHNG_FLAG_OBJECT_RO};

    for (int i = 0; i < 4; i++) {
        uint8_t *e = m + 24 + i * 128;
        memcpy(e, names[i], strlen(names[i]));
        put_le64(e + 32, offs[i]);
        put_le64(e + 40, szs[i]);
        put_le32(e + 48, blks[i]);
        put_le32(e + 52, flgs[i]);
        e[56] = (uint8_t)(0xA0 + i);
    }
    host_sha256(m, 4064u, m + 4064u);
}

static void suite1_gpt_d1_128g_tail(void)
{
    uint8_t hdr[4096], entries[128 * 80];
    build_violin_d1_gpt(hdr, entries, 95535095ULL); /* 128 GiB exact tail */

    ShngTailRegion tail;
    ShngStatus st = shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail);
    assert(st == SHNG_OK);
    assert(tail.num_entries == 80u);
    assert(tail.userdata_first_lba == 3138056ULL);
    assert(tail.userdata_last_lba == 95535095ULL);
    assert(tail.tail_first_lba == 95535096ULL);
    assert(tail.tail_last_lba == 129089527ULL);
    assert(tail.tail_lbas == 33554432ULL); /* 128 GiB / 4096 */
    assert(tail.tail_bytes == (128ULL << 30));
    printf("PASS suite1_gpt_d1_128g_tail\n");
}

static void suite2_gpt_negative_and_overlap(void)
{
    uint8_t hdr[4096], entries[128 * 80];
    ShngTailRegion tail;

    /* 1. Unshrunk stock GPT -> 0 tail LBAs -> must refuse */
    build_violin_d1_gpt(hdr, entries, 129089527ULL);
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_ERR_NO_TAIL);

    /* 2. Corrupted header CRC -> must refuse */
    build_violin_d1_gpt(hdr, entries, 95535095ULL);
    hdr[40] ^= 1u;
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_ERR_GPT_CRC);

    /* 3. Corrupted entries CRC -> must refuse */
    build_violin_d1_gpt(hdr, entries, 95535095ULL);
    entries[0] ^= 1u;
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_ERR_GPT_CRC);

    /* 4. Another partition overlapping tail -> must refuse */
    build_violin_d1_gpt(hdr, entries, 95535095ULL);
    set_gpt_entry(entries + 78 * 128, "rogue", 95535096ULL, 95536000ULL);
    put_le32(hdr + 88, shng_crc32(entries, sizeof(entries)));
    put_le32(hdr + 16, 0u);
    put_le32(hdr + 16, shng_crc32(hdr, 92u));
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_ERR_OVERLAP);
    printf("PASS suite2_gpt_negative_and_overlap\n");
}

static void suite3_manifest_v2_valid(void)
{
    uint8_t m[4096];
    build_valid_manifest(m, 9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL);

    ShngManifest man;
    ShngStatus st = shng_parse_manifest(m, 128ULL << 30, host_sha256, &man);
    assert(st == SHNG_OK);
    assert(man.version == 2u);
    assert(man.count == 4u);
    const ShngEntry *e_os = shng_find_entry(&man, "OS", SHNG_FLAG_WINDOW_RO);
    const ShngEntry *e_sys = shng_find_entry(&man, "SystemOS", SHNG_FLAG_WINDOW_RO);
    const ShngEntry *e_osv = shng_find_entry(&man, "OS.vroot", SHNG_FLAG_OBJECT_RO);
    const ShngEntry *e_sysv = shng_find_entry(&man, "SystemOS.vroot", SHNG_FLAG_OBJECT_RO);
    assert(e_os && e_os->size == 9613344768ULL && e_os->offset == 0x100000ULL);
    assert(e_sys && e_sys->size == 6016729088ULL);
    assert(e_osv && e_osv->size == 75104800ULL);
    assert(e_sysv && e_sysv->size == 47006240ULL);
    assert(shng_find_entry(&man, "OS", SHNG_FLAG_OBJECT_RO) == NULL);
    printf("PASS suite3_manifest_v2_valid\n");
}

static void suite4_manifest_tamper_and_bounds(void)
{
    uint8_t m[4096];
    ShngManifest man;

    /* 1. 1-byte tamper in header -> SHA-256 reject */
    build_valid_manifest(m, 9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL);
    m[100] ^= 0x01u;
    assert(shng_parse_manifest(m, 128ULL << 30, host_sha256, &man) == SHNG_ERR_MANIFEST_HASH);

    /* 2. Image larger than tail_bytes -> reject */
    build_valid_manifest(m, 9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL);
    assert(shng_parse_manifest(m, 8ULL << 30, host_sha256, &man) == SHNG_ERR_BOUNDS);

    /* 3. Bad magic -> reject */
    build_valid_manifest(m, 4096ULL, 4096ULL, 4096ULL, 4096ULL);
    m[0] = 'X';
    host_sha256(m, 4064u, m + 4064u);
    assert(shng_parse_manifest(m, 128ULL << 30, host_sha256, &man) == SHNG_ERR_MAGIC);
    printf("PASS suite4_manifest_tamper_and_bounds\n");
}

static void suite5_write_guardrail_protects_android(void)
{
    uint8_t hdr[4096], entries[128 * 80], m[4096];
    build_violin_d1_gpt(hdr, entries, 95535095ULL);
    build_valid_manifest(m, 9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(m, tail.tail_bytes, host_sha256, &man) == SHNG_OK);

    ShngWriteGuard g;
    /* 4 MiB guard (1024 LBAs) + 1 GiB log reserve (262144 LBAs) */
    assert(shng_compute_write_guard(&tail, &man, 1024ULL, 262144ULL, &g) == SHNG_OK);
    assert(g.write_min_lba > tail.userdata_last_lba);
    assert(g.write_min_lba == tail.tail_first_lba + (man.image_bytes / 4096ULL) + 1024ULL);
    assert(g.write_max_lba == tail.tail_last_lba - 262144ULL);

    /* Reject Android boot_a, Android userdata, SHNGROOT, guard zone, log reserve, backup GPT */
    assert(!shng_write_allowed(&g, 0ULL, 1ULL));
    assert(!shng_write_allowed(&g, 52104ULL, 1ULL));
    assert(!shng_write_allowed(&g, tail.userdata_last_lba, 1ULL));
    assert(!shng_write_allowed(&g, tail.tail_first_lba, 1ULL));
    assert(!shng_write_allowed(&g, g.write_min_lba - 1ULL, 2ULL));
    assert(!shng_write_allowed(&g, g.write_max_lba, 2ULL));
    assert(!shng_write_allowed(&g, 129089528ULL, 1ULL));
    /* Allow strictly inside writable SHNGDATA zone */
    assert(shng_write_allowed(&g, g.write_min_lba, 16ULL));
    assert(shng_write_allowed(&g, g.write_max_lba - 15ULL, 16ULL));
    printf("PASS suite5_write_guardrail_protects_android\n");
}

static void suite6_window_lba_translation(void)
{
    uint8_t hdr[4096], entries[128 * 80], m[4096];
    build_violin_d1_gpt(hdr, entries, 95535095ULL);
    build_valid_manifest(m, 9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(hdr, entries, sizeof(entries), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(m, tail.tail_bytes, host_sha256, &man) == SHNG_OK);
    const ShngEntry *e_os = shng_find_entry(&man, "OS", SHNG_FLAG_WINDOW_RO);
    assert(e_os != NULL);

    uint64_t ufs_lba = 0;
    uint32_t off_in_lba = 0;
    /* Sector 0 -> tail_first_lba + (0x100000 / 4096) = 95535096 + 256 */
    assert(shng_window_sector_to_ufs_lba(&tail, e_os, 0ULL, &ufs_lba, &off_in_lba) == SHNG_OK);
    assert(ufs_lba == 95535096ULL + 256ULL && off_in_lba == 0u);
    /* Sector 3 -> same 4 KiB LBA, byte offset 1536 */
    assert(shng_window_sector_to_ufs_lba(&tail, e_os, 3ULL, &ufs_lba, &off_in_lba) == SHNG_OK);
    assert(ufs_lba == 95535096ULL + 256ULL && off_in_lba == 1536u);
    /* Out-of-bounds sector -> reject */
    assert(shng_window_sector_to_ufs_lba(&tail, e_os, e_os->size / 512ULL, &ufs_lba, &off_in_lba) == SHNG_ERR_BOUNDS);
    printf("PASS suite6_window_lba_translation\n");
}

int main(void)
{
    suite1_gpt_d1_128g_tail();
    suite2_gpt_negative_and_overlap();
    suite3_manifest_v2_valid();
    suite4_manifest_tamper_and_bounds();
    suite5_write_guardrail_protects_android();
    suite6_window_lba_translation();
    printf("test_shng_root_core: ALL 6 SUITES PASSED\n");
    return 0;
}
