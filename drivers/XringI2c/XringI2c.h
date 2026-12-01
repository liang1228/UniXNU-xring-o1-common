// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * XringI2c — CRG-Gated Polling Synopsys DW APB I2C Master for XRING O1
 *
 * Verified against references/violin-v-oss/platform/O1/DW_apb_i2c_header.h,
 * i2c-designware-master.c (IC_EMPTYFIFO_HOLD_MASTER_EN requires explicit STOP=0x200
 * and RESTART=0x400), peri_crg.h, and live Stage-7A probe (I2C3 COMP_TYPE=0x44570140,
 * IC_CON=0x65, FS_HCNT=0x58, FS_LCNT=0xa4).
 */
#ifndef XRING_I2C_H
#define XRING_I2C_H

#include <stdint.h>
#include <IOKit/IOLocks.h>

class IOMemoryMap;

class XringI2cBus {
public:
    XringI2cBus() = default;
    ~XringI2cBus();

    /* Initialize bus from ADT node (e.g. "/arm-io/i2c3") with PERI_CRG bit pre-gate check. */
    bool initFromAdt(const char *adtPath, uint32_t periCrgBit, const char *label);

    bool isReady() const { return ready_; }
    uint64_t physBase() const { return pa_; }
    uint32_t compType() const { return compType_; }
    uint32_t compVersion() const { return compVer_; }
    uint32_t fsHcnt() const { return fsHcnt_; }
    uint32_t fsLcnt() const { return fsLcnt_; }
    uint32_t lastAbortSource() const { return lastAbortSource_; }

    /* Single 8-bit register read: START + addr(W) + reg + RESTART + addr(R) + val + STOP. */
    bool readReg8(uint8_t addr7, uint8_t reg, uint8_t *outVal);

    /* Multi-byte register read (1..64 bytes): START + addr(W) + reg + RESTART + addr(R) + N bytes + STOP. */
    bool readBlock(uint8_t addr7, uint8_t reg, uint8_t *outBuf, size_t len);

    /* 16-bit little-endian register read (TI bq27z561 SMBus word read). */
    bool readWord16LE(uint8_t addr7, uint8_t reg, uint16_t *outVal);

    /* Single 8-bit register write: START + addr(W) + reg + val + STOP. */
    bool writeReg8(uint8_t addr7, uint8_t reg, uint8_t val);

private:
    uint32_t read32(uint32_t off) const;
    void write32(uint32_t off, uint32_t val) const;
    bool disableController();
    bool enableController();
    bool waitBusIdle(uint32_t timeoutUs);
    bool prepareTransfer(uint8_t addr7);

    IOMemoryMap *map_ = nullptr;
    uintptr_t base_ = 0;
    uint64_t pa_ = 0;
    IOLock *lock_ = nullptr;
    uint32_t compType_ = 0;
    uint32_t compVer_ = 0;
    uint32_t fsHcnt_ = 0x58u;
    uint32_t fsLcnt_ = 0xA4u;
    uint32_t lastAbortSource_ = 0;
    bool ready_ = false;
    const char *label_ = "i2c";
};

#endif /* XRING_I2C_H */
