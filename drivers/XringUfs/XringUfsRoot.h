/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XRING_UFS_ROOT_H
#define XRING_UFS_ROOT_H

#include <stdint.h>

#ifdef __cplusplus
class IOService;
extern "C" {
#else
struct IOService;
#endif

extern volatile uint32_t xring_ufs_root_ready;
extern volatile uint32_t xring_ufs_root_windows;
extern volatile uint64_t xring_ufs_root_tail_lba;
extern volatile uint64_t xring_ufs_root_tail_lbas;
extern volatile uint64_t xring_ufs_root_verified_blocks;
extern volatile uint64_t xring_ufs_root_read_requests;
extern volatile uint64_t xring_ufs_root_read_failures;
extern volatile uint32_t xring_ufs_root_integrity_failures;
extern volatile uint64_t xring_ufs_root_write_rejects;

/* Stage-8B persistent SHNGDATA store telemetry */
extern volatile uint32_t xring_ufs_data_open_ok;
extern volatile uint32_t xring_ufs_data_mode_active;
extern volatile uint64_t xring_ufs_data_first_lba;
extern volatile uint64_t xring_ufs_data_blocks;
extern volatile uint64_t xring_ufs_data_reads;
extern volatile uint64_t xring_ufs_data_writes_fua;
extern volatile uint64_t xring_ufs_data_writes_cached;
extern volatile uint64_t xring_ufs_data_syncs;
extern volatile uint64_t xring_ufs_data_errors;
extern volatile uint64_t xring_ufs_data_write_rejects;

bool xring_ufs_root_start(IOService *nub);
int native_ufs_block_authenticates(IOService *provider, const char *uuid, uint8_t *manifestDigest);

/* Fenced Dual-Boot D1 SHNGDATA persistence backend (gated by xring-ufs-data=1|2) */
unsigned xring_ufs_data_store_mode(void);
int xring_ufs_data_store_open(uint64_t blocks, uint64_t *first_lba, const char **why);
int xring_ufs_data_store_read(uint64_t block, uint32_t count, void *dst);
int xring_ufs_data_store_write(uint64_t block, uint32_t count, const void *src);
int xring_ufs_data_store_write_cached(uint64_t block, uint32_t count, const void *src);
int xring_ufs_data_store_sync(void);
unsigned xring_ufs_data_store_gpt_check(void);

#ifdef __cplusplus
}
#endif

#endif /* XRING_UFS_ROOT_H */
