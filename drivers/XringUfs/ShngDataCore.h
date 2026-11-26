/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ShngDataCore.h — Pure C11/C++17 Dual-Boot D1 persistent SHNGDATA window
 * validation, Backup GPT check, overflow-safe LBA translation, SCSI WRITE(10)
 * fenced CDB builder, SYNCHRONIZE CACHE(10) builder, and GPT+SHNGROOT
 * integrity verifier.
 */
#ifndef XRING_UFS_SHNG_DATA_CORE_H
#define XRING_UFS_SHNG_DATA_CORE_H

#include "ShngRootCore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHNG_DATA_GUARD_LBAS        1024ULL       /* 4 MiB guard above SHNGROOT v2 */
#define SHNG_DATA_LOG_RESERVE_LBAS  262144ULL     /* 1 GiB reserve below Backup GPT */
#define SHNG_DATA_MAX_LBA32         0xFFFFFFFFULL /* SCSI READ(10)/WRITE(10) 32-bit LBA limit */
#define SHNG_DATA_MAX_CHUNK_LBAS    64u           /* 256 KiB single UFSHCI PRDT limit */

#define SHNG_SCSI_OP_WRITE10        0x2Au
#define SHNG_SCSI_OP_SYNC_CACHE10   0x35u
#define SHNG_SCSI_WRITE10_FUA       0x08u

#define SHNG_GPT_CHK_PRIMARY_FAIL   (1u << 0)
#define SHNG_GPT_CHK_TAIL_DRIFT     (1u << 1)
#define SHNG_GPT_CHK_BACKUP_FAIL    (1u << 2)
#define SHNG_GPT_CHK_SHNGROOT_FAIL  (1u << 3)

typedef struct ShngDataWindow {
    ShngWriteGuard guard;
    uint64_t       first_lba;
    uint64_t       blocks;
    uint64_t       last_lba;
    bool           open;
    bool           read_only;
} ShngDataWindow;

/*
 * Verify Backup GPT header at disk_last_lba against the already-validated Primary GPT header.
 */
static inline ShngStatus shng_verify_backup_gpt(
    const uint8_t *backup_hdr_4k,
    const uint8_t *primary_hdr_4k,
    uint64_t disk_last_lba)
{
    if (!backup_hdr_4k || !primary_hdr_4k) return SHNG_ERR_ARG;
    if (memcmp(backup_hdr_4k, "EFI PART", 8) != 0) return SHNG_ERR_MAGIC;
    if (memcmp(primary_hdr_4k, "EFI PART", 8) != 0) return SHNG_ERR_MAGIC;

    uint32_t hdr_size = shng_get_le32(backup_hdr_4k + 12);
    if (hdr_size < 92u || hdr_size > 128u) return SHNG_ERR_BOUNDS;

    uint32_t expected_crc = shng_get_le32(backup_hdr_4k + 16);
    uint8_t copy[128];
    memcpy(copy, backup_hdr_4k, hdr_size);
    copy[16] = copy[17] = copy[18] = copy[19] = 0u;
    if (shng_crc32(copy, hdr_size) != expected_crc) return SHNG_ERR_GPT_CRC;

    uint64_t bak_my_lba = shng_get_le64(backup_hdr_4k + 24);
    uint64_t bak_alt_lba = shng_get_le64(backup_hdr_4k + 32);
    uint64_t bak_first_u = shng_get_le64(backup_hdr_4k + 40);
    uint64_t bak_last_u = shng_get_le64(backup_hdr_4k + 48);
    uint32_t bak_num_ent = shng_get_le32(backup_hdr_4k + 80);
    uint32_t bak_ent_sz = shng_get_le32(backup_hdr_4k + 84);
    uint32_t bak_ent_crc = shng_get_le32(backup_hdr_4k + 88);

    uint64_t pri_first_u = shng_get_le64(primary_hdr_4k + 40);
    uint64_t pri_last_u = shng_get_le64(primary_hdr_4k + 48);
    uint32_t pri_num_ent = shng_get_le32(primary_hdr_4k + 80);
    uint32_t pri_ent_sz = shng_get_le32(primary_hdr_4k + 84);
    uint32_t pri_ent_crc = shng_get_le32(primary_hdr_4k + 88);

    if (bak_my_lba != disk_last_lba || bak_alt_lba != 1ULL) return SHNG_ERR_BOUNDS;
    if (bak_first_u != pri_first_u || bak_last_u != pri_last_u) return SHNG_ERR_BOUNDS;
    if (bak_num_ent != pri_num_ent || bak_ent_sz != pri_ent_sz || bak_ent_sz != 128u) return SHNG_ERR_BOUNDS;
    if (bak_ent_crc != pri_ent_crc) return SHNG_ERR_GPT_CRC;
    return SHNG_OK;
}

/*
 * Open a bounded SHNGDATA window strictly inside [write_min_lba .. write_max_lba]
 * after SHNGROOT v2 + 4 MiB guard and before 1 GiB end reserve + Backup GPT.
 */
static inline ShngStatus shng_data_open(
    const ShngTailRegion *tail,
    const ShngManifest *man,
    uint64_t requested_blocks,
    bool read_only,
    ShngDataWindow *out)
{
    if (!tail || !man || !out || requested_blocks == 0ULL) return SHNG_ERR_ARG;
    memset(out, 0, sizeof(*out));

    ShngWriteGuard g;
    ShngStatus st = shng_compute_write_guard(tail, man, SHNG_DATA_GUARD_LBAS, SHNG_DATA_LOG_RESERVE_LBAS, &g);
    if (st != SHNG_OK) return st;

    uint64_t avail_lbas = g.write_max_lba - g.write_min_lba + 1ULL;
    if (requested_blocks > avail_lbas) return SHNG_ERR_BOUNDS;

    uint64_t first_lba = g.write_min_lba;
    uint64_t last_lba = first_lba + (requested_blocks - 1ULL);
    if (last_lba > SHNG_DATA_MAX_LBA32) return SHNG_ERR_BOUNDS;
    if (!shng_write_allowed(&g, first_lba, requested_blocks)) return SHNG_ERR_BOUNDS;

    out->guard = g;
    out->first_lba = first_lba;
    out->blocks = requested_blocks;
    out->last_lba = last_lba;
    out->open = true;
    out->read_only = read_only;
    return SHNG_OK;
}

/*
 * Translate a window-relative 4 KiB block run [rel_block .. rel_block + count - 1]
 * to a physical LUN 2 UFS 4 KiB LBA with strict read-only and fence enforcement.
 */
static inline ShngStatus shng_data_translate(
    const ShngDataWindow *win,
    uint64_t rel_block,
    uint32_t count,
    bool is_write,
    uint64_t *ufs_lba_out)
{
    if (!win || !win->open || !ufs_lba_out || count == 0u) return SHNG_ERR_ARG;
    if (is_write && win->read_only) return SHNG_ERR_RO;
    if (rel_block >= win->blocks || (uint64_t)count > (win->blocks - rel_block)) {
        return SHNG_ERR_BOUNDS;
    }
    uint64_t ufs_lba = win->first_lba + rel_block;
    if (!shng_write_allowed(&win->guard, ufs_lba, (uint64_t)count)) {
        return SHNG_ERR_BOUNDS;
    }
    if (ufs_lba > SHNG_DATA_MAX_LBA32 || ((uint64_t)count - 1ULL) > (SHNG_DATA_MAX_LBA32 - ufs_lba)) {
        return SHNG_ERR_BOUNDS;
    }
    *ufs_lba_out = ufs_lba;
    return SHNG_OK;
}

/*
 * SCSI-layer hard fence: builds a 10-byte SCSI WRITE(10) CDB ONLY if [ufs_lba .. ufs_lba+chunk_blocks-1]
 * passes shng_write_allowed() and fits in 32-bit LBA + single UFSHCI PRDT (<= 64 blocks).
 */
static inline ShngStatus shng_build_scsi_write10_cdb(
    const ShngWriteGuard *fence,
    uint64_t ufs_lba,
    uint16_t chunk_blocks,
    bool fua,
    uint8_t cdb_out[10])
{
    if (!fence || !cdb_out || chunk_blocks == 0u || chunk_blocks > SHNG_DATA_MAX_CHUNK_LBAS) {
        return SHNG_ERR_ARG;
    }
    if (!shng_write_allowed(fence, ufs_lba, (uint64_t)chunk_blocks)) {
        return SHNG_ERR_BOUNDS;
    }
    if (ufs_lba > SHNG_DATA_MAX_LBA32 || (uint64_t)(chunk_blocks - 1u) > (SHNG_DATA_MAX_LBA32 - ufs_lba)) {
        return SHNG_ERR_BOUNDS;
    }
    memset(cdb_out, 0, 10u);
    cdb_out[0] = SHNG_SCSI_OP_WRITE10;
    cdb_out[1] = fua ? SHNG_SCSI_WRITE10_FUA : 0x00u;
    cdb_out[2] = (uint8_t)(ufs_lba >> 24);
    cdb_out[3] = (uint8_t)(ufs_lba >> 16);
    cdb_out[4] = (uint8_t)(ufs_lba >> 8);
    cdb_out[5] = (uint8_t)(ufs_lba);
    cdb_out[6] = 0x00u;
    cdb_out[7] = (uint8_t)(chunk_blocks >> 8);
    cdb_out[8] = (uint8_t)(chunk_blocks & 0xFFu);
    cdb_out[9] = 0x00u;
    return SHNG_OK;
}

/*
 * Builds a 10-byte SCSI SYNCHRONIZE CACHE(10) CDB (IMMED=0, LBA=0, NUM_BLOCKS=0: full LUN sync).
 */
static inline void shng_build_scsi_sync_cache10_cdb(uint8_t cdb_out[10])
{
    if (!cdb_out) return;
    memset(cdb_out, 0, 10u);
    cdb_out[0] = SHNG_SCSI_OP_SYNC_CACHE10;
}

/*
 * Live runtime integrity check of Primary GPT, Backup GPT, tail geometry, and SHNGROOT v2 header.
 * Returns 0 if 100% intact, or a nonzero SHNG_GPT_CHK_* failure bitmask.
 */
static inline unsigned shng_gpt_integrity_check(
    const uint8_t *pri_hdr_4k,
    const uint8_t *pri_entries,
    size_t pri_entries_bytes,
    const uint8_t *bak_hdr_4k,
    const uint8_t *shngroot_hdr_4k,
    uint64_t disk_last_lba,
    const ShngTailRegion *expected_tail,
    const uint8_t expected_shngroot_sha256[32],
    ShngSha256Fn sha256_fn)
{
    unsigned mask = 0u;
    if (!pri_hdr_4k || !pri_entries || !bak_hdr_4k || !shngroot_hdr_4k ||
        !expected_tail || !expected_shngroot_sha256 || !sha256_fn) {
        return SHNG_GPT_CHK_PRIMARY_FAIL | SHNG_GPT_CHK_BACKUP_FAIL | SHNG_GPT_CHK_SHNGROOT_FAIL;
    }

    ShngTailRegion now_tail;
    if (shng_parse_gpt_tail(pri_hdr_4k, pri_entries, pri_entries_bytes, disk_last_lba, &now_tail) != SHNG_OK) {
        mask |= SHNG_GPT_CHK_PRIMARY_FAIL;
    } else if (now_tail.num_entries != expected_tail->num_entries ||
               now_tail.userdata_first_lba != expected_tail->userdata_first_lba ||
               now_tail.userdata_last_lba != expected_tail->userdata_last_lba ||
               now_tail.tail_first_lba != expected_tail->tail_first_lba ||
               now_tail.tail_last_lba != expected_tail->tail_last_lba) {
        mask |= SHNG_GPT_CHK_TAIL_DRIFT;
    }

    if (shng_verify_backup_gpt(bak_hdr_4k, pri_hdr_4k, disk_last_lba) != SHNG_OK) {
        mask |= SHNG_GPT_CHK_BACKUP_FAIL;
    }

    uint8_t digest[32];
    if (sha256_fn(shngroot_hdr_4k, 4096u, digest) != 0 ||
        memcmp(digest, expected_shngroot_sha256, 32u) != 0) {
        mask |= SHNG_GPT_CHK_SHNGROOT_FAIL;
    }
    return mask;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_UFS_SHNG_DATA_CORE_H */
