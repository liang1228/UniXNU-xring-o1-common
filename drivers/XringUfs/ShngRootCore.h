/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ShngRootCore.h — Pure C11/C++ Dual-Boot D1 GPT tail discovery, SHNGROOT v2
 * manifest validation, window LBA translation, and Android-userdata write guardrail.
 */
#ifndef XRING_UFS_SHNG_ROOT_CORE_H
#define XRING_UFS_SHNG_ROOT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHNG_MAX_ENTRIES        8u
#define SHNG_LBA_BYTES          4096ULL
#define SHNG_MIN_TAIL_LBAS      (16ULL << 18) /* 16 GiB / 4096 */
#define SHNG_FLAG_WINDOW_RO     1u
#define SHNG_FLAG_OBJECT_RO     3u

typedef enum ShngStatus {
    SHNG_OK = 0,
    SHNG_ERR_ARG = -1,
    SHNG_ERR_MAGIC = -2,
    SHNG_ERR_GPT_CRC = -3,
    SHNG_ERR_NO_USERDATA = -4,
    SHNG_ERR_NO_TAIL = -5,
    SHNG_ERR_OVERLAP = -6,
    SHNG_ERR_MANIFEST_HASH = -7,
    SHNG_ERR_BOUNDS = -8,
    SHNG_ERR_VERSION = -9,
    SHNG_ERR_RO = -10,
} ShngStatus;

typedef int (*ShngSha256Fn)(const void *data, size_t len, uint8_t out[32]);

typedef struct ShngTailRegion {
    uint32_t num_entries;
    uint64_t userdata_first_lba;
    uint64_t userdata_last_lba;
    uint64_t tail_first_lba;
    uint64_t tail_last_lba;
    uint64_t tail_lbas;
    uint64_t tail_bytes;
} ShngTailRegion;

typedef struct ShngEntry {
    char     name[32];
    uint64_t offset;
    uint64_t size;
    uint32_t block_size;
    uint32_t flags;
    uint8_t  sha256[32];
} ShngEntry;

typedef struct ShngManifest {
    uint32_t  version;
    uint32_t  count;
    uint64_t  image_bytes;
    ShngEntry entries[SHNG_MAX_ENTRIES];
    uint8_t   header_sha256[32];
} ShngManifest;

typedef struct ShngWriteGuard {
    uint64_t userdata_last_lba;
    uint64_t write_min_lba;
    uint64_t write_max_lba;
} ShngWriteGuard;

static inline uint32_t shng_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t shng_get_le64(const uint8_t *p)
{
    return (uint64_t)shng_get_le32(p) | ((uint64_t)shng_get_le32(p + 4) << 32);
}

static inline uint32_t shng_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline bool shng_gpt_type_nonzero(const uint8_t guid[16])
{
    uint8_t acc = 0;
    for (int i = 0; i < 16; i++) acc |= guid[i];
    return acc != 0u;
}

static inline bool shng_utf16le_equals_ascii(const uint8_t *u16, size_t max_chars, const char *ascii)
{
    size_t len = 0;
    while (len <= max_chars && ascii[len] != '\0') {
        len++;
    }
    if (len > max_chars) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        uint16_t ch = (uint16_t)u16[i * 2] | ((uint16_t)u16[i * 2 + 1] << 8);
        if (ch != (uint16_t)(uint8_t)ascii[i]) {
            return false;
        }
    }
    if (len < max_chars) {
        uint16_t term = (uint16_t)u16[len * 2] | ((uint16_t)u16[len * 2 + 1] << 8);
        if (term != 0u) {
            return false;
        }
    }
    return true;
}

/*
 * Parse Primary GPT header (LBA 1, 4096 B) + partition entries buffer and locate
 * the unallocated Dual-Boot D1 raw tail strictly after partition "userdata".
 * Enforces CRC32 on both GPT header and partition entry array and rejects any
 * active partition overlapping [userdata.last_lba + 1 .. last_usable_lba].
 */
static inline ShngStatus shng_parse_gpt_tail(
    const uint8_t *lba1_hdr,
    const uint8_t *entries_buf,
    size_t entries_bytes,
    uint64_t disk_last_lba,
    ShngTailRegion *out)
{
    if (!lba1_hdr || !entries_buf || !out) return SHNG_ERR_ARG;
    memset(out, 0, sizeof(*out));

    if (memcmp(lba1_hdr, "EFI PART", 8) != 0) return SHNG_ERR_MAGIC;
    uint32_t hdr_size = shng_get_le32(lba1_hdr + 12);
    if (hdr_size < 92u || hdr_size > 4096u) return SHNG_ERR_BOUNDS;

    uint32_t expected_hdr_crc = shng_get_le32(lba1_hdr + 16);
    uint8_t hdr_copy[128];
    if (hdr_size > sizeof(hdr_copy)) return SHNG_ERR_BOUNDS;
    memcpy(hdr_copy, lba1_hdr, hdr_size);
    hdr_copy[16] = hdr_copy[17] = hdr_copy[18] = hdr_copy[19] = 0u;
    if (shng_crc32(hdr_copy, hdr_size) != expected_hdr_crc) return SHNG_ERR_GPT_CRC;

    uint64_t first_usable = shng_get_le64(lba1_hdr + 40);
    uint64_t last_usable = shng_get_le64(lba1_hdr + 48);
    uint32_t num_entries = shng_get_le32(lba1_hdr + 80);
    uint32_t entry_size = shng_get_le32(lba1_hdr + 84);
    uint32_t expected_ent_crc = shng_get_le32(lba1_hdr + 88);

    if (first_usable == 0ULL || last_usable <= first_usable || last_usable > disk_last_lba) {
        return SHNG_ERR_BOUNDS;
    }
    if (num_entries == 0u || num_entries > 128u || entry_size != 128u) {
        return SHNG_ERR_BOUNDS;
    }
    size_t array_bytes = (size_t)num_entries * (size_t)entry_size;
    if (entries_bytes < array_bytes) return SHNG_ERR_ARG;
    if (shng_crc32(entries_buf, array_bytes) != expected_ent_crc) return SHNG_ERR_GPT_CRC;

    bool found_userdata = false;
    uint64_t ud_first = 0, ud_last = 0;
    for (uint32_t i = 0; i < num_entries; i++) {
        const uint8_t *e = entries_buf + (size_t)i * 128u;
        if (!shng_gpt_type_nonzero(e)) continue;
        if (shng_utf16le_equals_ascii(e + 56, 36u, "userdata")) {
            ud_first = shng_get_le64(e + 32);
            ud_last = shng_get_le64(e + 40);
            found_userdata = true;
            break;
        }
    }
    if (!found_userdata || ud_first < first_usable || ud_last < ud_first || ud_last > last_usable) {
        return SHNG_ERR_NO_USERDATA;
    }
    if (ud_last >= last_usable) return SHNG_ERR_NO_TAIL;

    uint64_t tail_first = ud_last + 1ULL;
    uint64_t tail_last = last_usable;
    uint64_t tail_lbas = tail_last - tail_first + 1ULL;
    if (tail_lbas < SHNG_MIN_TAIL_LBAS) return SHNG_ERR_NO_TAIL;

    /* Ironclad check: NO active GPT partition may overlap [tail_first .. tail_last] */
    for (uint32_t i = 0; i < num_entries; i++) {
        const uint8_t *e = entries_buf + (size_t)i * 128u;
        if (!shng_gpt_type_nonzero(e)) continue;
        uint64_t p_first = shng_get_le64(e + 32);
        uint64_t p_last = shng_get_le64(e + 40);
        if (p_last < p_first) return SHNG_ERR_BOUNDS;
        if (p_first <= tail_last && p_last >= tail_first) return SHNG_ERR_OVERLAP;
    }

    out->num_entries = num_entries;
    out->userdata_first_lba = ud_first;
    out->userdata_last_lba = ud_last;
    out->tail_first_lba = tail_first;
    out->tail_last_lba = tail_last;
    out->tail_lbas = tail_lbas;
    out->tail_bytes = tail_lbas * SHNG_LBA_BYTES;
    return SHNG_OK;
}

static inline ShngStatus shng_parse_manifest(
    const uint8_t manifest_4k[4096],
    uint64_t tail_bytes,
    ShngSha256Fn sha256_fn,
    ShngManifest *out)
{
    if (!manifest_4k || !sha256_fn || !out) return SHNG_ERR_ARG;
    memset(out, 0, sizeof(*out));

    uint8_t digest[32];
    if (sha256_fn(manifest_4k, 4064u, digest) != 0) return SHNG_ERR_MANIFEST_HASH;
    if (memcmp(digest, manifest_4k + 4064u, 32u) != 0) return SHNG_ERR_MANIFEST_HASH;

    if (memcmp(manifest_4k, "SHNGROOT", 8) != 0) return SHNG_ERR_MAGIC;
    uint32_t version = shng_get_le32(manifest_4k + 8);
    uint32_t count = shng_get_le32(manifest_4k + 12);
    uint64_t image_bytes = shng_get_le64(manifest_4k + 16);

    if (version != 1u && version != 2u) return SHNG_ERR_VERSION;
    if (count == 0u || count > SHNG_MAX_ENTRIES) return SHNG_ERR_BOUNDS;
    if (image_bytes < 0x100000ULL || image_bytes > tail_bytes || (image_bytes % SHNG_LBA_BYTES) != 0ULL) {
        return SHNG_ERR_BOUNDS;
    }

    out->version = version;
    out->count = count;
    out->image_bytes = image_bytes;
    memcpy(out->header_sha256, digest, 32u);

    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *raw = manifest_4k + 24u + (size_t)i * 128u;
        ShngEntry *e = &out->entries[i];
        memcpy(e->name, raw, 31u);
        e->name[31] = '\0';
        if (e->name[0] == '\0') return SHNG_ERR_BOUNDS;
        e->offset = shng_get_le64(raw + 32);
        e->size = shng_get_le64(raw + 40);
        e->block_size = shng_get_le32(raw + 48);
        e->flags = shng_get_le32(raw + 52);
        memcpy(e->sha256, raw + 56, 32u);

        if (e->offset < 0x100000ULL || (e->offset % SHNG_LBA_BYTES) != 0ULL) return SHNG_ERR_BOUNDS;
        if (e->size == 0ULL || e->size > image_bytes || e->offset > image_bytes - e->size) {
            return SHNG_ERR_BOUNDS;
        }
        if (e->flags == SHNG_FLAG_WINDOW_RO) {
            if (e->block_size != 512u || (e->size % 512ULL) != 0ULL) return SHNG_ERR_BOUNDS;
        } else if (e->flags == SHNG_FLAG_OBJECT_RO) {
            if (e->block_size != 4096u) return SHNG_ERR_BOUNDS;
        } else {
            return SHNG_ERR_BOUNDS;
        }
    }
    return SHNG_OK;
}

static inline const ShngEntry *shng_find_entry(
    const ShngManifest *man,
    const char *name,
    uint32_t required_flags)
{
    if (!man || !name) return NULL;
    for (uint32_t i = 0; i < man->count; i++) {
        if (man->entries[i].flags == required_flags && strcmp(man->entries[i].name, name) == 0) {
            return &man->entries[i];
        }
    }
    return NULL;
}

static inline ShngStatus shng_compute_write_guard(
    const ShngTailRegion *tail,
    const ShngManifest *man,
    uint64_t guard_lbas,
    uint64_t log_reserve_lbas,
    ShngWriteGuard *out)
{
    if (!tail || !man || !out) return SHNG_ERR_ARG;
    if (tail->tail_first_lba <= tail->userdata_last_lba) return SHNG_ERR_BOUNDS;
    uint64_t image_lbas = man->image_bytes / SHNG_LBA_BYTES;
    if (image_lbas > tail->tail_lbas || guard_lbas > tail->tail_lbas - image_lbas) {
        return SHNG_ERR_BOUNDS;
    }
    uint64_t min_lba = tail->tail_first_lba + image_lbas + guard_lbas;
    if (log_reserve_lbas >= tail->tail_last_lba || min_lba > tail->tail_last_lba - log_reserve_lbas) {
        return SHNG_ERR_BOUNDS;
    }
    out->userdata_last_lba = tail->userdata_last_lba;
    out->write_min_lba = min_lba;
    out->write_max_lba = tail->tail_last_lba - log_reserve_lbas;
    return SHNG_OK;
}

static inline bool shng_write_allowed(const ShngWriteGuard *g, uint64_t lba, uint64_t nblks)
{
    if (!g || nblks == 0ULL) return false;
    if (lba <= g->userdata_last_lba) return false;
    if (lba < g->write_min_lba || lba > g->write_max_lba) return false;
    if (nblks - 1ULL > g->write_max_lba - lba) return false;
    return true;
}

static inline ShngStatus shng_window_sector_to_ufs_lba(
    const ShngTailRegion *tail,
    const ShngEntry *window,
    uint64_t sector_512,
    uint64_t *ufs_lba_out,
    uint32_t *offset_in_lba_out)
{
    if (!tail || !window || !ufs_lba_out || !offset_in_lba_out) return SHNG_ERR_ARG;
    if (window->flags != SHNG_FLAG_WINDOW_RO || window->block_size != 512u) return SHNG_ERR_ARG;
    if (sector_512 >= (window->size / 512ULL)) return SHNG_ERR_BOUNDS;
    uint64_t byte_off = window->offset + (sector_512 * 512ULL);
    uint64_t rel_lba = byte_off / SHNG_LBA_BYTES;
    if (rel_lba >= tail->tail_lbas) return SHNG_ERR_BOUNDS;
    *ufs_lba_out = tail->tail_first_lba + rel_lba;
    *offset_in_lba_out = (uint32_t)(byte_off % SHNG_LBA_BYTES);
    return SHNG_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* XRING_UFS_SHNG_ROOT_CORE_H */
