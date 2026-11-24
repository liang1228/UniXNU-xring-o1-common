// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

class IOService;

extern "C" {
IOService *xring_ufs_block_allocate(void);
int xring_ufs_block_test_write_reject(IOService *dev);

extern volatile uint32_t xring_ufs_block_ready;
extern volatile uint32_t xring_ufs_block_blksize;
extern volatile uint64_t xring_ufs_block_last_lba;
extern volatile uint64_t xring_ufs_block_reads;
extern volatile uint64_t xring_ufs_block_read_blocks;
extern volatile uint64_t xring_ufs_block_write_rejects;
extern volatile uint64_t xring_ufs_block_errors;
}
