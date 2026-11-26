/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host ASan/UBSan TDD suite for ShngDataCore.h — Dual-Boot D1 persistent SHNGDATA
 * window validation, Backup GPT verification, fenced SCSI WRITE(10) / SYNC CACHE(10)
 * CDB generation, GPT+SHNGROOT integrity checks, and end-to-end PersistOverlay
 * cold-boot + warm-resume round-trip over a simulated UFS LUN 2.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ShngDataCore.h"
#include "PersistOverlay.h"

/* Minimal standalone FIPS 180-4 SHA-256 for host tests */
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

static void sha256_block(uint32_t h[8], const uint8_t b[64])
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
        sha256_block(h, p + off);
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
    for (size_t i = 0; i < pad_len; i += 64u) sha256_block(h, pad + i);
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
    ent[0] = 0xa2; ent[1] = 0xa0; ent[2] = 0xd0; ent[3] = 0xeb;
    ent[16] = 0x11;
    put_le64(ent + 32, first_lba);
    put_le64(ent + 40, last_lba);
    for (size_t i = 0; ascii_name[i] && i < 35; i++) {
        ent[56 + i * 2] = (uint8_t)ascii_name[i];
        ent[56 + i * 2 + 1] = 0;
    }
}

static void build_violin_d1_gpts(
    uint8_t pri_hdr[4096],
    uint8_t entries[128 * 80],
    uint8_t bak_hdr[4096],
    uint64_t userdata_last_lba)
{
    memset(pri_hdr, 0, 4096);
    memset(entries, 0, 128 * 80);
    memset(bak_hdr, 0, 4096);
    set_gpt_entry(entries + 0 * 128, "bl2_a", 8ULL, 1031ULL);
    set_gpt_entry(entries + 16 * 128, "boot_a", 52104ULL, 76679ULL);
    set_gpt_entry(entries + 79 * 128, "userdata", 3138056ULL, userdata_last_lba);
    uint32_t ent_crc = shng_crc32(entries, 128u * 80u);

    memcpy(pri_hdr, "EFI PART", 8);
    put_le32(pri_hdr + 8, 0x00010000u);
    put_le32(pri_hdr + 12, 92u);
    put_le64(pri_hdr + 24, 1ULL);
    put_le64(pri_hdr + 32, 129089535ULL);
    put_le64(pri_hdr + 40, 8ULL);
    put_le64(pri_hdr + 48, 129089527ULL);
    put_le64(pri_hdr + 72, 2ULL);
    put_le32(pri_hdr + 80, 80u);
    put_le32(pri_hdr + 84, 128u);
    put_le32(pri_hdr + 88, ent_crc);
    put_le32(pri_hdr + 16, shng_crc32(pri_hdr, 92u));

    memcpy(bak_hdr, "EFI PART", 8);
    put_le32(bak_hdr + 8, 0x00010000u);
    put_le32(bak_hdr + 12, 92u);
    put_le64(bak_hdr + 24, 129089535ULL);
    put_le64(bak_hdr + 32, 1ULL);
    put_le64(bak_hdr + 40, 8ULL);
    put_le64(bak_hdr + 48, 129089527ULL);
    put_le64(bak_hdr + 72, 129089532ULL);
    put_le32(bak_hdr + 80, 80u);
    put_le32(bak_hdr + 84, 128u);
    put_le32(bak_hdr + 88, ent_crc);
    put_le32(bak_hdr + 16, shng_crc32(bak_hdr, 92u));
}

static void build_violin_shngroot(uint8_t m[4096])
{
    /* Exact violin Stage-7N SHNGROOT v2 geometry: image_bytes = 15,753,805,824 (3,846,144 LBAs) */
    memset(m, 0, 4096);
    memcpy(m, "SHNGROOT", 8);
    put_le32(m + 8, 2u);
    put_le32(m + 12, 4u);
    put_le64(m + 16, 15753805824ULL);

    const char *names[4] = {"OS", "SystemOS", "OS.vroot", "SystemOS.vroot"};
    uint64_t offs[4] = {1048576ULL, 9614393344ULL, 15631122432ULL, 15706619904ULL};
    uint64_t szs[4]  = {9613344768ULL, 6016729088ULL, 75104800ULL, 47006240ULL};
    uint32_t blks[4] = {512u, 512u, 4096u, 4096u};
    uint32_t flgs[4] = {SHNG_FLAG_WINDOW_RO, SHNG_FLAG_WINDOW_RO, SHNG_FLAG_OBJECT_RO, SHNG_FLAG_OBJECT_RO};
    for (int i = 0; i < 4; i++) {
        uint8_t *e = m + 24 + i * 128;
        memcpy(e, names[i], strlen(names[i]));
        put_le64(e + 32, offs[i]);
        put_le64(e + 40, szs[i]);
        put_le32(e + 48, blks[i]);
        put_le32(e + 52, flgs[i]);
        e[56] = (uint8_t)(0xB0 + i);
    }
    host_sha256(m, 4064u, m + 4064u);
}

static void suite1_backup_gpt_and_exact_violin_geometry(void)
{
    uint8_t pri[4096], ent[128 * 80], bak[4096], man_raw[4096];
    build_violin_d1_gpts(pri, ent, bak, 95535095ULL);
    build_violin_shngroot(man_raw);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(pri, ent, sizeof(ent), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(man_raw, tail.tail_bytes, host_sha256, &man) == SHNG_OK);
    assert(shng_verify_backup_gpt(bak, pri, 129089535ULL) == SHNG_OK);

    /* Backup GPT tamper checks */
    uint8_t bak_bad[4096];
    memcpy(bak_bad, bak, 4096);
    bak_bad[24] ^= 1u; /* my_lba corrupt -> CRC fail */
    assert(shng_verify_backup_gpt(bak_bad, pri, 129089535ULL) == SHNG_ERR_GPT_CRC);

    memcpy(bak_bad, bak, 4096);
    put_le32(bak_bad + 88, 0x12345678u); /* entries CRC mismatch with valid header CRC */
    put_le32(bak_bad + 16, 0u);
    put_le32(bak_bad + 16, shng_crc32(bak_bad, 92u));
    assert(shng_verify_backup_gpt(bak_bad, pri, 129089535ULL) == SHNG_ERR_GPT_CRC);

    /* Open exact 16 GiB Data PersistOverlay window (4,194,304 pages -> 4,194,433 blocks) */
    uint64_t req_blocks = persist::windowBlocks(4194304ULL);
    assert(req_blocks == 4194433ULL);
    ShngDataWindow win;
    assert(shng_data_open(&tail, &man, req_blocks, false, &win) == SHNG_OK);
    assert(win.open && !win.read_only);
    assert(win.first_lba == 99382264ULL);
    assert(win.blocks == 4194433ULL);
    assert(win.last_lba == 103576696ULL);
    assert(win.guard.userdata_last_lba == 95535095ULL);
    assert(win.guard.write_min_lba == 99382264ULL);
    assert(win.guard.write_max_lba == 128827383ULL);

    /* Oversized request exceeding 112.32 GiB available must fail */
    ShngDataWindow big_win;
    assert(shng_data_open(&tail, &man, 30000000ULL, false, &big_win) == SHNG_ERR_BOUNDS);
    assert(shng_data_open(&tail, &man, 0ULL, false, &big_win) == SHNG_ERR_ARG);
    printf("PASS suite1_backup_gpt_and_exact_violin_geometry\n");
}

static void suite2_translate_and_abuse_boundaries(void)
{
    uint8_t pri[4096], ent[128 * 80], bak[4096], man_raw[4096];
    build_violin_d1_gpts(pri, ent, bak, 95535095ULL);
    build_violin_shngroot(man_raw);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(pri, ent, sizeof(ent), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(man_raw, tail.tail_bytes, host_sha256, &man) == SHNG_OK);

    ShngDataWindow rw_win, ro_win;
    uint64_t req = persist::windowBlocks(4194304ULL);
    assert(shng_data_open(&tail, &man, req, false, &rw_win) == SHNG_OK);
    assert(shng_data_open(&tail, &man, req, true, &ro_win) == SHNG_OK);

    uint64_t lba = 0;
    /* Valid reads & writes at start, middle, and exact end */
    assert(shng_data_translate(&rw_win, 0ULL, 1u, true, &lba) == SHNG_OK && lba == 99382264ULL);
    assert(shng_data_translate(&rw_win, 1ULL, 128u, true, &lba) == SHNG_OK && lba == 99382265ULL);
    assert(shng_data_translate(&rw_win, req - 1ULL, 1u, true, &lba) == SHNG_OK && lba == 103576696ULL);

    /* Read-only window allows reads, refuses EVERY write */
    assert(shng_data_translate(&ro_win, 0ULL, 1u, false, &lba) == SHNG_OK && lba == 99382264ULL);
    assert(shng_data_translate(&ro_win, 0ULL, 1u, true, &lba) == SHNG_ERR_RO);

    /* Overflow, zero count, and past-end rejections */
    assert(shng_data_translate(&rw_win, 0ULL, 0u, true, &lba) == SHNG_ERR_ARG);
    assert(shng_data_translate(&rw_win, req, 1u, true, &lba) == SHNG_ERR_BOUNDS);
    assert(shng_data_translate(&rw_win, req - 1ULL, 2u, true, &lba) == SHNG_ERR_BOUNDS);
    assert(shng_data_translate(&rw_win, UINT64_MAX, 1u, true, &lba) == SHNG_ERR_BOUNDS);
    assert(shng_data_translate(&rw_win, UINT64_MAX - 5ULL, 16u, true, &lba) == SHNG_ERR_BOUNDS);
    printf("PASS suite2_translate_and_abuse_boundaries\n");
}

static void suite3_scsi_write10_and_sync_cdb_fence(void)
{
    uint8_t pri[4096], ent[128 * 80], bak[4096], man_raw[4096];
    build_violin_d1_gpts(pri, ent, bak, 95535095ULL);
    build_violin_shngroot(man_raw);

    ShngTailRegion tail;
    ShngManifest man;
    ShngWriteGuard fence;
    assert(shng_parse_gpt_tail(pri, ent, sizeof(ent), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(man_raw, tail.tail_bytes, host_sha256, &man) == SHNG_OK);
    assert(shng_compute_write_guard(&tail, &man, SHNG_DATA_GUARD_LBAS, SHNG_DATA_LOG_RESERVE_LBAS, &fence) == SHNG_OK);

    uint8_t cdb[10];
    /* Valid FUA WRITE(10) at exact write_min_lba */
    assert(shng_build_scsi_write10_cdb(&fence, 99382264ULL, 64u, true, cdb) == SHNG_OK);
    assert(cdb[0] == 0x2Au);
    assert(cdb[1] == 0x08u); /* FUA bit 3 */
    uint32_t enc_lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) | ((uint32_t)cdb[4] << 8) | cdb[5];
    uint16_t enc_cnt = ((uint16_t)cdb[7] << 8) | cdb[8];
    assert(enc_lba == 99382264u);
    assert(enc_cnt == 64u);

    /* Valid cached WRITE(10) (FUA=0) */
    assert(shng_build_scsi_write10_cdb(&fence, 103576696ULL, 1u, false, cdb) == SHNG_OK);
    assert(cdb[0] == 0x2Au && cdb[1] == 0x00u);

    /* Reject EVERY forbidden zone at SCSI CDB layer */
    assert(shng_build_scsi_write10_cdb(&fence, 0ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);          /* PMBR */
    assert(shng_build_scsi_write10_cdb(&fence, 1ULL, 5u, true, cdb) == SHNG_ERR_BOUNDS);          /* Primary GPT */
    assert(shng_build_scsi_write10_cdb(&fence, 52104ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);      /* boot_a */
    assert(shng_build_scsi_write10_cdb(&fence, 95535095ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);   /* userdata end */
    assert(shng_build_scsi_write10_cdb(&fence, 95535096ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);   /* SHNGROOT hdr */
    assert(shng_build_scsi_write10_cdb(&fence, 99381239ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);   /* SHNGROOT end */
    assert(shng_build_scsi_write10_cdb(&fence, 99382263ULL, 2u, true, cdb) == SHNG_ERR_BOUNDS);   /* Straddles guard */
    assert(shng_build_scsi_write10_cdb(&fence, 128827383ULL, 2u, true, cdb) == SHNG_ERR_BOUNDS);  /* Straddles end reserve */
    assert(shng_build_scsi_write10_cdb(&fence, 129089535ULL, 1u, true, cdb) == SHNG_ERR_BOUNDS);  /* Backup GPT */
    assert(shng_build_scsi_write10_cdb(&fence, 99382264ULL, 0u, true, cdb) == SHNG_ERR_ARG);      /* Zero chunk */
    assert(shng_build_scsi_write10_cdb(&fence, 99382264ULL, 65u, true, cdb) == SHNG_ERR_ARG);     /* Exceeds single PRDT */

    /* SYNCHRONIZE CACHE(10) CDB */
    shng_build_scsi_sync_cache10_cdb(cdb);
    assert(cdb[0] == 0x35u);
    for (int i = 1; i < 10; i++) assert(cdb[i] == 0u);
    printf("PASS suite3_scsi_write10_and_sync_cdb_fence\n");
}

static void suite4_gpt_and_shngroot_integrity_check(void)
{
    uint8_t pri[4096], ent[128 * 80], bak[4096], man_raw[4096];
    build_violin_d1_gpts(pri, ent, bak, 95535095ULL);
    build_violin_shngroot(man_raw);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(pri, ent, sizeof(ent), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(man_raw, tail.tail_bytes, host_sha256, &man) == SHNG_OK);
    uint8_t expected_hdr_sha[32];
    host_sha256(man_raw, 4096u, expected_hdr_sha);

    /* Intact -> 0 */
    assert(shng_gpt_integrity_check(pri, ent, sizeof(ent), bak, man_raw, 129089535ULL,
                                    &tail, expected_hdr_sha, host_sha256) == 0u);

    /* Corrupt primary GPT -> bit 0 set */
    pri[8] ^= 1u;
    assert((shng_gpt_integrity_check(pri, ent, sizeof(ent), bak, man_raw, 129089535ULL,
                                     &tail, expected_hdr_sha, host_sha256) & 1u) != 0u);
    pri[8] ^= 1u;

    /* Corrupt backup GPT -> bit 2 set */
    bak[16] ^= 1u;
    assert((shng_gpt_integrity_check(pri, ent, sizeof(ent), bak, man_raw, 129089535ULL,
                                     &tail, expected_hdr_sha, host_sha256) & 4u) != 0u);
    bak[16] ^= 1u;

    /* Corrupt SHNGROOT 4K header -> bit 3 set */
    man_raw[4064] ^= 0x80u;
    assert((shng_gpt_integrity_check(pri, ent, sizeof(ent), bak, man_raw, 129089535ULL,
                                     &tail, expected_hdr_sha, host_sha256) & 8u) != 0u);
    printf("PASS suite4_gpt_and_shngroot_integrity_check\n");
}

struct FakeFencedUfsStore {
    ShngDataWindow win;
    uint8_t *storage;
    uint64_t storage_blocks;
    uint64_t fua_writes;
    uint64_t cached_writes;
    uint64_t syncs;
    uint64_t rejected;

    bool read(uint64_t rel_blk, uint32_t count, void *dst) {
        uint64_t ufs_lba = 0;
        if (shng_data_translate(&win, rel_blk, count, false, &ufs_lba) != SHNG_OK) return false;
        uint64_t idx = ufs_lba - win.first_lba;
        if (idx + count > storage_blocks) return false;
        memcpy(dst, storage + idx * 4096ULL, (size_t)count * 4096u);
        return true;
    }
    bool write_impl(uint64_t rel_blk, uint32_t count, const void *src, bool fua) {
        uint64_t ufs_lba = 0;
        if (shng_data_translate(&win, rel_blk, count, true, &ufs_lba) != SHNG_OK) {
            rejected++;
            return false;
        }
        uint64_t rem = count, cur = ufs_lba;
        const uint8_t *in = (const uint8_t *)src;
        while (rem > 0ULL) {
            uint16_t chunk = (uint16_t)(rem > SHNG_DATA_MAX_CHUNK_LBAS ? SHNG_DATA_MAX_CHUNK_LBAS : rem);
            uint8_t cdb[10];
            if (shng_build_scsi_write10_cdb(&win.guard, cur, chunk, fua, cdb) != SHNG_OK) {
                rejected++;
                return false;
            }
            assert(cdb[0] == 0x2Au && cdb[1] == (fua ? 0x08u : 0x00u));
            uint64_t idx = cur - win.first_lba;
            assert(idx + chunk <= storage_blocks);
            memcpy(storage + idx * 4096ULL, in, (size_t)chunk * 4096u);
            in += (size_t)chunk * 4096u;
            cur += chunk;
            rem -= chunk;
            if (fua) fua_writes++; else cached_writes++;
        }
        return true;
    }
    bool write(uint64_t rel_blk, uint32_t count, const void *src) { return write_impl(rel_blk, count, src, false); }
    bool sync() {
        uint8_t cdb[10];
        shng_build_scsi_sync_cache10_cdb(cdb);
        assert(cdb[0] == 0x35u);
        syncs++;
        return true;
    }
};

static void suite5_persist_overlay_cold_and_warm_roundtrip(void)
{
    uint8_t pri[4096], ent[128 * 80], bak[4096], man_raw[4096];
    build_violin_d1_gpts(pri, ent, bak, 95535095ULL);
    build_violin_shngroot(man_raw);

    ShngTailRegion tail;
    ShngManifest man;
    assert(shng_parse_gpt_tail(pri, ent, sizeof(ent), 129089535ULL, &tail) == SHNG_OK);
    assert(shng_parse_manifest(man_raw, tail.tail_bytes, host_sha256, &man) == SHNG_OK);

    /* Simulate 1024-page (4 MiB) Data overlay through real upstream PersistOverlay + ShngDataCore */
    const uint64_t pages = 1024ULL;
    const uint64_t win_blks = persist::windowBlocks(pages);
    FakeFencedUfsStore store = {};
    assert(shng_data_open(&tail, &man, win_blks, false, &store.win) == SHNG_OK);
    store.storage_blocks = win_blks;
    store.storage = (uint8_t *)calloc(win_blks, 4096u);
    assert(store.storage != NULL);

    uint8_t seed_hash[32];
    memset(seed_hash, 0x5A, sizeof(seed_hash));
    const uint64_t bb = persist::bitmapBlocks(pages);
    uint8_t *bits1 = (uint8_t *)calloc(bb, 4096u);
    uint8_t *dirty1 = (uint8_t *)calloc(bb, 1u);

    /* Boot #1: blank medium without reset -> Kept (untouched) */
    persist::Overlay ov0;
    assert(ov0.open(store, pages, seed_hash, false, bits1, false) == persist::Open::Kept);
    assert(store.cached_writes == 0 && store.fua_writes == 0);

    /* Boot #1: reset=true -> Fresh ("SHNGDATA" header written at LBA 99,382,264) */
    persist::Overlay ov1;
    assert(ov1.open(store, pages, seed_hash, false, bits1, true) == persist::Open::Fresh);
    assert(memcmp(store.storage, "SHNGDATA", 8) == 0);
    ov1.dirty = dirty1;

    uint8_t p42[4096], p999[4096];
    memset(p42, 0xA1, sizeof(p42));
    memset(p999, 0x7E, sizeof(p999));
    assert(ov1.writeRun(store, 42ULL, 1u, p42));
    assert(ov1.writeRun(store, 999ULL, 1u, p999));
    uint64_t flushed_blks = 0;
    assert(ov1.flush(store, &flushed_blks) && flushed_blks == 1ULL);
    assert(store.syncs >= 4ULL);

    /* Boot #2: reset=false -> Resumed! Verify exact pages persist across reboot */
    uint8_t *bits2 = (uint8_t *)calloc(bb, 4096u);
    persist::Overlay ov2;
    assert(ov2.open(store, pages, seed_hash, false, bits2, false) == persist::Open::Resumed);
    assert(ov2.header == 0 && ov2.present == 2ULL);
    assert(ov2.has(42ULL) && ov2.has(999ULL) && !ov2.has(0ULL));

    uint8_t rb[4096];
    assert(store.read(persist::pageBlock(pages, 42ULL), 1u, rb) && memcmp(rb, p42, 4096u) == 0);
    assert(store.read(persist::pageBlock(pages, 999ULL), 1u, rb) && memcmp(rb, p999, 4096u) == 0);
    assert(store.rejected == 0ULL);

    free(bits2);
    free(dirty1);
    free(bits1);
    free(store.storage);
    printf("PASS suite5_persist_overlay_cold_and_warm_roundtrip\n");
}

int main(void)
{
    suite1_backup_gpt_and_exact_violin_geometry();
    suite2_translate_and_abuse_boundaries();
    suite3_scsi_write10_and_sync_cdb_fence();
    suite4_gpt_and_shngroot_integrity_check();
    suite5_persist_overlay_cold_and_warm_roundtrip();
    printf("test_shng_data_core: ALL 5 SUITES PASSED\n");
    return 0;
}
