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

bool xring_ufs_root_start(IOService *nub);
int native_ufs_block_authenticates(IOService *provider, const char *uuid, uint8_t *manifestDigest);

#ifdef __cplusplus
}
#endif

#endif /* XRING_UFS_ROOT_H */
